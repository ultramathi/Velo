/*
 * velo_vulkan.c — Velo Native Vulkan 1.1 TBDR Renderer, JNI Bridge & /proc Telemetry (Android)
 * Compiles with zero Gradle/Kotlin/AndroidX/Node/Rust directly via NDK clang (`libvelo.so`).
 */
#define _POSIX_C_SOURCE 200809L
#define VK_USE_PLATFORM_ANDROID_KHR
#define STB_IMAGE_IMPLEMENTATION

#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <jni.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#include "stb_image.h"
#include "cJSON.h"
#include "velo_app_gen.h"
#include "velo_shaders_spv.h"
#include "velo_glb.h"
#include "velo_sim.h"
#include "velo_lifecycle.h"
#include "mustang_sim.h"

#define VELO_VK_INFLIGHT 3
#define VELO_NOTEX_INST_CAP 4096u
#define VELO_MAX_TEXTURES 48
#define VELO_MAX_MAT_SETS 32
#define VELO_MAX_TEL_SAMPLES 512
#define VELO_MAX_MEM_BLOCKS 16
#define VELO_MEM_BLOCK_BYTES (8u * 1024u * 1024u)

typedef struct {
    VkDeviceMemory mem;
    uint32_t mem_type;
    VkDeviceSize size;
    VkDeviceSize used;
} VeloVkMemBlock;

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "TIMBER_BENCH", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "TIMBER_BENCH", __VA_ARGS__)

typedef struct {
    double t;
    float ram_mb;
    float cpu_pct;
    int32_t thermal;
    float battery_pct;
} VeloAndTelSample;

typedef struct {
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    uint32_t mip_levels;
} VeloVkTex;

typedef struct {
    int bc, nm;
    VkDescriptorSet set;
} VeloMatSetEntry;

typedef struct {
    VkInstance instance;
    VkPhysicalDevice phys;
    VkPhysicalDeviceMemoryProperties mem_props;
    uint32_t gfx_q_idx;
    VkDevice device;
    VkQueue queue;
    VkCommandPool cmd_pool;
    VkCommandPool up_pool;

    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkFormat sc_format;
    VkFormat depth_format;
    VkExtent2D sc_extent;
    uint32_t sc_img_count;
    VkImage sc_images[8];
    VkImageView sc_views[8];
    VkFramebuffer sc_fbs[8];

    VkImage depth_img;
    VkDeviceMemory depth_mem;
    VkImageView depth_view;

    VkImage shadow_img[VELO_VK_INFLIGHT];
    VkImageView shadow_view[VELO_VK_INFLIGHT];
    VkFramebuffer shadow_fb[VELO_VK_INFLIGHT];
    VkRenderPass shadow_rp;
    VkRenderPass main_rp;
    uint32_t shadow_size;

    VkDescriptorSetLayout global_dsl;
    VkDescriptorSetLayout mat_dsl;
    VkDescriptorPool desc_pool;
    VkPipelineLayout shadow_pl;
    VkPipelineLayout pbr_pl;
    VkPipelineLayout notex_pl;
    VkPipeline shadow_pip;
    VkPipeline pbr_pip;
    VkPipeline pbr_notex_pip;

    VkSampler tex_samp;
    VkSampler shadow_samp;

    VkBuffer pos_buf;
    VkBuffer norm_oct_buf;
    VkBuffer attr_buf;
    VkBuffer ibuf16;
    VkBuffer ibuf32;
    VkBuffer sh_pos_buf;
    VkBuffer sh_ibuf16;

    VkBuffer inst_buf;
    VkDeviceMemory inst_mem;
    uint8_t *inst_mapped;

    VkBuffer notex_inst_buf;
    VkDeviceMemory notex_inst_mem;
    uint8_t *notex_inst_mapped;

    VkBuffer sh_inst_buf;
    VkDeviceMemory sh_inst_mem;
    uint8_t *sh_inst_mapped;

    VkBuffer ubo_buf;
    VkDeviceMemory ubo_mem;
    uint8_t *ubo_mapped;
    VkDeviceSize ubo_stride;

    VkDescriptorSet global_sets[VELO_VK_INFLIGHT];
    VkCommandBuffer cmds[VELO_VK_INFLIGHT];
    VkSemaphore img_avail_sem[VELO_VK_INFLIGHT];
    VkSemaphore rend_done_sem[VELO_VK_INFLIGHT];
    VkFence in_flight_fence[VELO_VK_INFLIGHT];

    VeloVkTex textures[VELO_MAX_TEXTURES];
    int tex_count;
    VeloMatSetEntry mat_sets[VELO_MAX_MAT_SETS];
    int mat_set_count;
    VkDescriptorSet prim_mat_sets[VELO_MAX_PRIMS_TOTAL];

    VeloVkMemBlock mem_blocks[VELO_MAX_MEM_BLOCKS];
    int mem_block_count;

    VkCommandBuffer stg_cmd;
    VkBuffer stg_buflist[VELO_MAX_TEXTURES];
    VkDeviceMemory stg_memlist[VELO_MAX_TEXTURES];
    int stg_count;

    float clear_rgba[4];

    uint32_t frame_idx;
    bool sc_is_srgb;
} VeloVkCtx;

// ---------------- Shared Control State ----------------
static AAssetManager *g_asset_mgr = NULL;
static VeloVkCtx g_vk;
static VeloSceneAssets g_assets;
static VeloSim g_sim;
static MustangSim g_msim;
static bool g_is_mustang = false;

static pthread_t g_render_thread;
static pthread_t g_tel_thread;
static bool g_thread_started = false;
static bool g_tel_thread_started = false;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_tel_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;
static VeloLifecycle g_lc;
static _Atomic int g_lc_dirty = 1;
static _Atomic int g_lc_ready = 0;

static _Atomic int32_t g_env_thermal = 0;
static _Atomic float g_env_battery = -1.0f;

// ---------------- Telemetry ----------------
static uint64_t g_cpu_prev_ticks = 0;
static double g_cpu_prev_t = 0.0;
static float g_cpu_last_pct = 0.0f;
static bool g_cpu_has_prev = false;

static VeloAndTelSample g_tel_samples[VELO_MAX_TEL_SAMPLES];
static int g_tel_count = 0;
static uint64_t g_tel_total = 0;
static int32_t g_tel_start_th = 0, g_tel_peak_th = 0;
static float g_tel_peak_ram = 0.0f, g_tel_peak_cpu = 0.0f;
static double g_tel_sum_ram = 0.0, g_tel_sum_cpu = 0.0;
static float g_tel_bat_start = -1.0f, g_tel_bat_end = -1.0f;
static double g_tel_start_t = 0.0;
static _Atomic float g_cur_ram = 0.0f;
static _Atomic int32_t g_cur_therm = 0;

static inline double velo_now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static float read_ram_mb(void) {
    FILE *f = fopen("/proc/self/status", "r");
    if (!f) return 0.0f;
    char line[256];
    float mb = 0.0f;
    while (fgets(line, sizeof(line), f)) {
        unsigned long kb = 0;
        if (sscanf(line, "VmRSS: %lu kB", &kb) == 1) {
            mb = (float)kb / 1024.0f;
            break;
        }
    }
    fclose(f);
    return mb;
}

static float read_cpu_pct(void) {
    FILE *f = fopen("/proc/self/stat", "r");
    if (!f) return g_cpu_last_pct;
    char buf[1024];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (n == 0) return g_cpu_last_pct;
    buf[n] = '\0';
    char *rp = strrchr(buf, ')');
    if (!rp) return g_cpu_last_pct;
    unsigned long utime = 0, stime = 0;
    long fields[13] = {0};
    char st_c = 0;
    if (sscanf(rp + 2, "%c %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %lu %lu",
               &st_c, &fields[0], &fields[1], &fields[2], &fields[3], &fields[4],
               &fields[5], &fields[6], &fields[7], &fields[8], &fields[9], &fields[10],
               &utime, &stime) < 14) {
        return g_cpu_last_pct;
    }
    uint64_t ticks = (uint64_t)utime + (uint64_t)stime;
    double now = velo_now_sec();
    long hz = sysconf(_SC_CLK_TCK);
    if (hz <= 0) hz = 100;
    if (!g_cpu_has_prev) {
        g_cpu_prev_ticks = ticks;
        g_cpu_prev_t = now;
        g_cpu_has_prev = true;
        return 0.0f;
    }
    double dt = now - g_cpu_prev_t;
    if (dt >= 0.4) {
        uint64_t dticks = ticks >= g_cpu_prev_ticks ? (ticks - g_cpu_prev_ticks) : 0;
        double pct = ((double)dticks / (double)hz) / dt * 100.0;
        g_cpu_last_pct = (float)pct;
        g_cpu_prev_ticks = ticks;
        g_cpu_prev_t = now;
    }
    return g_cpu_last_pct;
}

static void tel_reset(void) {
    pthread_mutex_lock(&g_tel_lock);
    g_tel_count = 0;
    g_tel_total = 0;
    g_tel_start_th = atomic_load_explicit(&g_env_thermal, memory_order_relaxed);
    g_tel_peak_th = g_tel_start_th;
    float ram = read_ram_mb();
    g_tel_peak_ram = ram;
    atomic_store_explicit(&g_cur_ram, ram, memory_order_relaxed);
    g_tel_sum_ram = 0.0;
    g_tel_peak_cpu = 0.0f;
    g_tel_sum_cpu = 0.0;
    g_tel_bat_start = atomic_load_explicit(&g_env_battery, memory_order_relaxed);
    g_tel_bat_end = g_tel_bat_start;
    g_tel_start_t = velo_now_sec();
    g_cpu_has_prev = false;
    pthread_mutex_unlock(&g_tel_lock);
}

static void tel_sample(double elapsed) {
    float ram = read_ram_mb();
    float cpu = read_cpu_pct();
    int32_t th = atomic_load_explicit(&g_env_thermal, memory_order_relaxed);
    float bat = atomic_load_explicit(&g_env_battery, memory_order_relaxed);
    atomic_store_explicit(&g_cur_ram, ram, memory_order_relaxed);
    atomic_store_explicit(&g_cur_therm, th, memory_order_relaxed);
    pthread_mutex_lock(&g_tel_lock);
    if (th > g_tel_peak_th) g_tel_peak_th = th;
    if (ram > g_tel_peak_ram) g_tel_peak_ram = ram;
    if (cpu > g_tel_peak_cpu) g_tel_peak_cpu = cpu;
    g_tel_sum_ram += (double)ram;
    g_tel_sum_cpu += (double)cpu;
    g_tel_total++;
    g_tel_bat_end = bat;
    if (g_tel_count < VELO_MAX_TEL_SAMPLES) {
        g_tel_samples[g_tel_count++] = (VeloAndTelSample){
            .t = elapsed, .ram_mb = ram, .cpu_pct = cpu, .thermal = th, .battery_pct = bat
        };
    }
    pthread_mutex_unlock(&g_tel_lock);
}

static void *tel_thread_fn(void *arg) {
    (void)arg;
    struct timespec ts = { .tv_sec = 0, .tv_nsec = 500000000L };
    for (;;) {
        nanosleep(&ts, NULL);
        tel_sample(velo_now_sec() - g_tel_start_t);
    }
    return NULL;
}

// ---------------- Vulkan Memory & Barrier Helpers ----------------
static uint32_t find_mem_type(uint32_t type_bits, VkMemoryPropertyFlags req, VkMemoryPropertyFlags opt) {
    for (uint32_t i = 0; i < g_vk.mem_props.memoryTypeCount; i++) {
        if ((type_bits & (1u << i)) && ((g_vk.mem_props.memoryTypes[i].propertyFlags & (req | opt)) == (req | opt))) {
            return i;
        }
    }
    for (uint32_t i = 0; i < g_vk.mem_props.memoryTypeCount; i++) {
        if ((type_bits & (1u << i)) && ((g_vk.mem_props.memoryTypes[i].propertyFlags & req) == req)) {
            return i;
        }
    }
    return UINT32_MAX;
}

static void create_buffer_opt(VkDeviceSize size, VkBufferUsageFlags usage,
                              VkMemoryPropertyFlags req_mem, VkMemoryPropertyFlags opt_mem,
                              VkBuffer *out_buf, VkDeviceMemory *out_mem) {
    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    if (vkCreateBuffer(g_vk.device, &bci, NULL, out_buf) != VK_SUCCESS) {
        LOGE("vkCreateBuffer failed"); abort();
    }
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(g_vk.device, *out_buf, &mr);
    uint32_t mt = find_mem_type(mr.memoryTypeBits, req_mem, opt_mem);
    if (mt == UINT32_MAX) mt = find_mem_type(mr.memoryTypeBits, req_mem, 0);
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = mr.size,
        .memoryTypeIndex = mt,
    };
    if (vkAllocateMemory(g_vk.device, &mai, NULL, out_mem) != VK_SUCCESS) {
        LOGE("vkAllocateMemory buffer failed"); abort();
    }
    vkBindBufferMemory(g_vk.device, *out_buf, *out_mem, 0);
}

static void create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags mem_props,
                          VkBuffer *out_buf, VkDeviceMemory *out_mem) {
    create_buffer_opt(size, usage, mem_props, 0, out_buf, out_mem);
}

static bool alloc_device_mem_pooled(VkMemoryRequirements mr, VkMemoryPropertyFlags req_mem, VkMemoryPropertyFlags opt_mem,
                                    VkDeviceMemory *out_mem, VkDeviceSize *out_off) {
    uint32_t mt = find_mem_type(mr.memoryTypeBits, req_mem, opt_mem);
    if (mt == UINT32_MAX && req_mem == 0) {
        mt = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    }
    if (mt == UINT32_MAX) return false;
    VkDeviceSize align = mr.alignment > 0 ? mr.alignment : 1;
    for (int i = 0; i < g_vk.mem_block_count; i++) {
        VeloVkMemBlock *blk = &g_vk.mem_blocks[i];
        if (blk->mem_type != mt) continue;
        VkDeviceSize off = (blk->used + align - 1) & ~(align - 1);
        if (off + mr.size <= blk->size) {
            blk->used = off + mr.size;
            *out_mem = blk->mem;
            *out_off = off;
            return true;
        }
    }
    if (g_vk.mem_block_count < VELO_MAX_MEM_BLOCKS) {
        VkDeviceSize bsz = mr.size > VELO_MEM_BLOCK_BYTES ? mr.size : VELO_MEM_BLOCK_BYTES;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        VkMemoryAllocateInfo mai = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = bsz,
            .memoryTypeIndex = mt,
        };
        if (vkAllocateMemory(g_vk.device, &mai, NULL, &mem) == VK_SUCCESS) {
            VeloVkMemBlock *blk = &g_vk.mem_blocks[g_vk.mem_block_count++];
            blk->mem = mem;
            blk->mem_type = mt;
            blk->size = bsz;
            blk->used = mr.size;
            *out_mem = mem;
            *out_off = 0;
            return true;
        }
    }
    return false;
}

static void create_buffer_pooled(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags req_mem,
                                 VkBuffer *out_buf) {
    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    if (vkCreateBuffer(g_vk.device, &bci, NULL, out_buf) != VK_SUCCESS) {
        LOGE("vkCreateBuffer pooled failed"); abort();
    }
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(g_vk.device, *out_buf, &mr);
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceSize off = 0;
    if (!alloc_device_mem_pooled(mr, req_mem, 0, &mem, &off)) {
        uint32_t mt = find_mem_type(mr.memoryTypeBits, req_mem, 0);
        VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = mt };
        if (vkAllocateMemory(g_vk.device, &mai, NULL, &mem) != VK_SUCCESS) { LOGE("vkAllocateMemory failed"); abort(); }
    }
    vkBindBufferMemory(g_vk.device, *out_buf, mem, off);
}

static void create_image_pooled(uint32_t w, uint32_t h, uint32_t mips, VkFormat fmt, VkImageUsageFlags usage,
                                VkImage *out_img) {
    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = fmt,
        .extent = { w, h, 1 },
        .mipLevels = mips,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (vkCreateImage(g_vk.device, &ici, NULL, out_img) != VK_SUCCESS) {
        LOGE("vkCreateImage pooled failed fmt=%d %ux%u", fmt, w, h); abort();
    }
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(g_vk.device, *out_img, &mr);
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceSize off = 0;
    if (!alloc_device_mem_pooled(mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &mem, &off)) {
        uint32_t mt = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
        VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = mt };
        if (vkAllocateMemory(g_vk.device, &mai, NULL, &mem) != VK_SUCCESS) { LOGE("vkAllocateMemory image failed"); abort(); }
    }
    vkBindImageMemory(g_vk.device, *out_img, mem, off);
}

static void create_image(uint32_t w, uint32_t h, uint32_t mips, VkFormat fmt, VkImageUsageFlags usage,
                         VkMemoryPropertyFlags req_mem, VkMemoryPropertyFlags opt_mem,
                         VkImage *out_img, VkDeviceMemory *out_mem) {
    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = fmt,
        .extent = { w, h, 1 },
        .mipLevels = mips,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (vkCreateImage(g_vk.device, &ici, NULL, out_img) != VK_SUCCESS) {
        LOGE("vkCreateImage failed fmt=%d %ux%u", fmt, w, h); abort();
    }
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(g_vk.device, *out_img, &mr);
    uint32_t mt = find_mem_type(mr.memoryTypeBits, req_mem, opt_mem);
    if (mt == UINT32_MAX && req_mem == 0) {
        mt = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    }
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = mr.size,
        .memoryTypeIndex = mt,
    };
    if (vkAllocateMemory(g_vk.device, &mai, NULL, out_mem) != VK_SUCCESS) {
        LOGE("vkAllocateMemory image failed"); abort();
    }
    vkBindImageMemory(g_vk.device, *out_img, *out_mem, 0);
}

static VkImageView create_image_view(VkImage img, VkFormat fmt, VkImageAspectFlags aspect, uint32_t mips) {
    VkImageViewCreateInfo ivci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = img,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = fmt,
        .subresourceRange = { .aspectMask = aspect, .baseMipLevel = 0, .levelCount = mips, .baseArrayLayer = 0, .layerCount = 1 },
    };
    VkImageView v = VK_NULL_HANDLE;
    vkCreateImageView(g_vk.device, &ivci, NULL, &v);
    return v;
}

static VkCommandBuffer begin_oneshot_cmd(void) {
    VkCommandBufferAllocateInfo ai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandPool = g_vk.up_pool,
        .commandBufferCount = 1,
    };
    VkCommandBuffer cb = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(g_vk.device, &ai, &cb);
    VkCommandBufferBeginInfo bi = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    vkBeginCommandBuffer(cb, &bi);
    return cb;
}

static void end_oneshot_cmd(VkCommandBuffer cb) {
    vkEndCommandBuffer(cb);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    vkQueueSubmit(g_vk.queue, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(g_vk.queue);
    vkFreeCommandBuffers(g_vk.device, g_vk.up_pool, 1, &cb);
}

static void cmd_img_barrier(VkCommandBuffer cb, VkImage img, VkImageLayout old_l, VkImageLayout new_l,
                            uint32_t base_mip, uint32_t mips,
                            VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage,
                            VkAccessFlags src_acc, VkAccessFlags dst_acc) {
    VkImageMemoryBarrier b = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .oldLayout = old_l,
        .newLayout = new_l,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = img,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, base_mip, mips, 0, 1 },
        .srcAccessMask = src_acc,
        .dstAccessMask = dst_acc,
    };
    vkCmdPipelineBarrier(cb, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &b);
}

// ---------------- Asset Loader Callbacks ----------------
static uint8_t *velo_and_read_asset(const char *filename, size_t *out_size, void *user) {
    (void)user;
    if (!g_asset_mgr) return NULL;
    char path[256];
    snprintf(path, sizeof(path), "%s/%s", VELO_ASSETS_DIR, filename);
    AAsset *a = AAssetManager_open(g_asset_mgr, path, AASSET_MODE_BUFFER);
    if (!a) a = AAssetManager_open(g_asset_mgr, filename, AASSET_MODE_BUFFER);
    if (!a) return NULL;
    off_t len = AAsset_getLength(a);
    *out_size = (size_t)len;
    uint8_t *buf = (uint8_t *)malloc((size_t)len);
    AAsset_read(a, buf, (size_t)len);
    AAsset_close(a);
    return buf;
}

static void stage_upload_pixels_mips(const uint8_t *pixels, uint32_t w, uint32_t h, uint32_t bpp,
                                     VkFormat fmt, uint32_t mips, VkImage dst_img, bool gen_mips) {
    VkDeviceSize bytes = (VkDeviceSize)w * (VkDeviceSize)h * (VkDeviceSize)bpp;
    VkBuffer sb = VK_NULL_HANDLE;
    VkDeviceMemory sm = VK_NULL_HANDLE;
    create_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &sb, &sm);
    void *ptr = NULL;
    vkMapMemory(g_vk.device, sm, 0, bytes, 0, &ptr);
    memcpy(ptr, pixels, (size_t)bytes);
    vkUnmapMemory(g_vk.device, sm);

    g_vk.stg_buflist[g_vk.stg_count] = sb;
    g_vk.stg_memlist[g_vk.stg_count] = sm;
    g_vk.stg_count++;

    if (!g_vk.stg_cmd) g_vk.stg_cmd = begin_oneshot_cmd();
    VkCommandBuffer cb = g_vk.stg_cmd;

    cmd_img_barrier(cb, dst_img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    0, mips, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    0, VK_ACCESS_TRANSFER_WRITE_BIT);

    VkBufferImageCopy region = {
        .bufferOffset = 0,
        .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .imageExtent = { w, h, 1 },
    };
    vkCmdCopyBufferToImage(cb, sb, dst_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    if (gen_mips && mips > 1) {
        int32_t mw = (int32_t)w, mh = (int32_t)h;
        for (uint32_t i = 1; i < mips; i++) {
            cmd_img_barrier(cb, dst_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                            i - 1, 1, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
            VkImageBlit blit = {
                .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 0, 1 },
                .srcOffsets = { {0, 0, 0}, {mw, mh, 1} },
                .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, i, 0, 1 },
                .dstOffsets = { {0, 0, 0}, {mw > 1 ? mw / 2 : 1, mh > 1 ? mh / 2 : 1, 1} },
            };
            vkCmdBlitImage(cb, dst_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           dst_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
            cmd_img_barrier(cb, dst_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                            i - 1, 1, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                            VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT);
            if (mw > 1) mw /= 2;
            if (mh > 1) mh /= 2;
        }
        cmd_img_barrier(cb, dst_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        mips - 1, 1, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
    } else {
        cmd_img_barrier(cb, dst_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        0, mips, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
    }
    (void)fmt;
}

static bool fmt_supports_linear_blit(VkFormat fmt) {
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, fmt, &fp);
    return (fp.optimalTilingFeatures & (VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
        == (VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
}

static int velo_and_create_solid(uint8_t r, uint8_t g, uint8_t b, uint8_t a, bool srgb, void *user) {
    (void)user;
    if (g_vk.tex_count >= VELO_MAX_TEXTURES) return -1;
    VkFormat fmt = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    VeloVkTex *t = &g_vk.textures[g_vk.tex_count];
    t->mip_levels = 1;
    t->memory = VK_NULL_HANDLE;
    create_image_pooled(1, 1, 1, fmt, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, &t->image);
    uint8_t px[4] = { r, g, b, a };
    stage_upload_pixels_mips(px, 1, 1, 4, fmt, 1, t->image, false);
    t->view = create_image_view(t->image, fmt, VK_IMAGE_ASPECT_COLOR_BIT, 1);
    return g_vk.tex_count++;
}

static int velo_and_create_tex(const uint8_t *png_bytes, size_t len, bool srgb, void *user) {
    (void)user;
    if (g_vk.tex_count >= VELO_MAX_TEXTURES) return -1;
    int w = 0, h = 0, ch = 0;
    stbi_uc *rgba = stbi_load_from_memory(png_bytes, (int)len, &w, &h, &ch, 4);
    if (!rgba || w <= 0 || h <= 0) return -1;

    VkFormat fmt = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    bool can_blit = fmt_supports_linear_blit(fmt);
    uint32_t mips = 1;
    if (can_blit) {
        uint32_t m = (uint32_t)(w > h ? w : h);
        while (m > 1) { m >>= 1; mips++; }
    }
    VeloVkTex *t = &g_vk.textures[g_vk.tex_count];
    t->mip_levels = mips;
    t->memory = VK_NULL_HANDLE;
    create_image_pooled((uint32_t)w, (uint32_t)h, mips, fmt,
                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                        &t->image);
    stage_upload_pixels_mips(rgba, (uint32_t)w, (uint32_t)h, 4, fmt, mips, t->image, can_blit);
    stbi_image_free(rgba);
    t->view = create_image_view(t->image, fmt, VK_IMAGE_ASPECT_COLOR_BIT, mips);
    return g_vk.tex_count++;
}

static int velo_and_create_packed_bcmr(const uint8_t *bc_png, size_t bc_len,
                                       const uint8_t *mr_png, size_t mr_len, void *user) {
    (void)user;
    if (g_vk.tex_count >= VELO_MAX_TEXTURES || !bc_png || bc_len == 0) return -1;
    int w = 0, h = 0, ch = 0;
    stbi_uc *bc = stbi_load_from_memory(bc_png, (int)bc_len, &w, &h, &ch, 4);
    if (!bc || w <= 0 || h <= 0) { if (bc) stbi_image_free(bc); return -1; }

    if (mr_png && mr_len > 0) {
        int mw = 0, mh = 0, mch = 0;
        stbi_uc *mr = stbi_load_from_memory(mr_png, (int)mr_len, &mw, &mh, &mch, 4);
        if (mr && mw > 0 && mh > 0) {
            if (mw == w && mh == h) {
                size_t npx = (size_t)w * (size_t)h;
                for (size_t i = 0; i < npx; i++) {
                    bc[i * 4 + 3] = mr[i * 4 + 1]; // glTF roughness = Green channel -> linear Alpha
                }
            } else {
                for (int y = 0; y < h; y++) {
                    int sy = (y * mh) / h;
                    for (int x = 0; x < w; x++) {
                        int sx = (x * mw) / w;
                        bc[((size_t)y * (size_t)w + (size_t)x) * 4 + 3] =
                            mr[((size_t)sy * (size_t)mw + (size_t)sx) * 4 + 1];
                    }
                }
            }
            stbi_image_free(mr);
        }
    }

    VkFormat fmt = VK_FORMAT_R8G8B8A8_SRGB;
    bool can_blit = fmt_supports_linear_blit(fmt);
    uint32_t mips = 1;
    if (can_blit) {
        uint32_t m = (uint32_t)(w > h ? w : h);
        while (m > 1) { m >>= 1; mips++; }
    }
    VeloVkTex *t = &g_vk.textures[g_vk.tex_count];
    t->mip_levels = mips;
    t->memory = VK_NULL_HANDLE;
    create_image_pooled((uint32_t)w, (uint32_t)h, mips, fmt,
                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                        &t->image);
    stage_upload_pixels_mips(bc, (uint32_t)w, (uint32_t)h, 4, fmt, mips, t->image, can_blit);
    stbi_image_free(bc);
    t->view = create_image_view(t->image, fmt, VK_IMAGE_ASPECT_COLOR_BIT, mips);
    return g_vk.tex_count++;
}

static int velo_and_create_norm_rg8(const uint8_t *nm_png, size_t nm_len, void *user) {
    (void)user;
    if (g_vk.tex_count >= VELO_MAX_TEXTURES || !nm_png || nm_len == 0) return -1;
    int w = 0, h = 0, ch = 0;
    stbi_uc *rgba = stbi_load_from_memory(nm_png, (int)nm_len, &w, &h, &ch, 4);
    if (!rgba || w <= 0 || h <= 0) { if (rgba) stbi_image_free(rgba); return -1; }

    bool use_rg8 = fmt_supports_linear_blit(VK_FORMAT_R8G8_UNORM);
    VkFormat fmt = use_rg8 ? VK_FORMAT_R8G8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
    bool can_blit = fmt_supports_linear_blit(fmt);
    uint32_t mips = 1;
    if (can_blit) {
        uint32_t m = (uint32_t)(w > h ? w : h);
        while (m > 1) { m >>= 1; mips++; }
    }
    VeloVkTex *t = &g_vk.textures[g_vk.tex_count];
    t->mip_levels = mips;
    t->memory = VK_NULL_HANDLE;
    create_image_pooled((uint32_t)w, (uint32_t)h, mips, fmt,
                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                        &t->image);

    if (use_rg8) {
        size_t npx = (size_t)w * (size_t)h;
        uint8_t *rg = (uint8_t *)malloc(npx * 2);
        for (size_t i = 0; i < npx; i++) {
            rg[i * 2 + 0] = rgba[i * 4 + 0];
            rg[i * 2 + 1] = rgba[i * 4 + 1];
        }
        stage_upload_pixels_mips(rg, (uint32_t)w, (uint32_t)h, 2, fmt, mips, t->image, can_blit);
        free(rg);
    } else {
        stage_upload_pixels_mips(rgba, (uint32_t)w, (uint32_t)h, 4, fmt, mips, t->image, can_blit);
    }
    stbi_image_free(rgba);
    t->view = create_image_view(t->image, fmt, VK_IMAGE_ASPECT_COLOR_BIT, mips);
    return g_vk.tex_count++;
}

// ---------------- Vulkan Core & Pipeline Setup ----------------
static VkShaderModule make_shader_mod(const uint32_t *words, size_t size_bytes) {
    VkShaderModuleCreateInfo smci = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = size_bytes,
        .pCode = words,
    };
    VkShaderModule sm = VK_NULL_HANDLE;
    if (vkCreateShaderModule(g_vk.device, &smci, NULL, &sm) != VK_SUCCESS) {
        LOGE("vkCreateShaderModule failed"); abort();
    }
    return sm;
}

static VkFormat choose_depth_format(void) {
    const VkFormat cands[3] = { VK_FORMAT_D16_UNORM, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT };
    for (int i = 0; i < 3; i++) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(g_vk.phys, cands[i], &fp);
        if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) return cands[i];
    }
    return VK_FORMAT_D16_UNORM;
}

static void init_vulkan_core(ANativeWindow *win) {
    VkApplicationInfo ai = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = VELO_APP_NAME,
        .applicationVersion = VK_MAKE_VERSION(1, 0, 0),
        .pEngineName = "Velo",
        .engineVersion = VK_MAKE_VERSION(1, 0, 0),
        .apiVersion = VK_API_VERSION_1_1,
    };
    const char *inst_exts[2] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME };
    VkInstanceCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &ai,
        .enabledExtensionCount = 2,
        .ppEnabledExtensionNames = inst_exts,
    };
    if (vkCreateInstance(&ici, NULL, &g_vk.instance) != VK_SUCCESS) {
        LOGE("vkCreateInstance failed"); abort();
    }

    VkAndroidSurfaceCreateInfoKHR sci = {
        .sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
        .window = win,
    };
    if (vkCreateAndroidSurfaceKHR(g_vk.instance, &sci, NULL, &g_vk.surface) != VK_SUCCESS) {
        LOGE("vkCreateAndroidSurfaceKHR failed"); abort();
    }

    uint32_t gpu_cnt = 0;
    vkEnumeratePhysicalDevices(g_vk.instance, &gpu_cnt, NULL);
    VkPhysicalDevice gpus[8];
    if (gpu_cnt > 8) gpu_cnt = 8;
    vkEnumeratePhysicalDevices(g_vk.instance, &gpu_cnt, gpus);
    g_vk.phys = gpus[0];

    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(g_vk.phys, &props);
    LOGI("Velo Vulkan GPU: %s (API %u.%u)", props.deviceName, VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion));
    vkGetPhysicalDeviceMemoryProperties(g_vk.phys, &g_vk.mem_props);

    uint32_t qf_cnt = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk.phys, &qf_cnt, NULL);
    VkQueueFamilyProperties qfs[16];
    if (qf_cnt > 16) qf_cnt = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk.phys, &qf_cnt, qfs);
    g_vk.gfx_q_idx = 0;
    for (uint32_t i = 0; i < qf_cnt; i++) {
        VkBool32 sup = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(g_vk.phys, i, g_vk.surface, &sup);
        if ((qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && sup) { g_vk.gfx_q_idx = i; break; }
    }

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = g_vk.gfx_q_idx,
        .queueCount = 1,
        .pQueuePriorities = &qprio,
    };
    const char *dev_exts[1] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    VkDeviceCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &qci,
        .enabledExtensionCount = 1,
        .ppEnabledExtensionNames = dev_exts,
    };
    if (vkCreateDevice(g_vk.phys, &dci, NULL, &g_vk.device) != VK_SUCCESS) {
        LOGE("vkCreateDevice failed"); abort();
    }
    vkGetDeviceQueue(g_vk.device, g_vk.gfx_q_idx, 0, &g_vk.queue);

    VkCommandPoolCreateInfo cpci = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = g_vk.gfx_q_idx,
    };
    vkCreateCommandPool(g_vk.device, &cpci, NULL, &g_vk.cmd_pool);
    cpci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    vkCreateCommandPool(g_vk.device, &cpci, NULL, &g_vk.up_pool);

    g_vk.depth_format = choose_depth_format();
    g_vk.ubo_stride = 256;
    if (props.limits.minUniformBufferOffsetAlignment > g_vk.ubo_stride) {
        g_vk.ubo_stride = props.limits.minUniformBufferOffsetAlignment;
    }

    // Load Scene GLBs + Deduplicated Mipmapped Packed BC+Roughness & RG8 Normal Maps
    bool assets_ok = g_is_mustang
        ? velo_load_mustang_assets_ex(&g_assets, velo_and_read_asset, velo_and_create_solid, velo_and_create_tex,
                                      velo_and_create_packed_bcmr, velo_and_create_norm_rg8, NULL)
        : velo_load_scene_assets_ex(&g_assets, velo_and_read_asset, velo_and_create_solid, velo_and_create_tex,
                                    velo_and_create_packed_bcmr, velo_and_create_norm_rg8, NULL);
    if (!assets_ok) {
        LOGE("Failed to load GLB assets"); abort();
    }
    if (g_vk.stg_cmd) {
        end_oneshot_cmd(g_vk.stg_cmd);
        g_vk.stg_cmd = VK_NULL_HANDLE;
    }
    for (int i = 0; i < g_vk.stg_count; i++) {
        vkDestroyBuffer(g_vk.device, g_vk.stg_buflist[i], NULL);
        vkFreeMemory(g_vk.device, g_vk.stg_memlist[i], NULL);
    }
    g_vk.stg_count = 0;
    LOGI("Velo Assets: %u verts (%u shadow pos), %u i16 / %u i32, %d unique GPU tex (%d dedup hits)",
         g_assets.vert_count, g_assets.sh_vert_count, g_assets.index16_count, g_assets.index32_count,
         g_assets.unique_tex_count, g_assets.dedup_hits);

    // Split Geometry VBOs / IBOs upload (12B pos + 16B packed attrs + lossless 16-bit shadow dedup)
    typedef struct { VkBuffer buf; VkDeviceMemory mem; } VeloStgBuf;
    VeloStgBuf stgs[6];
    int nstg = 0;
    VkCommandBuffer cp = begin_oneshot_cmd();

    #define QUEUE_BUF(ptr, cnt, elem_sz, usage, dst_field) do { \
        VkDeviceSize _sz = (VkDeviceSize)(cnt) * (VkDeviceSize)(elem_sz); \
        if ((ptr) && _sz > 0) { \
            VkBuffer _sb = VK_NULL_HANDLE; VkDeviceMemory _sm = VK_NULL_HANDLE; \
            create_buffer(_sz, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, \
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &_sb, &_sm); \
            void *_vp = NULL; vkMapMemory(g_vk.device, _sm, 0, _sz, 0, &_vp); \
            memcpy(_vp, (ptr), (size_t)_sz); vkUnmapMemory(g_vk.device, _sm); \
            create_buffer_pooled(_sz, VK_BUFFER_USAGE_TRANSFER_DST_BIT | (usage), \
                                 VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &(dst_field)); \
            VkBufferCopy _cpy = { 0, 0, _sz }; \
            vkCmdCopyBuffer(cp, _sb, (dst_field), 1, &_cpy); \
            stgs[nstg++] = (VeloStgBuf){ _sb, _sm }; \
        } else { (dst_field) = VK_NULL_HANDLE; } \
    } while (0)

    QUEUE_BUF(g_assets.pos_verts,    g_assets.vert_count,       sizeof(VeloPosVertex),  VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, g_vk.pos_buf);
    QUEUE_BUF(g_assets.norm_oct,     g_assets.vert_count,       sizeof(VeloNormOct),    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, g_vk.norm_oct_buf);
    if (g_assets.has_textured_prims) {
        QUEUE_BUF(g_assets.attr_verts, g_assets.vert_count,     sizeof(VeloAttrVertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, g_vk.attr_buf);
    } else {
        g_vk.attr_buf = VK_NULL_HANDLE;
    }
    QUEUE_BUF(g_assets.indices16,    g_assets.index16_count,    sizeof(uint16_t),       VK_BUFFER_USAGE_INDEX_BUFFER_BIT,  g_vk.ibuf16);
    QUEUE_BUF(g_assets.indices32,    g_assets.index32_count,    sizeof(uint32_t),       VK_BUFFER_USAGE_INDEX_BUFFER_BIT,  g_vk.ibuf32);
    QUEUE_BUF(g_assets.sh_pos_verts, g_assets.sh_vert_count,    sizeof(VeloPosVertex),  VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, g_vk.sh_pos_buf);
    QUEUE_BUF(g_assets.sh_indices16, g_assets.sh_index16_count, sizeof(uint16_t),       VK_BUFFER_USAGE_INDEX_BUFFER_BIT,  g_vk.sh_ibuf16);
    #undef QUEUE_BUF

    velo_free_cpu_geometry(&g_assets);
    end_oneshot_cmd(cp);
    for (int i = 0; i < nstg; i++) {
        vkDestroyBuffer(g_vk.device, stgs[i].buf, NULL);
        vkFreeMemory(g_vk.device, stgs[i].mem, NULL);
    }

    // Persistent host-coherent instance & UBO ring buffers (prefer DEVICE_LOCAL on UMA SoCs)
    create_buffer_opt((VkDeviceSize)VELO_VK_INFLIGHT * (VELO_MAX_INSTANCES * 2) * sizeof(velo_mat4_t),
                      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                      &g_vk.inst_buf, &g_vk.inst_mem);
    vkMapMemory(g_vk.device, g_vk.inst_mem, 0, VK_WHOLE_SIZE, 0, (void **)&g_vk.inst_mapped);

    if (g_is_mustang) {
        create_buffer_opt((VkDeviceSize)VELO_VK_INFLIGHT * VELO_NOTEX_INST_CAP * sizeof(VeloInstMat),
                          VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                          &g_vk.notex_inst_buf, &g_vk.notex_inst_mem);
        vkMapMemory(g_vk.device, g_vk.notex_inst_mem, 0, VK_WHOLE_SIZE, 0, (void **)&g_vk.notex_inst_mapped);

        create_buffer_opt((VkDeviceSize)VELO_VK_INFLIGHT * VELO_NOTEX_INST_CAP * sizeof(velo_mat4_t),
                          VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                          &g_vk.sh_inst_buf, &g_vk.sh_inst_mem);
        vkMapMemory(g_vk.device, g_vk.sh_inst_mem, 0, VK_WHOLE_SIZE, 0, (void **)&g_vk.sh_inst_mapped);
    }

    create_buffer_opt((VkDeviceSize)VELO_VK_INFLIGHT * g_vk.ubo_stride,
                      VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                      &g_vk.ubo_buf, &g_vk.ubo_mem);
    vkMapMemory(g_vk.device, g_vk.ubo_mem, 0, VK_WHOLE_SIZE, 0, (void **)&g_vk.ubo_mapped);

    // Samplers
    VkSamplerCreateInfo sci_t = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT,
        .anisotropyEnable = VK_FALSE,
        .maxLod = 12.0f,
    };
    vkCreateSampler(g_vk.device, &sci_t, NULL, &g_vk.tex_samp);

    VkSamplerCreateInfo sci_s = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
        .compareEnable = VK_TRUE,
        .compareOp = VK_COMPARE_OP_LESS_OR_EQUAL,
        .borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE,
    };
    vkCreateSampler(g_vk.device, &sci_s, NULL, &g_vk.shadow_samp);

    // Per-Slot Shadow Maps (1024x1024 D16 parity with Metal & Expo, eliminates cross-frame WAR stalls)
    g_vk.shadow_size = (uint32_t)VELO_SHADOW_SIZE;
    for (int i = 0; i < VELO_VK_INFLIGHT; i++) {
        create_image_pooled(g_vk.shadow_size, g_vk.shadow_size, 1, VK_FORMAT_D16_UNORM,
                            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                            &g_vk.shadow_img[i]);
        g_vk.shadow_view[i] = create_image_view(g_vk.shadow_img[i], VK_FORMAT_D16_UNORM, VK_IMAGE_ASPECT_DEPTH_BIT, 1);
    }

    // Shadow RenderPass (TOP_OF_PIPE external -> intra-frame LATE_FRAGMENT_TESTS -> FRAGMENT_SHADER)
    VkAttachmentDescription sh_att = {
        .format = VK_FORMAT_D16_UNORM,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
    };
    VkAttachmentReference sh_ref = { .attachment = 0, .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sh_sub = {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .pDepthStencilAttachment = &sh_ref,
    };
    VkSubpassDependency sh_deps[2] = {
        {
            .srcSubpass = VK_SUBPASS_EXTERNAL, .dstSubpass = 0,
            .srcStageMask = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
            .srcAccessMask = 0,
            .dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            .dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT,
        },
        {
            .srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
            .srcStageMask = VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            .srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
            .dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT,
        },
    };
    VkRenderPassCreateInfo srpci = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &sh_att,
        .subpassCount = 1, .pSubpasses = &sh_sub,
        .dependencyCount = 2, .pDependencies = sh_deps,
    };
    vkCreateRenderPass(g_vk.device, &srpci, NULL, &g_vk.shadow_rp);

    for (int i = 0; i < VELO_VK_INFLIGHT; i++) {
        VkFramebufferCreateInfo shfb = {
            .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            .renderPass = g_vk.shadow_rp,
            .attachmentCount = 1, .pAttachments = &g_vk.shadow_view[i],
            .width = g_vk.shadow_size, .height = g_vk.shadow_size, .layers = 1,
        };
        vkCreateFramebuffer(g_vk.device, &shfb, NULL, &g_vk.shadow_fb[i]);
    }

    // Descriptor Set Layouts & Pool (2 packed material samplers: baseColor+Roughness & RG8 normal)
    VkDescriptorSetLayoutBinding g_b[2] = {
        { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT },
        { .binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT },
    };
    VkDescriptorSetLayoutCreateInfo gdci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = g_b };
    vkCreateDescriptorSetLayout(g_vk.device, &gdci, NULL, &g_vk.global_dsl);

    VkDescriptorSetLayoutBinding m_b[2] = {
        { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT },
        { .binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT },
    };
    VkDescriptorSetLayoutCreateInfo mdci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = m_b };
    vkCreateDescriptorSetLayout(g_vk.device, &mdci, NULL, &g_vk.mat_dsl);

    VkDescriptorPoolSize psizes[2] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 16 },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 128 },
    };
    VkDescriptorPoolCreateInfo dpci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 48, .poolSizeCount = 2, .pPoolSizes = psizes,
    };
    vkCreateDescriptorPool(g_vk.device, &dpci, NULL, &g_vk.desc_pool);

    // Global Descriptor Sets (VELO_VK_INFLIGHT slots)
    VkDescriptorSetLayout g_layouts[VELO_VK_INFLIGHT];
    for (int i = 0; i < VELO_VK_INFLIGHT; i++) g_layouts[i] = g_vk.global_dsl;
    VkDescriptorSetAllocateInfo gsai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = g_vk.desc_pool,
        .descriptorSetCount = VELO_VK_INFLIGHT, .pSetLayouts = g_layouts,
    };
    vkAllocateDescriptorSets(g_vk.device, &gsai, g_vk.global_sets);
    for (int i = 0; i < VELO_VK_INFLIGHT; i++) {
        VkDescriptorBufferInfo bi = { g_vk.ubo_buf, (VkDeviceSize)i * g_vk.ubo_stride, sizeof(VeloFrameUniforms) };
        VkDescriptorImageInfo si = { g_vk.shadow_samp, g_vk.shadow_view[i], VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL };
        VkWriteDescriptorSet ws[2] = {
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_vk.global_sets[i], .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bi },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_vk.global_sets[i], .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &si },
        };
        vkUpdateDescriptorSets(g_vk.device, 2, ws, 0, NULL);
    }

    // Pipeline Layouts
    VkPipelineLayoutCreateInfo splci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 0, .pSetLayouts = NULL,
    };
    vkCreatePipelineLayout(g_vk.device, &splci, NULL, &g_vk.shadow_pl);

    VkDescriptorSetLayout pbr_sets[2] = { g_vk.global_dsl, g_vk.mat_dsl };
    VkPushConstantRange pcr = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(VeloMaterialUniform) };
    VkPipelineLayoutCreateInfo pplci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 2, .pSetLayouts = pbr_sets,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr,
    };
    vkCreatePipelineLayout(g_vk.device, &pplci, NULL, &g_vk.pbr_pl);

    VkPipelineLayoutCreateInfo nplci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &g_vk.global_dsl,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr,
    };
    vkCreatePipelineLayout(g_vk.device, &nplci, NULL, &g_vk.notex_pl);

    // Depth-Only Shadow Pipeline (12B VeloPosVertex + instanced mat4, zero fragment shader)
    VkVertexInputBindingDescription vbinds[2] = {
        { 0, sizeof(VeloPosVertex), VK_VERTEX_INPUT_RATE_VERTEX },
        { 1, sizeof(velo_mat4_t),   VK_VERTEX_INPUT_RATE_INSTANCE },
    };
    VkVertexInputAttributeDescription vattrs[5] = {
        { 0, 0, VK_FORMAT_R32G32B32_SFLOAT,    0 },
        { 3, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0 },
        { 4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 16 },
        { 5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 32 },
        { 6, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 48 },
    };
    VkPipelineVertexInputStateCreateInfo pvi = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 2, .pVertexBindingDescriptions = vbinds,
        .vertexAttributeDescriptionCount = 5, .pVertexAttributeDescriptions = vattrs,
    };
    VkPipelineInputAssemblyStateCreateInfo pia = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };
    VkPipelineViewportStateCreateInfo pvp = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .scissorCount = 1,
    };
    VkDynamicState dyn_st[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo pds = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2, .pDynamicStates = dyn_st,
    };
    VkPipelineRasterizationStateCreateInfo prs = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_BACK_BIT,
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
        .lineWidth = 1.0f,
    };
    VkPipelineMultisampleStateCreateInfo pms = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    VkPipelineDepthStencilStateCreateInfo pds_st = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE,
        .depthWriteEnable = VK_TRUE,
        .depthCompareOp = VK_COMPARE_OP_LESS,
    };

    VkShaderModule sv = make_shader_mod(VELO_SPV_SHADOW_VERT, VELO_SPV_SHADOW_VERT_SIZE);
    VkPipelineShaderStageCreateInfo sh_stage = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = sv, .pName = "main",
    };
    prs.depthBiasEnable = VK_TRUE;
    prs.depthBiasConstantFactor = 1.0f;
    prs.depthBiasSlopeFactor = 2.0f;
    VkGraphicsPipelineCreateInfo spci = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 1, .pStages = &sh_stage,
        .pVertexInputState = &pvi, .pInputAssemblyState = &pia,
        .pViewportState = &pvp, .pRasterizationState = &prs,
        .pMultisampleState = &pms, .pDepthStencilState = &pds_st,
        .pDynamicState = &pds, .layout = g_vk.shadow_pl, .renderPass = g_vk.shadow_rp,
    };
    vkCreateGraphicsPipelines(g_vk.device, VK_NULL_HANDLE, 1, &spci, NULL, &g_vk.shadow_pip);
    vkDestroyShaderModule(g_vk.device, sv, NULL);

    // Allocate Command Buffers & Sync Objects
    VkCommandBufferAllocateInfo cbai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = g_vk.cmd_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = VELO_VK_INFLIGHT,
    };
    vkAllocateCommandBuffers(g_vk.device, &cbai, g_vk.cmds);

    VkSemaphoreCreateInfo smci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT };
    for (int i = 0; i < VELO_VK_INFLIGHT; i++) {
        vkCreateSemaphore(g_vk.device, &smci, NULL, &g_vk.img_avail_sem[i]);
        vkCreateSemaphore(g_vk.device, &smci, NULL, &g_vk.rend_done_sem[i]);
        vkCreateFence(g_vk.device, &fci, NULL, &g_vk.in_flight_fence[i]);
    }
}

static VkDescriptorSet get_or_create_mat_set(int bc, int nm) {
    for (int i = 0; i < g_vk.mat_set_count; i++) {
        if (g_vk.mat_sets[i].bc == bc && g_vk.mat_sets[i].nm == nm) {
            return g_vk.mat_sets[i].set;
        }
    }
    VkDescriptorSet s = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo ai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = g_vk.desc_pool,
        .descriptorSetCount = 1, .pSetLayouts = &g_vk.mat_dsl,
    };
    vkAllocateDescriptorSets(g_vk.device, &ai, &s);
    VkDescriptorImageInfo imgs[2] = {
        { g_vk.tex_samp, g_vk.textures[bc].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { g_vk.tex_samp, g_vk.textures[nm].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
    };
    VkWriteDescriptorSet ws[2] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &imgs[0] },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &imgs[1] },
    };
    vkUpdateDescriptorSets(g_vk.device, 2, ws, 0, NULL);
    g_vk.mat_sets[g_vk.mat_set_count++] = (VeloMatSetEntry){ .bc = bc, .nm = nm, .set = s };
    return s;
}

static void destroy_swapchain(void) {
    if (!g_vk.device) return;
    vkDeviceWaitIdle(g_vk.device);
    if (g_vk.pbr_pip) { vkDestroyPipeline(g_vk.device, g_vk.pbr_pip, NULL); g_vk.pbr_pip = VK_NULL_HANDLE; }
    if (g_vk.pbr_notex_pip) { vkDestroyPipeline(g_vk.device, g_vk.pbr_notex_pip, NULL); g_vk.pbr_notex_pip = VK_NULL_HANDLE; }
    for (uint32_t i = 0; i < g_vk.sc_img_count; i++) {
        if (g_vk.sc_fbs[i]) vkDestroyFramebuffer(g_vk.device, g_vk.sc_fbs[i], NULL);
        if (g_vk.sc_views[i]) vkDestroyImageView(g_vk.device, g_vk.sc_views[i], NULL);
        g_vk.sc_fbs[i] = VK_NULL_HANDLE;
        g_vk.sc_views[i] = VK_NULL_HANDLE;
    }
    if (g_vk.depth_view) { vkDestroyImageView(g_vk.device, g_vk.depth_view, NULL); g_vk.depth_view = VK_NULL_HANDLE; }
    if (g_vk.depth_img) { vkDestroyImage(g_vk.device, g_vk.depth_img, NULL); g_vk.depth_img = VK_NULL_HANDLE; }
    if (g_vk.depth_mem) { vkFreeMemory(g_vk.device, g_vk.depth_mem, NULL); g_vk.depth_mem = VK_NULL_HANDLE; }
    if (g_vk.main_rp) { vkDestroyRenderPass(g_vk.device, g_vk.main_rp, NULL); g_vk.main_rp = VK_NULL_HANDLE; }
    if (g_vk.swapchain) { vkDestroySwapchainKHR(g_vk.device, g_vk.swapchain, NULL); g_vk.swapchain = VK_NULL_HANDLE; }
}

static void create_swapchain_and_pbr_pipe(void) {
    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.phys, g_vk.surface, &caps);
    uint32_t fmt_cnt = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, g_vk.surface, &fmt_cnt, NULL);
    VkSurfaceFormatKHR fmts[16];
    if (fmt_cnt > 16) fmt_cnt = 16;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, g_vk.surface, &fmt_cnt, fmts);

    VkSurfaceFormatKHR chosen = fmts[0];
    g_vk.sc_is_srgb = false;
    for (uint32_t i = 0; i < fmt_cnt; i++) {
        if (fmts[i].format == VK_FORMAT_R8G8B8A8_SRGB || fmts[i].format == VK_FORMAT_B8G8R8A8_SRGB) {
            chosen = fmts[i];
            g_vk.sc_is_srgb = true;
            break;
        }
    }
    if (!g_vk.sc_is_srgb) {
        for (uint32_t i = 0; i < fmt_cnt; i++) {
            if (fmts[i].format == VK_FORMAT_R8G8B8A8_UNORM || fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM) {
                chosen = fmts[i]; break;
            }
        }
    }
    g_vk.sc_format = chosen.format;
    g_vk.sc_extent = caps.currentExtent;
    if (g_vk.sc_extent.width == UINT32_MAX || g_vk.sc_extent.width == 0) {
        g_vk.sc_extent.width = (uint32_t)(g_lc.active_w > 0 ? g_lc.active_w : 1600);
        g_vk.sc_extent.height = (uint32_t)(g_lc.active_h > 0 ? g_lc.active_h : 2560);
    }

    uint32_t img_cnt = (caps.minImageCount < 3) ? 3 : caps.minImageCount;
    if (caps.maxImageCount > 0 && img_cnt > caps.maxImageCount) img_cnt = caps.maxImageCount;

    VkPresentModeKHR pmode = VK_PRESENT_MODE_FIFO_KHR;
    VkCompositeAlphaFlagBitsKHR comp_alpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
        ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    LOGI("Velo Swapchain %ux%u fmt=%d srgb=%d depth=%d imgs=%u (min=%u max=%u) presentMode=%d xform=0x%x compAlpha=0x%x",
         g_vk.sc_extent.width, g_vk.sc_extent.height, chosen.format, g_vk.sc_is_srgb ? 1 : 0, g_vk.depth_format,
         img_cnt, caps.minImageCount, caps.maxImageCount, pmode, caps.currentTransform, comp_alpha);

    VkSwapchainCreateInfoKHR swci = {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = g_vk.surface,
        .minImageCount = img_cnt,
        .imageFormat = chosen.format,
        .imageColorSpace = chosen.colorSpace,
        .imageExtent = g_vk.sc_extent,
        .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
        .compositeAlpha = comp_alpha,
        .presentMode = pmode,
        .clipped = VK_TRUE,
    };
    if (vkCreateSwapchainKHR(g_vk.device, &swci, NULL, &g_vk.swapchain) != VK_SUCCESS) {
        LOGE("vkCreateSwapchainKHR failed"); abort();
    }
    vkGetSwapchainImagesKHR(g_vk.device, g_vk.swapchain, &g_vk.sc_img_count, NULL);
    if (g_vk.sc_img_count > 8) g_vk.sc_img_count = 8;
    vkGetSwapchainImagesKHR(g_vk.device, g_vk.swapchain, &g_vk.sc_img_count, g_vk.sc_images);
    for (uint32_t i = 0; i < g_vk.sc_img_count; i++) {
        g_vk.sc_views[i] = create_image_view(g_vk.sc_images[i], g_vk.sc_format, VK_IMAGE_ASPECT_COLOR_BIT, 1);
    }

    // Transient TBDR Depth Buffer
    create_image(g_vk.sc_extent.width, g_vk.sc_extent.height, 1, g_vk.depth_format,
                 VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT,
                 0, VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                 &g_vk.depth_img, &g_vk.depth_mem);
    g_vk.depth_view = create_image_view(g_vk.depth_img, g_vk.depth_format, VK_IMAGE_ASPECT_DEPTH_BIT, 1);

    // Main RenderPass
    VkAttachmentDescription atts[2] = {
        {
            .format = g_vk.sc_format, .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        },
        {
            .format = g_vk.depth_format, .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        },
    };
    VkAttachmentReference c_ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference d_ref = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub = {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1, .pColorAttachments = &c_ref,
        .pDepthStencilAttachment = &d_ref,
    };
    VkSubpassDependency dep = {
        .srcSubpass = VK_SUBPASS_EXTERNAL, .dstSubpass = 0,
        .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
        .srcAccessMask = 0,
        .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
    };
    VkRenderPassCreateInfo rpci = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 2, .pAttachments = atts,
        .subpassCount = 1, .pSubpasses = &sub,
        .dependencyCount = 1, .pDependencies = &dep,
    };
    vkCreateRenderPass(g_vk.device, &rpci, NULL, &g_vk.main_rp);

    for (uint32_t i = 0; i < g_vk.sc_img_count; i++) {
        VkImageView fviews[2] = { g_vk.sc_views[i], g_vk.depth_view };
        VkFramebufferCreateInfo fbci = {
            .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            .renderPass = g_vk.main_rp,
            .attachmentCount = 2, .pAttachments = fviews,
            .width = g_vk.sc_extent.width, .height = g_vk.sc_extent.height, .layers = 1,
        };
        vkCreateFramebuffer(g_vk.device, &fbci, NULL, &g_vk.sc_fbs[i]);
    }

    // Main PBR Pipelines: textured (pbr_pip) + untextured fast path (pbr_notex_pip, zero texture fetches)
    VkVertexInputBindingDescription vbinds[3] = {
        { 0, sizeof(VeloPosVertex),  VK_VERTEX_INPUT_RATE_VERTEX },
        { 1, sizeof(velo_mat4_t),    VK_VERTEX_INPUT_RATE_INSTANCE },
        { 2, sizeof(VeloAttrVertex), VK_VERTEX_INPUT_RATE_VERTEX },
    };
    VkVertexInputAttributeDescription vattrs[8] = {
        { 0, 0, VK_FORMAT_R32G32B32_SFLOAT,    0 },
        { 1, 2, VK_FORMAT_R16G16B16A16_SNORM, (uint32_t)offsetof(VeloAttrVertex, norm) },
        { 3, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0 },
        { 4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 16 },
        { 5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 32 },
        { 6, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 48 },
        { 2, 2, VK_FORMAT_R16G16_SFLOAT,       (uint32_t)offsetof(VeloAttrVertex, uv) },
        { 7, 2, VK_FORMAT_R8G8B8A8_SNORM,      (uint32_t)offsetof(VeloAttrVertex, tang) },
    };
    VkPipelineVertexInputStateCreateInfo pvi = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 3, .pVertexBindingDescriptions = vbinds,
        .vertexAttributeDescriptionCount = 8, .pVertexAttributeDescriptions = vattrs,
    };
    VkPipelineInputAssemblyStateCreateInfo pia = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };
    VkPipelineViewportStateCreateInfo pvp = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .scissorCount = 1,
    };
    VkDynamicState dyn_st[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo pds = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2, .pDynamicStates = dyn_st,
    };
    VkPipelineRasterizationStateCreateInfo prs = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_BACK_BIT,
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
        .lineWidth = 1.0f,
    };
    VkPipelineMultisampleStateCreateInfo pms = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    VkPipelineDepthStencilStateCreateInfo pds_st = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE, .depthCompareOp = VK_COMPARE_OP_LESS,
    };
    VkPipelineColorBlendAttachmentState cba = {
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
    };
    VkPipelineColorBlendStateCreateInfo pcb = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &cba,
    };

    VkBool32 manual_gamma = g_vk.sc_is_srgb ? VK_FALSE : VK_TRUE;
    VkSpecializationMapEntry spec_entry = { .constantID = 0, .offset = 0, .size = sizeof(VkBool32) };
    VkSpecializationInfo spec_info = { .mapEntryCount = 1, .pMapEntries = &spec_entry, .dataSize = sizeof(VkBool32), .pData = &manual_gamma };

    VkShaderModule pv = make_shader_mod(VELO_SPV_PBR_VERT, VELO_SPV_PBR_VERT_SIZE);
    VkShaderModule pf = make_shader_mod(VELO_SPV_PBR_FRAG, VELO_SPV_PBR_FRAG_SIZE);
    VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = pv, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = pf, .pName = "main", .pSpecializationInfo = &spec_info },
    };
    VkGraphicsPipelineCreateInfo gpci = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2, .pStages = stages,
        .pVertexInputState = &pvi, .pInputAssemblyState = &pia,
        .pViewportState = &pvp, .pRasterizationState = &prs,
        .pMultisampleState = &pms, .pDepthStencilState = &pds_st,
        .pColorBlendState = &pcb, .pDynamicState = &pds,
        .layout = g_vk.pbr_pl, .renderPass = g_vk.main_rp,
    };
    vkCreateGraphicsPipelines(g_vk.device, VK_NULL_HANDLE, 1, &gpci, NULL, &g_vk.pbr_pip);
    vkDestroyShaderModule(g_vk.device, pv, NULL);
    vkDestroyShaderModule(g_vk.device, pf, NULL);

    VkPipelineVertexInputStateCreateInfo npvi = pvi;
    VkVertexInputBindingDescription nvbinds[3] = {
        { 0, sizeof(VeloPosVertex), VK_VERTEX_INPUT_RATE_VERTEX },
        { 1, sizeof(VeloInstMat),   VK_VERTEX_INPUT_RATE_INSTANCE },
        { 2, sizeof(VeloNormOct),   VK_VERTEX_INPUT_RATE_VERTEX },
    };
    VkVertexInputAttributeDescription nvattrs[10] = {
        { 0,  0, VK_FORMAT_R32G32B32_SFLOAT,    0 },
        { 1,  2, VK_FORMAT_R16G16_SNORM,        0 },
        { 3,  1, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VeloInstMat, model) + 0 },
        { 4,  1, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VeloInstMat, model) + 16 },
        { 5,  1, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VeloInstMat, model) + 32 },
        { 6,  1, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VeloInstMat, model) + 48 },
        { 8,  1, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VeloInstMat, mvp) + 0 },
        { 9,  1, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VeloInstMat, mvp) + 16 },
        { 10, 1, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VeloInstMat, mvp) + 32 },
        { 11, 1, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VeloInstMat, mvp) + 48 },
    };
    npvi.vertexBindingDescriptionCount = 3;
    npvi.pVertexBindingDescriptions = nvbinds;
    npvi.vertexAttributeDescriptionCount = 10;
    npvi.pVertexAttributeDescriptions = nvattrs;
    VkShaderModule nv = make_shader_mod(VELO_SPV_PBR_NOTEX_VERT, VELO_SPV_PBR_NOTEX_VERT_SIZE);
    VkShaderModule nf = make_shader_mod(VELO_SPV_PBR_NOTEX_FRAG, VELO_SPV_PBR_NOTEX_FRAG_SIZE);
    stages[0].module = nv;
    stages[1].module = nf;
    gpci.pVertexInputState = &npvi;
    gpci.layout = g_vk.notex_pl;
    vkCreateGraphicsPipelines(g_vk.device, VK_NULL_HANDLE, 1, &gpci, NULL, &g_vk.pbr_notex_pip);
    vkDestroyShaderModule(g_vk.device, nv, NULL);
    vkDestroyShaderModule(g_vk.device, nf, NULL);

    float cr = g_is_mustang ? 0.11f : VELO_CLEAR_R;
    float cg = g_is_mustang ? 0.13f : VELO_CLEAR_G;
    float cb = g_is_mustang ? 0.17f : VELO_CLEAR_B;
    g_vk.clear_rgba[0] = g_vk.sc_is_srgb ? powf(cr, 2.2f) : cr;
    g_vk.clear_rgba[1] = g_vk.sc_is_srgb ? powf(cg, 2.2f) : cg;
    g_vk.clear_rgba[2] = g_vk.sc_is_srgb ? powf(cb, 2.2f) : cb;
    g_vk.clear_rgba[3] = g_is_mustang ? 1.0f : VELO_CLEAR_A;
}

// Helper for phase JSON without Clang Blocks extension (strict C11):
static cJSON *make_phase_json(VeloPhaseStats s) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "duration_s", s.duration_s);
    cJSON_AddNumberToObject(o, "frame_count", s.frame_count);
    cJSON_AddNumberToObject(o, "avg_fps", s.avg_fps);
    cJSON_AddNumberToObject(o, "p1_low_fps", s.p1_low_fps);
    cJSON_AddNumberToObject(o, "avg_frame_ms", s.avg_frame_ms);
    cJSON_AddNumberToObject(o, "p95_frame_ms", s.p95_frame_ms);
    cJSON_AddNumberToObject(o, "p99_frame_ms", s.p99_frame_ms);
    cJSON_AddNumberToObject(o, "active_halves", s.active_halves);
    cJSON_AddNumberToObject(o, "active_chips", s.active_chips);
    cJSON_AddNumberToObject(o, "active_meshes", s.active_meshes);
    return o;
}

static void finish_benchmark_c11(void) {
    VeloPhaseStats std_d = velo_compute_phase_stats(g_sim.std_dts, g_sim.std_n, VELO_PHASES[1]);
    VeloPhaseStats med_d = velo_compute_phase_stats(g_sim.med_dts, g_sim.med_n, VELO_PHASES[2]);
    VeloPhaseStats hvy_d = velo_compute_phase_stats(g_sim.hvy_dts, g_sim.hvy_n, VELO_PHASES[3]);
    double avg_fps = 0.0, p1_low = 0.0, avg_ms = 0.0;
    velo_compute_overall_stats(&g_sim, &avg_fps, &p1_low, &avg_ms);

    pthread_mutex_lock(&g_tel_lock);
    uint64_t tn = g_tel_total > 0 ? g_tel_total : 1;
    double avg_cpu = g_tel_sum_cpu / (double)tn;
    double peak_ram = round((double)g_tel_peak_ram * 100.0) / 100.0;
    int32_t st_th = g_tel_start_th;
    int32_t pk_th = g_tel_peak_th;
    double bat_start = (double)g_tel_bat_start;
    pthread_mutex_unlock(&g_tel_lock);
    double bat_end = (double)atomic_load_explicit(&g_env_battery, memory_order_relaxed);

    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "platform", "velo");
    cJSON_AddStringToObject(res, "renderer", "Velo (.velo -> Vulkan 1.1)");
    cJSON_AddStringToObject(res, "bundle_id", VELO_APP_ID);
    cJSON_AddStringToObject(res, "asset_manifest_sha256", g_assets.manifest_sha256);
    cJSON_AddStringToObject(res, "device_model", "Android");
    cJSON_AddStringToObject(res, "timestamp_iso", "2026-12-10T00:00:00Z");
    cJSON_AddNumberToObject(res, "logs_split", g_sim.logs_split);
    cJSON_AddNumberToObject(res, "overall_avg_fps", avg_fps);
    cJSON_AddNumberToObject(res, "overall_p1_low_fps", p1_low);
    cJSON_AddNumberToObject(res, "overall_avg_frame_ms", avg_ms);
    cJSON_AddNumberToObject(res, "peak_ram_mb", peak_ram);
    cJSON_AddNumberToObject(res, "avg_cpu_pct", round(avg_cpu * 100.0) / 100.0);
    cJSON_AddNumberToObject(res, "thermal_start", st_th);
    cJSON_AddNumberToObject(res, "thermal_peak", pk_th);
    cJSON_AddNumberToObject(res, "battery_start_pct", bat_start);
    cJSON_AddNumberToObject(res, "battery_end_pct", bat_end);
    cJSON *phases = cJSON_CreateObject();
    cJSON_AddItemToObject(phases, "standard", make_phase_json(std_d));
    cJSON_AddItemToObject(phases, "medium", make_phase_json(med_d));
    cJSON_AddItemToObject(phases, "heavy", make_phase_json(hvy_d));
    cJSON_AddItemToObject(res, "phases", phases);

    char *raw = cJSON_PrintUnformatted(res);
    if (raw) {
        size_t blen = strlen(raw) + 32;
        char *msg = (char *)malloc(blen);
        snprintf(msg, blen, "[TIMBER_BENCH_RESULT] %s", raw);
        __android_log_write(ANDROID_LOG_INFO, "TIMBER_BENCH", msg);
        free(msg);
        cJSON_free(raw);
    }
    cJSON_Delete(res);

    snprintf(g_sim.summary, sizeof(g_sim.summary),
             "Avg %.1f FPS | 1%% Low %.1f | Std %.1f | Med %.1f | Hvy %.1f | RAM %.0f MB",
             avg_fps, p1_low, std_d.avg_fps, med_d.avg_fps, hvy_d.avg_fps, peak_ram);
}

static void finish_mustang_benchmark_c11(void) {
    pthread_mutex_lock(&g_tel_lock);
    uint64_t tn = g_tel_total > 0 ? g_tel_total : 1;
    double avg_cpu = g_tel_sum_cpu / (double)tn;
    double peak_ram = round((double)g_tel_peak_ram * 100.0) / 100.0;
    int32_t st_th = g_tel_start_th;
    int32_t pk_th = g_tel_peak_th;
    double bat_start = (double)g_tel_bat_start;
    pthread_mutex_unlock(&g_tel_lock);
    double bat_end = (double)atomic_load_explicit(&g_env_battery, memory_order_relaxed);

    char jbuf[4096];
    mustang_format_result_json(
        &g_msim, "velo", "Velo (.velo -> Vulkan 1.1)", "Android",
        "2026-12-11T00:00:00Z",
        (float)peak_ram, (float)(round(avg_cpu * 100.0) / 100.0),
        st_th, pk_th, (float)bat_start, (float)bat_end,
        jbuf, sizeof(jbuf)
    );
    char msg[4200];
    snprintf(msg, sizeof(msg), "[MUSTANG_BENCH_RESULT] %s", jbuf);
    __android_log_write(ANDROID_LOG_INFO, "TIMBER_BENCH", msg);

    snprintf(g_msim.summary, sizeof(g_msim.summary),
             "1x %.1f FPS (1%% %.1f) | 10x %.1f FPS (1%% %.1f) | RAM %.0f MB",
             g_msim.s_1x.avg_fps, g_msim.s_1x.p1_low_fps,
             g_msim.s_10x.avg_fps, g_msim.s_10x.p1_low_fps, peak_ram);
}

// ---------------- Render Thread ----------------
static void *render_loop(void *arg) {
    (void)arg;
    velo_sim_init(&g_sim);
    mustang_sim_init(&g_msim);
    if (!g_tel_thread_started) {
        g_tel_thread_started = true;
        pthread_create(&g_tel_thread, NULL, tel_thread_fn, NULL);
    }
    double last_t = velo_now_sec();

    while (1) {
        bool start_req = false, tap_req = false;
        if (!atomic_load_explicit(&g_lc_ready, memory_order_acquire) ||
            atomic_load_explicit(&g_lc_dirty, memory_order_acquire)) {
            VeloLifecycleActions act;
            pthread_mutex_lock(&g_lock);
            for (;;) {
                if (g_lc.surf_state == VELO_SURF_NONE && !g_lc.pending_win) {
                    atomic_store_explicit(&g_lc_ready, 0, memory_order_release);
                    pthread_cond_wait(&g_cond, &g_lock);
                    continue;
                }
                velo_lc_step(&g_lc, &act);
                if (act.destroy_swapchain) destroy_swapchain();
                if (act.destroy_surface && g_vk.surface && g_vk.instance) {
                    vkDestroySurfaceKHR(g_vk.instance, g_vk.surface, NULL);
                    g_vk.surface = VK_NULL_HANDLE;
                }
                if (act.release_win) ANativeWindow_release((ANativeWindow *)act.release_win);
                if (act.init_gfx) {
                    init_vulkan_core((ANativeWindow *)g_lc.active_win);
                    for (int i = 0; i < g_assets.prim_count; i++) {
                        g_vk.prim_mat_sets[i] = g_assets.prims[i].is_untextured
                            ? VK_NULL_HANDLE
                            : get_or_create_mat_set(g_assets.prims[i].bc_tex, g_assets.prims[i].nm_tex);
                    }
                } else if (act.create_surface) {
                    VkAndroidSurfaceCreateInfoKHR sci = {
                        VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR, NULL, 0, (ANativeWindow *)g_lc.active_win
                    };
                    vkCreateAndroidSurfaceKHR(g_vk.instance, &sci, NULL, &g_vk.surface);
                }
                if (act.create_swapchain) create_swapchain_and_pbr_pipe();
                pthread_cond_broadcast(&g_cond);
                if (g_lc.surf_state == VELO_SURF_READY) break;
            }
            start_req = (act.consume_cmds & VELO_CMD_START_BENCH) != 0;
            tap_req = (act.consume_cmds & VELO_CMD_TAP) != 0;
            atomic_store_explicit(&g_lc_dirty, 0, memory_order_release);
            atomic_store_explicit(&g_lc_ready, 1, memory_order_release);
            pthread_mutex_unlock(&g_lock);
        }

        if (start_req) {
            tel_reset();
            if (g_is_mustang) mustang_sim_start_bench(&g_msim);
            else velo_sim_start_bench(&g_sim);
        }
        if (tap_req && !g_is_mustang && !velo_bench_is_active(g_sim.bench_phase)) { velo_trigger_chop(&g_sim); }

        uint32_t slot = g_vk.frame_idx % VELO_VK_INFLIGHT;
        g_vk.frame_idx++;

        vkWaitForFences(g_vk.device, 1, &g_vk.in_flight_fence[slot], VK_TRUE, UINT64_MAX);
        uint32_t img_idx = 0;
        VkResult acq = vkAcquireNextImageKHR(g_vk.device, g_vk.swapchain, UINT64_MAX,
                                             g_vk.img_avail_sem[slot], VK_NULL_HANDLE, &img_idx);
        if (acq == VK_ERROR_OUT_OF_DATE_KHR) {
            destroy_swapchain();
            create_swapchain_and_pbr_pipe();
            continue;
        }
        vkResetFences(g_vk.device, 1, &g_vk.in_flight_fence[slot]);

        double now = velo_now_sec();
        double raw_dt = now - last_t;
        last_t = now;
        if (raw_dt < 1.0 / 240.0) raw_dt = 1.0 / 240.0;
        double max_dt = g_is_mustang ? 0.5 : 0.1;
        if (raw_dt > max_dt) raw_dt = max_dt;

        size_t inst_off = (size_t)slot * (VELO_MAX_INSTANCES * 2u) * sizeof(velo_mat4_t);
        velo_mat4_t *inst_ptr = (velo_mat4_t *)(g_vk.inst_mapped + inst_off);
        velo_mat4_t *lmvp_ptr = inst_ptr + VELO_MAX_INSTANCES;
        VeloFrameUniforms *fu_ptr = (VeloFrameUniforms *)(g_vk.ubo_mapped + (size_t)slot * g_vk.ubo_stride);

        static const int shadow_casters[5] = {
            VELO_MESH_stump, VELO_MESH_log_whole, VELO_MESH_axe, VELO_MESH_half_left, VELO_MESH_half_right
        };
        float aspect = (float)g_vk.sc_extent.width / (float)(g_vk.sc_extent.height > 0 ? g_vk.sc_extent.height : 1);
        MustangFrameUniforms mfu;
        VeloFrustum frustum;
        float light_dir[3] = { 0.0f, -1.0f, 0.0f };
        size_t nx_slot_off = 0, sh_slot_off = 0;
        if (g_is_mustang) {
            bool finished = mustang_sim_step_frame(&g_msim, raw_dt, aspect, &mfu);
            nx_slot_off = (size_t)slot * VELO_NOTEX_INST_CAP * sizeof(VeloInstMat);
            sh_slot_off = (size_t)slot * VELO_NOTEX_INST_CAP * sizeof(velo_mat4_t);
            VeloInstMat *nx_slice = (VeloInstMat *)(g_vk.notex_inst_mapped + nx_slot_off);
            velo_mat4_t *sh_slice = (velo_mat4_t *)(g_vk.sh_inst_mapped + sh_slot_off);
            const float *vp = (const float *)&mfu.view_proj;
            const float *lvp = (const float *)&mfu.light_view_proj;
            memcpy(nx_slice[0].model, &g_msim.floor_model, 64);
            velo_mul_m4_raw(nx_slice[0].mvp, vp, nx_slice[0].model);
            const float *cm = (const float *)g_msim.car_models;
            for (int ci = 0; ci < g_msim.active_cars; ci++) {
                memcpy(nx_slice[1 + ci].model, &cm[ci * 16], 64);
                velo_mul_m4_raw(nx_slice[1 + ci].mvp, vp, &cm[ci * 16]);
                velo_mul_m4_raw(&sh_slice[ci].c[0][0], lvp, &cm[ci * 16]);
            }
            velo_extract_frustum_z01(&frustum, vp);
            float ll = sqrtf(14.0f * 14.0f + 21.5f * 21.5f + 16.0f * 16.0f);
            light_dir[0] = -14.0f / ll; light_dir[1] = -21.5f / ll; light_dir[2] = -16.0f / ll;
            memcpy(fu_ptr, &mfu, sizeof(mfu));
            fu_ptr->ambient_color[3] = g_vk.sc_is_srgb ? 0.0f : 1.0f;
            if (finished) finish_mustang_benchmark_c11();
        } else {
            bool finished = velo_sim_step_frame(&g_sim, raw_dt, inst_ptr, fu_ptr, aspect);
            fu_ptr->ambient_color[3] = g_vk.sc_is_srgb ? 0.0f : 1.0f;
            const float *lvp = (const float *)&fu_ptr->light_view_proj;
            for (int sci_i = 0; sci_i < 5; sci_i++) {
                VeloDrawRange r = g_sim.draw_ranges[shadow_casters[sci_i]];
                for (int k = 0; k < r.count; k++) {
                    velo_mul_m4_raw(&lmvp_ptr[r.base + k].c[0][0], lvp, &inst_ptr[r.base + k].c[0][0]);
                }
            }
            if (finished) finish_benchmark_c11();
        }

        VkCommandBuffer cb = g_vk.cmds[slot];
        vkResetCommandBuffer(cb, 0);
        VkCommandBufferBeginInfo cbi = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        vkBeginCommandBuffer(cb, &cbi);

        VkDeviceSize zero_off = 0;
        VkDeviceSize sh_inst_off = (VkDeviceSize)inst_off + (VkDeviceSize)VELO_MAX_INSTANCES * sizeof(velo_mat4_t);

        // Pass 1: Depth-Only 1024x1024 Shadow Map (lossless dedup + Forsyth cache opt + ortho cone culling)
        VkClearValue sh_clr = { .depthStencil = { 1.0f, 0 } };
        VkRenderPassBeginInfo srbi = {
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .renderPass = g_vk.shadow_rp,
            .framebuffer = g_vk.shadow_fb[slot],
            .renderArea = { {0, 0}, {g_vk.shadow_size, g_vk.shadow_size} },
            .clearValueCount = 1, .pClearValues = &sh_clr,
        };
        vkCmdBeginRenderPass(cb, &srbi, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport sh_vp = { 0.0f, (float)g_vk.shadow_size, (float)g_vk.shadow_size, -(float)g_vk.shadow_size, 0.0f, 1.0f };
        VkRect2D sh_sc = { {0, 0}, {g_vk.shadow_size, g_vk.shadow_size} };
        vkCmdSetViewport(cb, 0, 1, &sh_vp);
        vkCmdSetScissor(cb, 0, 1, &sh_sc);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.shadow_pip);
        int sh_vmode = -1; // 0 = sh_pos_buf + sh_ibuf16, 1 = pos_buf + ibuf32
        if (g_is_mustang) {
            VkDeviceSize ioff = (VkDeviceSize)sh_slot_off;
            vkCmdBindVertexBuffers(cb, 1, 1, &g_vk.sh_inst_buf, &ioff);
            velo_mat4_t *sh_slice = (velo_mat4_t *)(g_vk.sh_inst_mapped + sh_slot_off);
            uint32_t ac = (uint32_t)g_msim.active_cars;
            uint32_t sh_cur = ac;
            const float *cm = (const float *)g_msim.car_models;
            VeloMeshDesc md = g_assets.meshes[0];
            for (int p = 0; p < md.prim_count; p++) {
                VeloPrimDesc pd = g_assets.prims[md.prim_offset + p];
                int want = pd.sh_use_idx16 ? 0 : 1;
                if (want != sh_vmode) {
                    sh_vmode = want;
                    vkCmdBindVertexBuffers(cb, 0, 1, want == 0 ? &g_vk.sh_pos_buf : &g_vk.pos_buf, &zero_off);
                    vkCmdBindIndexBuffer(cb, want == 0 ? g_vk.sh_ibuf16 : g_vk.ibuf32, 0,
                                         want == 0 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
                }
                for (uint32_t ci = 0; ci < pd.sh_cluster_count; ci++) {
                    const VeloCluster *cl = &g_assets.sh_clusters[pd.sh_cluster_offset + ci];
                    uint32_t surv[MUSTANG_MAX_CARS], vis = 0;
                    for (uint32_t k = 0; k < ac; k++) {
                        if (velo_cluster_visible_ortho(cl, &cm[k * 16], light_dir)) surv[vis++] = k;
                    }
                    if (vis == 0) continue;
                    uint32_t first_inst = 0;
                    if (vis < ac) {
                        if (sh_cur + vis <= VELO_NOTEX_INST_CAP) {
                            first_inst = sh_cur;
                            for (uint32_t j = 0; j < vis; j++) sh_slice[sh_cur++] = sh_slice[surv[j]];
                        } else {
                            vis = ac;
                        }
                    }
                    vkCmdDrawIndexed(cb, cl->index_count, vis, cl->index_offset, (int32_t)pd.sh_vertex_offset, first_inst);
                }
            }
        } else {
            for (int sci_i = 0; sci_i < 5; sci_i++) {
                int m = shadow_casters[sci_i];
                VeloDrawRange r = g_sim.draw_ranges[m];
                if (r.count <= 0) continue;
                VkDeviceSize ioff = sh_inst_off + (VkDeviceSize)r.base * sizeof(velo_mat4_t);
                vkCmdBindVertexBuffers(cb, 1, 1, &g_vk.inst_buf, &ioff);
                VeloMeshDesc md = g_assets.meshes[m];
                for (int p = 0; p < md.prim_count; p++) {
                    VeloPrimDesc pd = g_assets.prims[md.prim_offset + p];
                    int want = pd.sh_use_idx16 ? 0 : 1;
                    if (want != sh_vmode) {
                        sh_vmode = want;
                        vkCmdBindVertexBuffers(cb, 0, 1, want == 0 ? &g_vk.sh_pos_buf : &g_vk.pos_buf, &zero_off);
                        vkCmdBindIndexBuffer(cb, want == 0 ? g_vk.sh_ibuf16 : g_vk.ibuf32, 0,
                                             want == 0 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
                    }
                    vkCmdDrawIndexed(cb, pd.sh_index_count, (uint32_t)r.count,
                                     pd.sh_index_offset, (int32_t)pd.sh_vertex_offset, 0);
                }
            }
        }
        vkCmdEndRenderPass(cb);

        // Pass 2: Main PBR Pass (Mustangs-first Early-Z / FPK + 4B Oct Normals + Frustum/Cone Culling)
        VkClearValue clrs[2] = {
            { .color = { .float32 = { g_vk.clear_rgba[0], g_vk.clear_rgba[1], g_vk.clear_rgba[2], g_vk.clear_rgba[3] } } },
            { .depthStencil = { 1.0f, 0 } },
        };
        VkRenderPassBeginInfo prbi = {
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .renderPass = g_vk.main_rp,
            .framebuffer = g_vk.sc_fbs[img_idx],
            .renderArea = { {0, 0}, g_vk.sc_extent },
            .clearValueCount = 2, .pClearValues = clrs,
        };
        vkCmdBeginRenderPass(cb, &prbi, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport pvp = { 0.0f, (float)g_vk.sc_extent.height, (float)g_vk.sc_extent.width, -(float)g_vk.sc_extent.height, 0.0f, 1.0f };
        VkRect2D psc = { {0, 0}, g_vk.sc_extent };
        vkCmdSetViewport(cb, 0, 1, &pvp);
        vkCmdSetScissor(cb, 0, 1, &psc);
        vkCmdBindVertexBuffers(cb, 0, 1, &g_vk.pos_buf, &zero_off);

        int cur_ibuf = -1; // 0 = ibuf16, 1 = ibuf32
        if (g_is_mustang) {
            VkDeviceSize ioff = (VkDeviceSize)nx_slot_off;
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pbr_notex_pip);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.notex_pl, 0, 1, &g_vk.global_sets[slot], 0, NULL);
            vkCmdBindVertexBuffers(cb, 1, 1, &g_vk.notex_inst_buf, &ioff);
            vkCmdBindVertexBuffers(cb, 2, 1, &g_vk.norm_oct_buf, &zero_off);

            VeloInstMat *nx_slice = (VeloInstMat *)(g_vk.notex_inst_mapped + nx_slot_off);
            uint32_t ac = (uint32_t)g_msim.active_cars;
            uint32_t nx_cur = 1u + ac;
            const float *cm = (const float *)g_msim.car_models;

            const int draw_meshes[2] = { 0, 1 };
            for (int di = 0; di < 2; di++) {
                int m = draw_meshes[di];
                VeloMeshDesc md = g_assets.meshes[m];
                for (int p = 0; p < md.prim_count; p++) {
                    VeloPrimDesc pd = g_assets.prims[md.prim_offset + p];
                    int want_ib = pd.use_idx16 ? 0 : 1;
                    if (want_ib != cur_ibuf) {
                        cur_ibuf = want_ib;
                        vkCmdBindIndexBuffer(cb, want_ib == 0 ? g_vk.ibuf16 : g_vk.ibuf32, 0,
                                             want_ib == 0 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
                    }
                    vkCmdPushConstants(cb, g_vk.notex_pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pd.mat), &pd.mat);
                    if (m == 1) {
                        vkCmdDrawIndexed(cb, pd.index_count, 1u, pd.index_offset, (int32_t)pd.vertex_offset, 0);
                        continue;
                    }
                    for (uint32_t ci = 0; ci < pd.cluster_count; ci++) {
                        const VeloCluster *cl = &g_assets.clusters[pd.cluster_offset + ci];
                        uint32_t surv[MUSTANG_MAX_CARS], vis = 0;
                        for (uint32_t k = 0; k < ac; k++) {
                            if (velo_cluster_visible_persp(cl, &cm[k * 16], &frustum, mfu.cam_pos)) surv[vis++] = k;
                        }
                        if (vis == 0) continue;
                        uint32_t first_inst = 1u;
                        if (vis < ac) {
                            if (nx_cur + vis <= VELO_NOTEX_INST_CAP) {
                                first_inst = nx_cur;
                                for (uint32_t j = 0; j < vis; j++) nx_slice[nx_cur++] = nx_slice[1u + surv[j]];
                            } else {
                                vis = ac;
                            }
                        }
                        vkCmdDrawIndexed(cb, cl->index_count, vis, cl->index_offset, (int32_t)pd.vertex_offset, first_inst);
                    }
                }
            }
        } else {
            vkCmdBindVertexBuffers(cb, 2, 1, &g_vk.attr_buf, &zero_off);
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pbr_pip);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pbr_pl, 0, 1, &g_vk.global_sets[slot], 0, NULL);
            VkDescriptorSet last_mat_set = VK_NULL_HANDLE;
            static const int draw_order[VELO_MESH_COUNT] = {
                VELO_MESH_axe, VELO_MESH_log_whole, VELO_MESH_stump,
                VELO_MESH_half_left, VELO_MESH_half_right, VELO_MESH_chip, VELO_MESH_clearing
            };
            for (int di = 0; di < VELO_MESH_COUNT; di++) {
                int m = draw_order[di];
                VeloDrawRange r = g_sim.draw_ranges[m];
                if (r.count <= 0) continue;
                VkDeviceSize ioff = (VkDeviceSize)inst_off + (VkDeviceSize)r.base * sizeof(velo_mat4_t);
                vkCmdBindVertexBuffers(cb, 1, 1, &g_vk.inst_buf, &ioff);
                VeloMeshDesc md = g_assets.meshes[m];
                for (int p = 0; p < md.prim_count; p++) {
                    int pidx = md.prim_offset + p;
                    VeloPrimDesc pd = g_assets.prims[pidx];
                    VkDescriptorSet ms = g_vk.prim_mat_sets[pidx];
                    if (ms != last_mat_set) {
                        last_mat_set = ms;
                        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pbr_pl, 1, 1, &ms, 0, NULL);
                    }
                    int want_ib = pd.use_idx16 ? 0 : 1;
                    if (want_ib != cur_ibuf) {
                        cur_ibuf = want_ib;
                        vkCmdBindIndexBuffer(cb, want_ib == 0 ? g_vk.ibuf16 : g_vk.ibuf32, 0,
                                             want_ib == 0 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
                    }
                    vkCmdPushConstants(cb, g_vk.pbr_pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pd.mat), &pd.mat);
                    vkCmdDrawIndexed(cb, pd.index_count, (uint32_t)r.count, pd.index_offset, (int32_t)pd.vertex_offset, 0);
                }
            }
        }
        vkCmdEndRenderPass(cb);
        vkEndCommandBuffer(cb);

        VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo subi = {
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .waitSemaphoreCount = 1, .pWaitSemaphores = &g_vk.img_avail_sem[slot],
            .pWaitDstStageMask = &wait_stage,
            .commandBufferCount = 1, .pCommandBuffers = &cb,
            .signalSemaphoreCount = 1, .pSignalSemaphores = &g_vk.rend_done_sem[slot],
        };
        vkQueueSubmit(g_vk.queue, 1, &subi, g_vk.in_flight_fence[slot]);

        VkPresentInfoKHR pi = {
            .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
            .waitSemaphoreCount = 1, .pWaitSemaphores = &g_vk.rend_done_sem[slot],
            .swapchainCount = 1, .pSwapchains = &g_vk.swapchain,
            .pImageIndices = &img_idx,
        };
        VkResult pres = vkQueuePresentKHR(g_vk.queue, &pi);
        if (pres == VK_ERROR_OUT_OF_DATE_KHR || pres == VK_SUBOPTIMAL_KHR) {
            destroy_swapchain();
            create_swapchain_and_pbr_pipe();
        }
    }
    return NULL;
}

// ---------------- JNI Exports ----------------
JNIEXPORT void JNICALL Java_com_gameme_logcutter_velo_VeloActivity_nativeInit(
    JNIEnv *env, jclass cls, jobject assetMgr, jboolean autoBench, jboolean isMustang) {
    (void)cls;
    pthread_mutex_lock(&g_lock);
    g_asset_mgr = AAssetManager_fromJava(env, assetMgr);
    if (!g_thread_started) {
        velo_lc_init(&g_lc);
        g_thread_started = true;
        pthread_create(&g_render_thread, NULL, render_loop, NULL);
    }
    if (isMustang) { g_is_mustang = true; velo_lc_post_cmd(&g_lc, VELO_CMD_START_BENCH); }
    else if (autoBench) { velo_lc_post_cmd(&g_lc, VELO_CMD_START_BENCH); }
    atomic_store_explicit(&g_lc_dirty, 1, memory_order_release);
    pthread_mutex_unlock(&g_lock);
}

JNIEXPORT void JNICALL Java_com_gameme_logcutter_velo_VeloActivity_nativeSetSurface(
    JNIEnv *env, jclass cls, jobject surface, jint w, jint h) {
    (void)cls;
    ANativeWindow *win = ANativeWindow_fromSurface(env, surface);
    pthread_mutex_lock(&g_lock);
    void *superseded = velo_lc_on_set_surface(&g_lc, win, (int)w, (int)h);
    if (superseded) ANativeWindow_release((ANativeWindow *)superseded);
    atomic_store_explicit(&g_lc_dirty, 1, memory_order_release);
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
}

JNIEXPORT void JNICALL Java_com_gameme_logcutter_velo_VeloActivity_nativeClearSurface(
    JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    pthread_mutex_lock(&g_lock);
    void *dropped = velo_lc_on_clear_surface(&g_lc);
    if (dropped) ANativeWindow_release((ANativeWindow *)dropped);
    atomic_store_explicit(&g_lc_dirty, 1, memory_order_release);
    pthread_cond_broadcast(&g_cond);
    while (g_lc.surf_state == VELO_SURF_LOST) {
        pthread_cond_wait(&g_cond, &g_lock);
    }
    pthread_mutex_unlock(&g_lock);
}

JNIEXPORT void JNICALL Java_com_gameme_logcutter_velo_VeloActivity_nativeTapScene(
    JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    pthread_mutex_lock(&g_lock);
    velo_lc_post_cmd(&g_lc, VELO_CMD_TAP);
    atomic_store_explicit(&g_lc_dirty, 1, memory_order_release);
    pthread_mutex_unlock(&g_lock);
}

JNIEXPORT void JNICALL Java_com_gameme_logcutter_velo_VeloActivity_nativeStartBenchmark(
    JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    pthread_mutex_lock(&g_lock);
    velo_lc_post_cmd(&g_lc, VELO_CMD_START_BENCH);
    atomic_store_explicit(&g_lc_dirty, 1, memory_order_release);
    pthread_mutex_unlock(&g_lock);
}

JNIEXPORT void JNICALL Java_com_gameme_logcutter_velo_VeloActivity_nativeSetEnvTelemetry(
    JNIEnv *env, jclass cls, jint thermal, jfloat batteryPct) {
    (void)env; (void)cls;
    atomic_store_explicit(&g_env_thermal, (int32_t)thermal, memory_order_relaxed);
    atomic_store_explicit(&g_env_battery, (float)batteryPct, memory_order_relaxed);
}

JNIEXPORT jint JNICALL Java_com_gameme_logcutter_velo_VeloActivity_nativeGetMaxRenderPixels(
    JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return (jint)VELO_MAX_RENDER_PIXELS;
}

JNIEXPORT jint JNICALL Java_com_gameme_logcutter_velo_VeloActivity_nativeGetTargetFps(
    JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return (jint)VELO_TARGET_FPS;
}

JNIEXPORT jstring JNICALL Java_com_gameme_logcutter_velo_VeloActivity_nativeGetHudJson(
    JNIEnv *env, jclass cls) {
    (void)cls;
    float cur_ram = atomic_load_explicit(&g_cur_ram, memory_order_relaxed);
    int32_t cur_th = atomic_load_explicit(&g_env_thermal, memory_order_relaxed);
    cJSON *o = cJSON_CreateObject();
    if (g_is_mustang) {
        int pct = (int)fmin(100.0, (g_msim.elapsed / MUSTANG_DURATION_S) * 100.0);
        cJSON_AddNumberToObject(o, "fps", g_msim.hud_fps);
        cJSON_AddNumberToObject(o, "ms", g_msim.hud_ms);
        cJSON_AddNumberToObject(o, "cars", g_msim.active_cars);
        cJSON_AddNumberToObject(o, "tris", g_msim.active_tris);
        cJSON_AddNumberToObject(o, "ram_mb", (double)cur_ram);
        cJSON_AddBoolToObject(o, "is_bench", g_msim.is_bench);
        cJSON_AddBoolToObject(o, "bench_done", g_msim.bench_done);
        cJSON_AddStringToObject(o, "phase", g_msim.phase_label ? g_msim.phase_label : "WARMUP");
        cJSON_AddNumberToObject(o, "pct", pct);
        cJSON_AddNumberToObject(o, "thermal", cur_th);
        cJSON_AddStringToObject(o, "summary", g_msim.summary);
    } else {
        int pct = (int)fmin(100.0, (g_sim.bench_elapsed / VELO_BENCH_DURATION_S) * 100.0);
        cJSON_AddNumberToObject(o, "fps", g_sim.hud_fps);
        cJSON_AddNumberToObject(o, "ms", g_sim.hud_ms);
        cJSON_AddNumberToObject(o, "meshes", g_sim.active_meshes);
        cJSON_AddNumberToObject(o, "ram_mb", (double)cur_ram);
        cJSON_AddNumberToObject(o, "logs_split", g_sim.logs_split);
        cJSON_AddBoolToObject(o, "is_bench", velo_bench_is_active(g_sim.bench_phase));
        cJSON_AddBoolToObject(o, "bench_done", velo_bench_is_done(g_sim.bench_phase));
        cJSON_AddStringToObject(o, "phase", velo_bench_phase_label(g_sim.bench_phase));
        cJSON_AddNumberToObject(o, "pct", pct);
        cJSON_AddNumberToObject(o, "thermal", cur_th);
        cJSON_AddStringToObject(o, "summary", g_sim.summary);
    }
    char *s = cJSON_PrintUnformatted(o);
    jstring ret = (*env)->NewStringUTF(env, s ? s : "{}");
    if (s) cJSON_free(s);
    cJSON_Delete(o);
    return ret;
}
