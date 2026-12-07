#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene_pc.glsl"
// Whole-island low-detail terrain for the far distance (seen when flying). Positions are in
// world metres; the draw origin is the world origin, so offsetTime.xyz = -camera.
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec4 inNormal;  // snorm xyz normal, w: 1 = water
layout(location = 2) in vec4 inColor;   // unorm sRGB albedo
layout(location = 0) out vec3 vWorld;
layout(location = 1) out vec3 vNormal;
layout(location = 2) out vec4 vColor;
layout(location = 3) out float vWater;
void main() {
    vWorld = inPos + pc.offsetTime.xyz;
    vNormal = inNormal.xyz;
    vWater = inNormal.w;
    vColor = inColor;
    gl_Position = pc.viewProj * vec4(vWorld, 1.0);
}
