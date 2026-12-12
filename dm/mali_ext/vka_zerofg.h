#pragma once
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    VkInstance inst;
    VkPhysicalDevice pd;
    VkDevice dev;
    PFN_vkGetInstanceProcAddr gipa;
    uint32_t api_version;
    int sync2;
    int ext_img_fmt;
    int fp16;
    int maint4;
    uint32_t subgroup_size;
    uint32_t subgroup_min;
    uint32_t subgroup_max;
    uint32_t subgroup_stages;
    uint32_t subgroup_ops;
    int mode;    /* 0 = ReallyZero (DenseFlow), 1 = ZeroLight (RC7+Light), 2 = ZeroFull (RC7) */
    int backend; /* 0 = Auto, 1 = Compat */
} vka_zfg_init_t;

typedef struct {
    VkImage image;
    VkImageView view;
    VkImageLayout layout;
    VkFormat format;
    uint32_t width;
    uint32_t height;
    VkImageUsageFlags usage;
    uint64_t sequence;
} vka_zfg_img_t;

int vka_zfg_create(const vka_zfg_init_t *in, char *err, size_t err_len);
int vka_zfg_resize(uint32_t w, uint32_t h, VkFormat in_fmt, VkFormat out_fmt, char *err, size_t err_len);
int vka_zfg_interpolate(VkCommandBuffer cb, uint32_t ctx_idx,
                        const vka_zfg_img_t *prev, const vka_zfg_img_t *curr,
                        float phase, const vka_zfg_img_t *out);
void vka_zfg_destroy(void);

#ifdef __cplusplus
}
#endif
