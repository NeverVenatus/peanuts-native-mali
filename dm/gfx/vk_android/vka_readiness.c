// The readiness check's Vulkan facts (vk_android.h nxhost_vk_readiness): what the device and the driver the game would run on report, for the launcher to compare with
// the host's own needs and the game profile's req rows (android/app Readiness.java; android/README.md "Readiness check"). Its own instance, made and destroyed here, on the
// same driver the replay loads (DM_VK_DRIVER through vka_driver_open, else the system's libvulkan.so) and the same physical device (the first, as vka_dev.c takes).
// PEANUTS: a temporary device checks guest-buffer mapping and is destroyed before the replay's own vka_init. Nothing here decides: the facts are "key=value" lines
// whose keys the profiles' readiness.tsv rows name (dm/games/README.md "Readiness rows"), and a key the driver does not report is simply absent (it reads as missing)
#if defined(__ANDROID__)
#include "vka.h"
#include <dlfcn.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <android/hardware_buffer.h>
#include <linux/dma-buf.h>
#include "vka_fd_alias.h"
#include "../../peanuts/peanuts_memory_probe.h"   // PEANUTS: probe actual guest-buffer remaps (#47)

typedef struct { char *p; int n, at; } outbuf;
static void put(outbuf *o, const char *fmt, ...) {
    if (o->at >= o->n - 1) return;
    va_list ap; va_start(ap, fmt);
    int w = vsnprintf(o->p + o->at, (size_t)(o->n - o->at), fmt, ap);
    va_end(ap);
    if (w > 0) o->at = o->at + w < o->n - 1 ? o->at + w : o->n - 1;
}
static void put_str(outbuf *o, const char *key, const char *s) {   // a driver string on one line: no newline or '=' trouble for the parser (it splits at the first '=')
    char c[512]; size_t i = 0;
    for (; s && s[i] && i + 1 < sizeof c; i++) c[i] = s[i] == '\n' || s[i] == '\r' ? ' ' : s[i];
    c[i] = 0; put(o, "%s=%s\n", key, c);
}
static void put_ver(outbuf *o, const char *key, uint32_t v) { put(o, "%s=%u.%u.%u\n", key, VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v), VK_API_VERSION_PATCH(v)); }

// The extensions a requirement or the report may name; each one present is "ext.<name>=1"
static const char *const k_exts[] = {
    VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_KHR_MAP_MEMORY_2_EXTENSION_NAME, VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME,
    VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME, VK_KHR_ROBUSTNESS_2_EXTENSION_NAME, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME, VK_KHR_INDEX_TYPE_UINT8_EXTENSION_NAME,
    VK_EXT_INDEX_TYPE_UINT8_EXTENSION_NAME, VK_KHR_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME, VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME,
    VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME, VK_EXT_MESH_SHADER_EXTENSION_NAME, VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME, VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME,
    VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME, VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME, VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME, "VK_QCOM_queue_perf_hint",
    VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME, "VK_ANDROID_external_memory_android_hardware_buffer",
};

// Formats whose sparse residency decides how large sparse texture arrays are made (vka_tex.c: a format without it gets a dense image, capped by DM_VK_SPARSE_RES dense_mb=)
static const struct { const char *name; VkFormat f; } k_sparse_fmt[] = {
    {"rgba8", VK_FORMAT_R8G8B8A8_UNORM}, {"rgba16f", VK_FORMAT_R16G16B16A16_SFLOAT}, {"bc1", VK_FORMAT_BC1_RGBA_UNORM_BLOCK}, {"bc6h", VK_FORMAT_BC6H_UFLOAT_BLOCK},
    {"bc7", VK_FORMAT_BC7_UNORM_BLOCK}, {"astc4x4", VK_FORMAT_ASTC_4x4_UNORM_BLOCK}, {"astc8x8", VK_FORMAT_ASTC_8x8_UNORM_BLOCK},
};

// PEANUTS: a temporary device probes guest-buffer remaps, including advertised support (#47), and the exported-alias fallback.
// Unadvertised placed maps remain supported (vka_dev.c vka_placed_probe: Qualcomm 512.863).
static int placed_memory_probe(PFN_vkGetInstanceProcAddr gipa, VkInstance inst, VkPhysicalDevice pd, int map2_ext, int fd_ext, int host_ext, int advertised, outbuf *o, int *fd_alias) {   // [MALI-EXT] host_ext: VK_EXT_external_memory_host probe (stock Mali)
#define I(f) PFN_##f f = (PFN_##f)gipa(inst, #f);
    I(vkCreateDevice) I(vkGetDeviceProcAddr) I(vkGetPhysicalDeviceMemoryProperties)
    I(vkGetPhysicalDeviceFeatures2)
#undef I
    if (!vkCreateDevice || !vkGetDeviceProcAddr || !vkGetPhysicalDeviceMemoryProperties) { put(o, "memory.placedUsable=0\nmemory.placedProbe=missing device entry points\n"); return 0; }   // PEANUTS
    float prio = 1; VkDeviceQueueCreateInfo q = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0, .queueCount = 1, .pQueuePriorities = &prio};
    const char *exts[4]; uint32_t next = 0;   // PEANUTS: enable placed maps when advertised
    if (map2_ext) exts[next++] = VK_KHR_MAP_MEMORY_2_EXTENSION_NAME;
    if (fd_ext) exts[next++] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
    if (host_ext) exts[next++] = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    if (advertised) exts[next++] = VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME;   // PEANUTS
    VkPhysicalDeviceMapMemoryPlacedFeaturesEXT placed = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT};   // PEANUTS
    VkPhysicalDeviceBufferDeviceAddressFeatures bda = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
    bda.pNext = advertised ? &placed : NULL;   // PEANUTS: query and enable advertised placed-map features
    VkPhysicalDeviceFeatures2 features = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &bda};
    if (vkGetPhysicalDeviceFeatures2) vkGetPhysicalDeviceFeatures2(pd, &features);
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &bda, .queueCreateInfoCount = 1, .pQueueCreateInfos = &q,
                             .enabledExtensionCount = next, .ppEnabledExtensionNames = exts};
    VkDevice dev; if (vkCreateDevice(pd, &dci, NULL, &dev)) { put(o, "memory.placedUsable=0\nmemory.placedProbe=device creation failed\n"); return 0; }   // PEANUTS: do not pass an untested advertised feature
#define D(f) PFN_##f f = (PFN_##f)vkGetDeviceProcAddr(dev, #f);
    D(vkDestroyDevice)   // PEANUTS: the shared probe loads allocation functions below
#undef D
    PFN_vkMapMemory2KHR map2 = (PFN_vkMapMemory2KHR)vkGetDeviceProcAddr(dev, "vkMapMemory2KHR");
    if (!map2) map2 = (PFN_vkMapMemory2KHR)vkGetDeviceProcAddr(dev, "vkMapMemory2");
    PFN_vkUnmapMemory2KHR unmap2 = (PFN_vkUnmapMemory2KHR)vkGetDeviceProcAddr(dev, "vkUnmapMemory2KHR");
    if (!unmap2) unmap2 = (PFN_vkUnmapMemory2KHR)vkGetDeviceProcAddr(dev, "vkUnmapMemory2");
    int ok = 0;
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    const VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type;   // PEANUTS: selected with the guest-memory preferences below
    put(o, "placed.probe.map2Available=%d\n", map2 && unmap2 ? 1 : 0);
    // PEANUTS begin: use the same guest buffer usage, memory type and remap/readback as launch.
    vka_fns probe = {.vkMapMemory2KHR = map2, .vkUnmapMemory2KHR = unmap2};
#define PROBE_LOAD(fn) probe.fn = (PFN_##fn)vkGetDeviceProcAddr(dev, #fn);
    PROBE_LOAD(vkCreateBuffer) PROBE_LOAD(vkDestroyBuffer) PROBE_LOAD(vkGetBufferMemoryRequirements) PROBE_LOAD(vkBindBufferMemory)
    PROBE_LOAD(vkAllocateMemory) PROBE_LOAD(vkFreeMemory) PROBE_LOAD(vkMapMemory) PROBE_LOAD(vkUnmapMemory)
#undef PROBE_LOAD
    // Match vka_dev.c's cached/device-local preference instead of taking the first host-visible type.
    const VkMemoryPropertyFlags want[] = {hv | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, hv | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, hv};
    type = ~0u;
    for (size_t w = 0; w < sizeof want / sizeof *want && type == ~0u; w++)
        for (uint32_t i = 0; i < mp.memoryTypeCount && type == ~0u; i++) if ((mp.memoryTypes[i].propertyFlags & want[w]) == want[w]) type = i;
    VkPhysicalDeviceMapMemoryPlacedPropertiesEXT pp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_PROPERTIES_EXT};
    PFN_vkGetPhysicalDeviceProperties2 props = (PFN_vkGetPhysicalDeviceProperties2)gipa(inst, "vkGetPhysicalDeviceProperties2");
    if (advertised && props) { VkPhysicalDeviceProperties2 p = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &pp}; props(pd, &p); }
    char why[160] = "placed probe disabled";
    if (!advertised || placed.memoryMapPlaced)
        ok = peanuts_placed_probe(&probe, dev, type, bda.bufferDeviceAddress, pp.minPlacedMemoryMapAlignment, why, sizeof why);
    put(o, "memory.placedUsable=%d\nmemory.placedProbe=%s\n", ok, why);
    // PEANUTS end
    if (!ok && fd_ext && vka_fd_enabled()) {
        vka_fns f = {.vkGetPhysicalDeviceExternalBufferProperties = (PFN_vkGetPhysicalDeviceExternalBufferProperties)gipa(inst, "vkGetPhysicalDeviceExternalBufferProperties")};
#define FD_LOAD(fn) f.fn = (PFN_##fn)vkGetDeviceProcAddr(dev, #fn);
        FD_LOAD(vkCreateBuffer) FD_LOAD(vkDestroyBuffer) FD_LOAD(vkGetBufferMemoryRequirements) FD_LOAD(vkBindBufferMemory)
        FD_LOAD(vkAllocateMemory) FD_LOAD(vkFreeMemory) FD_LOAD(vkMapMemory) FD_LOAD(vkUnmapMemory) FD_LOAD(vkGetMemoryFdKHR)
#undef FD_LOAD
        char why[160]; *fd_alias = vka_fd_probe(&f, pd, dev, &mp, bda.bufferDeviceAddress, why, sizeof why);
        put(o, "memory.fdAlias=%d\nmemory.fdAliasProbe=%s\n", *fd_alias, why);
    }
    if (!ok && host_ext) {
        VkPhysicalDeviceExternalMemoryHostPropertiesEXT hp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
        if (props) { VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &hp}; props(pd, &p2); }
        put(o, "memory.hostPointerAlign=%llu\n", (unsigned long long)hp.minImportedHostPointerAlignment);
        PFN_vkGetMemoryHostPointerPropertiesEXT get_hp = (PFN_vkGetMemoryHostPointerPropertiesEXT)vkGetDeviceProcAddr(dev, "vkGetMemoryHostPointerPropertiesEXT");
        int hp_ok = 0; uint32_t hp_bits = 0; char hp_why[160] = "missing vkGetMemoryHostPointerPropertiesEXT";
        if (get_hp && probe.vkCreateBuffer && probe.vkDestroyBuffer && probe.vkGetBufferMemoryRequirements && probe.vkBindBufferMemory && probe.vkAllocateMemory && probe.vkFreeMemory) {
            size_t sz = 65536;
            void *mem = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mem == MAP_FAILED) {
                snprintf(hp_why, sizeof hp_why, "mmap failed");
            } else {
                VkMemoryHostPointerPropertiesEXT mhp = {VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
                VkResult hr = get_hp(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, mem, &mhp);
                hp_bits = mhp.memoryTypeBits;
                if (hr != VK_SUCCESS || !hp_bits) {
                    snprintf(hp_why, sizeof hp_why, "vkGetMemoryHostPointerPropertiesEXT %d (bits %#x)", hr, hp_bits);
                } else {
                    uint32_t htype = UINT32_MAX;
                    for (uint32_t i = 0; i < mp.memoryTypeCount && htype == UINT32_MAX; i++)
                        if ((hp_bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & hv) == hv) htype = i;
                    if (htype == UINT32_MAX) {
                        for (uint32_t i = 0; i < mp.memoryTypeCount && htype == UINT32_MAX; i++)
                            if (hp_bits & (1u << i)) htype = i;
                    }
                    VkExternalMemoryBufferCreateInfo emb = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
                    VkBufferUsageFlags u = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                           VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | (bda.bufferDeviceAddress ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0);
                    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &emb, .size = sz, .usage = u};
                    VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory dmem = VK_NULL_HANDLE;
                    if ((hr = probe.vkCreateBuffer(dev, &bci, NULL, &buf))) {
                        snprintf(hp_why, sizeof hp_why, "vkCreateBuffer %d", hr);
                    } else if (htype == UINT32_MAX) {
                        snprintf(hp_why, sizeof hp_why, "no matching memoryType in %#x", hp_bits);
                    } else {
                        VkMemoryRequirements mr; probe.vkGetBufferMemoryRequirements(dev, buf, &mr);
                        if (!(mr.memoryTypeBits & (1u << htype))) {
                            snprintf(hp_why, sizeof hp_why, "buffer rejects host type %u (buf bits %#x, host bits %#x)", htype, mr.memoryTypeBits, hp_bits);
                        } else {
                            VkImportMemoryHostPointerInfoEXT imp = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, .pHostPointer = mem};
                            VkMemoryAllocateFlagsInfo af = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .pNext = &imp, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
                            VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = bda.bufferDeviceAddress ? (void *)&af : (void *)&imp, .allocationSize = mr.size, .memoryTypeIndex = htype};
                            if ((hr = probe.vkAllocateMemory(dev, &mai, NULL, &dmem))) {
                                snprintf(hp_why, sizeof hp_why, "vkAllocateMemory %d (type %u)", hr, htype);
                            } else if ((hr = probe.vkBindBufferMemory(dev, buf, dmem, 0))) {
                                snprintf(hp_why, sizeof hp_why, "vkBindBufferMemory %d", hr);
                            } else {
                                hp_ok = 1;
                                snprintf(hp_why, sizeof hp_why, "ok (type %u, flags %#x, align %llu)", htype, mp.memoryTypes[htype].propertyFlags, (unsigned long long)hp.minImportedHostPointerAlignment);
                            }
                        }
                    }
                    if (buf) probe.vkDestroyBuffer(dev, buf, NULL);
                    if (dmem) probe.vkFreeMemory(dev, dmem, NULL);
                }
                munmap(mem, sz);
            }
        }
        put(o, "memory.hostPointerUsable=%d\nmemory.hostPointerTypeBits=%#x\nmemory.hostPointerProbe=%s\n", hp_ok, hp_bits, hp_why);
    }
    if (vkDestroyDevice) vkDestroyDevice(dev, NULL);
    return ok;
}

// PEANUTS (from valhall-native vka_readiness.c): read-only AHardwareBuffer alias probe (DM_VK_MALI_AHB_ALIAS evidence): allocates a BLOB AHardwareBuffer with CPU RARELY
// usage, imports it as a buffer on a temporary device, maps each dmabuf fd (MAP_SHARED and MAP_FIXED + mprotect) and checks GPU <-> CPU coherence through the alias, with a
// SIGSEGV/SIGBUS guard. It only reports (memory.ahbAlias*, memory.ahb.*); the replay decides in vka_dev.c (vka_ahb_probe) and only for DM_VK_MALI_AHB_ALIAS=1
static uint32_t pick_mem_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits, const VkMemoryPropertyFlags *want, size_t nwant, VkMemoryPropertyFlags *out_flags) {
    for (size_t w = 0; w < nwant; w++)
        for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
            if ((bits & (1u << i)) && (mp->memoryTypes[i].propertyFlags & want[w]) == want[w]) {
                if (out_flags) *out_flags = mp->memoryTypes[i].propertyFlags;
                return i;
            }
    if (out_flags) *out_flags = 0;
    return UINT32_MAX;
}

static void dmabuf_sync(int fd, __u64 flags) {
    struct dma_buf_sync s = {.flags = flags};
    (void)ioctl(fd, DMA_BUF_IOCTL_SYNC, &s);
}

static __thread sigjmp_buf g_pjb;
static __thread volatile sig_atomic_t g_parmed, g_psig;
static struct sigaction g_old_segv, g_old_bus;
static int g_psig_installed;

static void probe_sig_handler(int sig, siginfo_t *si, void *uc) {
    if (g_parmed) {
        g_parmed = 0;
        g_psig = sig;
        siglongjmp(g_pjb, sig);
    }
    const struct sigaction *old = (sig == SIGBUS) ? &g_old_bus : &g_old_segv;
    if ((old->sa_flags & SA_SIGINFO) && old->sa_sigaction) {
        old->sa_sigaction(sig, si, uc);
        return;
    }
    if (!(old->sa_flags & SA_SIGINFO) && old->sa_handler && old->sa_handler != SIG_DFL && old->sa_handler != SIG_IGN) {
        old->sa_handler(sig);
        return;
    }
    struct sigaction dfl = {0};
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    sigaction(sig, &dfl, NULL);
    raise(sig);
}

static void probe_sig_install(void) {
    if (g_psig_installed) return;
    struct sigaction sa = {0};
    sa.sa_sigaction = probe_sig_handler;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGSEGV, &sa, &g_old_segv) == 0 && sigaction(SIGBUS, &sa, &g_old_bus) == 0)
        g_psig_installed = 1;
}

static void probe_sig_restore(void) {
    if (!g_psig_installed) return;
    sigaction(SIGSEGV, &g_old_segv, NULL);
    sigaction(SIGBUS, &g_old_bus, NULL);
    g_psig_installed = 0;
}

static int safe_zero_u32(volatile uint32_t *p, size_t nw) {
    int s = sigsetjmp(g_pjb, 1);
    if (s) { g_parmed = 0; return -s; }
    g_parmed = 1;
    for (size_t i = 0; i < nw; i++) p[i] = 0;
    g_parmed = 0;
    return 0;
}

static int safe_write_xor(volatile uint32_t *p, size_t nw, uint32_t key) {
    int s = sigsetjmp(g_pjb, 1);
    if (s) { g_parmed = 0; return -s; }
    g_parmed = 1;
    for (size_t i = 0; i < nw; i++) p[i] = (uint32_t)i ^ key;
    g_parmed = 0;
    return 0;
}

static int safe_verify_eq(volatile uint32_t *p, size_t nw, uint32_t val) {
    int s = sigsetjmp(g_pjb, 1);
    if (s) { g_parmed = 0; return -s; }
    g_parmed = 1;
    int cnt = 0;
    for (size_t i = 0; i < nw; i++) cnt += (p[i] == val);
    g_parmed = 0;
    return cnt;
}

static int safe_rw_xor(volatile uint32_t *p, size_t nw, uint32_t key) {
    int s = sigsetjmp(g_pjb, 1);
    if (s) { g_parmed = 0; return -s; }
    g_parmed = 1;
    for (size_t i = 0; i < nw; i++) p[i] = (uint32_t)i ^ key;
    int ok = 1;
    for (size_t i = 0; i < nw; i++) if (p[i] != ((uint32_t)i ^ key)) { ok = 0; break; }
    g_parmed = 0;
    return ok;
}

// Tests bidirectional GPU<->CPU visibility through an aliased mapping over test_buf; returns 1 when raw (unsynced) CPU reads/writes are coherent with the GPU
static int probe_gpu_coherence(PFN_vkGetDeviceProcAddr gdpa, const VkPhysicalDeviceMemoryProperties *mp, VkDevice dev, uint32_t qf,
                               VkBuffer test_buf, volatile uint32_t *alias_ptr, size_t n, int dmabuf_fd, char *why, size_t whyn) {
    if (!gdpa || !test_buf || !alias_ptr || (n & 3)) { snprintf(why, whyn, "invalid coherence probe arguments"); return 0; }
#define PD(fn) PFN_##fn p_##fn = (PFN_##fn)gdpa(dev, #fn);
    PD(vkGetDeviceQueue) PD(vkCreateCommandPool) PD(vkDestroyCommandPool) PD(vkAllocateCommandBuffers) PD(vkResetCommandBuffer)
    PD(vkBeginCommandBuffer) PD(vkEndCommandBuffer) PD(vkCreateFence) PD(vkDestroyFence) PD(vkWaitForFences) PD(vkResetFences)
    PD(vkCreateBuffer) PD(vkDestroyBuffer) PD(vkGetBufferMemoryRequirements) PD(vkAllocateMemory) PD(vkFreeMemory)
    PD(vkBindBufferMemory) PD(vkMapMemory) PD(vkUnmapMemory) PD(vkCmdFillBuffer) PD(vkCmdCopyBuffer) PD(vkCmdPipelineBarrier) PD(vkQueueSubmit)
#undef PD
    if (!p_vkGetDeviceQueue || !p_vkCreateCommandPool || !p_vkDestroyCommandPool || !p_vkAllocateCommandBuffers || !p_vkResetCommandBuffer ||
        !p_vkBeginCommandBuffer || !p_vkEndCommandBuffer || !p_vkCreateFence || !p_vkDestroyFence || !p_vkWaitForFences || !p_vkResetFences ||
        !p_vkCreateBuffer || !p_vkDestroyBuffer || !p_vkGetBufferMemoryRequirements || !p_vkAllocateMemory || !p_vkFreeMemory ||
        !p_vkBindBufferMemory || !p_vkMapMemory || !p_vkUnmapMemory || !p_vkCmdFillBuffer || !p_vkCmdCopyBuffer || !p_vkCmdPipelineBarrier || !p_vkQueueSubmit) {
        snprintf(why, whyn, "missing command/queue entry points");
        return 0;
    }
    VkQueue q = VK_NULL_HANDLE; p_vkGetDeviceQueue(dev, qf, 0, &q);
    if (!q) { snprintf(why, whyn, "vkGetDeviceQueue returned NULL (qf %u)", qf); return 0; }
    VkBuffer sb = VK_NULL_HANDLE; VkDeviceMemory sm = VK_NULL_HANDLE; void *spv = NULL; volatile uint32_t *sp = NULL;
    VkCommandPool cp = VK_NULL_HANDLE; VkCommandBuffer cb = VK_NULL_HANDLE; VkFence fe = VK_NULL_HANDLE;
    VkResult r = VK_SUCCESS; const char *phase = "init";
    const size_t nw = n / 4;
    int gpu_raw = -1, cpu_raw = -1, gpu_sync = -1, cpu_sync = -1, fault_sig = 0;

    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    phase = "create staging"; if ((r = p_vkCreateBuffer(dev, &bi, NULL, &sb))) goto done;
    VkMemoryRequirements mr = {0}; p_vkGetBufferMemoryRequirements(dev, sb, &mr);
    const VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const VkMemoryPropertyFlags want[2] = {hv | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, hv};
    uint32_t st = pick_mem_type(mp, mr.memoryTypeBits, want, 2, NULL);
    phase = "staging memType"; if (st == UINT32_MAX) { r = VK_ERROR_FEATURE_NOT_PRESENT; goto done; }
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = st};
    phase = "alloc staging"; if ((r = p_vkAllocateMemory(dev, &ai, NULL, &sm))) goto done;
    phase = "bind staging"; if ((r = p_vkBindBufferMemory(dev, sb, sm, 0))) goto done;
    phase = "map staging";
    if ((r = p_vkMapMemory(dev, sm, 0, VK_WHOLE_SIZE, 0, &spv))) goto done;
    if (!spv) { r = VK_ERROR_MEMORY_MAP_FAILED; goto done; }
    sp = (volatile uint32_t *)spv;
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = qf};
    phase = "create pool"; if ((r = p_vkCreateCommandPool(dev, &pi, NULL, &cp))) goto done;
    VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    phase = "alloc cb"; if ((r = p_vkAllocateCommandBuffers(dev, &ca, &cb))) goto done;
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    phase = "create fence"; if ((r = p_vkCreateFence(dev, &fi, NULL, &fe))) goto done;

    // Raw pass 0 (GPU fill -> CPU alias read) and raw pass 1 (CPU alias write -> GPU copy)
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 0) {
            phase = "raw0 zero"; int z = safe_zero_u32(alias_ptr, nw);
            if (z < 0) { fault_sig = -z; goto done; }
        } else {
            phase = "raw1 write"; int w = safe_write_xor(alias_ptr, nw, 0x3c3c5a5au);
            if (w < 0) { fault_sig = -w; goto done; }
            for (size_t i = 0; i < nw; i++) sp[i] = 0;
        }
        VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        p_vkResetCommandBuffer(cb, 0);
        phase = "begin cb"; if ((r = p_vkBeginCommandBuffer(cb, &cbi))) goto done;
        if (pass == 0) p_vkCmdFillBuffer(cb, test_buf, 0, n, 0xa5a5a5a5u);
        else { VkBufferCopy c = {0, 0, n}; p_vkCmdCopyBuffer(cb, test_buf, sb, 1, &c); }
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT};
        p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        phase = "end cb"; if ((r = p_vkEndCommandBuffer(cb))) goto done;
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
        p_vkResetFences(dev, 1, &fe);
        phase = "submit"; if ((r = p_vkQueueSubmit(q, 1, &si, fe))) goto done;
        phase = "wait fence"; if ((r = p_vkWaitForFences(dev, 1, &fe, VK_TRUE, 2000000000ull))) goto done;
        if (pass == 0) {
            phase = "raw0 read"; int cnt = safe_verify_eq(alias_ptr, nw, 0xa5a5a5a5u);
            if (cnt < 0) { fault_sig = -cnt; goto done; }
            gpu_raw = cnt;
        } else {
            int cnt = 0;
            for (size_t i = 0; i < nw; i++) cnt += (sp[i] == ((uint32_t)i ^ 0x3c3c5a5au));
            cpu_raw = cnt;
        }
    }

    // If raw failed and we have a dma-buf fd, check whether explicit DMA_BUF_IOCTL_SYNC restores coherence
    if (dmabuf_fd >= 0 && (gpu_raw != (int)nw || cpu_raw != (int)nw)) {
        for (int pass = 0; pass < 2; pass++) {
            if (pass == 0) {
                dmabuf_sync(dmabuf_fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE);
                phase = "sync0 zero"; int z = safe_zero_u32(alias_ptr, nw);
                dmabuf_sync(dmabuf_fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE);
                if (z < 0) { fault_sig = -z; goto done; }
            } else {
                dmabuf_sync(dmabuf_fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE);
                phase = "sync1 write"; int w = safe_write_xor(alias_ptr, nw, 0x5a5a3c3cu);
                dmabuf_sync(dmabuf_fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE);
                if (w < 0) { fault_sig = -w; goto done; }
                for (size_t i = 0; i < nw; i++) sp[i] = 0;
            }
            VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
            p_vkResetCommandBuffer(cb, 0);
            if ((r = p_vkBeginCommandBuffer(cb, &cbi))) goto done;
            if (pass == 0) p_vkCmdFillBuffer(cb, test_buf, 0, n, 0xa5a5a5a5u);
            else { VkBufferCopy c = {0, 0, n}; p_vkCmdCopyBuffer(cb, test_buf, sb, 1, &c); }
            VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT};
            p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
            if ((r = p_vkEndCommandBuffer(cb))) goto done;
            VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
            p_vkResetFences(dev, 1, &fe);
            if ((r = p_vkQueueSubmit(q, 1, &si, fe)) || (r = p_vkWaitForFences(dev, 1, &fe, VK_TRUE, 2000000000ull))) goto done;
            if (pass == 0) {
                dmabuf_sync(dmabuf_fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
                phase = "sync0 read"; int cnt = safe_verify_eq(alias_ptr, nw, 0xa5a5a5a5u);
                dmabuf_sync(dmabuf_fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
                if (cnt < 0) { fault_sig = -cnt; goto done; }
                gpu_sync = cnt;
            } else {
                int cnt = 0;
                for (size_t i = 0; i < nw; i++) cnt += (sp[i] == ((uint32_t)i ^ 0x5a5a3c3cu));
                cpu_sync = cnt;
            }
        }
    }

done:
    if (fe) p_vkDestroyFence(dev, fe, NULL);
    if (cp) p_vkDestroyCommandPool(dev, cp, NULL);
    if (spv) p_vkUnmapMemory(dev, sm);
    if (sb) p_vkDestroyBuffer(dev, sb, NULL);
    if (sm) p_vkFreeMemory(dev, sm, NULL);
    if (fault_sig) { snprintf(why, whyn, "faulted (sig %d) at %s", fault_sig, phase); return 0; }
    if (r) { snprintf(why, whyn, "failed at %s (%d)", phase, r); return 0; }
    int ok = gpu_raw == (int)nw && cpu_raw == (int)nw;
    if (ok) snprintf(why, whyn, "coherent raw (gpu=%d/%zu cpu=%d/%zu)", gpu_raw, nw, cpu_raw, nw);
    else if (dmabuf_fd >= 0) snprintf(why, whyn, "raw gpu=%d/%zu cpu=%d/%zu; sync gpu=%d/%zu cpu=%d/%zu", gpu_raw, nw, cpu_raw, nw, gpu_sync, nw, cpu_sync, nw);
    else snprintf(why, whyn, "not coherent (gpu=%d/%zu cpu=%d/%zu)", gpu_raw, nw, cpu_raw, nw);
    return ok;
}

typedef struct { int version; int numFds; int numInts; int data[]; } vka_native_handle_t;
typedef const vka_native_handle_t *(*vka_ahb_get_handle_fn)(const AHardwareBuffer *);

static void ahb_probe_one(PFN_vkGetInstanceProcAddr gipa, VkInstance inst, VkPhysicalDevice pd, uint32_t qf, int foreign_ext,
                          vka_ahb_get_handle_fn get_handle, const char *tag, uint64_t cpu_usage, outbuf *o,
                          int *out_ok, int *out_gpu_ok, char *out_summary, size_t out_summary_n) {
    *out_ok = 0; *out_gpu_ok = 0; snprintf(out_summary, out_summary_n, "not run");
    const size_t n = 65536;
    AHardwareBuffer_Desc desc = {
        .width = (uint32_t)n, .height = 1, .layers = 1, .format = AHARDWAREBUFFER_FORMAT_BLOB,
        .usage = AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER | cpu_usage,
    };
    AHardwareBuffer *ahb = NULL;
    int aerr = AHardwareBuffer_allocate(&desc, &ahb);
    if (aerr || !ahb) {
        snprintf(out_summary, out_summary_n, "AHardwareBuffer_allocate failed (%d)", aerr);
        put(o, "memory.ahb.%s.fds=alloc failed (%d)\nmemory.ahb.%s.lock=skipped\nmemory.ahb.%s.mremap=skipped\n", tag, aerr, tag, tag);
        return;
    }
    const vka_native_handle_t *nh = get_handle(ahb);
    if (!nh || nh->version != 12 || nh->numFds < 0 || nh->numFds > 16) {
        snprintf(out_summary, out_summary_n, "invalid AHB native_handle");
        put(o, "memory.ahb.%s.fds=invalid(ver=%d fds=%d)\nmemory.ahb.%s.lock=skipped\nmemory.ahb.%s.mremap=skipped\n",
            tag, nh ? nh->version : -1, nh ? nh->numFds : -1, tag, tag);
        AHardwareBuffer_release(ahb);
        return;
    }

#define I(f) PFN_##f f = (PFN_##f)gipa(inst, #f);
    I(vkCreateDevice) I(vkGetDeviceProcAddr) I(vkGetPhysicalDeviceMemoryProperties) I(vkGetPhysicalDeviceFeatures2)
#undef I
    if (!vkCreateDevice || !vkGetDeviceProcAddr || !vkGetPhysicalDeviceMemoryProperties) {
        AHardwareBuffer_release(ahb);
        snprintf(out_summary, out_summary_n, "missing device entry points");
        return;
    }
    VkPhysicalDeviceBufferDeviceAddressFeatures bda = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
    VkPhysicalDeviceFeatures2 features = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &bda};
    if (vkGetPhysicalDeviceFeatures2) vkGetPhysicalDeviceFeatures2(pd, &features);

    float prio = 1; VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qf, .queueCount = 1, .pQueuePriorities = &prio};
    const char *exts[2]; uint32_t next = 0;
    exts[next++] = VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME;
    if (foreign_ext) exts[next++] = VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME;
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = bda.bufferDeviceAddress ? &bda : NULL, .queueCreateInfoCount = 1,
                              .pQueueCreateInfos = &qci, .enabledExtensionCount = next, .ppEnabledExtensionNames = exts};
    VkDevice dev = VK_NULL_HANDLE; VkResult dr = vkCreateDevice(pd, &dci, NULL, &dev);
    if (dr || !dev) {
        AHardwareBuffer_release(ahb);
        snprintf(out_summary, out_summary_n, "vkCreateDevice failed (%d)", dr);
        return;
    }
    PFN_vkDestroyDevice p_vkDestroyDevice = (PFN_vkDestroyDevice)vkGetDeviceProcAddr(dev, "vkDestroyDevice");
#define D(fn) PFN_##fn p_##fn = (PFN_##fn)vkGetDeviceProcAddr(dev, #fn);
    D(vkCreateBuffer) D(vkDestroyBuffer) D(vkGetBufferMemoryRequirements) D(vkBindBufferMemory)
    D(vkAllocateMemory) D(vkFreeMemory) D(vkGetAndroidHardwareBufferPropertiesANDROID)
#undef D
    VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE;
    VkResult r = VK_SUCCESS; const char *phase = "entry points";
    VkMemoryPropertyFlags mt_flags = 0; uint32_t mt_idx = UINT32_MAX, bits = 0;
    VkAndroidHardwareBufferPropertiesANDROID ap = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};

    if (!p_vkCreateBuffer || !p_vkDestroyBuffer || !p_vkGetBufferMemoryRequirements || !p_vkBindBufferMemory ||
        !p_vkAllocateMemory || !p_vkFreeMemory || !p_vkGetAndroidHardwareBufferPropertiesANDROID) {
        r = VK_ERROR_EXTENSION_NOT_PRESENT; goto done;
    }
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    VkExternalMemoryBufferCreateInfo eci = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &eci, .size = n, .usage = vka_guest_usage(bda.bufferDeviceAddress), .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    phase = "create buffer"; if ((r = p_vkCreateBuffer(dev, &bi, NULL, &buf))) goto done;
    VkMemoryRequirements mr = {0}; p_vkGetBufferMemoryRequirements(dev, buf, &mr);
    phase = "ahb props"; if ((r = p_vkGetAndroidHardwareBufferPropertiesANDROID(dev, ahb, &ap))) goto done;
    bits = ap.memoryTypeBits & mr.memoryTypeBits;
    const VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const VkMemoryPropertyFlags want[] = {hv | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, hv, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 0};
    mt_idx = pick_mem_type(&mp, bits, want, sizeof want / sizeof *want, &mt_flags);
    phase = "memType"; if (mt_idx == UINT32_MAX) { r = VK_ERROR_FEATURE_NOT_PRESENT; goto done; }
    VkMemoryAllocateFlagsInfo af = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .pNext = bda.bufferDeviceAddress ? &af : NULL, .buffer = buf};
    VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, .pNext = &ded, .buffer = ahb};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &imp, .allocationSize = ap.allocationSize, .memoryTypeIndex = mt_idx};
    phase = "alloc import"; if ((r = p_vkAllocateMemory(dev, &ai, NULL, &mem))) goto done;
    phase = "bind"; if ((r = p_vkBindBufferMemory(dev, buf, mem, 0))) goto done;

    // 1) Inspect all native_handle fds (up to 4) and test MAP_SHARED / MAP_SHARED|MAP_FIXED only when fd size >= n
    put(o, "memory.ahb.%s.fds=numFds:%d numInts:%d mt:%u(flags:%#x bits:%#x alloc:%llu)",
        tag, nh->numFds, nh->numInts, mt_idx, (unsigned)mt_flags, (unsigned)bits, (unsigned long long)ap.allocationSize);
    for (int i = 0; i < nh->numFds && i < 4; i++) {
        int fd = nh->data[i];
        int fl = fd >= 0 ? fcntl(fd, F_GETFL) : -1;
        off_t sz = -1;
        if (fd >= 0) {
            off_t cur = lseek(fd, 0, SEEK_CUR);
            off_t end = lseek(fd, 0, SEEK_END);
            if (end >= 0) {
                sz = end;
                (void)lseek(fd, cur >= 0 ? cur : 0, SEEK_SET);
            } else {
                struct stat st;
                if (fstat(fd, &st) == 0) sz = st.st_size;
            }
        }
        char linkp[64], target[96] = "unreadable";
        if (fd >= 0) {
            snprintf(linkp, sizeof linkp, "/proc/self/fd/%d", fd);
            ssize_t rl = readlink(linkp, target, sizeof target - 1);
            if (rl > 0) {
                target[rl] = 0;
                for (ssize_t k = 0; k < rl; k++) if (target[k] == '=' || target[k] == '\n') target[k] = ':';
            }
        }
        if (fd < 0 || sz < (off_t)n) {
            put(o, " [fd%d=%d fl=%#x sz=%lld link=%s skipped(small)]", i, fd, fl, (long long)sz, target);
            continue;
        }
        void *m0 = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        int e0 = m0 == MAP_FAILED ? errno : 0;
        if (m0 != MAP_FAILED) munmap(m0, n);
        void *at = mmap(NULL, n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        void *mf = (at != MAP_FAILED) ? mmap(at, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0) : MAP_FAILED;
        int ef = mf == MAP_FAILED ? errno : (mf != at ? EINVAL : 0);
        int f_mp = 0, f_gpu = 0; char f_why[128] = "";
        if (mf != MAP_FAILED && mf == at) {
            f_mp = mprotect((char *)mf + 4096, 4096, PROT_READ) == 0 && mprotect((char *)mf + 4096, 4096, PROT_READ | PROT_WRITE) == 0;
            f_gpu = probe_gpu_coherence(vkGetDeviceProcAddr, &mp, dev, qf, buf, (volatile uint32_t *)mf, n, fd, f_why, sizeof f_why);
            if (f_mp && !*out_ok) {
                *out_ok = 1; *out_gpu_ok = f_gpu;
                snprintf(out_summary, out_summary_n, "%s fd[%d] ok=1 mprotect=%d gpuCoherent=%d gpu: %s", tag, i, f_mp, f_gpu, f_why);
            }
        }
        if (at != MAP_FAILED) munmap(at, n);
        put(o, " [fd%d=%d fl=%#x sz=%lld link=%s m0=%d/%d mf=%d/%d mp=%d gpu=%d %s]",
            i, fd, fl, (long long)sz, target, m0 != MAP_FAILED, e0, mf == at, ef, f_mp, f_gpu, f_why);
    }
    put(o, "\n");

done:
    if (buf && p_vkDestroyBuffer) p_vkDestroyBuffer(dev, buf, NULL);
    if (mem && p_vkFreeMemory) p_vkFreeMemory(dev, mem, NULL);
    if (p_vkDestroyDevice) p_vkDestroyDevice(dev, NULL);
    AHardwareBuffer_release(ahb);
    if (r) {
        snprintf(out_summary, out_summary_n, "%s failed at %s (%d)", tag, phase, r);
        put(o, "memory.ahb.%s.error=failed at %s (%d)\n", tag, phase, r);
    }
}

static void ahb_alias_probe(PFN_vkGetInstanceProcAddr gipa, VkInstance inst, VkPhysicalDevice pd, uint32_t qf, int ahb_ext, int foreign_ext, outbuf *o) {
    if (!ahb_ext) {
        put(o, "memory.ahbAlias=0\nmemory.ahbGpuCoherent=0\nmemory.ahbProbe=missing VK_ANDROID_external_memory_android_hardware_buffer\n");
        return;
    }
    vka_ahb_get_handle_fn get_handle = (vka_ahb_get_handle_fn)dlsym(RTLD_DEFAULT, "AHardwareBuffer_getNativeHandle");
    if (!get_handle) {
        void *la = dlopen("libandroid.so", RTLD_LAZY | RTLD_LOCAL);
        if (la) get_handle = (vka_ahb_get_handle_fn)dlsym(la, "AHardwareBuffer_getNativeHandle");
    }
    if (!get_handle) {
        put(o, "memory.ahbAlias=0\nmemory.ahbGpuCoherent=0\nmemory.ahbProbe=missing AHardwareBuffer_getNativeHandle\n");
        return;
    }
    int ok1 = 0, g1 = 0;
    char s1[256] = "";
    ahb_probe_one(gipa, inst, pd, qf, foreign_ext, get_handle, "rarely",
                  AHARDWAREBUFFER_USAGE_CPU_READ_RARELY | AHARDWAREBUFFER_USAGE_CPU_WRITE_RARELY, o, &ok1, &g1, s1, sizeof s1);
    put(o, "memory.ahbAlias=%d\nmemory.ahbGpuCoherent=%d\nmemory.ahbProbe=%s\n", ok1, ok1 && g1, s1);
}

__attribute__((visibility("default"))) int nxhost_vk_readiness(char *buf, int n) {
    if (!buf || n < 64) return -1;
    outbuf o = {buf, n, 0}; buf[0] = 0;
    void *lib = vka_driver_open();   // the custom driver when DM_VK_DRIVER names one (opened once per process: the replay gets the same library)
    if (!lib) lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    PFN_vkGetInstanceProcAddr gipa = lib ? (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr") : NULL;
    if (!gipa) { put(&o, "error=no Vulkan library (libvulkan.so)\n"); return 1; }
    put_str(&o, "driver.custom", vka_driver_tag() ? vka_driver_tag() : "");
#define G(f) PFN_##f f = (PFN_##f)gipa(NULL, #f);
    G(vkCreateInstance) G(vkEnumerateInstanceVersion)
#undef G
    uint32_t api = VK_API_VERSION_1_0; if (vkEnumerateInstanceVersion) vkEnumerateInstanceVersion(&api);
    put_ver(&o, "vk.instance", api);
    if (!vkCreateInstance) { put(&o, "error=no vkCreateInstance\n"); return 1; }
    VkApplicationInfo ai = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "nxnative readiness", .pEngineName = "nxnative",
                            .apiVersion = api >= VK_API_VERSION_1_3 ? VK_API_VERSION_1_3 : api >= VK_API_VERSION_1_1 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai};
    VkInstance inst; VkResult r = vkCreateInstance(&ici, NULL, &inst);
    if (r) { put(&o, "error=vkCreateInstance returned %d\n", r); return 1; }
#define I(f) PFN_##f f = (PFN_##f)gipa(inst, #f);
    I(vkDestroyInstance) I(vkEnumeratePhysicalDevices) I(vkGetPhysicalDeviceProperties) I(vkGetPhysicalDeviceProperties2) I(vkGetPhysicalDeviceFeatures2)
    I(vkGetPhysicalDeviceMemoryProperties) I(vkGetPhysicalDeviceQueueFamilyProperties) I(vkEnumerateDeviceExtensionProperties)
    I(vkGetPhysicalDeviceImageFormatProperties) I(vkGetPhysicalDeviceSparseImageFormatProperties) I(vkGetPhysicalDeviceFormatProperties)
#undef I
    uint32_t npd = 1; VkPhysicalDevice pd = VK_NULL_HANDLE;
    if (!vkEnumeratePhysicalDevices || vkEnumeratePhysicalDevices(inst, &npd, &pd) < 0 || !npd || !pd) {
        put(&o, "error=no Vulkan physical device\n"); if (vkDestroyInstance) vkDestroyInstance(inst, NULL); return 1; }
    VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(pd, &p);
    put_str(&o, "gpu.name", p.deviceName);
    put(&o, "gpu.vendor=%#x\ngpu.device=%#x\ndriver.version=%#x\n", p.vendorID, p.deviceID, p.driverVersion);
    put_ver(&o, "vk.api", p.apiVersion);
    const int v11 = p.apiVersion >= VK_API_VERSION_1_1, v12 = p.apiVersion >= VK_API_VERSION_1_2, v13 = p.apiVersion >= VK_API_VERSION_1_3;

    // Extensions
    uint32_t nde = 0; vkEnumerateDeviceExtensionProperties(pd, NULL, &nde, NULL);
    VkExtensionProperties *de = calloc(nde ? nde : 1, sizeof *de); vkEnumerateDeviceExtensionProperties(pd, NULL, &nde, de);
    int mesh = 0, placed = 0, map2_ext = 0, fd_ext = 0, host_ext = 0, push_ext = 0, ahb_ext = 0, foreign_ext = 0;
    int tl12_ext = 0, il12_ext = 0, drvp_ext = 0, dyn13_ext = 0, eds1_ext = 0, eds2_ext = 0;
    for (uint32_t i = 0; i < nde; i++) {
        if (!strcmp(de[i].extensionName, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME)) push_ext = 1;
        if (!strcmp(de[i].extensionName, VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME)) ahb_ext = 1;
        if (!strcmp(de[i].extensionName, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME)) foreign_ext = 1;
        if (!strcmp(de[i].extensionName, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME)) tl12_ext = 1;
        if (!strcmp(de[i].extensionName, VK_KHR_IMAGELESS_FRAMEBUFFER_EXTENSION_NAME)) il12_ext = 1;
        if (!strcmp(de[i].extensionName, VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME)) drvp_ext = 1;
        if (!strcmp(de[i].extensionName, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME)) dyn13_ext = 1;
        if (!strcmp(de[i].extensionName, VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME)) eds1_ext = 1;
        if (!strcmp(de[i].extensionName, VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME)) eds2_ext = 1;
    }
    for (size_t k = 0; k < sizeof k_exts / sizeof *k_exts; k++)
        for (uint32_t i = 0; i < nde; i++) if (!strcmp(de[i].extensionName, k_exts[k])) {
            put(&o, "ext.%s=1\n", k_exts[k]);
            if (!strcmp(k_exts[k], VK_EXT_MESH_SHADER_EXTENSION_NAME)) mesh = 1;
            if (!strcmp(k_exts[k], VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME)) placed = 1;
            if (!strcmp(k_exts[k], VK_KHR_MAP_MEMORY_2_EXTENSION_NAME)) map2_ext = 1;
            if (!strcmp(k_exts[k], VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME)) fd_ext = 1;
            if (!strcmp(k_exts[k], VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME)) host_ext = 1;
            break;
        }
    put(&o, "ext.count=%u\n", nde);
    free(de);
    uint32_t ahb_qf = 0;   // PEANUTS: the same first graphics + compute family as the queue section below, for the AHB probe's temporary device
    { uint32_t n2 = 0; vkGetPhysicalDeviceQueueFamilyProperties(pd, &n2, NULL);
      VkQueueFamilyProperties *q2 = calloc(n2 ? n2 : 1, sizeof *q2); vkGetPhysicalDeviceQueueFamilyProperties(pd, &n2, q2);
      for (uint32_t i = 0; i < n2; i++) if ((q2[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) { ahb_qf = i; break; }
      free(q2); }
    // Placed maps the driver has but does not advertise count as present (the replay uses them the same way: vka_dev.c)
    int fd_alias = 0, placed_ok = placed_memory_probe(gipa, inst, pd, map2_ext, fd_ext, host_ext, placed, &o, &fd_alias);   // PEANUTS: probe advertised drivers too
    int placed_hidden = !placed && placed_ok;   // PEANUTS
    if (placed_hidden) put(&o, "ext.%s=1\next.%s=1\nplaced.unadvertised=1\n", VK_KHR_MAP_MEMORY_2_EXTENSION_NAME, VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME);
    if (!placed_ok && !fd_alias && (VKA_ENV("DM_VK_MALI_AHB_ALIAS", 0) || VKA_ENV("DM_VK_MALI_AHB_PROBE", 0))) ahb_alias_probe(gipa, inst, pd, ahb_qf, ahb_ext, foreign_ext, &o);   // PEANUTS: evidence for DM_VK_MALI_AHB_ALIAS (vka_dev.c)

    // Driver identity (1.2 core) and the 1.1 / 1.3 properties the requirements may name
    int drv_id = 0, arm_major = 0, arm_minor = 0;
    if ((v12 || drvp_ext) && vkGetPhysicalDeviceProperties2) {
        VkPhysicalDeviceVulkan13Properties p13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
        VkPhysicalDeviceVulkan11Properties p11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES, .pNext = v13 ? &p13 : NULL};
        VkPhysicalDeviceMeshShaderPropertiesEXT pms = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT, .pNext = &p11};
        VkPhysicalDeviceDriverProperties pdr = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES, .pNext = mesh ? (void *)&pms : (void *)&p11};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &pdr};
        vkGetPhysicalDeviceProperties2(pd, &p2);
        drv_id = (int)pdr.driverID;
        put(&o, "driver.id=%d\n", (int)pdr.driverID);
        put_str(&o, "driver.name", pdr.driverName); put_str(&o, "driver.info", pdr.driverInfo);
        put(&o, "driver.conformance=%u.%u.%u.%u\n", pdr.conformanceVersion.major, pdr.conformanceVersion.minor, pdr.conformanceVersion.subminor, pdr.conformanceVersion.patch);
        put(&o, "driver.kind=%s\n", drv_id == VK_DRIVER_ID_MESA_PANVK ? "panvk" : drv_id == VK_DRIVER_ID_ARM_PROPRIETARY ? "arm-prop" : "other");
        if (drv_id == VK_DRIVER_ID_ARM_PROPRIETARY) {
            const char *rp = pdr.driverInfo;
            while (*rp) {
                if (*rp == 'r' && rp[1] >= '0' && rp[1] <= '9') {
                    char *ep = NULL; long maj = strtol(rp + 1, &ep, 10);
                    if (ep && *ep == 'p' && ep[1] >= '0' && ep[1] <= '9') { arm_major = (int)maj; arm_minor = (int)strtol(ep + 1, NULL, 10); break; }
                }
                rp++;
            }
        }
        put(&o, "driver.armMajor=%d\ndriver.armMinor=%d\n", arm_major, arm_minor);
        put(&o, "limit.subgroupSize=%u\nlimit.subgroupStages=%#x\n", p11.subgroupSize, p11.subgroupSupportedStages);
        if (v13) put(&o, "limit.minSubgroupSize=%u\nlimit.maxSubgroupSize=%u\n", p13.minSubgroupSize, p13.maxSubgroupSize);
        if (mesh) put(&o, "limit.maxMeshSharedMemorySize=%u\nlimit.maxTaskSharedMemorySize=%u\n", pms.maxMeshSharedMemorySize, pms.maxTaskSharedMemorySize);
    }
    const VkPhysicalDeviceLimits *L = &p.limits;
    put(&o, "limit.maxComputeSharedMemorySize=%u\nlimit.maxImageDimension2D=%u\nlimit.maxImageArrayLayers=%u\nlimit.maxStorageBufferRange=%u\n"
            "limit.maxPerStageDescriptorSampledImages=%u\nlimit.maxPerStageDescriptorStorageImages=%u\nlimit.maxBoundDescriptorSets=%u\nlimit.maxMemoryAllocationCount=%u\n"
            "limit.sparseAddressSpaceMiB=%llu\n",
        L->maxComputeSharedMemorySize, L->maxImageDimension2D, L->maxImageArrayLayers, L->maxStorageBufferRange, L->maxPerStageDescriptorSampledImages,
        L->maxPerStageDescriptorStorageImages, L->maxBoundDescriptorSets, L->maxMemoryAllocationCount, (unsigned long long)(L->sparseAddressSpaceSize >> 20));

    // Features: core 1.0 by name, then the 1.2 / 1.3 ones the replay requires or uses, and the extensions' own
    VkPhysicalDeviceMeshShaderFeaturesEXT fms = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT};
    VkPhysicalDeviceMapMemoryPlacedFeaturesEXT fmp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT};
    VkPhysicalDeviceTimelineSemaphoreFeatures ftl12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    VkPhysicalDeviceImagelessFramebufferFeatures fil12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGELESS_FRAMEBUFFER_FEATURES};
    VkPhysicalDeviceDynamicRenderingFeatures fdyn13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES};
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT feds1 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT};
    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT feds2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT};
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan11Features f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    void *chain = NULL;   // only the structures this device's version and extensions define
#define LINK(on, st) if (on) { (st).pNext = chain; chain = &(st); }
    LINK(mesh, fms) LINK(placed, fmp) LINK(tl12_ext, ftl12) LINK(il12_ext, fil12) LINK(dyn13_ext, fdyn13)
    LINK(eds1_ext, feds1) LINK(eds2_ext, feds2) LINK(v13, f13) LINK(v12, f12) LINK(v12, f11)
#undef LINK
    f2.pNext = chain;
    if (vkGetPhysicalDeviceFeatures2) vkGetPhysicalDeviceFeatures2(pd, &f2);
    const VkPhysicalDeviceFeatures *F = &f2.features;
#define B(name, v) put(&o, "feature." name "=%d\n", (v) ? 1 : 0);
    B("geometryShader", F->geometryShader) B("tessellationShader", F->tessellationShader) B("textureCompressionBC", F->textureCompressionBC)
    B("textureCompressionASTC_LDR", F->textureCompressionASTC_LDR) B("textureCompressionETC2", F->textureCompressionETC2) B("shaderInt64", F->shaderInt64)
    B("shaderInt16", F->shaderInt16) B("shaderFloat64", F->shaderFloat64) B("shaderStorageImageReadWithoutFormat", F->shaderStorageImageReadWithoutFormat)
    B("shaderStorageImageWriteWithoutFormat", F->shaderStorageImageWriteWithoutFormat) B("shaderStorageImageExtendedFormats", F->shaderStorageImageExtendedFormats)
    B("shaderImageGatherExtended", F->shaderImageGatherExtended) B("dualSrcBlend", F->dualSrcBlend) B("logicOp", F->logicOp) B("depthClamp", F->depthClamp)
    B("fillModeNonSolid", F->fillModeNonSolid) B("multiViewport", F->multiViewport) B("imageCubeArray", F->imageCubeArray) B("independentBlend", F->independentBlend)
    B("sparseBinding", F->sparseBinding) B("sparseResidencyBuffer", F->sparseResidencyBuffer) B("sparseResidencyImage2D", F->sparseResidencyImage2D)
    B("sparseResidencyImage3D", F->sparseResidencyImage3D) B("sparseResidencyAliased", F->sparseResidencyAliased)
    if (v12) {
        B("shaderDrawParameters", f11.shaderDrawParameters) B("storageBuffer16BitAccess", f11.storageBuffer16BitAccess)
        B("timelineSemaphore", f12.timelineSemaphore) B("bufferDeviceAddress", f12.bufferDeviceAddress) B("runtimeDescriptorArray", f12.runtimeDescriptorArray)
        B("descriptorBindingPartiallyBound", f12.descriptorBindingPartiallyBound) B("descriptorBindingSampledImageUpdateAfterBind", f12.descriptorBindingSampledImageUpdateAfterBind)
        B("shaderFloat16", f12.shaderFloat16) B("storageBuffer8BitAccess", f12.storageBuffer8BitAccess) B("scalarBlockLayout", f12.scalarBlockLayout)
        B("drawIndirectCount", f12.drawIndirectCount)
    }
    if (v13) { B("dynamicRendering", f13.dynamicRendering) B("synchronization2", f13.synchronization2) B("subgroupSizeControl", f13.subgroupSizeControl) }
    if (placed) B("memoryMapPlaced", fmp.memoryMapPlaced)
    if (placed_hidden) B("memoryMapPlaced", 1)
    if (mesh) { B("meshShader", fms.meshShader) B("taskShader", fms.taskShader) }
#undef B

    // Queues: the replay's one queue is the first family with graphics and compute (vka_dev.c); sparse binds go to the same queue
    uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
    VkQueueFamilyProperties *qp = calloc(nq ? nq : 1, sizeof *qp); vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qp);
    uint32_t qf = UINT32_MAX; for (uint32_t i = 0; i < nq && qf == UINT32_MAX; i++) if ((qp[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) qf = i;
    int qsparse = qf < nq && (qp[qf].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT);
    put(&o, "queue.graphicsCompute=%d\nqueue.sparseBinding=%d\n", qf != UINT32_MAX, qsparse);
    free(qp);
    // Sparse residency images as the replay takes them (vka_dev.c V.sparse_res): binding, 2D residency, the standard block shape, strict non-resident reads, on the queue
    const VkPhysicalDeviceSparseProperties *sp = &p.sparseProperties;
    put(&o, "sparse.standard2DBlockShape=%d\nsparse.nonResidentStrict=%d\n", sp->residencyStandard2DBlockShape ? 1 : 0, sp->residencyNonResidentStrict ? 1 : 0);
    int sres = F->sparseBinding && F->sparseResidencyImage2D && sp->residencyStandard2DBlockShape && sp->residencyNonResidentStrict && qsparse;
    put(&o, "sparse.residencyImages=%d\n", sres ? 1 : 0);
    // Per format: can a sparse residency 2D array image be made (sampled, uploaded to), as vka_tex.c asks before it makes one
    for (size_t k = 0; k < sizeof k_sparse_fmt / sizeof *k_sparse_fmt; k++) {
        VkFormat f = k_sparse_fmt[k].f; VkFormatProperties fp = {0};
        if (vkGetPhysicalDeviceFormatProperties) vkGetPhysicalDeviceFormatProperties(pd, f, &fp);
        put(&o, "format.%s=%d\n", k_sparse_fmt[k].name, (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_DST_BIT) ? 1 : 0);
        uint32_t ns = 0;
        if (sres && vkGetPhysicalDeviceImageFormatProperties && vkGetPhysicalDeviceSparseImageFormatProperties) {
            VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT; VkImageFormatProperties ip;
            if (!vkGetPhysicalDeviceImageFormatProperties(pd, f, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, u, VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT, &ip))
                vkGetPhysicalDeviceSparseImageFormatProperties(pd, f, VK_IMAGE_TYPE_2D, VK_SAMPLE_COUNT_1_BIT, u, VK_IMAGE_TILING_OPTIMAL, &ns, NULL);
        }
        put(&o, "sparse.format.%s=%d\n", k_sparse_fmt[k].name, ns ? 1 : 0);
    }
    // Memory: the device-local heaps (on a phone, the system's RAM the GPU shares)
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    uint64_t local = 0; for (uint32_t i = 0; i < mp.memoryHeapCount; i++) if (mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) local += mp.memoryHeaps[i].size;
    put(&o, "memory.deviceLocalMiB=%llu\n", (unsigned long long)(local >> 20));
    put(&o, "memory.typeCount=%u\n", mp.memoryTypeCount);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        put(&o, "memory.type.%u=flags=%#x,heap=%u\n", i, mp.memoryTypes[i].propertyFlags, mp.memoryTypes[i].heapIndex);
    { const char *me = getenv("DM_VK_MALI_STAGING");
      int ms = (me && *me) ? (atoi(me) > 0 || !strcmp(me, "true")) : (!placed_ok && !fd_alias && (drv_id == VK_DRIVER_ID_ARM_PROPRIETARY || drv_id == VK_DRIVER_ID_MESA_PANVK));
      put(&o, "memory.maliStaging=%d\n", ms ? 1 : 0); }
    { int has_tl = v12 ? (f12.timelineSemaphore != 0) : (tl12_ext && ftl12.timelineSemaphore);
      int has_eds = v13 || (eds1_ext && feds1.extendedDynamicState && eds2_ext && feds2.extendedDynamicState2);
      int has_il = v12 ? (f12.imagelessFramebuffer != 0) : (il12_ext && fil12.imagelessFramebuffer);
      int has_dyn = v13 ? (f13.dynamicRendering != 0) : (dyn13_ext && fdyn13.dynamicRendering);
      int has_hc = 0; for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((mp.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) == (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) has_hc = 1;
      const char *init_why = !v11 ? "Vulkan < 1.1" : !has_tl ? "missing timelineSemaphore" : !has_eds ? "missing extendedDynamicState 1+2" : "ok";
      const char *pol = drv_id == VK_DRIVER_ID_MESA_PANVK ? (push_ext && has_hc ? "Performance" : "Balanced")
                      : drv_id == VK_DRIVER_ID_ARM_PROPRIETARY ? ((push_ext && has_hc && (arm_major == 0 || arm_major >= 48) && v13) ? "Performance" : (push_ext && v12) ? "Balanced" : "Compatibility")
                      : "N/A";
      put(&o, "feature.imagelessFramebuffer=%d\nfeature.extendedDynamicState=%d\n", has_il ? 1 : 0, has_eds ? 1 : 0);
      put(&o, "mali.initCheck=%d\nmali.initReason=%s\nmali.policy=%s\n", !strcmp(init_why, "ok") ? 1 : 0, init_why, pol);
      (void)has_dyn; }
    vkDestroyInstance(inst, NULL);
    return 0;
}
#endif
