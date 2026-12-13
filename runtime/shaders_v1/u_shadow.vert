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
layout(location = 7) in vec4 inTint;

void main() {
    mat4 model = mat4(m0, m1, m2, m3);
    gl_Position = frame.lightViewProj * (model * vec4(inPos, 1.0));
}
