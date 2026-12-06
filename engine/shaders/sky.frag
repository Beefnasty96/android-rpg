#version 450
layout(push_constant) uniform SkyPC {
    mat4 invViewProj;
    vec4 camPos;
    vec4 sunDir;
    vec4 fogColor;
    vec4 zenithColor;
} pc;
layout(location = 0) in vec2 vNdc;
layout(location = 0) out vec4 outColor;
void main() {
    vec4 p = pc.invViewProj * vec4(vNdc, 1.0, 1.0);  // point on the near plane
    vec3 dir = normalize(p.xyz / p.w - pc.camPos.xyz);
    float up = max(dir.y, 0.0);
    vec3 c = mix(pc.fogColor.rgb, pc.zenithColor.rgb, pow(up, 0.55));
    float s = max(dot(dir, normalize(pc.sunDir.xyz)), 0.0);
    c += vec3(1.0, 0.85, 0.6) * (pow(s, 900.0) * 6.0 + pow(s, 12.0) * 0.25);
    outColor = vec4(c, 1.0);
}
