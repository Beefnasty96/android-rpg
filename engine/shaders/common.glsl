// Shared helpers for the terrain / water / sky shaders.
vec3 srgbToLinear(vec3 c) { return pow(c, vec3(2.2)); }

float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

float valueNoise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash12(i), hash12(i + vec2(1, 0)), u.x),
               mix(hash12(i + vec2(0, 1)), hash12(i + vec2(1, 1)), u.x), u.y);
}

// Value noise that repeats every `period` lattice cells, for patterns that must match up
// across tile edges (tile-local coordinates restart at 0 on each tile).
float valueNoiseP(vec2 p, float period) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    vec2 i0 = mod(i, period), i1 = mod(i + 1.0, period);
    return mix(mix(hash12(i0), hash12(vec2(i1.x, i0.y)), u.x),
               mix(hash12(vec2(i0.x, i1.y)), hash12(i1), u.x), u.y);
}

float fbm(vec2 p) {
    float s = 0.0, a = 0.5;
    for (int i = 0; i < 4; ++i) { s += a * valueNoise(p); p = p * 2.03 + 17.1; a *= 0.5; }
    return s;
}

// Morrowind-style linear distance fog.
float fogFactor(float dist, float fogStart, float fogEnd) {
    return clamp((dist - fogStart) / (fogEnd - fogStart), 0.0, 1.0);
}

// Texture array layers (keep in sync with engine/textures.h).
#define TEX_GRASS 0.0
#define TEX_FOREST 1.0
#define TEX_DIRT 2.0
#define TEX_ROCK 3.0
#define TEX_SAND 4.0
#define TEX_SNOW 5.0
#define TEX_BARK 6.0
#define TEX_FOLIAGE 7.0
#define TEX_MUD 8.0
#define TEX_MOSS 9.0
#define TEX_BIRCH 10.0
#define TEX_FUNGUS 11.0

// Shared lighting: warm sun plus a cool sky fill.
const vec3 kSunColor = vec3(1.0, 0.92, 0.80) * 1.15;
const vec3 kSkyAmbient = vec3(0.30, 0.36, 0.46);
