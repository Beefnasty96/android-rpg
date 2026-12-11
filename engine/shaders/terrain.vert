#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene_pc.glsl"
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec4 inNormal;     // snorm: xyz normal, w sand
layout(location = 2) in vec4 inMaterial;   // unorm: forest floor, dry grass, dirt, lush grass
layout(location = 3) in vec4 inMaterial2;  // unorm: snow, desert sand, mud, fungal moss
layout(location = 4) in vec4 inMaterial3;  // unorm: bare rock, region id / 255, road distance, road half width / 8
layout(location = 0) out vec3 vWorld;      // camera-relative position
layout(location = 1) out vec3 vNormal;
layout(location = 2) out float vSand;
layout(location = 3) out vec4 vMaterial;
layout(location = 4) out vec3 vTex;        // xy: texture-space x/z (wraps every 7680 m), z: height
layout(location = 5) out vec4 vMaterial2;
layout(location = 6) out float vRocky;
layout(location = 7) out vec2 vRoad;      // x: signed distance from the road centre (m), y: half width (m)
void main() {
    vWorld = inPos + pc.offsetTime.xyz;
    vTex = vec3(inPos.xz + pc.texOrigin.xy, inPos.y);
    vNormal = inNormal.xyz;
    vSand = inNormal.w;
    vMaterial = inMaterial;
    vMaterial2 = inMaterial2;
    vRocky = inMaterial3.x;
    vRoad = vec2((inMaterial3.z * 255.0 - 128.0) * 0.5, inMaterial3.w * 8.0);
    gl_Position = pc.viewProj * vec4(vWorld, 1.0);
}
