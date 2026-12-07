#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene_pc.glsl"
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec4 inNormal;    // snorm: xyz normal, w sand
layout(location = 2) in vec4 inMaterial;  // unorm: x forest floor, y dry grass, z dirt
layout(location = 0) out vec3 vWorld;
layout(location = 1) out vec3 vNormal;
layout(location = 2) out float vSand;
layout(location = 3) out vec3 vMaterial;
void main() {
    vWorld = inPos;
    vNormal = inNormal.xyz;
    vSand = inNormal.w;
    vMaterial = inMaterial.xyz;
    gl_Position = pc.viewProj * vec4(inPos, 1.0);
}
