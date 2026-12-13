#version 450
layout(set = 0, binding = 0) uniform sampler2DArray tex;
layout(location = 0) in vec3 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 0) out vec4 outColor;
void main() {
    float a = textureLod(tex, vUV, 0.0).a;  // full detail only: smaller mips would blur glyphs together
    outColor = vec4(vColor.rgb, vColor.a * a);
}
