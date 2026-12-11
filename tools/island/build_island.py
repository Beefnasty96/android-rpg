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
       - inland water about as plentiful as Michigan's: a dense, branching stream network
         (routed over a lightly roughened copy of the design surface so streams gather
         instead of running in parallel) and ~9,000 ponds and small lakes; the desert keeps
         a single river
       - a biome id for every sample, with organic, noisy borders between regions
  3. Tiles are delta + zlib compressed into the pack.

Usage:
  python3 build_island.py OUT.mwp [--work DIR] [--jobs N] [--tiles x0,z0,x1,z1]

Pack format (little endian), version 3:
  char[4] "MWP1"; u32 version=3; u32 tileQuads; f32 spacing; u32 tilesX; u32 tilesZ;
  f64 originX; f64 originY        (unused for the island: 0, 0)
  f32 base; f32 quant             (height = base + q * quant)
  f32 spawnX; f32 spawnZ; f32 spawnYaw; u32 reserved
  then tilesX*tilesZ entries of { u64 offset; u32 size; u32 flags } (size 0 = no tile)
  then tile blobs: zlib( delta_rows(u16 height) + delta_rows(u16 water) + delta_rows(u16 biome) ),
  each (Q+1)^2 samples. water 0 = dry, else surface = base + q * quant.
  biome ids: 0 ocean, 1 arctic, 2 forest, 3 plains, 4 swamp, 5 mushroom forest, 6 desert,
  7 jungle, 8 mountains (keep in sync with engine/biome.h). Version 3 packs the biome u16 as
  bits 0-3 biome, bit 4 settlement clearing, bits 5-7 road code, bits 8-15 road signed distance
  (see build_tile). The overview stores plain biome ids.
Sea level is 0 m, but the sea surface is stored one step above it (+0.09 m), because a
stored 0 means "dry".
Game coordinates: x east, z south, metres from the north-west corner of the map.
"""
import argparse
import json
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
    G["dcoast"] = dcoast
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
    # Distance from the shore inside each lake (design cells, 700 m), for its depth.
    G["lakedist"] = nd.gaussian_filter(nd.distance_transform_edt(lab > 0).astype(np.float32), 1.0)
    G["lakelevel"] = levels
    log(f"design grid {n}x{n}: {nl} lakes")
    recv, acc, flat = stream_routing(H, land, lake, lab, levels, d["moist"], n, bio)
    build_rivers(land, lake, recv, acc, filled, n, lab, levels, bio, flat)
    prepare_roads()


def stream_routing(H, land, lake, lab, levels, moist, n, bio):
    """Flow directions for the stream network. The design surface is smooth, so plain
    steepest-descent routing makes long parallel streams on every even slope. A few tens of
    metres of rolling noise gives the water hollows to gather in, so streams branch like real
    ones. Lakes stay flat at their own level."""
    import heapq
    yy, xx = np.mgrid[0:n, 0:n] * CELL
    S = H + 22 * fbm(xx.astype(np.float64), yy.astype(np.float64), 7000, 4, 71) \
          + 8 * fbm(xx.astype(np.float64), yy.astype(np.float64), 2100, 2, 72)
    S = np.where(lab > 0, levels[lab], S)
    # Across flat ground (hollows, lake shores) each step costs a little more where this
    # field is high, so water gathers into winding channels instead of straight parallel lines.
    cost = 0.02 + 0.3 * (0.5 + 0.5 * fbm(xx.astype(np.float64), yy.astype(np.float64), 3000, 3, 73))
    filled = np.where(land, np.inf, 0.0)
    visited = ~land.copy()
    heap = []
    edge = land & nd.binary_dilation(~land)
    for r, c in zip(*np.nonzero(edge)):
        filled[r, c] = S[r, c]
        visited[r, c] = True
        heap.append((S[r, c], r, c))
    heapq.heapify(heap)
    recv = np.full((n, n), -1, np.int64)
    D8 = [(-1, 0), (1, 0), (0, -1), (0, 1), (-1, -1), (-1, 1), (1, -1), (1, 1)]
    while heap:
        h, r, c = heapq.heappop(heap)
        for dr, dc in D8:
            rr, cc = r + dr, c + dc
            if 0 <= rr < n and 0 <= cc < n and not visited[rr, cc]:
                visited[rr, cc] = True
                nh = max(S[rr, cc], h + cost[rr, cc])
                filled[rr, cc] = nh
                recv[rr, cc] = r * n + c
                heapq.heappush(heap, (nh, rr, cc))
    order = np.argsort(-filled, axis=None)
    # Michigan-like: every biome but the desert gets enough rain for a dense stream network.
    rain = np.where(bio == B_DESERT, 0.1, moist.clip(0.6, 2))
    acc = (rain * land).ravel().astype(np.float64)
    rv = recv.ravel()
    for i in order:
        j = rv[i]
        if j >= 0:
            acc[j] += acc[i]
    acc = acc.reshape(n, n)
    log("stream routing done")
    return recv, acc, filled - S > 0.5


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
RIVER_ACC = 5         # design cells (0.49 km2 each) draining into a cell before it carries a stream
BIG_ACC = 40000       # drainage of the widest rivers


HUG_OFFSETS = None


def build_rivers(land, lake, recv, acc, filled, n, lakelab, lakelevels, bio, flat):
    # Streams about as dense as Michigan's (one every few km), except the desert, which gets
    # exactly one river: the longest one that crosses it.
    global HUG_OFFSETS
    HUG_OFFSETS = [dy * n + dx for dy in range(-2, 3) for dx in range(-2, 3) if (dy, dx) != (0, 0)]
    river = land & (acc > RIVER_ACC) & ~lake
    desert = bio == B_DESERT
    main = np.zeros(n * n, bool)
    desf, accf_, recvf_ = desert.ravel(), acc.ravel(), recv.ravel()
    best = (0, -1)
    for c in np.nonzero(desf & (accf_ > 200))[0]:      # the longest run of real river across the sand
        L, q = 0, c
        while q >= 0 and desf[q]:
            L += 1
            q = recvf_[q]
        if L > best[0]:
            best = (L, c)
    q = best[1]
    while q >= 0 and desf[q]:
        main[q] = True
        q = recvf_[q]
    river &= ~desert | main.reshape(n, n)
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
    # No stream springs up on flat filled-in ground (they would run in parallel lines there);
    # streams from higher ground still cross it.
    heads = heads[~flat.ravel()[heads]]
    heads = heads[np.argsort(-acc.ravel()[heads])]   # biggest rivers claim their channel first
    visited = np.zeros(n * n, bool)
    accf = acc.ravel()
    lakef = lake.ravel()
    paths = []   # list of (points Nx2, acc N, ends_at_junction, start level)
    owner_cell = np.full(n * n, -1, np.int64)
    for h in heads:
        if visited[h]:
            continue
        cells = [h]
        visited[h] = True
        c = h
        junction = sea = into_lake = False
        while True:
            d = recvf[c]
            if d < 0:
                sea = True
                break
            cells.append(d)
            if lakef[d]:
                into_lake = True
                break
            if not rflat[d]:
                break
            if visited[d]:
                junction = True
                break
            visited[d] = True
            c = d
        # On an even slope, neighbouring cells drain side by side in straight parallel lines.
        # Keep only the strongest of such a bundle: drop a stream that hugs one already laid.
        # (A tributary may run beside the river it joins only for its last few cells.)
        tgt = owner_cell[cells[-1]] if junction else -2
        hug = 0
        for k, q in enumerate(cells[:-2]):
            near_end = k >= len(cells) - 6
            for o in HUG_OFFSETS:
                nb = q + o
                if 0 <= nb < n * n and owner_cell[nb] >= 0 and not (near_end and owner_cell[nb] == tgt):
                    hug += 1
                    break
        if hug >= 2:
            for q in cells[:-1] if junction else cells:
                visited[q] = False
            continue
        for q in cells[:-1] if junction else cells:
            owner_cell[q] = len(paths)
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
        paths.append([pts, a, junction, start, not (sea or junction or into_lake)])
    # Smooth (Chaikin) and meander with a position-based offset field, then densify.
    out = []
    for pts, a, junction, start, dead in paths:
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
        out.append([pts, a, junction, start, dead])
    # Tributaries end exactly on the river they join.
    allp = np.vstack([o[0] for o in out])
    owner = np.concatenate([np.full(len(o[0]), i) for i, o in enumerate(out)])
    first = np.concatenate([[0], np.cumsum([len(o[0]) for o in out])])
    tree = cKDTree(allp)
    target = [None] * len(out)
    for i, (p, a, junction, _, _) in enumerate(out):
        if junction:
            dist, k = tree.query(p[-1], k=8)
            for dd, kk in zip(dist, k):
                if owner[kk] != i and dd < 900:
                    p[-1] = allp[kk]
                    target[i] = (owner[kk], kk - first[owner[kk]])
                    break
    # A small stream must not saw a gorge through a ridge its coarse path crosses: it starts
    # below the last spot where it would have to dig deep. A tributary whose junction is
    # cut away with that goes too, so no stream ever ends in mid air.
    trim = np.zeros(len(out), np.int64)
    drop = np.zeros(len(out), bool)
    for i, (p, a, junction, start, _) in enumerate(out):
        t = np.clip((np.log(a) - math.log(RIVER_ACC)) / (math.log(BIG_ACC) - math.log(RIVER_ACC)), 0, 1)
        if t.max() < 0.45 and start is None:
            ground = base_height(p[:, 0], p[:, 1])
            r_, c_ = nearest_cell(p[:, 0], p[:, 1])
            limit = 60 if (G["bio"][r_, c_] == B_MOUNT).mean() > 0.5 else 28   # gorges in the mountains
            deep = np.nonzero(ground - np.minimum.accumulate(ground) > limit)[0]
            if len(deep):
                trim[i] = deep[-1] + 1
            drop[i] = len(p) - trim[i] < 12
        if out[i][4]:
            # Ends without reaching the sea, a lake or another river: only fine where it runs
            # out into the desert sand.
            r_, c_ = nearest_cell(p[-1:, 0], p[-1:, 1])
            if G["bio"][r_[0], c_[0]] != B_DESERT:
                drop[i] = True
    for i in range(len(out)):   # parents come before their tributaries
        if out[i][2]:
            tg = target[i]
            if tg is None or drop[tg[0]] or tg[1] < trim[tg[0]]:
                drop[i] = True
    # Water level: follow the ground downhill, never rising.
    verts, levels, widths, segs = [], [], [], []
    base = 0
    kept = 0
    path_levels = {}
    for i, (p, a, junction, start, dead) in enumerate(out):
        if drop[i]:
            continue
        p, a = p[trim[i]:], a[trim[i]:]
        t = np.clip((np.log(a) - math.log(RIVER_ACC)) / (math.log(BIG_ACC) - math.log(RIVER_ACC)), 0, 1)
        ground = base_height(p[:, 0], p[:, 1])
        kept += 1
        h = ground - 1.2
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
        target_l = np.where(lk > 0, G["lakelevel"][lk], lvl)
        lvl = lvl + wl * (target_l - lvl)
        # A tributary's surface eases into the river it joins over its last ~600 m, so
        # there is no sudden step in the water where they meet.
        tg = target[i]
        if junction and tg is not None and tg[0] in path_levels:
            tl = path_levels[tg[0]]
            main_l = tl[int(np.clip(tg[1] - trim[tg[0]], 0, len(tl) - 1))]
            n = min(7, len(lvl) - 1)
            ramp = np.clip((np.arange(len(lvl)) - (len(lvl) - 1 - n)) / max(n, 1), 0, 1)
            lvl = lvl + ramp * (main_l - lvl[-1])
        lvl = np.maximum(lvl, SEA)
        path_levels[i] = lvl
        w = 17 + 90 * t           # half width, m (30 m samples: narrower creeks would break up)
        if dead:
            # Runs out into the desert sands: narrow away to nothing over the last ~2 km.
            fade = np.clip((len(w) - 1 - np.arange(len(w))) / 22.0, 0, 1)
            w = w * fade - 14 * (1 - fade)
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
    G["rTree"] = cKDTree(V)
    log(f"rivers: {kept} channels, {len(S)} segments, {len(V) * 0.09:.0f} km")




# ------------------------------------------------------------------------------- roads
# Roads and settlement spots come from roads.json (tools/island/roads/export_roads.py).
# Each road chain's control points are smoothed into a curve. Every terrain sample near a
# road stores its signed distance from the centre line and the road's half width; the game
# draws the road surface from those, and the ground is levelled across the road.
ROADS_JSON = os.path.join(HERE, "roads.json")
ROAD_HALF = {1: 1.5, 2: 2.5, 3: 3.0, 4: 4.0}   # track, regional road, mountain pass, Crown road (metres)
ROAD_CODE = {1: 1, 2: 2, 3: 3, 4: 4}           # stored in bits 5-7 of the sample's region field
ROAD_NEAR = 45.0      # samples this close to a road store its distance (covers every quad it crosses)
ROAD_LEVEL = 14.0     # the ground is eased to the road's height this far beyond its edge


def chaikin(pts, it=3):
    for _ in range(it):
        if len(pts) < 3:
            return pts
        q = [pts[0]]
        for a, b in zip(pts[:-1], pts[1:]):
            q.append(0.75 * a + 0.25 * b)
            q.append(0.25 * a + 0.75 * b)
        q.append(pts[-1])
        pts = np.array(q)
    return pts


def prepare_roads():
    if not os.path.exists(ROADS_JSON):
        G["roadB"], G["setl"] = {}, np.zeros((0, 3))
        G["roadTree"] = None
        return
    R = json.load(open(ROADS_JSON))
    A, B, T = [], [], []
    for r in R["roads"]:
        p = chaikin(np.array(r["pts"], np.float64), 3)
        # densify to <= 40 m segments
        q = [p[0]]
        for a, b in zip(p[:-1], p[1:]):
            n = max(1, int(np.ceil(np.hypot(*(b - a)) / 40.0)))
            for k in range(1, n + 1):
                q.append(a + (b - a) * k / n)
        q = np.array(q)
        A.append(q[:-1]); B.append(q[1:]); T.append(np.full(len(q) - 1, r["tier"]))
    A, B, T = np.vstack(A), np.vstack(B), np.concatenate(T)
    lo = np.minimum(A, B) - ROAD_NEAR - 5
    hi = np.maximum(A, B) + ROAD_NEAR + 5
    buckets = {}
    for i in range(len(A)):
        for tz in range(max(0, int(lo[i, 1] // TILE_M)), min(TILES - 1, int(hi[i, 1] // TILE_M)) + 1):
            for tx in range(max(0, int(lo[i, 0] // TILE_M)), min(TILES - 1, int(hi[i, 0] // TILE_M)) + 1):
                buckets.setdefault(tz * TILES + tx, []).append(i)
    G["roadA"], G["roadBv"], G["roadT"] = A, B, T
    G["roadB"] = {k: np.array(v) for k, v in buckets.items()}
    G["roadTree"] = cKDTree(np.vstack([A, B[-1:]]))
    G["setl"] = np.array([(s["x"], s["z"], s["r"]) for s in R["settlements"]], np.float64)
    G["setlTree"] = cKDTree(G["setl"][:, :2])
    # Spawn on the Crown road just outside Mossbridge (the seat next to the old lakeside
    # spawn), facing the town, so the first view shows a road leading into a settlement.
    global SPAWN, SPAWN_YAW
    for st in R["settlements"]:
        if st.get("name") == "Mossbridge":
            mid = (A + B) / 2
            d = np.hypot(mid[:, 0] - st["x"], mid[:, 1] - st["z"])
            ok = np.nonzero((T == 4) & (d > st["r"] + 250) & (d < st["r"] + 1500))[0]
            ok = ok[np.argsort(d[ok])]
            # Not where a lake floods the ground (the game would start you swimming).
            dry = []
            for i in ok:
                r_, c_ = nearest_cell(np.array([mid[i, 0]]), np.array([mid[i, 1]]))
                lk = G["lakelab"][r_[0], c_[0]]
                if lk == 0 or base_height(mid[i:i + 1, 0], mid[i:i + 1, 1])[0] > G["lakelevel"][lk] + 2:
                    dry.append(i)
            if dry:
                i = dry[0]
                SPAWN = (float(mid[i, 0]), float(mid[i, 1]))
                SPAWN_YAW = math.atan2(st["x"] - mid[i, 0], -(st["z"] - mid[i, 1]))
                log(f"spawn on the road near Mossbridge: {SPAWN[0]:.0f}, {SPAWN[1]:.0f}")
    km = np.hypot(*(B - A).T).sum() / 1000
    log(f"roads: {len(A)} segments, {km:.0f} km; {len(G['setl'])} settlements")


def surface_height(X, Z):
    """The ground a road is laid on: the base terrain, or in the swamp the drained level of the
    swamp (a raised causeway just above its pools)."""
    h = base_height(X, Z)
    cz, cx = coarse_coords(X, Z)
    sw = bilinear(G["swamp"], cz, cx)
    if sw.max() > 0.05:
        e = nd.map_coordinates(G["Ecoef"], [cz, cx], order=3, prefilter=False, mode="nearest")
        lvl = np.maximum(np.floor(e * 2) / 2, 0.5)
        k = smoothstep(0.3, 0.7, sw)
        h = h * (1 - k) + (lvl + 0.6) * k
    return h


def apply_roads(X, Z, h, tx, tz):
    """Levels the ground along roads. Returns (h, signed distance, half width) per sample;
    half width 0 = no road within ROAD_NEAR."""
    shape = h.shape
    sd = np.full(shape, ROAD_NEAR + 20.0)
    hw = np.zeros(shape)
    seg = G["roadB"].get(tz * TILES + tx)
    if seg is None:
        return h, sd, hw
    A, B, T = G["roadA"][seg], G["roadBv"][seg], G["roadT"][seg]
    best = np.full(shape, 1e18)
    cxs = np.zeros(shape)
    czs = np.zeros(shape)
    x0, z0 = tx * TILE_M, tz * TILE_M
    N = TILE_Q + 1
    for a, b, t in zip(A, B, T):
        w = ROAD_HALF[int(t)]
        reach = ROAD_NEAR + 2
        i0 = max(0, int((min(a[0], b[0]) - reach - x0) // SPACING))
        i1 = min(N, int((max(a[0], b[0]) + reach - x0) // SPACING) + 2)
        j0 = max(0, int((min(a[1], b[1]) - reach - z0) // SPACING))
        j1 = min(N, int((max(a[1], b[1]) + reach - z0) // SPACING) + 2)
        if i0 >= i1 or j0 >= j1:
            continue
        px = X[j0:j1, i0:i1] - a[0]
        pz = Z[j0:j1, i0:i1] - a[1]
        ab = b - a
        L2 = max(ab @ ab, 1e-9)
        u = np.clip((px * ab[0] + pz * ab[1]) / L2, 0, 1)
        ex, ez = px - u * ab[0], pz - u * ab[1]
        d = np.sqrt(ex * ex + ez * ez)
        # Wider roads win where two meet, so a track never cuts a stripe across a Crown road.
        key = d - w
        cur = best[j0:j1, i0:i1]
        m = key < cur
        if not m.any():
            continue
        cur[m] = key[m]
        side = np.sign(ab[0] * pz - ab[1] * px)
        side[side == 0] = 1
        sd[j0:j1, i0:i1][m] = (side * d)[m]
        hw[j0:j1, i0:i1][m] = w
        cxs[j0:j1, i0:i1][m] = (a[0] + u * ab[0])[m]
        czs[j0:j1, i0:i1][m] = (a[1] + u * ab[1])[m]
    near = np.abs(sd) < ROAD_NEAR
    hw = np.where(near, hw, 0.0)
    d = np.abs(sd)
    lev = near & (d < hw + ROAD_LEVEL)
    if lev.any():
        hc = surface_height(cxs[lev], czs[lev])
        k = 1 - smoothstep(hw[lev] + 1.5, hw[lev] + ROAD_LEVEL, d[lev])
        h = h.copy()
        h[lev] = h[lev] + (hc - h[lev]) * k
    return h, sd, hw


def clearings(X, Z):
    """True where a settlement will stand: trees and bushes are left out there."""
    S = G["setl"]
    if len(S) == 0:
        return np.zeros(X.shape, bool)
    cx, cz = X.mean(), Z.mean()
    idx = G["setlTree"].query_ball_point([cx, cz], TILE_M * 0.75 + 1000)
    out = np.zeros(X.shape, bool)
    edge = 1 + 0.18 * fbm(X, Z, 260, 3, 61)
    for i in idx:
        sx, sz, r = S[i]
        out |= np.hypot(X - sx, Z - sz) < r * edge
    return out

# ------------------------------------------------------------------------------- tiles
# ------------------------------------------------------------------------------- ponds
POND_CELL = 3000.0     # one candidate pond per 3 km square: ~10,000 ponds and small lakes,
                       # about what Michigan has (11,000 lakes over 2 ha)
POND_CHANCE = {B_ARCTIC: 0.9, B_FOREST: 0.85, B_PLAINS: 0.6, B_SWAMP: 0.7, B_MUSH: 0.85,
               B_DESERT: 0.0, B_JUNGLE: 0.65, B_MOUNT: 0.6}
POND_RMAX = 650.0
POND_REACH = 2000.0    # farthest a pond's bowl can reach from its centre


def pond_at(ix, iz):
    """The pond of candidate square (ix, iz), or None. A pure function of the square."""
    hs = [_hash(np.int64(ix), np.int64(iz), 900 + k) / 4294967296.0 for k in range(5)]
    cxp = (ix + 0.15 + 0.7 * hs[0]) * POND_CELL
    czp = (iz + 0.15 + 0.7 * hs[1]) * POND_CELL
    rr, cc = nearest_cell(np.array([cxp]), np.array([czp]))
    b = int(G["bio"][rr[0], cc[0]])
    if hs[2] > POND_CHANCE.get(b, 0.0):
        return None
    cz, cx = coarse_coords(np.array([cxp]), np.array([czp]))
    if bilinear(G["sea"], cz, cx)[0] > 0 or G["dcoast"][rr[0], cc[0]] < 3:
        return None
    if bilinear(G["lakeblur"], cz, cx)[0] > 0.02:
        return None
    # Mostly ponds, some small lakes: radius 70 m .. 650 m, small ones far more common.
    r = 70.0 * math.exp(hs[3] ** 2.2 * math.log(POND_RMAX / 70.0))
    if b == B_SWAMP:
        r *= 1.4
    if b == B_MOUNT:
        r *= 1.8
    ang = np.linspace(0, 2 * np.pi, 28, endpoint=False)
    rx, rz = cxp + 1.35 * r * np.cos(ang), czp + 1.35 * r * np.sin(ang)
    rim = base_height(rx, rz)
    lvl = rim.min() - 0.4
    rise = rim.max() - lvl
    steep_ok = 90 + 0.1 * r if b == B_MOUNT else 30 + 0.06 * r     # mountain tarns sit in steep bowls
    if rise > steep_ok or lvl < 3:
        return None           # too steep a slope to hold water, or too close to sea level
    # The uphill side is dug back into a gentle bowl that reaches out until it meets the slope.
    rho_max = 1.0 + (rise + 1.0) / (0.12 * r)
    dr, _ = G["rTree"].query([cxp, czp])
    if dr < r * rho_max * 1.35 + 150:
        return None           # keep clear of streams
    if G.get("roadTree") is not None:
        if G["roadTree"].query([cxp, czp])[0] < r * rho_max * 1.35 + 80:
            return None       # keep roads dry
        ds, k = G["setlTree"].query([cxp, czp])
        if ds < r * rho_max * 1.35 + G["setl"][k, 2] + 100:
            return None       # and settlement spots
    return cxp, czp, r, lvl, hs[4], rho_max


def add_ponds(X, Z, h, water, tx, tz):
    x0, z0 = tx * TILE_M, tz * TILE_M
    ix0 = int((x0 - POND_REACH) // POND_CELL)
    ix1 = int((x0 + TILE_M + POND_REACH) // POND_CELL)
    iz0 = int((z0 - POND_REACH) // POND_CELL)
    iz1 = int((z0 + TILE_M + POND_REACH) // POND_CELL)
    N = TILE_Q + 1
    for iz in range(iz0, iz1 + 1):
        for ix in range(ix0, ix1 + 1):
            pd = pond_at(ix, iz)
            if pd is None:
                continue
            cxp, czp, r, lvl, seed, rho_max = pd
            reach = r * rho_max * 1.35
            i0 = max(0, int((cxp - reach - x0) // SPACING))
            i1 = min(N, int((cxp + reach - x0) // SPACING) + 2)
            j0 = max(0, int((czp - reach - z0) // SPACING))
            j1 = min(N, int((czp + reach - z0) // SPACING) + 2)
            if i0 >= i1 or j0 >= j1:
                continue
            xs, zs = X[j0:j1, i0:i1], Z[j0:j1, i0:i1]
            # Irregular outline: the radius wobbles with position.
            wob = 1 + 0.32 * fbm(xs, zs, max(r * 1.6, 150), 3, 61 + int(seed * 1000))
            rho = np.hypot(xs - cxp, zs - czp) / (r * wob)
            depth = min(3.0 + r / 30, 20.0)     # ponds 4-5 m deep, small lakes up to 20 m
            bed = lvl - depth * np.clip(1 - rho * rho, 0, 1) - 0.15
            dd = np.maximum(rho - 1, 0) * r
            bank = lvl + 0.25 + dd * 0.05 + dd * dd * (0.07 / (r * (rho_max - 1)))   # flat shore, steeper back
            hh = h[j0:j1, i0:i1]
            carved = np.where(rho < 1, np.minimum(hh, bed), np.minimum(hh, bank))
            hh = np.where(rho < rho_max, carved, hh)
            h[j0:j1, i0:i1] = hh
            wet = (rho < 1.1) & (hh < lvl)
            water[j0:j1, i0:i1] = np.where(wet, np.maximum(water[j0:j1, i0:i1], lvl), water[j0:j1, i0:i1])
    return h, water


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

    h, road_sd, road_hw = apply_roads(X, Z, h, tx, tz)
    # Every sample of a quad the road crosses (up to ~21 m from its centre at 30 m spacing).
    on_road = (road_hw > 0) & (np.abs(road_sd) < road_hw + 22)
    clear = clearings(X, Z)

    h, water = add_ponds(X, Z, h, water, tx, tz)

    # Lakes.
    rn, cn = nearest_cell(X, Z)
    lab = G["lakelab"][rn, cn]
    if lab.any():
        lvl = G["lakelevel"][lab]
        core = smoothstep(0.35, 0.65, bilinear(G["lakecore"], cz, cx) + 0.25 * fbm(X, Z, 1400, 4, 52))
        # Shelving down from the shore to deep water in the middle (up to ~45 m in big lakes).
        dist = bilinear(G["lakedist"], cz, cx)
        deep = np.minimum(3 + 9 * dist, 45) * (0.8 + 0.4 * smoothstep(-0.4, 0.6, fbm(X, Z, 1800, 3, 51)))
        bed = np.minimum(h, lvl - 2.5 - deep)
        h = h + (bed - h) * core
        # Roads stay dry: where one runs along or across a lake it rides on a causeway just
        # above the water (the lake fills low ground up to its level, which can reach past the
        # shore of the design map).
        h = np.where(on_road & (lab > 0) & (h < lvl + 0.4), lvl + 0.4, h)
        wet = (lab > 0) & (h < lvl)
        water = np.where(wet, np.maximum(water, lvl), water)

    # Rivers.
    seg = G["rB"].get(tz * TILES + tx)
    if seg is not None:
        V, L, W, S = G["rV"], G["rL"], G["rW"], G["rS"]
        x0, z0 = tx * TILE_M, tz * TILE_M
        N = TILE_Q + 1
        best = np.full((N, N), 1e18)
        lvl = np.zeros((N, N))
        wid = np.full((N, N), -1e9)
        for s in seg:
            a, b = S[s]
            pa, pb = V[a], V[b]
            reach = max(W[a], W[b]) + 420
            i0 = max(0, int((min(pa[0], pb[0]) - reach - x0) // SPACING))
            i1 = min(N, int((max(pa[0], pb[0]) + reach - x0) // SPACING) + 2)
            j0 = max(0, int((min(pa[1], pb[1]) - reach - z0) // SPACING))
            j1 = min(N, int((max(pa[1], pb[1]) + reach - z0) // SPACING) + 2)
            if i0 >= i1 or j0 >= j1:
                continue
            px = X[j0:j1, i0:i1] - pa[0]
            pz = Z[j0:j1, i0:i1] - pa[1]
            ab = pb - pa
            t = np.clip((px * ab[0] + pz * ab[1]) / max(ab @ ab, 1e-9), 0, 1)
            d2 = (px - t * ab[0]) ** 2 + (pz - t * ab[1]) ** 2
            w_ = W[a] + t * (W[b] - W[a])
            # Nearest channel wins, measured from its bank, so a creek never cuts into a river.
            cur = best[j0:j1, i0:i1]
            m = (np.sqrt(d2) - w_) < (np.sqrt(cur) - wid[j0:j1, i0:i1])
            cur[m] = d2[m]
            lvl[j0:j1, i0:i1][m] = (L[a] + t[m] * (L[b] - L[a]))
            wid[j0:j1, i0:i1][m] = w_[m]
        d = np.sqrt(best)
        wid = np.where(wid < -1e8, 0, wid)
        near = d < wid + 400
        depth = 2.5 + wid / 9           # streams ~4 m deep, big rivers ~14 m
        bed = lvl - depth * (1 - np.clip(d / np.maximum(wid, 1), 0, 1) ** 2)
        bank = lvl + 0.35 + np.maximum(d - wid, 0) * 0.22
        carved = np.where(d < wid, np.minimum(h, bed), np.minimum(h, bank))
        # Where the river runs along a slope, the ground beside it can be lower than the
        # water: build a low bank there (sloping away outward) so the water stays in its bed.
        inland = (lvl > SEA + 1.0) & (bilinear(G["lakecore"], cz, cx) < 0.02) & (wid > 0)
        levee = lvl + 0.4 - np.maximum(d - wid - 15, 0) * 0.2
        carved = np.where(inland & (d >= wid) & (d < wid + 60), np.maximum(carved, levee), carved)
        # Where a road crosses, the river runs over a shallow, paved ford (bridges come later).
        carved = np.where(on_road & (d < wid + 30), np.maximum(carved, np.minimum(h, lvl - 0.45)), carved)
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
    # Region field (version 3): bits 0-3 region id, bit 4 settlement clearing, bits 5-7 road
    # code (0 none, 1 track, 2 regional road, 3 pass, 4 Crown road), bits 8-15 signed distance
    # from the road's centre line in half metres + 128.
    code = np.zeros(h.shape, np.uint16)
    for t, c in ROAD_CODE.items():
        code[road_hw == ROAD_HALF[t]] = c
    sdq = np.clip(np.round(road_sd * 2) + 128, 0, 255).astype(np.uint16)
    sdq[code == 0] = 0
    field = biome | (clear & (biome != B_OCEAN)).astype(np.uint16) << 4 | code << 5 | sdq << 8
    raw = delta_rows(hq).tobytes() + delta_rows(wq).tobytes() + delta_rows(field).tobytes()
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
    with open(a.out, "wb") as f:
        f.write(make_header(0))
        f.write(b"".join(index))
        for b in body:
            f.write(b)
        append_overview(f, prev_h, prev_w, prev_b)
    log(f"wrote {a.out}: {os.path.getsize(a.out) / 1e6:.0f} MB, {len(blobs)} tiles")
    preview(os.path.splitext(a.out)[0] + "_preview.png", prev_h, prev_w, prev_b)
    import shutil
    for name in ("labeled.png", "terrain.png"):
        shutil.copy(os.path.join(a.work, name), os.path.splitext(a.out)[0] + "_map_" + name)


def make_header(overview_offset):
    header = b"MWP1" + struct.pack("<IIfIIddfffffI", 3, TILE_Q, SPACING, TILES, TILES, 0.0, 0.0,
                                   BASE, QUANT, SPAWN[0], SPAWN[1], SPAWN_YAW, overview_offset)
    assert len(header) == 64
    return header


def append_overview(f, h, w, b):
    """Whole-island overview (every 16th sample, 480 m) for drawing the far distance when
    flying. Stored at the end of the pack; the header's last field points at it.
      char[4] "OVR1"; u32 step (samples); u32 width; u32 height; u32 compressed size;
      zlib( u16 height[h][w] + u16 water[h][w] (0 = dry) + u16 region[h][w] ), same quantisation."""
    off = f.tell()
    assert off < 2 ** 32
    hq = np.clip(np.round((h - BASE) / QUANT), 0, QMAX).astype("<u2")
    wq = np.where(w > 0, np.clip(np.round((w - BASE) / QUANT), 1, QMAX), 0).astype("<u2")
    raw = hq.tobytes() + wq.tobytes() + b.astype("<u2").tobytes()
    z = zlib.compress(raw, 9)
    f.write(b"OVR1" + struct.pack("<IIII", 16, h.shape[1], h.shape[0], len(z)))
    f.write(z)
    f.seek(0)
    f.write(make_header(off))
    f.seek(0, 2)
    log(f"overview {h.shape[1]}x{h.shape[0]}: {len(z) / 1e6:.1f} MB")


def preview(path, h, w, b):
    from PIL import Image
    col = np.array([(40, 70, 110), (232, 238, 242), (50, 100, 50), (178, 180, 98), (92, 116, 100),
                    (150, 90, 170), (222, 190, 120), (20, 145, 72), (124, 112, 100)], np.float32)
    img = col[b]
    gy, gx = np.gradient(h.astype(np.float32), 480.0)
    shade = np.clip(0.8 + (-gx - gy) * 3.0, 0.45, 1.3)
    img *= shade[..., None]
    img[w > 0] = (60, 120, 175)
    im = Image.fromarray(np.clip(img, 0, 255).astype(np.uint8))
    if os.path.exists(ROADS_JSON):
        from PIL import ImageDraw
        R = json.load(open(ROADS_JSON))
        dr = ImageDraw.Draw(im)
        px = 480.0   # metres per preview pixel
        col = {1: (120, 80, 40), 2: (170, 70, 30), 3: (230, 150, 40), 4: (220, 30, 30)}
        for r in sorted(R["roads"], key=lambda r: r["tier"]):
            dr.line([(x / px, z / px) for x, z in r["pts"]], fill=col[r["tier"]], width=2 if r["tier"] == 4 else 1)
        for st in R["settlements"]:
            x, z, rr = st["x"] / px, st["z"] / px, max(1.5, st["r"] / px)
            dr.ellipse([x - rr, z - rr, x + rr, z + rr], fill=(255, 255, 255))
    im.save(path)
    log(f"wrote {path}")


if __name__ == "__main__":
    main()
