#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene_pc.glsl"
#include "common.glsl"
layout(set = 0, binding = 0) uniform sampler2DArray tex;
layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec3 vObj;
layout(location = 3) in vec3 vObjNormal;
layout(location = 4) in vec3 vColor;
layout(location = 5) in vec3 vTint;
layout(location = 6) in float vAO;
layout(location = 7) flat in vec2 vLayerGlow;
layout(location = 0) out vec4 outColor;

void main() {
    float vLayer = vLayerGlow.x;
    vec3 n = normalize(vNormal);
    vec3 an = abs(normalize(vObjNormal));
    bool foliage = vLayer == TEX_FOLIAGE;
    bool fungus = vLayer == TEX_FUNGUS;
    float k = (vLayer == TEX_BARK || vLayer == TEX_BIRCH) ? 0.9 : foliage ? 0.45 : fungus ? 0.35 : 0.7;
    // Two-plane projection: top-down for flat-ish faces, sideways for steep ones.
    vec2 uvSide = (an.x > an.z ? vObj.zy : vObj.xy) * k;
    vec3 t = mix(texture(tex, vec3(uvSide, vLayer)).rgb, texture(tex, vec3(vObj.xz * k, vLayer)).rgb,
                 smoothstep(0.45, 0.85, an.y));

    // Leaves and fungi take the instance's colour; bark only its brightness.
    vec3 tint = (foliage || fungus) ? vTint : vec3(dot(vTint, vec3(0.333)));
    vec3 base = t * 2.0 * vColor * tint;
    if (vLayer == TEX_ROCK || vLayer == TEX_SNOW) base = t * vColor * tint;  // already coloured

    vec3 l = normalize(pc.sunFogStart.xyz);
    float ndl = dot(n, l);
    // Leaves let some light through: soft "wrap" lighting instead of a hard terminator.
    float diff = foliage ? clamp(ndl * 0.6 + 0.4, 0.0, 1.0) : max(ndl, 0.0);
    float ao = mix(0.35, 1.0, vAO);
    vec3 lit = base * (kSunColor * diff * mix(0.6, 1.0, ao) + kSkyAmbient * (0.55 + 0.45 * n.y) * ao);

    // Glowing parts (glowcaps, ice crystals) are lit from within and stay bright in shade.
    if (vLayerGlow.y > 0.5) lit = lit * 0.45 + base * (0.75 + 0.25 * vAO);

    float dist = length(vWorld);
    outColor = vec4(mix(lit, pc.fogColorEnd.rgb, fogFactor(dist, pc.sunFogStart.w, pc.fogColorEnd.w)), 1.0);
}
