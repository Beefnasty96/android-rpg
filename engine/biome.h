// What grows where. One function decides forest, meadow, dirt and pine-vs-broadleaf
// for any point, so the ground textures and the placed trees always agree.
#pragma once

namespace rpg {

struct Biome {
    float forest = 0;  // 0..1 forest cover (dark forest floor + dense trees)
    float dry = 0;     // 0..1 dry, yellow meadow grass
    float dirt = 0;    // 0..1 bare dirt patches
    float pine = 0;    // 0..1 share of conifers among the trees here
};

// slope: 1 - normal.y (0 flat, ~0.3 steep). sand: 0..1 shoreline sand.
// height: meters above sea level.
Biome biomeAt(float x, float z, float slope, float sand, float height);

// Ground above this height gets snow (only the highest hills in Michigan reach it).
constexpr float kSnowLine = 480.0f;

}  // namespace rpg
