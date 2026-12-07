// Small deterministic noise helpers used on the CPU (texture generation, biomes,
// tree placement). Same inputs always give the same output on every device, so both
// players in co-op see identical forests.
#pragma once
#include <cmath>
#include <cstdint>

namespace rpg {

inline uint32_t hashU32(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352dU;
    x ^= x >> 15; x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}
inline uint32_t hash2i(int32_t x, int32_t y, uint32_t seed = 0) {
    return hashU32((uint32_t)x * 0x8da6b343U ^ hashU32((uint32_t)y * 0xd8163841U ^ seed));
}
// 0..1
inline float hash01(int32_t x, int32_t y, uint32_t seed = 0) {
    return (hash2i(x, y, seed) >> 8) * (1.0f / 16777216.0f);
}

inline float smooth01(float t) { return t * t * (3.0f - 2.0f * t); }
inline float smoothstepf(float a, float b, float x) {
    float t = (x - a) / (b - a);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return smooth01(t);
}
inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }

// Value noise in 0..1. With periodX/periodY > 0 the pattern repeats (for tiling textures).
inline float valueNoise(float x, float y, uint32_t seed = 0, int periodX = 0, int periodY = 0) {
    float fx = std::floor(x), fy = std::floor(y);
    int ix = (int)fx, iy = (int)fy;
    float tx = smooth01(x - fx), ty = smooth01(y - fy);
    auto h = [&](int a, int b) {
        if (periodX > 0) { a %= periodX; if (a < 0) a += periodX; }
        if (periodY > 0) { b %= periodY; if (b < 0) b += periodY; }
        return hash01(a, b, seed);
    };
    return lerpf(lerpf(h(ix, iy), h(ix + 1, iy), tx), lerpf(h(ix, iy + 1), h(ix + 1, iy + 1), tx), ty);
}

// Fractal noise, roughly 0..1. Non-tiling, for world-space use.
inline float fbm(float x, float y, uint32_t seed = 0, int octaves = 4) {
    float s = 0, a = 0.5f, norm = 0;
    for (int i = 0; i < octaves; ++i) {
        s += a * valueNoise(x, y, seed + (uint32_t)i * 101u);
        norm += a;
        x = x * 2.03f + 17.1f;
        y = y * 2.03f + 9.7f;
        a *= 0.5f;
    }
    return s / norm;
}

// Tiling fractal noise over u,v in 0..1. basePeriod lattice cells per tile at octave 0.
inline float fbmTile(float u, float v, int basePeriod, uint32_t seed = 0, int octaves = 4,
                     float stretchY = 1.0f) {
    float s = 0, a = 0.5f, norm = 0;
    int p = basePeriod;
    for (int i = 0; i < octaves; ++i) {
        int py = (int)(p * stretchY);
        if (py < 1) py = 1;
        s += a * valueNoise(u * p, v * py, seed + (uint32_t)i * 131u, p, py);
        norm += a;
        a *= 0.5f;
        p *= 2;
    }
    return s / norm;
}

// Tiling cellular (Worley) noise: distance to the nearest random feature point, in
// cell units (0 at a point, ~0.5-1 between points). id receives the nearest cell's hash.
inline float worleyTile(float u, float v, int cells, uint32_t seed, uint32_t* id = nullptr) {
    float x = u * cells, y = v * cells;
    int cx = (int)std::floor(x), cy = (int)std::floor(y);
    float best = 1e9f;
    uint32_t bestId = 0;
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
            int gx = cx + dx, gy = cy + dy;
            int wx = ((gx % cells) + cells) % cells, wy = ((gy % cells) + cells) % cells;
            uint32_t hsh = hash2i(wx, wy, seed);
            float px = gx + (hsh & 0xffff) / 65535.0f;
            float py = gy + (hsh >> 16) / 65535.0f;
            float d = std::sqrt((px - x) * (px - x) + (py - y) * (py - y));
            if (d < best) { best = d; bestId = hashU32(hsh); }
        }
    if (id) *id = bestId;
    return best;
}

}  // namespace rpg
