# Roads and settlement spots

`../roads.json` holds the road network and the 490 settlement spots that `build_island.py`
bakes into the world pack. It is made from the road and settlement outline on the 700 m design
grid:

1. `plan.py 90 360 26 11` picks the 20 regional seats, 90 towns and 360 villages, splits the
   island into regions and routes Crown roads, regional roads and tracks along the easiest ground
   (needs scikit-image). Args: towns, villages, town spacing km, village spacing km.
2. `passes.py` adds the two Greyspine mountain passes.
3. `mountain.py` adds mountain and Sporehollow towns and villages, and the volcanic zone (map only).
4. `export_roads.py plan.json ../roads.json world_draft.npz` merges shared stretches, splits
   chains at junctions, simplifies them (keeping clear of lakes) and writes `roads.json`.

The planning scripts read `draft1_world.npz`, identical to `continent_map.py`'s
`world_draft.npz`; paths at the top of each script point at where they were first run.
