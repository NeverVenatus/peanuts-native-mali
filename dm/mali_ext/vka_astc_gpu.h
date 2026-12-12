// SPDX-License-Identifier: MIT
// Standalone GPU ASTC 4x4 LDR compute encoder prototype for ARM Mali (M9C-C)
#ifndef VKA_ASTC_GPU_H
#define VKA_ASTC_GPU_H

#include <stdint.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

// Returns 1 if ASTC 4x4 GPU compute encoding and hardware ASTC_4x4 sampling are supported.
int vka_astc_gpu_supported(void);

// Lazily initializes ASTC 4x4 compute pipeline and layouts (thread-safe). Returns 1 on success.
int vka_astc_gpu_init(void);

// Releases ASTC 4x4 compute pipeline and layouts.
void vka_astc_gpu_destroy(void);

// Records a compute dispatch encoding packed RGBA8 pixels in src_buf[src_off..+src_size]
// into ASTC 4x4 LDR blocks in dst_buf[dst_off..+dst_size], followed by a global
// COMPUTE_SHADER -> TRANSFER | HOST barrier.
// src_stride_px == 0 uses width as stride.
// Offsets must be aligned to V.sb_align (and dst_off is 16-byte aligned).
// Returns 1 on success, 0 on failure.
int vka_astc_gpu_encode_4x4(VkCommandBuffer cb,
                            VkBuffer src_buf, VkDeviceSize src_off, VkDeviceSize src_size,
                            VkBuffer dst_buf, VkDeviceSize dst_off, VkDeviceSize dst_size,
                            uint32_t width, uint32_t height, uint32_t src_stride_px);

// Records a compute dispatch decoding a 2D ASTC_4x4_UNORM_BLOCK VkImageView (in
// VK_IMAGE_LAYOUT_GENERAL) into packed RGBA8 pixels in dst_buf[dst_off..+dst_size],
// followed by a global COMPUTE_SHADER -> TRANSFER | HOST barrier.
// Returns 1 on success, 0 on failure.
int vka_astc_gpu_decode_2d(VkCommandBuffer cb,
                           VkImageView src_astc_unorm_view,
                           VkBuffer dst_buf, VkDeviceSize dst_off, VkDeviceSize dst_size,
                           uint32_t width, uint32_t height);

// Standalone validation (independent software decoder + hardware ASTC sampling + PSNR/SSIM)
// and GPU timestamp benchmark across 64x64..4096x4096.
// Returns 0 if all tests pass, non-zero on failure.
int vka_astc_gpu_selftest(void);

#ifdef __cplusplus
}
#endif

#endif // VKA_ASTC_GPU_H
