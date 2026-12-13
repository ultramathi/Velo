/*
 * vl_platform_apple.m — Velo 1.0 Shared Apple Metal (3D) + CoreGraphics/CoreText (Flexbox UI)
 * + CoreAudio Synth + NSUserDefaults + NSURLSession Host for macOS & iOS.
 */
#import <TargetConditionals.h>
#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#else
#import <Cocoa/Cocoa.h>
#endif
#import <AudioToolbox/AudioToolbox.h>
#import <CoreText/CoreText.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <math.h>
#include <pthread.h>
#include <mach/mach_time.h>

#include "vl_user_app.h"
#include "vl_ui.h"
#include "vl_meshes.h"

#define VL_MTL_INFLIGHT 2
#define VL_SHADOW_RES 1024

typedef struct {
    vl_mat4 model;
    vl_vec4 tint;
} VlGpuInst;

typedef struct {
    vl_mat4 view_proj;
    vl_mat4 light_view_proj;
    float camera_pos[4];
    float sun_dir[4];
    float sun_color[4];
    float fill_dir[4];
    float fill_color[4];
    float ambient_color[4];
} VlFrameUniforms;

static const char *VL_MSL_SOURCE =
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"struct VertIn {\n"
"    float3 pos [[attribute(0)]];\n"
"    float3 norm [[attribute(1)]];\n"
"    float2 uv [[attribute(2)]];\n"
"    float4 m0 [[attribute(3)]];\n"
"    float4 m1 [[attribute(4)]];\n"
"    float4 m2 [[attribute(5)]];\n"
"    float4 m3 [[attribute(6)]];\n"
"    float4 tint [[attribute(7)]];\n"
"};\n"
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
"vertex float4 vs_shadow(VertIn v [[stage_in]], constant FrameUniforms& f [[buffer(2)]]) {\n"
"    float4x4 model = float4x4(v.m0, v.m1, v.m2, v.m3);\n"
"    return f.lightViewProj * (model * float4(v.pos, 1.0));\n"
"}\n"
"fragment void fs_shadow() {}\n"
"struct VOut {\n"
"    float4 pos [[position]];\n"
"    float3 wpos;\n"
"    half3 norm;\n"
"    float4 sh;\n"
"    half4 tint;\n"
"};\n"
"vertex VOut vs_pbr(VertIn v [[stage_in]], constant FrameUniforms& f [[buffer(2)]]) {\n"
"    float4x4 model = float4x4(v.m0, v.m1, v.m2, v.m3);\n"
"    float4 wp = model * float4(v.pos, 1.0);\n"
"    VOut o;\n"
"    o.pos = f.viewProj * wp;\n"
"    o.wpos = wp.xyz;\n"
"    float3x3 nm = float3x3(v.m0.xyz, v.m1.xyz, v.m2.xyz);\n"
"    o.norm = half3(normalize(nm * v.norm));\n"
"    o.sh = f.lightViewProj * wp;\n"
"    o.tint = half4(half3(pow(max(v.tint.rgb, float3(0.0f)), float3(2.2f))), half(v.tint.a));\n"
"    return o;\n"
"}\n"
"fragment half4 fs_pbr(VOut in [[stage_in]], constant FrameUniforms& f [[buffer(2)]], depth2d<float> shMap [[texture(0)]], sampler shSamp [[sampler(0)]]) {\n"
"    half3 N = normalize(in.norm);\n"
"    half3 V = half3(normalize(f.cameraPos.xyz - in.wpos));\n"
"    half3 albedo = in.tint.rgb;\n"
"    half3 proj = half3(in.sh.xyz / max(in.sh.w, 1e-5f));\n"
"    float2 suv = float2(proj.x * 0.5h + 0.5h, 0.5h - proj.y * 0.5h);\n"
"    half shadow = 1.0h;\n"
"    if (suv.x >= 0.0f && suv.x <= 1.0f && suv.y >= 0.0f && suv.y <= 1.0f && proj.z >= 0.0h && proj.z <= 1.0h) {\n"
"        shadow = half(shMap.sample_compare(shSamp, suv, float(proj.z) - 0.0025f));\n"
"    }\n"
"    half3 L = normalize(half3(f.sunDir.xyz));\n"
"    half ndl = max(dot(N, L), 0.0h);\n"
"    half3 H = normalize(V + L);\n"
"    half spec = pow(max(dot(N, H), 0.0h), 32.0h) * 0.35h;\n"
"    half3 sunLo = (albedo * 0.3183h + spec) * half3(f.sunColor.rgb) * (ndl * shadow);\n"
"    half3 fL = normalize(half3(f.fillDir.xyz));\n"
"    half3 fillLo = albedo * 0.3183h * half3(f.fillColor.rgb) * max(dot(N, fL), 0.0h);\n"
"    half hemi = N.y * 0.5h + 0.5h;\n"
"    half3 amb = mix(half3(f.ambientColor.rgb) * 0.45h, half3(f.ambientColor.rgb) * 1.15h, hemi) * albedo;\n"
"    half3 c = amb + sunLo + fillLo;\n"
"    c = clamp((c * (2.51h * c + 0.03h)) / (c * (2.43h * c + 0.59h) + 0.14h), half3(0.0h), half3(1.0h));\n"
"    return half4(pow(c, half3(1.0h / 2.2h)), in.tint.a);\n"
"}\n";

/* ---------------- Math Helpers ---------------- */
static inline vl_mat4 vl_m4_mul(vl_mat4 a, vl_mat4 b) {
    vl_mat4 o = {0};
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            o.c[col][row] = a.c[0][row]*b.c[col][0] + a.c[1][row]*b.c[col][1]
                          + a.c[2][row]*b.c[col][2] + a.c[3][row]*b.c[col][3];
        }
    }
    return o;
}

static inline vl_mat4 vl_m4_persp(float fov_deg, float aspect, float n, float f) {
    float ys = 1.0f / tanf((fov_deg * (float)M_PI / 180.0f) * 0.5f);
    float xs = ys / (aspect > 1e-4f ? aspect : 1e-4f);
    float zs = f / (n - f);
    vl_mat4 m = {0};
    m.c[0][0] = xs; m.c[1][1] = ys; m.c[2][2] = zs; m.c[2][3] = -1.0f; m.c[3][2] = n * zs;
    return m;
}

static inline vl_mat4 vl_m4_ortho(float l, float r, float b, float t, float n, float f) {
    vl_mat4 m = {0};
    m.c[0][0] = 2.0f / (r - l); m.c[1][1] = 2.0f / (t - b); m.c[2][2] = -1.0f / (f - n);
    m.c[3][0] = -(r + l) / (r - l); m.c[3][1] = -(t + b) / (t - b); m.c[3][2] = -n / (f - n); m.c[3][3] = 1.0f;
    return m;
}

static inline vl_mat4 vl_m4_look(vl_vec3 eye, vl_vec3 tgt) {
    vl_vec3 z = vl_vec3_norm(vl_vec3_sub(eye, tgt));
    vl_vec3 ref_up = fabsf(z.y) > 0.99f ? (vl_vec3){0, 0, 1} : (vl_vec3){0, 1, 0};
    vl_vec3 x = vl_vec3_norm(vl_vec3_cross(ref_up, z));
    vl_vec3 y = vl_vec3_cross(z, x);
    vl_mat4 m = {0};
    m.c[0][0] = x.x; m.c[1][0] = x.y; m.c[2][0] = x.z;
    m.c[0][1] = y.x; m.c[1][1] = y.y; m.c[2][1] = y.z;
    m.c[0][2] = z.x; m.c[1][2] = z.y; m.c[2][2] = z.z;
    m.c[3][0] = -vl_vec3_dot(x, eye);
    m.c[3][1] = -vl_vec3_dot(y, eye);
    m.c[3][2] = -vl_vec3_dot(z, eye);
    m.c[3][3] = 1.0f;
    return m;
}

/* ---------------- CoreAudio Sine/SFX Synthesizer ---------------- */
static struct {
    bool init_tried;
    bool ok;
    AudioQueueRef q;
    AudioQueueBufferRef bufs[3];
    pthread_mutex_t mu;
    float freq;
    float phase;
    int rem_samples;
    int total_samples;
} g_audio = { .mu = PTHREAD_MUTEX_INITIALIZER };

static void vl_aq_cb(void *inUser, AudioQueueRef inAQ, AudioQueueBufferRef inBuf) {
    (void)inUser;
    float *out = (float *)inBuf->mAudioData;
    uint32_t n = inBuf->mAudioDataBytesCapacity / sizeof(float);
    pthread_mutex_lock(&g_audio.mu);
    for (uint32_t i = 0; i < n; i++) {
        if (g_audio.rem_samples > 0) {
            float env = (float)g_audio.rem_samples / (float)(g_audio.total_samples > 0 ? g_audio.total_samples : 1);
            out[i] = sinf(g_audio.phase) * 0.18f * env;
            g_audio.phase += 2.0f * (float)M_PI * g_audio.freq / 44100.0f;
            if (g_audio.phase > 2.0f * (float)M_PI) g_audio.phase -= 2.0f * (float)M_PI;
            g_audio.rem_samples--;
        } else {
            out[i] = 0.0f;
        }
    }
    pthread_mutex_unlock(&g_audio.mu);
    inBuf->mAudioDataByteSize = n * sizeof(float);
    AudioQueueEnqueueBuffer(inAQ, inBuf, 0, NULL);
}

static void vl_apple_audio_beep(float freq, float dur) {
    if (!g_audio.init_tried) {
        g_audio.init_tried = true;
        AudioStreamBasicDescription fmt = {0};
        fmt.mSampleRate = 44100.0;
        fmt.mFormatID = kAudioFormatLinearPCM;
        fmt.mFormatFlags = kLinearPCMFormatFlagIsFloat | kLinearPCMFormatFlagIsPacked;
        fmt.mFramesPerPacket = 1;
        fmt.mChannelsPerFrame = 1;
        fmt.mBytesPerFrame = 4;
        fmt.mBytesPerPacket = 4;
        fmt.mBitsPerChannel = 32;
        if (AudioQueueNewOutput(&fmt, vl_aq_cb, NULL, NULL, NULL, 0, &g_audio.q) == noErr && g_audio.q) {
            bool alloc_ok = true;
            for (int i = 0; i < 3; i++) {
                if (AudioQueueAllocateBuffer(g_audio.q, 512 * sizeof(float), &g_audio.bufs[i]) != noErr || !g_audio.bufs[i]) {
                    alloc_ok = false; break;
                }
                vl_aq_cb(NULL, g_audio.q, g_audio.bufs[i]);
            }
            if (alloc_ok && AudioQueueStart(g_audio.q, NULL) == noErr) g_audio.ok = true;
        }
    }
    if (!g_audio.ok) return;
    pthread_mutex_lock(&g_audio.mu);
    g_audio.freq = freq > 20.0f ? freq : 440.0f;
    g_audio.total_samples = (int)(fmaxf(0.02f, fminf(2.0f, dur)) * 44100.0f);
    g_audio.rem_samples = g_audio.total_samples;
    pthread_mutex_unlock(&g_audio.mu);
}

static void vl_apple_audio_sfx(vl_str name) {
    if (strcmp(name.s, "hit") == 0) vl_apple_audio_beep(340.0f, 0.07f);
    else if (strcmp(name.s, "coin") == 0 || strcmp(name.s, "win") == 0) vl_apple_audio_beep(740.0f, 0.09f);
    else vl_apple_audio_beep(220.0f, 0.12f);
}

/* ---------------- NSUserDefaults & NSURLSession Hooks ---------------- */
static NSString *vl_pref_key(vl_str key) {
    return [NSString stringWithFormat:@"%s:%s", VL_APP_ID, key.s];
}

static void vl_apple_store_set_str(vl_str key, vl_str val) {
    [NSUserDefaults.standardUserDefaults setObject:[NSString stringWithUTF8String:val.s] forKey:vl_pref_key(key)];
}
static vl_str vl_apple_store_get_str(vl_str key, vl_str defval) {
    NSString *v = [NSUserDefaults.standardUserDefaults stringForKey:vl_pref_key(key)];
    return v ? vl_str_from(v.UTF8String) : defval;
}
static void vl_apple_store_set_int(vl_str key, int val) {
    [NSUserDefaults.standardUserDefaults setInteger:val forKey:vl_pref_key(key)];
}
static int vl_apple_store_get_int(vl_str key, int defval) {
    NSString *k = vl_pref_key(key);
    if ([NSUserDefaults.standardUserDefaults objectForKey:k] == nil) return defval;
    return (int)[NSUserDefaults.standardUserDefaults integerForKey:k];
}

static int vl_apple_http_get(vl_str url_s) {
    int rid = g_vl_http_seq++;
    if (!vl_url_is_http(url_s.s)) {
        dispatch_async(dispatch_get_main_queue(), ^{ vl_app_on_http(rid, 0, vl_str_from("blocked_scheme")); });
        return rid;
    }
    NSString *u = [NSString stringWithUTF8String:url_s.s];
    NSURL *url = u ? [NSURL URLWithString:u] : nil;
    if (!url || !url.scheme ||
        ([url.scheme caseInsensitiveCompare:@"http"] != NSOrderedSame &&
         [url.scheme caseInsensitiveCompare:@"https"] != NSOrderedSame)) {
        dispatch_async(dispatch_get_main_queue(), ^{ vl_app_on_http(rid, 0, vl_str_from("blocked_scheme")); });
        return rid;
    }
    NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:url
                                                       cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                                                   timeoutInterval:10.0];
    [[NSURLSession.sharedSession dataTaskWithRequest:req completionHandler:^(NSData *data, NSURLResponse *resp, NSError *err) {
        int code = 0;
        if ([resp isKindOfClass:[NSHTTPURLResponse class]]) code = (int)((NSHTTPURLResponse *)resp).statusCode;
        vl_str body = vl_str_from("");
        if (!err && data) {
            NSString *s = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
            if (s) body = vl_str_from(s.UTF8String);
        }
        dispatch_async(dispatch_get_main_queue(), ^{ vl_app_on_http(rid, code, body); });
    }] resume];
    return rid;
}

static void vl_apple_haptic_tap(void) {
#if TARGET_OS_IPHONE
    UIImpactFeedbackGenerator *g = [[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleLight];
    [g impactOccurred];
#endif
}

static vl_str g_vl_mac_drop_path = {0};

static vl_str vl_apple_pick_file(void) {
#if !TARGET_OS_IPHONE
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = YES;
    panel.allowsMultipleSelection = NO;
    if ([panel runModal] == NSModalResponseOK && panel.URL && panel.URL.path.UTF8String) {
        return vl_str_from(panel.URL.path.UTF8String);
    }
#endif
    return vl_str_from("");
}

static vl_str vl_apple_pick_folder(void) {
#if !TARGET_OS_IPHONE
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = NO;
    panel.canChooseDirectories = YES;
    panel.canCreateDirectories = YES;
    panel.allowsMultipleSelection = NO;
    if ([panel runModal] == NSModalResponseOK && panel.URL && panel.URL.path.UTF8String) {
        return vl_str_from(panel.URL.path.UTF8String);
    }
#endif
    return vl_str_from("");
}

static void vl_apple_open_in_finder(vl_str path) {
#if !TARGET_OS_IPHONE
    if (!path.s[0]) return;
    NSString *ns = [NSString stringWithUTF8String:path.s];
    if (!ns) return;
    BOOL isDir = NO;
    if ([[NSFileManager defaultManager] fileExistsAtPath:ns isDirectory:&isDir]) {
        NSURL *u = [NSURL fileURLWithPath:ns];
        if (isDir) [[NSWorkspace sharedWorkspace] openURL:u];
        else [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[u]];
    }
#else
    (void)path;
#endif
}

static vl_str vl_apple_take_drop_path(void) {
    vl_str out = g_vl_mac_drop_path;
    g_vl_mac_drop_path.s[0] = '\0';
    return out;
}

static void vl_apple_install_hooks(void) {
    g_vl_hooks.audio_beep = vl_apple_audio_beep;
    g_vl_hooks.audio_sfx = vl_apple_audio_sfx;
    g_vl_hooks.store_set_str = vl_apple_store_set_str;
    g_vl_hooks.store_get_str = vl_apple_store_get_str;
    g_vl_hooks.store_set_int = vl_apple_store_set_int;
    g_vl_hooks.store_get_int = vl_apple_store_get_int;
    g_vl_hooks.http_get = vl_apple_http_get;
    g_vl_hooks.haptic_tap = vl_apple_haptic_tap;
    g_vl_hooks.pick_file = vl_apple_pick_file;
    g_vl_hooks.pick_folder = vl_apple_pick_folder;
    g_vl_hooks.open_in_finder = vl_apple_open_in_finder;
    g_vl_hooks.take_drop_path = vl_apple_take_drop_path;
}

/* ---------------- CoreGraphics + CoreText UI Paint Engine ---------------- */
static void vl_cg_set_fill(CGContextRef cg, vl_vec4 c) {
    CGContextSetRGBFillColor(cg, c.x, c.y, c.z, c.w);
}
static void vl_cg_set_stroke(CGContextRef cg, vl_vec4 c) {
    CGContextSetRGBStrokeColor(cg, c.x, c.y, c.z, c.w);
}

static void vl_cg_draw_paint_list(CGContextRef cg, const VlUiPaintList *pl) {
    if (!cg || !pl) return;
    for (int i = 0; i < pl->count; i++) {
        const VlUiPaintCmd *c = &pl->cmds[i];
        switch (c->kind) {
            case VL_PAINT_CLIP_PUSH:
                CGContextSaveGState(cg);
                CGContextClipToRect(cg, CGRectMake(c->x, c->y, c->w, c->h));
                break;
            case VL_PAINT_CLIP_POP:
                CGContextRestoreGState(cg);
                break;
            case VL_PAINT_RECT: {
                CGRect r = CGRectMake(c->x, c->y, c->w, c->h);
                float rad = fminf(c->r, fminf(c->w * 0.5f, c->h * 0.5f));
                CGPathRef path = (rad > 0.5f)
                    ? CGPathCreateWithRoundedRect(r, rad, rad, NULL)
                    : CGPathCreateWithRect(r, NULL);
                vl_cg_set_fill(cg, c->color);
                CGContextAddPath(cg, path);
                if (c->has_border) {
                    CGContextDrawPath(cg, kCGPathFill);
                    CGPathRef bp = (rad > 0.5f)
                        ? CGPathCreateWithRoundedRect(CGRectInset(r, 0.5f, 0.5f), fmaxf(0.0f, rad - 0.5f), fmaxf(0.0f, rad - 0.5f), NULL)
                        : CGPathCreateWithRect(CGRectInset(r, 0.5f, 0.5f), NULL);
                    vl_cg_set_stroke(cg, c->border_color);
                    CGContextSetLineWidth(cg, 1.0f);
                    CGContextAddPath(cg, bp);
                    CGContextStrokePath(cg);
                    CGPathRelease(bp);
                } else {
                    CGContextFillPath(cg);
                }
                CGPathRelease(path);
                break;
            }
            case VL_PAINT_CIRCLE:
                vl_cg_set_fill(cg, c->color);
                CGContextFillEllipseInRect(cg, CGRectMake(c->x - c->r, c->y - c->r, c->r * 2.0f, c->r * 2.0f));
                break;
            case VL_PAINT_LINE:
                vl_cg_set_stroke(cg, c->color);
                CGContextSetLineWidth(cg, c->r > 0.5f ? c->r : 1.5f);
                CGContextBeginPath(cg);
                CGContextMoveToPoint(cg, c->x, c->y);
                CGContextAddLineToPoint(cg, c->w, c->h);
                CGContextStrokePath(cg);
                break;
            case VL_PAINT_TEXT: {
                if (c->text.s[0] == '\0') break;
                NSString *ns = [NSString stringWithUTF8String:c->text.s];
                if (!ns) break;
                CTFontRef font = CTFontCreateWithName(c->bold ? CFSTR("HelveticaNeue-Bold") : CFSTR("HelveticaNeue"),
                                                      c->font_size > 4.0f ? c->font_size : 14.0f, NULL);
                CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
                CGFloat rgba[4] = { c->color.x, c->color.y, c->color.z, c->color.w };
                CGColorRef cgcol = CGColorCreate(cs, rgba);
                NSDictionary *attrs = @{
                    (__bridge id)kCTFontAttributeName: (__bridge id)font,
                    (__bridge id)kCTForegroundColorAttributeName: (__bridge id)cgcol,
                };
                CFAttributedStringRef astr = CFAttributedStringCreate(kCFAllocatorDefault,
                                                                      (__bridge CFStringRef)ns,
                                                                      (__bridge CFDictionaryRef)attrs);
                if (astr) {
                    CTLineRef line = CTLineCreateWithAttributedString(astr);
                    if (line) {
                        CGFloat asc = 0, desc = 0, lead = 0;
                        double tw = CTLineGetTypographicBounds(line, &asc, &desc, &lead);
                        CGFloat tx = c->x;
                        if (c->align_center && c->w > tw) tx = c->x + (c->w - (CGFloat)tw) * 0.5f;
                        CGFloat ty = c->y + (c->h + asc - desc) * 0.5f;

                        CGContextSaveGState(cg);
                        CGContextSetTextMatrix(cg, CGAffineTransformMakeScale(1.0f, -1.0f));
                        CGContextSetTextPosition(cg, tx, ty);
                        CTLineDraw(line, cg);
                        CGContextRestoreGState(cg);
                        CFRelease(line);
                    }
                    CFRelease(astr);
                }
                if (cgcol) CGColorRelease(cgcol);
                if (cs) CGColorSpaceRelease(cs);
                CFRelease(font);
                break;
            }
        }
    }
}

/* ---------------- Shared Metal 3D Context & Simulation Engine ---------------- */
static struct {
    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    id<MTLBuffer> megaVbuf;
    id<MTLBuffer> megaIbuf;
    id<MTLBuffer> instBuf;
    id<MTLTexture> shadowTex;
    id<MTLTexture> depthTex;
    uint32_t depthW, depthH;
    id<MTLSamplerState> shadowSamp;
    id<MTLRenderPipelineState> shadowPip;
    id<MTLRenderPipelineState> pbrPip;
    id<MTLDepthStencilState> depthLessWrite;
    dispatch_semaphore_t inflightSem;
    uint32_t frameIdx;

    VlMeshBank meshes;
    VlUiCtx ui;
    VlUiPaintList paint;
    uint64_t lastNs;
    uint32_t renderedFrames;
    bool initialized;
    bool screenCaptureMode;
    uint32_t exitAfterFrames;
    const char *shotPath;
} g_eng;

static uint64_t vl_apple_now_ns(void) {
    static mach_timebase_info_data_t tb = {0};
    if (tb.denom == 0) mach_timebase_info(&tb);
    return (mach_absolute_time() * tb.numer) / tb.denom;
}

static void vl_init_metal_engine(CAMetalLayer *layer) {
    if (g_eng.initialized) return;
    vl_apple_install_hooks();
    vl_app_init();

    g_eng.device = MTLCreateSystemDefaultDevice();
    g_eng.queue = [g_eng.device newCommandQueue];
    g_eng.inflightSem = dispatch_semaphore_create(VL_MTL_INFLIGHT);

    layer.device = g_eng.device;
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    const char *sp = getenv("VELO_SCREENSHOT");
    g_eng.screenCaptureMode = (sp && sp[0] != '\0');
    g_eng.shotPath = sp;
    const char *ef = getenv("VELO_EXIT_AFTER_FRAMES");
    g_eng.exitAfterFrames = (ef && atoi(ef) > 0) ? (uint32_t)atoi(ef) : 25u;
    layer.framebufferOnly = g_eng.screenCaptureMode ? NO : YES;
    if (g_eng.screenCaptureMode) {
        const char *hx = getenv("VELO_HOVER_X");
        const char *hy = getenv("VELO_HOVER_Y");
        if (hx && hx[0] != '\0' && hy && hy[0] != '\0') {
            vl_ui_pointer_hover(&g_eng.ui, (float)atof(hx), (float)atof(hy));
        }
    }

    vl_build_mesh_bank(&g_eng.meshes, VL_MESH_SPECS, VL_MESH_COUNT);
    size_t vsz = (size_t)g_eng.meshes.vert_count * sizeof(VlVert3D);
    size_t isz = (size_t)g_eng.meshes.index_count * sizeof(uint32_t);
    g_eng.megaVbuf = [g_eng.device newBufferWithBytes:g_eng.meshes.verts length:vsz options:MTLResourceStorageModeShared];
    g_eng.megaIbuf = [g_eng.device newBufferWithBytes:g_eng.meshes.indices length:isz options:MTLResourceStorageModeShared];
    g_eng.instBuf = [g_eng.device newBufferWithLength:(size_t)VL_MTL_INFLIGHT * VL_MAX_DRAW3D * sizeof(VlGpuInst)
                                             options:MTLResourceStorageModeShared];

    MTLTextureDescriptor *shd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth16Unorm
                                                                                   width:VL_SHADOW_RES height:VL_SHADOW_RES mipmapped:NO];
    shd.storageMode = MTLStorageModePrivate;
    shd.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    g_eng.shadowTex = [g_eng.device newTextureWithDescriptor:shd];

    MTLSamplerDescriptor *ssd = [MTLSamplerDescriptor new];
    ssd.minFilter = MTLSamplerMinMagFilterLinear; ssd.magFilter = MTLSamplerMinMagFilterLinear;
    ssd.sAddressMode = MTLSamplerAddressModeClampToEdge; ssd.tAddressMode = MTLSamplerAddressModeClampToEdge;
    ssd.compareFunction = MTLCompareFunctionLessEqual;
    g_eng.shadowSamp = [g_eng.device newSamplerStateWithDescriptor:ssd];

    NSError *err = nil;
    MTLCompileOptions *opts = [MTLCompileOptions new];
    id<MTLLibrary> lib = [g_eng.device newLibraryWithSource:[NSString stringWithUTF8String:VL_MSL_SOURCE] options:opts error:&err];
    if (!lib) { NSLog(@"[VELO] MSL error: %@", err); abort(); }

    MTLVertexDescriptor *vd = [MTLVertexDescriptor new];
    vd.attributes[0].format = MTLVertexFormatFloat3; vd.attributes[0].offset = offsetof(VlVert3D, pos);  vd.attributes[0].bufferIndex = 0;
    vd.attributes[1].format = MTLVertexFormatFloat3; vd.attributes[1].offset = offsetof(VlVert3D, norm); vd.attributes[1].bufferIndex = 0;
    vd.attributes[2].format = MTLVertexFormatFloat2; vd.attributes[2].offset = offsetof(VlVert3D, uv);   vd.attributes[2].bufferIndex = 0;
    vd.attributes[3].format = MTLVertexFormatFloat4; vd.attributes[3].offset = 0;   vd.attributes[3].bufferIndex = 1;
    vd.attributes[4].format = MTLVertexFormatFloat4; vd.attributes[4].offset = 16;  vd.attributes[4].bufferIndex = 1;
    vd.attributes[5].format = MTLVertexFormatFloat4; vd.attributes[5].offset = 32;  vd.attributes[5].bufferIndex = 1;
    vd.attributes[6].format = MTLVertexFormatFloat4; vd.attributes[6].offset = 48;  vd.attributes[6].bufferIndex = 1;
    vd.attributes[7].format = MTLVertexFormatFloat4; vd.attributes[7].offset = 64;  vd.attributes[7].bufferIndex = 1;
    vd.layouts[0].stride = sizeof(VlVert3D);
    vd.layouts[1].stride = sizeof(VlGpuInst);
    vd.layouts[1].stepFunction = MTLVertexStepFunctionPerInstance;
    vd.layouts[1].stepRate = 1;

    MTLRenderPipelineDescriptor *sp_d = [MTLRenderPipelineDescriptor new];
    sp_d.vertexFunction = [lib newFunctionWithName:@"vs_shadow"];
    sp_d.fragmentFunction = [lib newFunctionWithName:@"fs_shadow"];
    sp_d.vertexDescriptor = vd;
    sp_d.depthAttachmentPixelFormat = MTLPixelFormatDepth16Unorm;
    g_eng.shadowPip = [g_eng.device newRenderPipelineStateWithDescriptor:sp_d error:&err];

    MTLRenderPipelineDescriptor *pp_d = [MTLRenderPipelineDescriptor new];
    pp_d.vertexFunction = [lib newFunctionWithName:@"vs_pbr"];
    pp_d.fragmentFunction = [lib newFunctionWithName:@"fs_pbr"];
    pp_d.vertexDescriptor = vd;
    pp_d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    pp_d.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
    g_eng.pbrPip = [g_eng.device newRenderPipelineStateWithDescriptor:pp_d error:&err];

    MTLDepthStencilDescriptor *dsd = [MTLDepthStencilDescriptor new];
    dsd.depthCompareFunction = MTLCompareFunctionLess;
    dsd.depthWriteEnabled = YES;
    g_eng.depthLessWrite = [g_eng.device newDepthStencilStateWithDescriptor:dsd];

    g_eng.lastNs = vl_apple_now_ns();
    g_eng.initialized = true;
}

static id<CAMetalDrawable> vl_step_and_render_metal(CAMetalLayer *layer, float metalW, float metalH,
                                                   float uiW, float uiH, float scale) {
    uint64_t now = vl_apple_now_ns();
    float dt = (float)(now - g_eng.lastNs) * 1e-9f;
    g_eng.lastNs = now;
    if (dt < 1.0f / 240.0f) dt = 1.0f / 240.0f;
    if (dt > 0.05f) dt = 0.05f;

    g_vl_scene.screen_w = uiW > 1.0f ? uiW : 1.0f;
    g_vl_scene.screen_h = uiH > 1.0f ? uiH : 1.0f;
    g_eng.ui.viewport_w = g_vl_scene.screen_w;
    g_eng.ui.viewport_h = g_vl_scene.screen_h;
    vl_scene_begin_frame();
    vl_app_update(dt);
    vl_app_draw3d();
    vl_app_build_ui(&g_eng.ui);
    vl_ui_layout(&g_eng.ui);
    vl_ui_emit_paint(&g_eng.ui, &g_eng.paint, vl_app_draw_canvas);

    uint32_t pxW = (uint32_t)fmaxf(1.0f, roundf(metalW * scale));
    uint32_t pxH = (uint32_t)fmaxf(1.0f, roundf(metalH * scale));
    CGSize targetSz = CGSizeMake(pxW, pxH);
    if (!CGSizeEqualToSize(layer.drawableSize, targetSz)) layer.drawableSize = targetSz;
    if (!g_eng.depthTex || g_eng.depthW != pxW || g_eng.depthH != pxH) {
        MTLTextureDescriptor *dd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                                                      width:pxW height:pxH mipmapped:NO];
        dd.usage = MTLTextureUsageRenderTarget;
#if TARGET_OS_IPHONE
        dd.storageMode = MTLStorageModeMemoryless;
#else
        dd.storageMode = MTLStorageModePrivate;
#endif
        g_eng.depthTex = [g_eng.device newTextureWithDescriptor:dd];
        g_eng.depthW = pxW; g_eng.depthH = pxH;
    }

    dispatch_semaphore_wait(g_eng.inflightSem, DISPATCH_TIME_FOREVER);
    uint32_t slot = g_eng.frameIdx % VL_MTL_INFLIGHT;
    g_eng.frameIdx++;

    id<CAMetalDrawable> drawable = [layer nextDrawable];
    if (!drawable) {
        dispatch_semaphore_signal(g_eng.inflightSem);
        return nil;
    }

    VlFrameUniforms fu = {0};
    float aspect = (float)pxW / (float)(pxH > 0 ? pxH : 1);
    fu.view_proj = vl_m4_mul(vl_m4_persp(g_vl_scene.cam_fov, aspect, g_vl_scene.cam_near, g_vl_scene.cam_far),
                             vl_m4_look(g_vl_scene.cam_pos, g_vl_scene.cam_target));
    float o = g_vl_scene.sun_ortho > 0.1f ? g_vl_scene.sun_ortho : 16.0f;
    fu.light_view_proj = vl_m4_mul(vl_m4_ortho(-o, o, -o, o, 0.5f, 40.0f),
                                   vl_m4_look(g_vl_scene.sun_pos, g_vl_scene.sun_target));
    fu.camera_pos[0] = g_vl_scene.cam_pos.x; fu.camera_pos[1] = g_vl_scene.cam_pos.y; fu.camera_pos[2] = g_vl_scene.cam_pos.z; fu.camera_pos[3] = 1.0f;
    vl_vec3 sdir = vl_vec3_norm(vl_vec3_sub(g_vl_scene.sun_pos, g_vl_scene.sun_target));
    fu.sun_dir[0] = sdir.x; fu.sun_dir[1] = sdir.y; fu.sun_dir[2] = sdir.z;
    fu.sun_color[0] = g_vl_scene.sun_color.x; fu.sun_color[1] = g_vl_scene.sun_color.y; fu.sun_color[2] = g_vl_scene.sun_color.z;
    vl_vec3 fdir = vl_vec3_norm(g_vl_scene.fill_dir);
    fu.fill_dir[0] = fdir.x; fu.fill_dir[1] = fdir.y; fu.fill_dir[2] = fdir.z;
    fu.fill_color[0] = g_vl_scene.fill_color.x; fu.fill_color[1] = g_vl_scene.fill_color.y; fu.fill_color[2] = g_vl_scene.fill_color.z;
    fu.ambient_color[0] = g_vl_scene.ambient_color.x; fu.ambient_color[1] = g_vl_scene.ambient_color.y; fu.ambient_color[2] = g_vl_scene.ambient_color.z;

    /* Bucket draws by mesh_id cleanly into contiguous per-slot instance slice */
    VlGpuInst *dst = (VlGpuInst *)((uint8_t *)g_eng.instBuf.contents + (size_t)slot * VL_MAX_DRAW3D * sizeof(VlGpuInst));
    uint32_t meshBase[VL_MAX_MESHES] = {0};
    uint32_t meshCnt[VL_MAX_MESHES] = {0};
    int mc = g_eng.meshes.count;
    if (mc > VL_MAX_MESHES) mc = VL_MAX_MESHES;
    for (int i = 0; i < g_vl_scene.draw3d_count; i++) {
        int m = g_vl_scene.draws3d[i].mesh_id;
        if (m >= 0 && m < mc) meshCnt[m]++;
    }
    uint32_t curOff = 0;
    for (int m = 0; m < mc; m++) { meshBase[m] = curOff; curOff += meshCnt[m]; meshCnt[m] = 0; }
    for (int i = 0; i < g_vl_scene.draw3d_count; i++) {
        const VlDrawCmd3D *d = &g_vl_scene.draws3d[i];
        int m = d->mesh_id;
        if (m < 0 || m >= mc) continue;
        uint32_t pos = meshBase[m] + meshCnt[m]++;
        dst[pos].model = vl_mat4_model_trs(d->pos, d->rot, d->scale);
        dst[pos].tint = d->tint;
    }

    size_t slotByteOff = (size_t)slot * VL_MAX_DRAW3D * sizeof(VlGpuInst);
    id<MTLCommandBuffer> cb = [g_eng.queue commandBuffer];

    if (g_vl_scene.draw3d_count > 0) {
        MTLRenderPassDescriptor *srp = [MTLRenderPassDescriptor renderPassDescriptor];
        srp.depthAttachment.texture = g_eng.shadowTex;
        srp.depthAttachment.loadAction = MTLLoadActionClear;
        srp.depthAttachment.storeAction = MTLStoreActionStore;
        srp.depthAttachment.clearDepth = 1.0;
        id<MTLRenderCommandEncoder> se = [cb renderCommandEncoderWithDescriptor:srp];
        [se setRenderPipelineState:g_eng.shadowPip];
        [se setDepthStencilState:g_eng.depthLessWrite];
        [se setCullMode:MTLCullModeBack];
        [se setFrontFacingWinding:MTLWindingCounterClockwise];
        [se setDepthBias:2.0f slopeScale:2.0f clamp:0.0f];
        [se setVertexBuffer:g_eng.megaVbuf offset:0 atIndex:0];
        [se setVertexBytes:&fu length:sizeof(fu) atIndex:2];
        for (int m = 0; m < mc; m++) {
            if (meshCnt[m] == 0) continue;
            [se setVertexBuffer:g_eng.instBuf offset:slotByteOff + (size_t)meshBase[m] * sizeof(VlGpuInst) atIndex:1];
            [se drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:g_eng.meshes.ranges[m].index_count
                            indexType:MTLIndexTypeUInt32 indexBuffer:g_eng.megaIbuf
                    indexBufferOffset:(NSUInteger)g_eng.meshes.ranges[m].index_offset * sizeof(uint32_t)
                        instanceCount:meshCnt[m]];
        }
        [se endEncoding];
    }

    MTLRenderPassDescriptor *mrp = [MTLRenderPassDescriptor renderPassDescriptor];
    mrp.colorAttachments[0].texture = drawable.texture;
    mrp.colorAttachments[0].loadAction = MTLLoadActionClear;
    mrp.colorAttachments[0].storeAction = MTLStoreActionStore;
    mrp.colorAttachments[0].clearColor = MTLClearColorMake(g_vl_scene.clear_color.x, g_vl_scene.clear_color.y,
                                                           g_vl_scene.clear_color.z, g_vl_scene.clear_color.w);
    mrp.depthAttachment.texture = g_eng.depthTex;
    mrp.depthAttachment.loadAction = MTLLoadActionClear;
    mrp.depthAttachment.storeAction = MTLStoreActionDontCare;
    mrp.depthAttachment.clearDepth = 1.0;

    id<MTLRenderCommandEncoder> me = [cb renderCommandEncoderWithDescriptor:mrp];
    if (g_vl_scene.draw3d_count > 0) {
        [me setRenderPipelineState:g_eng.pbrPip];
        [me setDepthStencilState:g_eng.depthLessWrite];
        [me setCullMode:MTLCullModeBack];
        [me setFrontFacingWinding:MTLWindingCounterClockwise];
        [me setVertexBuffer:g_eng.megaVbuf offset:0 atIndex:0];
        [me setVertexBytes:&fu length:sizeof(fu) atIndex:2];
        [me setFragmentBytes:&fu length:sizeof(fu) atIndex:2];
        [me setFragmentTexture:g_eng.shadowTex atIndex:0];
        [me setFragmentSamplerState:g_eng.shadowSamp atIndex:0];
        for (int m = 0; m < mc; m++) {
            if (meshCnt[m] == 0) continue;
            [me setVertexBuffer:g_eng.instBuf offset:slotByteOff + (size_t)meshBase[m] * sizeof(VlGpuInst) atIndex:1];
            [me drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:g_eng.meshes.ranges[m].index_count
                            indexType:MTLIndexTypeUInt32 indexBuffer:g_eng.megaIbuf
                    indexBufferOffset:(NSUInteger)g_eng.meshes.ranges[m].index_offset * sizeof(uint32_t)
                        instanceCount:meshCnt[m]];
        }
    }
    [me endEncoding];

    __block dispatch_semaphore_t sem = g_eng.inflightSem;
    [cb addCompletedHandler:^(id<MTLCommandBuffer> _Nonnull buf) { (void)buf; dispatch_semaphore_signal(sem); }];
    if (!g_eng.screenCaptureMode) {
        [cb presentDrawable:drawable];
    }
    [cb commit];
    if (g_eng.screenCaptureMode) {
        [cb waitUntilCompleted];
    }
    g_eng.renderedFrames++;
    return drawable;
}

/* ============================================================================
 * macOS AppKit Host
 * ============================================================================ */
#if !TARGET_OS_IPHONE

@interface VeloMacMetalView : NSView
@end
@implementation VeloMacMetalView
- (CALayer *)makeBackingLayer { return [CAMetalLayer layer]; }
- (BOOL)wantsUpdateLayer { return YES; }
@end

@interface VeloMacUiView : NSView
@property (nonatomic, assign) BOOL dragging;
@property (nonatomic, assign) NSPoint lastPt;
@end

@implementation VeloMacUiView
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    CGContextRef cg = [[NSGraphicsContext currentContext] CGContext];
    vl_cg_draw_paint_list(cg, &g_eng.paint);
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    for (NSTrackingArea *ta in [self.trackingAreas copy]) {
        [self removeTrackingArea:ta];
    }
    NSTrackingAreaOptions opts = NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited |
                                 NSTrackingActiveAlways | NSTrackingInVisibleRect;
    NSTrackingArea *area = [[NSTrackingArea alloc] initWithRect:self.bounds options:opts owner:self userInfo:nil];
    [self addTrackingArea:area];
}

- (void)mouseMoved:(NSEvent *)ev {
    NSPoint p = [self convertPoint:ev.locationInWindow fromView:nil];
    vl_ui_pointer_hover(&g_eng.ui, (float)p.x, (float)p.y);
    [self setNeedsDisplay:YES];
}

- (void)mouseExited:(NSEvent *)ev {
    (void)ev;
    vl_ui_pointer_leave(&g_eng.ui);
    [self setNeedsDisplay:YES];
}

- (void)mouseDown:(NSEvent *)ev {
    [self.window makeFirstResponder:self];
    NSPoint p = [self convertPoint:ev.locationInWindow fromView:nil];
    self.lastPt = p;
    self.dragging = NO;
    vl_ui_pointer_hover(&g_eng.ui, (float)p.x, (float)p.y);
    if (!vl_ui_pointer_down(&g_eng.ui, (float)p.x, (float)p.y, vl_app_dispatch_action)) {
        vl_app_on_tap((float)p.x, (float)p.y);
    }
    [self setNeedsDisplay:YES];
}

- (void)mouseDragged:(NSEvent *)ev {
    NSPoint p = [self convertPoint:ev.locationInWindow fromView:nil];
    float dx = (float)(p.x - self.lastPt.x);
    float dy = (float)(p.y - self.lastPt.y);
    self.lastPt = p;
    self.dragging = YES;
    vl_ui_pointer_hover(&g_eng.ui, (float)p.x, (float)p.y);
    if (!vl_ui_pointer_move(&g_eng.ui, (float)p.x, (float)p.y)) {
        vl_app_on_drag((float)p.x, (float)p.y, dx, dy);
    }
    [self setNeedsDisplay:YES];
}

- (void)mouseUp:(NSEvent *)ev {
    (void)ev;
    vl_ui_pointer_up(&g_eng.ui);
    [self setNeedsDisplay:YES];
}

- (void)scrollWheel:(NSEvent *)ev {
    g_eng.ui.scroll_y -= (float)ev.scrollingDeltaY;
    [self setNeedsDisplay:YES];
}

static int vl_map_mac_keycode(NSEvent *ev) {
    switch (ev.keyCode) {
        case 123: return 37; /* Left */
        case 126: return 38; /* Up */
        case 124: return 39; /* Right */
        case 125: return 40; /* Down */
        case 49:  return 32; /* Space */
        case 36:  return 13; /* Return */
        case 51:  return 8;  /* Backspace */
        case 0:   return 65; /* A */
        case 2:   return 68; /* D */
        case 13:  return 87; /* W */
        case 1:   return 83; /* S */
        default: break;
    }
    NSString *s = ev.charactersIgnoringModifiers.uppercaseString;
    if (s.length > 0) return (int)[s characterAtIndex:0];
    return (int)ev.keyCode;
}

- (void)keyDown:(NSEvent *)ev {
    VlUiNode *focused = vl_ui_find_focused_input(&g_eng.ui);
    if (focused) {
        if ((ev.modifierFlags & NSEventModifierFlagCommand) != 0) {
            NSString *cmdKey = ev.charactersIgnoringModifiers.lowercaseString;
            if ([cmdKey isEqualToString:@"v"]) {
                NSString *clip = [[NSPasteboard generalPasteboard] stringForType:NSPasteboardTypeString];
                if (clip.length > 0 && focused->bind_str) {
                    const char *utf8 = clip.UTF8String;
                    for (size_t i = 0; utf8 && utf8[i]; i++) {
                        vl_ui_handle_text_char(&g_eng.ui, (unsigned char)utf8[i]);
                    }
                    [self setNeedsDisplay:YES];
                }
                return;
            }
            if (ev.keyCode == 51 && focused->bind_str) {
                focused->bind_str->s[0] = '\0';
                [self setNeedsDisplay:YES];
                return;
            }
        }
        if (ev.keyCode == 51) { vl_ui_handle_text_char(&g_eng.ui, 8); [self setNeedsDisplay:YES]; return; }
        NSString *chars = ev.characters;
        if (chars.length > 0) {
            unichar ch = [chars characterAtIndex:0];
            if (vl_ui_handle_text_char(&g_eng.ui, (int)ch)) { [self setNeedsDisplay:YES]; return; }
        }
    }
    vl_app_on_key(vl_map_mac_keycode(ev), true);
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
    (void)sender;
    return NSDragOperationCopy;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
    NSPasteboard *pb = [sender draggingPasteboard];
    NSURL *url = [NSURL URLFromPasteboard:pb];
    if (url && url.path && url.path.UTF8String) {
        snprintf(g_vl_mac_drop_path.s, sizeof(g_vl_mac_drop_path.s), "%s", url.path.UTF8String);
        [self setNeedsDisplay:YES];
        return YES;
    }
    return NO;
}

- (void)keyUp:(NSEvent *)ev {
    vl_app_on_key(vl_map_mac_keycode(ev), false);
}
@end

@interface VeloMacAppDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate>
@property (nonatomic, strong) NSWindow *window;
@property (nonatomic, strong) VeloMacMetalView *metalView;
@property (nonatomic, strong) VeloMacUiView *uiView;
@property (nonatomic, strong) NSTimer *timer;
@end

@implementation VeloMacAppDelegate
- (void)applicationDidFinishLaunching:(NSNotification *)n {
    (void)n;
    NSRect frame = NSMakeRect(0, 0, VL_APP_W, VL_APP_H);
    NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
    self.window = [[NSWindow alloc] initWithContentRect:frame styleMask:style backing:NSBackingStoreBuffered defer:NO];
    self.window.title = [NSString stringWithUTF8String:VL_APP_NAME];
    self.window.delegate = self;
    self.window.acceptsMouseMovedEvents = YES;
    [self.window center];

    self.metalView = [[VeloMacMetalView alloc] initWithFrame:frame];
    self.metalView.wantsLayer = YES;
    self.metalView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;

    self.uiView = [[VeloMacUiView alloc] initWithFrame:frame];
    self.uiView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [self.uiView registerForDraggedTypes:@[NSPasteboardTypeFileURL]];
    [self.metalView addSubview:self.uiView];
    self.window.contentView = self.metalView;

    CAMetalLayer *ml = (CAMetalLayer *)self.metalView.layer;
    ml.contentsScale = self.window.backingScaleFactor > 0 ? self.window.backingScaleFactor : 2.0;
    vl_init_metal_engine(ml);

    [self.window makeKeyAndOrderFront:nil];
    [self.window makeFirstResponder:self.uiView];
    [NSApp activateIgnoringOtherApps:YES];

    double hz = VL_APP_TARGET_FPS >= 60 ? (double)VL_APP_TARGET_FPS : 60.0;
    self.timer = [NSTimer scheduledTimerWithTimeInterval:1.0 / hz target:self selector:@selector(tick:) userInfo:nil repeats:YES];
}

- (void)writeScreenshotAndExit:(id<CAMetalDrawable>)drawable viewW:(float)vw viewH:(float)vh scale:(float)sc {
    uint32_t w = (uint32_t)drawable.texture.width;
    uint32_t h = (uint32_t)drawable.texture.height;
    uint8_t *px = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
    if (!px) exit(1);
    [drawable.texture getBytes:px bytesPerRow:w * 4 fromRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0];

    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef cg = CGBitmapContextCreate(px, w, h, 8, w * 4, cs,
                                            (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
    /* Flip Y-down and apply backing scale so UI matches live view pixel-for-pixel */
    CGContextTranslateCTM(cg, 0.0, (CGFloat)h);
    CGContextScaleCTM(cg, (CGFloat)sc, -(CGFloat)sc);
    (void)vw; (void)vh;
    vl_cg_draw_paint_list(cg, &g_eng.paint);

    CGImageRef img = CGBitmapContextCreateImage(cg);
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithCGImage:img];
    NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
    [png writeToFile:[NSString stringWithUTF8String:g_eng.shotPath] atomically:YES];
    printf("VELO_MACOS_SHOT_OK %s (%ux%u, frames=%u, draw3d=%d, ui=%d)\n",
           g_eng.shotPath, w, h, g_eng.renderedFrames, g_vl_scene.draw3d_count, g_eng.ui.count);

    CGImageRelease(img);
    CGContextRelease(cg);
    CGColorSpaceRelease(cs);
    free(px);
    exit(0);
}

- (void)tick:(NSTimer *)t {
    (void)t;
    NSRect b = self.metalView.bounds;
    float sc = self.window.backingScaleFactor > 0 ? (float)self.window.backingScaleFactor : 2.0f;
    CAMetalLayer *ml = (CAMetalLayer *)self.metalView.layer;
    ml.contentsScale = sc;
    id<CAMetalDrawable> drawable = vl_step_and_render_metal(ml, (float)b.size.width, (float)b.size.height,
                                                            (float)b.size.width, (float)b.size.height, sc);
    [self.uiView setNeedsDisplay:YES];
    if (g_eng.screenCaptureMode && drawable && g_eng.renderedFrames >= g_eng.exitAfterFrames) {
        [self writeScreenshotAndExit:drawable viewW:(float)b.size.width viewH:(float)b.size.height scale:sc];
    }
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender { (void)sender; return YES; }
@end

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        VeloMacAppDelegate *del = [VeloMacAppDelegate new];
        [NSApp setDelegate:del];
        [NSApp run];
    }
    return 0;
}

#else /* ============================================================================
       * iOS UIKit Host
       * ============================================================================ */

@interface VeloIosMetalView : UIView
@property (nonatomic, readonly) CAMetalLayer *metalLayer;
@end
@implementation VeloIosMetalView
+ (Class)layerClass { return [CAMetalLayer class]; }
- (CAMetalLayer *)metalLayer { return (CAMetalLayer *)self.layer; }
@end

@interface VeloIosUiView : UIView <UIKeyInput>
@property (nonatomic, assign) CGPoint lastPt;
@end

@implementation VeloIosUiView
- (BOOL)canBecomeFirstResponder { return vl_ui_find_focused_input(&g_eng.ui) != NULL; }
- (BOOL)hasText {
    VlUiNode *n = vl_ui_find_focused_input(&g_eng.ui);
    return n && n->bind_str && n->bind_str->s[0] != '\0';
}
- (void)insertText:(NSString *)text {
    for (NSUInteger i = 0; i < text.length; i++) {
        vl_ui_handle_text_char(&g_eng.ui, (int)[text characterAtIndex:i]);
    }
    [self setNeedsDisplay];
}
- (void)deleteBackward {
    vl_ui_handle_text_char(&g_eng.ui, 8);
    [self setNeedsDisplay];
}

- (void)drawRect:(CGRect)rect {
    (void)rect;
    CGContextRef cg = UIGraphicsGetCurrentContext();
    vl_cg_draw_paint_list(cg, &g_eng.paint);
}

- (void)touchesBegan:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)ev {
    (void)ev;
    CGPoint p = [touches.anyObject locationInView:self];
    self.lastPt = p;
    bool hitUi = vl_ui_pointer_down(&g_eng.ui, (float)p.x, (float)p.y, vl_app_dispatch_action);
    if (vl_ui_find_focused_input(&g_eng.ui)) [self becomeFirstResponder];
    else { [self resignFirstResponder]; if (!hitUi) vl_app_on_tap((float)p.x, (float)p.y); }
    [self setNeedsDisplay];
}

- (void)touchesMoved:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)ev {
    (void)ev;
    CGPoint p = [touches.anyObject locationInView:self];
    float dx = (float)(p.x - self.lastPt.x);
    float dy = (float)(p.y - self.lastPt.y);
    self.lastPt = p;
    if (!vl_ui_pointer_move(&g_eng.ui, (float)p.x, (float)p.y)) {
        g_eng.ui.scroll_y -= dy;
        vl_app_on_drag((float)p.x, (float)p.y, dx, dy);
    }
    [self setNeedsDisplay];
}

- (void)touchesEnded:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)ev {
    (void)touches; (void)ev;
    vl_ui_pointer_up(&g_eng.ui);
    [self setNeedsDisplay];
}
@end

@interface VeloIosVC : UIViewController
@property (nonatomic, strong) VeloIosMetalView *metalView;
@property (nonatomic, strong) VeloIosUiView *uiView;
@property (nonatomic, strong) CADisplayLink *displayLink;
@end

@implementation VeloIosVC
- (BOOL)prefersStatusBarHidden { return YES; }

- (void)viewDidLoad {
    [super viewDidLoad];
    CGRect b = self.view.bounds;
    self.metalView = [[VeloIosMetalView alloc] initWithFrame:b];
    self.metalView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    [self.view addSubview:self.metalView];

    self.uiView = [[VeloIosUiView alloc] initWithFrame:UIEdgeInsetsInsetRect(b, self.view.safeAreaInsets)];
    self.uiView.backgroundColor = [UIColor clearColor];
    self.uiView.opaque = NO;
    [self.view addSubview:self.uiView];

    CGFloat sc = self.traitCollection.displayScale > 0 ? self.traitCollection.displayScale : 3.0;
    self.metalView.metalLayer.contentsScale = sc;
    vl_init_metal_engine(self.metalView.metalLayer);

    self.displayLink = [CADisplayLink displayLinkWithTarget:self selector:@selector(onFrame:)];
    [self.displayLink addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
}

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    self.metalView.frame = self.view.bounds;
    self.uiView.frame = UIEdgeInsetsInsetRect(self.view.bounds, self.view.safeAreaInsets);
}

- (void)onFrame:(CADisplayLink *)dl {
    (void)dl;
    CGFloat sc = self.traitCollection.displayScale > 0 ? self.traitCollection.displayScale : 3.0;
    self.metalView.metalLayer.contentsScale = sc;
    CGSize msz = self.metalView.bounds.size;
    CGSize usz = self.uiView.bounds.size;
    vl_step_and_render_metal(self.metalView.metalLayer, (float)msz.width, (float)msz.height,
                             (float)usz.width, (float)usz.height, (float)sc);
    [self.uiView setNeedsDisplay];
}
@end

@interface VeloAppSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property (nonatomic, strong) UIWindow *window;
@end
@implementation VeloAppSceneDelegate
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)sess options:(UISceneConnectionOptions *)opts {
    (void)sess; (void)opts;
    UIWindowScene *ws = (UIWindowScene *)scene;
    self.window = [[UIWindow alloc] initWithWindowScene:ws];
    self.window.rootViewController = [VeloIosVC new];
    [self.window makeKeyAndVisible];
}
@end

@interface VeloAppDelegate : UIResponder <UIApplicationDelegate>
@end
@implementation VeloAppDelegate
- (UISceneConfiguration *)application:(UIApplication *)app configurationForConnectingSceneSession:(UISceneSession *)sess options:(UISceneConnectionOptions *)opts {
    (void)app; (void)opts;
    UISceneConfiguration *cfg = [[UISceneConfiguration alloc] initWithName:@"Default Configuration" sessionRole:sess.role];
    cfg.delegateClass = [VeloAppSceneDelegate class];
    return cfg;
}
@end

int main(int argc, char **argv) {
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([VeloAppDelegate class]));
    }
}
#endif
