#!/usr/bin/env python3
"""The island continent's large-scale design: coastline, elevation, climate, rivers, lakes and
biomes on a 1200 x 1200 grid of 700 m cells (an 840 km square).

Usage: python3 continent_map.py layout.py OUT_DIR
Writes OUT_DIR/world_draft.npz (read by build_island.py) plus terrain.png and labeled.png
map images. The look of the world is set by layout.py: shapes, mountain ranges, regions.
Everything is seeded, so the same layout always gives the same continent."""
import heapq, math, sys, os
import numpy as np
import scipy.ndimage as nd
from PIL import Image, ImageDraw, ImageFont

if len(sys.argv) < 3:
    sys.exit(__doc__)

L = {}
exec(open(sys.argv[1]).read(), L)
SEED = L['SEED']
OUT = sys.argv[2]
os.makedirs(OUT, exist_ok=True)
N = 1200            # grid cells per side
CELL = 0.7          # km per cell  -> 840 km frame
LAND_KM2 = 250_000
rng = np.random.default_rng(SEED)
yy, xx = np.mgrid[0:N, 0:N].astype(np.float32) / N   # 0..1, y=0 north


def noise(scale, octaves=6, persist=0.5, seed_off=0):
    r = np.random.default_rng(SEED * 101 + seed_off)
    out = np.zeros((N, N), np.float32); amp = 1.0; tot = 0
    for o in range(octaves):
        n = max(2, int(scale * 2 ** o))
        g = r.standard_normal((n + 3, n + 3)).astype(np.float32)
        z = nd.zoom(g, (N + 3 * N / n) / (n + 3), order=3)[:N, :N]
        out += amp * z; tot += amp; amp *= persist
    out /= tot
    return (out - out.mean()) / (out.std() + 1e-6)


def ridged(scale, octaves=6, seed_off=0):
    r = np.random.default_rng(SEED * 131 + seed_off)
    out = np.zeros((N, N), np.float32); amp = 1.0; tot = 0
    for o in range(octaves):
        n = max(2, int(scale * 2 ** o))
        g = r.standard_normal((n + 3, n + 3)).astype(np.float32)
        z = nd.zoom(g, (N + 3 * N / n) / (n + 3), order=3)[:N, :N]
        z = 1 - np.abs(z / (z.std() + 1e-6)) * 0.7
        out += amp * np.clip(z, 0, 1) ** 2; tot += amp; amp *= 0.5
    return out / tot


def curve_dist(pts):
    """Distance (0..1 units) from each cell to a polyline."""
    d = np.full((N, N), 9.0, np.float32)
    for (x0, y0), (x1, y1) in zip(pts[:-1], pts[1:]):
        vx, vy = x1 - x0, y1 - y0; L2 = vx * vx + vy * vy
        t = np.clip(((xx - x0) * vx + (yy - y0) * vy) / L2, 0, 1)
        d = np.minimum(d, np.hypot(xx - (x0 + t * vx), yy - (y0 + t * vy)))
    return d


# ---------------- continent shape ----------------
wx = noise(3, 5, seed_off=1) * 0.035
wy = noise(3, 5, seed_off=2) * 0.035
X, Y = xx + wx, yy + wy
# designed silhouette: union of blobs (north lobe, main body, southern lobe, east hook, west cape)
blobs = L['BLOBS']
shape = np.zeros((N, N), np.float32)
for cx, cy, rx, ry, w in blobs:
    shape = np.maximum(shape, w * (1 - ((X - cx) / rx) ** 2 - ((Y - cy) / ry) ** 2))
for cx, cy, rx, ry, w in L.get('CUTS', []):   # inland seas / bays
    shape -= w * np.clip(1 - ((X - cx) / rx) ** 2 - ((Y - cy) / ry) ** 2, 0, None)
coast = shape + 0.13 * noise(5, 6, 0.55, seed_off=3) + 0.05 * noise(18, 4, seed_off=4)
# a few offshore islands
for cx, cy, r in L['ISLANDS']:
    coast = np.maximum(coast, 0.25 * (1 - ((X - cx) ** 2 + (Y - cy) ** 2) / r ** 2) + 0.15 * noise(12, 3, seed_off=5))
edge = np.minimum.reduce([xx, 1 - xx, yy, 1 - yy])
coast -= 2.0 * np.clip(0.07 - edge, 0, None) / 0.07
target = LAND_KM2 / (CELL * CELL)
thr = np.sort(coast.ravel())[::-1][int(target)]
land = coast > thr
# remove specks, fill tiny holes (keep real lakes later via hydrology)
lab, nl = nd.label(land)
sizes = nd.sum(land, lab, range(1, nl + 1))
land = np.isin(lab, 1 + np.nonzero(sizes > 400)[0])
land = nd.binary_fill_holes(land) | land
dcoast = nd.distance_transform_edt(land) * CELL           # km inland
dsea = nd.distance_transform_edt(~land) * CELL            # km offshore

# ---------------- elevation (metres) ----------------
H = np.zeros((N, N), np.float32)
H += np.minimum(dcoast, 120) * 2.2                         # general rise inland
H += 90 * (noise(6, 6, seed_off=10) + 1)                    # rolling hills
ds = np.full((N, N), 9.0, np.float32)
for i, (pts, h, w) in enumerate(L['RANGES']):
    d_ = curve_dist(pts); ds = np.minimum(ds, d_)
    H += h * np.exp(-(d_ / w) ** 2) * (0.15 + ridged(8, 6, seed_off=11 + 7 * i) ** 1.5)
for i, (cx, cy, sx, r, h) in enumerate(L['MASSIFS']):
    dn = np.hypot((xx - cx) / sx, yy - cy)
    H += h * np.exp(-(dn / r) ** 2) * (0.2 + ridged(10, 6, seed_off=12 + 7 * i) ** 1.5)
for cx, cy, h in L['VOLCANOES']:
    dv = np.hypot(xx - cx, yy - cy)
    H += (h * np.exp(-(dv / 0.025) ** 2) + 300 * np.exp(-(dv / 0.06) ** 2)) * (0.6 + 0.6 * ridged(20, 4, seed_off=15))
# eastern sunken basin (mushroom forest) with hilly rim
BX, BY, BR = L['BASIN']
db = np.hypot((X - BX) / 1.1, Y - BY) * (1 + 0.12 * noise(4, 3, seed_off=16))
rim = np.exp(-((db - BR) / 0.02) ** 2)
H += 700 * rim * (0.5 + ridged(14, 5, seed_off=13))
H -= 120 * np.clip(1 - db / BR, 0, 1) ** 0.6
SWX, SWY, SWR = L['SWAMP']
xx0, yy0 = xx, yy
xx, yy = X, Y
out_d = curve_dist(L['OUTLET'])
xx, yy = xx0, yy0
H *= 1 - np.exp(-(out_d / 0.012) ** 2) * np.where(db > BR * 0.8, 0.85, L.get('BASIN_CARVE', 0.3))
# low swampy delta plain on the south-east coast
dsw = np.hypot(xx - SWX, yy - SWY)
H *= 1 - 0.75 * np.exp(-(dsw / (0.75 * SWR)) ** 2)
# central plains: flatten the interior east of the spine
for cx, cy, sx, r in L['PLAINS']:
    dp = np.hypot((xx - cx) / sx, yy - cy)
    H = H - 0.45 * (H - 220) * np.exp(-(dp / r) ** 2) * (ds > 0.06)
H = np.maximum(H, 2)
H[~land] = 0
# beaches: ease the first few km of coast
H[land] *= np.clip(dcoast[land] / 6, 0.15, 1)
H[land] = np.maximum(H[land], 1.5)
ocean_depth = -np.minimum(dsea * 12, 200) - np.maximum(dsea - 20, 0) * 25
ocean_depth += 25 * noise(10, 4, seed_off=14)
ocean_depth = np.minimum(np.maximum(ocean_depth, -3500), -2)

# ---------------- hydrology: priority flood + flow accumulation ----------------
Hc = (H + 0.0).astype(np.float64)
filled = np.where(land, np.inf, 0.0)
visited = ~land.copy()
heap = []
edge = land & nd.binary_dilation(~land)
for r, c in zip(*np.nonzero(edge)):
    filled[r, c] = Hc[r, c]; visited[r, c] = True
    heapq.heappush(heap, (Hc[r, c], r, c))
D8 = [(-1, 0), (1, 0), (0, -1), (0, 1), (-1, -1), (-1, 1), (1, -1), (1, 1)]
recv = np.full((N, N), -1, np.int64)   # flat index of downstream cell
while heap:
    h, r, c = heapq.heappop(heap)
    for dr, dc in D8:
        rr, cc = r + dr, c + dc
        if 0 <= rr < N and 0 <= cc < N and not visited[rr, cc]:
            visited[rr, cc] = True
            nh = max(Hc[rr, cc], h + 1e-3)
            filled[rr, cc] = nh
            recv[rr, cc] = r * N + c
            heapq.heappush(heap, (nh, rr, cc))
# ---------------- climate ----------------
lat = yy                                                   # 0 north .. 1 south
temp = L['T0'] + L['T1'] * lat - 6.5 * H / 1000 + 2 * noise(4, 3, seed_off=20)
temp += 3 * np.exp(-dcoast / 40) * (lat < 0.5)             # maritime mildness in the north
# moisture: westerly winds sweep west->east carrying ocean moisture, dumping it on slopes
moist = np.zeros((N, N), np.float32)
m = np.full(N, 1.0, np.float32)
Hs = nd.gaussian_filter(H, 6)
for c in range(N):
    col_land = land[:, c]
    m = np.where(col_land, m, np.minimum(m + 0.08, 1.0))
    rise = np.maximum(Hs[:, c] - Hs[:, c - 1], 0) if c else 0
    p = m * (0.004 + rise * 0.0028)
    moist[:, c] = p * 60 + m * 0.6
    m = np.maximum(m - p, 0.03)
moist = nd.gaussian_filter(moist, 10)
moist /= np.percentile(moist[land], 95)
moist += 0.25 * np.exp(-dcoast / 40)                        # sea breeze on all coasts
moist += 1.0 * np.clip((lat - L['TROPIC_LAT']) / 0.08, 0, 1)            # tropical belt rains (trade winds)
moist += 0.6 * np.exp(-(dsw / (0.8 * SWR)) ** 2)                    # delta wetness
moist += 0.15 * noise(5, 4, seed_off=21)
moist += 0.45 * np.exp(-dcoast / 70) * np.clip((L['WET_WEST_X'] - xx) / 0.05, 0, 1)     # wet windward west coast
moist += 0.6 * np.exp(-((lat - L['BOREAL_LAT']) / 0.08) ** 2)               # boreal forest belt
for cx, cy, r, amt in L.get('MOIST', []):
    moist += amt * np.exp(-(np.hypot(X - cx, Y - cy) / r) ** 2)

lake = land & (filled - Hc > 10.0 + 120 * np.clip(0.45 - moist, 0, None))
lake = nd.binary_opening(lake, iterations=1)
lab, nl = nd.label(lake)
sizes = nd.sum(lake, lab, range(1, nl + 1))
lake = np.isin(lab, 1 + np.nonzero(sizes > 25)[0])


# ---------------- biomes ----------------
B_OCEAN, B_ARCTIC, B_FOREST, B_PLAINS, B_SWAMP, B_MUSH, B_DESERT, B_JUNGLE, B_MOUNT = range(9)
NAMES = ["Ocean", "Arctic", "Forest", "Plains", "Swamp", "Mushroom forest", "Desert", "Jungle", "Mountains"]
bio = np.full((N, N), B_FOREST, np.uint8)
bio[(moist < 0.48) & (temp > 4)] = B_PLAINS
bio[(moist < 0.34) & (temp > 13)] = B_DESERT
bio[(temp > 21) & (moist > 0.55)] = B_JUNGLE
bio[(H < 260) & (np.hypot(X - SWX, (Y - SWY) * 1.1) < SWR)] = B_SWAMP
basin = (db < BR * 1.05)
bio[basin] = B_MUSH
bio[(temp < 1.5) & (lat + 0.035 * noise(4, 4, seed_off=30) < L['ARCTIC_LAT'])] = B_ARCTIC
mount = (H > 1100) | ((H > 900) & (nd.gaussian_filter(H, 2) - nd.gaussian_filter(H, 12) > 120))
bio[mount & (temp >= -4)] = B_MOUNT
bio[mount & (temp < -4) & (lat + 0.035 * noise(4, 4, seed_off=30) < L['ARCTIC_LAT'])] = B_ARCTIC     # glaciated peaks read as arctic
# smooth region edges into cohesive regions (majority filter)
for _ in range(2):
    counts = np.stack([nd.uniform_filter((bio == k).astype(np.float32), 9) for k in range(9)])
    bio = counts.argmax(0).astype(np.uint8)
bio[~land] = B_OCEAN
bio[land & (bio == B_OCEAN)] = B_FOREST

# rivers from flow accumulation over the filled surface (rain-weighted)
order = np.argsort(-filled, axis=None)
acc = (moist.clip(0.1, 2) * land).ravel().astype(np.float64)
rv = recv.ravel()
for i in order:
    j = rv[i]
    if j >= 0:
        acc[j] += acc[i]
acc = acc.reshape(N, N)
river = land & (acc > 900) & ~lake

np.savez_compressed(f"{OUT}/world_draft.npz", H=H, ocean=ocean_depth, land=land, lake=lake, filled=filled.astype(np.float32), recv=recv, dcoast=dcoast,
                    river=river, acc=acc, bio=bio, temp=temp, moist=moist)

# ---------------- render ----------------
COL = {B_OCEAN: (40, 70, 110), B_ARCTIC: (232, 238, 242), B_FOREST: (50, 100, 50), B_PLAINS: (178, 180, 98),
       B_SWAMP: (92, 116, 100), B_MUSH: (150, 90, 170), B_DESERT: (222, 190, 120), B_JUNGLE: (20, 145, 72),
       B_MOUNT: (124, 112, 100)}
pal = np.array([COL[k] for k in range(9)], np.float32)
img = pal[bio]
# tint by elevation a bit
img *= (0.88 + 0.22 * np.clip(H / 1500, 0, 1))[..., None]
# hillshade
gy, gx = np.gradient(nd.gaussian_filter(H, 0.8), CELL * 1000)
ex = 18.0
nx, ny, nz = -gx * ex, -gy * ex, np.ones_like(gx)
nl_ = np.sqrt(nx * nx + ny * ny + nz * nz)
lx, ly, lz = -0.6, -0.6, 0.55
shade = np.clip((nx * lx + ny * ly + nz * lz) / nl_ / math.sqrt(lx * lx + ly * ly + lz * lz), 0, 1)
shade = 0.55 + 0.6 * (shade - 0.6)
img[land] *= np.clip(shade[land], 0.35, 1.25)[..., None]
# ocean shading by depth
od = np.clip(-ocean_depth / 2500, 0, 1) ** 0.5
oc = np.stack([70 - 45 * od, 130 - 75 * od, 165 - 60 * od], -1)
shelf = (~land) & (dsea < 4)
oc[shelf] = oc[shelf] * 0.6 + np.array([110, 175, 190]) * 0.4
img[~land] = oc[~land]
water_col = np.array([60, 120, 175], np.float32)
img[lake] = water_col
rw = river.copy()
rw |= nd.binary_dilation(river & (acc > 3000))
rw |= nd.binary_dilation(river & (acc > 12000), iterations=2)
img[rw & land] = water_col
# coastline
coastline = land & nd.binary_dilation(~land)
img[coastline] = img[coastline] * 0.5
img = np.clip(img, 0, 255).astype(np.uint8)
base = Image.fromarray(img)
base.save(f"{OUT}/terrain.png")

# labeled version
lbl = base.copy()
d = ImageDraw.Draw(lbl)
F = "/usr/share/fonts/truetype/dejavu/"
def font(name, size):
    try:
        return ImageFont.truetype(F + name, size)
    except OSError:  # fonts missing (e.g. a bare CI machine): small built-in font
        return ImageFont.load_default()
fbig = font("DejaVuSerif-Bold.ttf", 26)
fsm = font("DejaVuSans.ttf", 17)
fsm2 = font("DejaVuSerif-Bold.ttf", 20)
ftitle = font("DejaVuSerif-Bold.ttf", 34)
def label(txt, x, y, f=fbig, fill=(255, 255, 255)):
    d.text((x * N, y * N), txt, font=f, fill=fill, anchor="mm", stroke_width=3, stroke_fill=(20, 20, 20))
REGIONS = L['REGIONS']
for t, x, y in REGIONS:
    label(t, x, y, fsm2 if t in L['MID_LABELS'] else fbig)
for t, x, y in L["SMALL_LABELS"]:
    label(t, x, y, fsm, (210, 230, 255))
d.text((30, 30), L['TITLE'], font=ftitle, fill=(255, 255, 255), stroke_width=3, stroke_fill=(10, 10, 10))
d.text((30, 74), "Land area about 250,000 km2 (same as Michigan)  -  840 km frame", font=fsm, fill=(225, 225, 225), stroke_width=2, stroke_fill=(10, 10, 10))
# legend
lx0, ly0 = 18, N - 18 - 9 * 28
d.rectangle([lx0 - 8, ly0 - 10, lx0 + 210, N - 10], fill=(20, 24, 30))
for i, k in enumerate([B_ARCTIC, B_MOUNT, B_FOREST, B_PLAINS, B_SWAMP, B_MUSH, B_DESERT, B_JUNGLE]):
    yy0 = ly0 + i * 28
    d.rectangle([lx0, yy0, lx0 + 22, yy0 + 20], fill=COL[k])
    d.text((lx0 + 32, yy0 + 10), NAMES[k], font=fsm, fill=(235, 235, 235), anchor="lm")
d.line([(lx0 + 2, N - 34), (lx0 + 2 + 30, N - 34)], fill=(60, 120, 175), width=4)
d.text((lx0 + 40, N - 34), "Rivers & lakes", font=fsm, fill=(235, 235, 235), anchor="lm")
# scale bar 100 km
px = 100 / CELL
sx, sy = N - 40 - px, N - 40
d.rectangle([sx, sy, sx + px, sy + 8], fill=(255, 255, 255), outline=(0, 0, 0))
d.rectangle([sx, sy, sx + px / 2, sy + 8], fill=(20, 20, 20))
d.text((sx + px / 2, sy - 14), "100 km", font=fsm, fill=(255, 255, 255), anchor="mm", stroke_width=2, stroke_fill=(0, 0, 0))
# compass
d.text((N - 50, 50), "N", font=ftitle, fill=(255, 255, 255), anchor="mm", stroke_width=3, stroke_fill=(0, 0, 0))
d.polygon([(N - 50, 72), (N - 60, 100), (N - 50, 92), (N - 40, 100)], fill=(255, 255, 255))
lbl.save(f"{OUT}/labeled.png")

# stats
area = {NAMES[k]: int((bio == k).sum() * CELL * CELL) for k in range(1, 9)}
print("land km2", int(land.sum() * CELL * CELL), "lakes km2", int(lake.sum() * CELL * CELL))
for k, v in area.items():
    print(f"  {k:16s} {v:7d} km2  {100 * v / (land.sum() * CELL * CELL):4.1f}%")
print("max elev", int(H.max()), "river cells", int(river.sum()))
