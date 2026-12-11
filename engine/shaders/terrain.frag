#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene_pc.glsl"
#include "common.glsl"
layout(set = 0, binding = 0) uniform sampler2DArray tex;
layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in float vSand;
layout(location = 3) in vec4 vMaterial;   // forest floor, dry grass, dirt, lush grass
layout(location = 4) in vec3 vTex;        // xy: texture-space x/z, z: height above sea level
layout(location = 5) in vec4 vMaterial2;  // snow, desert sand, mud, fungal moss
layout(location = 6) in float vRocky;     // bare rock on gentle ground
layout(location = 7) in vec2 vRoad;       // signed distance from a road's centre (m), its half width (m)
layout(location = 0) out vec4 outColor;

// Height-based blend: where a layer is partly present, its "taller" texels (pebbles,
// leaf clumps, sand ripples) show first, giving crisp painterly edges instead of mush.
vec3 layerBlend(vec3 base, vec4 layer, float weight) {
    float t = clamp((weight - 0.5) * 3.0 + (layer.a - 0.5) * 2.0 + 0.5, 0.0, 1.0);
    t *= step(0.001, weight);
    return mix(base, layer.rgb, t);
}

void main() {
    vec3 n = normalize(vNormal);
    // Texture-space position. Every texture period below divides 7680 m (one tile).
    vec2 p = vTex.xy;
    float height = vTex.z;
    float slope = 1.0 - n.y;
    float dist = length(vWorld);

    // Large-scale variation so the 5 m texture tiles never visibly repeat.
    float macroA = texture(tex, vec3(p / 96.0, TEX_GRASS)).a;
    float macroB = texture(tex, vec3(p / 480.0 + 0.3, TEX_DIRT)).a;
    vec2 uv = p / 5.0;

    vec4 grass = texture(tex, vec3(uv, TEX_GRASS));
    vec3 dryTint = vec3(1.32, 1.12, 0.68);
    vec3 c = grass.rgb * mix(vec3(1.0), dryTint, clamp(vMaterial.y + (macroB - 0.5) * 0.5, 0.0, 1.0));
    c *= mix(vec3(1.0), vec3(0.62, 1.05, 0.55), vMaterial.w);  // deep tropical green

    if (vMaterial.z > 0.001) c = layerBlend(c, texture(tex, vec3(uv * 0.75 + 0.5, TEX_DIRT)), vMaterial.z);
    if (vMaterial.x > 0.001)
        c = layerBlend(c, texture(tex, vec3(uv * 1.25, TEX_FOREST)), vMaterial.x * (0.55 + 0.4 * macroA));

    if (vMaterial2.z > 0.001)
        c = layerBlend(c, texture(tex, vec3(uv * 0.75 + 0.25, TEX_MUD)), vMaterial2.z * (0.7 + 0.5 * macroA));
    if (vMaterial2.w > 0.001)
        c = layerBlend(c, texture(tex, vec3(uv * 0.625 + 0.6, TEX_MOSS)), vMaterial2.w);
    if (vMaterial2.y > 0.001)
        c = layerBlend(c, texture(tex, vec3(uv * 0.5 + 0.1, TEX_SAND)) * vec4(1.04, 0.98, 0.9, 1.0), vMaterial2.y);

    // Rock on steep faces everywhere, and on gentler ground where the region is rocky.
    float rockW = smoothstep(0.16 - vRocky * 0.12, 0.30 - vRocky * 0.14, slope + (macroA - 0.5) * 0.12 + vRocky * 0.03);
    rockW = max(rockW, vRocky * smoothstep(0.4, 0.6, macroB + (macroA - 0.5) * 0.25));
    if (rockW > 0.001) {
        // Steep faces: project the rock texture sideways so it isn't stretched.
        vec2 side = abs(n.x) > abs(n.z) ? vec2(p.y, height) : vec2(p.x, height);
        vec4 r = mix(texture(tex, vec3(side / 7.5, TEX_ROCK)), texture(tex, vec3(p / 7.5, TEX_ROCK)),
                     n.y * n.y);
        c = layerBlend(c, r, rockW);
    }
    float sandW = smoothstep(0.15, 0.55, vSand + (macroA - 0.5) * 0.25);
    if (sandW > 0.001) c = layerBlend(c, texture(tex, vec3(uv * 0.625, TEX_SAND)), sandW);

    float snowW = smoothstep(0.25, 0.75, vMaterial2.x + (macroA - 0.5) * 0.35) * (1.0 - smoothstep(0.28, 0.45, slope));
    if (snowW > 0.001) c = layerBlend(c, texture(tex, vec3(uv * 0.625, TEX_SNOW)), snowW);

    // Roads: dirt tracks, gravel regional roads and passes, paved Crown roads. Drawn from the
    // per-vertex signed distance to the centre line, so edges stay sharp at any distance.
    if (vRoad.y > 0.5) {
        float wob = (texture(tex, vec3(p / 9.0, TEX_DIRT)).a - 0.5) * 0.6;
        float edgeD = abs(vRoad.x) - vRoad.y + wob;
        float roadW = 1.0 - smoothstep(-0.35, 0.35, edgeD);
        // A worn verge of trampled ground just outside the edge.
        float verge = (1.0 - smoothstep(0.0, 1.6, edgeD)) * (1.0 - roadW);
        if (verge > 0.001) c = mix(c, texture(tex, vec3(uv * 0.9, TEX_DIRT)).rgb * 0.95, verge * 0.55);
        if (roadW > 0.001) {
            vec3 dirt = texture(tex, vec3(uv * 0.8 + 0.37, TEX_DIRT)).rgb * vec3(1.02, 0.95, 0.85);
            // Wheel ruts along tracks and regional roads.
            float rut = smoothstep(0.25, 0.0, abs(abs(vRoad.x) - vRoad.y * 0.55)) * 0.18;
            dirt *= 1.0 - rut;
            vec3 gravel = mix(texture(tex, vec3(uv * 1.6, TEX_ROCK)).rgb, texture(tex, vec3(uv * 0.9 + 0.2, TEX_SAND)).rgb, 0.5) * 0.95;
            // Paving: rock texture at small scale broken into slabs by a dark joint grid along the road.
            vec2 q = p * 1.1;
            vec2 cell = abs(fract(q + vec2(0.5 * floor(q.y), 0.0)) - 0.5);
            float joint = smoothstep(0.44, 0.49, max(cell.x, cell.y));
            vec3 paved = texture(tex, vec3(p / 2.2, TEX_ROCK)).rgb * vec3(1.05, 1.0, 0.95) * (1.0 - 0.45 * joint);
            float tier = vRoad.y;
            vec3 road = mix(dirt, gravel, smoothstep(2.0, 2.9, tier));
            road = mix(road, paved, smoothstep(3.3, 3.8, tier));
            c = mix(c, road, roadW);
        }
    }

    c *= 0.88 + 0.24 * macroA;
    // Patches of lusher, darker grass a couple of hundred meters across.
    float lush = smoothstep(0.45, 0.75, texture(tex, vec3(p / 240.0 + 0.7, TEX_FOREST)).a);
    float grassy = (1.0 - vMaterial.x) * (1.0 - sandW) * (1.0 - snowW) * (1.0 - vMaterial2.y) * (1.0 - vMaterial2.w);
    c *= mix(vec3(1.0), vec3(0.78, 0.9, 0.72), lush * grassy);

    // Beyond where trees are drawn, forests read as a dark, lumpy canopy.
    float canopy = vMaterial.x * smoothstep(1500.0, 2100.0, dist);
    if (canopy > 0.001) {
        float lump = texture(tex, vec3(p / 40.0, TEX_FOLIAGE)).r;
        vec3 canopyCol = srgbToLinear(mix(vec3(0.17, 0.25, 0.11), vec3(0.14, 0.30, 0.10), vMaterial.w)) * (0.7 + 0.8 * lump);
        c = mix(c, canopyCol, canopy);
    }

    float diff = max(dot(n, normalize(pc.sunFogStart.xyz)), 0.0);
    vec3 lit = c * (kSunColor * diff + kSkyAmbient * (0.55 + 0.45 * n.y));
    outColor = vec4(mix(lit, pc.fogColorEnd.rgb, fogFactor(dist, pc.sunFogStart.w, pc.fogColorEnd.w)), 1.0);
}
