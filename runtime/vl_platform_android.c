/*
 * vl_platform_android.c — Velo 1.0 Universal Android Vulkan 1.1 + Native Canvas JNI Runtime
 * Zero Gradle, zero AndroidX — links directly against libvulkan, libandroid, liblog, libm.
 */
#define _POSIX_C_SOURCE 200809L
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <jni.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define VK_USE_PLATFORM_ANDROID_KHR 1
#include <vulkan/vulkan.h>

#include "vl_user_app.h"
#include "vl_ui.h"
#include "vl_meshes.h"
#include "vl_v1_shaders_spv.h"

#define VL_TAG "VeloV1"
#define VL_LOGI(...) __android_log_print(ANDROID_LOG_INFO, VL_TAG, __VA_ARGS__)
#define VL_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, VL_TAG, __VA_ARGS__)

#define VL_VK_INFLIGHT 2
#define VL_SHADOW_RES 512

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

typedef struct {
    int req_id;
    int status;
    vl_str body;
} VlHttpDoneItem;

/* ---------------- Math Helpers (identical right-handed convention as Apple Metal) ---------------- */
static inline vl_mat4 vl_m4_mul(vl_mat4 a, vl_mat4 b) {
    vl_mat4 o = {0};
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            o.c[col][row] = a.c[0][row] * b.c[col][0] + a.c[1][row] * b.c[col][1]
                          + a.c[2][row] * b.c[col][2] + a.c[3][row] * b.c[col][3];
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
    m.c[0][0] = 2.0f / (r - l);
    m.c[1][1] = 2.0f / (t - b);
    m.c[2][2] = -1.0f / (f - n);
    m.c[3][0] = -(r + l) / (r - l);
    m.c[3][1] = -(t + b) / (t - b);
    m.c[3][2] = -n / (f - n);
    m.c[3][3] = 1.0f;
    return m;
}

static inline vl_mat4 vl_m4_look(vl_vec3 eye, vl_vec3 tgt) {
    vl_vec3 z = vl_vec3_norm(vl_vec3_sub(eye, tgt));
    vl_vec3 ref_up = fabsf(z.y) > 0.99f ? (vl_vec3){0.0f, 0.0f, 1.0f} : (vl_vec3){0.0f, 1.0f, 0.0f};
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

/* ---------------- Global Runtime State ---------------- */
static struct {
    JavaVM *jvm;
    jobject activity;
    jmethodID mid_audio_beep;
    jmethodID mid_haptic;
    jmethodID mid_store_get;
    jmethodID mid_store_set;
    jmethodID mid_http_get;

    uint8_t *paint_buf;
    size_t paint_cap;

    VlMeshBank meshes;
    VlUiCtx ui;
    VlUiPaintList paint;

    bool inited;
    uint64_t last_ns;

    pthread_mutex_t http_mtx;
    VlHttpDoneItem http_q[8];
    int http_q_cnt;
    int http_next_id;

    /* Vulkan state */
    ANativeWindow *win;
    bool vk_ready;
    VkInstance instance;
    VkPhysicalDevice phys;
    VkDevice device;
    uint32_t q_fam;
    VkQueue queue;
    VkPhysicalDeviceMemoryProperties mem_props;

    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkFormat sc_format;
    bool sc_is_srgb;
    VkExtent2D sc_extent;
    uint32_t sc_img_cnt;
    VkImage sc_imgs[8];
    VkImageView sc_views[8];
    VkFramebuffer sc_fbs[8];

    VkImage depth_img;
    VkDeviceMemory depth_mem;
    VkImageView depth_view;

    VkImage sh_img;
    VkDeviceMemory sh_mem;
    VkImageView sh_view;
    VkSampler sh_samp;
    VkFramebuffer sh_fb;

    VkRenderPass sh_rp;
    VkRenderPass main_rp;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout pip_layout;
    VkDescriptorPool dpool;
    VkDescriptorSet dsets[VL_VK_INFLIGHT];

    VkPipeline sh_pip;
    VkPipeline pbr_pip;

    VkBuffer vbuf;
    VkDeviceMemory vbuf_mem;
    VkBuffer ibuf;
    VkDeviceMemory ibuf_mem;

    VkBuffer ubo[VL_VK_INFLIGHT];
    VkDeviceMemory ubo_mem[VL_VK_INFLIGHT];
    void *ubo_ptr[VL_VK_INFLIGHT];

    VkBuffer inst[VL_VK_INFLIGHT];
    VkDeviceMemory inst_mem[VL_VK_INFLIGHT];
    void *inst_ptr[VL_VK_INFLIGHT];

    VkCommandPool cmd_pool;
    VkCommandBuffer cmd_bufs[VL_VK_INFLIGHT];
    VkSemaphore img_avail[VL_VK_INFLIGHT];
    VkSemaphore ren_done[VL_VK_INFLIGHT];
    VkFence fences[VL_VK_INFLIGHT];
    uint32_t cur_slot;
} g_an = {0};

static uint64_t vl_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static JNIEnv *vl_jni_env(bool *out_attached) {
    JNIEnv *env = NULL;
    *out_attached = false;
    if (!g_an.jvm) return NULL;
    jint st = (*g_an.jvm)->GetEnv(g_an.jvm, (void **)&env, JNI_VERSION_1_6);
    if (st == JNI_EDETACHED) {
        if ((*g_an.jvm)->AttachCurrentThread(g_an.jvm, &env, NULL) == JNI_OK) {
            *out_attached = true;
        } else {
            return NULL;
        }
    }
    return env;
}

/* ---------------- Platform Hooks ---------------- */
static void vl_an_audio_beep(float freq, float dur) {
    bool att = false;
    JNIEnv *env = vl_jni_env(&att);
    if (env && g_an.activity && g_an.mid_audio_beep) {
        (*env)->CallVoidMethod(env, g_an.activity, g_an.mid_audio_beep, (jfloat)freq, (jfloat)dur);
    }
    if (att) (*g_an.jvm)->DetachCurrentThread(g_an.jvm);
}

static void vl_an_audio_sfx(vl_str name) {
    if (strcmp(name.s, "coin") == 0 || strcmp(name.s, "score") == 0) vl_an_audio_beep(880.0f, 0.08f);
    else if (strcmp(name.s, "hit") == 0 || strcmp(name.s, "fail") == 0) vl_an_audio_beep(160.0f, 0.14f);
    else if (strcmp(name.s, "jump") == 0) vl_an_audio_beep(520.0f, 0.07f);
    else vl_an_audio_beep(440.0f, 0.06f);
}

static void vl_an_haptic(void) {
    bool att = false;
    JNIEnv *env = vl_jni_env(&att);
    if (env && g_an.activity && g_an.mid_haptic) {
        (*env)->CallVoidMethod(env, g_an.activity, g_an.mid_haptic, (jint)12);
    }
    if (att) (*g_an.jvm)->DetachCurrentThread(g_an.jvm);
}

static void vl_an_store_set_str(vl_str key, vl_str val) {
    vl_kv_set_str(key, val);
    bool att = false;
    JNIEnv *env = vl_jni_env(&att);
    if (env && g_an.activity && g_an.mid_store_set) {
        jstring jk = (*env)->NewStringUTF(env, key.s);
        jstring jv = (*env)->NewStringUTF(env, val.s);
        (*env)->CallVoidMethod(env, g_an.activity, g_an.mid_store_set, jk, jv);
        (*env)->DeleteLocalRef(env, jk);
        (*env)->DeleteLocalRef(env, jv);
    }
    if (att) (*g_an.jvm)->DetachCurrentThread(g_an.jvm);
}

static vl_str vl_an_store_get_str(vl_str key, vl_str defval) {
    vl_str out = defval;
    bool att = false;
    JNIEnv *env = vl_jni_env(&att);
    if (env && g_an.activity && g_an.mid_store_get) {
        jstring jk = (*env)->NewStringUTF(env, key.s);
        jstring jr = (jstring)(*env)->CallObjectMethod(env, g_an.activity, g_an.mid_store_get, jk);
        (*env)->DeleteLocalRef(env, jk);
        if (jr) {
            const char *cstr = (*env)->GetStringUTFChars(env, jr, NULL);
            if (cstr) {
                out = vl_str_from(cstr);
                (*env)->ReleaseStringUTFChars(env, jr, cstr);
            }
            (*env)->DeleteLocalRef(env, jr);
        }
    }
    if (att) (*g_an.jvm)->DetachCurrentThread(g_an.jvm);
    return out;
}

static void vl_an_store_set_int(vl_str key, int val) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%d", val);
    vl_an_store_set_str(key, vl_str_from(buf));
}

static int vl_an_store_get_int(vl_str key, int defval) {
    vl_str s = vl_an_store_get_str(key, vl_str_from(""));
    if (s.s[0] == '\0') return defval;
    return atoi(s.s);
}

static int vl_an_http_get(vl_str url) {
    int rid = g_an.http_next_id++;
    if (!vl_url_is_http(url.s)) {
        pthread_mutex_lock(&g_an.http_mtx);
        if (g_an.http_q_cnt < 8) {
            VlHttpDoneItem *it = &g_an.http_q[g_an.http_q_cnt++];
            it->req_id = rid;
            it->status = 0;
            it->body = vl_str_from("blocked_scheme");
        }
        pthread_mutex_unlock(&g_an.http_mtx);
        return rid;
    }
    bool att = false;
    JNIEnv *env = vl_jni_env(&att);
    if (env && g_an.activity && g_an.mid_http_get) {
        jstring ju = (*env)->NewStringUTF(env, url.s);
        (*env)->CallVoidMethod(env, g_an.activity, g_an.mid_http_get, (jint)rid, ju);
        (*env)->DeleteLocalRef(env, ju);
    }
    if (att) (*g_an.jvm)->DetachCurrentThread(g_an.jvm);
    return rid;
}

static void vl_an_log(vl_str msg) {
    VL_LOGI("%s", msg.s);
}

/* ---------------- Vulkan Helpers ---------------- */
static uint32_t vl_vk_find_mem(uint32_t type_bits, VkMemoryPropertyFlags req, VkMemoryPropertyFlags fallback) {
    for (uint32_t i = 0; i < g_an.mem_props.memoryTypeCount; i++) {
        if ((type_bits & (1u << i)) && (g_an.mem_props.memoryTypes[i].propertyFlags & req) == req) return i;
    }
    for (uint32_t i = 0; i < g_an.mem_props.memoryTypeCount; i++) {
        if ((type_bits & (1u << i)) && (g_an.mem_props.memoryTypes[i].propertyFlags & fallback) == fallback) return i;
    }
    return 0;
}

static bool vl_vk_create_buf(VkDeviceSize sz, VkBufferUsageFlags usage, VkMemoryPropertyFlags req,
                             VkBuffer *out_buf, VkDeviceMemory *out_mem) {
    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = sz, .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE
    };
    if (vkCreateBuffer(g_an.device, &bci, NULL, out_buf) != VK_SUCCESS) return false;
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(g_an.device, *out_buf, &mr);
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = mr.size,
        .memoryTypeIndex = vl_vk_find_mem(mr.memoryTypeBits, req, req)
    };
    if (vkAllocateMemory(g_an.device, &mai, NULL, out_mem) != VK_SUCCESS) return false;
    vkBindBufferMemory(g_an.device, *out_buf, *out_mem, 0);
    return true;
}

static VkShaderModule vl_vk_shader(const uint32_t *code, size_t size_bytes) {
    VkShaderModuleCreateInfo sci = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = size_bytes, .pCode = code
    };
    VkShaderModule mod = VK_NULL_HANDLE;
    vkCreateShaderModule(g_an.device, &sci, NULL, &mod);
    return mod;
}

static void vl_vk_destroy_swapchain_objs(void) {
    if (!g_an.device) return;
    for (uint32_t i = 0; i < g_an.sc_img_cnt; i++) {
        if (g_an.sc_fbs[i]) vkDestroyFramebuffer(g_an.device, g_an.sc_fbs[i], NULL);
        if (g_an.sc_views[i]) vkDestroyImageView(g_an.device, g_an.sc_views[i], NULL);
        g_an.sc_fbs[i] = VK_NULL_HANDLE;
        g_an.sc_views[i] = VK_NULL_HANDLE;
    }
    g_an.sc_img_cnt = 0;
    if (g_an.depth_view) { vkDestroyImageView(g_an.device, g_an.depth_view, NULL); g_an.depth_view = VK_NULL_HANDLE; }
    if (g_an.depth_img) { vkDestroyImage(g_an.device, g_an.depth_img, NULL); g_an.depth_img = VK_NULL_HANDLE; }
    if (g_an.depth_mem) { vkFreeMemory(g_an.device, g_an.depth_mem, NULL); g_an.depth_mem = VK_NULL_HANDLE; }
    if (g_an.swapchain) { vkDestroySwapchainKHR(g_an.device, g_an.swapchain, NULL); g_an.swapchain = VK_NULL_HANDLE; }
}

static bool vl_vk_create_swapchain_objs(void) {
    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_an.phys, g_an.surface, &caps) != VK_SUCCESS) return false;
    uint32_t fmt_cnt = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_an.phys, g_an.surface, &fmt_cnt, NULL);
    if (fmt_cnt == 0) return false;
    VkSurfaceFormatKHR fmts[16];
    if (fmt_cnt > 16) fmt_cnt = 16;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_an.phys, g_an.surface, &fmt_cnt, fmts);
    if (fmt_cnt == 0) return false;

    VkSurfaceFormatKHR chosen = fmts[0];
    for (uint32_t i = 0; i < fmt_cnt; i++) {
        if (fmts[i].format == VK_FORMAT_R8G8B8A8_SRGB) { chosen = fmts[i]; break; }
    }
    g_an.sc_format = chosen.format;
    g_an.sc_is_srgb = (chosen.format == VK_FORMAT_R8G8B8A8_SRGB);

    uint32_t pm_cnt = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_an.phys, g_an.surface, &pm_cnt, NULL);
    VkPresentModeKHR pms[8];
    if (pm_cnt > 8) pm_cnt = 8;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_an.phys, g_an.surface, &pm_cnt, pms);
    VkPresentModeKHR pmode = VK_PRESENT_MODE_FIFO_KHR;
    for (uint32_t i = 0; i < pm_cnt; i++) {
        if (pms[i] == VK_PRESENT_MODE_MAILBOX_KHR) { pmode = VK_PRESENT_MODE_MAILBOX_KHR; break; }
    }

    VkExtent2D ext = caps.currentExtent;
    if (ext.width == 0xFFFFFFFFu || ext.width == 0 || ext.height == 0) {
        ext.width = (uint32_t)ANativeWindow_getWidth(g_an.win);
        ext.height = (uint32_t)ANativeWindow_getHeight(g_an.win);
        if (ext.width < 1) ext.width = 1;
        if (ext.height < 1) ext.height = 1;
    }
    g_an.sc_extent = ext;

    uint32_t img_cnt = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && img_cnt > caps.maxImageCount) img_cnt = caps.maxImageCount;
    if (img_cnt > 8) img_cnt = 8;

    VkSwapchainCreateInfoKHR sci = {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = g_an.surface,
        .minImageCount = img_cnt,
        .imageFormat = chosen.format,
        .imageColorSpace = chosen.colorSpace,
        .imageExtent = ext,
        .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = caps.currentTransform,
        .compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
        .presentMode = pmode,
        .clipped = VK_TRUE
    };
    if (vkCreateSwapchainKHR(g_an.device, &sci, NULL, &g_an.swapchain) != VK_SUCCESS) return false;

    uint32_t actual = 8;
    vkGetSwapchainImagesKHR(g_an.device, g_an.swapchain, &actual, g_an.sc_imgs);
    if (actual > 8) actual = 8;
    g_an.sc_img_cnt = actual;

    /* Transient D16_UNORM depth image (zero DRAM writeback on Mali TBDR) */
    VkImageCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_D16_UNORM,
        .extent = { ext.width, ext.height, 1 },
        .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED
    };
    if (vkCreateImage(g_an.device, &dci, NULL, &g_an.depth_img) != VK_SUCCESS) return false;
    VkMemoryRequirements dmr;
    vkGetImageMemoryRequirements(g_an.device, g_an.depth_img, &dmr);
    VkMemoryAllocateInfo dmai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = dmr.size,
        .memoryTypeIndex = vl_vk_find_mem(dmr.memoryTypeBits, VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
    };
    if (vkAllocateMemory(g_an.device, &dmai, NULL, &g_an.depth_mem) != VK_SUCCESS) return false;
    vkBindImageMemory(g_an.device, g_an.depth_img, g_an.depth_mem, 0);

    VkImageViewCreateInfo dvci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = g_an.depth_img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_D16_UNORM,
        .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 }
    };
    vkCreateImageView(g_an.device, &dvci, NULL, &g_an.depth_view);

    for (uint32_t i = 0; i < g_an.sc_img_cnt; i++) {
        VkImageViewCreateInfo ivci = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = g_an.sc_imgs[i], .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = chosen.format,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        vkCreateImageView(g_an.device, &ivci, NULL, &g_an.sc_views[i]);
        VkImageView atts[2] = { g_an.sc_views[i], g_an.depth_view };
        VkFramebufferCreateInfo fci = {
            .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            .renderPass = g_an.main_rp,
            .attachmentCount = 2, .pAttachments = atts,
            .width = ext.width, .height = ext.height, .layers = 1
        };
        vkCreateFramebuffer(g_an.device, &fci, NULL, &g_an.sc_fbs[i]);
    }
    return true;
}

static bool vl_vk_init(ANativeWindow *win) {
    g_an.win = win;
    const char *iexts[] = { "VK_KHR_surface", "VK_KHR_android_surface" };
    VkApplicationInfo ai = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = VL_APP_NAME, .apiVersion = VK_API_VERSION_1_1
    };
    VkInstanceCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &ai,
        .enabledExtensionCount = 2, .ppEnabledExtensionNames = iexts
    };
    if (vkCreateInstance(&ici, NULL, &g_an.instance) != VK_SUCCESS) return false;

    VkAndroidSurfaceCreateInfoKHR asci = {
        .sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
        .window = win
    };
    if (vkCreateAndroidSurfaceKHR(g_an.instance, &asci, NULL, &g_an.surface) != VK_SUCCESS) return false;

    uint32_t gpu_cnt = 1;
    vkEnumeratePhysicalDevices(g_an.instance, &gpu_cnt, &g_an.phys);
    if (gpu_cnt == 0 || !g_an.phys) return false;
    vkGetPhysicalDeviceMemoryProperties(g_an.phys, &g_an.mem_props);

    uint32_t qcnt = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_an.phys, &qcnt, NULL);
    VkQueueFamilyProperties qps[16];
    if (qcnt > 16) qcnt = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(g_an.phys, &qcnt, qps);
    g_an.q_fam = 0;
    for (uint32_t i = 0; i < qcnt; i++) {
        VkBool32 sup = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(g_an.phys, i, g_an.surface, &sup);
        if ((qps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && sup) { g_an.q_fam = i; break; }
    }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo dqci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = g_an.q_fam, .queueCount = 1, .pQueuePriorities = &prio
    };
    const char *dexts[] = { "VK_KHR_swapchain" };
    VkDeviceCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &dqci,
        .enabledExtensionCount = 1, .ppEnabledExtensionNames = dexts
    };
    if (vkCreateDevice(g_an.phys, &dci, NULL, &g_an.device) != VK_SUCCESS) return false;
    vkGetDeviceQueue(g_an.device, g_an.q_fam, 0, &g_an.queue);

    /* Shadow render pass (D16_UNORM -> SHADER_READ_ONLY) */
    VkAttachmentDescription sh_att = {
        .format = VK_FORMAT_D16_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
    };
    VkAttachmentReference sh_ref = { 0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sh_sp = {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .pDepthStencilAttachment = &sh_ref
    };
    VkSubpassDependency sh_deps[2] = {
        { VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
          VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_DEPENDENCY_BY_REGION_BIT },
        { 0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_DEPENDENCY_BY_REGION_BIT }
    };
    VkRenderPassCreateInfo shrpi = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &sh_att,
        .subpassCount = 1, .pSubpasses = &sh_sp,
        .dependencyCount = 2, .pDependencies = sh_deps
    };
    vkCreateRenderPass(g_an.device, &shrpi, NULL, &g_an.sh_rp);

    /* Main render pass */
    VkSurfaceFormatKHR fmts[16];
    uint32_t fcnt = 16;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_an.phys, g_an.surface, &fcnt, fmts);
    VkFormat sc_fmt = fmts[0].format;
    for (uint32_t i = 0; i < fcnt; i++) {
        if (fmts[i].format == VK_FORMAT_R8G8B8A8_SRGB) { sc_fmt = VK_FORMAT_R8G8B8A8_SRGB; break; }
    }
    VkAttachmentDescription m_atts[2] = {
        { .format = sc_fmt, .samples = VK_SAMPLE_COUNT_1_BIT,
          .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
          .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
          .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR },
        { .format = VK_FORMAT_D16_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT,
          .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
          .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
          .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL }
    };
    VkAttachmentReference c_ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference d_ref = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkSubpassDescription m_sp = {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1, .pColorAttachments = &c_ref,
        .pDepthStencilAttachment = &d_ref
    };
    VkSubpassDependency m_dep = {
        VK_SUBPASS_EXTERNAL, 0,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
        0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, 0
    };
    VkRenderPassCreateInfo mrpi = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 2, .pAttachments = m_atts,
        .subpassCount = 1, .pSubpasses = &m_sp,
        .dependencyCount = 1, .pDependencies = &m_dep
    };
    vkCreateRenderPass(g_an.device, &mrpi, NULL, &g_an.main_rp);

    /* Shadow map texture + sampler + fb */
    VkImageCreateInfo shici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_D16_UNORM,
        .extent = { VL_SHADOW_RES, VL_SHADOW_RES, 1 },
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED
    };
    vkCreateImage(g_an.device, &shici, NULL, &g_an.sh_img);
    VkMemoryRequirements smr;
    vkGetImageMemoryRequirements(g_an.device, g_an.sh_img, &smr);
    VkMemoryAllocateInfo smai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = smr.size,
        .memoryTypeIndex = vl_vk_find_mem(smr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)
    };
    vkAllocateMemory(g_an.device, &smai, NULL, &g_an.sh_mem);
    vkBindImageMemory(g_an.device, g_an.sh_img, g_an.sh_mem, 0);
    VkImageViewCreateInfo shvci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = g_an.sh_img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_D16_UNORM,
        .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 }
    };
    vkCreateImageView(g_an.device, &shvci, NULL, &g_an.sh_view);
    VkSamplerCreateInfo spci = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .compareEnable = VK_TRUE, .compareOp = VK_COMPARE_OP_LESS_OR_EQUAL
    };
    vkCreateSampler(g_an.device, &spci, NULL, &g_an.sh_samp);
    VkFramebufferCreateInfo shfci = {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = g_an.sh_rp, .attachmentCount = 1, .pAttachments = &g_an.sh_view,
        .width = VL_SHADOW_RES, .height = VL_SHADOW_RES, .layers = 1
    };
    vkCreateFramebuffer(g_an.device, &shfci, NULL, &g_an.sh_fb);

    /* Descriptor layout & pipelines */
    VkDescriptorSetLayoutBinding dbs[2] = {
        { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL }
    };
    VkDescriptorSetLayoutCreateInfo dslci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 2, .pBindings = dbs
    };
    vkCreateDescriptorSetLayout(g_an.device, &dslci, NULL, &g_an.dsl);
    VkPipelineLayoutCreateInfo plci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &g_an.dsl
    };
    vkCreatePipelineLayout(g_an.device, &plci, NULL, &g_an.pip_layout);

    VkVertexInputBindingDescription vbd[2] = {
        { 0, sizeof(VlVert3D), VK_VERTEX_INPUT_RATE_VERTEX },
        { 1, sizeof(VlGpuInst), VK_VERTEX_INPUT_RATE_INSTANCE }
    };
    VkVertexInputAttributeDescription vad[8] = {
        { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0 },
        { 1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12 },
        { 2, 0, VK_FORMAT_R32G32_SFLOAT, 24 },
        { 3, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0 },
        { 4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 16 },
        { 5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 32 },
        { 6, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 48 },
        { 7, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 64 }
    };
    VkPipelineVertexInputStateCreateInfo pvi = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 2, .pVertexBindingDescriptions = vbd,
        .vertexAttributeDescriptionCount = 8, .pVertexAttributeDescriptions = vad
    };
    VkPipelineInputAssemblyStateCreateInfo pia = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
    };
    VkPipelineViewportStateCreateInfo pvp = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .scissorCount = 1
    };
    VkDynamicState dyns[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo pdyn = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2, .pDynamicStates = dyns
    };
    VkPipelineMultisampleStateCreateInfo pms = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT
    };
    VkPipelineDepthStencilStateCreateInfo pds = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE, .depthCompareOp = VK_COMPARE_OP_LESS
    };

    VkShaderModule sv = vl_vk_shader(VL_V1_SPV_SHADOW_VERT, VL_V1_SPV_SHADOW_VERT_SIZE);
    VkShaderModule sf = vl_vk_shader(VL_V1_SPV_SHADOW_FRAG, VL_V1_SPV_SHADOW_FRAG_SIZE);
    VkPipelineShaderStageCreateInfo sh_st[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = sv, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = sf, .pName = "main" }
    };
    VkPipelineRasterizationStateCreateInfo sh_ras = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_BACK_BIT, .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
        .depthBiasEnable = VK_TRUE, .depthBiasConstantFactor = 1.5f, .depthBiasSlopeFactor = 1.75f,
        .lineWidth = 1.0f
    };
    VkGraphicsPipelineCreateInfo sh_gp = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2, .pStages = sh_st,
        .pVertexInputState = &pvi, .pInputAssemblyState = &pia,
        .pViewportState = &pvp, .pRasterizationState = &sh_ras,
        .pMultisampleState = &pms, .pDepthStencilState = &pds,
        .pDynamicState = &pdyn, .layout = g_an.pip_layout, .renderPass = g_an.sh_rp
    };
    vkCreateGraphicsPipelines(g_an.device, VK_NULL_HANDLE, 1, &sh_gp, NULL, &g_an.sh_pip);
    vkDestroyShaderModule(g_an.device, sv, NULL);
    vkDestroyShaderModule(g_an.device, sf, NULL);

    VkShaderModule pv = vl_vk_shader(VL_V1_SPV_PBR_VERT, VL_V1_SPV_PBR_VERT_SIZE);
    VkShaderModule pf = vl_vk_shader(VL_V1_SPV_PBR_FRAG, VL_V1_SPV_PBR_FRAG_SIZE);
    VkPipelineShaderStageCreateInfo p_st[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = pv, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = pf, .pName = "main" }
    };
    VkPipelineRasterizationStateCreateInfo p_ras = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_BACK_BIT, .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
        .lineWidth = 1.0f
    };
    VkPipelineColorBlendAttachmentState cba = {
        .blendEnable = VK_FALSE,
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT
    };
    VkPipelineColorBlendStateCreateInfo pcb = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &cba
    };
    VkGraphicsPipelineCreateInfo p_gp = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2, .pStages = p_st,
        .pVertexInputState = &pvi, .pInputAssemblyState = &pia,
        .pViewportState = &pvp, .pRasterizationState = &p_ras,
        .pMultisampleState = &pms, .pDepthStencilState = &pds,
        .pColorBlendState = &pcb, .pDynamicState = &pdyn,
        .layout = g_an.pip_layout, .renderPass = g_an.main_rp
    };
    vkCreateGraphicsPipelines(g_an.device, VK_NULL_HANDLE, 1, &p_gp, NULL, &g_an.pbr_pip);
    vkDestroyShaderModule(g_an.device, pv, NULL);
    vkDestroyShaderModule(g_an.device, pf, NULL);

    /* Upload Mega VBO / IBO */
    VkDeviceSize vsz = (VkDeviceSize)g_an.meshes.vert_count * sizeof(VlVert3D);
    VkDeviceSize isz = (VkDeviceSize)g_an.meshes.index_count * sizeof(uint32_t);
    vl_vk_create_buf(vsz, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &g_an.vbuf, &g_an.vbuf_mem);
    vl_vk_create_buf(isz, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &g_an.ibuf, &g_an.ibuf_mem);
    void *mp = NULL;
    vkMapMemory(g_an.device, g_an.vbuf_mem, 0, vsz, 0, &mp);
    memcpy(mp, g_an.meshes.verts, (size_t)vsz);
    vkUnmapMemory(g_an.device, g_an.vbuf_mem);
    vkMapMemory(g_an.device, g_an.ibuf_mem, 0, isz, 0, &mp);
    memcpy(mp, g_an.meshes.indices, (size_t)isz);
    vkUnmapMemory(g_an.device, g_an.ibuf_mem);

    /* Descriptor pool + sets + per-slot UBO/Instance buffers */
    VkDescriptorPoolSize dps[2] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VL_VK_INFLIGHT },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VL_VK_INFLIGHT }
    };
    VkDescriptorPoolCreateInfo dpci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = VL_VK_INFLIGHT, .poolSizeCount = 2, .pPoolSizes = dps
    };
    vkCreateDescriptorPool(g_an.device, &dpci, NULL, &g_an.dpool);

    VkCommandPoolCreateInfo cpci = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = g_an.q_fam
    };
    vkCreateCommandPool(g_an.device, &cpci, NULL, &g_an.cmd_pool);
    VkCommandBufferAllocateInfo cbai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = g_an.cmd_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = VL_VK_INFLIGHT
    };
    vkAllocateCommandBuffers(g_an.device, &cbai, g_an.cmd_bufs);

    VkDescriptorSetLayout layouts[VL_VK_INFLIGHT] = { g_an.dsl, g_an.dsl };
    VkDescriptorSetAllocateInfo dsai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = g_an.dpool, .descriptorSetCount = VL_VK_INFLIGHT, .pSetLayouts = layouts
    };
    vkAllocateDescriptorSets(g_an.device, &dsai, g_an.dsets);

    for (uint32_t i = 0; i < VL_VK_INFLIGHT; i++) {
        vl_vk_create_buf(sizeof(VlFrameUniforms), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &g_an.ubo[i], &g_an.ubo_mem[i]);
        vkMapMemory(g_an.device, g_an.ubo_mem[i], 0, sizeof(VlFrameUniforms), 0, &g_an.ubo_ptr[i]);

        vl_vk_create_buf((VkDeviceSize)VL_MAX_DRAW3D * sizeof(VlGpuInst), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &g_an.inst[i], &g_an.inst_mem[i]);
        vkMapMemory(g_an.device, g_an.inst_mem[i], 0, (VkDeviceSize)VL_MAX_DRAW3D * sizeof(VlGpuInst), 0, &g_an.inst_ptr[i]);

        VkDescriptorBufferInfo dbi = { g_an.ubo[i], 0, sizeof(VlFrameUniforms) };
        VkDescriptorImageInfo dii = { g_an.sh_samp, g_an.sh_view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL };
        VkWriteDescriptorSet wds[2] = {
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_an.dsets[i], .dstBinding = 0,
              .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &dbi },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_an.dsets[i], .dstBinding = 1,
              .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &dii }
        };
        vkUpdateDescriptorSets(g_an.device, 2, wds, 0, NULL);

        VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT };
        vkCreateSemaphore(g_an.device, &sci, NULL, &g_an.img_avail[i]);
        vkCreateSemaphore(g_an.device, &sci, NULL, &g_an.ren_done[i]);
        vkCreateFence(g_an.device, &fci, NULL, &g_an.fences[i]);
    }

    if (!vl_vk_create_swapchain_objs()) return false;
    g_an.vk_ready = true;
    VL_LOGI("Vulkan 1.1 ready (%ux%u, srgb=%d)", g_an.sc_extent.width, g_an.sc_extent.height, g_an.sc_is_srgb ? 1 : 0);
    return true;
}

static void vl_vk_destroy(void) {
    if (g_an.device) {
        vkDeviceWaitIdle(g_an.device);
        vl_vk_destroy_swapchain_objs();
        for (uint32_t i = 0; i < VL_VK_INFLIGHT; i++) {
            if (g_an.ubo[i]) vkDestroyBuffer(g_an.device, g_an.ubo[i], NULL);
            if (g_an.ubo_mem[i]) vkFreeMemory(g_an.device, g_an.ubo_mem[i], NULL);
            if (g_an.inst[i]) vkDestroyBuffer(g_an.device, g_an.inst[i], NULL);
            if (g_an.inst_mem[i]) vkFreeMemory(g_an.device, g_an.inst_mem[i], NULL);
            if (g_an.img_avail[i]) vkDestroySemaphore(g_an.device, g_an.img_avail[i], NULL);
            if (g_an.ren_done[i]) vkDestroySemaphore(g_an.device, g_an.ren_done[i], NULL);
            if (g_an.fences[i]) vkDestroyFence(g_an.device, g_an.fences[i], NULL);
        }
        if (g_an.cmd_pool) vkDestroyCommandPool(g_an.device, g_an.cmd_pool, NULL);
        if (g_an.dpool) vkDestroyDescriptorPool(g_an.device, g_an.dpool, NULL);
        if (g_an.vbuf) vkDestroyBuffer(g_an.device, g_an.vbuf, NULL);
        if (g_an.vbuf_mem) vkFreeMemory(g_an.device, g_an.vbuf_mem, NULL);
        if (g_an.ibuf) vkDestroyBuffer(g_an.device, g_an.ibuf, NULL);
        if (g_an.ibuf_mem) vkFreeMemory(g_an.device, g_an.ibuf_mem, NULL);
        if (g_an.sh_pip) vkDestroyPipeline(g_an.device, g_an.sh_pip, NULL);
        if (g_an.pbr_pip) vkDestroyPipeline(g_an.device, g_an.pbr_pip, NULL);
        if (g_an.pip_layout) vkDestroyPipelineLayout(g_an.device, g_an.pip_layout, NULL);
        if (g_an.dsl) vkDestroyDescriptorSetLayout(g_an.device, g_an.dsl, NULL);
        if (g_an.sh_fb) vkDestroyFramebuffer(g_an.device, g_an.sh_fb, NULL);
        if (g_an.sh_samp) vkDestroySampler(g_an.device, g_an.sh_samp, NULL);
        if (g_an.sh_view) vkDestroyImageView(g_an.device, g_an.sh_view, NULL);
        if (g_an.sh_img) vkDestroyImage(g_an.device, g_an.sh_img, NULL);
        if (g_an.sh_mem) vkFreeMemory(g_an.device, g_an.sh_mem, NULL);
        if (g_an.sh_rp) vkDestroyRenderPass(g_an.device, g_an.sh_rp, NULL);
        if (g_an.main_rp) vkDestroyRenderPass(g_an.device, g_an.main_rp, NULL);
        vkDestroyDevice(g_an.device, NULL);
    }
    if (g_an.surface && g_an.instance) vkDestroySurfaceKHR(g_an.instance, g_an.surface, NULL);
    if (g_an.instance) vkDestroyInstance(g_an.instance, NULL);
    if (g_an.win) ANativeWindow_release(g_an.win);
    g_an.win = NULL;
    g_an.surface = VK_NULL_HANDLE;
    g_an.device = VK_NULL_HANDLE;
    g_an.instance = VK_NULL_HANDLE;
    g_an.vk_ready = false;
}

static void vl_vk_render_frame(void) {
    if (!g_an.vk_ready || !g_an.swapchain) return;
    uint32_t slot = g_an.cur_slot % VL_VK_INFLIGHT;
    vkWaitForFences(g_an.device, 1, &g_an.fences[slot], VK_TRUE, UINT64_MAX);

    uint32_t img_idx = 0;
    VkResult ar = vkAcquireNextImageKHR(g_an.device, g_an.swapchain, UINT64_MAX, g_an.img_avail[slot], VK_NULL_HANDLE, &img_idx);
    if (ar == VK_ERROR_OUT_OF_DATE_KHR) {
        vkDeviceWaitIdle(g_an.device);
        vl_vk_destroy_swapchain_objs();
        vl_vk_create_swapchain_objs();
        return;
    } else if (ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR) {
        return;
    }
    vkResetFences(g_an.device, 1, &g_an.fences[slot]);

    /* Update per-slot uniforms & instanced draws */
    VlFrameUniforms fu = {0};
    float aspect = (float)g_an.sc_extent.width / (float)(g_an.sc_extent.height > 0 ? g_an.sc_extent.height : 1);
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
    fu.ambient_color[3] = g_an.sc_is_srgb ? 1.0f : (1.0f / 2.2f);
    memcpy(g_an.ubo_ptr[slot], &fu, sizeof(fu));

    VlGpuInst *dst = (VlGpuInst *)g_an.inst_ptr[slot];
    uint32_t mesh_base[VL_MAX_MESHES] = {0}, mesh_cnt[VL_MAX_MESHES] = {0};
    int mc = g_an.meshes.count;
    if (mc > VL_MAX_MESHES) mc = VL_MAX_MESHES;
    for (int i = 0; i < g_vl_scene.draw3d_count; i++) {
        int m = g_vl_scene.draws3d[i].mesh_id;
        if (m >= 0 && m < mc) mesh_cnt[m]++;
    }
    uint32_t cur_off = 0;
    for (int m = 0; m < mc; m++) { mesh_base[m] = cur_off; cur_off += mesh_cnt[m]; mesh_cnt[m] = 0; }
    for (int i = 0; i < g_vl_scene.draw3d_count; i++) {
        const VlDrawCmd3D *d = &g_vl_scene.draws3d[i];
        int m = d->mesh_id;
        if (m < 0 || m >= mc) continue;
        uint32_t pos = mesh_base[m] + mesh_cnt[m]++;
        dst[pos].model = vl_mat4_model_trs(d->pos, d->rot, d->scale);
        dst[pos].tint = d->tint;
    }

    VkCommandBuffer cb = g_an.cmd_bufs[slot];
    vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo cbi = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT
    };
    vkBeginCommandBuffer(cb, &cbi);

    VkDeviceSize zero_off = 0;
    if (g_vl_scene.draw3d_count > 0) {
        VkClearValue sh_clr = { .depthStencil = { 1.0f, 0 } };
        VkRenderPassBeginInfo srbi = {
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .renderPass = g_an.sh_rp, .framebuffer = g_an.sh_fb,
            .renderArea = { {0, 0}, {VL_SHADOW_RES, VL_SHADOW_RES} },
            .clearValueCount = 1, .pClearValues = &sh_clr
        };
        vkCmdBeginRenderPass(cb, &srbi, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport sh_vp = { 0.0f, (float)VL_SHADOW_RES, (float)VL_SHADOW_RES, -(float)VL_SHADOW_RES, 0.0f, 1.0f };
        VkRect2D sh_sc = { {0, 0}, {VL_SHADOW_RES, VL_SHADOW_RES} };
        vkCmdSetViewport(cb, 0, 1, &sh_vp);
        vkCmdSetScissor(cb, 0, 1, &sh_sc);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_an.sh_pip);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_an.pip_layout, 0, 1, &g_an.dsets[slot], 0, NULL);
        vkCmdBindVertexBuffers(cb, 0, 1, &g_an.vbuf, &zero_off);
        vkCmdBindIndexBuffer(cb, g_an.ibuf, 0, VK_INDEX_TYPE_UINT32);
        for (int m = 0; m < mc; m++) {
            if (mesh_cnt[m] == 0) continue;
            VkDeviceSize ioff = (VkDeviceSize)mesh_base[m] * sizeof(VlGpuInst);
            vkCmdBindVertexBuffers(cb, 1, 1, &g_an.inst[slot], &ioff);
            vkCmdDrawIndexed(cb, g_an.meshes.ranges[m].index_count, mesh_cnt[m],
                             g_an.meshes.ranges[m].index_offset, 0, 0);
        }
        vkCmdEndRenderPass(cb);
    }

    float cr = g_vl_scene.clear_color.x, cg = g_vl_scene.clear_color.y, cb_c = g_vl_scene.clear_color.z;
    if (g_an.sc_is_srgb) {
        cr = powf(fmaxf(cr, 0.0f), 2.2f);
        cg = powf(fmaxf(cg, 0.0f), 2.2f);
        cb_c = powf(fmaxf(cb_c, 0.0f), 2.2f);
    }
    VkClearValue m_clrs[2] = {
        { .color = { .float32 = { cr, cg, cb_c, 1.0f } } },
        { .depthStencil = { 1.0f, 0 } }
    };
    VkRenderPassBeginInfo mrbi = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = g_an.main_rp, .framebuffer = g_an.sc_fbs[img_idx],
        .renderArea = { {0, 0}, g_an.sc_extent },
        .clearValueCount = 2, .pClearValues = m_clrs
    };
    vkCmdBeginRenderPass(cb, &mrbi, VK_SUBPASS_CONTENTS_INLINE);
    if (g_vl_scene.draw3d_count > 0) {
        VkViewport m_vp = { 0.0f, (float)g_an.sc_extent.height, (float)g_an.sc_extent.width, -(float)g_an.sc_extent.height, 0.0f, 1.0f };
        VkRect2D m_sc = { {0, 0}, g_an.sc_extent };
        vkCmdSetViewport(cb, 0, 1, &m_vp);
        vkCmdSetScissor(cb, 0, 1, &m_sc);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_an.pbr_pip);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_an.pip_layout, 0, 1, &g_an.dsets[slot], 0, NULL);
        vkCmdBindVertexBuffers(cb, 0, 1, &g_an.vbuf, &zero_off);
        vkCmdBindIndexBuffer(cb, g_an.ibuf, 0, VK_INDEX_TYPE_UINT32);
        for (int m = 0; m < mc; m++) {
            if (mesh_cnt[m] == 0) continue;
            VkDeviceSize ioff = (VkDeviceSize)mesh_base[m] * sizeof(VlGpuInst);
            vkCmdBindVertexBuffers(cb, 1, 1, &g_an.inst[slot], &ioff);
            vkCmdDrawIndexed(cb, g_an.meshes.ranges[m].index_count, mesh_cnt[m],
                             g_an.meshes.ranges[m].index_offset, 0, 0);
        }
    }
    vkCmdEndRenderPass(cb);
    vkEndCommandBuffer(cb);

    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = 1, .pWaitSemaphores = &g_an.img_avail[slot],
        .pWaitDstStageMask = &wait_stage,
        .commandBufferCount = 1, .pCommandBuffers = &cb,
        .signalSemaphoreCount = 1, .pSignalSemaphores = &g_an.ren_done[slot]
    };
    vkQueueSubmit(g_an.queue, 1, &si, g_an.fences[slot]);

    VkPresentInfoKHR pi = {
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1, .pWaitSemaphores = &g_an.ren_done[slot],
        .swapchainCount = 1, .pSwapchains = &g_an.swapchain, .pImageIndices = &img_idx
    };
    VkResult pr = vkQueuePresentKHR(g_an.queue, &pi);
    if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR) {
        vkDeviceWaitIdle(g_an.device);
        vl_vk_destroy_swapchain_objs();
        vl_vk_create_swapchain_objs();
    }
    g_an.cur_slot++;
}

/* ---------------- Paint List Serialization ---------------- */
static inline uint32_t vl_pack_argb(vl_vec4 c) {
    uint32_t a = (uint32_t)(vl_clamp(c.w, 0.0f, 1.0f) * 255.0f + 0.5f);
    uint32_t r = (uint32_t)(vl_clamp(c.x, 0.0f, 1.0f) * 255.0f + 0.5f);
    uint32_t g = (uint32_t)(vl_clamp(c.y, 0.0f, 1.0f) * 255.0f + 0.5f);
    uint32_t b = (uint32_t)(vl_clamp(c.z, 0.0f, 1.0f) * 255.0f + 0.5f);
    return (a << 24) | (r << 16) | (g << 8) | b;
}

static void vl_serialize_paint_list(void) {
    if (!g_an.paint_buf || g_an.paint_cap < 16) return;
    uint8_t *p = g_an.paint_buf;
    size_t off = 8;
    int emitted = 0;

    for (int i = 0; i < g_an.paint.count; i++) {
        const VlUiPaintCmd *c = &g_an.paint.cmds[i];
        int32_t tlen = (c->kind == VL_PAINT_TEXT) ? (int32_t)strlen(c->text.s) : 0;
        if (tlen < 0) tlen = 0;
        if (tlen > 255) tlen = 255;
        int32_t padded = (tlen + 3) & ~3;
        size_t need = 44u + (size_t)padded;
        if (off + need > g_an.paint_cap) break;

        int32_t kind = (int32_t)c->kind;
        uint32_t argb = vl_pack_argb(c->color);
        uint32_t bargb = c->has_border ? vl_pack_argb(c->border_color) : 0u;
        int32_t flags = (c->bold ? 1 : 0) | (c->align_center ? 2 : 0) | (c->has_border ? 4 : 0);

        memcpy(p + off + 0, &kind, 4);
        memcpy(p + off + 4, &c->x, 4);
        memcpy(p + off + 8, &c->y, 4);
        memcpy(p + off + 12, &c->w, 4);
        memcpy(p + off + 16, &c->h, 4);
        memcpy(p + off + 20, &c->r, 4);
        memcpy(p + off + 24, &argb, 4);
        memcpy(p + off + 28, &bargb, 4);
        memcpy(p + off + 32, &c->font_size, 4);
        memcpy(p + off + 36, &flags, 4);
        off += 40;
        memcpy(p + off, &tlen, 4);
        off += 4;
        if (tlen > 0) memcpy(p + off, c->text.s, (size_t)tlen);
        for (int z = tlen; z < padded; z++) p[off + z] = 0;
        off += (size_t)padded;
        emitted++;
    }

    int32_t foc = vl_ui_find_focused_input(&g_an.ui) ? 1 : 0;
    memcpy(p + 0, &emitted, 4);
    memcpy(p + 4, &foc, 4);
}

/* ---------------- JNI Exports ---------------- */
JNIEXPORT void JNICALL Java_com_velo_runtime_VeloUniversalActivity_nativeInit(
    JNIEnv *env, jobject thiz, jobject paint_buf) {
    (*env)->GetJavaVM(env, &g_an.jvm);
    if (g_an.activity) (*env)->DeleteGlobalRef(env, g_an.activity);
    g_an.activity = (*env)->NewGlobalRef(env, thiz);

    jclass cls = (*env)->GetObjectClass(env, thiz);
    g_an.mid_audio_beep = (*env)->GetMethodID(env, cls, "onAudioBeep", "(FF)V");
    g_an.mid_haptic     = (*env)->GetMethodID(env, cls, "onHaptic", "(I)V");
    g_an.mid_store_get  = (*env)->GetMethodID(env, cls, "storeGet", "(Ljava/lang/String;)Ljava/lang/String;");
    g_an.mid_store_set  = (*env)->GetMethodID(env, cls, "storeSet", "(Ljava/lang/String;Ljava/lang/String;)V");
    g_an.mid_http_get   = (*env)->GetMethodID(env, cls, "httpGet", "(ILjava/lang/String;)V");
    (*env)->DeleteLocalRef(env, cls);

    g_an.paint_buf = (uint8_t *)(*env)->GetDirectBufferAddress(env, paint_buf);
    g_an.paint_cap = (size_t)(*env)->GetDirectBufferCapacity(env, paint_buf);

    if (!g_an.inited) {
        pthread_mutex_init(&g_an.http_mtx, NULL);
        g_an.http_next_id = 1;
        g_vl_hooks.audio_beep = vl_an_audio_beep;
        g_vl_hooks.audio_sfx = vl_an_audio_sfx;
        g_vl_hooks.haptic_tap = vl_an_haptic;
        g_vl_hooks.store_set_str = vl_an_store_set_str;
        g_vl_hooks.store_get_str = vl_an_store_get_str;
        g_vl_hooks.store_set_int = vl_an_store_set_int;
        g_vl_hooks.store_get_int = vl_an_store_get_int;
        g_vl_hooks.http_get = vl_an_http_get;
        g_vl_hooks.log_info = vl_an_log;

        vl_build_mesh_bank(&g_an.meshes, VL_MESH_SPECS, VL_MESH_COUNT);
        g_vl_scene.screen_w = 800.0f;
        g_vl_scene.screen_h = 1280.0f;
        g_vl_scene.cam_fov = 45.0f;
        g_vl_scene.cam_near = 0.1f;
        g_vl_scene.cam_far = 120.0f;
        g_vl_scene.cam_pos = (vl_vec3){0.0f, 3.0f, 7.0f};
        g_vl_scene.cam_target = (vl_vec3){0.0f, 0.0f, 0.0f};
        g_vl_scene.sun_pos = (vl_vec3){6.0f, 12.0f, 8.0f};
        g_vl_scene.sun_target = (vl_vec3){0.0f, 0.0f, 0.0f};
        g_vl_scene.sun_color = vl_rgba(1.8f, 1.75f, 1.65f, 1.0f);
        g_vl_scene.sun_ortho = 16.0f;
        g_vl_scene.fill_dir = (vl_vec3){-5.0f, 4.0f, -6.0f};
        g_vl_scene.fill_color = vl_rgba(0.35f, 0.45f, 0.65f, 1.0f);
        g_vl_scene.ambient_color = vl_rgba(0.24f, 0.28f, 0.36f, 1.0f);
        g_vl_scene.clear_color = vl_rgba(0.04f, 0.07f, 0.13f, 1.0f);

        vl_app_init();
        g_an.last_ns = vl_now_ns();
        g_an.inited = true;
    }
}

JNIEXPORT void JNICALL Java_com_velo_runtime_VeloUniversalActivity_nativeSurfaceCreated(
    JNIEnv *env, jobject thiz, jobject surface) {
    (void)thiz;
    ANativeWindow *w = ANativeWindow_fromSurface(env, surface);
    if (!w) return;
    if (g_an.vk_ready) vl_vk_destroy();
    if (!vl_vk_init(w)) {
        VL_LOGE("Vulkan initialization failed");
    }
}

JNIEXPORT void JNICALL Java_com_velo_runtime_VeloUniversalActivity_nativeSurfaceDestroyed(
    JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    vl_vk_destroy();
}

JNIEXPORT void JNICALL Java_com_velo_runtime_VeloUniversalActivity_nativeFrame(
    JNIEnv *env, jobject thiz, jfloat ui_w, jfloat ui_h) {
    (void)env; (void)thiz;
    if (!g_an.inited) return;

    uint64_t now = vl_now_ns();
    float dt = (float)(now - g_an.last_ns) * 1e-9f;
    g_an.last_ns = now;
    if (dt < 1.0f / 240.0f) dt = 1.0f / 240.0f;
    if (dt > 0.05f) dt = 0.05f;

    /* Deliver pending async HTTP completions on main thread */
    VlHttpDoneItem items[8];
    int n_items = 0;
    pthread_mutex_lock(&g_an.http_mtx);
    n_items = g_an.http_q_cnt;
    for (int i = 0; i < n_items; i++) items[i] = g_an.http_q[i];
    g_an.http_q_cnt = 0;
    pthread_mutex_unlock(&g_an.http_mtx);
    for (int i = 0; i < n_items; i++) {
        vl_app_on_http(items[i].req_id, items[i].status, items[i].body);
    }

    float vw = ui_w > 1.0f ? (float)ui_w : 800.0f;
    float vh = ui_h > 1.0f ? (float)ui_h : 1200.0f;
    g_vl_scene.screen_w = vw;
    g_vl_scene.screen_h = vh;
    g_an.ui.viewport_w = vw;
    g_an.ui.viewport_h = vh;

    vl_scene_begin_frame();
    vl_app_update(dt);
    vl_app_draw3d();
    vl_app_build_ui(&g_an.ui);
    vl_ui_layout(&g_an.ui);
    vl_ui_emit_paint(&g_an.ui, &g_an.paint, vl_app_draw_canvas);
    vl_serialize_paint_list();

    vl_vk_render_frame();
}

JNIEXPORT void JNICALL Java_com_velo_runtime_VeloUniversalActivity_nativePointerDown(
    JNIEnv *env, jobject thiz, jfloat x, jfloat y) {
    (void)env; (void)thiz;
    if (!vl_ui_pointer_down(&g_an.ui, (float)x, (float)y, vl_app_dispatch_action)) {
        vl_app_on_tap((float)x, (float)y);
    }
}

JNIEXPORT void JNICALL Java_com_velo_runtime_VeloUniversalActivity_nativePointerMove(
    JNIEnv *env, jobject thiz, jfloat x, jfloat y, jfloat dx, jfloat dy) {
    (void)env; (void)thiz;
    if (!vl_ui_pointer_move(&g_an.ui, (float)x, (float)y)) {
        g_an.ui.scroll_y -= (float)dy;
        vl_app_on_drag((float)x, (float)y, (float)dx, (float)dy);
    }
}

JNIEXPORT void JNICALL Java_com_velo_runtime_VeloUniversalActivity_nativePointerUp(
    JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    vl_ui_pointer_up(&g_an.ui);
}

JNIEXPORT void JNICALL Java_com_velo_runtime_VeloUniversalActivity_nativeTextChar(
    JNIEnv *env, jobject thiz, jint ch) {
    (void)env; (void)thiz;
    vl_ui_handle_text_char(&g_an.ui, (int)ch);
}

JNIEXPORT void JNICALL Java_com_velo_runtime_VeloUniversalActivity_nativeKey(
    JNIEnv *env, jobject thiz, jint key, jboolean down) {
    (void)env; (void)thiz;
    vl_app_on_key((int)key, down != JNI_FALSE);
}

JNIEXPORT void JNICALL Java_com_velo_runtime_VeloUniversalActivity_nativeOnHttp(
    JNIEnv *env, jobject thiz, jint req_id, jint status, jstring body) {
    (void)thiz;
    const char *bstr = body ? (*env)->GetStringUTFChars(env, body, NULL) : "";
    pthread_mutex_lock(&g_an.http_mtx);
    if (g_an.http_q_cnt < 8) {
        VlHttpDoneItem *it = &g_an.http_q[g_an.http_q_cnt++];
        it->req_id = (int)req_id;
        it->status = (int)status;
        it->body = vl_str_from(bstr ? bstr : "");
    }
    pthread_mutex_unlock(&g_an.http_mtx);
    if (body && bstr) (*env)->ReleaseStringUTFChars(env, body, bstr);
}
