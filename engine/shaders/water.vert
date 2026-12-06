#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene_pc.glsl"
layout(location = 0) in vec3 inPos;
layout(location = 0) out vec3 vWorld;
void main() {
    vWorld = inPos;
    gl_Position = pc.viewProj * vec4(inPos, 1.0);
}
