#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene_pc.glsl"
// Per-vertex (prop mesh)
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec4 inNormal;  // snorm: xyz normal, w ambient occlusion
layout(location = 2) in vec4 inColor;   // unorm: rgb sRGB colour, a texture layer / 255
// Per-instance
layout(location = 3) in vec3 iPos;      // relative to the cell corner (y absolute)
layout(location = 4) in vec2 iRotScale;
layout(location = 5) in vec4 iTint;     // unorm, 0.5 = 1.0
layout(location = 6) in vec4 iExtra;    // x wind, y draw distance / 4080 m

layout(location = 0) out vec3 vWorld;
layout(location = 1) out vec3 vNormal;
layout(location = 2) out vec3 vObj;
layout(location = 3) out vec3 vObjNormal;
layout(location = 4) out vec3 vColor;
layout(location = 5) out vec3 vTint;
layout(location = 6) out float vAO;
layout(location = 7) flat out vec2 vLayerGlow;  // x texture layer, y 1 = glows

void main() {
    float range = iExtra.y * 4080.0;
    vec3 rel = iPos + pc.offsetTime.xyz;  // camera-relative instance position
    float dist = length(rel.xz);
    // Grow in from nothing near the draw distance instead of popping.
    float fade = 1.0 - smoothstep(range * 0.8, range, dist);
    float s = iRotScale.y * fade;

    float layer = floor(inColor.a * 255.0 + 0.5);
    float glow = layer >= 128.0 ? 1.0 : 0.0;
    layer -= glow * 128.0;
    // Far meshes are shared by a species' three models: stretch them to this one's shape
    // (keep in sync with kVariantHeight / kVariantWidth in vegetation.h).
    vec3 pos = inPos;
    float variant = floor(iExtra.z * 255.0 + 0.5);
    if (layer >= 64.0) {
        layer -= 64.0;
        const vec2 kHW[6] = vec2[6](vec2(1.0, 1.0), vec2(1.2, 0.84), vec2(0.84, 1.2), vec2(1.05, 1.0),
                                    vec2(1.1, 0.74), vec2(0.95, 1.35));
        vec2 hw = kHW[int(clamp(variant, 0.0, 5.0))];
        pos = vec3(pos.x * hw.y, pos.y * hw.x, pos.z * hw.y);
    }
    // Flowers, berries and caps of pickable plants: gone once picked (models 3-5). Far-away
    // plant meshes are shared by all six models, so the picked look is made here.
    if (layer >= 32.0) {
        layer -= 32.0;
        if (variant >= 2.5) pos = vec3(0.0);
    }

    float c = cos(iRotScale.x), sn = sin(iRotScale.x);
    vec3 lp = pos * s;
    // Wind: the top sways more than the bottom.
    float h = max(pos.y, 0.0) * 0.08;
    vec2 wpos = iPos.xz + pc.texOrigin.xy;
    float phase = pc.offsetTime.w * 1.6 + wpos.x * 0.07 + wpos.y * 0.05;
    vec2 sway = vec2(sin(phase), cos(phase * 0.8)) * (iExtra.x * h * h * 0.35);
    vec3 wp = vec3(c * lp.x - sn * lp.z, lp.y, sn * lp.x + c * lp.z) + rel;
    wp.xz += sway;

    vWorld = wp;
    vec3 on = inNormal.xyz;
    vNormal = vec3(c * on.x - sn * on.z, on.y, sn * on.x + c * on.z);
    vObj = pos;
    vObjNormal = on;
    vColor = pow(inColor.rgb, vec3(2.2)) * 2.0;
    vTint = iTint.rgb * 2.0;
    vAO = inNormal.w;
    vLayerGlow = vec2(layer, glow);
    gl_Position = pc.viewProj * vec4(wp, 1.0);
}
