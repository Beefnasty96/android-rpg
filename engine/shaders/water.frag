#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene_pc.glsl"
#include "common.glsl"
layout(location = 0) in vec3 vWorld;
layout(location = 0) out vec4 outColor;

void main() {
    float t = pc.params.x;
    vec2 p = vWorld.xz;
    // Animated ripples from two scrolling noise layers.
    float e = 0.6;
    vec2 q1 = p * 0.12 + vec2(t * 0.15, t * 0.07);
    vec2 q2 = p * 0.31 - vec2(t * 0.11, -t * 0.13);
    float hx = (valueNoise(q1 + vec2(e, 0)) - valueNoise(q1 - vec2(e, 0))) +
               0.5 * (valueNoise(q2 + vec2(e, 0)) - valueNoise(q2 - vec2(e, 0)));
    float hz = (valueNoise(q1 + vec2(0, e)) - valueNoise(q1 - vec2(0, e))) +
               0.5 * (valueNoise(q2 + vec2(0, e)) - valueNoise(q2 - vec2(0, e)));
    vec3 n = normalize(vec3(-hx * 0.35, 1.0, -hz * 0.35));

    vec3 toCam = pc.camPos.xyz - vWorld;
    float dist = length(toCam);
    vec3 v = toCam / dist;
    float fresnel = pow(1.0 - max(dot(v, n), 0.0), 4.0);

    vec3 deep = srgbToLinear(vec3(0.07, 0.20, 0.27));
    vec3 skyRefl = mix(pc.fogColor.rgb, srgbToLinear(vec3(0.35, 0.52, 0.75)), 0.5);
    vec3 c = mix(deep, skyRefl, 0.25 + 0.65 * fresnel);
    vec3 h = normalize(normalize(pc.sunDir.xyz) + v);
    c += vec3(1.0, 0.9, 0.75) * pow(max(dot(n, h), 0.0), 180.0) * 1.5;

    float f = fogFactor(dist, pc.params.y, pc.params.z);
    float alpha = mix(0.72, 0.96, fresnel);
    outColor = vec4(mix(c, pc.fogColor.rgb, f), mix(alpha, 1.0, f));
}
