#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene_pc.glsl"
#include "common.glsl"
// texOrigin: xy = camera-relative x/z of the hole's min corner, zw = its max corner. The
// detailed streamed tiles fill the hole, so the far terrain is skipped there.
layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec4 vColor;
layout(location = 3) in float vWater;
layout(location = 0) out vec4 outColor;
void main() {
    if (all(greaterThan(vWorld.xz, pc.texOrigin.xy)) && all(lessThan(vWorld.xz, pc.texOrigin.zw))) discard;
    vec3 n = normalize(vNormal);
    vec3 c = srgbToLinear(vColor.rgb);
    float dist = length(vWorld);
    float diff = max(dot(n, normalize(pc.sunFogStart.xyz)), 0.0);
    vec3 lit = c * (kSunColor * diff + kSkyAmbient * (0.55 + 0.45 * n.y));
    if (vWater > 0.5) {
        // Water: mostly sky reflection towards the horizon.
        // Same look as the near water (which is see-through over a sandy bed).
        vec3 v = normalize(-vWorld);
        float fres = pow(1.0 - max(v.y, 0.0), 4.0);
        vec3 sky = mix(pc.fogColorEnd.rgb, srgbToLinear(vec3(0.35, 0.52, 0.75)), 0.5);
        vec3 w = mix(srgbToLinear(vec3(0.07, 0.20, 0.27)), sky, 0.25 + 0.65 * fres);
        vec3 bed = srgbToLinear(vec3(0.62, 0.58, 0.48)) * (kSunColor * max(normalize(pc.sunFogStart.xyz).y, 0.0) + kSkyAmbient);
        lit = mix(w, bed, (1.0 - mix(0.72, 0.96, fres)));
    }
    outColor = vec4(mix(lit, pc.fogColorEnd.rgb, fogFactor(dist, pc.sunFogStart.w, pc.fogColorEnd.w)), 1.0);
}
