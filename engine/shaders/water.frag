#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene_pc.glsl"
#include "common.glsl"
layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec2 vTex;
layout(location = 2) in float vDepth;
layout(location = 0) out vec4 outColor;

void main() {
    float t = pc.offsetTime.w;
    vec2 p = vTex;
    // Animated ripples from two scrolling noise layers. The noise repeats exactly once per
    // 7680 m tile (960 and 2400 cells), so ripples line up across tile edges.
    float e = 0.6;
    const float P1 = 960.0, P2 = 2400.0;
    vec2 q1 = p * 0.125 + vec2(t * 0.15, t * 0.07);
    vec2 q2 = p * 0.3125 - vec2(t * 0.11, -t * 0.13);
    float hx = (valueNoiseP(q1 + vec2(e, 0), P1) - valueNoiseP(q1 - vec2(e, 0), P1)) +
               0.5 * (valueNoiseP(q2 + vec2(e, 0), P2) - valueNoiseP(q2 - vec2(e, 0), P2));
    float hz = (valueNoiseP(q1 + vec2(0, e), P1) - valueNoiseP(q1 - vec2(0, e), P1)) +
               0.5 * (valueNoiseP(q2 + vec2(0, e), P2) - valueNoiseP(q2 - vec2(0, e), P2));
    vec3 n = normalize(vec3(-hx * 0.35, 1.0, -hz * 0.35));

    vec3 toCam = -vWorld;
    float dist = length(toCam);
    vec3 v = toCam / dist;
    float fresnel = pow(1.0 - max(dot(v, n), 0.0), 4.0);

    // Depth: clear and greenish over the shallows, dark and opaque over deep water.
    float deepness = smoothstep(0.0, 8.0, vDepth);
    vec3 shallowCol = srgbToLinear(vec3(0.16, 0.34, 0.33));
    vec3 deepCol = srgbToLinear(vec3(0.02, 0.09, 0.14));
    vec3 deep = mix(shallowCol, deepCol, sqrt(deepness));
    vec3 skyRefl = mix(pc.fogColorEnd.rgb, srgbToLinear(vec3(0.35, 0.52, 0.75)), 0.5);
    vec3 c = mix(deep, skyRefl, 0.12 + 0.6 * fresnel);
    vec3 h = normalize(normalize(pc.sunFogStart.xyz) + v);
    c += vec3(1.0, 0.9, 0.75) * pow(max(dot(n, h), 0.0), 180.0) * 1.5;

    float f = fogFactor(dist, pc.sunFogStart.w, pc.fogColorEnd.w);
    float alpha = mix(mix(0.45, 0.97, deepness), 1.0, fresnel);
    alpha *= smoothstep(-0.3, 0.4, vDepth);  // fades out right at the shore
    outColor = vec4(mix(c, pc.fogColorEnd.rgb, f), mix(alpha, 1.0, f));
}
