#!/usr/bin/env python3
"""Turns the road and settlement plan (plan.json, made by plan.py -> passes.py -> mountain.py on
the 700 m design grid) into tools/island/roads.json for build_island.py.

Roads: every path is a chain of design cells. Shared cells are merged into one network, cut
into chains between junctions, and each chain gets the highest tier of the paths that use it
(so a Crown road and a track sharing a stretch become one Crown road). Chains are simplified
to control points in metres; build_island.py smooths them into curves.

Usage: python3 export_roads.py plan.json ../roads.json world_draft.npz
(world_draft.npz from continent_map.py: simplified roads are kept clear of lakes.)"""
import json, sys, math
from collections import defaultdict

CELL = 700.0
TIER = {'track': 1, 'm-track': 1, 'regional': 2, 'm-regional': 2, 'pass': 3, 'main': 4}
P = json.load(open(sys.argv[1]))
import numpy as np, scipy.ndimage as nd
_lake = np.load(sys.argv[3])['lake']
DLAKE = nd.distance_transform_edt(~_lake) * CELL / 1000.0   # km from the nearest design lake cell


def clear_of_lakes(a, b):
    n = max(2, int(math.hypot(b[0] - a[0], b[1] - a[1]) / 100))
    for k in range(n + 1):
        x = a[0] + (b[0] - a[0]) * k / n; z = a[1] + (b[1] - a[1]) * k / n
        if DLAKE[min(1199, int(z / CELL)), min(1199, int(x / CELL))] < 1.0:
            return False
    return True

# ---- merge paths into a graph of cells
etier = {}
for lvl, p in P['paths']:
    t = TIER[lvl]
    for a, b in zip(p[:-1], p[1:]):
        a, b = tuple(a), tuple(b)
        if a == b:
            continue
        k = (min(a, b), max(a, b))
        etier[k] = max(etier.get(k, 0), t)
adj = defaultdict(set)
for a, b in etier:
    adj[a].add(b); adj[b].add(a)
# Diagonal shortcuts make little triangles where two paths meet; drop a diagonal edge when both
# corner cells it skips are already joined to its ends.
for (a, b) in list(etier):
    if abs(a[0] - b[0]) == 1 and abs(a[1] - b[1]) == 1:
        for c in ((a[0], b[1]), (b[0], a[1])):
            if c in adj[a] and c in adj[b]:
                etier.pop((a, b), None); adj[a].discard(b); adj[b].discard(a)
                break
nodes = {n for n in adj if len(adj[n]) != 2}
seen = set()
chains = []
def walk(start, nxt):
    ch = [start, nxt]; seen.add((min(start, nxt), max(start, nxt)))
    prev, cur = start, nxt
    while cur not in nodes:
        n2 = [n for n in adj[cur] if n != prev]
        if not n2: break
        prev, cur = cur, n2[0]
        k = (min(prev, cur), max(prev, cur))
        if k in seen: break
        seen.add(k); ch.append(cur)
    return ch
for n in list(nodes) + list(adj):
    for m in adj[n]:
        if (min(n, m), max(n, m)) not in seen:
            chains.append(walk(n, m))
# split chains where the tier changes
out = []
for ch in chains:
    tiers = [etier[(min(a, b), max(a, b))] for a, b in zip(ch[:-1], ch[1:])]
    s = 0
    for i in range(1, len(tiers) + 1):
        if i == len(tiers) or tiers[i] != tiers[s]:
            out.append((tiers[s], ch[s:i + 1])); s = i

def dp(pts, tol):
    if len(pts) < 3: return pts
    (x0, y0), (x1, y1) = pts[0], pts[-1]
    dx, dy = x1 - x0, y1 - y0; L = math.hypot(dx, dy) or 1e-9
    dm, im = -1, 0
    for i, (x, y) in enumerate(pts[1:-1], 1):
        d = abs((x - x0) * dy - (y - y0) * dx) / L
        if d > dm: dm, im = d, i
    if dm <= tol and (dm < 1 or clear_of_lakes(pts[0], pts[-1])): return [pts[0], pts[-1]]
    return dp(pts[:im + 1], tol)[:-1] + dp(pts[im:], tol)

roads = []
for t, ch in out:
    pts = [((c + 0.5) * CELL, (r + 0.5) * CELL) for r, c in ch]
    pts = dp(pts, 260.0)
    roads.append({'tier': t, 'pts': [[round(x), round(z)] for x, z in pts]})

# ---- settlements: centre in metres and clearing radius
S = []
for i, (name, region, r, c) in enumerate(P['seats']):
    S.append({'name': name, 'kind': 'capital' if i == 0 else 'seat', 'x': round((c + .5) * CELL), 'z': round((r + .5) * CELL),
              'r': 900 if i == 0 else 600})
for kind, key, rad in [('town', 'towns', 300), ('town', 'mtowns', 300), ('village', 'vill', 160), ('village', 'mvill', 160)]:
    for r, c in P.get(key, []):
        S.append({'kind': kind, 'x': round((c + .5) * CELL), 'z': round((r + .5) * CELL), 'r': rad})
json.dump({'roads': roads, 'settlements': S}, open(sys.argv[2], 'w'), separators=(',', ':'))
km = sum(math.hypot(b[0] - a[0], b[1] - a[1]) for r in roads for a, b in zip(r['pts'][:-1], r['pts'][1:])) / 1000
print(f"{len(roads)} road chains, {km:.0f} km, {sum(len(r['pts']) for r in roads)} points, {len(S)} settlements")
