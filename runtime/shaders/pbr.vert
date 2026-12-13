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

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNorm;
layout(location = 2) in vec2 inUv;
layout(location = 3) in vec4 m0;
layout(location = 4) in vec4 m1;
layout(location = 5) in vec4 m2;
layout(location = 6) in vec4 m3;
layout(location = 7) in vec4 inTang;

layout(location = 0) out mediump vec3 outViewDir;
layout(location = 1) out mediump vec3 outN;
layout(location = 2) out highp vec2 outUv;
layout(location = 3) out highp vec3 outShadowCoord;
layout(location = 4) out mediump vec3 outT;
layout(location = 5) out mediump vec3 outB;

void main() {
    mat4 model = mat4(m0, m1, m2, m3);
    vec4 wp = model * vec4(inPos, 1.0);
    gl_Position = frame.viewProj * wp;

    outViewDir = frame.cameraPos.xyz - wp.xyz;

    mat3 nm = mat3(m0.xyz, m1.xyz, m2.xyz);
    vec3 N = normalize(nm * inNorm);
    vec3 T = normalize(nm * inTang.xyz);
    T = normalize(T - N * dot(N, T));
    vec3 B = cross(N, T) * inTang.w;

    outN = N;
    outT = T;
    outB = B;
    outUv = inUv;

    vec4 sc = frame.lightViewProj * wp;
    outShadowCoord = vec3(sc.x * 0.5 + 0.5, 0.5 - sc.y * 0.5, clamp(sc.z - 0.0025, 0.0, 1.0));
}
