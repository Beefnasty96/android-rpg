#include "biome.h"

#include <algorithm>

#include "noise.h"

namespace rpg {

namespace {
// Snow lies above this height in every region (the arctic is snowy everywhere).
constexpr float kSnowLine = 2350.0f;
// Trees stop growing up here.
constexpr float kTreeLine = 2000.0f;
}  // namespace

Biome biomeAt(float x, float z, float slope, float sand, float height, Region region) {
    Biome b;
    // Shared noise fields: woodland patches a few km across, smaller meadows and dirt.
    const float woods = fbm(x * 0.00055f + 40.0f, z * 0.00055f + 40.0f, 11u, 5);
    const float patch = fbm(x * 0.0018f, z * 0.0018f, 23u, 4);
    const float fine = fbm(x * 0.004f + 7.0f, z * 0.004f + 7.0f, 37u, 3);
    const float pineN = smoothstepf(0.35f, 0.65f, fbm(x * 0.0011f + 90.0f, z * 0.0011f - 30.0f, 53u, 4));
    const float steep = smoothstepf(0.22f, 0.38f, slope);
    const float beach = smoothstepf(0.05f, 0.45f, sand);

    switch (region) {
        case kRegionForest:
        case kRegionOcean:
        default:
            b.forest = smoothstepf(0.34f, 0.48f, woods);
            b.dry = smoothstepf(0.45f, 0.75f, patch) * (1.0f - b.forest) * 0.7f;
            b.dirt = smoothstepf(0.62f, 0.76f, fine) * 0.6f;
            b.pine = pineN;
            b.trees = b.forest * 0.5f + 0.012f;
            b.bushes = 0.03f + 0.12f * b.forest * (1 - b.forest) * 4;
            break;
        case kRegionPlains:
            // Open grassland with small groves along low ground.
            b.forest = smoothstepf(0.62f, 0.72f, woods) * 0.8f;
            b.dry = 0.45f + 0.5f * smoothstepf(0.3f, 0.7f, patch);
            b.dirt = smoothstepf(0.66f, 0.78f, fine) * 0.5f;
            b.pine = pineN * 0.3f;
            b.trees = b.forest * 0.35f + 0.004f;
            b.bushes = 0.02f + 0.03f * smoothstepf(0.5f, 0.7f, patch);
            break;
        case kRegionArctic:
            // Snowfields with windswept tundra and the odd stand of frosted pines.
            b.snow = 0.75f + 0.25f * smoothstepf(0.4f, 0.6f, patch);
            b.snow *= 1.0f - 0.8f * smoothstepf(0.6f, 0.75f, fine) * (1 - smoothstepf(600, 1200, height));
            b.dry = 0.6f;
            b.dirt = 0.3f * smoothstepf(0.6f, 0.75f, fine);
            b.forest = smoothstepf(0.6f, 0.7f, woods) * 0.4f * (1 - smoothstepf(900, 1500, height));
            b.pine = 1.0f;
            b.trees = b.forest * 0.3f + 0.002f;
            b.bushes = 0.01f;
            b.rocks = 0.01f;
            break;
        case kRegionMountains:
            // Bare rock, scree and alpine grass; pines in sheltered hollows lower down.
            b.rocky = 0.35f + 0.5f * smoothstepf(0.4f, 0.65f, patch);
            b.dirt = 0.25f * smoothstepf(0.45f, 0.7f, fine);
            b.dry = 0.5f;
            b.forest = smoothstepf(0.5f, 0.62f, woods) * 0.7f * (1 - smoothstepf(1300, kTreeLine, height));
            b.pine = 0.85f;
            b.trees = b.forest * 0.35f + 0.003f * (1 - smoothstepf(1500, kTreeLine, height));
            b.bushes = 0.008f;
            b.rocks = 0.05f;
            break;
        case kRegionDesert:
            // Dunes and hardpan, rocky outcrops, sparse cacti and dry scrub.
            b.desert = 0.85f + 0.15f * smoothstepf(0.4f, 0.6f, patch);
            b.dirt = smoothstepf(0.55f, 0.7f, fine) * 0.7f;
            b.rocky = smoothstepf(0.62f, 0.72f, woods) * 0.6f;
            b.desert *= 1 - b.rocky * 0.7f;
            b.trees = 0.006f;
            b.bushes = 0.012f;
            b.rocks = 0.012f;
            b.treeKind = kTreesDesert;
            break;
        case kRegionSwamp:
            // Mud, moss and standing water; drowned trees, willows and thick reeds.
            b.mud = 0.95f * smoothstepf(0.32f, 0.46f, patch);
            b.forest = 0.4f * smoothstepf(0.4f, 0.6f, fine);
            b.lush = 0.3f;
            b.trees = 0.18f * smoothstepf(0.3f, 0.6f, woods) + 0.02f;
            b.bushes = 0.10f;
            b.treeKind = kTreesSwamp;
            break;
        case kRegionMushroom:
            // Giant mushrooms over glowing moss.
            b.fungal = 0.7f + 0.3f * smoothstepf(0.35f, 0.65f, patch);
            b.forest = 0.3f * smoothstepf(0.5f, 0.7f, fine);
            // Groves with clearings between them.
            b.trees = 0.015f + 0.14f * smoothstepf(0.38f, 0.58f, woods);
            b.bushes = 0.06f;
            b.treeKind = kTreesMushroom;
            break;
        case kRegionJungle:
            // Dense canopy, lush undergrowth.
            b.lush = 0.7f + 0.3f * patch;
            b.forest = 0.55f + 0.4f * smoothstepf(0.3f, 0.5f, woods);
            b.trees = 0.30f + 0.3f * smoothstepf(0.3f, 0.5f, woods);
            b.bushes = 0.22f;
            b.treeKind = kTreesJungle;
            break;
    }

    // Steep faces stay bare; beaches stay open.
    b.forest *= (1.0f - steep) * (1.0f - beach);
    b.trees *= (1.0f - steep) * (1.0f - 0.9f * beach);
    b.fungal *= 1.0f - beach * 0.7f;

    // High ground: snow above the snow line everywhere, and no trees above the tree line.
    float hs = smoothstepf(kSnowLine - 150.0f, kSnowLine + 100.0f, height + (patch - 0.5f) * 250.0f);
    b.snow = std::max(b.snow, hs);
    b.trees *= 1.0f - smoothstepf(kTreeLine - 200.0f, kTreeLine + 100.0f, height);
    b.pine = b.pine + (1.0f - b.pine) * smoothstepf(kTreeLine - 700.0f, kTreeLine - 200.0f, height);
    b.pine = b.pine + (1.0f - b.pine) * beach * 0.8f;
    return b;
}

}  // namespace rpg
