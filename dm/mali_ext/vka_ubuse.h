// PEANUTS (ported from SwitchUNative, dm/mali_ext/vka_ubuse.h; opt-in here: DM_VK_EXP_UB_PARTIAL=1): how much of each uniform buffer a shader reads, from its SPIR-V. The translator declares every constant buffer as a block of one array of
// 4096 vec4 (64 KiB); a shader that indexes it only with constants reads elements [0, max + 1) and no more. A draw in an open render pass whose uniform buffer overlaps
// a deferred inline update binds a scratch shadow of that buffer (vka_draw.c ubo_desc), and the shadow was the whole bound range: DOOM Eternal (an inline update before
// most of its 3,600 draws a frame) copied about 160 MiB a frame, half of the replay thread's time. With the bytes read known, the shadow is that many bytes.
// Used by dm/gfx/vk_android/vka_shader.c (vka_shader_make) and vka_draw.c (ubo_desc). Checked on an AYN Odin 2 against 300 of DOOM Eternal's modules (2026-12-03);
// DM_VK_EXP_UB_PARTIAL unset or 0 binds the whole range (this tree's behaviour).
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define VKUB_MAX 16
typedef struct { uint8_t n; uint16_t binding[VKUB_MAX]; uint32_t bytes[VKUB_MAX]; } vkub_tab;   // set 0 uniform buffers read only at constant elements: binding → bytes read

// The bytes of set 0's uniform buffer at binding the shader reads, 0 = not known (the whole bound range is read)
static inline uint32_t vkub_bytes(const vkub_tab *t, uint32_t binding) {
    for (int i = 0; i < t->n; i++) if (t->binding[i] == binding) return t->bytes[i];
    return 0;
}

// Fills t from the module's words: each Uniform-class variable of descriptor set 0 whose block is a struct whose first member is an array, used only as the base of
// access chains whose second index is an OpConstant. Any other use of the variable (a load of the whole block, a chain of one index, a dynamic index, an operand of
// any other instruction, a word equal to its id) leaves it out. Returns the number of entries, -1 on a module it cannot read
static inline int vkub_spv_scan(const uint32_t *w, size_t nw, vkub_tab *t) {
    enum { Name = 5, MemberName = 6, TypeArray = 28, TypeStruct = 30, TypePointer = 32, Constant = 43, Variable = 59, AccessChain = 65, InBoundsAccessChain = 66,
           Decorate = 71, MemberDecorate = 72, Function = 54, StorageUniform = 2, DecArrayStride = 6, DecBinding = 33, DecSet = 34 };
    memset(t, 0, sizeof *t);
    if (nw < 5 || w[0] != 0x07230203u) return -1;
    uint32_t bound = w[3];
    if (!bound || bound > (1u << 22)) return -1;
    uint32_t *info = calloc((size_t)bound * 7, sizeof *info);
    if (!info) return -1;
    // per id: 0 constant value + 1, 1 array length id (TypeArray) + 1 / struct first member + 1 (TypeStruct), 2 pointee type + 1 (Uniform pointers), 3 array stride,
    // 4 binding + 1, 5 set + 1, 6 1 for an array type
    uint32_t *cval = info, *tmem = info + bound, *ptee = info + 2 * (size_t)bound, *stride = info + 3 * (size_t)bound, *bind = info + 4 * (size_t)bound, *dset = info + 5 * (size_t)bound,
             *isarr = info + 6 * (size_t)bound;
    uint32_t vars[64], vptr[64], vmax[64]; uint8_t vbad[64]; int nv = 0;
    size_t i = 5, fn = 0;
    for (; i < nw;) {   // declarations: up to the first function
        uint32_t len = w[i] >> 16, op = w[i] & 0xffff;
        if (!len || len > nw - i) { free(info); return -1; }
        if (op == Function) { fn = i; break; }
        const uint32_t *a = w + i + 1;
        if (op == Constant && len >= 4 && a[1] < bound) cval[a[1]] = a[2] + 1;
        else if (op == TypeArray && len == 4 && a[0] < bound) { tmem[a[0]] = a[2] + 1; isarr[a[0]] = 1; }
        else if (op == TypeStruct && len >= 3 && a[0] < bound) tmem[a[0]] = a[1] + 1;
        else if (op == TypePointer && len == 4 && a[0] < bound && a[1] == StorageUniform) ptee[a[0]] = a[2] + 1;
        else if (op == Decorate && len >= 4 && a[0] < bound) {
            if (a[1] == DecArrayStride) stride[a[0]] = a[2];
            else if (a[1] == DecBinding) bind[a[0]] = a[2] + 1;
            else if (a[1] == DecSet) dset[a[0]] = a[2] + 1;
        } else if (op == Variable && len >= 4 && a[2] == StorageUniform && a[1] < bound && nv < 64) { vars[nv] = a[1]; vptr[nv] = a[0]; vmax[nv] = 0; vbad[nv] = 0; nv++; }
        i += len;
    }
    if (!fn) { free(info); return 0; }
    for (i = fn; i < nw;) {   // the functions: every use of each variable
        uint32_t len = w[i] >> 16, op = w[i] & 0xffff;
        if (!len || len > nw - i) { free(info); return -1; }
        for (int v = 0; v < nv; v++) {
            if (vbad[v]) continue;
            for (uint32_t k = 1; k < len; k++) {
                if (w[i + k] != vars[v]) continue;
                int chain = (op == AccessChain || op == InBoundsAccessChain) && k == 3;
                if (!chain || len < 6) { vbad[v] = 1; break; }   // not the base of a chain of at least two indices
                uint32_t m0 = w[i + 4], ix = w[i + 5];
                if (m0 >= bound || cval[m0] != 1) { vbad[v] = 1; break; }   // not the block's first member (constant 0)
                if (ix >= bound || !cval[ix]) { vbad[v] = 1; break; }   // a dynamic element
                uint32_t e = cval[ix];   // the element's index + 1
                if (e > vmax[v]) vmax[v] = e;
            }
        }
        i += len;
    }
    for (int v = 0; v < nv && t->n < VKUB_MAX; v++) {
        uint32_t id = vars[v], st = vptr[v] < bound ? ptee[vptr[v]] : 0;
        if (vbad[v] || !vmax[v] || !st || dset[id] != 1 || !bind[id]) continue;   // set 0 only (dset holds set + 1)
        uint32_t s = st - 1, arr = s < bound ? tmem[s] : 0;   // the block's first member
        if (!arr || arr - 1 >= bound || !isarr[arr - 1]) continue;   // not an array
        uint32_t a = arr - 1, str = stride[a] ? stride[a] : 16;
        uint64_t bytes = (uint64_t)vmax[v] * str;
        if (bytes > (1u << 20)) continue;
        t->binding[t->n] = (uint16_t)(bind[id] - 1); t->bytes[t->n] = (uint32_t)bytes; t->n++;
    }
    free(info);
    return t->n;
}
