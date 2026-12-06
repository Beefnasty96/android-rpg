#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene_pc.glsl"
#include "common.glsl"
layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in float vSand;
layout(location = 0) out vec4 outColor;

void main() {
    vec3 n = normalize(vNormal);
    vec2 p = vWorld.xz;
    float slope = 1.0 - n.y;

    // Painterly ground colours (sRGB), blended by noise, slope and shoreline.
    vec3 grass  = srgbToLinear(vec3(0.33, 0.38, 0.18));
    vec3 dry    = srgbToLinear(vec3(0.47, 0.44, 0.26));
    vec3 forest = srgbToLinear(vec3(0.17, 0.24, 0.11));
    vec3 dirt   = srgbToLinear(vec3(0.42, 0.34, 0.23));
    vec3 rock   = srgbToLinear(vec3(0.45, 0.43, 0.39));
    vec3 sand   = srgbToLinear(vec3(0.80, 0.73, 0.54));

    vec3 c = mix(grass, dry, smoothstep(0.35, 0.75, fbm(p * 0.0025)));
    c = mix(c, forest, smoothstep(0.48, 0.62, fbm(p * 0.0012 + 40.0)));
    c = mix(c, dirt, smoothstep(0.62, 0.78, fbm(p * 0.01 + 7.0)) * 0.7);
    c = mix(c, rock, smoothstep(0.18, 0.32, slope + (fbm(p * 0.05) - 0.5) * 0.12));
    c = mix(c, sand, smoothstep(0.25, 0.6, vSand + (fbm(p * 0.08) - 0.5) * 0.3));

    // Fine "texture" detail so close-up ground is not flat colour.
    float detail = fbm(p * 0.15) * 0.35 + fbm(p * 0.9) * 0.4 + fbm(p * 4.0) * 0.25;
    c *= 0.62 + 0.76 * detail;

    vec3 sunCol = vec3(1.0, 0.92, 0.80) * 1.15;
    vec3 skyAmb = vec3(0.30, 0.36, 0.46);
    float diff = max(dot(n, normalize(pc.sunDir.xyz)), 0.0);
    vec3 lit = c * (sunCol * diff + skyAmb * (0.55 + 0.45 * n.y));

    float dist = length(vWorld - pc.camPos.xyz);
    outColor = vec4(mix(lit, pc.fogColor.rgb, fogFactor(dist, pc.params.y, pc.params.z)), 1.0);
}
