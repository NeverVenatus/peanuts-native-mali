// SPDX-License-Identifier: MIT
// Isolated GPU BCn compute decoder for Mali (M9B-1)
#ifndef VKA_BC_GPU_H
#define VKA_BC_GPU_H

#include <stdint.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

// Returns 1 if nvn_format (0x41..0x50) is supported by the GPU compute decoder on this device.
int vka_bc_gpu_supported(int nvn_format);

// Returns the format-specific uncompressed VkFormat for GPU decode output
// (RGBA8_UNORM/SRGB/SNORM or RGBA16_SFLOAT). Returns VK_FORMAT_UNDEFINED if unsupported.
VkFormat vka_bc_gpu_dst_vkfmt(int nvn_format);

// Initializes compute pipelines lazily (thread-safe). Returns 1 on success, 0 on failure.
int vka_bc_gpu_init(void);

// Releases compute pipelines and layouts.
void vka_bc_gpu_destroy(void);

// Records a compute dispatch decoding packed BCn blocks in src_buf[src_off..+src_size]
// into dst_buf[dst_off..+dst_size], followed by a COMPUTE_SHADER -> TRANSFER/HOST barrier.
// src_off and dst_off must be aligned to V.sb_align.
// Returns 1 on success, 0 on failure (caller should fall back to CPU vka_bc_decode).
int vka_bc_gpu_dispatch(VkCommandBuffer cb, int nvn_format,
                        VkBuffer src_buf, VkDeviceSize src_off, VkDeviceSize src_size,
                        VkBuffer dst_buf, VkDeviceSize dst_off, VkDeviceSize dst_size,
                        uint32_t width, uint32_t height, uint32_t depth,
                        uint32_t row_blocks, uint32_t slice_rows);

// Standalone correctness validation (vs CPU & reference vectors) and CPU/GPU benchmark.
// Returns 0 if all tests pass, non-zero on failure.
int vka_bc_gpu_selftest(void);

#ifdef __cplusplus
}
#endif

#endif // VKA_BC_GPU_H
