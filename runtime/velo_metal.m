/*
 * velo_metal.m — Velo Native Metal Renderer, Memoryless TBDR Depth & 4 Hz UIKit HUD (iOS)
 * Compiles with zero CocoaPods/SPM/Node/Rust dependencies directly against iOS SDK.
 */
#import <UIKit/UIKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <ImageIO/ImageIO.h>
#import <CoreGraphics/CoreGraphics.h>
#import <mach/mach.h>
#import <mach/mach_time.h>

#include "velo_app_gen.h"
#include "velo_glb.h"
#include "velo_sim.h"
#include "mustang_sim.h"

#define VELO_INFLIGHT 2
#define VELO_MTL_MUSTANG_INST_CAP 16u
#define VELO_MAX_TEXTURES 48
#define VELO_MAX_TEL_SAMPLES 512

typedef struct {
    double t;
    float ram_mb;
    float cpu_pct;
    int32_t thermal;
    float battery_pct;
} VeloTelSample;

static const char *VELO_MSL_SRC =
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"struct FrameUniforms {\n"
"    float4x4 viewProj;\n"
"    float4x4 lightViewProj;\n"
"    float4 cameraPos;\n"
"    float4 sunDir;\n"
"    float4 sunColor;\n"
"    float4 fillDir;\n"
"    float4 fillColor;\n"
"    float4 ambientColor;\n"
"};\n"
"struct MaterialUniforms {\n"
"    float4 baseColorFactor;\n"
"    float metallicFactor;\n"
"    float roughnessFactor;\n"
"    uint hasNormalMap;\n"
"    float pad;\n"
"};\n"
"struct ShadowVertexIn {\n"
"    float3 position [[attribute(0)]];\n"
"    float4 m0       [[attribute(3)]];\n"
"    float4 m1       [[attribute(4)]];\n"
"    float4 m2       [[attribute(5)]];\n"
"    float4 m3       [[attribute(6)]];\n"
"};\n"
"struct PBRVertexIn {\n"
"    float3 position [[attribute(0)]];\n"
"    float3 normal   [[attribute(1)]];\n"
"    float2 uv       [[attribute(2)]];\n"
"    float4 m0       [[attribute(3)]];\n"
"    float4 m1       [[attribute(4)]];\n"
"    float4 m2       [[attribute(5)]];\n"
"    float4 m3       [[attribute(6)]];\n"
"    float4 tang     [[attribute(7)]];\n"
"};\n"
"struct NotexVertexIn {\n"
"    float3 position [[attribute(0)]];\n"
"    float2 normOct  [[attribute(1)]];\n"
"    float4 m0       [[attribute(3)]];\n"
"    float4 m1       [[attribute(4)]];\n"
"    float4 m2       [[attribute(5)]];\n"
"    float4 m3       [[attribute(6)]];\n"
"    float4 mvp0     [[attribute(8)]];\n"
"    float4 mvp1     [[attribute(9)]];\n"
"    float4 mvp2     [[attribute(10)]];\n"
"    float4 mvp3     [[attribute(11)]];\n"
"};\n"
"struct ShadowOut {\n"
"    float4 position [[position]];\n"
"};\n"
"vertex ShadowOut vs_shadow(ShadowVertexIn in [[stage_in]]) {\n"
"    float4x4 mvp = float4x4(in.m0, in.m1, in.m2, in.m3);\n"
"    ShadowOut out;\n"
"    out.position = mvp * float4(in.position, 1.0);\n"
"    return out;\n"
"}\n"
"struct PBRVertexOut {\n"
"    float4 position [[position]];\n"
"    half3  viewDir;\n"
"    half3  worldN;\n"
"    half3  worldT;\n"
"    half3  worldB;\n"
"    float2 uv;\n"
"    float4 shadowCoord;\n"
"};\n"
"struct NotexVertexOut {\n"
"    float4 position [[position]];\n"
"    float3 worldPos;\n"
"    half3  worldN;\n"
"};\n"
"vertex PBRVertexOut vs_pbr(PBRVertexIn in [[stage_in]], constant FrameUniforms& frame [[buffer(2)]]) {\n"
"    float4x4 model = float4x4(in.m0, in.m1, in.m2, in.m3);\n"
"    float4 wp = model * float4(in.position, 1.0);\n"
"    PBRVertexOut out;\n"
"    out.position = frame.viewProj * wp;\n"
"    out.viewDir = half3(frame.cameraPos.xyz - wp.xyz);\n"
"    float3x3 nm = float3x3(in.m0.xyz, in.m1.xyz, in.m2.xyz);\n"
"    float3 N = normalize(nm * in.normal);\n"
"    float3 T = normalize(nm * in.tang.xyz);\n"
"    T = normalize(T - N * dot(N, T));\n"
"    float3 B = cross(N, T) * in.tang.w;\n"
"    out.worldN = half3(N);\n"
"    out.worldT = half3(T);\n"
"    out.worldB = half3(B);\n"
"    out.uv = in.uv;\n"
"    out.shadowCoord = frame.lightViewProj * wp;\n"
"    return out;\n"
"}\n"
"vertex NotexVertexOut vs_pbr_notex(NotexVertexIn in [[stage_in]]) {\n"
"    float4 pos = float4(in.position, 1.0);\n"
"    NotexVertexOut out;\n"
"    out.position = float4x4(in.mvp0, in.mvp1, in.mvp2, in.mvp3) * pos;\n"
"    out.worldPos = (float4x4(in.m0, in.m1, in.m2, in.m3) * pos).xyz;\n"
"    float3 n = float3(in.normOct.x, in.normOct.y, 1.0 - abs(in.normOct.x) - abs(in.normOct.y));\n"
"    if (n.z < 0.0) {\n"
"        float2 s = float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);\n"
"        n.xy = (1.0 - abs(n.yx)) * s;\n"
"    }\n"
"    out.worldN = half3(float3x3(in.m0.xyz, in.m1.xyz, in.m2.xyz) * n);\n"
"    return out;\n"
"}\n"
"static half calcShadowPCF(float4 shadowCoord, depth2d<float> shadowMap, sampler shadowSamp) {\n"
"    float3 proj = shadowCoord.xyz / max(shadowCoord.w, 1e-5f);\n"
"    float2 suv = proj.xy * 0.5f + 0.5f;\n"
"    suv.y = 1.0f - suv.y;\n"
"    if (suv.x < 0.0f || suv.x > 1.0f || suv.y < 0.0f || suv.y > 1.0f || proj.z < 0.0f || proj.z > 1.0f) {\n"
"        return 1.0h;\n"
"    }\n"
"    float texel = 1.0f / " "1024.0f;\n"
"    float current = clamp(proj.z - 0.0025f, 0.0f, 1.0f);\n"
"    half lit = 0.0h;\n"
"    lit += half(shadowMap.sample_compare(shadowSamp, suv + float2(-0.3262f, -0.4058f) * texel, current));\n"
"    lit += half(shadowMap.sample_compare(shadowSamp, suv + float2(-0.8401f, -0.0736f) * texel, current));\n"
"    lit += half(shadowMap.sample_compare(shadowSamp, suv + float2( 0.6959f,  0.4571f) * texel, current));\n"
"    lit += half(shadowMap.sample_compare(shadowSamp, suv + float2(-0.2033f,  0.6207f) * texel, current));\n"
"    return lit * 0.25h;\n"
"}\n"
"static half3 acesFilmic(half3 x) {\n"
"    return clamp((x * (2.51h * x + 0.03h)) / (x * (2.43h * x + 0.59h) + 0.14h), half3(0.0h), half3(1.0h));\n"
"}\n"
"static half4 evalPBRLighting(half3 albedo, half roughness, half metallic, half3 N, half3 V, half shadow, constant FrameUniforms& frame) {\n"
"    half3 L = half3(frame.sunDir.xyz);\n"
"    half NdotL = max(dot(N, L), 0.0h);\n"
"    half3 Lo = half3(0.0h);\n"
"    if (NdotL > 0.0h) {\n"
"        half3 H = normalize(V + L);\n"
"        half NdotH = max(dot(N, H), 0.0h);\n"
"        half LdotH = max(dot(L, H), 0.0h);\n"
"        half a = roughness * roughness;\n"
"        half a2 = a * a;\n"
"        half denomD = (NdotH * NdotH) * (a2 - 1.0h) + 1.0h;\n"
"        half D = a2 / max(3.141592h * denomD * denomD, 1e-4h);\n"
"        half V_vis = 0.25h / max(LdotH * LdotH, 0.04h);\n"
"        half3 F0 = mix(half3(0.04h), albedo, metallic);\n"
"        half omv = clamp(1.0h - LdotH, 0.0h, 1.0h);\n"
"        half omv2 = omv * omv;\n"
"        half3 F = F0 + (1.0h - F0) * (omv2 * omv2 * omv);\n"
"        half3 kD = (1.0h - F) * (1.0h - metallic);\n"
"        half3 diff = kD * albedo * 0.31830989h;\n"
"        half3 spec = (D * V_vis) * F;\n"
"        Lo += (diff + spec) * half3(frame.sunColor.rgb) * (NdotL * shadow);\n"
"    }\n"
"    half fillNdotL = max(dot(N, half3(frame.fillDir.xyz)), 0.0h);\n"
"    Lo += albedo * ((1.0h - metallic) * 0.31830989h * fillNdotL) * half3(frame.fillColor.rgb);\n"
"    half hemi = N.y * 0.5h + 0.5h;\n"
"    half3 ambient = mix(half3(frame.ambientColor.rgb) * 0.45h, half3(frame.ambientColor.rgb) * 1.15h, hemi) * albedo * (1.0h - metallic * 0.5h);\n"
"    half3 lin = acesFilmic(ambient + Lo);\n"
"    half3 srgb = pow(lin, half3(1.0h / 2.2h));\n"
"    return half4(srgb, 1.0h);\n"
"}\n"
"fragment half4 fs_pbr(PBRVertexOut in [[stage_in]],\n"
"                      constant FrameUniforms& frame [[buffer(2)]],\n"
"                      constant MaterialUniforms& mat [[buffer(3)]],\n"
"                      texture2d<half> baseColorRoughMap [[texture(0)]],\n"
"                      texture2d<half> normalMap [[texture(1)]],\n"
"                      depth2d<float> shadowMap [[texture(2)]],\n"
"                      sampler texSamp [[sampler(0)]],\n"
"                      sampler shadowSamp [[sampler(1)]]) {\n"
"    half4 bcRough = baseColorRoughMap.sample(texSamp, in.uv);\n"
"    half3 albedo = bcRough.rgb * half3(mat.baseColorFactor.rgb);\n"
"    half roughness = clamp(bcRough.a * half(mat.roughnessFactor), 0.08h, 1.0h);\n"
"    half metallic = clamp(half(mat.metallicFactor), 0.0h, 1.0h);\n"
"    half3 V = normalize(in.viewDir);\n"
"    half3 N = normalize(in.worldN);\n"
"    if ((mat.hasNormalMap & 2u) != 0u && dot(N, V) < 0.0h) N = -N;\n"
"    if ((mat.hasNormalMap & 1u) != 0u) {\n"
"        half2 nxy = normalMap.sample(texSamp, in.uv).rg * 2.0h - 1.0h;\n"
"        half nz = sqrt(max(1.0h - dot(nxy, nxy), 0.0h));\n"
"        N = normalize(in.worldT * nxy.x + in.worldB * nxy.y + N * nz);\n"
"    }\n"
"    half shadow = calcShadowPCF(in.shadowCoord, shadowMap, shadowSamp);\n"
"    return evalPBRLighting(albedo, roughness, metallic, N, V, shadow, frame);\n"
"}\n"
"fragment half4 fs_pbr_notex(NotexVertexOut in [[stage_in]],\n"
"                            constant FrameUniforms& frame [[buffer(2)]],\n"
"                            constant MaterialUniforms& mat [[buffer(3)]],\n"
"                            depth2d<float> shadowMap [[texture(2)]],\n"
"                            sampler shadowSamp [[sampler(1)]]) {\n"
"    half3 albedo = half3(mat.baseColorFactor.rgb);\n"
"    half roughness = clamp(half(mat.roughnessFactor), 0.08h, 1.0h);\n"
"    half metallic = clamp(half(mat.metallicFactor), 0.0h, 1.0h);\n"
"    half3 V = normalize(half3(frame.cameraPos.xyz - in.worldPos));\n"
"    half3 N = normalize(in.worldN);\n"
"    if ((mat.hasNormalMap & 2u) != 0u && dot(N, V) < 0.0h) N = -N;\n"
"    float4 shadowCoord = frame.lightViewProj * float4(in.worldPos, 1.0f);\n"
"    half shadow = calcShadowPCF(shadowCoord, shadowMap, shadowSamp);\n"
"    return evalPBRLighting(albedo, roughness, metallic, N, V, shadow, frame);\n"
"}\n";

// ---------------- Telemetry ----------------
static VeloTelSample g_tel_samples[VELO_MAX_TEL_SAMPLES];
static int g_tel_count = 0;
static uint64_t g_tel_total_samples = 0;
static int32_t g_tel_start_therm = 0, g_tel_peak_therm = 0;
static float g_tel_peak_ram = 0.0f, g_tel_peak_cpu = 0.0f;
static double g_tel_sum_ram = 0.0, g_tel_sum_cpu = 0.0;
static float g_tel_bat_start = -1.0f, g_tel_bat_end = -1.0f;
static double g_tel_start_t = 0.0;
static dispatch_source_t g_tel_timer = nil;
static mach_timebase_info_data_t g_tb;

static inline double velo_now_sec(void) {
    return (double)mach_absolute_time() * (double)g_tb.numer / ((double)g_tb.denom * 1e9);
}

static float velo_read_ram_mb(void) {
    task_vm_info_data_t vmInfo;
    mach_msg_type_number_t count = (mach_msg_type_number_t)(sizeof(task_vm_info_data_t) / sizeof(integer_t));
    if (task_info(mach_task_self_, TASK_VM_INFO, (task_info_t)&vmInfo, &count) == KERN_SUCCESS) {
        return (float)((double)vmInfo.phys_footprint / (1024.0 * 1024.0));
    }
    return 0.0f;
}

static float velo_read_cpu_pct(void) {
    thread_act_array_t list = NULL;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self_, &list, &count) != KERN_SUCCESS || !list) return 0.0f;
    double total = 0.0;
    for (mach_msg_type_number_t i = 0; i < count; i++) {
        thread_basic_info_data_t thInfo;
        mach_msg_type_number_t thCount = THREAD_INFO_MAX;
        if (thread_info(list[i], THREAD_BASIC_INFO, (thread_info_t)&thInfo, &thCount) == KERN_SUCCESS) {
            if ((thInfo.flags & TH_FLAGS_IDLE) == 0) {
                total += ((double)thInfo.cpu_usage / (double)TH_USAGE_SCALE) * 100.0;
            }
        }
    }
    vm_deallocate(mach_task_self_, (vm_address_t)list, (vm_size_t)count * sizeof(thread_t));
    return (float)total;
}

static int32_t velo_read_thermal(void) {
    switch (NSProcessInfo.processInfo.thermalState) {
        case NSProcessInfoThermalStateNominal: return 0;
        case NSProcessInfoThermalStateFair: return 1;
        case NSProcessInfoThermalStateSerious: return 2;
        case NSProcessInfoThermalStateCritical: return 3;
        default: return 0;
    }
}

static float velo_read_battery(void) {
    float lvl = UIDevice.currentDevice.batteryLevel;
    return lvl < 0.0f ? -1.0f : lvl * 100.0f;
}

static void velo_tel_reset(void) {
    g_tel_count = 0;
    g_tel_total_samples = 0;
    g_tel_start_therm = velo_read_thermal();
    g_tel_peak_therm = g_tel_start_therm;
    g_tel_peak_ram = velo_read_ram_mb();
    g_tel_sum_ram = 0.0;
    g_tel_peak_cpu = 0.0f;
    g_tel_sum_cpu = 0.0;
    g_tel_bat_start = velo_read_battery();
    g_tel_bat_end = g_tel_bat_start;
    g_tel_start_t = velo_now_sec();
}

static void velo_tel_flush(void) {
    uint64_t n = g_tel_total_samples > 0 ? g_tel_total_samples : 1;
    NSMutableArray *arr = [NSMutableArray arrayWithCapacity:(NSUInteger)g_tel_count];
    for (int i = 0; i < g_tel_count; i++) {
        VeloTelSample s = g_tel_samples[i];
        [arr addObject:@{
            @"t": @(round(s.t * 100.0) / 100.0),
            @"ram_mb": @(round((double)s.ram_mb * 100.0) / 100.0),
            @"cpu_pct": @(round((double)s.cpu_pct * 100.0) / 100.0),
            @"thermal": @(s.thermal),
            @"battery_pct": @((double)s.battery_pct),
        }];
    }
    NSDictionary *payload = @{
        @"start_thermal": @(g_tel_start_therm),
        @"peak_thermal": @(g_tel_peak_therm),
        @"peak_ram_mb": @(round((double)g_tel_peak_ram * 100.0) / 100.0),
        @"avg_ram_mb": @(round((g_tel_sum_ram / (double)n) * 100.0) / 100.0),
        @"avg_cpu_pct": @(round((g_tel_sum_cpu / (double)n) * 100.0) / 100.0),
        @"peak_cpu_pct": @(round((double)g_tel_peak_cpu * 100.0) / 100.0),
        @"battery_start_pct": @((double)g_tel_bat_start),
        @"battery_end_pct": @((double)g_tel_bat_end),
        @"sample_count": @(g_tel_total_samples),
        @"samples": arr,
    };
    NSURL *docs = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
    if (docs) {
        NSData *data = [NSJSONSerialization dataWithJSONObject:payload options:0 error:nil];
        if (data) [data writeToURL:[docs URLByAppendingPathComponent:@"native_telemetry.json"] atomically:YES];
    }
}

static void velo_tel_tick(void) {
    float ram = velo_read_ram_mb();
    float cpu = velo_read_cpu_pct();
    int32_t th = velo_read_thermal();
    float bat = velo_read_battery();
    if (th > g_tel_peak_therm) g_tel_peak_therm = th;
    if (ram > g_tel_peak_ram) g_tel_peak_ram = ram;
    if (cpu > g_tel_peak_cpu) g_tel_peak_cpu = cpu;
    g_tel_sum_ram += (double)ram;
    g_tel_sum_cpu += (double)cpu;
    g_tel_total_samples++;
    g_tel_bat_end = bat;
    if (g_tel_count < VELO_MAX_TEL_SAMPLES) {
        g_tel_samples[g_tel_count++] = (VeloTelSample){
            .t = velo_now_sec() - g_tel_start_t,
            .ram_mb = ram,
            .cpu_pct = cpu,
            .thermal = th,
            .battery_pct = bat,
        };
    }
}

// ---------------- Metal View & Engine ----------------
@interface VeloMetalView : UIView
@property (nonatomic, readonly) CAMetalLayer *metalLayer;
@end

@implementation VeloMetalView
+ (Class)layerClass { return [CAMetalLayer class]; }
- (CAMetalLayer *)metalLayer { return (CAMetalLayer *)self.layer; }
@end

typedef struct {
    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    id<MTLBuffer> posBuf;
    id<MTLBuffer> normOctBuf;
    id<MTLBuffer> attrBuf;
    id<MTLBuffer> ibuf16;
    id<MTLBuffer> ibuf32;
    id<MTLBuffer> shPosBuf;
    id<MTLBuffer> shIbuf16;
    id<MTLBuffer> instBuf;
    id<MTLBuffer> notexInstBuf;
    id<MTLBuffer> shInstBuf;
    id<MTLBuffer> frameUboBuf;
    id<MTLBuffer> matUboBuf;
    MTLCommandBufferHandler cmdDoneBlock;
    id<MTLTexture> shadowTex;
    id<MTLTexture> depthTex;
    uint32_t depthW;
    uint32_t depthH;
    id<MTLTexture> textures[VELO_MAX_TEXTURES];
    int texCount;
    id<MTLSamplerState> texSamp;
    id<MTLSamplerState> shadowSamp;
    id<MTLRenderPipelineState> shadowPip;
    id<MTLRenderPipelineState> pbrPip;
    id<MTLRenderPipelineState> pbrNotexPip;
    id<MTLDepthStencilState> depthLessWrite;
    dispatch_semaphore_t inflightSem;
    uint32_t frameIdx;
    id<MTLCommandBuffer> blitCmd;
    NSMutableArray *stagingKeepalive;
    MTLRenderPassDescriptor *shadowRpDesc;
    MTLRenderPassDescriptor *pbrRpDesc;
} VeloMetalCtx;

static VeloMetalCtx g_mtl;
static VeloSceneAssets g_assets;
static VeloSim g_sim;
static MustangSim g_msim;
static bool g_is_mustang = false;
static double g_last_t = 0.0;
static double g_hud_push_t = 0.0;
static float g_cur_ram = 0.0f;
static int32_t g_cur_therm = 0;

static UILabel *g_lbl_fps = nil;
static UILabel *g_lbl_meta = nil;
static UILabel *g_lbl_phase = nil;
static UILabel *g_lbl_summary = nil;
static UIView *g_summary_card = nil;
static UIButton *g_btn_bench = nil;

static uint8_t *velo_ios_read_asset(const char *filename, size_t *out_size, void *user) {
    (void)user;
    NSString *fname = [NSString stringWithUTF8String:filename];
    NSString *stem = [fname stringByDeletingPathExtension];
    NSString *ext = [fname pathExtension];
    NSURL *url = [NSBundle.mainBundle URLForResource:stem withExtension:ext subdirectory:@VELO_ASSETS_DIR];
    if (!url) url = [NSBundle.mainBundle URLForResource:stem withExtension:ext];
    if (!url) return NULL;
    NSData *d = [NSData dataWithContentsOfURL:url options:NSDataReadingMappedIfSafe error:nil];
    if (!d) return NULL;
    *out_size = d.length;
    uint8_t *buf = (uint8_t *)malloc(d.length);
    memcpy(buf, d.bytes, d.length);
    return buf;
}

static int velo_ios_create_solid(uint8_t r, uint8_t g, uint8_t b, uint8_t a, bool srgb, void *user) {
    (void)user;
    if (g_mtl.texCount >= VELO_MAX_TEXTURES) return -1;
    uint8_t px[4] = { r, g, b, a };
    MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:(srgb ? MTLPixelFormatRGBA8Unorm_sRGB : MTLPixelFormatRGBA8Unorm)
                                                                                    width:1 height:1 mipmapped:NO];
    desc.storageMode = MTLStorageModeShared;
    desc.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> tex = [g_mtl.device newTextureWithDescriptor:desc];
    [tex replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:px bytesPerRow:4];
    int tid = g_mtl.texCount++;
    g_mtl.textures[tid] = tex;
    return tid;
}

static uint32_t velo_mip_levels(uint32_t w, uint32_t h) {
    uint32_t m = w > h ? w : h;
    uint32_t levels = 1;
    while (m > 1) { m >>= 1; levels++; }
    return levels;
}

static int velo_ios_upload_tex(const uint8_t *pixels, size_t w, size_t h, size_t bpp, MTLPixelFormat fmt, bool mipmap) {
    if (g_mtl.texCount >= VELO_MAX_TEXTURES || !pixels || w == 0 || h == 0) return -1;
    size_t byteLen = w * h * bpp;
    MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt width:w height:h mipmapped:(mipmap ? YES : NO)];
    desc.mipmapLevelCount = mipmap ? velo_mip_levels((uint32_t)w, (uint32_t)h) : 1;
    desc.storageMode = MTLStorageModePrivate;
    desc.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> tex = [g_mtl.device newTextureWithDescriptor:desc];
    id<MTLBuffer> stg = [g_mtl.device newBufferWithBytes:pixels length:byteLen options:MTLResourceStorageModeShared];
    if (stg) [g_mtl.stagingKeepalive addObject:stg];

    if (!g_mtl.blitCmd) g_mtl.blitCmd = [g_mtl.queue commandBuffer];
    id<MTLBlitCommandEncoder> blit = [g_mtl.blitCmd blitCommandEncoder];
    [blit copyFromBuffer:stg sourceOffset:0 sourceBytesPerRow:(w * bpp) sourceBytesPerImage:byteLen
              sourceSize:MTLSizeMake(w, h, 1) toTexture:tex destinationSlice:0 destinationLevel:0
       destinationOrigin:MTLOriginMake(0, 0, 0)];
    if (desc.mipmapLevelCount > 1) [blit generateMipmapsForTexture:tex];
    [blit endEncoding];

    int tid = g_mtl.texCount++;
    g_mtl.textures[tid] = tex;
    return tid;
}

static uint8_t *velo_ios_decode_rgba(const uint8_t *png_bytes, size_t len, size_t *out_w, size_t *out_h) {
    if (!png_bytes || len == 0) return NULL;
    CFDataRef cf = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, png_bytes, (CFIndex)len, kCFAllocatorNull);
    CGImageSourceRef src = cf ? CGImageSourceCreateWithData(cf, NULL) : NULL;
    if (cf) CFRelease(cf);
    if (!src) return NULL;
    CGImageRef cgImg = CGImageSourceCreateImageAtIndex(src, 0, NULL);
    CFRelease(src);
    if (!cgImg) return NULL;

    size_t w = CGImageGetWidth(cgImg);
    size_t h = CGImageGetHeight(cgImg);
    if (w == 0 || h == 0) { CGImageRelease(cgImg); return NULL; }
    uint8_t *rgba = (uint8_t *)malloc(w * h * 4);
    if (!rgba) { CGImageRelease(cgImg); return NULL; }
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(rgba, w, h, 8, w * 4, cs,
                                             (CGBitmapInfo)kCGImageAlphaNoneSkipLast | kCGBitmapByteOrder32Big);
    CGContextDrawImage(ctx, CGRectMake(0, 0, (CGFloat)w, (CGFloat)h), cgImg);
    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);
    CGImageRelease(cgImg);
    *out_w = w; *out_h = h;
    return rgba;
}

static int velo_ios_create_tex(const uint8_t *png_bytes, size_t len, bool srgb, void *user) {
    (void)user;
    size_t w = 0, h = 0;
    uint8_t *rgba = velo_ios_decode_rgba(png_bytes, len, &w, &h);
    if (!rgba) return -1;
    int tid = velo_ios_upload_tex(rgba, w, h, 4, srgb ? MTLPixelFormatRGBA8Unorm_sRGB : MTLPixelFormatRGBA8Unorm, true);
    free(rgba);
    return tid;
}

static int velo_ios_create_packed_bcmr(const uint8_t *bc_png, size_t bc_len,
                                       const uint8_t *mr_png, size_t mr_len, void *user) {
    (void)user;
    if (g_mtl.texCount >= VELO_MAX_TEXTURES || !bc_png || bc_len == 0) return -1;
    size_t w = 0, h = 0;
    uint8_t *bc = velo_ios_decode_rgba(bc_png, bc_len, &w, &h);
    if (!bc) return -1;

    if (mr_png && mr_len > 0) {
        size_t mw = 0, mh = 0;
        uint8_t *mr = velo_ios_decode_rgba(mr_png, mr_len, &mw, &mh);
        if (mr) {
            if (mw == w && mh == h) {
                size_t npx = w * h;
                for (size_t i = 0; i < npx; i++) bc[i * 4 + 3] = mr[i * 4 + 1];
            } else {
                for (size_t y = 0; y < h; y++) {
                    size_t sy = (y * mh) / h;
                    for (size_t x = 0; x < w; x++) {
                        size_t sx = (x * mw) / w;
                        bc[(y * w + x) * 4 + 3] = mr[(sy * mw + sx) * 4 + 1];
                    }
                }
            }
            free(mr);
        }
    }
    int tid = velo_ios_upload_tex(bc, w, h, 4, MTLPixelFormatRGBA8Unorm_sRGB, true);
    free(bc);
    return tid;
}

static int velo_ios_create_norm_rg8(const uint8_t *nm_png, size_t nm_len, void *user) {
    (void)user;
    if (g_mtl.texCount >= VELO_MAX_TEXTURES || !nm_png || nm_len == 0) return -1;
    size_t w = 0, h = 0;
    uint8_t *rgba = velo_ios_decode_rgba(nm_png, nm_len, &w, &h);
    if (!rgba) return -1;
    size_t npx = w * h;
    uint8_t *rg = (uint8_t *)malloc(npx * 2);
    if (!rg) { free(rgba); return -1; }
    for (size_t i = 0; i < npx; i++) {
        rg[i * 2 + 0] = rgba[i * 4 + 0];
        rg[i * 2 + 1] = rgba[i * 4 + 1];
    }
    free(rgba);
    int tid = velo_ios_upload_tex(rg, w, h, 2, MTLPixelFormatRG8Unorm, true);
    free(rg);
    return tid;
}

static void velo_finish_bench(void) {
    VeloPhaseStats std_d = velo_compute_phase_stats(g_sim.std_dts, g_sim.std_n, VELO_PHASES[1]);
    VeloPhaseStats med_d = velo_compute_phase_stats(g_sim.med_dts, g_sim.med_n, VELO_PHASES[2]);
    VeloPhaseStats hvy_d = velo_compute_phase_stats(g_sim.hvy_dts, g_sim.hvy_n, VELO_PHASES[3]);
    double avg_fps = 0.0, p1_low = 0.0, avg_ms = 0.0;
    velo_compute_overall_stats(&g_sim, &avg_fps, &p1_low, &avg_ms);

    uint64_t tn = g_tel_total_samples > 0 ? g_tel_total_samples : 1;
    double avg_cpu = g_tel_sum_cpu / (double)tn;
    velo_tel_flush();

    NSDictionary * (^phaseDict)(VeloPhaseStats) = ^NSDictionary *(VeloPhaseStats s) {
        return @{
            @"duration_s": @(s.duration_s), @"frame_count": @(s.frame_count),
            @"avg_fps": @(s.avg_fps), @"p1_low_fps": @(s.p1_low_fps),
            @"avg_frame_ms": @(s.avg_frame_ms), @"p95_frame_ms": @(s.p95_frame_ms),
            @"p99_frame_ms": @(s.p99_frame_ms), @"active_halves": @(s.active_halves),
            @"active_chips": @(s.active_chips), @"active_meshes": @(s.active_meshes),
        };
    };

    NSDictionary *res = @{
        @"platform": @"velo",
        @"renderer": @"Velo (.velo -> Native Metal)",
        @"bundle_id": @VELO_APP_ID,
        @"asset_manifest_sha256": [NSString stringWithUTF8String:g_assets.manifest_sha256],
        @"device_model": @"iPhone",
        @"timestamp_iso": [[[NSISO8601DateFormatter alloc] init] stringFromDate:[NSDate date]],
        @"logs_split": @(g_sim.logs_split),
        @"overall_avg_fps": @(avg_fps),
        @"overall_p1_low_fps": @(p1_low),
        @"overall_avg_frame_ms": @(avg_ms),
        @"peak_ram_mb": @(round((double)g_tel_peak_ram * 100.0) / 100.0),
        @"avg_cpu_pct": @(round(avg_cpu * 100.0) / 100.0),
        @"thermal_start": @(g_tel_start_therm),
        @"thermal_peak": @(g_tel_peak_therm),
        @"battery_start_pct": @((double)g_tel_bat_start),
        @"battery_end_pct": @((double)velo_read_battery()),
        @"phases": @{ @"standard": phaseDict(std_d), @"medium": phaseDict(med_d), @"heavy": phaseDict(hvy_d) },
    };
    NSURL *docs = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
    if (docs) {
        NSData *jd = [NSJSONSerialization dataWithJSONObject:res options:0 error:nil];
        if (jd) [jd writeToURL:[docs URLByAppendingPathComponent:@"benchmark_result.json"] atomically:YES];
    }

    snprintf(g_sim.summary, sizeof(g_sim.summary),
             "Avg %.1f FPS | 1%% Low %.1f\nStd %.1f | Med %.1f | Hvy %.1f\nPeak RAM %.0f MB | Tex %d",
             avg_fps, p1_low, std_d.avg_fps, med_d.avg_fps, hvy_d.avg_fps, (double)g_tel_peak_ram, g_assets.unique_tex_count);
}

static void velo_finish_mustang_bench(void) {
    uint64_t tn = g_tel_total_samples > 0 ? g_tel_total_samples : 1;
    double avg_cpu = g_tel_sum_cpu / (double)tn;
    velo_tel_flush();

    NSString *iso = [[[NSISO8601DateFormatter alloc] init] stringFromDate:[NSDate date]];
    char jbuf[4096];
    int n = mustang_format_result_json(
        &g_msim, "velo", "Velo (.velo -> Native Metal)", "iPhone",
        iso ? iso.UTF8String : "2026-12-11T00:00:00Z",
        g_tel_peak_ram, (float)avg_cpu,
        g_tel_start_therm, g_tel_peak_therm,
        g_tel_bat_start, velo_read_battery(),
        jbuf, sizeof(jbuf)
    );
    NSURL *docs = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
    if (docs && n > 0) {
        NSData *jd = [NSData dataWithBytes:jbuf length:(NSUInteger)n];
        [jd writeToURL:[docs URLByAppendingPathComponent:@"mustang_result.json"] atomically:YES];
    }
    snprintf(g_msim.summary, sizeof(g_msim.summary),
             "1x %.1f FPS (1%% %.1f) | 10x %.1f FPS (1%% %.1f)\nPeak RAM %.0f MB · %dx 225K tris",
             g_msim.s_1x.avg_fps, g_msim.s_1x.p1_low_fps,
             g_msim.s_10x.avg_fps, g_msim.s_10x.p1_low_fps,
             (double)g_tel_peak_ram, MUSTANG_MAX_CARS);
}

@interface VeloVC : UIViewController
@property (nonatomic, strong) VeloMetalView *mtlView;
@property (nonatomic, strong) CADisplayLink *displayLink;
@end

@implementation VeloVC

- (void)loadView {
    self.mtlView = [[VeloMetalView alloc] initWithFrame:UIScreen.mainScreen.bounds];
    self.mtlView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.view = self.mtlView;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    mach_timebase_info(&g_tb);
    g_mtl.device = MTLCreateSystemDefaultDevice();
    g_mtl.queue = [g_mtl.device newCommandQueue];
    g_mtl.inflightSem = dispatch_semaphore_create(VELO_INFLIGHT);
    dispatch_semaphore_t semCap = g_mtl.inflightSem;
    g_mtl.cmdDoneBlock = [^(id<MTLCommandBuffer> b) { (void)b; dispatch_semaphore_signal(semCap); } copy];
    g_mtl.stagingKeepalive = [NSMutableArray array];

    CAMetalLayer *layer = self.mtlView.metalLayer;
    layer.device = g_mtl.device;
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    layer.framebufferOnly = YES;
    layer.contentsScale = UIScreen.mainScreen.scale;

    BOOL auto_mustang = NO;
    for (NSString *arg in NSProcessInfo.processInfo.arguments) {
        if ([arg isEqualToString:@"--mustang"] || [arg isEqualToString:@"-mustang"]) { auto_mustang = YES; }
    }
    NSString *menv = NSProcessInfo.processInfo.environment[@"MUSTANG_BENCHMARK"];
    if ([menv isEqualToString:@"1"] || [[menv lowercaseString] isEqualToString:@"true"]) { auto_mustang = YES; }
    g_is_mustang = (auto_mustang == YES);

    @autoreleasepool {
        BOOL loaded = g_is_mustang
            ? velo_load_mustang_assets_ex(&g_assets, velo_ios_read_asset, velo_ios_create_solid, velo_ios_create_tex,
                                          velo_ios_create_packed_bcmr, velo_ios_create_norm_rg8, NULL)
            : velo_load_scene_assets_ex(&g_assets, velo_ios_read_asset, velo_ios_create_solid, velo_ios_create_tex,
                                        velo_ios_create_packed_bcmr, velo_ios_create_norm_rg8, NULL);
        if (!loaded) {
            NSLog(@"[VELO] Failed to load ModelAssets!");
            abort();
        }
        NSLog(@"[VELO] Loaded %u verts (%u shadow pos), %u i16 / %u i32, %d unique tex (%d dedup hits)",
              g_assets.vert_count, g_assets.sh_vert_count, g_assets.index16_count, g_assets.index32_count,
              g_assets.unique_tex_count, g_assets.dedup_hits);
        if (g_mtl.blitCmd) {
            [g_mtl.blitCmd commit];
            [g_mtl.blitCmd waitUntilCompleted];
            g_mtl.blitCmd = nil;
        }
        [g_mtl.stagingKeepalive removeAllObjects];
        g_mtl.stagingKeepalive = nil;

        id<MTLCommandBuffer> up = [g_mtl.queue commandBuffer];
        id<MTLBlitCommandEncoder> bl = [up blitCommandEncoder];
        id<MTLBuffer> (^uploadBuf)(const void *, size_t) = ^id<MTLBuffer>(const void *ptr, size_t sz) {
            if (!ptr || sz == 0) return nil;
            id<MTLBuffer> stg = [g_mtl.device newBufferWithBytes:ptr length:sz options:MTLResourceStorageModeShared];
            id<MTLBuffer> dst = [g_mtl.device newBufferWithLength:sz options:MTLResourceStorageModePrivate];
            [bl copyFromBuffer:stg sourceOffset:0 toBuffer:dst destinationOffset:0 size:sz];
            return dst;
        };
        g_mtl.posBuf     = uploadBuf(g_assets.pos_verts,    (size_t)g_assets.vert_count       * sizeof(VeloPosVertex));
        g_mtl.normOctBuf = uploadBuf(g_assets.norm_oct,     (size_t)g_assets.vert_count       * sizeof(VeloNormOct));
        g_mtl.attrBuf    = g_assets.has_textured_prims
            ? uploadBuf(g_assets.attr_verts, (size_t)g_assets.vert_count * sizeof(VeloAttrVertex)) : nil;
        g_mtl.ibuf16     = uploadBuf(g_assets.indices16,    (size_t)g_assets.index16_count    * sizeof(uint16_t));
        g_mtl.ibuf32     = uploadBuf(g_assets.indices32,    (size_t)g_assets.index32_count    * sizeof(uint32_t));
        g_mtl.shPosBuf   = uploadBuf(g_assets.sh_pos_verts, (size_t)g_assets.sh_vert_count    * sizeof(VeloPosVertex));
        g_mtl.shIbuf16   = uploadBuf(g_assets.sh_indices16, (size_t)g_assets.sh_index16_count * sizeof(uint16_t));
        [bl endEncoding];
        [up commit];
        [up waitUntilCompleted];
        velo_free_cpu_geometry(&g_assets);
    }

    g_mtl.instBuf = [g_mtl.device newBufferWithLength:(size_t)VELO_INFLIGHT * (VELO_MAX_INSTANCES * 2u) * sizeof(velo_mat4_t)
                                              options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
    if (g_is_mustang) {
        g_mtl.notexInstBuf = [g_mtl.device newBufferWithLength:(size_t)VELO_INFLIGHT * VELO_MTL_MUSTANG_INST_CAP * sizeof(VeloInstMat)
                                                       options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
        g_mtl.shInstBuf = [g_mtl.device newBufferWithLength:(size_t)VELO_INFLIGHT * VELO_MTL_MUSTANG_INST_CAP * sizeof(velo_mat4_t)
                                                    options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
    }
    g_mtl.frameUboBuf = [g_mtl.device newBufferWithLength:(size_t)VELO_INFLIGHT * 256u
                                                  options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
    g_mtl.matUboBuf = [g_mtl.device newBufferWithLength:(size_t)VELO_MAX_PRIMS_TOTAL * 256u
                                                options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
    uint8_t *mptr = (uint8_t *)g_mtl.matUboBuf.contents;
    for (int p = 0; p < g_assets.prim_count && p < VELO_MAX_PRIMS_TOTAL; p++) {
        memcpy(mptr + (size_t)p * 256u, &g_assets.prims[p].mat, sizeof(VeloMaterialUniform));
    }

    MTLTextureDescriptor *shdDesc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth16Unorm
                                                                                       width:VELO_SHADOW_SIZE height:VELO_SHADOW_SIZE mipmapped:NO];
    shdDesc.storageMode = MTLStorageModePrivate;
    shdDesc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    g_mtl.shadowTex = [g_mtl.device newTextureWithDescriptor:shdDesc];

    MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
    sd.minFilter = MTLSamplerMinMagFilterLinear;
    sd.magFilter = MTLSamplerMinMagFilterLinear;
    sd.mipFilter = MTLSamplerMipFilterLinear;
    sd.sAddressMode = MTLSamplerAddressModeRepeat;
    sd.tAddressMode = MTLSamplerAddressModeRepeat;
    sd.maxAnisotropy = 4;
    g_mtl.texSamp = [g_mtl.device newSamplerStateWithDescriptor:sd];

    MTLSamplerDescriptor *ssd = [MTLSamplerDescriptor new];
    ssd.minFilter = MTLSamplerMinMagFilterLinear;
    ssd.magFilter = MTLSamplerMinMagFilterLinear;
    ssd.sAddressMode = MTLSamplerAddressModeClampToEdge;
    ssd.tAddressMode = MTLSamplerAddressModeClampToEdge;
    ssd.compareFunction = MTLCompareFunctionLessEqual;
    g_mtl.shadowSamp = [g_mtl.device newSamplerStateWithDescriptor:ssd];

    NSError *err = nil;
    MTLCompileOptions *opts = [MTLCompileOptions new];
    opts.mathMode = MTLMathModeFast;
    id<MTLLibrary> lib = [g_mtl.device newLibraryWithSource:[NSString stringWithUTF8String:VELO_MSL_SRC]
                                                    options:opts error:&err];
    if (!lib) { NSLog(@"MSL compile error: %@", err); abort(); }

    MTLVertexDescriptor *vdShadow = [MTLVertexDescriptor new];
    vdShadow.attributes[0].format = MTLVertexFormatFloat3; vdShadow.attributes[0].offset = 0;  vdShadow.attributes[0].bufferIndex = 0;
    vdShadow.attributes[3].format = MTLVertexFormatFloat4; vdShadow.attributes[3].offset = 0;  vdShadow.attributes[3].bufferIndex = 1;
    vdShadow.attributes[4].format = MTLVertexFormatFloat4; vdShadow.attributes[4].offset = 16; vdShadow.attributes[4].bufferIndex = 1;
    vdShadow.attributes[5].format = MTLVertexFormatFloat4; vdShadow.attributes[5].offset = 32; vdShadow.attributes[5].bufferIndex = 1;
    vdShadow.attributes[6].format = MTLVertexFormatFloat4; vdShadow.attributes[6].offset = 48; vdShadow.attributes[6].bufferIndex = 1;
    vdShadow.layouts[0].stride = sizeof(VeloPosVertex);
    vdShadow.layouts[1].stride = sizeof(velo_mat4_t);
    vdShadow.layouts[1].stepFunction = MTLVertexStepFunctionPerInstance;
    vdShadow.layouts[1].stepRate = 1;

    MTLRenderPipelineDescriptor *sp = [MTLRenderPipelineDescriptor new];
    sp.vertexFunction = [lib newFunctionWithName:@"vs_shadow"];
    sp.fragmentFunction = nil;
    sp.vertexDescriptor = vdShadow;
    sp.colorAttachments[0].pixelFormat = MTLPixelFormatInvalid;
    sp.depthAttachmentPixelFormat = MTLPixelFormatDepth16Unorm;
    g_mtl.shadowPip = [g_mtl.device newRenderPipelineStateWithDescriptor:sp error:&err];
    if (!g_mtl.shadowPip) { NSLog(@"[VELO] shadowPip error: %@", err); abort(); }

    MTLVertexDescriptor *vdPbr = [MTLVertexDescriptor new];
    vdPbr.attributes[0].format = MTLVertexFormatFloat3;           vdPbr.attributes[0].offset = 0;                              vdPbr.attributes[0].bufferIndex = 0;
    vdPbr.attributes[1].format = MTLVertexFormatShort4Normalized; vdPbr.attributes[1].offset = offsetof(VeloAttrVertex, norm); vdPbr.attributes[1].bufferIndex = 4;
    vdPbr.attributes[2].format = MTLVertexFormatHalf2;            vdPbr.attributes[2].offset = offsetof(VeloAttrVertex, uv);   vdPbr.attributes[2].bufferIndex = 4;
    vdPbr.attributes[3].format = MTLVertexFormatFloat4;           vdPbr.attributes[3].offset = 0;                              vdPbr.attributes[3].bufferIndex = 1;
    vdPbr.attributes[4].format = MTLVertexFormatFloat4;           vdPbr.attributes[4].offset = 16;                             vdPbr.attributes[4].bufferIndex = 1;
    vdPbr.attributes[5].format = MTLVertexFormatFloat4;           vdPbr.attributes[5].offset = 32;                             vdPbr.attributes[5].bufferIndex = 1;
    vdPbr.attributes[6].format = MTLVertexFormatFloat4;           vdPbr.attributes[6].offset = 48;                             vdPbr.attributes[6].bufferIndex = 1;
    vdPbr.attributes[7].format = MTLVertexFormatChar4Normalized;  vdPbr.attributes[7].offset = offsetof(VeloAttrVertex, tang); vdPbr.attributes[7].bufferIndex = 4;
    vdPbr.layouts[0].stride = sizeof(VeloPosVertex);
    vdPbr.layouts[1].stride = sizeof(velo_mat4_t);
    vdPbr.layouts[1].stepFunction = MTLVertexStepFunctionPerInstance;
    vdPbr.layouts[1].stepRate = 1;
    vdPbr.layouts[4].stride = sizeof(VeloAttrVertex);

    MTLRenderPipelineDescriptor *pp = [MTLRenderPipelineDescriptor new];
    pp.vertexFunction = [lib newFunctionWithName:@"vs_pbr"];
    pp.fragmentFunction = [lib newFunctionWithName:@"fs_pbr"];
    pp.vertexDescriptor = vdPbr;
    pp.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    pp.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
    g_mtl.pbrPip = [g_mtl.device newRenderPipelineStateWithDescriptor:pp error:&err];
    if (!g_mtl.pbrPip) { NSLog(@"[VELO] pbrPip error: %@", err); abort(); }

    MTLVertexDescriptor *vdNotex = [MTLVertexDescriptor new];
    vdNotex.attributes[0].format = MTLVertexFormatFloat3;           vdNotex.attributes[0].offset = 0;                                        vdNotex.attributes[0].bufferIndex = 0;
    vdNotex.attributes[1].format = MTLVertexFormatShort2Normalized; vdNotex.attributes[1].offset = 0;                                        vdNotex.attributes[1].bufferIndex = 4;
    vdNotex.attributes[3].format = MTLVertexFormatFloat4;           vdNotex.attributes[3].offset = offsetof(VeloInstMat, model) + 0;         vdNotex.attributes[3].bufferIndex = 1;
    vdNotex.attributes[4].format = MTLVertexFormatFloat4;           vdNotex.attributes[4].offset = offsetof(VeloInstMat, model) + 16;        vdNotex.attributes[4].bufferIndex = 1;
    vdNotex.attributes[5].format = MTLVertexFormatFloat4;           vdNotex.attributes[5].offset = offsetof(VeloInstMat, model) + 32;        vdNotex.attributes[5].bufferIndex = 1;
    vdNotex.attributes[6].format = MTLVertexFormatFloat4;           vdNotex.attributes[6].offset = offsetof(VeloInstMat, model) + 48;        vdNotex.attributes[6].bufferIndex = 1;
    vdNotex.attributes[8].format = MTLVertexFormatFloat4;           vdNotex.attributes[8].offset = offsetof(VeloInstMat, mvp) + 0;           vdNotex.attributes[8].bufferIndex = 1;
    vdNotex.attributes[9].format = MTLVertexFormatFloat4;           vdNotex.attributes[9].offset = offsetof(VeloInstMat, mvp) + 16;          vdNotex.attributes[9].bufferIndex = 1;
    vdNotex.attributes[10].format = MTLVertexFormatFloat4;          vdNotex.attributes[10].offset = offsetof(VeloInstMat, mvp) + 32;         vdNotex.attributes[10].bufferIndex = 1;
    vdNotex.attributes[11].format = MTLVertexFormatFloat4;          vdNotex.attributes[11].offset = offsetof(VeloInstMat, mvp) + 48;         vdNotex.attributes[11].bufferIndex = 1;
    vdNotex.layouts[0].stride = sizeof(VeloPosVertex);
    vdNotex.layouts[1].stride = sizeof(VeloInstMat);
    vdNotex.layouts[1].stepFunction = MTLVertexStepFunctionPerInstance;
    vdNotex.layouts[1].stepRate = 1;
    vdNotex.layouts[4].stride = sizeof(VeloNormOct);

    MTLRenderPipelineDescriptor *np = [MTLRenderPipelineDescriptor new];
    np.vertexFunction = [lib newFunctionWithName:@"vs_pbr_notex"];
    np.fragmentFunction = [lib newFunctionWithName:@"fs_pbr_notex"];
    np.vertexDescriptor = vdNotex;
    np.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    np.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
    g_mtl.pbrNotexPip = [g_mtl.device newRenderPipelineStateWithDescriptor:np error:&err];
    if (!g_mtl.pbrNotexPip) { NSLog(@"[VELO] pbrNotexPip error: %@", err); abort(); }

    MTLDepthStencilDescriptor *dsd = [MTLDepthStencilDescriptor new];
    dsd.depthCompareFunction = MTLCompareFunctionLess;
    dsd.depthWriteEnabled = YES;
    g_mtl.depthLessWrite = [g_mtl.device newDepthStencilStateWithDescriptor:dsd];

    g_mtl.shadowRpDesc = [MTLRenderPassDescriptor renderPassDescriptor];
    g_mtl.shadowRpDesc.depthAttachment.texture = g_mtl.shadowTex;
    g_mtl.shadowRpDesc.depthAttachment.loadAction = MTLLoadActionClear;
    g_mtl.shadowRpDesc.depthAttachment.storeAction = MTLStoreActionStore;
    g_mtl.shadowRpDesc.depthAttachment.clearDepth = 1.0;

    g_mtl.pbrRpDesc = [MTLRenderPassDescriptor renderPassDescriptor];
    g_mtl.pbrRpDesc.colorAttachments[0].loadAction = MTLLoadActionClear;
    g_mtl.pbrRpDesc.colorAttachments[0].storeAction = MTLStoreActionStore;
    g_mtl.pbrRpDesc.colorAttachments[0].clearColor = g_is_mustang
        ? MTLClearColorMake(0.11, 0.13, 0.17, 1.0)
        : MTLClearColorMake(VELO_CLEAR_R, VELO_CLEAR_G, VELO_CLEAR_B, VELO_CLEAR_A);
    g_mtl.pbrRpDesc.depthAttachment.loadAction = MTLLoadActionClear;
    g_mtl.pbrRpDesc.depthAttachment.storeAction = VELO_MEMORYLESS_DEPTH ? MTLStoreActionDontCare : MTLStoreActionStore;
    g_mtl.pbrRpDesc.depthAttachment.clearDepth = 1.0;

    velo_sim_init(&g_sim);
    mustang_sim_init(&g_msim);
    g_last_t = velo_now_sec();

    UIApplication.sharedApplication.idleTimerDisabled = YES;
    UIDevice.currentDevice.batteryMonitoringEnabled = YES;
    velo_tel_reset();
    dispatch_queue_t q = dispatch_queue_create("com.gameme.velo.telemetry", DISPATCH_QUEUE_SERIAL);
    g_tel_timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, q);
    dispatch_source_set_timer(g_tel_timer, dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC), 500 * NSEC_PER_MSEC, 50 * NSEC_PER_MSEC);
    dispatch_source_set_event_handler(g_tel_timer, ^{ velo_tel_tick(); });
    dispatch_resume(g_tel_timer);
    g_cur_ram = g_tel_peak_ram;
    g_cur_therm = g_tel_start_therm;

    [self installHud];

    if (g_is_mustang) {
        velo_tel_reset();
        mustang_sim_start_bench(&g_msim);
    } else {
        for (NSString *arg in NSProcessInfo.processInfo.arguments) {
            if ([arg isEqualToString:@"--benchmark"] || [arg isEqualToString:@"-benchmark"]) {
                velo_tel_reset();
                velo_sim_start_bench(&g_sim);
            }
        }
        NSString *env = NSProcessInfo.processInfo.environment[@"TIMBER_BENCHMARK"];
        if ([env isEqualToString:@"1"] || [[env lowercaseString] isEqualToString:@"true"]) {
            velo_tel_reset();
            velo_sim_start_bench(&g_sim);
        }
    }

    self.displayLink = [CADisplayLink displayLinkWithTarget:self selector:@selector(onFrame:)];
    self.displayLink.preferredFrameRateRange = CAFrameRateRangeMake(60, 60, 60);
    [self.displayLink addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
}

- (void)installHud {
    UIView *root = self.view;
    UITapGestureRecognizer *tap = [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(onSceneTap)];
    tap.cancelsTouchesInView = NO;
    [root addGestureRecognizer:tap];

    UIView *topCard = [[UIView alloc] initWithFrame:CGRectMake(14, 56, root.bounds.size.width - 28, 72)];
    topCard.backgroundColor = [UIColor colorWithRed:0.05f green:0.08f blue:0.12f alpha:0.84f];
    topCard.layer.cornerRadius = 12;
    topCard.clipsToBounds = YES;
    topCard.userInteractionEnabled = NO;

    UILabel *title = [[UILabel alloc] initWithFrame:CGRectMake(12, 8, 220, 16)];
    title.text = g_is_mustang ? @"MUSTANGBENCH · VELO" : @VELO_HUD_TITLE;
    title.font = [UIFont monospacedSystemFontOfSize:11 weight:UIFontWeightBold];
    title.textColor = [UIColor colorWithRed:0.02f green:0.84f blue:0.63f alpha:1.0f];

    g_lbl_phase = [[UILabel alloc] initWithFrame:CGRectMake(topCard.bounds.size.width - 140, 8, 128, 16)];
    g_lbl_phase.text = @"INTERACTIVE";
    g_lbl_phase.textAlignment = NSTextAlignmentRight;
    g_lbl_phase.font = [UIFont monospacedSystemFontOfSize:11 weight:UIFontWeightBold];
    g_lbl_phase.textColor = [UIColor colorWithRed:1.0f green:0.82f blue:0.40f alpha:1.0f];

    g_lbl_fps = [[UILabel alloc] initWithFrame:CGRectMake(12, 26, topCard.bounds.size.width - 24, 22)];
    g_lbl_fps.text = @"60.0 FPS · 4 meshes";
    g_lbl_fps.font = [UIFont monospacedSystemFontOfSize:16 weight:UIFontWeightBold];
    g_lbl_fps.textColor = UIColor.whiteColor;

    g_lbl_meta = [[UILabel alloc] initWithFrame:CGRectMake(12, 50, topCard.bounds.size.width - 24, 16)];
    g_lbl_meta.text = @"RAM 0 MB · Nominal · Logs 0";
    g_lbl_meta.font = [UIFont monospacedSystemFontOfSize:11 weight:UIFontWeightRegular];
    g_lbl_meta.textColor = [UIColor colorWithWhite:0.78f alpha:1.0f];

    [topCard addSubview:title];
    [topCard addSubview:g_lbl_phase];
    [topCard addSubview:g_lbl_fps];
    [topCard addSubview:g_lbl_meta];
    [root addSubview:topCard];

    g_summary_card = [[UIView alloc] initWithFrame:CGRectMake(14, root.bounds.size.height - 166, root.bounds.size.width - 28, 66)];
    g_summary_card.backgroundColor = [UIColor colorWithRed:0.05f green:0.08f blue:0.12f alpha:0.84f];
    g_summary_card.layer.cornerRadius = 12;
    g_summary_card.hidden = YES;
    g_lbl_summary = [[UILabel alloc] initWithFrame:CGRectMake(12, 6, g_summary_card.bounds.size.width - 24, 54)];
    g_lbl_summary.numberOfLines = 3;
    g_lbl_summary.font = [UIFont monospacedSystemFontOfSize:11 weight:UIFontWeightMedium];
    g_lbl_summary.textColor = [UIColor colorWithWhite:0.92f alpha:1.0f];
    [g_summary_card addSubview:g_lbl_summary];
    [root addSubview:g_summary_card];

    g_btn_bench = [UIButton buttonWithType:UIButtonTypeSystem];
    g_btn_bench.frame = CGRectMake(14, root.bounds.size.height - 88, root.bounds.size.width - 28, 46);
    g_btn_bench.backgroundColor = [UIColor colorWithRed:0.02f green:0.84f blue:0.63f alpha:1.0f];
    g_btn_bench.layer.cornerRadius = 12;
    [g_btn_bench setTitle:@VELO_HUD_BUTTON forState:UIControlStateNormal];
    [g_btn_bench setTitleColor:UIColor.blackColor forState:UIControlStateNormal];
    g_btn_bench.titleLabel.font = [UIFont monospacedSystemFontOfSize:14 weight:UIFontWeightBold];
    [g_btn_bench addTarget:self action:@selector(onBenchTap) forControlEvents:UIControlEventTouchUpInside];
    [root addSubview:g_btn_bench];
}

- (void)onSceneTap { if (!g_is_mustang && !velo_bench_is_active(g_sim.bench_phase)) velo_trigger_chop(&g_sim); }
- (void)onBenchTap {
    velo_tel_reset();
    if (g_is_mustang) mustang_sim_start_bench(&g_msim);
    else velo_sim_start_bench(&g_sim);
}

- (void)ensureDepthForW:(uint32_t)w h:(uint32_t)h {
    if (g_mtl.depthTex && g_mtl.depthW == w && g_mtl.depthH == h) return;
    MTLTextureDescriptor *dd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                                                  width:w height:h mipmapped:NO];
    dd.storageMode = VELO_MEMORYLESS_DEPTH ? MTLStorageModeMemoryless : MTLStorageModePrivate;
    dd.usage = MTLTextureUsageRenderTarget;
    g_mtl.depthTex = [g_mtl.device newTextureWithDescriptor:dd];
    g_mtl.depthW = w;
    g_mtl.depthH = h;
}

- (void)onFrame:(CADisplayLink *)link {
    (void)link;
    dispatch_semaphore_wait(g_mtl.inflightSem, DISPATCH_TIME_FOREVER);

    double now = velo_now_sec();
    double raw_dt = now - g_last_t;
    g_last_t = now;
    if (raw_dt < 1.0 / 240.0) raw_dt = 1.0 / 240.0;
    double max_dt = g_is_mustang ? 0.5 : 0.1;
    if (raw_dt > max_dt) raw_dt = max_dt;

    CGSize dsz = self.mtlView.metalLayer.bounds.size;
    CGFloat sc = self.mtlView.metalLayer.contentsScale;
    uint32_t pw = (uint32_t)(dsz.width * sc);
    uint32_t ph = (uint32_t)(dsz.height * sc);
    if (pw < 1) pw = 1; if (ph < 1) ph = 1;
    if (self.mtlView.metalLayer.drawableSize.width != pw || self.mtlView.metalLayer.drawableSize.height != ph) {
        self.mtlView.metalLayer.drawableSize = CGSizeMake(pw, ph);
    }

    uint32_t slot = g_mtl.frameIdx % VELO_INFLIGHT;
    g_mtl.frameIdx++;
    size_t slotInstOffset = (size_t)slot * (VELO_MAX_INSTANCES * 2u) * sizeof(velo_mat4_t);
    size_t shInstOffset = slotInstOffset + (size_t)VELO_MAX_INSTANCES * sizeof(velo_mat4_t);
    size_t slotUboOffset = (size_t)slot * 256u;
    velo_mat4_t *instPtr = (velo_mat4_t *)((uint8_t *)g_mtl.instBuf.contents + slotInstOffset);
    velo_mat4_t *lmvpPtr = instPtr + VELO_MAX_INSTANCES;
    void *uboSlotPtr = (uint8_t *)g_mtl.frameUboBuf.contents + slotUboOffset;

    static const int shadow_casters[5] = {
        VELO_MESH_stump, VELO_MESH_log_whole, VELO_MESH_axe, VELO_MESH_half_left, VELO_MESH_half_right
    };
    float aspect = (float)pw / (float)ph;
    MustangFrameUniforms mfu;
    size_t nxSlotOff = 0, shSlotOff = 0;
    if (g_is_mustang) {
        bool finished = mustang_sim_step_frame(&g_msim, raw_dt, aspect, &mfu);
        nxSlotOff = (size_t)slot * VELO_MTL_MUSTANG_INST_CAP * sizeof(VeloInstMat);
        shSlotOff = (size_t)slot * VELO_MTL_MUSTANG_INST_CAP * sizeof(velo_mat4_t);
        VeloInstMat *nxSlice = (VeloInstMat *)((uint8_t *)g_mtl.notexInstBuf.contents + nxSlotOff);
        velo_mat4_t *shSlice = (velo_mat4_t *)((uint8_t *)g_mtl.shInstBuf.contents + shSlotOff);
        const float *vp = (const float *)&mfu.view_proj;
        const float *lvp = (const float *)&mfu.light_view_proj;
        memcpy(nxSlice[0].model, &g_msim.floor_model, 64);
        velo_mul_m4_raw(nxSlice[0].mvp, vp, nxSlice[0].model);
        const float *cm = (const float *)g_msim.car_models;
        for (int ci = 0; ci < g_msim.active_cars; ci++) {
            memcpy(nxSlice[1 + ci].model, &cm[ci * 16], 64);
            velo_mul_m4_raw(nxSlice[1 + ci].mvp, vp, &cm[ci * 16]);
            velo_mul_m4_raw(&shSlice[ci].c[0][0], lvp, &cm[ci * 16]);
        }
        memcpy(uboSlotPtr, &mfu, sizeof(mfu));
        if (finished) velo_finish_mustang_bench();
    } else {
        VeloFrameUniforms fu;
        bool finished = velo_sim_step_frame(&g_sim, raw_dt, instPtr, &fu, aspect);
        const float *lvp = (const float *)&fu.light_view_proj;
        for (int sci_i = 0; sci_i < 5; sci_i++) {
            VeloDrawRange r = g_sim.draw_ranges[shadow_casters[sci_i]];
            for (int k = 0; k < r.count; k++) {
                velo_mul_m4_raw(&lmvpPtr[r.base + k].c[0][0], lvp, &instPtr[r.base + k].c[0][0]);
            }
        }
        memcpy(uboSlotPtr, &fu, sizeof(fu));
        if (finished) velo_finish_bench();
    }

    id<MTLCommandBuffer> cmd = [g_mtl.queue commandBufferWithUnretainedReferences];
    [cmd addCompletedHandler:g_mtl.cmdDoneBlock];

    // Pass 1: Depth-Only 1024x1024 Shadow Map (lossless 16-bit dedup + Forsyth cache opt)
    id<MTLRenderCommandEncoder> se = [cmd renderCommandEncoderWithDescriptor:g_mtl.shadowRpDesc];
    [se setRenderPipelineState:g_mtl.shadowPip];
    [se setDepthStencilState:g_mtl.depthLessWrite];
    [se setCullMode:MTLCullModeBack];
    [se setFrontFacingWinding:MTLWindingCounterClockwise];
    [se setDepthBias:0.0f slopeScale:2.0f clamp:0.0f];
    int sh_vmode = -1; // 0 = shPosBuf, 1 = posBuf
    if (g_is_mustang) {
        [se setVertexBuffer:g_mtl.shInstBuf offset:shSlotOff atIndex:1];
        uint32_t ac = (uint32_t)g_msim.active_cars;
        if (ac > 0) {
            VeloMeshDesc md = g_assets.meshes[0];
            for (int p = 0; p < md.prim_count; p++) {
                VeloPrimDesc pd = g_assets.prims[md.prim_offset + p];
                if (pd.sh_index_count == 0) continue;
                int want = pd.sh_use_idx16 ? 0 : 1;
                if (want != sh_vmode) {
                    sh_vmode = want;
                    [se setVertexBuffer:(want == 0 ? g_mtl.shPosBuf : g_mtl.posBuf) offset:0 atIndex:0];
                }
                [se drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:pd.sh_index_count
                                indexType:(pd.sh_use_idx16 ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32)
                              indexBuffer:(pd.sh_use_idx16 ? g_mtl.shIbuf16 : g_mtl.ibuf32)
                        indexBufferOffset:(NSUInteger)pd.sh_index_offset * (pd.sh_use_idx16 ? 2u : 4u)
                            instanceCount:(NSUInteger)ac
                               baseVertex:(NSInteger)pd.sh_vertex_offset baseInstance:0];
            }
        }
    } else {
        [se setVertexBuffer:g_mtl.instBuf offset:shInstOffset atIndex:1];
        for (int sci_i = 0; sci_i < 5; sci_i++) {
            int m = shadow_casters[sci_i];
            VeloDrawRange r = g_sim.draw_ranges[m];
            if (r.count <= 0) continue;
            [se setVertexBufferOffset:shInstOffset + (NSUInteger)r.base * sizeof(velo_mat4_t) atIndex:1];
            VeloMeshDesc md = g_assets.meshes[m];
            for (int p = 0; p < md.prim_count; p++) {
                VeloPrimDesc pd = g_assets.prims[md.prim_offset + p];
                if (pd.sh_index_count == 0) continue;
                int want = pd.sh_use_idx16 ? 0 : 1;
                if (want != sh_vmode) {
                    sh_vmode = want;
                    [se setVertexBuffer:(want == 0 ? g_mtl.shPosBuf : g_mtl.posBuf) offset:0 atIndex:0];
                }
                [se drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:pd.sh_index_count
                                indexType:(pd.sh_use_idx16 ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32)
                              indexBuffer:(pd.sh_use_idx16 ? g_mtl.shIbuf16 : g_mtl.ibuf32)
                        indexBufferOffset:(NSUInteger)pd.sh_index_offset * (pd.sh_use_idx16 ? 2u : 4u)
                            instanceCount:(NSUInteger)r.count
                               baseVertex:(NSInteger)pd.sh_vertex_offset baseInstance:0];
            }
        }
    }
    [se endEncoding];

    id<CAMetalDrawable> drawable = [self.mtlView.metalLayer nextDrawable];
    if (!drawable) {
        dispatch_semaphore_signal(g_mtl.inflightSem);
        return;
    }
    [self ensureDepthForW:(uint32_t)drawable.texture.width h:(uint32_t)drawable.texture.height];

    // Pass 2: Main PBR Pass (Mustangs-first Early-Z + 4B Oct Normals + 1 instanced draw/prim)
    g_mtl.pbrRpDesc.colorAttachments[0].texture = drawable.texture;
    g_mtl.pbrRpDesc.depthAttachment.texture = g_mtl.depthTex;

    id<MTLRenderCommandEncoder> pe = [cmd renderCommandEncoderWithDescriptor:g_mtl.pbrRpDesc];
    [pe setDepthStencilState:g_mtl.depthLessWrite];
    [pe setCullMode:MTLCullModeBack];
    [pe setFrontFacingWinding:MTLWindingCounterClockwise];
    [pe setVertexBuffer:g_mtl.posBuf offset:0 atIndex:0];
    [pe setFragmentBuffer:g_mtl.frameUboBuf offset:(NSUInteger)slotUboOffset atIndex:2];
    [pe setFragmentBuffer:g_mtl.matUboBuf offset:0 atIndex:3];
    [pe setFragmentSamplerState:g_mtl.texSamp atIndex:0];
    [pe setFragmentSamplerState:g_mtl.shadowSamp atIndex:1];
    [pe setFragmentTexture:g_mtl.shadowTex atIndex:2];

    if (g_is_mustang) {
        [pe setRenderPipelineState:g_mtl.pbrNotexPip];
        [pe setVertexBuffer:g_mtl.notexInstBuf offset:nxSlotOff atIndex:1];
        [pe setVertexBuffer:g_mtl.normOctBuf offset:0 atIndex:4];
        uint32_t ac = (uint32_t)g_msim.active_cars;
        const int draw_meshes[2] = { 0, 1 };
        for (int di = 0; di < 2; di++) {
            int m = draw_meshes[di];
            if (m == 0 && ac == 0) continue;
            VeloMeshDesc md = g_assets.meshes[m];
            for (int p = 0; p < md.prim_count; p++) {
                int pidx = md.prim_offset + p;
                VeloPrimDesc pd = g_assets.prims[pidx];
                [pe setFragmentBufferOffset:(NSUInteger)pidx * 256u atIndex:3];
                [pe drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:pd.index_count
                                indexType:(pd.use_idx16 ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32)
                              indexBuffer:(pd.use_idx16 ? g_mtl.ibuf16 : g_mtl.ibuf32)
                        indexBufferOffset:(NSUInteger)pd.index_offset * (pd.use_idx16 ? 2u : 4u)
                            instanceCount:(m == 0 ? (NSUInteger)ac : 1u)
                               baseVertex:(NSInteger)pd.vertex_offset
                             baseInstance:(m == 0 ? 1u : 0u)];
            }
        }
    } else {
        [pe setRenderPipelineState:g_mtl.pbrPip];
        [pe setVertexBuffer:g_mtl.instBuf offset:slotInstOffset atIndex:1];
        [pe setVertexBuffer:g_mtl.frameUboBuf offset:(NSUInteger)slotUboOffset atIndex:2];
        [pe setVertexBuffer:g_mtl.attrBuf offset:0 atIndex:4];
        int cur_bc = -1, cur_nm = -1;
        static const int draw_order[VELO_MESH_COUNT] = {
            VELO_MESH_axe, VELO_MESH_log_whole, VELO_MESH_stump,
            VELO_MESH_half_left, VELO_MESH_half_right, VELO_MESH_chip, VELO_MESH_clearing
        };
        for (int di = 0; di < VELO_MESH_COUNT; di++) {
            int m = draw_order[di];
            VeloDrawRange r = g_sim.draw_ranges[m];
            if (r.count <= 0) continue;
            [pe setVertexBufferOffset:slotInstOffset + (NSUInteger)r.base * sizeof(velo_mat4_t) atIndex:1];
            VeloMeshDesc md = g_assets.meshes[m];
            for (int p = 0; p < md.prim_count; p++) {
                int pidx = md.prim_offset + p;
                VeloPrimDesc pd = g_assets.prims[pidx];
                if (pd.bc_tex != cur_bc) { cur_bc = pd.bc_tex; [pe setFragmentTexture:g_mtl.textures[cur_bc] atIndex:0]; }
                if (pd.nm_tex != cur_nm) { cur_nm = pd.nm_tex; [pe setFragmentTexture:g_mtl.textures[cur_nm] atIndex:1]; }
                [pe setFragmentBufferOffset:(NSUInteger)pidx * 256u atIndex:3];
                [pe drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:pd.index_count
                                indexType:(pd.use_idx16 ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32)
                              indexBuffer:(pd.use_idx16 ? g_mtl.ibuf16 : g_mtl.ibuf32)
                        indexBufferOffset:(NSUInteger)pd.index_offset * (pd.use_idx16 ? 2u : 4u)
                            instanceCount:(NSUInteger)r.count
                               baseVertex:(NSInteger)pd.vertex_offset baseInstance:0];
            }
        }
    }
    [pe endEncoding];
    [cmd presentDrawable:drawable];
    [cmd commit];

    g_hud_push_t += raw_dt;
    if (g_hud_push_t >= 0.25) {
        g_hud_push_t = 0.0;
        g_cur_ram = g_tel_peak_ram;
        g_cur_therm = g_tel_peak_therm;
        static const char *tlabels[] = { "Nominal", "Fair", "Serious", "Critical" };
        const char *tl = (g_cur_therm >= 0 && g_cur_therm <= 3) ? tlabels[g_cur_therm] : "?";
        if (g_is_mustang) {
            g_lbl_fps.text = [NSString stringWithFormat:@"%.1f FPS (%.1f ms) · %d cars", g_msim.hud_fps, g_msim.hud_ms, g_msim.active_cars];
            g_lbl_meta.text = [NSString stringWithFormat:@"RAM %.0f MB · %s · %d tris", g_cur_ram, tl, g_msim.active_tris];
        } else {
            g_lbl_fps.text = [NSString stringWithFormat:@"%.1f FPS (%.1f ms) · %d meshes", g_sim.hud_fps, g_sim.hud_ms, g_sim.active_meshes];
            g_lbl_meta.text = [NSString stringWithFormat:@"RAM %.0f MB · %s · Logs %u", g_cur_ram, tl, g_sim.logs_split];
        }
        static int s_last_bench = -1;
        static int s_last_pct = -1;
        static const char *s_last_phase = NULL;
        bool cur_is_bench = g_is_mustang ? g_msim.is_bench : velo_bench_is_active(g_sim.bench_phase);
        bool cur_done = g_is_mustang ? g_msim.bench_done : velo_bench_is_done(g_sim.bench_phase);
        double cur_elapsed = g_is_mustang ? g_msim.elapsed : g_sim.bench_elapsed;
        double cur_dur = g_is_mustang ? MUSTANG_DURATION_S : VELO_BENCH_DURATION_S;
        const char *cur_phase = g_is_mustang ? g_msim.phase_label : velo_bench_phase_label(g_sim.bench_phase);
        const char *cur_sum = g_is_mustang ? g_msim.summary : g_sim.summary;
        if (cur_is_bench) {
            int pct = (int)fmin(100.0, (cur_elapsed / cur_dur) * 100.0);
            if (pct != s_last_pct || s_last_phase != cur_phase) {
                s_last_pct = pct;
                s_last_phase = cur_phase;
                g_lbl_phase.text = [NSString stringWithFormat:@"%s · %d%%", cur_phase, pct];
            }
            if (s_last_bench != 1) {
                s_last_bench = 1;
                g_btn_bench.enabled = NO;
                [g_btn_bench setTitle:@"RUNNING..." forState:UIControlStateNormal];
                g_summary_card.hidden = YES;
            }
        } else {
            s_last_pct = -1;
            if (s_last_phase != cur_phase) {
                s_last_phase = cur_phase;
                g_lbl_phase.text = [NSString stringWithUTF8String:cur_phase];
            }
            if (s_last_bench != 0) {
                s_last_bench = 0;
                g_btn_bench.enabled = YES;
                [g_btn_bench setTitle:@VELO_HUD_BUTTON forState:UIControlStateNormal];
            }
            if (cur_done && g_summary_card.hidden) {
                g_lbl_summary.text = [NSString stringWithUTF8String:cur_sum];
                g_summary_card.hidden = NO;
            }
        }
    }
}

- (UIInterfaceOrientationMask)supportedInterfaceOrientations { return UIInterfaceOrientationMaskPortrait; }
- (BOOL)prefersStatusBarHidden { return YES; }
@end

@interface VeloSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property (nonatomic, strong) UIWindow *window;
@end

@implementation VeloSceneDelegate
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)connectionOptions {
    (void)session; (void)connectionOptions;
    if (![scene isKindOfClass:[UIWindowScene class]]) return;
    UIWindowScene *ws = (UIWindowScene *)scene;
    self.window = [[UIWindow alloc] initWithWindowScene:ws];
    self.window.rootViewController = [VeloVC new];
    [self.window makeKeyAndVisible];
}
@end

@interface VeloAppDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation VeloAppDelegate
- (UISceneConfiguration *)application:(UIApplication *)application
configurationForConnectingSceneSession:(UISceneSession *)connectingSceneSession
                               options:(UISceneConnectionOptions *)options {
    (void)application; (void)options;
    UISceneConfiguration *cfg = [[UISceneConfiguration alloc] initWithName:@"Default Configuration"
                                                                sessionRole:connectingSceneSession.role];
    cfg.delegateClass = [VeloSceneDelegate class];
    return cfg;
}
@end

int main(int argc, char *argv[]) {
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([VeloAppDelegate class]));
    }
}
