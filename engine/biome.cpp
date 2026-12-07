#include "biome.h"

#include "noise.h"

namespace rpg {

Biome biomeAt(float x, float z, float slope, float sand, float height) {
    Biome b;
    // Large patches of woodland (a few km across) with meadows between them.
    float f = fbm(x * 0.00055f + 40.0f, z * 0.00055f + 40.0f, 11u, 5);
    b.forest = smoothstepf(0.44f, 0.56f, f);
    b.forest *= 1.0f - smoothstepf(0.22f, 0.38f, slope);   // bare bluffs and dune faces
    b.forest *= 1.0f - smoothstepf(0.05f, 0.45f, sand);    // open beaches

    b.dry = smoothstepf(0.38f, 0.70f, fbm(x * 0.0018f, z * 0.0018f, 23u, 4)) * (1.0f - b.forest);
    b.dirt = smoothstepf(0.62f, 0.76f, fbm(x * 0.004f + 7.0f, z * 0.004f + 7.0f, 37u, 3)) * 0.65f;

    // Pines like sandy ground near the lakes and higher hills; maples and beeches inland.
    float p = fbm(x * 0.0011f + 90.0f, z * 0.0011f - 30.0f, 53u, 4);
    b.pine = smoothstepf(0.35f, 0.65f, p);
    b.pine = b.pine + (1.0f - b.pine) * smoothstepf(0.0f, 0.3f, sand) * 0.8f;
    b.pine = b.pine + (1.0f - b.pine) * smoothstepf(kSnowLine - 150.0f, kSnowLine, height);
    return b;
}

}  // namespace rpg
