#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene_pc.glsl"
layout(location = 0) in vec3 inPos;
layout(location = 0) out vec3 vWorld;  // camera-relative
layout(location = 1) out vec2 vTex;    // texture-space x/z (wraps every 7680 m)
void main() {
    vWorld = inPos + pc.offsetTime.xyz;
    vTex = inPos.xz + pc.texOrigin.xy;
    gl_Position = pc.viewProj * vec4(vWorld, 1.0);
}
