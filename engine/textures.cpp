#include "textures.h"

#include <algorithm>
#include <cmath>

#include "font_data.h"
#include "noise.h"

namespace rpg {

namespace {

constexpr float kTwoPi = 6.28318531f;

struct Px { float r, g, b, h; };  // linear colour + height (alpha, used for blending)

struct C3 { float r, g, b; };
C3 srgb(float r, float g, float b) { return {std::pow(r, 2.2f), std::pow(g, 2.2f), std::pow(b, 2.2f)}; }
C3 mix(C3 a, C3 b, float t) { return {lerpf(a.r, b.r, t), lerpf(a.g, b.g, t), lerpf(a.b, b.b, t)}; }
C3 mul(C3 a, float s) { return {a.r * s, a.g * s, a.b * s}; }
Px px(C3 c, float h) { return {c.r, c.g, c.b, std::clamp(h, 0.0f, 1.0f)}; }
C3 grey(float linear) { return {linear, linear, linear}; }

// Each painter returns the linear colour and height at tile coordinate u,v in [0,1).
Px grass(float u, float v) {
    float n = fbmTile(u, v, 4, 1u, 5);
    float blades = fbmTile(u, v, 48, 2u, 2, 0.18f);  // stretched: short streaky blades
    float clumps = fbmTile(u, v, 12, 3u, 3);
    C3 dark = srgb(0.19f, 0.26f, 0.10f), mid = srgb(0.31f, 0.37f, 0.15f), light = srgb(0.45f, 0.49f, 0.22f);
    float t = std::clamp(n * 0.5f + blades * 0.6f + clumps * 0.3f - 0.2f, 0.0f, 1.0f);
    C3 c = t < 0.5f ? mix(dark, mid, t * 2) : mix(mid, light, (t - 0.5f) * 2);
    int ix = (int)(u * kTexSize), iy = (int)(v * kTexSize);
    float fleck = hash01(ix, iy, 4u);
    if (fleck > 0.992f) c = srgb(0.62f, 0.58f, 0.28f);         // dry stalks
    else if (fleck < 0.004f) c = srgb(0.55f, 0.52f, 0.62f);    // tiny flowers
    return px(c, blades * 0.6f + clumps * 0.4f);
}

Px forestFloor(float u, float v) {
    uint32_t id;
    float d = worleyTile(u, v, 46, 5u, &id);
    float n = fbmTile(u, v, 6, 6u, 4);
    float moss = smoothstepf(0.46f, 0.62f, fbmTile(u, v, 3, 7u, 4));
    C3 soil = srgb(0.21f, 0.18f, 0.12f);
    const C3 leaves[4] = {srgb(0.36f, 0.27f, 0.16f), srgb(0.31f, 0.28f, 0.17f),
                          srgb(0.24f, 0.19f, 0.12f), srgb(0.40f, 0.31f, 0.18f)};
    float leaf = smoothstepf(0.55f, 0.3f, d) * (0.4f + 0.6f * hash01((int)(id & 0xffff), 3, 27u));
    C3 c = mix(soil, leaves[id & 3], leaf * 0.8f);
    c = mul(c, 0.8f + 0.4f * n);
    c = mix(c, srgb(0.20f, 0.27f, 0.11f), moss * 0.8f);
    // Fallen pine needles: thin bright streaks.
    float needles = fbmTile(u, v, 64, 8u, 2, 0.12f);
    c = mix(c, srgb(0.50f, 0.36f, 0.20f), smoothstepf(0.70f, 0.80f, needles) * 0.6f);
    return px(c, leaf * 0.7f + n * 0.3f);
}

Px dirt(float u, float v) {
    float n = fbmTile(u, v, 5, 9u, 5);
    uint32_t id;
    float d = worleyTile(u, v, 18, 10u, &id);
    float pebble = smoothstepf(0.34f, 0.22f, d) * ((id & 3) != 0 ? 1.0f : 0.0f);
    C3 c = mix(srgb(0.32f, 0.24f, 0.16f), srgb(0.47f, 0.37f, 0.25f), n);
    float shade = 0.75f + 0.5f * hash01((int)(id & 0xffff), 0, 11u);
    c = mix(c, mul(srgb(0.50f, 0.46f, 0.40f), shade), pebble);
    return px(c, n * 0.5f + pebble * 0.6f);
}

Px rock(float u, float v) {
    float n = fbmTile(u, v, 4, 12u, 5);
    float ridge = 1.0f - std::fabs(fbmTile(u, v, 6, 13u, 4) * 2.0f - 1.0f);
    float crack = smoothstepf(0.90f, 0.98f, ridge);
    float strata = 0.5f + 0.5f * std::sin((v * 7.0f + n * 1.6f) * kTwoPi);
    C3 c = mix(srgb(0.36f, 0.35f, 0.32f), srgb(0.58f, 0.56f, 0.51f), n * 0.7f + strata * 0.3f);
    c = mul(c, 1.0f - crack * 0.55f);
    float lichen = smoothstepf(0.66f, 0.74f, fbmTile(u, v, 8, 14u, 3));
    c = mix(c, srgb(0.52f, 0.54f, 0.32f), lichen * 0.6f);
    return px(c, n * 0.8f - crack * 0.5f + 0.2f);
}

Px sand(float u, float v) {
    float n = fbmTile(u, v, 4, 15u, 4);
    float ripple = 0.5f + 0.5f * std::sin((v * 9.0f + fbmTile(u, v, 3, 16u, 3) * 2.0f) * kTwoPi);
    int ix = (int)(u * kTexSize), iy = (int)(v * kTexSize);
    float grain = hash01(ix, iy, 17u);
    C3 c = mix(srgb(0.70f, 0.62f, 0.44f), srgb(0.86f, 0.79f, 0.60f), n * 0.6f + ripple * 0.4f);
    c = mul(c, 0.92f + 0.16f * grain);
    return px(c, ripple * 0.6f + n * 0.4f);
}

Px snow(float u, float v) {
    float n = fbmTile(u, v, 4, 18u, 5);
    C3 c = mix(srgb(0.78f, 0.82f, 0.90f), srgb(0.95f, 0.96f, 0.98f), n);
    int ix = (int)(u * kTexSize), iy = (int)(v * kTexSize);
    if (hash01(ix, iy, 19u) > 0.995f) c = srgb(1, 1, 1);  // sparkle
    return px(c, n);
}

// Greyscale layers have a linear mean near 0.5 so the shader can multiply by 2 x tint.
Px bark(float u, float v) {
    float grooves = fbmTile(u, v, 10, 20u, 4, 0.15f);       // long vertical ridges
    float n = fbmTile(u, v, 6, 21u, 4);
    float g = 0.25f + 0.55f * smoothstepf(0.3f, 0.7f, grooves) + 0.2f * (n - 0.5f);
    float knot = smoothstepf(0.12f, 0.0f, worleyTile(u, v, 5, 22u) - 0.0f);
    g *= 1.0f - knot * 0.5f;
    return px(grey(g), grooves);
}

Px foliage(float u, float v) {
    uint32_t id;
    float d = worleyTile(u, v, 14, 23u, &id);
    float d2 = worleyTile(u + 0.37f, v + 0.11f, 23, 24u);
    float clump = 0.45f + 0.2f * hash01((int)(id & 0xffff), 1, 25u);
    float g = clump * (1.1f - 0.45f * d) + 0.12f * smoothstepf(0.45f, 0.1f, d2);
    g += 0.15f * (fbmTile(u, v, 16, 26u, 2) - 0.5f);
    return px(grey(std::clamp(g, 0.05f, 1.0f)), 1.0f - d);
}

Px mud(float u, float v) {
    float n = fbmTile(u, v, 5, 27u, 5);
    float wet = smoothstepf(0.52f, 0.66f, fbmTile(u, v, 3, 28u, 4));  // darker wet patches
    uint32_t id;
    float d = worleyTile(u, v, 30, 29u, &id);
    float clod = smoothstepf(0.4f, 0.15f, d) * ((id & 1) ? 1.0f : 0.0f);
    C3 c = mix(srgb(0.25f, 0.21f, 0.14f), srgb(0.36f, 0.31f, 0.20f), n);
    c = mix(c, srgb(0.19f, 0.17f, 0.12f), wet * 0.6f);
    c = mix(c, srgb(0.30f, 0.33f, 0.18f), clod * 0.5f);   // bits of moss and leaf litter
    return px(c, n * 0.5f + clod * 0.4f - wet * 0.3f + 0.2f);
}

Px moss(float u, float v) {
    float n = fbmTile(u, v, 4, 31u, 5);
    float hue = fbmTile(u, v, 2, 32u, 3);
    uint32_t id;
    float d = worleyTile(u, v, 26, 33u, &id);
    float tuft = smoothstepf(0.5f, 0.1f, d);
    C3 violet = srgb(0.34f, 0.24f, 0.38f), teal = srgb(0.18f, 0.32f, 0.33f), pale = srgb(0.55f, 0.46f, 0.56f);
    C3 c = mix(violet, teal, smoothstepf(0.4f, 0.65f, hue));
    c = mix(mul(c, 0.7f), c, n);
    c = mix(c, pale, tuft * 0.35f * (0.5f + 0.5f * hash01((int)(id & 0xffff), 5, 34u)));
    int ix = (int)(u * kTexSize), iy = (int)(v * kTexSize);
    if (hash01(ix, iy, 35u) > 0.994f) c = srgb(0.75f, 0.85f, 0.70f);  // tiny glowing spores
    return px(c, tuft * 0.6f + n * 0.4f);
}

// Papery bark: pale, with short dark horizontal dashes and the odd dark patch.
Px birch(float u, float v) {
    float n = fbmTile(u, v, 8, 40u, 4);
    float g = 0.62f + 0.12f * (n - 0.5f);
    uint32_t id;
    // Lenticels: cells stretched sideways (u wraps around the trunk, v runs up it).
    float d = worleyTile(u, v * 3.0f, 14, 41u, &id);
    float dash = smoothstepf(0.3f, 0.12f, d) * (hash01((int)(id & 0xffff), 2, 42u) > 0.45f ? 1.0f : 0.0f);
    g *= 1.0f - 0.85f * dash;
    float patch = smoothstepf(0.66f, 0.74f, fbmTile(u, v, 3, 43u, 4));  // darker scarred patches
    g *= 1.0f - 0.6f * patch;
    return px(grey(g), 1.0f - dash);
}

// Smooth fungal skin: soft mottling and fine speckles.
Px fungus(float u, float v) {
    float n = fbmTile(u, v, 4, 44u, 4);
    float g = 0.48f + 0.14f * (n - 0.5f);
    uint32_t id;
    float d = worleyTile(u, v, 22, 45u, &id);
    float spot = smoothstepf(0.25f, 0.1f, d) * (hash01((int)(id & 0xffff), 3, 46u) > 0.6f ? 1.0f : 0.0f);
    g += 0.12f * spot;
    return px(grey(g), n);
}

float toSrgb(float lin) { return std::pow(std::clamp(lin, 0.0f, 1.0f), 1.0f / 2.2f); }

}  // namespace

size_t TextureArrayData::offset(uint32_t layer, uint32_t mip) const {
    size_t perLayer = 0;
    for (uint32_t m = 0; m < mipLevels; ++m) {
        size_t s = std::max(1u, size >> m);
        perLayer += s * s * 4;
    }
    size_t off = perLayer * layer;
    for (uint32_t m = 0; m < mip; ++m) {
        size_t s = std::max(1u, size >> m);
        off += s * s * 4;
    }
    return off;
}

TextureArrayData generateWorldTextures() {
    using Painter = Px (*)(float, float);
    const Painter painters[kTexFont0] = {grass, forestFloor, dirt, rock, sand, snow, bark, foliage, mud, moss, birch, fungus};

    TextureArrayData out;
    out.size = kTexSize;
    out.layers = kTexLayerCount;
    out.mipLevels = 0;
    for (uint32_t s = kTexSize; s >= 1; s >>= 1) out.mipLevels++;
    out.pixels.resize(out.offset(kTexLayerCount, 0));

    std::vector<Px> level, next;
    for (uint32_t layer = 0; layer < kTexLayerCount; ++layer) {
        uint32_t s = kTexSize;
        if (layer >= kTexFont0) {
            // Text: white, with the glyph coverage as alpha (not sRGB-encoded).
            static_assert(kTexSize == 256, "font layers are 256 x 256");
            const uint8_t* src = kFontPixels + (size_t)(layer - kTexFont0) * 256 * 128;
            std::vector<float> a((size_t)s * s), na;
            for (size_t i = 0; i < a.size(); ++i) a[i] = ((src[i / 2] >> (i % 2 ? 0 : 4)) & 15) / 15.0f;
            for (uint32_t mip = 0; mip < out.mipLevels; ++mip) {
                uint8_t* dst = out.pixels.data() + out.offset(layer, mip);
                for (size_t i = 0; i < (size_t)s * s; ++i) {
                    dst[i * 4 + 0] = dst[i * 4 + 1] = dst[i * 4 + 2] = 255;
                    dst[i * 4 + 3] = (uint8_t)std::lround(a[i] * 255);
                }
                if (s == 1) break;
                uint32_t ns = s / 2;
                na.assign((size_t)ns * ns, 0.0f);
                for (uint32_t y = 0; y < ns; ++y)
                    for (uint32_t x = 0; x < ns; ++x)
                        na[(size_t)y * ns + x] = (a[(2 * y) * s + 2 * x] + a[(2 * y) * s + 2 * x + 1] +
                                                  a[(2 * y + 1) * s + 2 * x] + a[(2 * y + 1) * s + 2 * x + 1]) * 0.25f;
                a.swap(na);
                s = ns;
            }
            continue;
        }
        level.resize((size_t)s * s);
        for (uint32_t y = 0; y < s; ++y)
            for (uint32_t x = 0; x < s; ++x)
                level[(size_t)y * s + x] = painters[layer]((x + 0.5f) / s, (y + 0.5f) / s);
        for (uint32_t mip = 0; mip < out.mipLevels; ++mip) {
            uint8_t* dst = out.pixels.data() + out.offset(layer, mip);
            for (size_t i = 0; i < (size_t)s * s; ++i) {
                dst[i * 4 + 0] = (uint8_t)std::lround(toSrgb(level[i].r) * 255);
                dst[i * 4 + 1] = (uint8_t)std::lround(toSrgb(level[i].g) * 255);
                dst[i * 4 + 2] = (uint8_t)std::lround(toSrgb(level[i].b) * 255);
                dst[i * 4 + 3] = (uint8_t)std::lround(level[i].h * 255);
            }
            if (s == 1) break;
            // Box-filter down in linear space so distant ground keeps the right brightness.
            uint32_t ns = s / 2;
            next.resize((size_t)ns * ns);
            for (uint32_t y = 0; y < ns; ++y)
                for (uint32_t x = 0; x < ns; ++x) {
                    const Px& a = level[(size_t)(2 * y) * s + 2 * x];
                    const Px& b = level[(size_t)(2 * y) * s + 2 * x + 1];
                    const Px& c = level[(size_t)(2 * y + 1) * s + 2 * x];
                    const Px& d = level[(size_t)(2 * y + 1) * s + 2 * x + 1];
                    next[(size_t)y * ns + x] = {(a.r + b.r + c.r + d.r) * 0.25f,
                                                (a.g + b.g + c.g + d.g) * 0.25f,
                                                (a.b + b.b + c.b + d.b) * 0.25f,
                                                (a.h + b.h + c.h + d.h) * 0.25f};
                }
            level.swap(next);
            s = ns;
        }
    }
    return out;
}

}  // namespace rpg
