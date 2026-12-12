// nxhost_vk_selftest: the replay end to end without a game. A region of placed guest memory holds a memory pool and a 1280x720 RGBA8 window texture; NVN command records
// written by hand (the hle_nvn.c layout) clear it, clear a scissored square, draw a textured triangle and run a compute dispatch, read texels and the dispatch's output back
// into the pool, signal an event, and the texture is presented every frame. The draw and the dispatch go through the whole draw path: a shader library made here in memory
// (three small shaders written for the library's descriptor ABI, selftest/*.vert / .frag / .comp, not game code), programs, vertex attributes and streams, a uniform buffer,
// a texture and a sampler registered in the pools, the binding walker, set 0, pipelines, the render pass; for the dispatch a storage buffer and the driver segment c0
#if defined(__ANDROID__)
#include "vka.h"
#include "vk_android.h"
#include "vka_capture.h"
#include "vka_bc_dec.h"
#include "vka_bc_alias.h"
#include "vka_selftest_spv.h"
#include "vka_selftest_rt_spv.h"
#include "../nvn/nvn_mtl.h"
#include "../nvn/nvn_dirty.h"
#include "../nvn/dmsh_chain.h"
#include "../nvn/dmsh_chain_vk.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

static uint64_t st_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

void mtl_pso_line(char *out, size_t n);   // vka_pso.c
static uint8_t *rec(uint8_t *p, uint32_t op, const void *a, uint32_t n) {
    op_hdr h = {op, (8 + n + 7) & ~7u}; memcpy(p, &h, 8); if (n) memcpy(p + 8, a, n); memset(p + 8 + n, 0, h.size - 8 - n); return p + h.size;
}
static void hue(double h, float c[4]) {
    double k[3] = {fmod(5 + h * 6, 6), fmod(3 + h * 6, 6), fmod(1 + h * 6, 6)};
    for (int i = 0; i < 3; i++) { double t = k[i] < 4 - k[i] ? k[i] : 4 - k[i]; c[i] = (float)(1 - (t < 1 ? (t > 0 ? t : 0) : 1)); }
    c[3] = 1;
}
static uint32_t rgba8(const float c[4]) { uint32_t v = 0; for (int i = 0; i < 4; i++) v |= (uint32_t)(c[i] * 255 + 0.5f) << (8 * i); return v; }

// ---------- The selftest's own shader library ----------
#define K_VS 0x5e1f7e5700000001ull
#define K_FS 0x5e1f7e5700000002ull
#define K_CS 0x5e1f7e5700000003ull
static const float TINT[4] = {1, 0, 1, 1};   // the fragment shader's c1: a white texel comes out magenta
static uint8_t *lib_make(size_t *size) {
    enum { NE = 3, NB = 6, NM = 3 };
    size_t eo = DMSH_VK_HEADER_SIZE, bo = eo + NE * DMSH_VK_ENTRY_SIZE, mo = bo + NB * DMSH_VK_BIND_SIZE, blo = (mo + NM * DMSH_VK_MOD_SIZE + 15) & ~(size_t)15;
    size_t m0 = 0, m1 = (m0 + sizeof SPV_TRI_VERT + 15) & ~(size_t)15, m2 = (m1 + sizeof SPV_TRI_FRAG + 15) & ~(size_t)15, c1 = (m2 + sizeof SPV_FILL_COMP + 15) & ~(size_t)15, blob = c1 + 16;
    uint8_t *L = calloc(1, blo + blob); *size = blo + blob;
    dmsh_vk_header *h = (dmsh_vk_header *)L;
    h->magic = DMSH_VK_LIB_MAGIC; h->version = DMSH_VK_LIB_VERSION;
    memcpy(h->chain, DMSH_CHAIN, strlen(DMSH_CHAIN)); memcpy(h->vk_chain, DMSH_VK_CHAIN, strlen(DMSH_VK_CHAIN)); memcpy(h->game, "selftest", 8); memcpy(h->inputs, "selftest", 8);
    h->entry_count = NE; h->entry_off = (uint32_t)eo; h->bind_count = NB; h->bind_off = (uint32_t)bo; h->mod_count = NM; h->mod_off = (uint32_t)mo; h->blob_off = blo; h->blob_size = blob;
    dmsh_vk_entry *e = (dmsh_vk_entry *)(L + eo);
    e[0] = (dmsh_vk_entry){.key = K_VS, .stage = DMSH_VK_STAGE_VS, .mod_count = 1, .mod = 0, .bind = 0, .bind_count = 1, .flags = DMSH_VK_F_GL_DEPTH, .vin_mask = 3};
    e[1] = (dmsh_vk_entry){.key = K_FS, .stage = DMSH_VK_STAGE_FS, .mod_count = 1, .mod = 1, .bind = 1, .bind_count = 3, .fout_mask = 1, .flags = DMSH_VK_F_ALPHA_TEST, .c1_off = (uint32_t)c1, .c1_len = 16};
    e[2] = (dmsh_vk_entry){.key = K_CS, .stage = DMSH_VK_STAGE_CS, .mod_count = 1, .mod = 2, .bind = 4, .bind_count = 2, .local = {64, 1, 1}};
    dmsh_vk_bind *b = (dmsh_vk_bind *)(L + bo);
    b[0] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_CBUF, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .binding = 0, .count = 1, .reg = 0, .soff = 0xFFFF};
    b[1] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_TEX, .desc = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .binding = DMSH_VK_STAGE_FS * DMSH_VK_STAGE_BINDINGS, .count = 1, .reg = 0,
                          .skind = DMSH_VK_KIND_SAMP_TEX, .sreg = 0, .dim = 1 /* 2D */, .soff = 0};
    b[2] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_C1, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .binding = DMSH_VK_STAGE_FS * DMSH_VK_STAGE_BINDINGS + 1, .count = 1, .reg = -1, .soff = 0xFFFF};
    b[3] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_SUPPORT, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .binding = DMSH_VK_STAGE_FS * DMSH_VK_STAGE_BINDINGS + 2, .count = 1, .reg = -1, .soff = 0xFFFF};
    b[5] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_SBUF, .desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .binding = 0, .count = 1, .reg = 0, .flags = DMSH_VK_BF_RW, .soff = 0xFFFF};
    b[4] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_DRVCB, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .binding = 1, .count = 1, .reg = 0, .soff = 0xFFFF};
    dmsh_vk_module *m = (dmsh_vk_module *)(L + mo);
    m[0] = (dmsh_vk_module){(uint32_t)m0, sizeof SPV_TRI_VERT, sizeof SPV_TRI_VERT, DMSH_VK_MOD_BASE, DMSH_VK_CODEC_RAW, 0};
    m[1] = (dmsh_vk_module){(uint32_t)m1, sizeof SPV_TRI_FRAG, sizeof SPV_TRI_FRAG, DMSH_VK_MOD_BASE, DMSH_VK_CODEC_RAW, 0};
    m[2] = (dmsh_vk_module){(uint32_t)m2, sizeof SPV_FILL_COMP, sizeof SPV_FILL_COMP, DMSH_VK_MOD_BASE, DMSH_VK_CODEC_RAW, 0};
    memcpy(L + blo + m0, SPV_TRI_VERT, sizeof SPV_TRI_VERT); memcpy(L + blo + m1, SPV_TRI_FRAG, sizeof SPV_TRI_FRAG); memcpy(L + blo + m2, SPV_FILL_COMP, sizeof SPV_FILL_COMP);
    memcpy(L + blo + c1, TINT, sizeof TINT);
    return L;
}

// PEANUTS(upstream-candidate): a resident 16x16 mip copied into a new 32x32 texture, followed by a CPU fill of level 0 with no flush. Read both back through Vulkan.
static int streamed_mip_test(uint8_t *cmd, uint8_t *rb) {
    // A real NVN pool: it has a liveness generation and its writes go through the same dirty-page tracking as the game's.
    unsigned long bytes; const struct { const char *name; void *fn; } *api = plat_table("swnvn", &bytes);
    PFNNVNMEMORYPOOLINITIALIZEPROC init = NULL; PFNNVNMEMORYPOOLFINALIZEPROC fini = NULL;
    for (size_t i = 0; i < bytes / sizeof *api; i++) {
        if (!strcmp(api[i].name, "nvnMemoryPoolInitialize")) init = (PFNNVNMEMORYPOOLINITIALIZEPROC)api[i].fn;
        if (!strcmp(api[i].name, "nvnMemoryPoolFinalize")) fini = (PFNNVNMEMORYPOOLFINALIZEPROC)api[i].fn;
    }
    if (!init || !fini) return 1;
    size_t size = 2u << 16; uint8_t *mem = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) return 1;
    NVNmemoryPool pool; pool_builder_t pb = {.flags = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED, .mem = mem, .size = size};
    if (!init(&pool, (const NVNmemoryPoolBuilder *)&pb)) { munmap(mem, size); return 1; }
    tex_t s = {.magic = MAGIC('T','E','X',0), .pool = (pool_t *)&pool, .mem = mem, .serial = nvn_new_serial(),
               .d = {.target = NVN_TEXTURE_TARGET_2D, .format = NVN_FORMAT_RGBA8, .flags = NVN_TEXTURE_FLAGS_SPARSE, .width = 16, .height = 16, .depth = 1, .levels = 1}};
    tex_t d = s; d.mem += 65536; d.off = 65536; d.d.width = d.d.height = 32; d.d.levels = 2; d.serial = nvn_new_serial();
    nvn_tex_layout(&s.d, &s.L); nvn_tex_layout(&d.d, &d.L);
    memset(s.mem, 0x55, s.L.size); mtl_tex_init(&s); mtl_tex_init(&d); mtl_tex_cpu_written(&s); mtl_tex_cpu_written(&d);
    p_copy_t2t c = {.src = &s, .dst = &d, .has_dv = 1, .dv = {.set_levels = 1, .base_level = 1, .nlevels = 1}, .sr = {0,0,0,16,16,1}, .dr = {0,0,0,16,16,1}};
    uint8_t *p = rec(cmd, OP_COPY_T2T, &c, sizeof c); rec(p, OP_END, NULL, 0);
    mtl_sub_begin(); mtl_exec(cmd); int ok = mtl_wait(mtl_sub_commit(), 2000000000ull);
    uint64_t level1 = nvn_tex_level_offset(&d.d, 1);
    if (ok) {
        // Mark the pages and lift protection before writing (the selftest runs without the game's fault handler). No mtl_tex_cpu_written / descriptor change.
        dm_guest_write_prepare(d.mem, level1); memset(d.mem, 0xaa, level1);
        p_copy_b2t read = {.tex = &d, .src = (uintptr_t)rb, .r = {0,0,0,1,1,1}};
        p = rec(cmd, OP_COPY_T2B, &read, sizeof read); read.has_view = 1; read.view = c.dv; read.src += 16;
        p = rec(p, OP_COPY_T2B, &read, sizeof read); rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); ok = mtl_wait(mtl_sub_commit(), 2000000000ull);
    }
    uint32_t fine, coarse; memcpy(&fine, rb, 4); memcpy(&coarse, rb + 16, 4);
    ok = ok && fine == 0xaaaaaaaau && coarse == 0x55555555u && d.mem[level1] == 0x55;
    VLOG("selftest: streamed mip: fine %08x, copied %08x, guest copy %02x: %s", fine, coarse, d.mem[level1], ok ? "passed" : "FAILED");
    mtl_tex_release(&s); mtl_tex_release(&d); fini(&pool); munmap(mem, size);
    return !ok;
}

// PEANUTS(mali-port M4B): deterministic integer & control RT format test (runs on Mali hardware to reproduce narrow int saturation vs Maxwell low-bits)
static int integer_rt_test(uint8_t *cmd, uint8_t *base) {
    enum { NE = 4, NB = 3, NM = 4 };
    size_t eo = DMSH_VK_HEADER_SIZE, bo = eo + NE * DMSH_VK_ENTRY_SIZE, mo = bo + NB * DMSH_VK_BIND_SIZE, blo = (mo + NM * DMSH_VK_MOD_SIZE + 15) & ~(size_t)15;
    size_t m0 = 0, m1 = (m0 + sizeof SPV_RT_VS_FULL + 15) & ~(size_t)15, m2 = (m1 + sizeof SPV_RT_FS_UINT + 15) & ~(size_t)15;
    size_t m3 = (m2 + sizeof SPV_RT_FS_SINT + 15) & ~(size_t)15, blob = (m3 + sizeof SPV_RT_FS_FLT + 15) & ~(size_t)15;
    uint8_t *img = calloc(1, blo + blob);
    if (!img) return 1;
    dmsh_vk_header *h = (dmsh_vk_header *)img;
    h->magic = DMSH_VK_LIB_MAGIC; h->version = DMSH_VK_LIB_VERSION;
    memcpy(h->chain, DMSH_CHAIN, strlen(DMSH_CHAIN)); memcpy(h->vk_chain, DMSH_VK_CHAIN, strlen(DMSH_VK_CHAIN)); memcpy(h->game, "selftest", 8); memcpy(h->inputs, "intrt", 5);
    h->entry_count = NE; h->entry_off = (uint32_t)eo; h->bind_count = NB; h->bind_off = (uint32_t)bo; h->mod_count = NM; h->mod_off = (uint32_t)mo; h->blob_off = blo; h->blob_size = blob;
    enum { K_RTVS = 0x5e1f7e5700000101ull, K_RTU = 0x5e1f7e5700000102ull, K_RTS = 0x5e1f7e5700000103ull, K_RTF = 0x5e1f7e5700000104ull };
    dmsh_vk_entry *e = (dmsh_vk_entry *)(img + eo);
    e[0] = (dmsh_vk_entry){.key = K_RTVS, .stage = DMSH_VK_STAGE_VS, .mod_count = 1, .mod = 0, .bind = 0, .bind_count = 0, .flags = DMSH_VK_F_GL_DEPTH};
    e[1] = (dmsh_vk_entry){.key = K_RTU, .stage = DMSH_VK_STAGE_FS, .mod_count = 1, .mod = 1, .bind = 0, .bind_count = 1, .fout_mask = 1, .fout_types = DMSH_VK_TYPE_UINT};
    e[2] = (dmsh_vk_entry){.key = K_RTS, .stage = DMSH_VK_STAGE_FS, .mod_count = 1, .mod = 2, .bind = 1, .bind_count = 1, .fout_mask = 1, .fout_types = DMSH_VK_TYPE_SINT};
    e[3] = (dmsh_vk_entry){.key = K_RTF, .stage = DMSH_VK_STAGE_FS, .mod_count = 1, .mod = 3, .bind = 2, .bind_count = 1, .fout_mask = 1, .fout_types = DMSH_VK_TYPE_FLOAT};
    dmsh_vk_bind *b = (dmsh_vk_bind *)(img + bo);
    for (int i = 0; i < 3; i++) b[i] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_CBUF, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .binding = DMSH_VK_STAGE_FS * DMSH_VK_STAGE_BINDINGS, .count = 1, .reg = 0, .soff = 0xFFFF};
    dmsh_vk_module *m = (dmsh_vk_module *)(img + mo);
    m[0] = (dmsh_vk_module){(uint32_t)m0, sizeof SPV_RT_VS_FULL, sizeof SPV_RT_VS_FULL, DMSH_VK_MOD_BASE, DMSH_VK_CODEC_RAW, 0};
    m[1] = (dmsh_vk_module){(uint32_t)m1, sizeof SPV_RT_FS_UINT, sizeof SPV_RT_FS_UINT, DMSH_VK_MOD_BASE, DMSH_VK_CODEC_RAW, 0};
    m[2] = (dmsh_vk_module){(uint32_t)m2, sizeof SPV_RT_FS_SINT, sizeof SPV_RT_FS_SINT, DMSH_VK_MOD_BASE, DMSH_VK_CODEC_RAW, 0};
    m[3] = (dmsh_vk_module){(uint32_t)m3, sizeof SPV_RT_FS_FLT, sizeof SPV_RT_FS_FLT, DMSH_VK_MOD_BASE, DMSH_VK_CODEC_RAW, 0};
    memcpy(img + blo + m0, SPV_RT_VS_FULL, sizeof SPV_RT_VS_FULL); memcpy(img + blo + m1, SPV_RT_FS_UINT, sizeof SPV_RT_FS_UINT);
    memcpy(img + blo + m2, SPV_RT_FS_SINT, sizeof SPV_RT_FS_SINT); memcpy(img + blo + m3, SPV_RT_FS_FLT, sizeof SPV_RT_FS_FLT);
    static vka_shlib RL; char err[200] = "";
    if (!vka_shlib_check(&RL, img, blo + blob, DMSH_CHAIN, DMSH_VK_CHAIN, NULL, NULL, err, sizeof err)) { VRED("selftest: int_rt shlib failed: %s", err); free(img); return 1; }
    vka_shader *vs = vka_shader_make(&RL, K_RTVS), *fsu = vka_shader_make(&RL, K_RTU), *fss = vka_shader_make(&RL, K_RTS), *fsf = vka_shader_make(&RL, K_RTF);
    if (!vs || !fsu || !fss || !fsf) { VRED("selftest: int_rt shaders missing"); return 1; }
    prog_t pu = {.magic = MAGIC('P','R','O','G'), .nstage = 2, .serial = nvn_new_serial()}, ps = pu, pf = pu;
    vka_prog_put(pu.serial, &(vka_progsh){.sh = {vs, fsu}});
    vka_prog_put(ps.serial, &(vka_progsh){.sh = {vs, fss}});
    vka_prog_put(pf.serial, &(vka_progsh){.sh = {vs, fsf}});

    uint8_t *ubo = base + (44u << 20), *tmem = base + (45u << 20), *rb = base + (46u << 20);
    struct { const char *name; int fmt; prog_t *pr; uint32_t u[4]; uint64_t want; int bytes; int mode; } cases[] = {
        {"R8_UINT inside",           0x51, &pu, {0x42, 0, 0, 0},                    0x42ull, 1, 0},
        {"R8_UINT outside",          0x51, &pu, {0x12345642u, 0, 0, 0},             0x42ull, 1, 0},
        {"R8_SINT inside",           0x52, &ps, {(uint32_t)-42, 0, 0, 0},           0xd6ull, 1, 0},
        {"R8_SINT +300",             0x52, &ps, {300u, 0, 0, 0},                    0x2cull, 1, 0},
        {"R8_SINT -200",             0x52, &ps, {(uint32_t)-200, 0, 0, 0},          0x38ull, 1, 0},
        {"R16_UINT inside",          0x53, &pu, {0x1234u, 0, 0, 0},                 0x1234ull, 2, 0},
        {"R16_UINT outside",         0x53, &pu, {0x12345678u, 0, 0, 0},             0x5678ull, 2, 0},
        {"R16_SINT inside",          0x54, &ps, {(uint32_t)-1234, 0, 0, 0},         0xfb2eull, 2, 0},
        {"R16_SINT +40000",          0x54, &ps, {40000u, 0, 0, 0},                  0x9c40ull, 2, 0},
        {"R16_SINT -40000",          0x54, &ps, {(uint32_t)-40000, 0, 0, 0},        0x63c0ull, 2, 0},
        {"R32_UINT ctrl",            0x55, &pu, {0x12345678u, 0, 0, 0},             0x12345678ull, 4, 0},
        {"R32_SINT ctrl",            0x56, &ps, {(uint32_t)-123456, 0, 0, 0},       0xfffe1dc0ull, 4, 0},
        {"RGBA8_UNORM ctrl",         0x25, &pf, {0x3f000000u, 0x3e800000u, 0x3f800000u, 0x00000000u}, 0x00ff4080ull, 4, 1},
        {"RGBA8_SNORM ctrl",         0x26, &pf, {0xbf000000u, 0x3f000000u, 0x3f800000u, 0xbf800000u}, 0x817f40c0ull, 4, 2},
        {"RGBA16F ctrl",             0x29, &pf, {0x3fc00000u, 0xc0000000u, 0x00000000u, 0x3f800000u}, 0x3c000000c0003e00ull, 8, 0},
        {"FS_RETYPE flt->R32_UINT",  0x55, &pf, {0x12345678u, 0, 0, 0},             0x12345678ull, 4, 0},
        {"FS_RETYPE flt->R8_UINT",   0x51, &pf, {0x12345642u, 0, 0, 0},             0x42ull, 1, 0},
        {"FS_RETYPE flt->R16_SINT",  0x54, &pf, {40000u, 0, 0, 0},                  0x9c40ull, 2, 0},
        {"FS_COMPAT uint->R32_SINT", 0x56, &pu, {0x12345678u, 0, 0, 0},             0ull, 4, 3},
    };
    int bad = 0;
    for (int i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        tex_t rt_tex; memset(&rt_tex, 0, sizeof rt_tex);
        rt_tex.magic = MAGIC('T','E','X',0); rt_tex.d.target = NVN_TEXTURE_TARGET_2D; rt_tex.d.format = cases[i].fmt;
        rt_tex.d.flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE; rt_tex.d.width = 4; rt_tex.d.height = 4; rt_tex.d.depth = 1; rt_tex.d.levels = 1;
        nvn_tex_layout(&rt_tex.d, &rt_tex.L); rt_tex.mem = tmem + (size_t)i * 4096; rt_tex.serial = nvn_new_serial(); mtl_tex_init(&rt_tex);
        memcpy(ubo + 256 * i, cases[i].u, 16);
        memset(rb, 0xee, 16);
        p_set_rt rt; memset(&rt, 0, sizeof rt); rt.n = 1; rt.color[0] = &rt_tex;
        p_scissor sc = {0, 0, 4, 4}; p_viewports vp; memset(&vp, 0, sizeof vp); vp.n = 1; vp.v[0][2] = 4; vp.v[0][3] = 4; vp.v[0][5] = 1;
        p_bind_program bp = {cases[i].pr, 0x3}; p_bind_vattr va; memset(&va, 0, sizeof va);
        p_bind_vstream vs_; memset(&vs_, 0, sizeof vs_);
        p_bind_state cs_; memset(&cs_, 0, sizeof cs_); cs_.kind = 1;
        color_st col = {0, NVN_LOGIC_OP_COPY, NVN_ALPHA_FUNC_ALWAYS}; memcpy(cs_.bytes, &col, sizeof col);
        p_bind_buf ub = {1, 0, (uintptr_t)(ubo + 256 * i), 256};
        p_draw dr; memset(&dr, 0, sizeof dr); dr.prim = NVN_DRAW_PRIMITIVE_TRIANGLES; dr.count = 3; dr.instances = 1;
        p_copy_b2t rd; memset(&rd, 0, sizeof rd); rd.src = (uintptr_t)rb; rd.tex = &rt_tex; rd.r = (NVNcopyRegion){1, 1, 0, 1, 1, 1};
        uint8_t *p = cmd;
        p = rec(p, OP_SET_RT, &rt, sizeof rt); p = rec(p, OP_SCISSOR, &sc, sizeof sc); p = rec(p, OP_VIEWPORTS, &vp, sizeof vp);
        p = rec(p, OP_BIND_PROGRAM, &bp, sizeof bp); p = rec(p, OP_BIND_VATTR, &va, sizeof va); p = rec(p, OP_BIND_VSTREAM, &vs_, sizeof vs_);
        p = rec(p, OP_BIND_STATE, &cs_, 4 + sizeof(color_st)); p = rec(p, OP_BIND_UBO, &ub, sizeof ub); p = rec(p, OP_DRAW, &dr, sizeof dr);
        p = rec(p, OP_COPY_T2B, &rd, sizeof rd); p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); int ok = mtl_wait(mtl_sub_commit(), 2000000000ull);
        uint64_t got = 0; memcpy(&got, rb, (size_t)cases[i].bytes);
        int pass = ok;
        if (cases[i].mode == 0) pass = pass && (got == cases[i].want);
        else if (cases[i].mode == 1 || cases[i].mode == 2) {
            for (int c = 0; c < 4; c++) {
                int g = (int)((got >> (8 * c)) & 0xff), w = (int)((cases[i].want >> (8 * c)) & 0xff);
                if (cases[i].mode == 2) { g = (int8_t)g; w = (int8_t)w; }
                if (abs(g - w) > 1) pass = 0;
            }
        } else if (cases[i].mode == 3) pass = ok && (got == 0ull);
        if (!pass && cases[i].mode == 0) bad++;
        VLOG("selftest: int_rt %-26s got 0x%0*llx want 0x%0*llx -> %s", cases[i].name, cases[i].bytes * 2, (unsigned long long)got,
             cases[i].bytes * 2, (unsigned long long)cases[i].want, pass ? "PASS" : "FAIL");
        mtl_tex_release(&rt_tex);
    }
    mtl_prog_release(&pu); mtl_prog_release(&ps); mtl_prog_release(&pf);
    return bad;
}

static int mali_host_cached_bench(void) {
    int bad = 0;
    VkDeviceSize atom = V.props.limits.nonCoherentAtomSize;
    VLOG("selftest: m6b bench: nonCoherentAtomSize=%llu", (unsigned long long)atom);
    static const VkDeviceSize sizes[] = {4u << 10, 64u << 10, 1u << 20, 16u << 20, 64u << 20};
    static const int iters[] = {256, 64, 16, 4, 2};
    VkCommandPool cp = VK_NULL_HANDLE; VkCommandBuffer cb = VK_NULL_HANDLE; VkFence fe = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qf};
    if (vk.vkCreateCommandPool(V.dev, &pi, NULL, &cp)) return 1;
    VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (vk.vkAllocateCommandBuffers(V.dev, &ca, &cb) || vk.vkCreateFence(V.dev, &fi, NULL, &fe)) { vk.vkDestroyCommandPool(V.dev, cp, NULL); return 1; }

    for (int si = 0; si < 5; si++) {
        VkDeviceSize sz = sizes[si]; int it = iters[si];
        uint8_t *ram = malloc((size_t)sz);
        if (!ram) { bad++; break; }
        VkBuffer dst_b = VK_NULL_HANDLE; VkDeviceMemory dst_m = VK_NULL_HANDLE; void *dst_p = NULL;
        VkBufferCreateInfo dbi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = sz, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        if (vk.vkCreateBuffer(V.dev, &dbi, NULL, &dst_b)) { free(ram); bad++; break; }
        VkMemoryRequirements dmr; vk.vkGetBufferMemoryRequirements(V.dev, dst_b, &dmr);
        uint32_t dmt = vka_mem_type(dmr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
        VkMemoryAllocateInfo dai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = dmr.size, .memoryTypeIndex = dmt};
        if (dmt == UINT32_MAX || vk.vkAllocateMemory(V.dev, &dai, NULL, &dst_m) || vk.vkBindBufferMemory(V.dev, dst_b, dst_m, 0) || vk.vkMapMemory(V.dev, dst_m, 0, VK_WHOLE_SIZE, 0, &dst_p)) {
            if (dst_m) vk.vkFreeMemory(V.dev, dst_m, NULL); vk.vkDestroyBuffer(V.dev, dst_b, NULL); free(ram); bad++; break;
        }
        for (int mode = 0; mode < 2; mode++) {
            VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | (mode == 0 ? VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
            VkBuffer b = VK_NULL_HANDLE; VkDeviceMemory m = VK_NULL_HANDLE; void *p = NULL;
            VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = sz, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
            if (vk.vkCreateBuffer(V.dev, &bi, NULL, &b)) { bad++; continue; }
            VkMemoryRequirements mr; vk.vkGetBufferMemoryRequirements(V.dev, b, &mr);
            uint32_t mt = UINT32_MAX;
            for (uint32_t t = 0; t < V.memp.memoryTypeCount; t++) {
                if ((mr.memoryTypeBits >> t & 1) && (V.memp.memoryTypes[t].propertyFlags & want) == want) {
                    if (mode == 0 || !(V.memp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) { mt = t; break; }
                }
            }
            if (mt == UINT32_MAX) { VLOG("selftest: m6b bench sz=%llu mode=%d skipped (no memory type)", (unsigned long long)sz, mode); vk.vkDestroyBuffer(V.dev, b, NULL); continue; }
            VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = mt};
            if (vk.vkAllocateMemory(V.dev, &ai, NULL, &m) || vk.vkBindBufferMemory(V.dev, b, m, 0) || vk.vkMapMemory(V.dev, m, 0, VK_WHOLE_SIZE, 0, &p)) {
                if (m) vk.vkFreeMemory(V.dev, m, NULL); vk.vkDestroyBuffer(V.dev, b, NULL); bad++; continue;
            }
            int nc = mode == 1 && !(V.memp.memoryTypes[mt].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            VkMappedMemoryRange mmr = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = m, .offset = 0, .size = VK_WHOLE_SIZE};
            for (size_t i = 0; i < (size_t)sz / 4; i++) ((uint32_t *)ram)[i] = 0x12345678u;

            uint64_t t0 = st_ns();
            for (int k = 0; k < it; k++) { memcpy(p, ram, (size_t)sz); if (nc) vk.vkFlushMappedMemoryRanges(V.dev, 1, &mmr); }
            uint64_t w_ns = st_ns() - t0;

            t0 = st_ns();
            for (int k = 0; k < it; k++) { if (nc) vk.vkInvalidateMappedMemoryRanges(V.dev, 1, &mmr); memcpy(ram, p, (size_t)sz); }
            uint64_t r_ns = st_ns() - t0;

            uint64_t fi_ns = 0;
            if (nc) {
                t0 = st_ns();
                for (int k = 0; k < it; k++) { vk.vkFlushMappedMemoryRanges(V.dev, 1, &mmr); vk.vkInvalidateMappedMemoryRanges(V.dev, 1, &mmr); }
                fi_ns = st_ns() - t0;
            }

            /* End-to-end GPU->CPU readback */
            t0 = st_ns();
            for (int k = 0; k < it; k++) {
                VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
                vk.vkResetCommandBuffer(cb, 0); vk.vkBeginCommandBuffer(cb, &cbi);
                vk.vkCmdFillBuffer(cb, b, 0, sz, 0xCAFEBABEu);
                VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
                vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
                vk.vkEndCommandBuffer(cb);
                vk.vkResetFences(V.dev, 1, &fe);
                VkSubmitInfo sbi = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
                pthread_mutex_lock(&V.qmu); vk.vkQueueSubmit(V.q, 1, &sbi, fe); pthread_mutex_unlock(&V.qmu);
                vk.vkWaitForFences(V.dev, 1, &fe, VK_TRUE, 2000000000ull);
                if (nc) vk.vkInvalidateMappedMemoryRanges(V.dev, 1, &mmr);
                memcpy(ram, p, (size_t)sz);
            }
            uint64_t rb_ns = st_ns() - t0;
            if (((uint32_t *)ram)[0] != 0xCAFEBABEu || ((uint32_t *)ram)[sz / 4 - 1] != 0xCAFEBABEu) bad++;

            /* End-to-end CPU->GPU upload */
            for (size_t i = 0; i < (size_t)sz / 4; i++) ((uint32_t *)ram)[i] = 0x12345678u;
            memset(dst_p, 0, (size_t)sz);
            t0 = st_ns();
            for (int k = 0; k < it; k++) {
                memcpy(p, ram, (size_t)sz);
                if (nc) vk.vkFlushMappedMemoryRanges(V.dev, 1, &mmr);
                VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
                vk.vkResetCommandBuffer(cb, 0); vk.vkBeginCommandBuffer(cb, &cbi);
                VkBufferCopy bc = {0, 0, sz}; vk.vkCmdCopyBuffer(cb, b, dst_b, 1, &bc);
                VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
                vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
                vk.vkEndCommandBuffer(cb);
                vk.vkResetFences(V.dev, 1, &fe);
                VkSubmitInfo sbi = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
                pthread_mutex_lock(&V.qmu); vk.vkQueueSubmit(V.q, 1, &sbi, fe); pthread_mutex_unlock(&V.qmu);
                vk.vkWaitForFences(V.dev, 1, &fe, VK_TRUE, 2000000000ull);
            }
            uint64_t up_ns = st_ns() - t0;
            if (((uint32_t *)dst_p)[0] != 0x12345678u || ((uint32_t *)dst_p)[sz / 4 - 1] != 0x12345678u) bad++;

            double tot_gb = (double)sz * it / 1e9;
            VLOG("selftest: m6b bench sz=%6lluKB type=%u(%s) cpuW=%.2fGB/s cpuR=%.2fGB/s gpuRB=%.2fGB/s gpuUP=%.2fGB/s fi=%.1fus/call",
                 (unsigned long long)(sz >> 10), mt, nc ? "HOST_CACHED" : "HOST_COHERENT",
                 tot_gb / (w_ns / 1e9), tot_gb / (r_ns / 1e9), tot_gb / (rb_ns / 1e9), tot_gb / (up_ns / 1e9),
                 nc ? (fi_ns / 1000.0 / (2 * it)) : 0.0);
            vk.vkUnmapMemory(V.dev, m); vk.vkDestroyBuffer(V.dev, b, NULL); vk.vkFreeMemory(V.dev, m, NULL);
        }
        vk.vkUnmapMemory(V.dev, dst_m); vk.vkDestroyBuffer(V.dev, dst_b, NULL); vk.vkFreeMemory(V.dev, dst_m, NULL); free(ram);
    }
    vk.vkDestroyFence(V.dev, fe, NULL); vk.vkDestroyCommandPool(V.dev, cp, NULL);
    return bad;
}

static int mali_noncoherent_selftest(uint8_t *cmd, uint8_t *base) {
    int bad = 0;
    /* Test unaligned atom-boundary writes + 16 repeated CPU<->GPU ownership transitions */
    uint8_t *buf = base + (47u << 20);
    uint8_t *rb  = base + (48u << 20) + 4096;
    p_clear_buf cl = {(uintptr_t)buf, 4096, 0xAAAAAAAAu};
    uint8_t *p = cmd; p = rec(p, OP_CLEAR_BUF, &cl, sizeof cl); p = rec(p, OP_END, NULL, 0);
    mtl_sub_begin(); mtl_exec(cmd); uint64_t f = mtl_sub_commit();
    int ok1 = mtl_wait(f, 2000000000ull);
    /* Write unaligned [60..132) via vka_mali_sync_to_gpu directly after GPU fill */
    for (int i = 60; i < 132; i++) buf[i] = 0xBBu;
    vka_mali_sync_to_gpu((uintptr_t)buf + 60, 72);
    struct { uint64_t s, d, n; } cp = {(uintptr_t)buf, (uintptr_t)rb, 4096};
    p = cmd; p = rec(p, OP_COPY_B2B, &cp, sizeof cp); p = rec(p, OP_END, NULL, 0);
    mtl_sub_begin(); mtl_exec(cmd); f = mtl_sub_commit();
    int ok2 = mtl_wait(f, 2000000000ull);
    int m1 = 1;
    for (int i = 0; i < 60; i++) if (rb[i] != 0xAAu) { m1 = 0; break; }
    for (int i = 60; i < 132 && m1; i++) if (rb[i] != 0xBBu) { m1 = 0; break; }
    for (int i = 132; i < 4096 && m1; i++) if (rb[i] != 0xAAu) { m1 = 0; break; }
    if (!ok1 || !ok2 || !m1) bad++;
    VLOG("selftest: m6b atom-boundary-partial: %s", (ok1 && ok2 && m1) ? "PASS" : "FAIL");

    int ok3 = 1;
    for (int iter = 0; iter < 16 && ok3; iter++) {
        uint32_t pat = 0x77000000u | (uint32_t)iter;
        for (int i = 0; i < 64; i++) ((uint32_t *)buf)[i] = pat;
        struct { uint64_t s, d, n; } cpa = {(uintptr_t)buf, (uintptr_t)rb, 256};
        p = cmd; p = rec(p, OP_COPY_B2B, &cpa, sizeof cpa); p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); f = mtl_sub_commit();
        if (!mtl_wait(f, 2000000000ull)) { ok3 = 0; break; }
        for (int i = 0; i < 64; i++) if (((uint32_t *)rb)[i] != pat) { ok3 = 0; break; }
        p_clear_buf cl2 = {(uintptr_t)buf, 256, pat ^ 0xFFFFFFFFu};
        p = cmd; p = rec(p, OP_CLEAR_BUF, &cl2, sizeof cl2); p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); f = mtl_sub_commit();
        if (!mtl_wait(f, 2000000000ull)) { ok3 = 0; break; }
        for (int i = 0; i < 64; i++) if (((uint32_t *)buf)[i] != (pat ^ 0xFFFFFFFFu)) { ok3 = 0; break; }
    }
    if (!ok3) bad++;
    VLOG("selftest: m6b ownership-transitions-16x: %s", ok3 ? "PASS" : "FAIL");
    return bad;
}

static int mali_mem_lifetime_selftest(uint8_t *cmd, uint8_t *base) {
    int bad = 0;
    uint32_t *src = (uint32_t *)(base + (44u << 20));
    uint32_t *dst = (uint32_t *)(base + (45u << 20));
    uint32_t *part = (uint32_t *)(base + (46u << 20));
    uint8_t *p;
    uint64_t f;

    /* 1. CPU write -> GPU read */
    for (int i = 0; i < 64; i++) src[i] = 0xA1B2C300u ^ (uint32_t)i;
    memset(dst, 0, 256);
    struct { uint64_t s, d, n; } cp1 = {(uintptr_t)src, (uintptr_t)dst, 256};
    p = cmd; p = rec(p, OP_COPY_B2B, &cp1, sizeof cp1); p = rec(p, OP_END, NULL, 0);
    mtl_sub_begin(); mtl_exec(cmd); f = mtl_sub_commit();
    int ok1 = mtl_wait(f, 2000000000ull);
    int m1 = 1;
    for (int i = 0; i < 64; i++) if (dst[i] != (0xA1B2C300u ^ (uint32_t)i)) { m1 = 0; break; }
    if (!ok1 || !m1) bad++;
    VLOG("selftest: m5d cpu->gpu: %s", (ok1 && m1) ? "PASS" : "FAIL");

    /* 2. GPU write -> CPU read */
    p_clear_buf cl2 = {(uintptr_t)dst, 256, 0xDEADBEEFu};
    p = cmd; p = rec(p, OP_CLEAR_BUF, &cl2, sizeof cl2); p = rec(p, OP_END, NULL, 0);
    mtl_sub_begin(); mtl_exec(cmd); f = mtl_sub_commit();
    int ok2 = mtl_wait(f, 2000000000ull);
    int m2 = 1;
    for (int i = 0; i < 64; i++) if (dst[i] != 0xDEADBEEFu) { m2 = 0; break; }
    if (!ok2 || !m2) bad++;
    VLOG("selftest: m5d gpu->cpu: %s", (ok2 && m2) ? "PASS" : "FAIL");

    /* 3. GPU write -> newer CPU write (must not overwrite newer CPU write at next prepare) */
    p_clear_buf cl3 = {(uintptr_t)src, 256, 0x11111111u};
    p = cmd; p = rec(p, OP_CLEAR_BUF, &cl3, sizeof cl3); p = rec(p, OP_END, NULL, 0);
    mtl_sub_begin(); mtl_exec(cmd); f = mtl_sub_commit();
    int ok3a = mtl_wait(f, 2000000000ull);
    for (int i = 0; i < 64; i++) src[i] = 0x22222222u;
    memset(dst, 0, 256);
    p = cmd; p = rec(p, OP_COPY_B2B, &cp1, sizeof cp1); p = rec(p, OP_END, NULL, 0);
    mtl_sub_begin(); mtl_exec(cmd); f = mtl_sub_commit();
    int ok3b = mtl_wait(f, 2000000000ull);
    int m3 = 1;
    for (int i = 0; i < 64; i++) if (src[i] != 0x22222222u || dst[i] != 0x22222222u) { m3 = 0; break; }
    if (!ok3a || !ok3b || !m3) bad++;
    VLOG("selftest: m5d gpu->newer-cpu: %s", (ok3a && ok3b && m3) ? "PASS" : "FAIL");

    /* 4. Partial overlapping writes: GPU writes [0..256), CPU writes [256..512) in same submission */
    for (int i = 0; i < 128; i++) part[i] = 0xCCCCCCCCu;
    memset(dst, 0, 512);
    p_clear_buf cl4 = {(uintptr_t)part, 256, 0x33333333u};
    struct { uint64_t s, d, n; } cp4 = {(uintptr_t)part, (uintptr_t)dst, 512};
    p = cmd; p = rec(p, OP_CLEAR_BUF, &cl4, sizeof cl4); p = rec(p, OP_END, NULL, 0);
    mtl_sub_begin(); mtl_exec(cmd);
    for (int i = 64; i < 128; i++) part[i] = 0x44444444u;
    uint8_t *cmd2 = cmd + 1024;
    uint8_t *p2 = cmd2; p2 = rec(p2, OP_COPY_B2B, &cp4, sizeof cp4); p2 = rec(p2, OP_END, NULL, 0);
    mtl_exec(cmd2); f = mtl_sub_commit();
    int ok4 = mtl_wait(f, 2000000000ull);
    int m4 = 1;
    for (int i = 0; i < 64; i++) if (dst[i] != 0x33333333u) { m4 = 0; break; }
    for (int i = 64; i < 128; i++) if (dst[i] != 0x44444444u) { m4 = 0; break; }
    if (!ok4 || !m4) bad++;
    VLOG("selftest: m5d partial-overlap: %s", (ok4 && m4) ? "PASS" : "FAIL");

    /* 5. Repeated pool allocation/destruction, remapping & cross-segment copy */
    size_t psz = 65536;
    uint8_t *pa = mmap(NULL, psz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint8_t *pb = mmap(NULL, psz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    int ok5 = (pa != MAP_FAILED && pb != MAP_FAILED);
    if (ok5) {
        for (int iter = 0; iter < 4 && ok5; iter++) {
            uint32_t pat_a = 0x55000000u | (uint32_t)iter;
            uint32_t pat_b = 0x66000000u | (uint32_t)iter;
            for (size_t i = 0; i < 64; i++) ((uint32_t *)pa)[i] = pat_a;
            for (size_t i = 0; i < 64; i++) ((uint32_t *)pb)[i] = 0;
            mtl_pool_add(pa, psz); mtl_pool_need(pa, psz, "m5d selftest pool A");
            mtl_pool_add(pb, psz); mtl_pool_need(pb, psz, "m5d selftest pool B");
            p_clear_buf clf = {(uintptr_t)pb, 256, pat_b};
            struct { uint64_t s, d, n; } cpx = {(uintptr_t)pa, (uintptr_t)pb + 256, 256};
            p = cmd; p = rec(p, OP_CLEAR_BUF, &clf, sizeof clf); p = rec(p, OP_COPY_B2B, &cpx, sizeof cpx); p = rec(p, OP_END, NULL, 0);
            mtl_sub_begin(); mtl_exec(cmd); f = mtl_sub_commit();
            if (!mtl_wait(f, 2000000000ull)) ok5 = 0;
            for (size_t i = 0; i < 64 && ok5; i++) if (((uint32_t *)pb)[i] != pat_b || ((uint32_t *)pb)[64 + i] != pat_a) ok5 = 0;
            mtl_pool_del(pa);
            mtl_pool_del(pb);
        }
    }
    if (pa != MAP_FAILED) munmap(pa, psz);
    if (pb != MAP_FAILED) munmap(pb, psz);
    if (!ok5) bad++;
    VLOG("selftest: m5d pool-reuse-cross-seg: %s", ok5 ? "PASS" : "FAIL");
    return bad;
}

static int mali_readback_opt_selftest(uint8_t *cmd) {
    if (!V.mali_staging) return 0;
    int bad = 0;
    vka_tex_set_readback_opt_override(1);

    size_t psz = 65536;
    uint8_t *pc = mmap(NULL, psz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    int ok_cna = (pc != MAP_FAILED);
    if (ok_cna) {
        memset(pc, 0x11, 4096);
        mtl_pool_add(pc, psz);
        mtl_pool_set_cpu_no_access(pc, psz, 1);
        mtl_pool_need(pc, psz, "m6c selftest cpu_no_access");

        uint64_t b0 = atomic_load_explicit(&g_m5b_diag.bytes_from_gpu, memory_order_relaxed);
        uint64_t acc0 = atomic_load_explicit(&g_m5b_diag.rb_opt_accepted, memory_order_relaxed);
        uint64_t av0 = atomic_load_explicit(&g_m5b_diag.rb_opt_bytes_avoided, memory_order_relaxed);

        p_clear_buf cl = {(uintptr_t)pc, 4096, 0xC0A01122u};
        uint8_t *p = cmd; p = rec(p, OP_CLEAR_BUF, &cl, sizeof cl); p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f = mtl_sub_commit();
        if (!mtl_wait(f, 2000000000ull)) { VLOG("selftest: m6c wait1 failed"); ok_cna = 0; }

        uint64_t b1 = atomic_load_explicit(&g_m5b_diag.bytes_from_gpu, memory_order_relaxed);
        uint64_t acc1 = atomic_load_explicit(&g_m5b_diag.rb_opt_accepted, memory_order_relaxed);
        uint64_t av1 = atomic_load_explicit(&g_m5b_diag.rb_opt_bytes_avoided, memory_order_relaxed);
        if (b1 != b0 || acc1 <= acc0 || av1 < av0 + 4096) {
            VLOG("selftest: m6c skip check failed b=%llu->%llu acc=%llu->%llu av=%llu->%llu",
                 (unsigned long long)b0, (unsigned long long)b1,
                 (unsigned long long)acc0, (unsigned long long)acc1,
                 (unsigned long long)av0, (unsigned long long)av1);
            ok_cna = 0;
        }

        /* Explicit copy_bt-style readback must still fetch the GPU-written pattern */
        vka_mali_sync_from_gpu((uintptr_t)pc, 4096);
        for (size_t i = 0; i < 1024 && ok_cna; i++) {
            if (((uint32_t *)pc)[i] != 0xC0A01122u) { VLOG("selftest: m6c explicit sync mismatch at %zu: %#x", i, ((uint32_t *)pc)[i]); ok_cna = 0; }
        }
        mtl_pool_del(pc);

        /* Re-add same address range as CPU-accessible pool: must NOT skip readback */
        memset(pc, 0x22, 4096);
        mtl_pool_add(pc, psz);
        mtl_pool_need(pc, psz, "m6c selftest cpu_accessible_reuse");
        if (vka_mem_is_cpu_no_access((uintptr_t)pc, 4096)) { VLOG("selftest: m6c reuse still cna"); ok_cna = 0; }
        uint64_t rej0 = atomic_load_explicit(&g_m5b_diag.rb_opt_rejected, memory_order_relaxed);
        p_clear_buf cl2 = {(uintptr_t)pc, 4096, 0xC0B03344u};
        p = cmd; p = rec(p, OP_CLEAR_BUF, &cl2, sizeof cl2); p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); f = mtl_sub_commit();
        if (!mtl_wait(f, 2000000000ull)) { VLOG("selftest: m6c wait2 failed"); ok_cna = 0; }
        uint64_t rej1 = atomic_load_explicit(&g_m5b_diag.rb_opt_rejected, memory_order_relaxed);
        if (rej1 <= rej0) { VLOG("selftest: m6c reject check failed %llu->%llu", (unsigned long long)rej0, (unsigned long long)rej1); ok_cna = 0; }
        for (size_t i = 0; i < 1024 && ok_cna; i++) {
            if (((uint32_t *)pc)[i] != 0xC0B03344u) { VLOG("selftest: m6c cpu-accessible sync mismatch at %zu: %#x", i, ((uint32_t *)pc)[i]); ok_cna = 0; }
        }
        mtl_pool_del(pc);
        munmap(pc, psz);
    }
    vka_tex_set_readback_opt_override(-1);
    if (!ok_cna) bad++;
    VLOG("selftest: m6c readback-opt: %s", ok_cna ? "PASS" : "FAIL");
    return bad;
}

static int mali_m6d_authority_selftest(uint8_t *cmd, const prog_t *cp) {
    if (!V.mali_staging) return 0;
    int bad = 0;
    vka_tex_set_readback_opt_override(1);

    size_t psz = 65536;
    uint8_t *pc = mmap(NULL, psz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    int ok = (pc != MAP_FAILED);
    if (ok) {
        /* Pattern A in guest RAM */
        for (size_t i = 0; i < 4096 / 4; i++) ((uint32_t *)pc)[i] = 0xAAAAAAAAu;
        mtl_pool_add(pc, psz);
        mtl_pool_set_cpu_no_access(pc, psz, 1);
        mtl_pool_need(pc, psz, "m6d repro cpu_no_access");

        /* Initial RO upload of Pattern A to shadow buffer */
        vka_mali_sync_ro((uintptr_t)pc, 4096);

        /* Frame 1: GPU compute shader writes Pattern B (4000 + idx) into SSBO [0..1024), OP_CLEAR_BUF writes 0xBBBBBBBB into [1024..2048) */
        p_bind_program bc = {cp, 0x20};
        p_bind_buf sb = {5, 0, (uintptr_t)pc, 1024};
        p_dispatch dp = {4, 1, 1};
        p_clear_buf cl = {(uintptr_t)pc + 1024, 1024, 0xBBBBBBBBu};
        uint8_t *p = cmd;
        p = rec(p, OP_BIND_PROGRAM, &bc, sizeof bc);
        p = rec(p, OP_BIND_SSBO, &sb, sizeof sb);
        p = rec(p, OP_DISPATCH, &dp, sizeof dp);
        p = rec(p, OP_CLEAR_BUF, &cl, sizeof cl);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f1 = mtl_sub_commit();
        if (!mtl_wait(f1, 2000000000ull)) ok = 0;

        /* Frame 2: Submit a dummy command so vka_tex_prepare() retires Frame 1's g_gw records AND vka_draw_sub_begin() calls vka_mali_sync_reset() */
        for (int frame = 0; frame < 3 && ok; frame++) {
            p_clear_buf cl_other = {(uintptr_t)pc + 8192, 256, 0x12345678u};
            p = cmd; p = rec(p, OP_CLEAR_BUF, &cl_other, sizeof cl_other); p = rec(p, OP_END, NULL, 0);
            mtl_sub_begin(); mtl_exec(cmd); uint64_t f2 = mtl_sub_commit();
            if (!mtl_wait(f2, 2000000000ull)) { ok = 0; break; }

            /* Next frame RO sync after vka_mali_sync_reset(): must NOT overwrite Pattern B in shadow with Pattern A from guest RAM! */
            vka_mali_sync_reset();
            vka_mali_sync_ro((uintptr_t)pc, 2048);
        }

        /* Copy shadow [0..2048) to verification range [4096..6144) on GPU, then read back explicitly */
        struct { uint64_t s, d, n; } cpx = {(uintptr_t)pc, (uintptr_t)pc + 4096, 2048};
        p = cmd; p = rec(p, OP_COPY_B2B, &cpx, sizeof cpx); p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f3 = mtl_sub_commit();
        if (!mtl_wait(f3, 2000000000ull)) ok = 0;
        vka_mali_sync_from_gpu((uintptr_t)pc + 4096, 2048);

        const uint32_t *ver = (const uint32_t *)(pc + 4096);
        for (size_t i = 0; i < 256 && ok; i++) {
            if (ver[i] != (uint32_t)(4000 + i)) {
                VLOG("selftest: m6d authority ssbo[%zu] got %#x want %#x (Pattern A = 0xaaaaaaaa)", i, ver[i], (uint32_t)(4000 + i));
                ok = 0;
            }
        }
        for (size_t i = 256; i < 512 && ok; i++) {
            if (ver[i] != 0xBBBBBBBBu) {
                VLOG("selftest: m6d authority clear[%zu] got %#x want 0xbbbbbbbb", i, ver[i]);
                ok = 0;
            }
        }

        /* Partial unaligned CPU overwrite [60..132) over GPU-authoritative [1024..2048), followed by RO reset & RO sync */
        for (size_t i = 0; i < 72; i++) pc[1024 + 60 + i] = (uint8_t)(0x40 + (i & 0x3f));
        vka_mali_sync_to_gpu((uintptr_t)pc + 1024 + 60, 72);
        vka_mali_sync_reset();
        vka_mali_sync_ro((uintptr_t)pc + 1024, 1024);
        struct { uint64_t s, d, n; } cpx2 = {(uintptr_t)pc + 1024, (uintptr_t)pc + 4096, 1024};
        p = cmd; p = rec(p, OP_COPY_B2B, &cpx2, sizeof cpx2); p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f4 = mtl_sub_commit();
        if (!mtl_wait(f4, 2000000000ull)) ok = 0;
        vka_mali_sync_from_gpu((uintptr_t)pc + 4096, 1024);
        for (size_t i = 0; i < 60 && ok; i++) if (pc[4096 + i] != 0xBB) { VLOG("selftest: m6d partial left[%zu] = %#x", i, pc[4096 + i]); ok = 0; }
        for (size_t i = 0; i < 72 && ok; i++) if (pc[4096 + 60 + i] != (uint8_t)(0x40 + (i & 0x3f))) { VLOG("selftest: m6d partial mid[%zu] = %#x", i, pc[4096 + 60 + i]); ok = 0; }
        for (size_t i = 132; i < 1024 && ok; i++) if (pc[4096 + i] != 0xBB) { VLOG("selftest: m6d partial right[%zu] = %#x", i, pc[4096 + i]); ok = 0; }

        /* Reconcile fallback: pc[0..1024) is still GPU-authoritative (4000+idx) while guest RAM has 0xAAAAAAAA */
        vka_mali_auth_reconcile((uintptr_t)pc, 1024);
        for (size_t i = 0; i < 256 && ok; i++) {
            if (((const uint32_t *)pc)[i] != (uint32_t)(4000 + i)) { VLOG("selftest: m6d reconcile[%zu] = %#x", i, ((const uint32_t *)pc)[i]); ok = 0; }
        }

        mtl_pool_del(pc);

        /* Pool reuse at same address: fresh guest RAM must upload via vka_mali_sync_ro */
        for (size_t i = 0; i < 1024 / 4; i++) ((uint32_t *)pc)[i] = 0x55667788u;
        mtl_pool_add(pc, psz);
        mtl_pool_need(pc, psz, "m6d selftest reuse");
        vka_mali_sync_reset();
        vka_mali_sync_ro((uintptr_t)pc, 1024);
        struct { uint64_t s, d, n; } cpx3 = {(uintptr_t)pc, (uintptr_t)pc + 4096, 1024};
        p = cmd; p = rec(p, OP_COPY_B2B, &cpx3, sizeof cpx3); p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f5 = mtl_sub_commit();
        if (!mtl_wait(f5, 2000000000ull)) ok = 0;
        for (size_t i = 0; i < 256 && ok; i++) if (((const uint32_t *)(pc + 4096))[i] != 0x55667788u) { VLOG("selftest: m6d reuse[%zu] = %#x", i, ((const uint32_t *)(pc + 4096))[i]); ok = 0; }
        /* Indirect-draw ro=0 sync preservation: OP_CLEAR_BUF -> g_gpu_auth -> vka_tex_gw_sync_cpu_to_gpu(..., 0) must NOT overwrite shadow */
        memset(pc + 16384, 0x33, 4096);
        mtl_pool_add(pc, psz);
        mtl_pool_set_cpu_no_access(pc, psz, 1);
        mtl_pool_need(pc, psz, "m6d-r indirect ro=0 test");
        vka_mali_sync_ro((uintptr_t)pc + 16384, 4096);
        p_clear_buf cl_ind = {(uintptr_t)pc + 16384, 4096, 0xCAFEBABEu};
        p = cmd; p = rec(p, OP_CLEAR_BUF, &cl_ind, sizeof cl_ind); p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f_ind = mtl_sub_commit();
        if (!mtl_wait(f_ind, 2000000000ull)) ok = 0;
        /* Force g_gw retirement */
        p_clear_buf cl_ret = {(uintptr_t)pc + 20480, 256, 0x11111111u};
        p = cmd; p = rec(p, OP_CLEAR_BUF, &cl_ret, sizeof cl_ret); p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f_ret = mtl_sub_commit();
        if (!mtl_wait(f_ret, 2000000000ull)) ok = 0;
        /* Simulate indirect draw args sync (ro=0) */
        vka_tex_gw_sync_cpu_to_gpu((uintptr_t)pc + 16384, 20, 0);
        struct { uint64_t s, d, n; } cpx_ind = {(uintptr_t)pc + 16384, (uintptr_t)pc + 24576, 64};
        p = cmd; p = rec(p, OP_COPY_B2B, &cpx_ind, sizeof cpx_ind); p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f_ind2 = mtl_sub_commit();
        if (!mtl_wait(f_ind2, 2000000000ull)) ok = 0;
        vka_mali_sync_from_gpu((uintptr_t)pc + 24576, 64);
        for (size_t i = 0; i < 16 && ok; i++) {
            if (((const uint32_t *)(pc + 24576))[i] != 0xCAFEBABEu) { VLOG("selftest: m6d-r indirect ro=0[%zu] = %#x", i, ((const uint32_t *)(pc + 24576))[i]); ok = 0; }
        }
        mtl_pool_del(pc);

        /* >64 disjoint GPU-authoritative intervals during RO subtraction (tests batch flush in mali_sync_ro_subtract_gpu_auth) */
        for (size_t i = 0; i < 65536 / 4; i++) ((uint32_t *)pc)[i] = 0x11223344u;
        mtl_pool_add(pc, psz);
        mtl_pool_set_cpu_no_access(pc, psz, 1);
        mtl_pool_need(pc, psz, "m6d-f >64 intervals");
        for (int k = 0; k < 70; k++) {
            vka_mali_auth_mark_gpu((uintptr_t)pc + (size_t)k * 512, 256);
        }
        vka_mali_sync_reset();
        vka_mali_sync_ro((uintptr_t)pc, 70 * 512);
        vka_mali_auth_clear_range((uintptr_t)pc, psz);
        mtl_pool_del(pc);
        munmap(pc, psz);
    }
    vka_tex_set_readback_opt_override(-1);
    if (!ok) bad++;
    VLOG("selftest: m6d cross-frame-authority: %s", ok ? "PASS" : "FAIL");
    return bad;
}

/* M6E.2: Verify persistent dirty-tracked RO sync cache (DM_VK_MALI_UPLOAD_OPT=1) */
static int mali_upload_opt_selftest(uint8_t *cmd) {
    if (!V.mali_staging) return 0;
    int bad = 0, ok = 1;
    size_t psz = 131072;
    uint8_t *pc = mmap(NULL, psz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (pc == MAP_FAILED) return 1;

    vka_mali_set_upload_opt_override(1);
    vka_tex_set_readback_opt_override(1);
    nvn_dirty_add_range(pc, psz);
    mtl_pool_add(pc, psz);
    mtl_pool_need(pc, psz, "m6e upload_opt selftest");

    /* 1. Initial upload + unchanged repeated RO sync across vka_mali_sync_reset() (>=64KiB & TBUF) */
    for (size_t i = 0; i < 65536 / 4; i++) ((uint32_t *)pc)[i] = (uint32_t)(0x1000 + i);
    vka_mali_sync_reset();
    vka_mali_sync_ro((uintptr_t)pc, 65536);
    uint64_t b0 = atomic_load_explicit(&g_m5b_diag.bytes_to_gpu, memory_order_relaxed);
    uint64_t h0 = atomic_load_explicit(&g_m5b_diag.upload_opt_hits, memory_order_relaxed);
    vka_mali_sync_reset();
    vka_mali_sync_ro((uintptr_t)pc, 65536);
    uint64_t b1 = atomic_load_explicit(&g_m5b_diag.bytes_to_gpu, memory_order_relaxed);
    uint64_t h1 = atomic_load_explicit(&g_m5b_diag.upload_opt_hits, memory_order_relaxed);
    if (b1 != b0 || h1 <= h0) {
        VLOG("selftest: m6e unchanged-repeat FAIL (b0=%llu b1=%llu h0=%llu h1=%llu)", (unsigned long long)b0, (unsigned long long)b1, (unsigned long long)h0, (unsigned long long)h1);
        ok = 0;
    }

    /* 2. CPU write between submissions must bump dirty stamp, invalidate, and upload new bytes.
     * Note: SelftestActivity does not install crash.c's SIGSEGV handler, so use nvn_dirty_hold/unhold
     * (the host pre-write path) to simulate a write fault on the protected page. */
    nvn_dirty_hold(pc, 4096);
    ((uint32_t *)pc)[7] = 0xDEADC0DEu;
    nvn_dirty_unhold();
    vka_mali_sync_reset();
    vka_mali_sync_ro((uintptr_t)pc, 65536);
    struct { uint64_t s, d, n; } cp1 = {(uintptr_t)pc, (uintptr_t)pc + 65536, 64};
    uint8_t *p = rec(cmd, OP_COPY_B2B, &cp1, sizeof cp1); p = rec(p, OP_END, NULL, 0);
    mtl_sub_begin(); mtl_exec(cmd); uint64_t f1 = mtl_sub_commit();
    if (!mtl_wait(f1, 2000000000ull)) ok = 0;
    vka_mali_sync_from_gpu((uintptr_t)pc + 65536, 64);
    if (((const uint32_t *)(pc + 65536))[7] != 0xDEADC0DEu) {
        VLOG("selftest: m6e cpu-write FAIL (got %#x want 0xdeadcode)", ((const uint32_t *)(pc + 65536))[7]);
        ok = 0;
    }

    /* 3. GPU-authoritative range must NOT be overwritten by stale guest RAM across reset */
    memset(pc + 98304, 0xAA, 4096);
    mtl_pool_set_cpu_no_access(pc, psz, 1);
    vka_mali_sync_ro((uintptr_t)pc + 98304, 4096);
    p_clear_buf cl = {(uintptr_t)pc + 98304, 4096, 0xCAFE1234u};
    p = rec(cmd, OP_CLEAR_BUF, &cl, sizeof cl); p = rec(p, OP_END, NULL, 0);
    mtl_sub_begin(); mtl_exec(cmd); uint64_t f2 = mtl_sub_commit();
    if (!mtl_wait(f2, 2000000000ull)) ok = 0;
    vka_mali_auth_mark_gpu((uintptr_t)pc + 98304, 4096);
    vka_mali_sync_reset();
    vka_mali_sync_ro((uintptr_t)pc + 98304, 4096);
    struct { uint64_t s, d, n; } cp2 = {(uintptr_t)pc + 98304, (uintptr_t)pc + 65536, 64};
    p = rec(cmd, OP_COPY_B2B, &cp2, sizeof cp2); p = rec(p, OP_END, NULL, 0);
    mtl_sub_begin(); mtl_exec(cmd); uint64_t f3 = mtl_sub_commit();
    if (!mtl_wait(f3, 2000000000ull)) ok = 0;
    vka_mali_sync_from_gpu((uintptr_t)pc + 65536, 64);
    if (((const uint32_t *)(pc + 65536))[0] != 0xCAFE1234u) {
        VLOG("selftest: m6e gpu-auth-preserve FAIL (got %#x want 0xcafe1234)", ((const uint32_t *)(pc + 65536))[0]);
        ok = 0;
    }

    /* 4. Pool reuse at same address must upload fresh guest RAM */
    vka_mali_auth_clear_range((uintptr_t)pc, psz);
    mtl_pool_del(pc);
    nvn_dirty_remove_range(pc);
    for (size_t i = 0; i < 65536 / 4; i++) ((uint32_t *)pc)[i] = 0x778899AAu;
    nvn_dirty_add_range(pc, psz);
    mtl_pool_add(pc, psz);
    mtl_pool_need(pc, psz, "m6e reuse");
    vka_mali_sync_reset();
    vka_mali_sync_ro((uintptr_t)pc, 65536);
    struct { uint64_t s, d, n; } cp3 = {(uintptr_t)pc, (uintptr_t)pc + 65536, 64};
    p = rec(cmd, OP_COPY_B2B, &cp3, sizeof cp3); p = rec(p, OP_END, NULL, 0);
    mtl_sub_begin(); mtl_exec(cmd); uint64_t f4 = mtl_sub_commit();
    if (!mtl_wait(f4, 2000000000ull)) ok = 0;
    vka_mali_sync_from_gpu((uintptr_t)pc + 65536, 64);
    if (((const uint32_t *)(pc + 65536))[0] != 0x778899AAu) {
        VLOG("selftest: m6e pool-reuse FAIL (got %#x want 0x778899aa)", ((const uint32_t *)(pc + 65536))[0]);
        ok = 0;
    }

    /* 5. OFF fallback: vka_mali_sync_reset() clears cache and forces upload */
    vka_mali_set_upload_opt_override(0);
    vka_mali_sync_reset();
    uint64_t b2 = atomic_load_explicit(&g_m5b_diag.bytes_to_gpu, memory_order_relaxed);
    vka_mali_sync_ro((uintptr_t)pc, 4096);
    uint64_t b3 = atomic_load_explicit(&g_m5b_diag.bytes_to_gpu, memory_order_relaxed);
    if (b3 <= b2) {
        VLOG("selftest: m6e off-fallback FAIL (b2=%llu b3=%llu)", (unsigned long long)b2, (unsigned long long)b3);
        ok = 0;
    }

    mtl_pool_del(pc);
    nvn_dirty_remove_range(pc);
    munmap(pc, psz);
    vka_mali_set_upload_opt_override(-1);
    vka_tex_set_readback_opt_override(-1);
    if (!ok) bad++;
    VLOG("selftest: m6e upload-opt: %s", ok ? "PASS" : "FAIL");
    return bad;
}

/* M6F.4: Verify Mali TBDR/CSF render-pass split avoidance (DM_VK_MALI_ARCH_OPT=0/1) */
static int mali_arch_opt_selftest(prog_t *gp, tex_t *t, uint8_t *vbuf, uint8_t *ubo, uint8_t *rb) {
    if (!V.mali_staging) return 0;
    extern uint64_t vka_n_rp;
    uint8_t *acmd = malloc(32768);
    if (!acmd) return 1;
    int bad = 0, ok = 1;
    p_set_rt rt; memset(&rt, 0, sizeof rt); rt.n = 1; rt.color[0] = t;
    p_scissor all = {0, 0, 1 << 16, 1 << 16};
    p_clear_color cc = {0, 0xf, {0.0f, 1.0f, 0.0f, 1.0f}};
    p_bind_program bp = {gp, 0x03};
    p_bind_state cs_; memset(&cs_, 0, sizeof cs_); cs_.kind = 1; color_st col = {0, NVN_LOGIC_OP_COPY, NVN_ALPHA_FUNC_GREATER}; memcpy(cs_.bytes, &col, sizeof col);
    p_alpha_ref ar = {0.5f};
    p_bind_vattr va; memset(&va, 0, sizeof va); va.first = 0; va.n = 2;
    va_st a0 = {0x16, 0, 0}, a1 = {0x16, 8, 0}; memcpy(&va.st[0], &a0, 4); memcpy(&va.st[1], &a1, 4);
    p_bind_vstream vs; memset(&vs, 0, sizeof vs); vs.first = 0; vs.n = 1; vs.st[0] = (vs_st){16, 0};
    p_bind_vbuf vb; memset(&vb, 0, sizeof vb); vb.first = 0; vb.n = 1; vb.r[0] = (NVNbufferRange){(uintptr_t)vbuf, 48};
    p_bind_buf ub = {0, 0, (uintptr_t)ubo, 256};
    p_bind_handles th; memset(&th, 0, sizeof th); th.stage = 1; th.first = 0; th.n = 1; th.h[0] = 300 | 5ull << 20;
    p_viewports vp; memset(&vp, 0, sizeof vp); vp.first = 0; vp.n = 1; vp.v[0][2] = 1280; vp.v[0][3] = 720; vp.v[0][5] = 1;
    p_draw dr; memset(&dr, 0, sizeof dr); dr.prim = NVN_DRAW_PRIMITIVE_TRIANGLES; dr.count = 3; dr.instances = 1;
    p_copy_b2t cp_out; memset(&cp_out, 0, sizeof cp_out); cp_out.src = (uintptr_t)rb; cp_out.tex = t; cp_out.r = (NVNcopyRegion){100, 100, 0, 1, 1, 1};

    /* 1. ARCH_OPT=1: 165 draws in one pass must NOT split mid-pass (passes delta == 1) */
    vka_mali_set_arch_opt_override(1);
    uint64_t rp0 = vka_n_rp;
    uint64_t av0 = atomic_load_explicit(&g_m5b_diag.arch_opt_pass_splits_avoided, memory_order_relaxed);
    uint8_t *p = rec(acmd, OP_SET_RT, &rt, sizeof rt);
    p = rec(p, OP_SCISSOR, &all, sizeof all);
    p = rec(p, OP_CLEAR_COLOR, &cc, sizeof cc);
    p = rec(p, OP_BIND_PROGRAM, &bp, sizeof bp);
    p = rec(p, OP_BIND_VATTR, &va, sizeof va);
    p = rec(p, OP_BIND_VSTREAM, &vs, sizeof vs);
    p = rec(p, OP_BIND_VBUF, &vb, sizeof vb);
    p = rec(p, OP_BIND_STATE, &cs_, 4 + sizeof col);
    p = rec(p, OP_ALPHA_REF, &ar, sizeof ar);
    p = rec(p, OP_BIND_UBO, &ub, sizeof ub);
    p = rec(p, OP_BIND_TEX, &th, sizeof th);
    p = rec(p, OP_VIEWPORTS, &vp, sizeof vp);
    for (int i = 0; i < 165; i++) p = rec(p, OP_DRAW, &dr, sizeof dr);
    p = rec(p, OP_COPY_T2B, &cp_out, sizeof cp_out);
    p = rec(p, OP_END, NULL, 0);
    mtl_sub_begin(); mtl_exec(acmd); uint64_t f1 = mtl_sub_commit();
    if (!mtl_wait(f1, 2000000000ull)) ok = 0;
    uint64_t rp1 = vka_n_rp;
    uint64_t av1 = atomic_load_explicit(&g_m5b_diag.arch_opt_pass_splits_avoided, memory_order_relaxed);
    vka_mali_sync_from_gpu((uintptr_t)rb, 16);
    uint32_t px1 = 0; memcpy(&px1, rb, 4);
    if (rp1 - rp0 != 1 || av1 <= av0 || px1 != 0xff00ff00u) {
        VLOG("selftest: m6f arch_opt=1 FAIL (rp_delta=%llu av_delta=%llu px=%#x want 0xff00ff00)",
             (unsigned long long)(rp1 - rp0), (unsigned long long)(av1 - av0), px1);
        ok = 0;
    }

    /* 2. ARCH_OPT=0: fallback splits mid-pass at 150 draws (passes delta >= 2) and preserves output */
    vka_mali_set_arch_opt_override(0);
    uint64_t rp2 = vka_n_rp;
    p = rec(acmd, OP_SET_RT, &rt, sizeof rt);
    p = rec(p, OP_SCISSOR, &all, sizeof all);
    p = rec(p, OP_CLEAR_COLOR, &cc, sizeof cc);
    p = rec(p, OP_BIND_PROGRAM, &bp, sizeof bp);
    p = rec(p, OP_BIND_VATTR, &va, sizeof va);
    p = rec(p, OP_BIND_VSTREAM, &vs, sizeof vs);
    p = rec(p, OP_BIND_VBUF, &vb, sizeof vb);
    p = rec(p, OP_BIND_STATE, &cs_, 4 + sizeof col);
    p = rec(p, OP_ALPHA_REF, &ar, sizeof ar);
    p = rec(p, OP_BIND_UBO, &ub, sizeof ub);
    p = rec(p, OP_BIND_TEX, &th, sizeof th);
    p = rec(p, OP_VIEWPORTS, &vp, sizeof vp);
    for (int i = 0; i < 165; i++) p = rec(p, OP_DRAW, &dr, sizeof dr);
    p = rec(p, OP_COPY_T2B, &cp_out, sizeof cp_out);
    p = rec(p, OP_END, NULL, 0);
    mtl_sub_begin(); mtl_exec(acmd); uint64_t f2 = mtl_sub_commit();
    if (!mtl_wait(f2, 2000000000ull)) ok = 0;
    uint64_t rp3 = vka_n_rp;
    vka_mali_sync_from_gpu((uintptr_t)rb, 16);
    uint32_t px2 = 0; memcpy(&px2, rb, 4);
    if (rp3 - rp2 < 2 || px2 != 0xff00ff00u) {
        VLOG("selftest: m6f arch_opt=0 FAIL (rp_delta=%llu px=%#x want 0xff00ff00)", (unsigned long long)(rp3 - rp2), px2);
        ok = 0;
    }

    free(acmd);
    vka_mali_set_arch_opt_override(-1);
    if (!ok) bad++;
    VLOG("selftest: m6f arch-opt: %s", ok ? "PASS" : "FAIL");
    return bad;
}

// PEANUTS(mali-port M9B-4): Production-path BCn alias selftest suite (DM_VK_BC_ALIAS_TEST=1).
static void st_alias_make_block(int nvn_fmt, uint32_t bx, uint32_t by, uint32_t lv, uint32_t ly,
                                uint32_t salt, uint8_t out[16]) {
    memset(out, 0, 16);
    if (salt == 0xFFFFFFFFu) {
        // Pure opaque white block for deterministic draw-path tint verification.
        if (nvn_fmt == NVN_FORMAT_RGBA_DXT1 || nvn_fmt == NVN_FORMAT_RGB_DXT1) {
            out[0] = 0xFF; out[1] = 0xFF; out[2] = 0xFF; out[3] = 0xFF;
            memset(out + 4, 0x00, 4);
        } else if (nvn_fmt == NVN_FORMAT_RGBA_DXT5) {
            out[0] = 0xFF; out[1] = 0xFF; memset(out + 2, 0x00, 6);
            out[8] = 0xFF; out[9] = 0xFF; out[10] = 0xFF; out[11] = 0xFF;
            memset(out + 12, 0x00, 4);
        } else {
            out[0] = 0x40;
            for (int i = 1; i < 8; i++) out[i] = 0xFF;
            out[8] = 0x01;
        }
        return;
    }
    uint32_t h = salt * 747796405u + (bx + 1u) * 2891336453u + (by + 1u) * 1597334677u +
                 (lv + 1u) * 2246822519u + (ly + 1u) * 3266489917u;
    if (nvn_fmt == NVN_FORMAT_RGBA_DXT1 || nvn_fmt == NVN_FORMAT_RGB_DXT1) {
        uint16_t c0 = (uint16_t)((h & 0xFFFFu) | 0x0821u);
        uint16_t c1 = (uint16_t)(((h >> 16) & 0xFFFFu) | 0x8410u);
        if ((salt & 1u) ? (c0 <= c1) : (c0 >= c1)) { uint16_t t = c0; c0 = c1; c1 = t; }
        if (c0 == c1) c0 ^= 0xF800u;
        out[0] = (uint8_t)(c0 & 0xFF); out[1] = (uint8_t)(c0 >> 8);
        out[2] = (uint8_t)(c1 & 0xFF); out[3] = (uint8_t)(c1 >> 8);
        out[4] = (uint8_t)(0xE4 ^ (h & 0xFF));
        out[5] = (uint8_t)(0x1B ^ ((h >> 8) & 0xFF));
        out[6] = (uint8_t)(0x4E ^ ((h >> 16) & 0xFF));
        out[7] = (uint8_t)(0xB1 ^ ((h >> 24) & 0xFF));
    } else if (nvn_fmt == NVN_FORMAT_RGBA_DXT5) {
        out[0] = (uint8_t)(0xE0 | (h & 0x1F));
        out[1] = (uint8_t)(0x20 | ((h >> 5) & 0x3F));
        uint32_t h2 = h ^ 0x9E3779B9u;
        for (int i = 2; i < 8; i++) out[i] = (uint8_t)((h2 >> ((i - 2) * 4)) & 0xFF);
        uint8_t cblk[16];
        st_alias_make_block(NVN_FORMAT_RGBA_DXT1, bx, by, lv, ly, salt ^ 0x5555u, cblk);
        memcpy(out + 8, cblk, 8);
    } else {
        // Valid Mode 6 BC7 block (7-bit mode prefix bit6=1 -> byte[0] low 7 bits = 0x40).
        out[0] = (uint8_t)(0x40 | (h & 0x80u));
        uint32_t x = h;
        for (int i = 1; i < 16; i++) {
            x = x * 1664525u + 1013904223u + (uint32_t)i * 97u;
            out[i] = (uint8_t)(x >> 24);
        }
    }
}

static void st_alias_write_stage(uint8_t *stage_ptr, uint32_t stage_stride,
                                 uint32_t bx0, uint32_t by0, uint32_t bw, uint32_t bh,
                                 uint32_t lv, uint32_t ly, int nvn_fmt, uint32_t bpb, uint32_t salt,
                                 uint8_t *ref_raw, uint32_t ref_sw) {
    uint8_t blk[16];
    for (uint32_t dy = 0; dy < bh; dy++) {
        for (uint32_t dx = 0; dx < bw; dx++) {
            st_alias_make_block(nvn_fmt, bx0 + dx, by0 + dy, lv, ly, salt, blk);
            if (stage_ptr) {
                memcpy(stage_ptr + (size_t)dy * stage_stride + (size_t)dx * bpb, blk, bpb);
            }
            if (ref_raw) {
                memcpy(ref_raw + ((size_t)(by0 + dy) * ref_sw + (bx0 + dx)) * bpb, blk, bpb);
            }
        }
    }
}

static int st_alias_read_roi(uint64_t serial, uint32_t lv, uint32_t ly,
                             uint32_t rx, uint32_t ry, uint32_t rw, uint32_t rh,
                             uint8_t *out_rgba) {
    vka_img *im = vka_tex_acquire(serial);
    if (!im || !im->img || !im->inited) {
        if (im) vka_tex_drop(im);
        VLOG("selftest: bc_alias readback missing image serial=%llu", (unsigned long long)serial);
        return 0;
    }
    VkDeviceSize nbytes = (VkDeviceSize)rw * rh * 4u;
    vcap_hbuf hb = {0};
    if (!vcap_hbuf_make(&hb, nbytes)) { vka_tex_drop(im); return 0; }
    VkCommandBuffer ocb = vcap_cb_begin();
    if (!ocb) { vcap_hbuf_free(&hb); vka_tex_drop(im); return 0; }
    VkBufferImageCopy r = {0, 0, 0, {im->aspect, lv, ly, 1}, {(int32_t)rx, (int32_t)ry, 0}, {rw, rh, 1}};
    vk.vkCmdCopyImageToBuffer(ocb, im->img, VK_IMAGE_LAYOUT_GENERAL, hb.b, 1, &r);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                          .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                          .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vk.vkCmdPipelineBarrier(ocb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                            0, 1, &mb, 0, NULL, 0, NULL);
    int ok = vcap_cb_run(ocb);
    if (ok) memcpy(out_rgba, hb.p, (size_t)nbytes);
    vcap_hbuf_free(&hb);
    vka_tex_drop(im);
    return ok;
}

static int st_alias_check_roi(const char *tag, uint64_t serial, int nvn_fmt,
                              const uint8_t *ref_raw, uint32_t dw, uint32_t dh,
                              uint32_t lv, uint32_t ly,
                              uint32_t rx, uint32_t ry, uint32_t rw, uint32_t rh) {
    size_t full_sz = (size_t)dw * dh * 4u;
    size_t roi_sz = (size_t)rw * rh * 4u;
    uint8_t *want = malloc(full_sz);
    uint8_t *got = malloc(roi_sz);
    if (!want || !got) { free(want); free(got); return 1; }
    int rc = vka_bc_decode_alias(nvn_fmt, ref_raw, want, dw, dh, 0);
    if (rc || !st_alias_read_roi(serial, lv, ly, rx, ry, rw, rh, got)) {
        VLOG("selftest: bc_alias %s lv=%u ly=%u readback/decode failed (rc=%d)", tag, lv, ly, rc);
        free(want); free(got);
        return 1;
    }
    int mismatches = 0;
    for (uint32_t y = 0; y < rh; y++) {
        for (uint32_t x = 0; x < rw; x++) {
            const uint8_t *gp = got + ((size_t)y * rw + x) * 4u;
            const uint8_t *wp = want + ((size_t)(ry + y) * dw + (rx + x)) * 4u;
            int max_diff = 0;
            for (int c = 0; c < 4; c++) {
                int d = abs((int)gp[c] - (int)wp[c]);
                if (d > max_diff) max_diff = d;
            }
            if (max_diff > 2) {
                if (mismatches < 4) {
                    uint32_t g32, w32; memcpy(&g32, gp, 4); memcpy(&w32, wp, 4);
                    VLOG("selftest: bc_alias %s lv=%u ly=%u mismatch at (%u,%u): got=%08x want=%08x (max_diff=%d)",
                         tag, lv, ly, rx + x, ry + y, g32, w32, max_diff);
                }
                mismatches++;
            }
        }
    }
    free(want); free(got);
    return mismatches != 0;
}

static uint8_t *st_alias_add_copy_t2t(uint8_t *p, uint8_t *stage_base, size_t *stage_off,
                                      tex_t *stages, int *nstg, int max_stg,
                                      int raw_fmt, const tex_t *dst_raw,
                                      uint32_t lv, uint32_t ly,
                                      uint32_t bx, uint32_t by, uint32_t bw, uint32_t bh,
                                      int nvn_fmt, uint32_t bpb, uint32_t salt,
                                      uint8_t *ref_raw, uint32_t ref_sw) {
    if (*nstg >= max_stg) return p;
    size_t row_bytes = (size_t)bw * bpb;
    size_t align = (row_bytes + 31u) & ~(size_t)31u;
    size_t need = align * bh;
    *stage_off = (*stage_off + 4095u) & ~(size_t)4095u;
    uint8_t *smem = stage_base + *stage_off;
    *stage_off += need;
    st_alias_write_stage(smem, (uint32_t)align, bx, by, bw, bh, lv, ly, nvn_fmt, bpb, salt, ref_raw, ref_sw);

    tex_t *st = &stages[(*nstg)++];
    memset(st, 0, sizeof *st);
    st->magic = MAGIC('T', 'E', 'X', 0);
    st->d.target = NVN_TEXTURE_TARGET_2D;
    st->d.format = raw_fmt;
    st->d.flags = NVN_TEXTURE_FLAGS_LINEAR;
    st->d.stride = (uint32_t)align;
    st->d.width = bw; st->d.height = bh; st->d.depth = 1; st->d.levels = 1;
    nvn_tex_layout(&st->d, &st->L);
    st->mem = smem; st->serial = nvn_new_serial();
    mtl_tex_init(st); mtl_tex_cpu_written(st);

    p_copy_t2t c; memset(&c, 0, sizeof c);
    c.src = st; c.dst = dst_raw;
    c.has_dv = 1;
    c.dv.set_levels = 1; c.dv.base_level = (uint8_t)lv; c.dv.nlevels = 1;
    if (dst_raw->d.target == NVN_TEXTURE_TARGET_2D_ARRAY) {
        c.dv.set_layers = 1; c.dv.min_layer = (uint16_t)ly; c.dv.nlayers = 1;
    }
    c.sr = (NVNcopyRegion){0, 0, 0, (int)bw, (int)bh, 1};
    c.dr = (NVNcopyRegion){(int)bx, (int)by, 0, (int)bw, (int)bh, 1};
    return rec(p, OP_COPY_T2T, &c, sizeof c);
}

static uint8_t *st_alias_emit_draw(uint8_t *p, const tex_t *rt, const prog_t *gp,
                                   uint8_t *vbuf, uint8_t *ubo, uint8_t *rb, int tex_id) {
    p_set_rt srt; memset(&srt, 0, sizeof srt); srt.n = 1; srt.color[0] = rt;
    p_scissor all = {0, 0, 1 << 16, 1 << 16};
    p_clear_color cc = {0, 0xf, {0, 0, 0, 1}};
    p_bind_program bp = {gp, 0x3};
    p_bind_state cs_; memset(&cs_, 0, sizeof cs_); cs_.kind = 1;
    color_st col = {0, NVN_LOGIC_OP_COPY, NVN_ALPHA_FUNC_GREATER}; memcpy(cs_.bytes, &col, sizeof col);
    p_alpha_ref ar = {0.5f};
    p_bind_vattr va; memset(&va, 0, sizeof va); va.first = 0; va.n = 2;
    va_st a0 = {0x16, 0, 0}, a1 = {0x16, 8, 0}; memcpy(&va.st[0], &a0, 4); memcpy(&va.st[1], &a1, 4);
    p_bind_vstream vs; memset(&vs, 0, sizeof vs); vs.first = 0; vs.n = 1; vs.st[0] = (vs_st){16, 0};
    p_bind_vbuf vb; memset(&vb, 0, sizeof vb); vb.first = 0; vb.n = 1; vb.r[0] = (NVNbufferRange){(uintptr_t)vbuf, 48};
    p_bind_buf ub = {0, 0, (uintptr_t)ubo, 256};
    p_bind_handles th; memset(&th, 0, sizeof th); th.stage = 1; th.first = 0; th.n = 1; th.h[0] = (uint64_t)tex_id | (6ull << 20);
    p_viewports vp; memset(&vp, 0, sizeof vp); vp.first = 0; vp.n = 1; vp.v[0][2] = 64; vp.v[0][3] = 64; vp.v[0][5] = 1;
    p_draw dr; memset(&dr, 0, sizeof dr); dr.prim = NVN_DRAW_PRIMITIVE_TRIANGLES; dr.count = 3; dr.instances = 1;
    p = rec(p, OP_SET_RT, &srt, sizeof srt); p = rec(p, OP_SCISSOR, &all, sizeof all); p = rec(p, OP_CLEAR_COLOR, &cc, sizeof cc);
    p = rec(p, OP_BIND_PROGRAM, &bp, sizeof bp); p = rec(p, OP_BIND_VATTR, &va, sizeof va); p = rec(p, OP_BIND_VSTREAM, &vs, sizeof vs); p = rec(p, OP_BIND_VBUF, &vb, sizeof vb);
    p = rec(p, OP_BIND_STATE, &cs_, 4 + sizeof col); p = rec(p, OP_ALPHA_REF, &ar, sizeof ar); p = rec(p, OP_BIND_UBO, &ub, sizeof ub);
    p = rec(p, OP_BIND_TEX, &th, sizeof th); p = rec(p, OP_VIEWPORTS, &vp, sizeof vp); p = rec(p, OP_DRAW, &dr, sizeof dr);
    if (rb) {
        p_copy_b2t rb_px; memset(&rb_px, 0, sizeof rb_px); rb_px.src = (uintptr_t)rb; rb_px.tex = rt; rb_px.r = (NVNcopyRegion){32, 32, 0, 1, 1, 1};
        p = rec(p, OP_COPY_T2B, &rb_px, sizeof rb_px);
    }
    return p;
}

static int mali_bc_alias_selftest(ANativeWindow *w) {
    (void)w;
    int bad = 0;
    size_t sz = 48u << 20;
    uint8_t *base = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0), *anon = base;
    if (base == MAP_FAILED) { VRED("selftest: bc_alias no address space"); return 1; }
    mtl_pool_add(base, sz); mtl_pool_need(base, sz, "bc alias selftest");
    int placed = vka_addr((uintptr_t)base, sz, NULL, NULL, NULL), mapped = 0;
    if (!placed) {
        mtl_pool_del(base);
        uint8_t *m = vka_mem_mapped(sz);
        if (m) { base = m; mapped = 1; mtl_pool_add(base, sz); }
    }
    if (!placed && !mapped) {
        VRED("selftest: bc_alias no Vulkan pool memory (placed=0 mapped=0)");
        mtl_pool_del(base); munmap(anon, sz);
        return 1;
    }

    int alias_on = VKA_ENV("DM_VK_MALI_BC_ALIAS", 0);
    int dec_mode = VKA_ENV("DM_VK_MALI_BC_DECODE", 0);
    uint64_t cpu0 = 0, gpu0 = 0, full0 = 0, part0 = 0, fail0 = 0;
    vka_tex_bc_alias_stats(&cpu0, &gpu0, &full0, &part0, &fail0);

    uint8_t *stage_mem = base;                     // 0 .. 16 MiB
    uint8_t *alias_mem = base + (16u << 20);       // 16 .. 32 MiB
    uint8_t *rt_mem    = base + (32u << 20);       // 32 .. 34 MiB
    uint8_t *vbuf      = base + (34u << 20);
    uint8_t *ubo       = base + (35u << 20);
    uint8_t *rb        = base + (36u << 20);

    // Shader library + sampler for same-CB draw verification (production bc_sync_reads path).
    uint8_t *limg = NULL; size_t lsz = 0; vka_shlib L; char err[200] = "";
    limg = lib_make(&lsz);
    if (!vka_shlib_check(&L, limg, lsz, DMSH_CHAIN, DMSH_VK_CHAIN, NULL, NULL, err, sizeof err)) {
        VRED("selftest: bc_alias shlib failed: %s", err);
        mtl_pool_del(base); if (!mapped) munmap(anon, sz); free(limg);
        return 1;
    }
    vka_progsh gps; memset(&gps, 0, sizeof gps);
    gps.sh[0] = vka_shader_make(&L, K_VS); gps.sh[1] = vka_shader_make(&L, K_FS);
    prog_t gp; memset(&gp, 0, sizeof gp);
    gp.magic = MAGIC('P', 'R', 'O', 'G'); gp.nstage = 2; gp.serial = nvn_new_serial();
    vka_prog_put(gp.serial, &gps);

    tex_t rt; memset(&rt, 0, sizeof rt);
    rt.magic = MAGIC('T', 'E', 'X', 0); rt.d.target = NVN_TEXTURE_TARGET_2D;
    rt.d.format = NVN_FORMAT_RGBA8; rt.d.width = 64; rt.d.height = 64; rt.d.depth = 1; rt.d.levels = 1;
    nvn_tex_layout(&rt.d, &rt.L); rt.mem = rt_mem; rt.serial = nvn_new_serial(); mtl_tex_init(&rt);

    samp_par sp; memset(&sp, 0, sizeof sp);
    sp.minf = NVN_MIN_FILTER_NEAREST; sp.magf = NVN_MAG_FILTER_NEAREST;
    sp.ws = sp.wt = sp.wr = NVN_WRAP_MODE_CLAMP_TO_EDGE; sp.lod_max = 1000; sp.aniso = 1;
    mtl_reg_samp(6, &sp);
    if (!vka_samp_id_rec(6, VK_FORMAT_R8G8B8A8_UNORM)) { VRED("selftest: bc_alias missing sampler"); bad++; }

    uint8_t *cmd = malloc(65536);
    tex_t stages[24];
    int nstg = 0; size_t stg_off = 0;
    uint64_t q = nvn_new_serial();
    mtl_queue_activate(q);

    // ----- Subtest 1: 13x7 BC1_RGBA 2D (3 mips, edge block + same-CB OP_DRAW sampling) -----
    {
        uint32_t mw[3] = {13, 6, 3}, mh[3] = {7, 3, 1}, sw[3] = {4, 2, 1}, sh[3] = {2, 1, 1};
        uint8_t *ref0 = malloc((size_t)sw[0] * sh[0] * 8u);
        uint8_t *ref1 = malloc((size_t)sw[1] * sh[1] * 8u);
        uint8_t *ref2 = malloc((size_t)sw[2] * sh[2] * 8u);
        uint8_t *refs[3] = {ref0, ref1, ref2};

        tex_t src, dst; memset(&src, 0, sizeof src); memset(&dst, 0, sizeof dst);
        src.magic = dst.magic = MAGIC('T', 'E', 'X', 0);
        src.d.target = dst.d.target = NVN_TEXTURE_TARGET_2D;
        src.d.format = NVN_FORMAT_RG32UI; dst.d.format = NVN_FORMAT_RGBA_DXT1;
        src.d.width = 4; src.d.height = 2; src.d.depth = 1; src.d.levels = 3;
        dst.d.width = 13; dst.d.height = 7; dst.d.depth = 1; dst.d.levels = 3;
        nvn_tex_layout(&src.d, &src.L); nvn_tex_layout(&dst.d, &dst.L);
        src.mem = dst.mem = alias_mem; src.serial = nvn_new_serial(); dst.serial = nvn_new_serial();
        memset(alias_mem, 0, dst.L.size > src.L.size ? dst.L.size : src.L.size);
        mtl_tex_init(&src); mtl_tex_init(&dst);
        mtl_tex_cpu_written(&src); mtl_tex_cpu_written(&dst);
        mtl_reg_tex(310, &dst, NULL);

        float u_edge = 12.5f / 13.0f, v_edge = 1.5f / 7.0f;
        float tri[3][4] = {{-1.0f, -1.0f, u_edge, v_edge}, {3.0f, -1.0f, u_edge, v_edge}, {-1.0f, 3.0f, u_edge, v_edge}};
        memcpy(vbuf, tri, sizeof tri);
        float uval[8] = {1, 0, 0, 0, 1, 1, 0, 0};
        memcpy(ubo, uval, sizeof uval);

        // Materialize dst first, then fill all 3 mips and flush.
        uint8_t *p = cmd;
        p = st_alias_emit_draw(p, &rt, &gp, vbuf, ubo, NULL, 310);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd);
        if (!mtl_wait(mtl_sub_commit(), 2000000000ull)) bad++;

        p = cmd;
        for (uint32_t lv = 0; lv < 3; lv++) {
            p = st_alias_add_copy_t2t(p, stage_mem, &stg_off, stages, &nstg, 24,
                                      NVN_FORMAT_RG32UI, &src, lv, 0, 0, 0, sw[lv], sh[lv],
                                      NVN_FORMAT_RGBA_DXT1, 8, 100u + lv, refs[lv], sw[lv]);
        }
        p = st_alias_emit_draw(p, &rt, &gp, vbuf, ubo, NULL, 310);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd);
        if (!mtl_wait(mtl_sub_commit(), 2000000000ull)) bad++;

        // Same-CB partial edge update at (bx=3, by=0) to opaque white + OP_DRAW sampling pixel (12, 1) -> magenta.
        p = cmd;
        p = st_alias_add_copy_t2t(p, stage_mem, &stg_off, stages, &nstg, 24,
                                  NVN_FORMAT_RG32UI, &src, 0, 0, 3, 0, 1, 1,
                                  NVN_FORMAT_RGBA_DXT1, 8, 0xFFFFFFFFu, refs[0], sw[0]);
        p = st_alias_emit_draw(p, &rt, &gp, vbuf, ubo, rb, 310);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd);
        if (!mtl_wait(mtl_sub_commit(), 2000000000ull)) bad++;

        uint32_t drawn = 0; memcpy(&drawn, rb, 4);
        int draw_ok = (drawn == 0xFFFF00FFu);
        VLOG("selftest: bc_alias 13x7 same-CB draw edge=(12,1): got=%08x want=ffff00ff (%s)", drawn, draw_ok ? "PASS" : "FAIL");
        if (!draw_ok) bad++;

        int s1_bad = 0;
        for (uint32_t lv = 0; lv < 3; lv++) {
            s1_bad += st_alias_check_roi("bc1_13x7_2d", dst.serial, NVN_FORMAT_RGBA_DXT1, refs[lv], mw[lv], mh[lv], lv, 0, 0, 0, mw[lv], mh[lv]);
        }
        VLOG("selftest: bc_alias 13x7 3-mip 2D pixel check: %s", s1_bad ? "FAIL" : "PASS");
        bad += s1_bad;

        mtl_reg_tex(310, NULL, NULL);
        mtl_tex_release(&src); mtl_tex_release(&dst);
        for (int i = 0; i < nstg; i++) mtl_tex_release(&stages[i]);
        nstg = 0; stg_off = 0;
        free(ref0); free(ref1); free(ref2);
    }

    // ----- Subtest 2: 13x7 3-mip 2-layer 2D_ARRAY (partial mips/layers, overlapping WAW, >8 rect escalation) -----
    {
        uint32_t mw[3] = {13, 6, 3}, mh[3] = {7, 3, 1}, sw[3] = {4, 2, 1}, sh[3] = {2, 1, 1};
        uint8_t *refs[3][2];
        for (uint32_t lv = 0; lv < 3; lv++) for (uint32_t ly = 0; ly < 2; ly++) refs[lv][ly] = malloc((size_t)sw[lv] * sh[lv] * 8u);

        tex_t src, dst; memset(&src, 0, sizeof src); memset(&dst, 0, sizeof dst);
        src.magic = dst.magic = MAGIC('T', 'E', 'X', 0);
        src.d.target = dst.d.target = NVN_TEXTURE_TARGET_2D_ARRAY;
        src.d.format = NVN_FORMAT_RG32UI; dst.d.format = NVN_FORMAT_RGBA_DXT1;
        src.d.width = 4; src.d.height = 2; src.d.depth = 2; src.d.levels = 3;
        dst.d.width = 13; dst.d.height = 7; dst.d.depth = 2; dst.d.levels = 3;
        nvn_tex_layout(&src.d, &src.L); nvn_tex_layout(&dst.d, &dst.L);
        src.mem = dst.mem = alias_mem; src.serial = nvn_new_serial(); dst.serial = nvn_new_serial();
        memset(alias_mem, 0, dst.L.size > src.L.size ? dst.L.size : src.L.size);
        mtl_tex_init(&src); mtl_tex_init(&dst);
        mtl_tex_cpu_written(&src); mtl_tex_cpu_written(&dst);
        view_t v2d; memset(&v2d, 0, sizeof v2d);
        v2d.set_target = 1; v2d.target = NVN_TEXTURE_TARGET_2D;
        v2d.set_layers = 1; v2d.min_layer = 0; v2d.nlayers = 1;
        mtl_reg_tex(311, &dst, &v2d);

        // Materialize 2D_ARRAY dst via layer-0 2D view draw before alias copies.
        uint8_t *p = cmd;
        p = st_alias_emit_draw(p, &rt, &gp, vbuf, ubo, NULL, 311);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd);
        if (!mtl_wait(mtl_sub_commit(), 2000000000ull)) bad++;

        // Initial fill all mips & layers.
        p = cmd;
        for (uint32_t lv = 0; lv < 3; lv++) {
            for (uint32_t ly = 0; ly < 2; ly++) {
                p = st_alias_add_copy_t2t(p, stage_mem, &stg_off, stages, &nstg, 24,
                                          NVN_FORMAT_RG32UI, &src, lv, ly, 0, 0, sw[lv], sh[lv],
                                          NVN_FORMAT_RGBA_DXT1, 8, 200u + lv * 10u + ly, refs[lv][ly], sw[lv]);
            }
        }
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd);
        if (!mtl_wait(mtl_sub_commit(), 2000000000ull)) bad++;
        p = rec(cmd, OP_END, NULL, 0); mtl_sub_begin(); mtl_exec(cmd);
        if (!mtl_wait(mtl_sub_commit(), 2000000000ull)) bad++;
        for (int i = 0; i < nstg; i++) mtl_tex_release(&stages[i]);
        nstg = 0; stg_off = 0;

        // Overlapping dirty rects on lv=0 ly=1 + mip1 right block + mip2 tail on ly=1 (ly=0 stays untouched!).
        p = cmd;
        p = st_alias_add_copy_t2t(p, stage_mem, &stg_off, stages, &nstg, 24,
                                  NVN_FORMAT_RG32UI, &src, 0, 1, 0, 0, 2, 2,
                                  NVN_FORMAT_RGBA_DXT1, 8, 301u, refs[0][1], sw[0]);
        p = st_alias_add_copy_t2t(p, stage_mem, &stg_off, stages, &nstg, 24,
                                  NVN_FORMAT_RG32UI, &src, 0, 1, 1, 0, 2, 1,
                                  NVN_FORMAT_RGBA_DXT1, 8, 302u, refs[0][1], sw[0]);
        p = st_alias_add_copy_t2t(p, stage_mem, &stg_off, stages, &nstg, 24,
                                  NVN_FORMAT_RG32UI, &src, 1, 1, 1, 0, 1, 1,
                                  NVN_FORMAT_RGBA_DXT1, 8, 303u, refs[1][1], sw[1]);
        p = st_alias_add_copy_t2t(p, stage_mem, &stg_off, stages, &nstg, 24,
                                  NVN_FORMAT_RG32UI, &src, 2, 1, 0, 0, 1, 1,
                                  NVN_FORMAT_RGBA_DXT1, 8, 304u, refs[2][1], sw[2]);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd);
        if (!mtl_wait(mtl_sub_commit(), 2000000000ull)) bad++;
        // Submit an empty noop submission so vka_tex_prepare flushes bc_sync queue before readback.
        p = rec(cmd, OP_END, NULL, 0); mtl_sub_begin(); mtl_exec(cmd);
        if (!mtl_wait(mtl_sub_commit(), 2000000000ull)) bad++;
        for (int i = 0; i < nstg; i++) mtl_tex_release(&stages[i]);
        nstg = 0; stg_off = 0;

        int s2a_bad = 0;
        for (uint32_t lv = 0; lv < 3; lv++) {
            for (uint32_t ly = 0; ly < 2; ly++) {
                s2a_bad += st_alias_check_roi("bc1_arr_partial_waw", dst.serial, NVN_FORMAT_RGBA_DXT1,
                                              refs[lv][ly], mw[lv], mh[lv], lv, ly, 0, 0, mw[lv], mh[lv]);
            }
        }
        VLOG("selftest: bc_alias 13x7 2D_ARRAY partial+overlap+tail: %s", s2a_bad ? "FAIL" : "PASS");
        bad += s2a_bad;

        // >8 dirty rects escalation (10 small single-block writes before flush).
        p = cmd;
        for (int k = 0; k < 10; k++) {
            uint32_t lv = (k < 8) ? 0 : (k == 8 ? 1 : 2);
            uint32_t bx = (k < 8) ? (uint32_t)(k % 4) : (uint32_t)(k - 8);
            uint32_t by = (k < 8) ? (uint32_t)(k / 4) : 0;
            uint32_t ly = (uint32_t)(k & 1);
            if (lv == 2) bx = 0;
            p = st_alias_add_copy_t2t(p, stage_mem, &stg_off, stages, &nstg, 24,
                                      NVN_FORMAT_RG32UI, &src, lv, ly, bx, by, 1, 1,
                                      NVN_FORMAT_RGBA_DXT1, 8, 400u + (uint32_t)k, refs[lv][ly], sw[lv]);
        }
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd);
        if (!mtl_wait(mtl_sub_commit(), 2000000000ull)) bad++;
        p = rec(cmd, OP_END, NULL, 0); mtl_sub_begin(); mtl_exec(cmd);
        if (!mtl_wait(mtl_sub_commit(), 2000000000ull)) bad++;
        for (int i = 0; i < nstg; i++) mtl_tex_release(&stages[i]);
        nstg = 0; stg_off = 0;

        int s2b_bad = 0;
        for (uint32_t lv = 0; lv < 3; lv++) {
            for (uint32_t ly = 0; ly < 2; ly++) {
                s2b_bad += st_alias_check_roi("bc1_arr_gt8_escalate", dst.serial, NVN_FORMAT_RGBA_DXT1,
                                              refs[lv][ly], mw[lv], mh[lv], lv, ly, 0, 0, mw[lv], mh[lv]);
            }
        }
        VLOG("selftest: bc_alias 13x7 >8 dirty rect full escalation: %s", s2b_bad ? "FAIL" : "PASS");
        bad += s2b_bad;

        mtl_reg_tex(311, NULL, NULL);
        mtl_tex_release(&src); mtl_tex_release(&dst);
        for (uint32_t lv = 0; lv < 3; lv++) for (uint32_t ly = 0; ly < 2; ly++) free(refs[lv][ly]);
    }

    // ----- Subtest 3: 32x32 16-bpb BC3 (RGBA_DXT5) and BC7 (BPTC_UNORM) full + partial -----
    {
        const int fmts[2] = {NVN_FORMAT_RGBA_DXT5, NVN_FORMAT_BPTC_UNORM};
        const char *fnames[2] = {"bc3_32x32", "bc7_32x32"};
        for (int fi = 0; fi < 2; fi++) {
            uint8_t *ref = malloc(8u * 8u * 16u);
            tex_t src, dst; memset(&src, 0, sizeof src); memset(&dst, 0, sizeof dst);
            src.magic = dst.magic = MAGIC('T', 'E', 'X', 0);
            src.d.target = dst.d.target = NVN_TEXTURE_TARGET_2D;
            src.d.format = NVN_FORMAT_RGBA32UI; dst.d.format = fmts[fi];
            src.d.width = 8; src.d.height = 8; src.d.depth = 1; src.d.levels = 1;
            dst.d.width = 32; dst.d.height = 32; dst.d.depth = 1; dst.d.levels = 1;
            nvn_tex_layout(&src.d, &src.L); nvn_tex_layout(&dst.d, &dst.L);
            src.mem = dst.mem = alias_mem; src.serial = nvn_new_serial(); dst.serial = nvn_new_serial();
            memset(alias_mem, 0, dst.L.size > src.L.size ? dst.L.size : src.L.size);
            mtl_tex_init(&src); mtl_tex_init(&dst);
            mtl_tex_cpu_written(&src); mtl_tex_cpu_written(&dst);
            mtl_reg_tex(312, &dst, NULL);

            uint8_t *p = cmd;
            p = st_alias_emit_draw(p, &rt, &gp, vbuf, ubo, NULL, 312);
            p = rec(p, OP_END, NULL, 0);
            mtl_sub_begin(); mtl_exec(cmd); if (!mtl_wait(mtl_sub_commit(), 2000000000ull)) bad++;

            p = cmd;
            p = st_alias_add_copy_t2t(p, stage_mem, &stg_off, stages, &nstg, 24,
                                      NVN_FORMAT_RGBA32UI, &src, 0, 0, 0, 0, 8, 8,
                                      fmts[fi], 16, 500u + (uint32_t)fi, ref, 8);
            p = st_alias_emit_draw(p, &rt, &gp, vbuf, ubo, NULL, 312);
            p = rec(p, OP_END, NULL, 0);
            mtl_sub_begin(); mtl_exec(cmd); if (!mtl_wait(mtl_sub_commit(), 2000000000ull)) bad++;

            p = cmd;
            p = st_alias_add_copy_t2t(p, stage_mem, &stg_off, stages, &nstg, 24,
                                      NVN_FORMAT_RGBA32UI, &src, 0, 0, 2, 1, 4, 4,
                                      fmts[fi], 16, 600u + (uint32_t)fi, ref, 8);
            p = st_alias_emit_draw(p, &rt, &gp, vbuf, ubo, NULL, 312);
            p = rec(p, OP_END, NULL, 0);
            mtl_sub_begin(); mtl_exec(cmd); if (!mtl_wait(mtl_sub_commit(), 2000000000ull)) bad++;

            int fb = st_alias_check_roi(fnames[fi], dst.serial, fmts[fi], ref, 32, 32, 0, 0, 0, 0, 32, 32);
            VLOG("selftest: bc_alias %s (16bpb partial+sentinel): %s", fnames[fi], fb ? "FAIL" : "PASS");
            bad += fb;

            mtl_reg_tex(312, NULL, NULL);
            mtl_tex_release(&src); mtl_tex_release(&dst);
            for (int i = 0; i < nstg; i++) mtl_tex_release(&stages[i]);
            nstg = 0; stg_off = 0;
            free(ref);
        }
    }

    // ----- Subtest 4: Synthetic 4488x4488 BC1 atlas (1122x1122 blocks) full + small partial + large partial -----
    {
        const uint32_t dw = 4488, dh = 4488, sw = 1122, sh = 1122;
        uint8_t *ref = malloc((size_t)sw * sh * 8u);
        tex_t src, dst; memset(&src, 0, sizeof src); memset(&dst, 0, sizeof dst);
        src.magic = dst.magic = MAGIC('T', 'E', 'X', 0);
        src.d.target = dst.d.target = NVN_TEXTURE_TARGET_2D;
        src.d.format = NVN_FORMAT_RG32UI; dst.d.format = NVN_FORMAT_RGBA_DXT1;
        src.d.width = sw; src.d.height = sh; src.d.depth = 1; src.d.levels = 1;
        dst.d.width = dw; dst.d.height = dh; dst.d.depth = 1; dst.d.levels = 1;
        nvn_tex_layout(&src.d, &src.L); nvn_tex_layout(&dst.d, &dst.L);
        src.mem = dst.mem = alias_mem; src.serial = nvn_new_serial(); dst.serial = nvn_new_serial();
        memset(alias_mem, 0, dst.L.size > src.L.size ? dst.L.size : src.L.size);
        mtl_tex_init(&src); mtl_tex_init(&dst);
        mtl_tex_cpu_written(&src); mtl_tex_cpu_written(&dst);
        mtl_reg_tex(313, &dst, NULL);

        uint8_t *p = cmd;
        p = st_alias_emit_draw(p, &rt, &gp, vbuf, ubo, NULL, 313);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); if (!mtl_wait(mtl_sub_commit(), 10000000000ull)) bad++;

        p = cmd;
        p = st_alias_add_copy_t2t(p, stage_mem, &stg_off, stages, &nstg, 24,
                                  NVN_FORMAT_RG32UI, &src, 0, 0, 0, 0, sw, sh,
                                  NVN_FORMAT_RGBA_DXT1, 8, 700u, ref, sw);
        p = st_alias_emit_draw(p, &rt, &gp, vbuf, ubo, NULL, 313);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); if (!mtl_wait(mtl_sub_commit(), 10000000000ull)) bad++;
        for (int i = 0; i < nstg; i++) mtl_tex_release(&stages[i]);
        nstg = 0; stg_off = 0;

        // Small partial tile 32x32 blocks (128x128 px) + large partial tile 80x80 blocks (320x320 px).
        p = cmd;
        p = st_alias_add_copy_t2t(p, stage_mem, &stg_off, stages, &nstg, 24,
                                  NVN_FORMAT_RG32UI, &src, 0, 0, 500, 500, 32, 32,
                                  NVN_FORMAT_RGBA_DXT1, 8, 701u, ref, sw);
        p = st_alias_add_copy_t2t(p, stage_mem, &stg_off, stages, &nstg, 24,
                                  NVN_FORMAT_RG32UI, &src, 0, 0, 160, 160, 80, 80,
                                  NVN_FORMAT_RGBA_DXT1, 8, 702u, ref, sw);
        p = st_alias_emit_draw(p, &rt, &gp, vbuf, ubo, NULL, 313);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); if (!mtl_wait(mtl_sub_commit(), 10000000000ull)) bad++;

        int s4_bad = 0;
        s4_bad += st_alias_check_roi("4488_tl", dst.serial, NVN_FORMAT_RGBA_DXT1, ref, dw, dh, 0, 0, 0, 0, 64, 64);
        s4_bad += st_alias_check_roi("4488_small_tile_and_margin", dst.serial, NVN_FORMAT_RGBA_DXT1, ref, dw, dh, 0, 0, 1984, 1984, 160, 160);
        s4_bad += st_alias_check_roi("4488_large_tile_and_margin", dst.serial, NVN_FORMAT_RGBA_DXT1, ref, dw, dh, 0, 0, 624, 624, 352, 352);
        s4_bad += st_alias_check_roi("4488_br_corner", dst.serial, NVN_FORMAT_RGBA_DXT1, ref, dw, dh, 0, 0, 4424, 4424, 64, 64);
        VLOG("selftest: bc_alias 4488x4488 synthetic atlas (full+small+large tiles): %s", s4_bad ? "FAIL" : "PASS");
        bad += s4_bad;

        mtl_reg_tex(313, NULL, NULL);
        mtl_tex_release(&src); mtl_tex_release(&dst);
        for (int i = 0; i < nstg; i++) mtl_tex_release(&stages[i]);
        nstg = 0; stg_off = 0;
        free(ref);
    }

    uint64_t cpu1 = 0, gpu1 = 0, full1 = 0, part1 = 0, fail1 = 0;
    vka_tex_bc_alias_stats(&cpu1, &gpu1, &full1, &part1, &fail1);
    if (fail1 > fail0) {
        VRED("selftest: bc_alias failures incremented (%llu -> %llu)", (unsigned long long)fail0, (unsigned long long)fail1);
        bad++;
    }
    if (alias_on && V.mali_staging) {
        if ((full1 - full0) == 0 || (part1 - part0) == 0) {
            VRED("selftest: bc_alias ordered counters did not advance (full %llu->%llu partial %llu->%llu)",
                 (unsigned long long)full0, (unsigned long long)full1,
                 (unsigned long long)part0, (unsigned long long)part1);
            bad++;
        }
        if (dec_mode == 0 && (cpu1 - cpu0) == 0) { VRED("selftest: bc_alias CPU mode recorded 0 CPU calls"); bad++; }
        if (dec_mode == 1 && (gpu1 - gpu0) == 0) { VRED("selftest: bc_alias GPU mode recorded 0 GPU calls"); bad++; }
        if (dec_mode == 2 && ((cpu1 - cpu0) == 0 || (gpu1 - gpu0) == 0)) {
            VRED("selftest: bc_alias Auto mode expected both CPU and GPU calls (cpu=%llu gpu=%llu)",
                 (unsigned long long)(cpu1 - cpu0), (unsigned long long)(gpu1 - gpu0));
            bad++;
        }
    } else if (!alias_on) {
        if ((full1 - full0) != 0 || (part1 - part0) != 0) {
            VRED("selftest: bc_alias OFF recorded ordered calls unexpectedly");
            bad++;
        }
    }
    vka_tex_bc_prof_dump();
    VLOG("selftest: bc_alias suite (alias=%d mode=%d placed=%d mapped=%d): %s",
         alias_on, dec_mode, placed, mapped, bad ? "FAILED" : "passed");

    mtl_present_flush(); mtl_finish();
    mtl_prog_release(&gp); mtl_tex_release(&rt);
    mtl_pool_del(base); free(cmd); free(limg);
    if (!mapped) munmap(anon, sz);
    return bad;
}

int nxhost_vk_selftest(ANativeWindow *w, int frames) {
    if (w) nxhost_set_window(w);
    if (!vka_init()) { VRED("selftest: no Vulkan device"); return 1; }
    if (VKA_ENV("DM_VK_BC_ALIAS_TEST", 0)) return mali_bc_alias_selftest(w);
    int bad = 0;
    size_t sz = 64u << 20;
    uint8_t *base = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0), *anon = base;
    if (base == MAP_FAILED) { VRED("selftest: no address space"); return 1; }
    mtl_pool_add(base, sz); mtl_pool_need(base, sz, "the selftest");   // places the pool's pages (anonymous memory until now), as a game's pool once the GPU is given its address
    int placed = vka_addr((uintptr_t)base, sz, NULL, NULL, NULL), mapped = 0;
    if (!placed) {   // no placed maps (an emulator): the replay's draws are still checked, on a mapped allocation where the driver put it. The placed check stays failed
        mtl_pool_del(base);
        uint8_t *m = vka_mem_mapped(sz);
        if (m) { base = m; mapped = 1; }
    }
    VLOG("selftest: %zu MiB of guest memory at %p, %s", sz >> 20, (void *)base, placed ? "placed Vulkan memory" : mapped ? "NOT placed (no placed maps): a mapped Vulkan allocation instead, for the other checks" : "anonymous (no placed maps: the GPU cannot see it)");
    if (!placed) bad++;
    if (!placed) mtl_pool_add(base, sz);
    VkDeviceAddress bda = 0; if (vka_pool_bda((uintptr_t)base + 4096, &bda)) VLOG("selftest: pool byte 4096 at device address %#llx", (unsigned long long)bda);

    // The window texture, at the pool's start
    tex_t t; memset(&t, 0, sizeof t);
    t.magic = MAGIC('T', 'E', 'X', 0); t.d.target = NVN_TEXTURE_TARGET_2D; t.d.format = NVN_FORMAT_RGBA8; t.d.flags = NVN_TEXTURE_FLAGS_DISPLAY | NVN_TEXTURE_FLAGS_COMPRESSIBLE;
    t.d.width = 1280; t.d.height = 720; t.d.depth = 1; t.d.levels = 1;
    nvn_tex_layout(&t.d, &t.L); t.mem = base; t.serial = nvn_new_serial(); mtl_tex_init(&t);
    uint8_t *rb = base + (32u << 20); volatile uint32_t *ev = (volatile uint32_t *)(base + (48u << 20));

    // The draw: a 64x64 linear RGBA8 checkerboard (8-texel cells, opaque white where the cell's x + y is even, transparent black elsewhere: the alpha test, GREATER than 0.5, drops those) registered as texture ID 300 with sampler ID 5
    // (linear, repeat), a triangle of three vertices (position xy, uv: 16 bytes each), the vertex stage's uniform buffer (rotation cos / sin, scale) in four slots   // PEANUTS: linear, for the edge check below
    uint8_t *texmem = base + (36u << 20), *vbuf = base + (40u << 20), *ubo = base + (41u << 20); uint32_t *sbuf = (uint32_t *)(base + (42u << 20));
    for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) { uint32_t v = ((x >> 3) + (y >> 3)) & 1 ? 0x00000000u : 0xffffffffu; memcpy(texmem + 4 * (64 * y + x), &v, 4); }
    tex_t ct; memset(&ct, 0, sizeof ct);
    ct.magic = MAGIC('T', 'E', 'X', 0); ct.d.target = NVN_TEXTURE_TARGET_2D; ct.d.format = NVN_FORMAT_RGBA8; ct.d.flags = NVN_TEXTURE_FLAGS_LINEAR; ct.d.stride = 256;
    ct.d.width = 64; ct.d.height = 64; ct.d.depth = 1; ct.d.levels = 1;
    nvn_tex_layout(&ct.d, &ct.L); ct.mem = texmem; ct.serial = nvn_new_serial(); mtl_tex_init(&ct);
    mtl_tex_cpu_written(&ct); mtl_reg_tex(300, &ct, NULL);
    samp_par sp; memset(&sp, 0, sizeof sp); sp.minf = NVN_MIN_FILTER_LINEAR; sp.magf = NVN_MAG_FILTER_LINEAR; sp.ws = sp.wt = sp.wr = NVN_WRAP_MODE_REPEAT; sp.lod_max = 1000; sp.aniso = 1;   // PEANUTS: sampler chosen by the view format
    mtl_reg_samp(5, &sp);
    // PEANUTS: a direct binding needs this sampler before any submission has made the bindless tables.
    if (!vka_samp_id_rec(5, VK_FORMAT_R8G8B8A8_UNORM)) { VRED("selftest: no linear sampler for a direct texture binding"); bad++; }
    // uv = position / 2 + 0.8125: the triangle's centre (the origin, the window's centre) samples texel (52, 52), the middle of an even cell
    static const float tri[3][2] = {{-0.7f, -0.6f}, {0.7f, -0.6f}, {0.0f, 0.8f}};
    for (int i = 0; i < 3; i++) { float v[4] = {tri[i][0], tri[i][1], tri[i][0] * 0.5f + 0.8125f, tri[i][1] * 0.5f + 0.8125f}; memcpy(vbuf + 16 * i, v, 16); }

    // The library (kept for the process: the shaders made from it point into it) and its program objects
    static uint8_t *limg; static size_t lsz; static vka_shlib L; static int lib_ok = -1; char err[200] = "";
    if (lib_ok < 0) { limg = lib_make(&lsz); lib_ok = vka_shlib_check(&L, limg, lsz, DMSH_CHAIN, DMSH_VK_CHAIN, NULL, NULL, err, sizeof err); }
    if (!lib_ok) { VRED("selftest: its own shader library is refused: %s", err); bad++; }
    vka_progsh gps, cps; memset(&gps, 0, sizeof gps); memset(&cps, 0, sizeof cps);
    if (lib_ok) { gps.sh[0] = vka_shader_make(&L, K_VS); gps.sh[1] = vka_shader_make(&L, K_FS); cps.sh[5] = vka_shader_make(&L, K_CS); }
    int shaders = gps.sh[0] && gps.sh[1] && cps.sh[5];
    if (!shaders) bad++;
    prog_t gp, cp; memset(&gp, 0, sizeof gp); memset(&cp, 0, sizeof cp);
    gp.magic = cp.magic = MAGIC('P', 'R', 'O', 'G'); gp.nstage = 2; cp.nstage = 1; gp.serial = nvn_new_serial(); cp.serial = nvn_new_serial();
    vka_prog_put(gp.serial, &gps); vka_prog_put(cp.serial, &cps);
    VLOG("selftest: shaders %s; push descriptors %s, vertex input dynamic state %s, null descriptors %s", shaders ? "made" : "MISSING", V.push_desc ? "yes" : "no", V.vin_dyn ? "yes" : "no", V.null_desc ? "yes" : "no");

    vka_draw_force(1);
    uint8_t *cmd = malloc(8192);
    uint64_t q = nvn_new_serial(), last = 0, fences[4] = {0};
    if (frames <= 0) frames = 1;
    for (int f = 0; f < frames; f++) {
        float c[4]; hue(f / 360.0, c);   // round the hues every 6 s at 60 Hz
        float wsq[4] = {1, 1, 1, 1};
        if (fences[f & 3]) mtl_wait(fences[f & 3], 2000000000ull);   // the uniform slot this frame writes is free again
        float a = (float)(f * 2 * M_PI / 360.0), u[8] = {cosf(a), sinf(a), 0, 0, 0.5f * 720 / 1280, 0.5f, 0, 0};   // a turn every 6 s, the aspect kept
        memcpy(ubo + 256 * (f & 3), u, sizeof u);
        p_set_rt rt; memset(&rt, 0, sizeof rt); rt.n = 1; rt.color[0] = &t;
        p_scissor all = {0, 0, 1 << 16, 1 << 16}, sq = {64, 64, 128, 128};
        p_clear_color cc = {0, 0xf, {c[0], c[1], c[2], c[3]}}, cw = {0, 0xf, {wsq[0], wsq[1], wsq[2], wsq[3]}};
        p_copy_b2t r1; memset(&r1, 0, sizeof r1); r1.src = (uintptr_t)rb; r1.tex = &t; r1.r = (NVNcopyRegion){1200, 650, 0, 1, 1, 1};
        p_copy_b2t r2 = r1; r2.src = (uintptr_t)rb + 16; r2.r.xoffset = 100; r2.r.yoffset = 100;
        p_copy_b2t r3 = r1; r3.src = (uintptr_t)rb + 32; r3.r.xoffset = 640; r3.r.yoffset = 360;
        p_copy_b2t r4 = r1; r4.src = (uintptr_t)rb + 48; r4.r.xoffset = 685; r4.r.yoffset = 360;   // one cell to the right of the centre: a dropped (transparent) cell at frame 0
        p_copy_b2t edge = r3; edge.src = (uintptr_t)rb + 64; edge.r.xoffset = 661;   // u*64 = 52 + 21.5*32/180: between white texel 55 and transparent texel 56   // PEANUTS: sampler chosen by the view format
        uint8_t se[16]; uint64_t ea = (uintptr_t)ev; uint32_t m = NVN_EVENT_SIGNAL_MODE_WRITE, val = (uint32_t)f + 1; memcpy(se, &ea, 8); memcpy(se + 8, &m, 4); memcpy(se + 12, &val, 4);
        // The draw's state, as hle_nvn.c records it
        p_bind_program bp = {&gp, 0x3}, bc = {&cp, 0x20};
        p_bind_state cs_; memset(&cs_, 0, sizeof cs_); cs_.kind = 1; color_st col = {0, NVN_LOGIC_OP_COPY, NVN_ALPHA_FUNC_GREATER}; memcpy(cs_.bytes, &col, sizeof col);
        p_alpha_ref ar = {0.5f};
        p_bind_vattr va; memset(&va, 0, sizeof va); va.first = 0; va.n = 2;
        va_st a0 = {0x16 /* RG32F */, 0, 0}, a1 = {0x16, 8, 0}; memcpy(&va.st[0], &a0, 4); memcpy(&va.st[1], &a1, 4);
        p_bind_vstream vs; memset(&vs, 0, sizeof vs); vs.first = 0; vs.n = 1; vs.st[0] = (vs_st){16, 0};
        p_bind_vbuf vb; memset(&vb, 0, sizeof vb); vb.first = 0; vb.n = 1; vb.r[0] = (NVNbufferRange){(uintptr_t)vbuf, 48};
        p_bind_buf ub = {0, 0, (uintptr_t)ubo + 256 * (f & 3), 256};
        p_bind_handles th; memset(&th, 0, sizeof th); th.stage = 1; th.first = 0; th.n = 1; th.h[0] = 300 | 5ull << 20;
        p_viewports vp; memset(&vp, 0, sizeof vp); vp.first = 0; vp.n = 1; vp.v[0][2] = 1280; vp.v[0][3] = 720; vp.v[0][5] = 1;
        p_draw dr; memset(&dr, 0, sizeof dr); dr.prim = NVN_DRAW_PRIMITIVE_TRIANGLES; dr.count = 3; dr.instances = 1;
        p_bind_buf sb = {5, 0, (uintptr_t)sbuf, 4 * 256};
        p_dispatch dp; memset(&dp, 0, sizeof dp); dp.x = 4; dp.y = 1; dp.z = 1;
        uint8_t *p = cmd;
        p = rec(p, OP_SET_RT, &rt, sizeof rt); p = rec(p, OP_SCISSOR, &all, sizeof all); p = rec(p, OP_CLEAR_COLOR, &cc, sizeof cc);
        p = rec(p, OP_SCISSOR, &sq, sizeof sq); p = rec(p, OP_CLEAR_COLOR, &cw, sizeof cw); p = rec(p, OP_SCISSOR, &all, sizeof all);
        p = rec(p, OP_BIND_PROGRAM, &bp, sizeof bp); p = rec(p, OP_BIND_VATTR, &va, sizeof va); p = rec(p, OP_BIND_VSTREAM, &vs, sizeof vs); p = rec(p, OP_BIND_VBUF, &vb, sizeof vb);
        p = rec(p, OP_BIND_STATE, &cs_, 4 + sizeof col); p = rec(p, OP_ALPHA_REF, &ar, sizeof ar); p = rec(p, OP_BIND_UBO, &ub, sizeof ub); p = rec(p, OP_BIND_TEX, &th, sizeof th); p = rec(p, OP_VIEWPORTS, &vp, sizeof vp); p = rec(p, OP_DRAW, &dr, sizeof dr);
        if (f == 0) {
            p = rec(p, OP_BIND_PROGRAM, &bc, sizeof bc); p = rec(p, OP_BIND_SSBO, &sb, sizeof sb); p = rec(p, OP_DISPATCH, &dp, sizeof dp);
            p = rec(p, OP_COPY_T2B, &r1, sizeof r1); p = rec(p, OP_COPY_T2B, &r2, sizeof r2); p = rec(p, OP_COPY_T2B, &r3, sizeof r3); p = rec(p, OP_COPY_T2B, &r4, sizeof r4);
            p = rec(p, OP_COPY_T2B, &edge, sizeof edge);   // PEANUTS: sampler chosen by the view format
        }
        p = rec(p, OP_SIGNAL_EVENT, se, sizeof se); p = rec(p, OP_END, NULL, 0);
        mtl_queue_activate(q);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t fence = mtl_sub_commit();
        fences[f & 3] = fence;
        if (f == 0) {
            int ok = mtl_wait(fence, 2000000000ull);
            uint32_t a_, b_, t_, h_; memcpy(&a_, rb, 4); memcpy(&b_, rb + 16, 4); memcpy(&t_, rb + 32, 4); memcpy(&h_, rb + 48, 4);
            uint32_t want = rgba8(c), white = 0xffffffffu, magenta = rgba8(TINT);
            uint64_t nd, ns, nc; vka_draw_stats(&nd, &ns, &nc, NULL);
            VLOG("selftest: fence %llu %s; texel (1200,650) %08x (want %08x), texel (100,100) %08x (want %08x), event %u (want 1)",
                 (unsigned long long)fence, ok ? "done" : "TIMED OUT", a_, want, b_, white, *ev);
            VLOG("selftest: draw: %llu drawn, %llu skipped; triangle centre texel (640,360) %08x (want %08x: a white texel times the tint), texel (685,360) %08x (want %08x: dropped by the alpha test)",
                 (unsigned long long)nd, (unsigned long long)ns, t_, magenta, h_, want);
            VLOG("selftest: dispatch: %llu run; storage words 5 and 255: %u, %u (want 4005, 4255)", (unsigned long long)nc, sbuf[5], sbuf[255]);
            bad += !ok || a_ != want || b_ != white || *ev != 1;
            bad += nd != 1 || t_ != magenta || h_ != want;
            uint32_t e; memcpy(&e, rb + 64, 4); int red = (int)(e & 255);   // PEANUTS: sampler chosen by the view format
            VLOG("selftest: linear checker edge (661,360) red %d (want 173 +/- 2, nearest gives 255)", red);
            bad += red < 171 || red > 175;
            bad += nc != 1 || sbuf[5] != 4005 || sbuf[255] != 4255;
        }
        uint64_t tk = mtl_present(&t, 1 / 60.0, NULL);
        if (last) mtl_present_wait(last);   // at most two presents in flight, as a double-buffered game
        last = tk;
    }
    mtl_present_flush(); mtl_finish();
    bad += streamed_mip_test(cmd, rb + 64);   // PEANUTS(upstream-candidate)
    bad += integer_rt_test(cmd, base);       // PEANUTS(mali-port M4B)
    bad += mali_mem_lifetime_selftest(cmd, base);   // PEANUTS(mali-port M5D)
    bad += mali_noncoherent_selftest(cmd, base);    // PEANUTS(mali-port M6B)
    bad += mali_readback_opt_selftest(cmd);         // PEANUTS(mali-port M6C)
    bad += mali_m6d_authority_selftest(cmd, &cp);   // PEANUTS(mali-port M6D)
    bad += mali_upload_opt_selftest(cmd);           // PEANUTS(mali-port M6E)
    bad += mali_arch_opt_selftest(&gp, &t, vbuf, ubo, rb + 128); // PEANUTS(mali-port M6F)
    if (VKA_ENV("DM_VK_MALI_BENCH", 0)) bad += mali_host_cached_bench();   // PEANUTS(mali-port M6B)
    // DM_VK_SHLIB=<a game's dmsh_vk.lib>: every shader of it through this device's compiler (any game's library: the chain must match, the game is not checked)
    const char *gl = getenv("DM_VK_SHLIB");
    if (gl && *gl) {
        static vka_shlib G; char e2[256];
        if (!vka_shlib_open(&G, gl, DMSH_CHAIN, DMSH_VK_CHAIN, NULL, NULL, e2, sizeof e2)) { VRED("selftest: shader library %s refused: %s", gl, e2); bad++; }
        else { char game[17]; vka_shlib_str(G.h->game, game); VLOG("selftest: shader library %s (game %s)", gl, game); bad += vka_shlib_check_all(&G) != 0; }
    }
    char pl[200]; mtl_pso_line(pl, sizeof pl);
    VLOG("selftest: %d frames presented to %s; %s; %s", frames, mtl_has_window() ? "the window" : "no window (dropped)", pl, bad ? "FAILED" : "passed");
    mtl_prog_release(&gp); mtl_prog_release(&cp);
    mtl_tex_release(&ct); mtl_tex_release(&t); mtl_pool_del(base); free(cmd);
    if (!mapped) munmap(anon, sz);
    return bad;
}
#endif
