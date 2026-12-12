// Optional implementation-dependent CPU alias of exported Vulkan memory. OPAQUE_FD does not promise mmap support: never use this path until the actual device's
// export and bidirectional alias probe passes. The driver's original map stays alive; replacing the guest alias never moves the driver's own mapping.
#pragma once
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <android/hardware_buffer.h>
#include <dlfcn.h>
#include <fcntl.h>

static VkBufferUsageFlags vka_guest_usage(int bda) {
    return VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
           VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
           VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT | (bda ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0);
}

typedef struct {
    VkBuffer buf;
    VkDeviceMemory mem;
    void *mapped;
    VkDeviceSize mapped_size;
    int fd;
    AHardwareBuffer *ahb;
} vka_fd_memory;


static void vka_fd_destroy(vka_fns *f, VkDevice dev, vka_fd_memory *m) {
    if (m->fd >= 0) close(m->fd);
    if (m->mapped) {
        if (m->ahb) munmap(m->mapped, (size_t)m->mapped_size);
        else f->vkUnmapMemory(dev, m->mem);
    }
    if (m->buf) f->vkDestroyBuffer(dev, m->buf, NULL);
    if (m->mem) f->vkFreeMemory(dev, m->mem, NULL);
    if (m->ahb) AHardwareBuffer_release(m->ahb);
    *m = (vka_fd_memory){.fd = -1};
}

static VkResult vka_fd_create(vka_fns *f, VkPhysicalDevice pd, VkDevice dev, const VkPhysicalDeviceMemoryProperties *mp,
                              VkDeviceSize n, int bda, vka_fd_memory *out) {
    *out = (vka_fd_memory){.fd = -1};
    if (!f->vkGetMemoryFdKHR || !f->vkGetPhysicalDeviceExternalBufferProperties) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkPhysicalDeviceExternalBufferInfo qi = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO, .usage = vka_guest_usage(bda),
                                            .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
    VkExternalBufferProperties ep = {VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES}; f->vkGetPhysicalDeviceExternalBufferProperties(pd, &qi, &ep);
    if (!(ep.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT)) return VK_ERROR_FEATURE_NOT_PRESENT;
    VkExternalMemoryBufferCreateInfo ei = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = qi.handleType};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &ei, .size = n, .usage = qi.usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VkResult r = f->vkCreateBuffer(dev, &bi, NULL, &out->buf); if (r) return r;
    VkMemoryRequirements mr; f->vkGetBufferMemoryRequirements(dev, out->buf, &mr);
    uint32_t type = UINT32_MAX; const VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < mp->memoryTypeCount; i++) if ((mr.memoryTypeBits & (1u << i)) && (mp->memoryTypes[i].propertyFlags & hv) == hv) {
        if (type == UINT32_MAX || (mp->memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) type = i;
    }
    if (type == UINT32_MAX) { r = VK_ERROR_FEATURE_NOT_PRESENT; goto fail; }
    VkMemoryAllocateFlagsInfo af = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .pNext = bda ? &af : NULL, .buffer = out->buf};
    VkExportMemoryAllocateInfo ex = {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, .pNext = &ded, .handleTypes = qi.handleType};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &ex, .allocationSize = mr.size, .memoryTypeIndex = type};
    if ((r = f->vkAllocateMemory(dev, &ai, NULL, &out->mem)) || (r = f->vkBindBufferMemory(dev, out->buf, out->mem, 0)) ||
        (r = f->vkMapMemory(dev, out->mem, 0, VK_WHOLE_SIZE, 0, &out->mapped))) goto fail;
    VkMemoryGetFdInfoKHR gi = {VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = out->mem, .handleType = qi.handleType};
    if ((r = f->vkGetMemoryFdKHR(dev, &gi, &out->fd))) goto fail;
    return VK_SUCCESS;
fail:
    vka_fd_destroy(f, dev, out); return r;
}

typedef struct { int version; int numFds; int numInts; int data[]; } vka_ahb_native_handle_t;
typedef const vka_ahb_native_handle_t *(*vka_ahb_native_get_handle_fn)(const AHardwareBuffer *);

static vka_ahb_native_get_handle_fn vka_ahb_get_handle_proc(void) {
    static vka_ahb_native_get_handle_fn fn;
    static int done;
    if (!done) {
        done = 1;
        fn = (vka_ahb_native_get_handle_fn)dlsym(RTLD_DEFAULT, "AHardwareBuffer_getNativeHandle");
        if (!fn) {
            void *la = dlopen("libandroid.so", RTLD_LAZY | RTLD_LOCAL);
            if (la) fn = (vka_ahb_native_get_handle_fn)dlsym(la, "AHardwareBuffer_getNativeHandle");
        }
    }
    return fn;
}

static int vka_ahb_find_fd(AHardwareBuffer *ahb, VkDeviceSize n) {
    vka_ahb_native_get_handle_fn get_handle = vka_ahb_get_handle_proc();
    if (!get_handle) return -1;
    const vka_ahb_native_handle_t *nh = get_handle(ahb);
    if (!nh || nh->version != 12 || nh->numFds <= 0 || nh->numFds > 16) return -1;
    int best = -1;
    for (int i = 0; i < nh->numFds && i < 16; i++) {
        int fd = nh->data[i];
        if (fd < 0) continue;
        off_t sz = -1;
        off_t cur = lseek(fd, 0, SEEK_CUR);
        off_t end = lseek(fd, 0, SEEK_END);
        if (end >= 0) {
            sz = end;
            (void)lseek(fd, cur >= 0 ? cur : 0, SEEK_SET);
        } else {
            struct stat st;
            if (fstat(fd, &st) == 0) sz = st.st_size;
        }
        if (sz < (off_t)n) continue;
        char linkp[64], target[128] = "";
        snprintf(linkp, sizeof linkp, "/proc/self/fd/%d", fd);
        ssize_t rl = readlink(linkp, target, sizeof target - 1);
        if (rl > 0) target[rl] = 0;
        if (strstr(target, "dmabuf")) { best = fd; break; }
        if (best < 0) best = fd;
    }
    return best >= 0 ? dup(best) : -1;
}

static VkResult vka_ahb_create(vka_fns *f, VkPhysicalDevice pd, VkDevice dev, const VkPhysicalDeviceMemoryProperties *mp,
                               VkDeviceSize n, int bda, vka_fd_memory *out) {
    (void)pd;
    *out = (vka_fd_memory){.fd = -1};
    if (!n || n > (VkDeviceSize)UINT32_MAX || !f->vkGetAndroidHardwareBufferPropertiesANDROID)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    AHardwareBuffer_Desc desc = {
        .width = (uint32_t)n, .height = 1, .layers = 1, .format = AHARDWAREBUFFER_FORMAT_BLOB,
        .usage = AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER | AHARDWAREBUFFER_USAGE_CPU_READ_RARELY | AHARDWAREBUFFER_USAGE_CPU_WRITE_RARELY,
    };
    AHardwareBuffer *ahb = NULL;
    if (AHardwareBuffer_allocate(&desc, &ahb) != 0 || !ahb) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    int fd = vka_ahb_find_fd(ahb, n);
    if (fd < 0) { AHardwareBuffer_release(ahb); return VK_ERROR_FEATURE_NOT_PRESENT; }

    VkExternalMemoryBufferCreateInfo ei = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &ei, .size = n,
        .usage = vka_guest_usage(bda), .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VkBuffer buf = VK_NULL_HANDLE;
    VkResult r = f->vkCreateBuffer(dev, &bi, NULL, &buf);
    if (r) { close(fd); AHardwareBuffer_release(ahb); return r; }

    VkMemoryRequirements mr = {0};
    f->vkGetBufferMemoryRequirements(dev, buf, &mr);
    VkAndroidHardwareBufferPropertiesANDROID ap = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    if ((r = f->vkGetAndroidHardwareBufferPropertiesANDROID(dev, ahb, &ap))) {
        close(fd); f->vkDestroyBuffer(dev, buf, NULL); AHardwareBuffer_release(ahb); return r;
    }

    uint32_t bits = ap.memoryTypeBits & mr.memoryTypeBits;
    const VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const VkMemoryPropertyFlags want[] = {hv | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, hv, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 0};
    uint32_t mt = UINT32_MAX;
    for (size_t k = 0; k < sizeof want / sizeof *want && mt == UINT32_MAX; k++)
        for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
            if ((bits >> i & 1) && (mp->memoryTypes[i].propertyFlags & want[k]) == want[k]) { mt = i; break; }
    if (mt == UINT32_MAX) { close(fd); f->vkDestroyBuffer(dev, buf, NULL); AHardwareBuffer_release(ahb); return VK_ERROR_FEATURE_NOT_PRESENT; }

    VkMemoryAllocateFlagsInfo af = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .pNext = bda ? &af : NULL, .buffer = buf};
    VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, .pNext = &ded, .buffer = ahb};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &imp, .allocationSize = ap.allocationSize, .memoryTypeIndex = mt};
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if ((r = f->vkAllocateMemory(dev, &ai, NULL, &mem)) || (r = f->vkBindBufferMemory(dev, buf, mem, 0))) {
        close(fd); f->vkDestroyBuffer(dev, buf, NULL); if (mem) f->vkFreeMemory(dev, mem, NULL); AHardwareBuffer_release(ahb); return r;
    }

    void *mapped = mmap(NULL, (size_t)n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mapped == MAP_FAILED) {
        close(fd); f->vkDestroyBuffer(dev, buf, NULL); f->vkFreeMemory(dev, mem, NULL); AHardwareBuffer_release(ahb);
        return VK_ERROR_MEMORY_MAP_FAILED;
    }
    *out = (vka_fd_memory){.buf = buf, .mem = mem, .mapped = mapped, .mapped_size = n, .fd = fd, .ahb = ahb};
    return VK_SUCCESS;
}


static VkResult vka_alias_create(int mode, vka_fns *f, VkPhysicalDevice pd, VkDevice dev,
                                 const VkPhysicalDeviceMemoryProperties *mp, VkDeviceSize n, int bda, vka_fd_memory *out) {
    return mode == 2 ? vka_ahb_create(f, pd, dev, mp, n, bda, out) : vka_fd_create(f, pd, dev, mp, n, bda, out);
}

// PEANUTS: opt-in on this branch. DM_VK_MALI_AHB_ALIAS=1 (restart; default 0) tries an AHardwareBuffer (BLOB, GPU data buffer + CPU RARELY) dmabuf as the guest pool's alias on a
// driver without placed maps and without a working OPAQUE_FD alias (stock Mali). The probe below must pass first; any failure leaves the Mali staging mode in charge.
// valhall-native's slab allocator is not ported: every pool part is its own AHardwareBuffer
static int vka_ahb_enabled(void) { return VKA_ENV("DM_VK_MALI_AHB_ALIAS", 0) != 0; }

static int vka_ahb_probe(vka_fns *f, VkPhysicalDevice pd, VkDevice dev, const VkPhysicalDeviceMemoryProperties *mp,
                         int bda, char *why, size_t whyn) {
    const size_t n = 65536;
    vka_fd_memory m;
    VkResult r = vka_ahb_create(f, pd, dev, mp, n, bda, &m);
    if (r) { snprintf(why, whyn, "AHardwareBuffer dmabuf alias creation failed (%d)", r); return 0; }
    void *at = mmap(NULL, n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (at == MAP_FAILED) { snprintf(why, whyn, "reservation mmap failed (errno %d)", errno); vka_fd_destroy(f, dev, &m); return 0; }
    void *fx = mmap(at, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, m.fd, 0);
    if (fx != at) {
        snprintf(why, whyn, "mmap(MAP_FIXED) on AHB dmabuf failed (errno %d)", errno);
        munmap(at, n); vka_fd_destroy(f, dev, &m); return 0;
    }
    int prot_ok = mprotect(at, n, PROT_READ) == 0 && mprotect(at, n, PROT_READ | PROT_WRITE) == 0;
    volatile uint32_t *w0 = (volatile uint32_t *)m.mapped;
    volatile uint32_t *w1 = (volatile uint32_t *)at;
    w0[0] = 0x52473535u;
    int cpu_ok = (w1[0] == 0x52473535u);
    munmap(at, n);
    vka_fd_destroy(f, dev, &m);
    if (!prot_ok) { snprintf(why, whyn, "mprotect on AHB dmabuf alias failed"); return 0; }
    if (!cpu_ok) { snprintf(why, whyn, "AHB dmabuf CPU alias mismatch"); return 0; }
    snprintf(why, whyn, "AHardwareBuffer RARELY dmabuf MAP_FIXED+mprotect passed");
    return 1;
}

static int vka_fd_enabled(void) { const char *e = getenv("DM_VK_FD_ALIAS"); return !e || strcmp(e, "0"); }

static int vka_fd_probe(vka_fns *f, VkPhysicalDevice pd, VkDevice dev, const VkPhysicalDeviceMemoryProperties *mp, int bda, char *why, size_t whyn) {
    const size_t n = 65536; vka_fd_memory m; VkResult r = vka_fd_create(f, pd, dev, mp, n, bda, &m);
    if (r) { snprintf(why, whyn, "export allocation failed (%d)", r); return 0; }
    void *at = mmap(NULL, n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); int ok = 0;
    if (at != MAP_FAILED) {
        void *a = mmap(at, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, m.fd, 0);
        if (a != MAP_FAILED) {
            volatile uint32_t *original = m.mapped, *alias = a; ok = 1;
            for (size_t i = 0; i < n / 4; i++) original[i] = (uint32_t)i ^ 0x5eed1234;
            for (size_t i = 0; i < n / 4; i++) if (alias[i] != ((uint32_t)i ^ 0x5eed1234)) { ok = 0; break; }
            for (size_t i = 0; i < n / 4; i++) alias[i] = (uint32_t)i ^ 0xc0ffee00;
            if (mprotect((char *)a + 4096, 4096, PROT_READ) || mprotect((char *)a + 4096, 4096, PROT_READ | PROT_WRITE)) ok = 0;
            for (size_t i = 0; i < n / 4; i++) if (original[i] != ((uint32_t)i ^ 0xc0ffee00) || alias[i] != original[i]) { ok = 0; break; }
            snprintf(why, whyn, "%s bidirectional fixed alias and mprotect", ok ? "passed" : "failed");
        } else snprintf(why, whyn, "exported fd mmap failed (errno %d)", errno);
        munmap(at, n);
    } else snprintf(why, whyn, "alias reservation failed (errno %d)", errno);
    vka_fd_destroy(f, dev, &m); return ok;
}
