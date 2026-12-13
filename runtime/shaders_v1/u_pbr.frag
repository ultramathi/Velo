#version 450

layout(set = 0, binding = 0) uniform FrameUniforms {
    mat4 viewProj;
    mat4 lightViewProj;
    vec4 cameraPos;
    vec4 sunDir;
    vec4 sunColor;
    vec4 fillDir;
    vec4 fillColor;
    vec4 ambientColor;
} frame;

layout(set = 0, binding = 1) uniform sampler2DShadow uShadowMap;

layout(location = 0) in highp vec3 inWPos;
layout(location = 1) in mediump vec3 inNorm;
layout(location = 2) in highp vec4 inSh;
layout(location = 3) in mediump vec4 inTint;

layout(location = 0) out vec4 outColor;

void main() {
    mediump vec3 N = normalize(inNorm);
    mediump vec3 V = normalize(frame.cameraPos.xyz - inWPos);
    mediump vec3 albedo = inTint.rgb;

    highp vec3 proj = inSh.xyz / max(inSh.w, 1e-5);
    highp vec2 suv = vec2(proj.x * 0.5 + 0.5, 0.5 - proj.y * 0.5);
    mediump float shadow = 1.0;
    if (suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0 && proj.z >= 0.0 && proj.z <= 1.0) {
        highp float dz = clamp(proj.z - 0.0025, 0.0, 1.0);
        highp float t = 1.0 / 512.0;
        mediump float s0 = texture(uShadowMap, vec3(suv + vec2(-t, -t), dz));
        mediump float s1 = texture(uShadowMap, vec3(suv + vec2( t, -t), dz));
        mediump float s2 = texture(uShadowMap, vec3(suv + vec2(-t,  t), dz));
        mediump float s3 = texture(uShadowMap, vec3(suv + vec2( t,  t), dz));
        shadow = 0.25 * (s0 + s1 + s2 + s3);
    }

    mediump vec3 L = normalize(frame.sunDir.xyz);
    mediump float ndl = max(dot(N, L), 0.0);
    mediump vec3 H = normalize(V + L);
    mediump float spec = pow(max(dot(N, H), 0.0), 32.0) * 0.35;
    mediump vec3 sunLo = (albedo * 0.3183 + spec) * frame.sunColor.rgb * (ndl * shadow);

    mediump vec3 fL = normalize(frame.fillDir.xyz);
    mediump vec3 fillLo = albedo * 0.3183 * frame.fillColor.rgb * max(dot(N, fL), 0.0);

    mediump float hemi = N.y * 0.5 + 0.5;
    mediump vec3 amb = mix(frame.ambientColor.rgb * 0.45, frame.ambientColor.rgb * 1.15, hemi) * albedo;

    mediump vec3 c = amb + sunLo + fillLo;
    c = clamp((c * (2.51 * c + 0.03)) / (c * (2.43 * c + 0.59) + 0.14), vec3(0.0), vec3(1.0));
    /* ambientColor.w carries 1.0 for R8G8B8A8_SRGB swapchain or 0.454545 for UNORM */
    c = pow(c, vec3(frame.ambientColor.w));
    outColor = vec4(c, inTint.a);
}
