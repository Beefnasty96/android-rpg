#!/usr/bin/env python3
"""Build the Michigan world pack (.mwp) the engine streams from.

Pipeline:
  1. Download AWS Terrain Tiles (terrarium PNG, zoom 12, ~27 m) covering Michigan.
  2. Reproject to a 30 m grid in EPSG:3078 (NAD83 / Michigan Oblique Mercator).
  3. Water:
     - Great Lakes: flood fill below each lake's average surface level from a seed point.
     - Inland lakes and wide rivers: USGS NHD waterbody / area polygons.
     - Named rivers and creeks: USGS NHD flowlines, carved as narrow channels.
     Terrain under water is lowered so it never pokes through the surface.
  4. Cut into 256 x 256 quad tiles, delta + zlib compress, write the pack.

Usage:
  python3 build_world.py --work /path/to/workdir --nhd NHD_H_Michigan_State_GPKG.zip OUT.mwp

Pack format (little endian):
  char[4] "MWP1"; u32 version; u32 tileQuads; f32 spacing; u32 tilesX; u32 tilesZ;
  f64 originX; f64 originY        (EPSG:3078 metres of the north-west corner)
  f32 base; f32 quant             (height = base + q * quant)
  f32 spawnX; f32 spawnZ; f32 spawnYaw; u32 reserved
  then tilesX*tilesZ entries of { u64 offset; u32 size; u32 flags } (size 0 = no tile)
  then tile blobs: zlib( delta_rows(u16 height[(Q+1)^2]) + delta_rows(u16 water[(Q+1)^2]) )
  water value 0 = dry, else surface = base + q * quant.
Game coordinates: x = projX - originX (east), z = originY - projY (south), metres.
"""
import argparse
import concurrent.futures as cf
import io
import math
import os
import struct
import sys
import time
import urllib.request
import zlib

import numpy as np
from PIL import Image
import pyproj
import rasterio
from rasterio.features import rasterize
from rasterio.transform import Affine
from rasterio.warp import Resampling, reproject
import scipy.ndimage as nd

ZOOM = 12
LON_MIN, LON_MAX = -90.45, -82.35
LAT_MIN, LAT_MAX = 41.65, 48.35
CRS = "EPSG:3078"
SPACING = 30.0
TILE_Q = 256
BASE = -400.0
QUANT = 0.05

# Average surface elevations (m, IGLD85), an open-water seed point (lon, lat), and the
# lowest latitude the lake may reach (keeps Superior from spilling down the St. Marys River).
# Processed lowest lake first; each lake only floods samples no lower lake has claimed.
GREAT_LAKES = [
    ("Erie", 174.4, (-83.0, 41.8), None),
    ("St. Clair", 175.1, (-82.68, 42.47), None),
    ("Michigan", 176.4, (-87.0, 43.5), None),
    ("Huron", 176.4, (-82.6, 44.8), None),
    ("Superior", 183.4, (-87.5, 47.6), 46.40),
]
LAKE_TOLERANCE = 0.8  # some source tiles store Superior at 184.0, Huron at 177.0
SPAWN_LONLAT = (-86.0827, 44.8436)  # bluff above Lake Michigan near Empire / Sleeping Bear
SPAWN_YAW = math.radians(-65)

WEB_HALF = 20037508.342789244


def log(msg):
    print(f"[{time.strftime('%H:%M:%S')}] {msg}", flush=True)


def tile_range():
    n = 2 ** ZOOM
    def tx(lon): return (lon + 180) / 360 * n
    def ty(lat): return (1 - math.asinh(math.tan(math.radians(lat))) / math.pi) / 2 * n
    return int(tx(LON_MIN)), int(tx(LON_MAX)), int(ty(LAT_MAX)), int(ty(LAT_MIN))


def fetch_tiles(cache):
    x0, x1, y0, y1 = tile_range()
    os.makedirs(cache, exist_ok=True)
    jobs = [(x, y) for y in range(y0, y1 + 1) for x in range(x0, x1 + 1)]

    def get(xy):
        x, y = xy
        path = os.path.join(cache, f"{x}_{y}.png")
        if os.path.exists(path) and os.path.getsize(path) > 0:
            return
        url = f"https://s3.amazonaws.com/elevation-tiles-prod/terrarium/{ZOOM}/{x}/{y}.png"
        for attempt in range(5):
            try:
                data = urllib.request.urlopen(url, timeout=60).read()
                with open(path + ".tmp", "wb") as f:
                    f.write(data)
                os.replace(path + ".tmp", path)
                return
            except Exception:
                time.sleep(1 + attempt * 2)
        raise RuntimeError(f"failed {url}")

    log(f"fetching {len(jobs)} elevation tiles")
    with cf.ThreadPoolExecutor(48) as ex:
        for i, _ in enumerate(ex.map(get, jobs)):
            if i % 1000 == 0:
                log(f"  {i}/{len(jobs)}")
    return x0, x1, y0, y1


def mosaic(cache, x0, x1, y0, y1):
    w, h = (x1 - x0 + 1) * 256, (y1 - y0 + 1) * 256
    log(f"mosaic {w}x{h}")
    m = np.empty((h, w), np.float32)
    for y in range(y0, y1 + 1):
        for x in range(x0, x1 + 1):
            im = np.asarray(Image.open(os.path.join(cache, f"{x}_{y}.png")).convert("RGB"))
            im = im.astype(np.float32)
            m[(y - y0) * 256:(y - y0 + 1) * 256, (x - x0) * 256:(x - x0 + 1) * 256] = \
                im[..., 0] * 256 + im[..., 1] + im[..., 2] / 256 - 32768
    tile = 2 * WEB_HALF / 2 ** ZOOM
    px = tile / 256
    transform = Affine(px, 0, -WEB_HALF + x0 * tile, 0, -px, WEB_HALF - y0 * tile)
    return m, transform


def target_grid():
    tr = pyproj.Transformer.from_crs("EPSG:4326", CRS, always_xy=True)
    lons = np.concatenate([np.linspace(LON_MIN, LON_MAX, 200), np.full(200, LON_MAX),
                           np.linspace(LON_MAX, LON_MIN, 200), np.full(200, LON_MIN)])
    lats = np.concatenate([np.full(200, LAT_MAX), np.linspace(LAT_MAX, LAT_MIN, 200),
                           np.full(200, LAT_MIN), np.linspace(LAT_MIN, LAT_MAX, 200)])
    xs, ys = tr.transform(lons, lats)
    span = TILE_Q * SPACING
    ox = math.floor(min(xs) / span) * span
    oy = math.ceil(max(ys) / span) * span
    tiles_x = math.ceil((max(xs) - ox) / span)
    tiles_z = math.ceil((oy - min(ys)) / span)
    return ox, oy, tiles_x, tiles_z


def to_grid(ox, oy, lon, lat):
    tr = pyproj.Transformer.from_crs("EPSG:4326", CRS, always_xy=True)
    x, y = tr.transform(lon, lat)
    return (x - ox) / SPACING, (oy - y) / SPACING  # column, row


def great_lakes(H, ox, oy):
    water = np.zeros(H.shape, np.float32)
    tr = pyproj.Transformer.from_crs("EPSG:4326", CRS, always_xy=True)
    rows = None
    for name, level, (lon, lat), min_lat in GREAT_LAKES:
        c, r = to_grid(ox, oy, lon, lat)
        r, c = int(round(r)), int(round(c))
        if not (0 <= r < H.shape[0] and 0 <= c < H.shape[1]):
            log(f"  {name}: seed outside grid")
            continue
        log(f"  {name}: seed height {H[r, c]:.1f}, level {level}")
        mask = (H < level + LAKE_TOLERANCE) & (water == 0)
        if min_lat is not None:
            # Row of min_lat for every column (the projection is nearly north-up).
            if rows is None:
                rows = np.arange(H.shape[0], dtype=np.float32)[:, None]
            lons = np.linspace(LON_MIN - 1, LON_MAX + 1, 400)
            xs, ys = tr.transform(lons, np.full_like(lons, min_lat))
            cut = np.interp(np.arange(H.shape[1]) * SPACING + ox, xs, (oy - np.asarray(ys)) / SPACING)
            mask &= rows < cut[None, :].astype(np.float32)
        lab, _ = nd.label(mask)
        if lab[r, c] == 0:
            log(f"  {name}: seed is not below lake level, skipped")
            continue
        m = lab == lab[r, c]
        del lab, mask
        water[m] = level
        log(f"  {name}: {m.sum() * SPACING * SPACING / 1e6:.0f} km2")
    return water


def nhd_water(H, water, ox, oy, nhd_path):
    import geopandas as gpd
    import pyogrio
    shape = H.shape
    transform = Affine(SPACING, 0, ox, 0, -SPACING, oy)
    layers = {name.lower(): name for name, _ in pyogrio.list_layers(nhd_path)}

    def read(layer, where):
        name = layers[layer.lower()]
        gdf = gpd.read_file(nhd_path, layer=name, where=where, engine="pyogrio")
        return gdf.to_crs(CRS)

    # Lakes and reservoirs (Great Lakes and St. Clair come from the flood fill instead).
    # Each lake is handled in its own small window to keep memory low.
    log("  reading NHD waterbodies")
    wb = read("NHDWaterbody", "ftype IN (390, 436) AND areasqkm >= 0.004 AND areasqkm < 1000")
    log(f"  {len(wb)} lakes")
    covered = 0
    for i, geom in enumerate(wb.geometry):
        if geom is None or geom.is_empty:
            continue
        minx, miny, maxx, maxy = geom.bounds
        c0 = max(int((minx - ox) / SPACING) - 1, 0)
        c1 = min(int((maxx - ox) / SPACING) + 2, shape[1])
        r0 = max(int((oy - maxy) / SPACING) - 1, 0)
        r1 = min(int((oy - miny) / SPACING) + 2, shape[0])
        if c1 <= c0 or r1 <= r0:
            continue
        tf = Affine(SPACING, 0, ox + c0 * SPACING, 0, -SPACING, oy - r0 * SPACING)
        m = rasterize([(geom, 1)], out_shape=(r1 - r0, c1 - c0), transform=tf, fill=0,
                      dtype="uint8").astype(bool)
        hw = H[r0:r1, c0:c1]
        ww = water[r0:r1, c0:c1]
        m &= ww == 0
        if not m.any():
            continue
        level = float(np.median(hw[m]))
        ww[m] = level
        hw[m] = np.minimum(hw[m], level - 2.0)
        covered += int(m.sum())
        if i % 5000 == 0:
            log(f"    lake {i}/{len(wb)}")
    log(f"  lakes cover {covered * SPACING * SPACING / 1e6:.0f} km2")
    del wb

    def channels(gdf, filt, depth, rise, label):
        # Carve channels block by block; the floor comes from a local minimum filter.
        block, pad = 2048, 8
        total = 0
        sindex = gdf.sindex
        for r0 in range(0, shape[0], block):
            r1 = min(r0 + block, shape[0])
            a0, a1 = max(r0 - pad, 0), min(r1 + pad, shape[0])
            ytop, ybot = oy - a0 * SPACING, oy - a1 * SPACING
            hits = sindex.query(__import__("shapely").geometry.box(ox, ybot, ox + shape[1] * SPACING, ytop))
            if len(hits) == 0:
                continue
            tf = Affine(SPACING, 0, ox, 0, -SPACING, ytop)
            m = rasterize(((g, 1) for g in gdf.geometry.iloc[hits]), out_shape=(a1 - a0, shape[1]),
                          transform=tf, fill=0, dtype="uint8").astype(bool)
            hb = H[a0:a1]
            floor = nd.minimum_filter(hb, filt)
            wb_ = water[a0:a1]
            sel = m & (wb_ == 0)
            sel[: r0 - a0] = False
            sel[r1 - a0:] = False
            wb_[sel] = floor[sel] + rise
            hb[sel] = np.minimum(hb[sel], floor[sel] - depth)
            total += int(sel.sum())
        log(f"  {label}: {total * SPACING * SPACING / 1e6:.0f} km2")

    log("  reading NHD areas (wide rivers)")
    ar = read("NHDArea", "ftype = 460")
    if len(ar):
        channels(ar, 5, 1.5, 0.3, "wide rivers")
    del ar

    log("  reading NHD named flowlines")
    fl = read("NHDFlowline", "ftype = 460 AND gnis_name IS NOT NULL")
    log(f"  {len(fl)} named stream segments")
    if len(fl):
        channels(fl, 3, 1.0, 0.2, "named streams")


def delta_rows(q):
    d = q.astype(np.int32)
    d[:, 1:] = d[:, 1:] - d[:, :-1]
    return (d & 0xFFFF).astype("<u2")


def write_pack(path, H, water, ox, oy, tiles_x, tiles_z):
    tr = pyproj.Transformer.from_crs("EPSG:4326", CRS, always_xy=True)
    sx, sy = tr.transform(*SPAWN_LONLAT)
    spawn_x, spawn_z = sx - ox, oy - sy

    Q = TILE_Q
    hq = np.clip(np.round((H - BASE) / QUANT), 0, 65535).astype(np.uint16)
    wq = np.where(water > 0, np.clip(np.round((water - BASE) / QUANT), 1, 65535), 0).astype(np.uint16)
    blobs = []
    for tz in range(tiles_z):
        for tx in range(tiles_x):
            r0, c0 = tz * Q, tx * Q
            th = hq[r0:r0 + Q + 1, c0:c0 + Q + 1]
            tw = wq[r0:r0 + Q + 1, c0:c0 + Q + 1]
            if th.shape != (Q + 1, Q + 1):  # pad the last row/column of tiles
                th = np.pad(th, ((0, Q + 1 - th.shape[0]), (0, Q + 1 - th.shape[1])), mode="edge")
                tw = np.pad(tw, ((0, Q + 1 - tw.shape[0]), (0, Q + 1 - tw.shape[1])), mode="edge")
            blobs.append(zlib.compress(delta_rows(th).tobytes() + delta_rows(tw).tobytes(), 9))
        log(f"  packed row {tz + 1}/{tiles_z}")

    header = b"MWP1" + struct.pack("<IIfIIddfffffI", 1, Q, SPACING, tiles_x, tiles_z,
                                   ox, oy, BASE, QUANT, spawn_x, spawn_z, SPAWN_YAW, 0)
    index_size = tiles_x * tiles_z * 16
    offset = len(header) + index_size
    index = bytearray()
    for b in blobs:
        index += struct.pack("<QII", offset, len(b), 0)
        offset += len(b)
    with open(path, "wb") as f:
        f.write(header)
        f.write(index)
        for b in blobs:
            f.write(b)
    log(f"wrote {path}: {offset / 1e6:.0f} MB, {tiles_x}x{tiles_z} tiles, spawn ({spawn_x:.0f}, {spawn_z:.0f})")


def preview(path, H, water):
    step = 16
    h = H[::step, ::step]
    w = water[::step, ::step]
    g = np.clip((h - 170) / 300, 0, 1)
    img = np.stack([g * 200 + 40, g * 180 + 60, g * 120 + 30], -1)
    img[w > 0] = [40, 80, 170]
    Image.fromarray(img.astype(np.uint8)).save(path)
    log(f"preview {path}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--work", required=True)
    ap.add_argument("--nhd", help="NHD_H_Michigan_State_GPKG.zip (or extracted .gpkg)")
    a = ap.parse_args()
    os.makedirs(a.work, exist_ok=True)

    x0, x1, y0, y1 = fetch_tiles(os.path.join(a.work, f"terrarium{ZOOM}"))
    src, src_tf = mosaic(os.path.join(a.work, f"terrarium{ZOOM}"), x0, x1, y0, y1)
    ox, oy, tiles_x, tiles_z = target_grid()
    rows, cols = tiles_z * TILE_Q + 1, tiles_x * TILE_Q + 1
    log(f"reprojecting to {cols}x{rows} at {SPACING} m ({tiles_x}x{tiles_z} tiles)")
    H = np.empty((rows, cols), np.float32)
    reproject(src, H, src_transform=src_tf, src_crs="EPSG:3857",
              dst_transform=Affine(SPACING, 0, ox, 0, -SPACING, oy), dst_crs=CRS,
              resampling=Resampling.bilinear, num_threads=4)
    del src

    log("Great Lakes")
    water = great_lakes(H, ox, oy)
    gl = water > 0
    H[gl] = np.minimum(H[gl], water[gl] - 1.0)
    if a.nhd:
        path = a.nhd
        if path.endswith(".zip"):
            import zipfile
            with zipfile.ZipFile(path) as z:
                name = next(n for n in z.namelist() if n.endswith(".gpkg"))
                path = os.path.join(a.work, os.path.basename(name))
                if not os.path.exists(path):
                    log(f"extracting {name}")
                    z.extract(name, a.work)
                    os.replace(os.path.join(a.work, name), path)
        log("NHD inland water")
        nhd_water(H, water, ox, oy, path)

    preview(os.path.splitext(a.out)[0] + "_preview.png", H, water)
    write_pack(a.out, H, water, ox, oy, tiles_x, tiles_z)


if __name__ == "__main__":
    sys.exit(main())
