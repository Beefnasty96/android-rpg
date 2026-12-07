#!/usr/bin/env python3
"""Build the island continent world pack (.mwp) that the game streams.

Pipeline:
  1. continent_map.py turns layout.py into the large-scale design on a 700 m grid:
     coastline, elevation, ocean depth, lakes, rivers (flow accumulation) and biomes.
  2. Every 256 x 256 quad tile (30 m spacing, 7.68 km) is filled in at full detail:
       - smooth (bicubic) large-scale elevation
       - fractal hills whose roughness depends on the biome, jagged ridges in the mountains,
         wind-blown dunes in the desert, a gentle taper towards the coast for beaches
       - lakes at one flat level each, rivers carved as smooth meandering channels whose
         water surface only ever runs downhill, scattered pools in the swamp
       - a biome id for every sample, with organic, noisy borders between regions
  3. Tiles are delta + zlib compressed into the pack.

Usage:
  python3 build_island.py OUT.mwp [--work DIR] [--jobs N] [--tiles x0,z0,x1,z1]

Pack format (little endian), version 2:
  char[4] "MWP1"; u32 version=2; u32 tileQuads; f32 spacing; u32 tilesX; u32 tilesZ;
  f64 originX; f64 originY        (unused for the island: 0, 0)
  f32 base; f32 quant             (height = base + q * quant)
  f32 spawnX; f32 spawnZ; f32 spawnYaw; u32 reserved
  then tilesX*tilesZ entries of { u64 offset; u32 size; u32 flags } (size 0 = no tile)
  then tile blobs: zlib( delta_rows(u16 height) + delta_rows(u16 water) + delta_rows(u16 biome) ),
  each (Q+1)^2 samples. water 0 = dry, else surface = base + q * quant.
  biome ids: 0 ocean, 1 arctic, 2 forest, 3 plains, 4 swamp, 5 mushroom forest, 6 desert,
  7 jungle, 8 mountains (keep in sync with engine/biome.h).
Sea level is 0 m, but the sea surface is stored one step above it (+0.09 m), because a
stored 0 means "dry".
Game coordinates: x east, z south, metres from the north-west corner of the map.
"""
import argparse
import math
import os
import struct
import subprocess
import sys
import time
import zlib
from multiprocessing import Pool

import numpy as np
import scipy.ndimage as nd
from scipy.spatial import cKDTree

HERE = os.path.dirname(os.path.abspath(__file__))
TILE_Q = 256
SPACING = 30.0
TILE_M = TILE_Q * SPACING
TILES = 110                      # 110 x 7.68 km = 844.8 km, covers the 840 km design square
CELL = 700.0                     # design grid spacing (continent_map.py)
BASE = -300.0
QUANT = 0.07
QMAX = 65535
SEA = BASE + (round(-BASE / QUANT) + 1) * QUANT   # +0.09 m: one step above sea level
B_OCEAN, B_ARCTIC, B_FOREST, B_PLAINS, B_SWAMP, B_MUSH, B_DESERT, B_JUNGLE, B_MOUNT = range(9)
# Spawn: the west shore of the big lake in the Elderwood, Greyspine Mountains to the west.
SPAWN = (0.452 * 840000, 0.352 * 840000)
SPAWN_YAW = math.radians(90)


def log(msg):
    print(f"[{time.strftime('%H:%M:%S')}] {msg}", flush=True)


# ------------------------------------------------------------------------------- noise
def _hash(ix, iy, seed):
    h = (ix * 374761393 + iy * 668265263 + seed * 982451653) & 0xFFFFFFFF
    h = ((h ^ (h >> 13)) * 1274126177) & 0xFFFFFFFF
    return h ^ (h >> 16)


def perlin(x, y, seed):
    """2D gradient noise, roughly -1..1, deterministic for any coordinates."""
    xi = np.floor(x)
    yi = np.floor(y)
    xf = x - xi
    yf = y - yi
    xi = xi.astype(np.int64)
    yi = yi.astype(np.int64)
    u = xf * xf * xf * (xf * (xf * 6 - 15) + 10)
    v = yf * yf * yf * (yf * (yf * 6 - 15) + 10)

    def g(ix, iy, dx, dy):
        a = _hash(ix, iy, seed).astype(np.float64) * (2 * np.pi / 4294967296.0)
        return np.cos(a) * dx + np.sin(a) * dy

    n0 = g(xi, yi, xf, yf) + u * (g(xi + 1, yi, xf - 1, yf) - g(xi, yi, xf, yf))
    n1 = g(xi, yi + 1, xf, yf - 1) + u * (g(xi + 1, yi + 1, xf - 1, yf - 1) - g(xi, yi + 1, xf, yf - 1))
    return (n0 + v * (n1 - n0)) * 1.41


def fbm(x, y, wavelength, octaves, seed, gain=0.5):
    s = np.zeros_like(x)
    a, tot, f = 1.0, 0.0, 1.0 / wavelength
    for o in range(octaves):
        s += a * perlin(x * f + o * 17.3, y * f - o * 9.1, seed + o * 101)
        tot += a
        a *= gain
        f *= 2.03
    return s / tot


def ridged(x, y, wavelength, octaves, seed):
    """Sharp-crested ridge noise, 0..1."""
    s = np.zeros_like(x)
    a, tot, f = 1.0, 0.0, 1.0 / wavelength
    w = np.ones_like(x)
    for o in range(octaves):
        r = 1.0 - np.abs(perlin(x * f + o * 31.7, y * f + o * 7.7, seed + o * 211))
        r = r * r * w
        w = np.clip(r * 1.6, 0, 1)   # detail gathers on the crests
        s += a * r
        tot += a
        a *= 0.5
        f *= 2.07
    return s / tot


def smoothstep(a, b, x):
    t = np.clip((x - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


# ------------------------------------------------------------------- design (coarse) data
G = {}   # shared with worker processes (fork)


def bilinear(field, cz, cx):
    return nd.map_coordinates(field, [cz, cx], order=1, mode="nearest")


def prepare(npz):
    d = np.load(npz)
    H, ocean, land, lake = d["H"], d["ocean"], d["land"], d["lake"]
    filled, recv, acc, bio = d["filled"], d["recv"], d["acc"], d["bio"]
    dcoast = d["dcoast"]
    n = H.shape[0]
    E = np.where(land, H, ocean).astype(np.float64)
    G["Ecoef"] = nd.spline_filter(E, order=3)
    G["sea"] = (~land).astype(np.float32)
    # Ocean cells take the biome of the nearest land, so coasts never show "ocean" ground.
    _, (ri, ci) = nd.distance_transform_edt(bio == B_OCEAN, return_indices=True)
    bfill = bio[ri, ci]
    G["bio"] = bfill
    onehot = lambda k: nd.gaussian_filter((bfill == k).astype(np.float32), 2.5)
    amp_by_biome = {B_ARCTIC: 120, B_FOREST: 150, B_PLAINS: 50, B_SWAMP: 3, B_MUSH: 90, B_DESERT: 25,
                    B_JUNGLE: 130, B_MOUNT: 220}
    amp = np.zeros_like(H)
    for k, a in amp_by_biome.items():
        amp += a * onehot(k)
    G["amp"] = amp
    G["mount"] = nd.gaussian_filter(np.clip((H - 650) / 1300, 0, 1), 1.5).astype(np.float32)
    G["dune"] = onehot(B_DESERT) * np.clip((dcoast - 4) / 10, 0, 1)
    G["swamp"] = onehot(B_SWAMP)
    G["taper"] = np.where(land, np.clip(dcoast / 3.0, 0.08, 1.0), 0.08).astype(np.float32)
    # Lakes: one flat level each.
    lab, nl = nd.label(lake, structure=np.ones((3, 3)))
    levels = np.zeros(nl + 1)
    # Level: just under the lowest ground around the lake's edge, so the shore is the
    # terrain's own contour rather than the outline of the design grid.
    ring = nd.grey_dilation(lab, size=(3, 3)) * (lab == 0)
    for k in range(1, nl + 1):
        hr = H[ring == k]
        levels[k] = min(np.percentile(hr, 10) - 0.5, filled[lab == k].max()) if hr.size else filled[lab == k].max()
    G["lakelab"] = nd.grey_dilation(lab, size=(7, 7))
    G["lakecore"] = (lab > 0).astype(np.float32)
    G["lakeblur"] = nd.gaussian_filter(G["lakecore"], 2.0)
    G["lakelevel"] = levels
    log(f"design grid {n}x{n}: {nl} lakes")
    build_rivers(land, lake, recv, acc, filled, n, lab, levels)


def coarse_coords(X, Z):
    return Z / CELL - 0.5, X / CELL - 0.5


def nearest_cell(X, Z, n=1200):
    return (np.clip((Z / CELL).astype(np.int64), 0, n - 1), np.clip((X / CELL).astype(np.int64), 0, n - 1))


def base_height(X, Z):
    """Terrain before rivers / lakes / swamp pools. A pure function of position."""
    cz, cx = coarse_coords(X, Z)
    e = nd.map_coordinates(G["Ecoef"], [cz, cx], order=3, prefilter=False, mode="nearest")
    taper = bilinear(G["taper"], cz, cx)
    amp = bilinear(G["amp"], cz, cx)
    mount = bilinear(G["mount"], cz, cx)
    wx = X + 450 * fbm(X, Z, 3200, 3, 11)
    wz = Z + 450 * fbm(X, Z, 3200, 3, 12)
    h = e + taper * amp * fbm(wx, wz, 1900, 7, 13, gain=0.52)
    if mount.max() > 0.01:
        h += taper * mount * 900 * (ridged(wx, wz, 3000, 6, 14) - 0.38)
    dune = bilinear(G["dune"], cz, cx)
    if dune.max() > 0.01:
        # Long dunes across the prevailing west wind, wiggling along their length.
        u = (X * 0.94 + Z * 0.34) / 520.0 + 0.8 * fbm(X, Z, 2200, 2, 15)
        crest = 1 - np.abs(np.sin(u * np.pi))
        h += dune * (16 * crest ** 2 * (0.6 + 0.4 * fbm(X, Z, 3000, 2, 16)) - 6)
    land = bilinear(G["sea"], cz, cx) < 0.02
    return np.where(land, np.maximum(h, 2.0), h)


# ------------------------------------------------------------------------------- rivers
def build_rivers(land, lake, recv, acc, filled, n, lakelab, lakelevels):
    river = land & (acc > 900) & ~lake
    rflat = river.ravel()
    recvf = recv.ravel()
    # For each cell, the upstream neighbour carrying the most water (to run outlets back into lakes).
    order = np.argsort(acc.ravel())
    best_up = np.full(n * n, -1, np.int64)
    src = order[recvf[order] >= 0]
    best_up[recvf[src]] = src
    labf = lakelab.ravel()
    has_up = np.zeros(n * n, bool)
    up = recvf[rflat]
    has_up[up[up >= 0]] = True
    idx = np.nonzero(rflat)[0]
    heads = idx[~has_up[idx]]
    heads = heads[np.argsort(-acc.ravel()[heads])]   # biggest rivers claim their channel first
    visited = np.zeros(n * n, bool)
    accf = acc.ravel()
    lakef = lake.ravel()
    paths = []   # list of (points Nx2, acc N, ends_at_junction, start level)
    for h in heads:
        if visited[h]:
            continue
        cells = [h]
        visited[h] = True
        c = h
        junction = sea = False
        while True:
            d = recvf[c]
            if d < 0:
                sea = True
                break
            cells.append(d)
            if lakef[d] or not rflat[d]:
                break
            if visited[d]:
                junction = True
                break
            visited[d] = True
            c = d
        # A lake outlet: start the channel a little way inside the lake, at the lake's level.
        start = None
        u = best_up[h]
        if u >= 0 and lakef[u]:
            start = lakelevels[labf[u]]
            chain = []
            while u >= 0 and lakef[u] and len(chain) < 4:
                chain.append(u)
                u = best_up[u]
            cells = chain[::-1] + cells
        if len(cells) < 3:
            continue
        cells = np.array(cells)
        pts = np.stack([(cells % n + 0.5) * CELL, (cells // n + 0.5) * CELL], 1)
        a = accf[cells]
        if sea:   # run out past the coast
            dirv = pts[-1] - pts[-2]
            dirv /= np.linalg.norm(dirv) + 1e-9
            pts = np.vstack([pts, pts[-1] + dirv * 1800])
            a = np.append(a, a[-1])
        paths.append([pts, a, junction, start])
    # Smooth (Chaikin) and meander with a position-based offset field, then densify.
    out = []
    for pts, a, junction, start in paths:
        for _ in range(3):
            q = 0.75 * pts[:-1] + 0.25 * pts[1:]
            r = 0.25 * pts[:-1] + 0.75 * pts[1:]
            p2 = np.empty((len(q) * 2, 2))
            p2[0::2], p2[1::2] = q, r
            a2 = np.repeat(0.5 * (a[:-1] + a[1:]), 2)
            pts = np.vstack([pts[:1], p2, pts[-1:]])
            a = np.concatenate([a[:1], a2, a[-1:]])
        seg = np.linalg.norm(np.diff(pts, axis=0), axis=1)
        s = np.concatenate([[0], np.cumsum(seg)])
        m = max(2, int(s[-1] / 90))
        si = np.linspace(0, s[-1], m)
        pts = np.stack([np.interp(si, s, pts[:, 0]), np.interp(si, s, pts[:, 1])], 1)
        a = np.interp(si, s, a)
        off = np.stack([fbm(pts[:, 0], pts[:, 1], 2600, 3, 21), fbm(pts[:, 0], pts[:, 1], 2600, 3, 22)], 1)
        pts = pts + off * 230
        out.append([pts, a, junction, start])
    # Tributaries end exactly on the river they join.
    allp = np.vstack([p for p, _, _, _ in out])
    owner = np.concatenate([np.full(len(p), i) for i, (p, _, _, _) in enumerate(out)])
    tree = cKDTree(allp)
    for i, (p, a, junction, _) in enumerate(out):
        if junction:
            dist, k = tree.query(p[-1], k=8)
            for dd, kk in zip(dist, k):
                if owner[kk] != i and dd < 900:
                    p[-1] = allp[kk]
                    break
    # Water level: follow the ground downhill, never rising.
    verts, levels, widths, segs = [], [], [], []
    base = 0
    for p, a, _, start in out:
        h = base_height(p[:, 0], p[:, 1]) - 1.2
        if start is not None:
            # Inside the lake the surface is the lake's own level; it only drops after the outlet.
            r_, c_ = nearest_cell(p[:, 0], p[:, 1])
            inl = G["lakelab"][r_, c_] > 0
            first_out = np.argmax(~inl) if (~inl).any() else len(h)
            h[:first_out] = start
            h = np.minimum(h, start)
        lvl = np.minimum.accumulate(h)
        # Where a river runs into (or out of) a lake, its surface meets the lake's surface.
        r_, c_ = nearest_cell(p[:, 0], p[:, 1])
        lk = G["lakelab"][r_, c_]
        cz_, cx_ = coarse_coords(p[:, 0], p[:, 1])
        wl = np.clip(bilinear(G["lakeblur"], cz_, cx_) * 4, 0, 1)   # 1 at the lake, fading over ~2 km
        raised = np.where(lk > 0, np.maximum(lvl, G["lakelevel"][lk]), lvl)
        lvl = lvl + wl * (raised - lvl)
        lvl = np.maximum(lvl, SEA)
        t = np.clip((np.log(a) - math.log(900)) / (math.log(40000) - math.log(900)), 0, 1)
        w = 12 + 95 * t                                           # half width, m
        verts.append(p); levels.append(lvl); widths.append(w)
        k = np.arange(len(p) - 1) + base
        segs.append(np.stack([k, k + 1], 1))
        base += len(p)
    V = np.vstack(verts)
    L = np.concatenate(levels)
    W = np.concatenate(widths)
    S = np.vstack(segs)
    # Bucket segments by tile.
    margin = W.max() + 200
    buckets = {}
    a, b = V[S[:, 0]], V[S[:, 1]]
    lo = np.minimum(a, b) - margin
    hi = np.maximum(a, b) + margin
    for i in range(len(S)):
        for tz in range(max(0, int(lo[i, 1] // TILE_M)), min(TILES - 1, int(hi[i, 1] // TILE_M)) + 1):
            for tx in range(max(0, int(lo[i, 0] // TILE_M)), min(TILES - 1, int(hi[i, 0] // TILE_M)) + 1):
                buckets.setdefault(tz * TILES + tx, []).append(i)
    G["rV"], G["rL"], G["rW"], G["rS"] = V, L, W, S
    G["rB"] = {k: np.array(v) for k, v in buckets.items()}
    log(f"rivers: {len(out)} channels, {len(S)} segments, {sum(len(p) for p, _, _, _ in out) * 0.09:.0f} km")


# ------------------------------------------------------------------------------- tiles
def build_tile(tx, tz):
    i = np.arange(TILE_Q + 1) * SPACING
    X, Z = np.meshgrid(tx * TILE_M + i, tz * TILE_M + i)
    cz, cx = coarse_coords(X, Z)
    h = base_height(X, Z)
    water = np.zeros_like(h)

    # Biomes: nearest design cell after an organic warp, so borders interlock naturally.
    bx = X + 1300 * fbm(X, Z, 4200, 3, 31) + 260 * fbm(X, Z, 700, 2, 33)
    bz = Z + 1300 * fbm(X, Z, 4200, 3, 32) + 260 * fbm(X, Z, 700, 2, 34)
    r, c = nearest_cell(bx, bz)
    biome = G["bio"][r, c].astype(np.uint16)

    # Swamp: flat wet ground with scattered pools.
    sw = bilinear(G["swamp"], cz, cx)
    if sw.max() > 0.05:
        e = nd.map_coordinates(G["Ecoef"], [cz, cx], order=3, prefilter=False, mode="nearest")
        lvl = np.maximum(np.floor(e * 2) / 2, 0.5)
        p = 0.7 * fbm(X, Z, 900, 4, 41) + 0.3 * fbm(X, Z, 160, 2, 42)
        hs = lvl - 0.05 + 2.6 * p
        k = smoothstep(0.3, 0.7, sw)
        h = h * (1 - k) + hs * k
        pool = (sw > 0.5) & (h < lvl)
        water = np.where(pool, lvl, water)

    # Lakes.
    rn, cn = nearest_cell(X, Z)
    lab = G["lakelab"][rn, cn]
    if lab.any():
        lvl = G["lakelevel"][lab]
        core = smoothstep(0.35, 0.65, bilinear(G["lakecore"], cz, cx) + 0.25 * fbm(X, Z, 1400, 4, 52))
        bed = np.minimum(h, lvl - 1.5 - 4 * smoothstep(-0.2, 0.6, fbm(X, Z, 900, 3, 51)))
        h = h + (bed - h) * core
        wet = (lab > 0) & (h < lvl)
        water = np.where(wet, np.maximum(water, lvl), water)

    # Rivers.
    seg = G["rB"].get(tz * TILES + tx)
    if seg is not None:
        V, L, W, S = G["rV"], G["rL"], G["rW"], G["rS"]
        P = np.stack([X.ravel(), Z.ravel()], 1)
        best = np.full(len(P), 1e18)
        lvl = np.zeros(len(P))
        wid = np.zeros(len(P))
        for s in seg:
            a, b = S[s]
            pa, pb = V[a], V[b]
            ab = pb - pa
            t = np.clip(((P - pa) @ ab) / max(ab @ ab, 1e-9), 0, 1)
            d2 = ((P - (pa + t[:, None] * ab)) ** 2).sum(1)
            m = d2 < best
            best[m] = d2[m]
            lvl[m] = (L[a] + t[m] * (L[b] - L[a]))
            wid[m] = (W[a] + t[m] * (W[b] - W[a]))
        d = np.sqrt(best).reshape(h.shape)
        lvl = lvl.reshape(h.shape)
        wid = wid.reshape(h.shape)
        near = d < wid + 400
        depth = 1.6 + wid / 28
        bed = lvl - depth * (1 - np.clip(d / np.maximum(wid, 1), 0, 1) ** 2)
        bank = lvl + 0.35 + np.maximum(d - wid, 0) * 0.22
        carved = np.where(d < wid, np.minimum(h, bed), np.minimum(h, bank))
        h = np.where(near, carved, h)
        inriver = d < wid + 12
        water = np.where(inriver, np.maximum(water, lvl), water)

    # Sea.
    seaness = bilinear(G["sea"], cz, cx)
    ocean = (seaness > 0.01) & (h < SEA)
    water = np.where(ocean, np.maximum(water, SEA), water)
    biome = np.where(ocean & (h < -3), B_OCEAN, biome).astype(np.uint16)

    hq = np.clip(np.round((h - BASE) / QUANT), 0, QMAX).astype(np.uint16)
    wq = np.where(water > 0, np.clip(np.round((water - BASE) / QUANT), 1, QMAX), 0).astype(np.uint16)
    raw = delta_rows(hq).tobytes() + delta_rows(wq).tobytes() + delta_rows(biome).tobytes()
    flags = 1 if (biome != B_OCEAN).any() else 0
    return tx, tz, zlib.compress(raw, 9), flags, h, water, biome


def delta_rows(q):
    d = q.astype(np.int32)
    d[:, 1:] -= q[:, :-1].astype(np.int32)
    return (d & 0xFFFF).astype("<u2")


def _work(args):
    tx, tz = args
    r = build_tile(tx, tz)
    h, w, b = r[4], r[5], r[6]
    # 1/16 thumbnail for the preview image
    return r[:4] + (h[::16, ::16].copy(), w[::16, ::16].copy(), b[::16, ::16].copy())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--work", default="/tmp/island-work")
    ap.add_argument("--jobs", type=int, default=os.cpu_count())
    ap.add_argument("--tiles", help="x0,z0,x1,z1 inclusive (several separated by ';'): only build these tiles")
    ap.add_argument("--layout", default=os.path.join(HERE, "layout.py"))
    a = ap.parse_args()
    os.makedirs(a.work, exist_ok=True)
    npz = os.path.join(a.work, "world_draft.npz")
    log("designing the continent (continent_map.py)")
    subprocess.run([sys.executable, os.path.join(HERE, "continent_map.py"), a.layout, a.work], check=True)
    prepare(npz)

    ranges = [tuple(map(int, r.split(","))) for r in a.tiles.split(";")] if a.tiles else [(0, 0, TILES - 1, TILES - 1)]
    jobs = sorted({(tx, tz) for x0, z0, x1, z1 in ranges
                   for tz in range(max(z0, 0), min(z1, TILES - 1) + 1)
                   for tx in range(max(x0, 0), min(x1, TILES - 1) + 1)})
    log(f"building {len(jobs)} tiles with {a.jobs} workers")
    blobs = {}
    prev_h = np.full((TILES * 16 + 1, TILES * 16 + 1), BASE, np.float32)
    prev_w = np.zeros_like(prev_h)
    prev_b = np.zeros(prev_h.shape, np.uint8)
    t0 = time.time()
    with Pool(a.jobs) as pool:
        for k, (tx, tz, blob, flags, hs, ws, bs) in enumerate(pool.imap_unordered(_work, jobs, chunksize=4)):
            blobs[(tx, tz)] = (blob, flags)
            prev_h[tz * 16:tz * 16 + 17, tx * 16:tx * 16 + 17] = hs
            prev_w[tz * 16:tz * 16 + 17, tx * 16:tx * 16 + 17] = ws
            prev_b[tz * 16:tz * 16 + 17, tx * 16:tx * 16 + 17] = bs
            if (k + 1) % 500 == 0:
                el = time.time() - t0
                log(f"  {k + 1}/{len(jobs)} tiles, {el / (k + 1) * (len(jobs) - k - 1) / 60:.1f} min left")

    index = []
    offset = 64 + TILES * TILES * 16
    body = []
    for tz in range(TILES):
        for tx in range(TILES):
            if (tx, tz) in blobs:
                blob, flags = blobs[(tx, tz)]
                index.append(struct.pack("<QII", offset, len(blob), flags))
                body.append(blob)
                offset += len(blob)
            else:
                index.append(struct.pack("<QII", 0, 0, 0))
    header = b"MWP1" + struct.pack("<IIfIIddfffffI", 2, TILE_Q, SPACING, TILES, TILES, 0.0, 0.0,
                                   BASE, QUANT, SPAWN[0], SPAWN[1], SPAWN_YAW, 0)
    assert len(header) == 64
    with open(a.out, "wb") as f:
        f.write(header)
        f.write(b"".join(index))
        for b in body:
            f.write(b)
    log(f"wrote {a.out}: {offset / 1e6:.0f} MB, {len(blobs)} tiles")
    preview(os.path.splitext(a.out)[0] + "_preview.png", prev_h, prev_w, prev_b)
    import shutil
    for name in ("labeled.png", "terrain.png"):
        shutil.copy(os.path.join(a.work, name), os.path.splitext(a.out)[0] + "_map_" + name)


def preview(path, h, w, b):
    from PIL import Image
    col = np.array([(40, 70, 110), (232, 238, 242), (50, 100, 50), (178, 180, 98), (92, 116, 100),
                    (150, 90, 170), (222, 190, 120), (20, 145, 72), (124, 112, 100)], np.float32)
    img = col[b]
    gy, gx = np.gradient(h.astype(np.float32), 480.0)
    shade = np.clip(0.8 + (-gx - gy) * 3.0, 0.45, 1.3)
    img *= shade[..., None]
    img[w > 0] = (60, 120, 175)
    Image.fromarray(np.clip(img, 0, 255).astype(np.uint8)).save(path)
    log(f"wrote {path}")


if __name__ == "__main__":
    main()
