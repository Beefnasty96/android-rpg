// What grows where. The world pack stores a region (biome) id for every terrain sample;
// biomeAt() turns that plus local slope, height and noise into ground materials and plant
// densities, so the ground textures and the placed props always agree.
#pragma once
#include <cstdint>

namespace rpg {

// Region ids stored in the world pack (keep in sync with tools/island/build_island.py).
enum Region : uint8_t {
    kRegionOcean = 0,
    kRegionArctic,
    kRegionForest,
    kRegionPlains,
    kRegionSwamp,
    kRegionMushroom,
    kRegionDesert,
    kRegionJungle,
    kRegionMountains,
    kRegionCount
};

struct Biome {
    // Ground materials, 0..1 each (drawn on top of grass in this order).
    float forest = 0;  // dark forest floor
    float dry = 0;     // dry, yellow grass
    float dirt = 0;    // bare dirt / gravel
    float lush = 0;    // deep green tropical grass
    float rocky = 0;   // bare rock even on gentle slopes
    float desert = 0;  // desert sand
    float mud = 0;     // swamp mud
    float fungal = 0;  // mushroom-forest moss
    float snow = 0;
    // Plants: chance per 7.5 m candidate spot, and the mix of tree kinds.
    float trees = 0;     // tree density
    float pine = 0;      // share of conifers among ordinary trees
    float bushes = 0;    // bush density
    float rocks = 0;     // extra rock density
    int treeKind = 0;    // TreeKind below: what "a tree" is here
};

enum TreeKind { kTreesTemperate = 0, kTreesJungle, kTreesSwamp, kTreesMushroom, kTreesDesert };

// slope: 1 - normal.y (0 flat, ~0.3 steep). sand: 0..1 shoreline sand.
// height: metres above sea level. region: the pack's region id at this spot.
Biome biomeAt(float x, float z, float slope, float sand, float height, Region region);

}  // namespace rpg
