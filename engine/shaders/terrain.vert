#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene_pc.glsl"
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec4 inNormal;    // snorm: xyz normal, w sand
layout(location = 2) in vec4 inMaterial;  // unorm: x forest floor, y dry grass, z dirt
layout(location = 0) out vec3 vWorld;     // camera-relative position
layout(location = 1) out vec3 vNormal;
layout(location = 2) out float vSand;
layout(location = 3) out vec3 vMaterial;
layout(location = 4) out vec3 vTex;       // xy: texture-space x/z (wraps every 7680 m), z: height
void main() {
    vWorld = inPos + pc.offsetTime.xyz;
    vTex = vec3(inPos.xz + pc.texOrigin.xy, inPos.y);
    vNormal = inNormal.xyz;
    vSand = inNormal.w;
    vMaterial = inMaterial.xyz;
    gl_Position = pc.viewProj * vec4(vWorld, 1.0);
}
