// Frame generation in the present (Lossless Scaling's LSFG, ported from Eden in dm/gfx/vk_android/lsfg, GPL-3.0-or-later): the present thread hands each game frame here
// before it presents it (vka_fg_frame, one call in vka_present.c present_main). The frame's picture (the window texture's crop) is copied into the chain's input, the shared
// passes run, and the generated frames between the previous game frame and this one are written to images of their own, which the present shows before the game frame,
// each held for an equal share of the game's measured frame interval (display timing). The work is one command buffer per game frame on the replay's queue: it waits for the
// frame's own timeline value as the present does, and the presents after it read the outputs in queue order behind a full barrier. Off by default; the user's own
// Lossless.dll (the launcher finds it and passes DM_LSFG_DLL) is read once. Without NX_LSFG (a build without the GPL folder) every call reports "not in this build".
// Settings: DM_LSFG=1, DM_LSFG_MULT=2..4, DM_LSFG_TARGET=0|fps, DM_LSFG_FLOW=0 (auto: the optical flow at the game's own resolution) or 25..100 (%), changed while running by
// nxhost_framegen_set (the launcher's in-game settings)
#if defined(__ANDROID__)
#include "vka.h"
#include "vk_android.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#ifdef NX_LSFG
#include "lsfg/lsfg.h"
#include "vka_fg_pace.h"   // PEANUTS(upstream-candidate): closed-loop pacing math
#endif
#ifdef NX_ZEROFG
#include "vka_zerofg.h"
#ifndef NX_LSFG
#include "lsfg/lsfg.h"
#include "vka_fg_pace.h"
#endif
#endif

void vka_fps_fg_metrics(float fg_gpu_ms, uint64_t real_n, uint64_t gen_n, uint64_t drop_n);

static _Atomic int g_on = -1, g_engine = -1, g_fg_mode = 0, g_mult = 2, g_target, g_flow = 75, g_zfg_mode = 0, g_state, g_show_real = 1;
static char g_reason[256] = "off";
static pthread_mutex_t g_rmu = PTHREAD_MUTEX_INITIALIZER;
static void reason(const char *fmt, const char *a) { pthread_mutex_lock(&g_rmu); snprintf(g_reason, sizeof g_reason, fmt, a); pthread_mutex_unlock(&g_rmu); }

int vka_fg_should_present_real(void) { return atomic_load(&g_show_real); }

static void settings_init(void) {
    int exp = -1;
    if (atomic_load(&g_engine) != -1) return;
    const char *e;
    if ((e = getenv("DM_FG_MODE"))) atomic_store(&g_fg_mode, atoi(e));
    if ((e = getenv("DM_LSFG_MULT"))) atomic_store(&g_mult, atoi(e));
    if ((e = getenv("DM_LSFG_TARGET"))) atomic_store(&g_target, atoi(e));
    if ((e = getenv("DM_LSFG_FLOW"))) atomic_store(&g_flow, atoi(e));
    if ((e = getenv("DM_ZEROFG_MODE"))) atomic_store(&g_zfg_mode, atoi(e));
    const char *eng = getenv("DM_FG_ENGINE");
    int req_eng = (eng && *eng) ? atoi(eng) : 0;
    if (req_eng != 2) req_eng = 0;   // MaliPeanutGPT: ZeroFG (2) or OFF (0) only; LSFG dormant
    atomic_store(&g_on, req_eng > 0 ? 1 : 0);
    atomic_compare_exchange_strong(&g_engine, &exp, req_eng);
}

// PEANUTS: let window display policy observe initialized requested FG state independently of rendering warm-up.
int nxhost_framegen_enabled(void) { settings_init(); return atomic_load(&g_engine) > 0; }

void nxhost_framegen_set(int on, int multiplier, int target_rate, int flow_pct) {
    atomic_store(&g_mult, multiplier < 2 ? 2 : multiplier > 4 ? 4 : multiplier);
    atomic_store(&g_target, target_rate < 0 ? 0 : target_rate);
    atomic_store(&g_flow, flow_pct <= 0 ? 0 : flow_pct < 25 ? 25 : flow_pct > 100 ? 100 : flow_pct);
    atomic_store(&g_on, on ? 1 : 0);
    atomic_store(&g_engine, on ? 2 : 0);
    VLOG("frame generation: %s, x%d, target %d fps, flow %d%%", on ? "on" : "off", atomic_load(&g_mult), atomic_load(&g_target), atomic_load(&g_flow));
}

void nxhost_framegen_set2(int engine, int multiplier, int target_rate, int flow_pct, int zfg_mode) {
    nxhost_framegen_set3(engine, 0, multiplier, target_rate, flow_pct, zfg_mode);
}

void nxhost_framegen_set3(int engine, int fg_mode, int multiplier, int target_rate, int flow_pct, int zfg_mode) {
    if (engine != 2) engine = 0;   // ZeroFG (2) or OFF (0) only; LSFG dormant
    if (fg_mode < 0 || fg_mode > 2) fg_mode = 0;
    atomic_store(&g_fg_mode, fg_mode);
    atomic_store(&g_mult, multiplier < 2 ? 2 : multiplier > 4 ? 4 : multiplier);
    atomic_store(&g_target, target_rate < 0 ? 0 : target_rate);
    atomic_store(&g_flow, flow_pct <= 0 ? 0 : flow_pct < 25 ? 25 : flow_pct > 100 ? 100 : flow_pct);
    atomic_store(&g_zfg_mode, zfg_mode < 0 || zfg_mode > 2 ? 0 : zfg_mode);
    atomic_store(&g_on, engine > 0 ? 1 : 0);
    atomic_store(&g_engine, engine);
    VLOG("frame generation: engine=%d mode=%d x%d target=%d fps zfg_mode=%d", engine, fg_mode, atomic_load(&g_mult), atomic_load(&g_target), atomic_load(&g_zfg_mode));
}

int nxhost_framegen_status(char *buf, int n) {
    settings_init();
    int st = atomic_load(&g_state);
    if (buf && n > 0) { pthread_mutex_lock(&g_rmu); snprintf(buf, (size_t)n, "%s", g_reason); pthread_mutex_unlock(&g_rmu); }
    return st;
}

#ifndef NX_LSFG
int vka_fg_frame(uint64_t serial, const int *crop, double period, uint64_t fence, int format,
                 double acq_s, double game_wait_s, vka_img **gen, double *hold, double *out_period) {   // PEANUTS(upstream-candidate)
    (void)serial; (void)crop; (void)period; (void)fence; (void)format; (void)acq_s; (void)game_wait_s; (void)gen;
    settings_init(); *hold = 0; *out_period = 0;
    if (atomic_load(&g_on) > 0) { atomic_store(&g_state, -1); reason("%s", "not in this build (built without NX_LSFG)"); vka_fps_fg(-1, 1); }
    return 0;
}
#else
enum { NFG = 3 };
static struct {
    int state;                         // 0 not tried, 1 ready (modules loaded), -1 unavailable
    lsfg_modules mods;
    lsfg_chain *chain; VkExtent2D ext; int flow;
    vka_img *out[LSFG_MAX_GENERATIONS]; VkImageView out_view[LSFG_MAX_GENERATIONS];
    VkCommandPool pool; struct { VkCommandBuffer cb; VkFence fence; vka_img *held; } fr[NFG]; unsigned fi;
    lsfg_pacer pacer; uint64_t count; uint32_t warm_streak; size_t prev_ng;   // PEANUTS(upstream-candidate): prev_ng
    double out_period, longer_since;   // the output period the window's frame rate is set for, and since when a longer one is wanted
} F;

static double mono_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void unavailable(const char *why, const char *a) { F.state = -1; reason(why, a); atomic_store(&g_state, -1); VRED("frame generation unavailable: %s", g_reason); }

// The device must have what the shaders use (Float16, StorageImageExtendedFormats, StorageImageWriteWithoutFormat), null descriptors, and storage images of the chain's formats
static int device_ok(void) {
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f12};
    vk.vkGetPhysicalDeviceFeatures2(V.pd, &f2);
    const char *miss = !f12.shaderFloat16 ? "shaderFloat16" : !f2.features.shaderStorageImageExtendedFormats ? "shaderStorageImageExtendedFormats"
                     : !f2.features.shaderStorageImageWriteWithoutFormat ? "shaderStorageImageWriteWithoutFormat" : !V.null_desc ? "null descriptors (robustness2)" : NULL;
    VkFormat fmts[3] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT};
    for (int i = 0; i < 3 && !miss; i++) {
        VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, fmts[i], &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) miss = "storage images of R8, RGBA8 or RGBA16F";
    }
    if (miss) { unavailable("the GPU lacks %s", miss); return 0; }
    return 1;
}

static int load(void) {
    if (F.state) return F.state > 0;
    if (!device_ok()) return 0;
    const char *path = getenv("DM_LSFG_DLL");
    if (!path || !*path) { unavailable("%s", "no Lossless.dll (the launcher looks in Documents/Emulation/bios, Switch2 and the app's files; or pick it in the launcher)"); return 0; }
    uint64_t t0 = now_ns();
    int r = lsfg_dll_load(path, &F.mods);
    if (r) { char b[200]; snprintf(b, sizeof b, "%s: %s", path, lsfg_status_name(r)); unavailable("%s", b); return 0; }
    VLOG("frame generation: %d shaders from %s (%.1f ms)", F.mods.n, path, (now_ns() - t0) / 1e6);
    F.state = 1;
    return 1;
}

static void teardown(void) {
    if (!F.chain && !F.out[0]) return;
    vka_queue_idle();   // (a CPU wait: a gate holding the queue opens, vka_dev.c)
    for (int i = 0; i < NFG; i++) if (F.fr[i].held) { vka_tex_drop(F.fr[i].held); F.fr[i].held = NULL; }
    lsfg_chain_free(F.chain); F.chain = NULL;
    for (int i = 0; i < LSFG_MAX_GENERATIONS; i++) {
        if (F.out_view[i]) vk.vkDestroyImageView(V.dev, F.out_view[i], NULL);
        F.out_view[i] = VK_NULL_HANDLE;
        if (F.out[i]) vka_tex_drop(F.out[i]);   // the last reference: destroyed by vka_tex.c (with the views the present made of it)
        F.out[i] = NULL;
    }
    lsfg_pacer_reset(&F.pacer); F.count = 0; F.warm_streak = 0; F.prev_ng = 0; F.out_period = 0; F.longer_since = 0;   // PEANUTS(upstream-candidate)
}

// An output as a vka_img, so the present shows it as it shows the window texture (blit or the rotated copy) and keeps it alive while it reads it
static vka_img *out_new_fmt(VkExtent2D e, int i, VkFormat fmt, VkImageView *view) {
    vka_img *im = calloc(1, sizeof *im);
    if (!im) return NULL;
    im->serial = 0xF6000000ull + (uint64_t)i; im->refs = 1; im->inited = 1; im->gpu_owned = 1;
    im->f = (vka_fmt){fmt, fmt, 0, 0, 4, 1, 1};
    im->d.target = NVN_TEXTURE_TARGET_2D; im->d.width = e.width; im->d.height = e.height;
    im->usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    im->aspect = VK_IMAGE_ASPECT_COLOR_BIT; im->w = e.width; im->h = e.height; im->depth = im->layers = im->levels = im->samples = 1;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = im->f.vk, .extent = {e.width, e.height, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = im->usage};
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &im->img);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetImageMemoryRequirements(V.dev, im->img, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &im->m.dm);   // its own allocation (vka_imem with no block; size 0: not in the image memory stats)
    if (!r) r = vk.vkBindImageMemory(V.dev, im->img, im->m.dm, 0);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = im->img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = im->f.vk, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!r) r = vk.vkCreateImageView(V.dev, &vi, NULL, view);
    if (r) { VRED("frame generation: output image %ux%u: %d", e.width, e.height, r); vka_tex_drop(im); return NULL; }
    return im;
}
static vka_img *out_new(VkExtent2D e, int i, VkImageView *view) { return out_new_fmt(e, i, VK_FORMAT_R8G8B8A8_UNORM, view); }

static VkFormat raw_unorm_twin(VkFormat f) {   // as vka_present.c's
    switch (f) {
    case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return VK_FORMAT_A8B8G8R8_UNORM_PACK32;
    default: return f;
    }
}
// The window texture's own format when it shares an image of another format (vka_tex.c same_shape; vka_present.c present_fmt presents it through a view in that format),
// else VK_FORMAT_UNDEFINED. Fire Emblem Fortune's Weave's RGBA8 window textures can lie over its A2B10G10R10 target's image when that image is still alive at their first
// use: a blit reads the image's format, the chain got the RGBA8 bits as 10:10:10:2, and every generated frame was blue/violet noise while the game's own frames were clean.
static VkFormat own_fmt(const vka_img *im, int format) {
    VkFormat own = raw_unorm_twin(im->f.vk); vka_fmt wf;
    if (!format || !vka_fmt_of(format, &wf)) return VK_FORMAT_UNDEFINED;
    VkFormat w = raw_unorm_twin(wf.vk);
    if (w == own || !(vkfl_has(&im->fl, im->f.vk, w) || vkfl_has(&im->fl, im->f.vk, wf.vk))) return VK_FORMAT_UNDEFINED;
    return w;
}

static int rebuild_now(VkExtent2D e, int flow);
// On the present thread, which the game's thread waits for: the gates' time stands still meanwhile (vka_gate_host_stall), or a GPU wait for the game's next signal
// ran out during the chain's 327 ms and banned its event for the rest of the run
static int rebuild(VkExtent2D e, int flow) { vka_gate_host_stall(1); int ok = rebuild_now(e, flow); vka_gate_host_stall(0); return ok; }
static int rebuild_now(VkExtent2D e, int flow) {
    teardown();
    VkImage imgs[LSFG_MAX_GENERATIONS];
    for (int i = 0; i < LSFG_MAX_GENERATIONS; i++) { if (!(F.out[i] = out_new(e, i, &F.out_view[i]))) { teardown(); return 0; } imgs[i] = F.out[i]->img; }
    uint64_t t0 = now_ns();
    F.chain = lsfg_chain_new(&F.mods, e, flow ? flow / 100.0f : 1.0f, imgs, F.out_view);
    if (!F.chain) { teardown(); return 0; }
    F.ext = e; F.flow = flow;
    VLOG("frame generation: chain for %ux%u made in %.1f ms", e.width, e.height, (now_ns() - t0) / 1e6);
    return 1;
}

// DM_LSFG_DUMP=<n> (live; set it again to another value to dump again): the next n game frames that generate write their chain's images and their generated frames as
// PNGs into the DM_CTL folder (lsfg-<count>-<name>.png), after the frame generation's submission is done; the present waits for it (a diagnostic: the frame hitches).
// RGBA8 as it is, R8 as grey, RGBA16F (motion) channel by channel as grey around 128 scaled to the largest magnitude, logged
static float half_f(uint16_t h) {
    uint32_t s = h >> 15, e = h >> 10 & 31, m = h & 1023; float v = e == 0 ? m / 16777216.0f : e == 31 ? 65504.0f : (1.0f + m / 1024.0f) * (float)(1u << e) / 32768.0f;
    return s ? -v : v;
}
static void fg_dump(unsigned k, uint64_t count, size_t ng) {
    lsfg_dbg_img im[16]; int n = lsfg_chain_debug_images(F.chain, im, 12);
    for (size_t g = 0; g < ng && n < 16; g++) { static const char *gn[3] = {"gen0", "gen1", "gen2"}; im[n++] = (lsfg_dbg_img){F.out[g]->img, F.ext, VK_FORMAT_R8G8B8A8_UNORM, gn[g]}; }
    VkDeviceSize off[16], tot = 0;
    for (int i = 0; i < n; i++) { int bpp = im[i].fmt == VK_FORMAT_R8_UNORM ? 1 : im[i].fmt == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4; off[i] = tot; tot += ((VkDeviceSize)im[i].ext.width * im[i].ext.height * bpp + 255) & ~(VkDeviceSize)255; }
    vk.vkWaitForFences(V.dev, 1, &F.fr[k].fence, VK_TRUE, 2000000000ull);
    VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; void *map = NULL; VkCommandBuffer cb = VK_NULL_HANDLE; VkFence fe = VK_NULL_HANDLE;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = tot, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkResult r = vk.vkCreateBuffer(V.dev, &bi, NULL, &buf);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetBufferMemoryRequirements(V.dev, buf, &mr);
    uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (!r && t == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &mem);
    if (!r) r = vk.vkBindBufferMemory(V.dev, buf, mem, 0);
    if (!r) r = vk.vkMapMemory(V.dev, mem, 0, VK_WHOLE_SIZE, 0, &map);
    static VkCommandBuffer dcb;   // (one for every dump, from the frame generation's pool: the table has no vkFreeCommandBuffers)
    VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = F.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    if (!r && !dcb) r = vk.vkAllocateCommandBuffers(V.dev, &ca, &dcb);
    cb = dcb; if (!r) vk.vkResetCommandBuffer(cb, 0);
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (!r) r = vk.vkCreateFence(V.dev, &fi, NULL, &fe);
    if (!r) {
        VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        vk.vkBeginCommandBuffer(cb, &cbi); vka_barrier(cb);
        for (int i = 0; i < n; i++) { VkBufferImageCopy c = {off[i], 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {im[i].ext.width, im[i].ext.height, 1}}; vk.vkCmdCopyImageToBuffer(cb, im[i].img, VK_IMAGE_LAYOUT_GENERAL, buf, 1, &c); }
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        vk.vkEndCommandBuffer(cb);
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
        pthread_mutex_lock(&V.qmu); r = vk.vkQueueSubmit(V.q, 1, &si, fe); pthread_mutex_unlock(&V.qmu);
        if (!r) r = vk.vkWaitForFences(V.dev, 1, &fe, VK_TRUE, 2000000000ull);
    }
    char line[600]; int o = snprintf(line, sizeof line, "frame generation: dump of game frame %llu (%zu generated, %ux%u, flow %d%%):", (unsigned long long)count, ng, F.ext.width, F.ext.height, F.flow);
    for (int i = 0; !r && i < n; i++) {
        int w = (int)im[i].ext.width, h = (int)im[i].ext.height; uint8_t *rgb = malloc((size_t)w * h * 3); if (!rgb) break;
        const uint8_t *s = (const uint8_t *)map + off[i]; float mx[3] = {0, 0, 0};
        if (im[i].fmt == VK_FORMAT_R16G16B16A16_SFLOAT) {
            const uint16_t *p = (const uint16_t *)s;
            for (size_t q = 0; q < (size_t)w * h; q++) for (int c = 0; c < 3; c++) { float v = fabsf(half_f(p[4 * q + c])); if (v > mx[c] && v < 65504.0f) mx[c] = v; }
            for (size_t q = 0; q < (size_t)w * h; q++) for (int c = 0; c < 3; c++) { float v = mx[c] > 0 ? half_f(p[4 * q + c]) / mx[c] : 0; if (v > 1) v = 1; if (v < -1) v = -1; rgb[3 * q + c] = (uint8_t)(128 + v * 127); }
        } else if (im[i].fmt == VK_FORMAT_R8_UNORM) { for (size_t q = 0; q < (size_t)w * h; q++) rgb[3 * q] = rgb[3 * q + 1] = rgb[3 * q + 2] = s[q]; }
        else { for (size_t q = 0; q < (size_t)w * h; q++) { rgb[3 * q] = s[4 * q]; rgb[3 * q + 1] = s[4 * q + 1]; rgb[3 * q + 2] = s[4 * q + 2]; } }
        char path[1200]; snprintf(path, sizeof path, "%s/lsfg-%llu-%s.png", vka_ctl_dir(), (unsigned long long)count, im[i].name);
        int ok = vka_png_rgb(path, rgb, w, h); free(rgb);
        if (o < (int)sizeof line) o += snprintf(line + o, sizeof line - (size_t)o, " %s %dx%d%s", im[i].name, w, h, ok ? "" : " (not written)");
        if (im[i].fmt == VK_FORMAT_R16G16B16A16_SFLOAT && o < (int)sizeof line) o += snprintf(line + o, sizeof line - (size_t)o, " [max %.3g %.3g %.3g]", mx[0], mx[1], mx[2]);
    }
    if (r) VLOG("frame generation: dump of game frame %llu failed (%d)", (unsigned long long)count, r); else VLOG("%s", line);
    if (fe) vk.vkDestroyFence(V.dev, fe, NULL);
    if (buf) vk.vkDestroyBuffer(V.dev, buf, NULL);
    if (mem) vk.vkFreeMemory(V.dev, mem, NULL);
}

#ifdef NX_ZEROFG
static struct {
    int state;   /* 0 not tried, 1 ready, -1 unavailable */
    int mode, backend;
    VkExtent2D ext;
    VkFormat out_fmt;
    vka_img *in_ring[2], *out[VKA_FG_MAX];
    VkImageView in_view[2], out_view[VKA_FG_MAX];
    int in_idx;
    uint64_t seq, prev_serial;
    uint32_t ctx_seq;
    VkCommandPool pool;
    struct { VkCommandBuffer cb; VkFence fence; VkQueryPool qp; int has_ts; vka_img *held; } fr[NFG];
    unsigned fi;
    lsfg_pacer pacer; uint64_t count; uint32_t warm_streak; size_t prev_ng;
    double out_period, longer_since;
    double last_real_t, next_out_t, dt_ema;
    uint64_t stat_real, stat_gen, stat_drop;
    double gpu_ms_ema;
    PFN_vkCreateQueryPool q_create;
    PFN_vkDestroyQueryPool q_destroy;
    PFN_vkCmdResetQueryPool q_reset;
    PFN_vkCmdWriteTimestamp q_ts;
    PFN_vkGetQueryPoolResults q_res;
    int q_loaded;
} Z;

static void zfg_q_init(void) {
    if (Z.q_loaded) return;
    Z.q_loaded = 1;
    Z.q_create = (PFN_vkCreateQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCreateQueryPool");
    Z.q_destroy = (PFN_vkDestroyQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkDestroyQueryPool");
    Z.q_reset = (PFN_vkCmdResetQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCmdResetQueryPool");
    Z.q_ts = (PFN_vkCmdWriteTimestamp)vk.vkGetDeviceProcAddr(V.dev, "vkCmdWriteTimestamp");
    Z.q_res = (PFN_vkGetQueryPoolResults)vk.vkGetDeviceProcAddr(V.dev, "vkGetQueryPoolResults");
}

static void zfg_unavailable(const char *why) {
    Z.state = -1;
    reason("%s", why);
    atomic_store(&g_state, -1);
    VRED("[mali-diag] fg: engine=ZeroFG avail=0 reason=\"%s\"", why);
}

static void zfg_teardown(void) {
    if (Z.state > 0) Z.state = 0;
    if (!Z.in_ring[0] && !Z.out[0] && !Z.pool) { vka_zfg_destroy(); return; }
    vka_queue_idle();
    for (int i = 0; i < NFG; i++) {
        if (Z.fr[i].held) { vka_tex_drop(Z.fr[i].held); Z.fr[i].held = NULL; }
        if (Z.fr[i].qp && Z.q_destroy) { Z.q_destroy(V.dev, Z.fr[i].qp, NULL); Z.fr[i].qp = VK_NULL_HANDLE; }
        Z.fr[i].has_ts = 0;
    }
    vka_zfg_destroy();
    for (int i = 0; i < 2; i++) {
        if (Z.in_view[i]) vk.vkDestroyImageView(V.dev, Z.in_view[i], NULL);
        Z.in_view[i] = VK_NULL_HANDLE;
        if (Z.in_ring[i]) vka_tex_drop(Z.in_ring[i]);
        Z.in_ring[i] = NULL;
    }
    for (int i = 0; i < VKA_FG_MAX; i++) {
        if (Z.out_view[i]) vk.vkDestroyImageView(V.dev, Z.out_view[i], NULL);
        Z.out_view[i] = VK_NULL_HANDLE;
        if (Z.out[i]) vka_tex_drop(Z.out[i]);
        Z.out[i] = NULL;
    }
    lsfg_pacer_reset(&Z.pacer);
    Z.count = 0; Z.warm_streak = 0; Z.prev_ng = 0; Z.out_period = 0; Z.longer_since = 0;
    Z.seq = 0; Z.in_idx = 0; Z.prev_serial = 0; Z.last_real_t = 0; Z.next_out_t = 0; Z.dt_ema = 0;
    if (Z.state > 0) Z.state = 0;
}

static int zfg_load(int zfg_mode, int zfg_backend) {
    if (Z.state > 0 && Z.mode == zfg_mode && Z.backend == zfg_backend) return 1;
    if (Z.state < 0) return 0;
    zfg_q_init();
    VkFormat req_fmts[4] = {VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_A2B10G10R10_UNORM_PACK32};
    for (int i = 0; i < 4; i++) {
        VkFormatProperties fp = {0};
        vk.vkGetPhysicalDeviceFormatProperties(V.pd, req_fmts[i], &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) ||
            !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
            zfg_unavailable("GPU lacks required storage/sampled image format");
            return 0;
        }
    }
    vka_zfg_init_t zi = {
        .inst = V.inst, .pd = V.pd, .dev = V.dev, .gipa = vka_gipa(),
        .api_version = V.drv.api_version ? V.drv.api_version : VK_API_VERSION_1_3,
        .sync2 = V.sync2, .ext_img_fmt = V.ext_img_fmt, .fp16 = V.fp16, .maint4 = V.maint4,
        .subgroup_size = V.subgroup_size, .subgroup_min = V.subgroup_min, .subgroup_max = V.subgroup_max,
        .subgroup_stages = V.subgroup_stages, .subgroup_ops = V.subgroup_ops,
        .mode = zfg_mode, .backend = zfg_backend,
    };
    char err[160] = {0};
    if (!vka_zfg_create(&zi, err, sizeof err)) {
        zfg_unavailable(err[0] ? err : "ZeroFG initialization failed");
        return 0;
    }
    Z.mode = zfg_mode; Z.backend = zfg_backend; Z.state = 1;
    VLOG("[mali-diag] fg: engine=ZeroFG avail=1 mode=%d backend=%d", zfg_mode, zfg_backend);
    return 1;
}

static int zfg_rebuild(VkExtent2D e, int zfg_mode, int zfg_backend) {
    vka_gate_host_stall(1);
    zfg_teardown();
    int ok = 0;
    if (zfg_load(zfg_mode, zfg_backend)) {
        char err[160] = {0};
        VkFormat out_fmt = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        VkFormatProperties fp10 = {0};
        vk.vkGetPhysicalDeviceFormatProperties(V.pd, out_fmt, &fp10);
        if (!(fp10.optimalTilingFeatures & (VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT)) || VKA_ENV("DM_ZEROFG_RGBA8_OUT", 0))
            out_fmt = VK_FORMAT_R8G8B8A8_UNORM;
        Z.in_ring[0] = out_new(e, 10, &Z.in_view[0]);
        Z.in_ring[1] = out_new(e, 11, &Z.in_view[1]);
        int out_ok = 1;
        for (int i = 0; i < VKA_FG_MAX; i++) {
            Z.out[i] = out_new_fmt(e, 12 + i, out_fmt, &Z.out_view[i]);
            if (!Z.out[i]) out_ok = 0;
        }
        if (Z.in_ring[0] && Z.in_ring[1] && out_ok &&
            vka_zfg_resize(e.width, e.height, VK_FORMAT_R8G8B8A8_UNORM, out_fmt, err, sizeof err)) {
            Z.ext = e; Z.out_fmt = out_fmt;
            ok = 1;
            VLOG("[mali-diag] fg: ZeroFG resize %ux%u out_fmt=%d ok", e.width, e.height, (int)out_fmt);
        } else {
            if (err[0]) VRED("[mali-diag] fg: %s", err);
            zfg_teardown();
        }
    }
    vka_gate_host_stall(0);
    return ok;
}

static int zfg_frame(uint64_t serial, const int *crop, double period, uint64_t fence, int format,
                     double acq_s, double game_wait_s, int fg_mode, int mult, int target, int zfg_mode,
                     vka_img **gen, double *hold, double *out_period) {
    int zfg_backend = VKA_ENV("DM_ZEROFG_BACKEND", 0);
    atomic_store(&g_show_real, 1);
    if (Z.state < 0) { vka_fps_fg(-1, 1); return 0; }
    int nxhost_fps_limit_get(void) __attribute__((weak)), nxhost_fps_decoupled(void) __attribute__((weak));
    { int lim = &nxhost_fps_limit_get ? nxhost_fps_limit_get() : 0; if (lim > 0 && period < 1.0 / lim) period = 1.0 / lim; }
    if (fg_mode == 0 && mult == 2 && target == 0) {
        double want = period / 2.0, tnow = mono_s();
        if (Z.out_period <= 0 || want < Z.out_period - 1e-4) { Z.out_period = want; Z.longer_since = 0; }
        else if (want > Z.out_period + 1e-4) { if (!Z.longer_since) Z.longer_since = tnow; else if (tnow - Z.longer_since >= 2.0) { Z.out_period = want; Z.longer_since = 0; } }
        else Z.longer_since = 0;
        *out_period = Z.out_period;
    } else {
        double t_out = target > 0 ? 1.0 / (double)target : period / (double)(mult < 2 ? 2 : mult > 4 ? 4 : mult);
        uint64_t rns0 = VKA_ENV("DM_VK_FG_REFRESH_CAP", 1) ? vka_refresh_ns() : 0;
        if (rns0) {
            double r_s = (double)rns0 / 1e9;
            if (t_out < r_s) t_out = r_s;
            double n = floor(t_out / r_s + 0.5);
            if (n >= 1.0 && fabs(n * r_s - t_out) <= 0.02 * t_out) t_out = n * r_s;
        }
        Z.out_period = t_out;
        *out_period = t_out;
    }

    vka_img *im = vka_tex_acquire(serial);
    if (!im) return 0;
    int cx = 0, cy = 0, cw = (int)im->w, ch = (int)im->h;
    if (crop && crop[2] > 0 && crop[3] > 0) { cx = crop[0]; cy = crop[1]; cw = crop[2]; ch = crop[3]; }
    if (im->rsc && crop && crop[2] > 0 && crop[3] > 0 && !vka_rs_rect(im, &cx, &cy, &cw, &ch)) { cx = cy = 0; cw = (int)im->w; ch = (int)im->h; }
    VkFormatProperties fp = {0}; vk.vkGetPhysicalDeviceFormatProperties(V.pd, im->f.vk, &fp);
    if (!im->inited || im->aspect != VK_IMAGE_ASPECT_COLOR_BIT || im->f.kind || im->samples != 1 || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) || cw < 64 || ch < 64) {
        vka_tex_drop(im); Z.warm_streak = 0; Z.seq = 0; atomic_store(&g_state, 2); vka_fps_fg(2, 1); return 0;
    }
    VkFormat wv = own_fmt(im, format);
    if (wv && (wv != VK_FORMAT_R8G8B8A8_UNORM || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT) || !(im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT))) {
        vka_tex_drop(im); Z.warm_streak = 0; Z.seq = 0; atomic_store(&g_state, 2); vka_fps_fg(2, 1); return 0;
    }
    VkExtent2D e = {(uint32_t)cw, (uint32_t)ch};
    if (!Z.in_ring[0] || Z.ext.width != e.width || Z.ext.height != e.height || Z.mode != zfg_mode || Z.backend != zfg_backend) {
        if (!zfg_rebuild(e, zfg_mode, zfg_backend)) { vka_tex_drop(im); zfg_unavailable("ZeroFG resize failed"); vka_fps_fg(-1, 1); return 0; }
    }

    Z.pacer.decoupled = &nxhost_fps_decoupled && nxhost_fps_decoupled();
    Z.pacer.min_base = (float)VKA_ENV("DM_LSFG_MIN_FPS", 30);
    uint64_t rns = VKA_ENV("DM_VK_FG_REFRESH_CAP", 1) ? vka_refresh_ns() : 0;
    int frac_mode = (fg_mode != 0 || target > 0 || mult > 2);
    vka_fg_pace_out po = {0};
    size_t ng = 0;
    int capped = 0;
    if (!frac_mode) {
        po = vka_fg_pace_step(&Z.pacer, &Z.count, &Z.warm_streak, 1, 2, target, period, rns, mono_s(), Z.prev_ng, acq_s, game_wait_s);
        ng = po.ng > 1 ? 1 : po.ng;
        if (!ng && target == 0 && !po.capped && Z.seq > 0 && period > 0.0 && period < 0.1) ng = 1;
        capped = po.capped;
    }

    unsigned k = Z.fi++ % NFG;
    if (!Z.fr[k].cb) {
        if (!Z.pool) { VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qf}; vk.vkCreateCommandPool(V.dev, &pi, NULL, &Z.pool); }
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = Z.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
        vk.vkAllocateCommandBuffers(V.dev, &ai, &Z.fr[k].cb); vk.vkCreateFence(V.dev, &fi, NULL, &Z.fr[k].fence);
        if (Z.q_create && V.props.limits.timestampComputeAndGraphics) {
            VkQueryPoolCreateInfo qpi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2};
            Z.q_create(V.dev, &qpi, NULL, &Z.fr[k].qp);
        }
    }
    vk.vkWaitForFences(V.dev, 1, &Z.fr[k].fence, VK_TRUE, UINT64_MAX);
    if (Z.fr[k].has_ts && Z.fr[k].qp && Z.q_res) {
        uint64_t ts[2] = {0, 0};
        if (Z.q_res(V.dev, Z.fr[k].qp, 0, 2, sizeof ts, ts, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && ts[1] > ts[0]) {
            double ms = (double)(ts[1] - ts[0]) * V.props.limits.timestampPeriod / 1e6;
            Z.gpu_ms_ema = Z.gpu_ms_ema > 0.0 ? (Z.gpu_ms_ema * 0.85 + ms * 0.15) : ms;
        }
        Z.fr[k].has_ts = 0;
    }
    if (Z.fr[k].held) { vka_tex_drop(Z.fr[k].held); Z.fr[k].held = NULL; }
    vk.vkResetFences(V.dev, 1, &Z.fr[k].fence);
    VkCommandBuffer cb = Z.fr[k].cb; vk.vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vk.vkBeginCommandBuffer(cb, &bi);
    vka_barrier(cb);

    int cur_slot = Z.in_idx & 1;
    int prev_slot = 1 - cur_slot;
    if (wv) {
        VkImageCopy c = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {cx, cy, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {e.width, e.height, 1}};
        vk.vkCmdCopyImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, Z.in_ring[cur_slot]->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    } else {
        VkImageBlit b = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{cx, cy, 0}, {cx + cw, cy + ch, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {cw, ch, 1}}};
        vk.vkCmdBlitImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, Z.in_ring[cur_slot]->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
    }
    vka_barrier(cb);

    int show_real = 1;
    if (!frac_mode) {
        if (ng > 0 && Z.seq > 0 && serial != Z.prev_serial) {
            vka_zfg_img_t zp = {Z.in_ring[prev_slot]->img, Z.in_view[prev_slot], VK_IMAGE_LAYOUT_GENERAL, VK_FORMAT_R8G8B8A8_UNORM, e.width, e.height, Z.in_ring[prev_slot]->usage, Z.seq};
            vka_zfg_img_t zc = {Z.in_ring[cur_slot]->img, Z.in_view[cur_slot], VK_IMAGE_LAYOUT_GENERAL, VK_FORMAT_R8G8B8A8_UNORM, e.width, e.height, Z.in_ring[cur_slot]->usage, Z.seq + 1};
            vka_zfg_img_t zo = {Z.out[0]->img, Z.out_view[0], VK_IMAGE_LAYOUT_GENERAL, Z.out_fmt, e.width, e.height, Z.out[0]->usage, 0};
            if (Z.fr[k].qp && Z.q_reset && Z.q_ts) {
                Z.q_reset(cb, Z.fr[k].qp, 0, 2);
                Z.q_ts(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, Z.fr[k].qp, 0);
            }
            int did_gen = vka_zfg_interpolate(cb, (Z.ctx_seq++) % 6, &zp, &zc, 0.5f, &zo);
            if (did_gen && Z.fr[k].qp && Z.q_ts) {
                Z.q_ts(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, Z.fr[k].qp, 1);
                Z.fr[k].has_ts = 1;
            }
            if (!did_gen) { ng = 0; Z.stat_drop++; }
        } else {
            ng = 0;
        }
    } else {
        double t_now = mono_s();
        double dt = (Z.last_real_t > 0.0) ? (t_now - Z.last_real_t) : period;
        double T_out = Z.out_period;
        ng = 0;
        if (Z.seq == 0 || serial == Z.prev_serial || Z.last_real_t <= 0.0 || dt <= 0.004 || dt > 0.12) {
            Z.next_out_t = t_now + T_out;
            show_real = 1;
        } else {
            Z.dt_ema = Z.dt_ema > 0.0 ? (Z.dt_ema * 0.7 + dt * 0.3) : dt;
            if (Z.next_out_t < Z.last_real_t) Z.next_out_t = Z.last_real_t + T_out;
            if (Z.next_out_t > t_now + T_out) Z.next_out_t = t_now;
            show_real = 0;
            vka_zfg_img_t zp = {Z.in_ring[prev_slot]->img, Z.in_view[prev_slot], VK_IMAGE_LAYOUT_GENERAL, VK_FORMAT_R8G8B8A8_UNORM, e.width, e.height, Z.in_ring[prev_slot]->usage, Z.seq};
            vka_zfg_img_t zc = {Z.in_ring[cur_slot]->img, Z.in_view[cur_slot], VK_IMAGE_LAYOUT_GENERAL, VK_FORMAT_R8G8B8A8_UNORM, e.width, e.height, Z.in_ring[cur_slot]->usage, Z.seq + 1};
            int ts_started = 0;
            while (Z.next_out_t <= t_now + 0.0005 && ng < VKA_FG_MAX) {
                double ph = (Z.next_out_t - Z.last_real_t) / dt;
                if (ph >= 0.90) {
                    show_real = 1;
                    Z.next_out_t += T_out;
                    break;
                }
                if (ph < 0.05) ph = 0.05;
                if (fg_mode == 1 && Z.gpu_ms_ema > 0.0 && (Z.gpu_ms_ema / 1000.0) * (double)(ng + 1) > T_out * 0.85 && ng > 0) {
                    Z.next_out_t += T_out;
                    continue;
                }
                vka_zfg_img_t zo = {Z.out[ng]->img, Z.out_view[ng], VK_IMAGE_LAYOUT_GENERAL, Z.out_fmt, e.width, e.height, Z.out[ng]->usage, 0};
                if (!ts_started && Z.fr[k].qp && Z.q_reset && Z.q_ts) {
                    Z.q_reset(cb, Z.fr[k].qp, 0, 2);
                    Z.q_ts(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, Z.fr[k].qp, 0);
                    ts_started = 1;
                }
                if (vka_zfg_interpolate(cb, (Z.ctx_seq++) % 6, &zp, &zc, (float)ph, &zo)) {
                    ng++;
                } else {
                    Z.stat_drop++;
                    break;
                }
                Z.next_out_t += T_out;
            }
            if (ts_started && Z.fr[k].qp && Z.q_ts) {
                Z.q_ts(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, Z.fr[k].qp, 1);
                Z.fr[k].has_ts = 1;
            }
            if (ng == 0 && !show_real) show_real = 1;
        }
        Z.last_real_t = t_now;
        po.hold = T_out;
        po.interval = Z.dt_ema > 0.0 ? Z.dt_ema : period;
    }
    atomic_store(&g_show_real, show_real);
    vka_barrier(cb);
    vk.vkEndCommandBuffer(cb);

    VkPipelineStageFlags st = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkTimelineSemaphoreSubmitInfo ti = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, .waitSemaphoreValueCount = 1, .pWaitSemaphoreValues = &fence};
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &ti, .waitSemaphoreCount = fence ? 1 : 0, .pWaitSemaphores = &V.tl, .pWaitDstStageMask = &st,
                       .commandBufferCount = 1, .pCommandBuffers = &cb};
    pthread_mutex_lock(&V.qmu); VkResult r = vka_hung() ? VK_ERROR_DEVICE_LOST : vk.vkQueueSubmit(V.q, 1, &si, Z.fr[k].fence); pthread_mutex_unlock(&V.qmu);
    Z.fr[k].held = im;
    if (r) { ng = 0; Z.stat_drop++; atomic_store(&g_show_real, 1); }
    for (size_t g = 0; g < ng; g++) { gen[g] = Z.out[g]; Z.stat_gen++; }
    if (ng) *hold = po.hold;
    Z.stat_real++;
    Z.seq++;
    Z.in_idx = 1 - Z.in_idx;
    Z.prev_serial = serial;
    Z.prev_ng = ng;
    vka_fps_fg_metrics(Z.gpu_ms_ema > 0.0 ? (float)Z.gpu_ms_ema : -1.0f, Z.stat_real, Z.stat_gen, Z.stat_drop);

    int st2 = (ng || (frac_mode && Z.seq > 1)) ? 1 : 2;
    static int was_capped;
    if (atomic_exchange(&g_state, st2) != st2 || (st2 == 2 && capped != was_capped)) {
        char why[96]; snprintf(why, sizeof why, "on, display %.0f Hz: no refresh left for generated frame", rns ? 1e9 / (double)rns : 0.0);
        reason("%s", st2 == 1 ? "ZeroFG x2 generating" : capped ? why : "ZeroFG warming up");
        static int logged; if (st2 == 1 && !logged) { logged = 1; VLOG("[mali-diag] fg: ZeroFG x2 active (%ux%u, interval %.1f ms)", e.width, e.height, po.interval * 1e3); }
    }
    was_capped = st2 == 2 && capped;
    vka_fps_fg(st2, (int)ng + 1);
    return (int)ng;
}
#endif

int vka_fg_frame(uint64_t serial, const int *crop, double period, uint64_t fence, int format,
                 double acq_s, double game_wait_s, vka_img **gen, double *hold, double *out_period) {   // PEANUTS(upstream-candidate)
    settings_init();
    *hold = 0; *out_period = 0;
    atomic_store(&g_show_real, 1);
    int engine = atomic_load(&g_engine), fg_mode = atomic_load(&g_fg_mode), mult = atomic_load(&g_mult), target = atomic_load(&g_target), flow = atomic_load(&g_flow), zfg_mode = atomic_load(&g_zfg_mode);
    if (engine == 0) {
        if (F.chain) { teardown(); VLOG("frame generation off"); }
#ifdef NX_ZEROFG
        if (Z.in_ring[0] || Z.out[0]) { zfg_teardown(); VLOG("[mali-diag] fg: ZeroFG off"); }
#endif
        if (F.state >= 0) { atomic_store(&g_state, 0); reason("%s", "off"); }
        vka_fps_fg(F.state < 0 ? -1 : 0, 1);
        vka_fps_fg_metrics(-1.0f, 0, 0, 0);
        return 0;
    }
    if (engine == 2) {
        if (F.chain) teardown();
#ifdef NX_ZEROFG
        return zfg_frame(serial, crop, period, fence, format, acq_s, game_wait_s, fg_mode, mult, target, zfg_mode, gen, hold, out_period);
#else
        atomic_store(&g_state, -1); reason("%s", "ZeroFG not in this build"); vka_fps_fg(-1, 1); return 0;
#endif
    }
#ifdef NX_ZEROFG
    if (Z.in_ring[0] || Z.out[0]) zfg_teardown();
#endif
    if (!load()) { vka_fps_fg(-1, 1); return 0; }
    // The game's frame period is never shorter than the host's frame limit allows (hle_fpslock.c): a game that asks for interval 1 (16.7 ms) but is held to 30 fps has two
    // refreshes of a 60 Hz panel a frame, room for one generated frame, and its output rate is 60, not 120. Donkey Kong Bananza's presents ride the host's tick
    // (DM_PRESENT_INTERVAL=display, 8.3 ms at 120 Hz) whatever its limit
    int nxhost_fps_limit_get(void) __attribute__((weak)), nxhost_fps_decoupled(void) __attribute__((weak));
    { int lim = &nxhost_fps_limit_get ? nxhost_fps_limit_get() : 0; if (lim > 0 && period < 1.0 / lim) period = 1.0 / lim; }
    // The window's frame rate: a shorter output period at once, a longer one only after it held for 2 s. DKB switches its own present interval between 1 and 2 (60 and
    // 30 fps) many times a minute, and each switch would change the panel's mode (120 <-> 60 Hz); the generated frames are paced by hold, not by the panel's rate
    double want = target > 0 ? 1.0 / target : period / (mult < 2 ? 2 : mult > 4 ? 4 : mult), tnow = mono_s();
    if (F.out_period <= 0 || want < F.out_period - 1e-4) { F.out_period = want; F.longer_since = 0; }
    else if (want > F.out_period + 1e-4) { if (!F.longer_since) F.longer_since = tnow; else if (tnow - F.longer_since >= 2.0) { F.out_period = want; F.longer_since = 0; } }
    else F.longer_since = 0;
    *out_period = F.out_period;
    vka_img *im = vka_tex_acquire(serial);
    if (!im) return 0;
    int cx = 0, cy = 0, cw = (int)im->w, ch = (int)im->h;
    if (crop && crop[2] > 0 && crop[3] > 0) { cx = crop[0]; cy = crop[1]; cw = crop[2]; ch = crop[3]; }
    if (im->rsc && crop && crop[2] > 0 && crop[3] > 0 && !vka_rs_rect(im, &cx, &cy, &cw, &ch)) { cx = cy = 0; cw = (int)im->w; ch = (int)im->h; }   // PEANUTS: DM_RES_SCALE: the crop in a scaled window texture's pixels (the chain is then made at that size, as the present reads it)
    VkFormatProperties fp = {0}; vk.vkGetPhysicalDeviceFormatProperties(V.pd, im->f.vk, &fp);
    if (!im->inited || im->aspect != VK_IMAGE_ASPECT_COLOR_BIT || im->f.kind || im->samples != 1 || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) || cw <= 0 || ch <= 0) {
        VRED_ONCE("frame generation: window texture serial %llu (format %#x) cannot be copied into the chain: not generating", (unsigned long long)im->serial, im->d.format);
        vka_tex_drop(im); F.warm_streak = 0; atomic_store(&g_state, 2); vka_fps_fg(2, 1); return 0;
    }
    // A window texture over an image of another format: copied bit for bit (both 32-bit formats, one sample) into the RGBA8 input (lsfg_chain.c LSFG_FORMAT), so the chain reads it in its own format.
    // Any other format has no such copy into the input: no frame generated
    VkFormat wv = own_fmt(im, format);
    if (wv && (wv != VK_FORMAT_R8G8B8A8_UNORM || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT) || !(im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT))) {
        VRED_ONCE("frame generation: window texture serial %llu (NVN format %#x, VkFormat %d) shares an image of VkFormat %d (owner serial %llu) and cannot be copied into the chain in its own format: not generating",
                  (unsigned long long)serial, format, wv, im->f.vk, (unsigned long long)im->serial);
        vka_tex_drop(im); F.warm_streak = 0; atomic_store(&g_state, 2); vka_fps_fg(2, 1); return 0;
    }
    if (wv) { static int told; if (!told++) VLOG("frame generation: window texture serial %llu (NVN format %#x, VkFormat %d) shares an image of VkFormat %d (owner serial %llu): copied in its own format",
                                                (unsigned long long)serial, format, wv, im->f.vk, (unsigned long long)im->serial); }
    VkExtent2D e = {(uint32_t)cw, (uint32_t)ch};
    if (!F.chain || F.ext.width != e.width || F.ext.height != e.height || F.flow != flow) {
        if (!rebuild(e, flow)) { vka_tex_drop(im); unavailable("%s", "the frame generation chain could not be made (see the [RED] lines)"); vka_fps_fg(-1, 1); return 0; }
    }
    F.pacer.decoupled = &nxhost_fps_decoupled && nxhost_fps_decoupled();   // the game's speed follows its measured rate (hle_fpslock.c sead_rate), not only held by the limiter
    F.pacer.min_base = (float)VKA_ENV("DM_LSFG_MIN_FPS", 30);   // its floor (live)
    // DM_VK_FG_REFRESH_CAP=0: no cap (a driver whose display timing reports a refresh the panel does not run at)
    uint64_t rns = VKA_ENV("DM_VK_FG_REFRESH_CAP", 1) ? vka_refresh_ns() : 0;
    uint64_t count = F.count;
    // PEANUTS(upstream-candidate): break FIFO/display_timing slowdown feedback loop in vka_fg_pace_step
    vka_fg_pace_out po = vka_fg_pace_step(&F.pacer, &F.count, &F.warm_streak, LSFG_MAX_GENERATIONS, mult, target, period, rns, mono_s(), F.prev_ng, acq_s, game_wait_s);
    int warm = po.warm, capped = po.capped;
    size_t ng = po.ng;
    { static int was_thr, nthr;
      if (po.throttled && (!was_thr || nthr < 4) && nthr < 16) {
          nthr++;
          VLOG("frame generation: display backpressure detected (acq %.1f ms, game wait %.1f ms, smoothed %.1f ms -> %.1f ms, period %.1f ms)",
               acq_s * 1e3, game_wait_s * 1e3, F.pacer.smoothed_interval * 1e3, po.interval * 1e3, period * 1e3);
      }
      was_thr = po.throttled; }

    unsigned k = F.fi++ % NFG;
    if (!F.fr[k].cb) {
        if (!F.pool) { VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qf}; vk.vkCreateCommandPool(V.dev, &pi, NULL, &F.pool); }
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = F.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
        vk.vkAllocateCommandBuffers(V.dev, &ai, &F.fr[k].cb); vk.vkCreateFence(V.dev, &fi, NULL, &F.fr[k].fence);
    }
    vk.vkWaitForFences(V.dev, 1, &F.fr[k].fence, VK_TRUE, UINT64_MAX);
    if (F.fr[k].held) { vka_tex_drop(F.fr[k].held); F.fr[k].held = NULL; }
    vk.vkResetFences(V.dev, 1, &F.fr[k].fence);
    VkCommandBuffer cb = F.fr[k].cb; vk.vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vk.vkBeginCommandBuffer(cb, &bi);
    vka_barrier(cb);   // the replay's writes to the window texture, and the presents still reading the outputs (earlier submissions)
    if (wv) {   // the same rectangle as the blit (1:1, no flip), without the read in the image's format
        VkImageCopy c = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {cx, cy, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {(uint32_t)cw, (uint32_t)ch, 1}};
        vk.vkCmdCopyImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, lsfg_chain_input(F.chain, count), VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    } else {
        VkImageBlit b = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{cx, cy, 0}, {cx + cw, cy + ch, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {cw, ch, 1}}};
        vk.vkCmdBlitImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, lsfg_chain_input(F.chain, count), VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
    }
    if (warm) lsfg_chain_shared(F.chain, cb, count);
    for (size_t g = 0; g < ng; g++) lsfg_chain_generate(F.chain, cb, count, ng, g);
    vka_barrier(cb);   // the outputs for the presents after this
    vk.vkEndCommandBuffer(cb);
    VkPipelineStageFlags st = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkTimelineSemaphoreSubmitInfo ti = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, .waitSemaphoreValueCount = 1, .pWaitSemaphoreValues = &fence};
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &ti, .waitSemaphoreCount = fence ? 1 : 0, .pWaitSemaphores = &V.tl, .pWaitDstStageMask = &st,
                       .commandBufferCount = 1, .pCommandBuffers = &cb};
    pthread_mutex_lock(&V.qmu); VkResult r = vk.vkQueueSubmit(V.q, 1, &si, F.fr[k].fence); pthread_mutex_unlock(&V.qmu);
    F.fr[k].held = im;   // the window texture stays alive until this submission is done
    if (r) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("frame generation submission %d", r); ng = 0; }
    { static int last, left; int d = VKA_ENV("DM_LSFG_DUMP", 0);   // (see fg_dump)
      if (d != last) { last = d; left = d > 0 ? d : 0; }
      if (left > 0 && ng) { left--; fg_dump(k, count, ng); } }
    for (size_t g = 0; g < ng; g++) gen[g] = F.out[g];
    F.prev_ng = ng;   // PEANUTS(upstream-candidate)
    double interval = po.interval;
    if (ng) *hold = po.hold;
    int st2 = ng ? 1 : 2;
    static int was_capped;
    if (atomic_exchange(&g_state, st2) != st2 || (st2 == 2 && capped != was_capped)) {
        char why[96]; snprintf(why, sizeof why, "on, the display runs at %.0f Hz: no refresh left for a generated frame", rns ? 1e9 / (double)rns : 0.0);
        reason("%s", st2 == 1 ? "generating" : capped ? why : "on, waiting for a steady frame rate");
        static int ncap; if (st2 == 2 && capped && ncap++ < 4) VLOG("frame generation: not generating, %s (game frame period %.1f ms, measured %.1f ms)", why + 4, period * 1e3, F.pacer.smoothed_interval * 1e3);
        static int logged; if (st2 == 1 && !logged) { logged = 1; VLOG("frame generation: first %zu generated frame(s), game frame interval %.1f ms", ng, interval * 1e3); }
    }
    was_capped = st2 == 2 && capped;
    vka_fps_fg(st2, (int)ng + 1);
    return (int)ng;
}
#endif
#endif
