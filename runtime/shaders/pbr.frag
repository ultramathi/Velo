#version 450
precision mediump int;
precision mediump float;

layout(constant_id = 0) const bool USE_MANUAL_GAMMA = false;

layout(set = 0, binding = 0) uniform FrameUniforms {
    highp mat4 viewProj;
    highp mat4 lightViewProj;
    highp vec4 cameraPos;
    mediump vec4 sunDir;
    mediump vec4 sunColor;
    mediump vec4 fillDir;
    mediump vec4 fillColor;
    mediump vec4 ambientColor;
} frame;

layout(set = 0, binding = 1) uniform highp sampler2DShadow shadowMap;

layout(set = 1, binding = 0) uniform mediump sampler2D baseColorRoughMap;
layout(set = 1, binding = 1) uniform mediump sampler2D normalMap;

layout(push_constant) uniform MaterialUniforms {
    mediump vec4 baseColorFactor;
    mediump float metallicFactor;
    mediump float roughnessFactor;
    uint hasNormalMap;
    float pad;
} mat;

layout(location = 0) in mediump vec3 inViewDir;
layout(location = 1) in mediump vec3 inN;
layout(location = 2) in highp vec2 inUv;
layout(location = 3) in highp vec3 inShadowCoord;
layout(location = 4) in mediump vec3 inT;
layout(location = 5) in mediump vec3 inB;

layout(location = 0) out mediump vec4 outColor;

mediump vec3 acesFilmic(mediump vec3 x) {
    return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), vec3(0.0), vec3(1.0));
}

mediump float calcShadowPCF(highp vec3 sc) {
    if (sc.x < 0.0 || sc.x > 1.0 || sc.y < 0.0 || sc.y > 1.0 || sc.z < 0.0 || sc.z > 1.0) {
        return 1.0;
    }
    const highp float texel = 1.0 / 1024.0;
    mediump float lit = 0.0;
    lit += texture(shadowMap, vec3(sc.xy + vec2(-0.3262, -0.4058) * texel, sc.z));
    lit += texture(shadowMap, vec3(sc.xy + vec2(-0.8401, -0.0736) * texel, sc.z));
    lit += texture(shadowMap, vec3(sc.xy + vec2( 0.6959,  0.4571) * texel, sc.z));
    lit += texture(shadowMap, vec3(sc.xy + vec2(-0.2033,  0.6207) * texel, sc.z));
    return lit * 0.25;
}

void main() {
    mediump vec4 bcRough = texture(baseColorRoughMap, inUv);
    mediump vec3 albedo = bcRough.rgb * mat.baseColorFactor.rgb;
    mediump float roughness = clamp(bcRough.a * mat.roughnessFactor, 0.08, 1.0);
    mediump float metallic = clamp(mat.metallicFactor, 0.0, 1.0);

    mediump vec3 V = normalize(inViewDir);
    mediump vec3 N = normalize(inN);
    if ((mat.hasNormalMap & 2u) != 0u && dot(N, V) < 0.0) {
        N = -N;
    }
    if ((mat.hasNormalMap & 1u) != 0u) {
        mediump vec2 nxy = texture(normalMap, inUv).rg * 2.0 - 1.0;
        mediump float nz = sqrt(max(1.0 - dot(nxy, nxy), 0.0));
        N = normalize(inT * nxy.x + inB * nxy.y + N * nz);
    }

    mediump float shadow = calcShadowPCF(inShadowCoord);

    // Primary sun: Filament Mobile GGX + Kelemen visibility (all mediump FP16)
    mediump vec3 L = frame.sunDir.xyz;
    mediump float NdotL = max(dot(N, L), 0.0);
    mediump vec3 Lo = vec3(0.0);
    if (NdotL > 0.0) {
        mediump vec3 H = normalize(V + L);
        mediump float NdotH = max(dot(N, H), 0.0);
        mediump float LdotH = max(dot(L, H), 0.0);
        mediump float a = roughness * roughness;
        mediump float a2 = a * a;
        mediump float denomD = (NdotH * NdotH) * (a2 - 1.0) + 1.0;
        mediump float D = a2 / max(3.14159265 * denomD * denomD, 1e-4);
        mediump float V_vis = 0.25 / max(LdotH * LdotH, 0.04);
        mediump vec3 F0 = mix(vec3(0.04), albedo, metallic);
        mediump float omv = clamp(1.0 - LdotH, 0.0, 1.0);
        mediump float omv2 = omv * omv;
        mediump vec3 F = F0 + (1.0 - F0) * (omv2 * omv2 * omv);
        mediump vec3 kD = (1.0 - F) * (1.0 - metallic);
        mediump vec3 diff = kD * albedo * 0.31830989;
        mediump vec3 spec = (D * V_vis) * F;
        Lo += (diff + spec) * frame.sunColor.rgb * (NdotL * shadow);
    }

    // Secondary sky fill: fast Lambertian diffuse fill
    mediump float fillNdotL = max(dot(N, frame.fillDir.xyz), 0.0);
    Lo += albedo * ((1.0 - metallic) * 0.31830989 * fillNdotL) * frame.fillColor.rgb;

    mediump float hemi = N.y * 0.5 + 0.5;
    mediump vec3 ambient = mix(frame.ambientColor.rgb * 0.45, frame.ambientColor.rgb * 1.15, hemi) * albedo * (1.0 - metallic * 0.5);
    mediump vec3 hdr = acesFilmic(ambient + Lo);
    if (USE_MANUAL_GAMMA) {
        outColor = vec4(pow(hdr, vec3(1.0 / 2.2)), 1.0);
    } else {
        outColor = vec4(hdr, 1.0);
    }
}
