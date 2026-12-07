// Camera-relative rendering: the camera sits at the origin and each draw supplies its own
// origin's offset from the camera (so the 700 km world stays precise in float).
layout(push_constant) uniform ScenePC {
    mat4 viewProj;      // camera at the origin
    vec4 offsetTime;    // xyz: this draw's origin minus the camera, w: time (s)
    vec4 sunFogStart;   // xyz: direction towards the sun, w: fog start
    vec4 fogColorEnd;   // rgb: linear horizon/fog colour, w: fog end
    vec4 texOrigin;     // xy: draw origin x/z modulo 7680 m (texture space), z: camera height
} pc;
