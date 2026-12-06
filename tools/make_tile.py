#!/usr/bin/env python3
"""Build a terrain tile for the game from real elevation data.

Downloads AWS Terrain Tiles (terrarium encoding, which merges USGS 3DEP /
SRTM elevation), finds lakes as large perfectly flat areas, and writes the
binary .mtl file the engine loads.

Usage: python3 make_tile.py OUT.mtl [--lat 44.88 --lon -86.02 --zoom 12 --tiles 4]

File format (little endian):
  char[4] "MTL1"; u32 width; u32 height; f32 metersPerSample; f32 baseHeight;
  f32 spawnX; f32 spawnZ; f32 spawnYaw; f32 reserved
  u16 height[width*height]   meters = baseHeight + v * 0.05
  u16 water[width*height]    0 = dry, else water surface = baseHeight + v * 0.05
World X points east, Z points south, origin at the tile centre.
"""
import argparse, io, math, struct, urllib.request

import numpy as np
from PIL import Image
import scipy.ndimage as nd

SCALE = 0.05


def fetch(z, x, y):
    url = f"https://s3.amazonaws.com/elevation-tiles-prod/terrarium/{z}/{x}/{y}.png"
    data = urllib.request.urlopen(url, timeout=60).read()
    im = np.asarray(Image.open(io.BytesIO(data)).convert("RGB")).astype(np.float32)
    return im[..., 0] * 256 + im[..., 1] + im[..., 2] / 256 - 32768


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--lat", type=float, default=44.88)   # Sleeping Bear Dunes, MI
    ap.add_argument("--lon", type=float, default=-86.02)
    ap.add_argument("--zoom", type=int, default=12)
    ap.add_argument("--tiles", type=int, default=4)
    a = ap.parse_args()

    n = 2 ** a.zoom
    fx = (a.lon + 180) / 360 * n
    fy = (1 - math.asinh(math.tan(math.radians(a.lat))) / math.pi) / 2 * n
    x0, y0 = int(fx) - a.tiles // 2 + 1, int(fy) - a.tiles // 2 + 1
    size = 256 * a.tiles
    H = np.zeros((size, size), np.float32)
    for j in range(a.tiles):
        for i in range(a.tiles):
            H[j*256:(j+1)*256, i*256:(i+1)*256] = fetch(a.zoom, x0 + i, y0 + j)
    mpp = 40075016.7 * math.cos(math.radians(a.lat)) / (n * 256)

    # Lakes: connected regions that are flat to within 15 cm over a 5x5 window.
    flat = (nd.maximum_filter(H, 5) - nd.minimum_filter(H, 5)) < 0.15
    lab, count = nd.label(flat)
    sizes = nd.sum(flat, lab, range(1, count + 1))
    level = np.zeros_like(H)
    for i, s in enumerate(sizes):
        if s >= 150:
            m = lab == i + 1
            level[m] = np.median(H[m]) + 0.3
    # Grow water one sample onto the shore so the surface meets the land.
    grown = nd.grey_dilation(level, size=3)
    level = np.where(level > 0, level, np.where(grown > H, grown, 0))
    water = level > 0

    # Spawn: highest dry point within 3 km of the big lake, facing the lake.
    big = lab == (np.argmax(sizes) + 1)
    dist = nd.distance_transform_edt(~big) * mpp
    cand = np.where((~water) & (dist < 3000) & (dist > 200), H, -1e9)
    sy, sx = np.unravel_index(np.argmax(cand), cand.shape)
    ly, lx = np.argwhere(big)[np.argmin(np.hypot(*(np.argwhere(big) - [sy, sx]).T))]
    yaw = math.atan2(lx - sx, -(ly - sy))
    half = (size - 1) * mpp / 2

    base = float(np.floor(H.min()))
    hq = np.clip(np.round((H - base) / SCALE), 0, 65535).astype("<u2")
    wq = np.where(water, np.clip(np.round((level - base) / SCALE), 1, 65535), 0).astype("<u2")
    with open(a.out, "wb") as f:
        f.write(b"MTL1")
        f.write(struct.pack("<IIffffff", size, size, mpp, base,
                            sx * mpp - half, sy * mpp - half, yaw, 0.0))
        f.write(hq.tobytes())
        f.write(wq.tobytes())
    print(f"{a.out}: {size}x{size} @ {mpp:.2f} m, heights {H.min():.0f}-{H.max():.0f} m, "
          f"water {water.mean()*100:.0f}%, spawn px ({sx},{sy}) yaw {math.degrees(yaw):.0f}")


if __name__ == "__main__":
    main()
