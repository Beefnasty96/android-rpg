#version 450
// HUD and menus: flat boxes and text, already in screen coordinates.
layout(location = 0) in vec2 inPos;
layout(location = 1) in vec2 inUV;
layout(location = 2) in float inLayer;
layout(location = 3) in vec4 inColor;  // sRGB colour, alpha
layout(location = 0) out vec3 vUV;
layout(location = 1) out vec4 vColor;
void main() {
    vUV = vec3(inUV, inLayer);
    vColor = vec4(pow(inColor.rgb, vec3(2.2)), inColor.a);  // the target is sRGB: work in linear
    gl_Position = vec4(inPos, 0.0, 1.0);
}
