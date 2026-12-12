// SPDX-License-Identifier: MIT
// BCn texture CPU decoding bridge for Mali staging
#ifndef VKA_BC_DEC_H
#define VKA_BC_DEC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Returns 1 if nvn_format is a BC format supported for CPU decompression (BC1..BC5, BC6H, BC7)
int vka_bc_is_bcn(int nvn_format);

// Returns 1 if the format is sRGB
int vka_bc_is_srgb(int nvn_format);

// Returns output bytes per pixel (8 for BC6H / RGBA16F, 4 for others / RGBA8, 0 if not supported)
int vka_bc_dst_bpp(int nvn_format);

// Decodes a linear block-compressed image into dst (which must be at least width * height * vka_bc_dst_bpp(nvn_format) bytes).
// Returns 0 on success, non-zero on error.
int vka_bc_decode(int nvn_format, const uint8_t *src, uint8_t *dst, uint32_t width, uint32_t height);

// Alias fallback variant: enforces Khronos BC1_RGB opaque alpha (A=255) and SNORM RGBA8 (alpha=127) when dst_snorm != 0.
int vka_bc_decode_alias(int nvn_format, const uint8_t *src, uint8_t *dst, uint32_t width, uint32_t height, int dst_snorm);

#ifdef __cplusplus
}
#endif

#endif // VKA_BC_DEC_H
