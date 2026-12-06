layout(push_constant) uniform ScenePC {
    mat4 viewProj;
    vec4 camPos;    // xyz camera position
    vec4 sunDir;    // xyz direction towards the sun
    vec4 fogColor;  // rgb linear horizon/fog colour
    vec4 params;    // x time (s), y fog start, z fog end
} pc;
