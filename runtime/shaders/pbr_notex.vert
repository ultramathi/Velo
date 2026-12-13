#version 450

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec2 inNormOct;
layout(location = 3) in vec4 m0;
layout(location = 4) in vec4 m1;
layout(location = 5) in vec4 m2;
layout(location = 6) in vec4 m3;
layout(location = 8) in vec4 mvp0;
layout(location = 9) in vec4 mvp1;
layout(location = 10) in vec4 mvp2;
layout(location = 11) in vec4 mvp3;

layout(location = 0) out highp vec3 outWorldPos;
layout(location = 1) out mediump vec3 outN;

void main() {
    vec4 pos = vec4(inPos, 1.0);
    gl_Position = mat4(mvp0, mvp1, mvp2, mvp3) * pos;
    outWorldPos = (mat4(m0, m1, m2, m3) * pos).xyz;
    vec3 n = vec3(inNormOct.x, inNormOct.y, 1.0 - abs(inNormOct.x) - abs(inNormOct.y));
    if (n.z < 0.0) {
        vec2 s = vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
        n.xy = (1.0 - abs(n.yx)) * s;
    }
    outN = mat3(m0.xyz, m1.xyz, m2.xyz) * n;
}
