#define _GNU_SOURCE
#include "vka_crumb.h"
#include "vka.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int g_vka_crumb_on;

enum {
    CRUMB_NONE = 0,
    CRUMB_CREATE_CS,
    CRUMB_CREATE_GP,
    CRUMB_CREATE_SM,
    CRUMB_CREATE_IV,
    CRUMB_UPDATE_DS,
    CRUMB_PUSH_DS,
    CRUMB_BIND_DS,
    CRUMB_DISPATCH,
    CRUMB_SUBMIT,
    CRUMB_DESTROY_PIPE,
    CRUMB_DESTROY_IV,
    CRUMB_RESET_DP,
    CRUMB_DESTROY_SM,
};

static const char *api_name(uint8_t api) {
    switch (api) {
        case CRUMB_CREATE_CS: return "vkCreateComputePipelines";
        case CRUMB_CREATE_GP: return "vkCreateGraphicsPipelines";
        case CRUMB_CREATE_SM: return "vkCreateShaderModule";
        case CRUMB_CREATE_IV: return "vkCreateImageView";
        case CRUMB_UPDATE_DS: return "vkUpdateDescriptorSets";
        case CRUMB_PUSH_DS: return "vkCmdPushDescriptorSetKHR";
        case CRUMB_BIND_DS: return "vkCmdBindDescriptorSets";
        case CRUMB_DISPATCH: return "vkCmdDispatch";
        case CRUMB_SUBMIT: return "vkQueueSubmit";
        case CRUMB_DESTROY_PIPE: return "vkDestroyPipeline";
        case CRUMB_DESTROY_IV: return "vkDestroyImageView";
        case CRUMB_RESET_DP: return "vkResetDescriptorPool";
        case CRUMB_DESTROY_SM: return "vkDestroyShaderModule";
        default: return "?";
    }
}

typedef struct {
    _Atomic uint64_t seq0;
    uint32_t tid;
    uint8_t api;
    uint8_t phase; /* 1=ENTER, 2=EXIT */
    int32_t res;
    uint64_t sh0, sh1, umask, smask, fmask;
    uint64_t h0, h1;
    uint32_t p0, p1;
    _Atomic uint64_t seq1;
} crumb_rec;

enum { CRUMB_THREADS = 64, CRUMB_SLOTS = 16, CRUMB_GLOBAL = 64 };

typedef struct {
    _Atomic uint64_t seq0;
    uint32_t ns, has_rsg, has_spec;
    uint32_t stage_flags[5];
    uint64_t mods[5];
    uint32_t ncolor, cfmt[8], dfmt, sfmt, samples, topo, vin_static, fs_variant, dyn_count, blend_count;
    uint64_t rp, pc;
    uint32_t subpass, ci_flags, pnext_stype;
    _Atomic uint64_t seq1;
} crumb_gfx_info;

typedef struct {
    _Atomic uint32_t tid;
    _Atomic uint32_t idx;
    crumb_rec in_flight;
    crumb_gfx_info gfx;
    crumb_rec ring[CRUMB_SLOTS];
} crumb_thread;

static crumb_thread g_threads[CRUMB_THREADS];
static crumb_rec g_global[CRUMB_GLOBAL];
static _Atomic uint64_t g_seq;
static _Atomic uint32_t g_gidx;

static _Thread_local int tl_slot = -1;
static _Thread_local struct {
    uint64_t sh0, sh1, umask, smask, fmask;
} tl_ctx;

void vka_crumb_set_shader(uint64_t sh0, uint64_t sh1, uint64_t umask, uint64_t smask, uint64_t fmask) {
    tl_ctx.sh0 = sh0;
    tl_ctx.sh1 = sh1;
    tl_ctx.umask = umask;
    tl_ctx.smask = smask;
    tl_ctx.fmask = fmask;
}

void vka_crumb_clear_shader(void) {
    tl_ctx.sh0 = 0;
    tl_ctx.sh1 = 0;
    tl_ctx.umask = 0;
    tl_ctx.smask = 0;
    tl_ctx.fmask = 0;
}

static int get_slot(uint32_t tid);

void vka_crumb_set_gfx(uint32_t ns, const uint32_t *stage_flags, const uint64_t *mods, uint32_t has_rsg, uint32_t has_spec,
                       uint32_t ncolor, const uint32_t *cfmt, uint32_t dfmt, uint32_t sfmt, uint32_t samples, uint32_t topo,
                       uint32_t vin_static, uint32_t fs_variant, uint32_t dyn_count, uint32_t blend_count,
                       uint64_t rp, uint32_t subpass, uint64_t pc, uint32_t ci_flags, uint32_t pnext_stype) {
    uint32_t tid = (uint32_t)gettid();
    int s = get_slot(tid);
    if (s < 0) return;
    crumb_gfx_info *g = &g_threads[s].gfx;
    uint64_t seq = atomic_fetch_add_explicit(&g_seq, 1, memory_order_relaxed) + 1;
    atomic_store_explicit(&g->seq0, seq, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    g->ns = ns > 5 ? 5 : ns;
    for (uint32_t i = 0; i < g->ns; i++) { g->stage_flags[i] = stage_flags[i]; g->mods[i] = mods[i]; }
    g->has_rsg = has_rsg; g->has_spec = has_spec;
    g->ncolor = ncolor > 8 ? 8 : ncolor;
    for (uint32_t i = 0; i < g->ncolor; i++) g->cfmt[i] = cfmt[i];
    g->dfmt = dfmt; g->sfmt = sfmt; g->samples = samples; g->topo = topo;
    g->vin_static = vin_static; g->fs_variant = fs_variant;
    g->dyn_count = dyn_count; g->blend_count = blend_count;
    g->rp = rp; g->subpass = subpass; g->pc = pc; g->ci_flags = ci_flags; g->pnext_stype = pnext_stype;
    atomic_store_explicit(&g->seq1, seq, memory_order_release);
}

static int get_slot(uint32_t tid) {
    int s = tl_slot;
    if (s >= 0 && s < CRUMB_THREADS && atomic_load_explicit(&g_threads[s].tid, memory_order_relaxed) == tid)
        return s;
    for (int i = 0; i < CRUMB_THREADS; i++) {
        uint32_t z = 0;
        if (atomic_compare_exchange_strong_explicit(&g_threads[i].tid, &z, tid, memory_order_acq_rel, memory_order_relaxed)) {
            tl_slot = i;
            return i;
        }
        if (z == tid) {
            tl_slot = i;
            return i;
        }
    }
    return -1;
}

static void write_rec(crumb_rec *dst, uint64_t seq, uint32_t tid, uint8_t api, uint8_t phase, int32_t res,
                      uint64_t h0, uint64_t h1, uint32_t p0, uint32_t p1) {
    atomic_store_explicit(&dst->seq0, seq, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    dst->tid = tid;
    dst->api = api;
    dst->phase = phase;
    dst->res = res;
    dst->sh0 = tl_ctx.sh0;
    dst->sh1 = tl_ctx.sh1;
    dst->umask = tl_ctx.umask;
    dst->smask = tl_ctx.smask;
    dst->fmask = tl_ctx.fmask;
    dst->h0 = h0;
    dst->h1 = h1;
    dst->p0 = p0;
    dst->p1 = p1;
    atomic_store_explicit(&dst->seq1, seq, memory_order_release);
}

static uint64_t crumb_enter(uint8_t api, uint64_t h0, uint64_t h1, uint32_t p0, uint32_t p1) {
    uint64_t seq = atomic_fetch_add_explicit(&g_seq, 1, memory_order_relaxed) + 1;
    uint32_t tid = (uint32_t)gettid();
    int s = get_slot(tid);
    if (s >= 0) {
        write_rec(&g_threads[s].in_flight, seq, tid, api, 1, 0, h0, h1, p0, p1);
        uint32_t idx = atomic_fetch_add_explicit(&g_threads[s].idx, 1, memory_order_relaxed);
        write_rec(&g_threads[s].ring[idx % CRUMB_SLOTS], seq, tid, api, 1, 0, h0, h1, p0, p1);
    }
    uint32_t gi = atomic_fetch_add_explicit(&g_gidx, 1, memory_order_relaxed);
    write_rec(&g_global[gi % CRUMB_GLOBAL], seq, tid, api, 1, 0, h0, h1, p0, p1);
    return seq;
}

static void crumb_exit(uint8_t api, int32_t res, uint64_t h0, uint64_t h1, uint32_t p0, uint32_t p1) {
    uint64_t seq = atomic_fetch_add_explicit(&g_seq, 1, memory_order_relaxed) + 1;
    uint32_t tid = (uint32_t)gettid();
    int s = get_slot(tid);
    if (s >= 0) {
        write_rec(&g_threads[s].in_flight, seq, tid, api, 2, res, h0, h1, p0, p1);
        uint32_t idx = atomic_fetch_add_explicit(&g_threads[s].idx, 1, memory_order_relaxed);
        write_rec(&g_threads[s].ring[idx % CRUMB_SLOTS], seq, tid, api, 2, res, h0, h1, p0, p1);
    }
    uint32_t gi = atomic_fetch_add_explicit(&g_gidx, 1, memory_order_relaxed);
    write_rec(&g_global[gi % CRUMB_GLOBAL], seq, tid, api, 2, res, h0, h1, p0, p1);
}

/* Async-signal-safe formatting helpers (no malloc, no fprintf, no locks) */
static size_t fmt_str(char *b, size_t n, size_t cap, const char *s) {
    while (*s && n < cap) b[n++] = *s++;
    return n;
}
static size_t fmt_u64(char *b, size_t n, size_t cap, uint64_t v) {
    char tmp[24]; int k = 0;
    if (!v) tmp[k++] = '0';
    else while (v) { tmp[k++] = (char)('0' + (v % 10)); v /= 10; }
    while (k > 0 && n < cap) b[n++] = tmp[--k];
    return n;
}
static size_t fmt_i32(char *b, size_t n, size_t cap, int32_t v) {
    if (v < 0) { if (n < cap) b[n++] = '-'; return fmt_u64(b, n, cap, (uint64_t)(-(int64_t)v)); }
    return fmt_u64(b, n, cap, (uint64_t)v);
}
static size_t fmt_hex(char *b, size_t n, size_t cap, uint64_t v) {
    static const char hx[] = "0123456789abcdef";
    char tmp[16]; int k = 0;
    if (!v) tmp[k++] = '0';
    else while (v) { tmp[k++] = hx[v & 0xf]; v >>= 4; }
    if (n + 2 <= cap) { b[n++] = '0'; b[n++] = 'x'; }
    while (k > 0 && n < cap) b[n++] = tmp[--k];
    return n;
}

static void write_all(int fd, const char *b, size_t n) {
    size_t off = 0;
    while (off < n) {
        ssize_t w = write(fd, b + off, n - off);
        if (w <= 0) break;
        off += (size_t)w;
    }
}

static void dump_rec(const char *prefix, const crumb_rec *src) {
    crumb_rec r;
    uint64_t s1 = atomic_load_explicit(&src->seq1, memory_order_acquire);
    memcpy(&r, src, sizeof r);
    uint64_t s0 = atomic_load_explicit(&src->seq0, memory_order_acquire);
    if (!s1 || s0 != s1) return;
    char b[384]; size_t n = 0, cap = sizeof b - 1;
    n = fmt_str(b, n, cap, prefix);
    n = fmt_str(b, n, cap, "seq="); n = fmt_u64(b, n, cap, s1);
    n = fmt_str(b, n, cap, " tid="); n = fmt_u64(b, n, cap, r.tid);
    n = fmt_str(b, n, cap, " "); n = fmt_str(b, n, cap, r.phase == 1 ? "ENTER " : r.phase == 2 ? "EXIT  " : "?     ");
    n = fmt_str(b, n, cap, api_name(r.api));
    if (r.phase == 2) { n = fmt_str(b, n, cap, " res="); n = fmt_i32(b, n, cap, r.res); }
    if (r.sh0 || r.sh1) { n = fmt_str(b, n, cap, " sh="); n = fmt_hex(b, n, cap, r.sh0); if (r.sh1) { n = fmt_str(b, n, cap, "/"); n = fmt_hex(b, n, cap, r.sh1); } }
    if (r.umask || r.smask || r.fmask) {
        n = fmt_str(b, n, cap, " u="); n = fmt_hex(b, n, cap, r.umask);
        n = fmt_str(b, n, cap, " s="); n = fmt_hex(b, n, cap, r.smask);
        if (r.fmask) { n = fmt_str(b, n, cap, " f="); n = fmt_hex(b, n, cap, r.fmask); }
    }
    if (r.h0) { n = fmt_str(b, n, cap, " h0="); n = fmt_hex(b, n, cap, r.h0); }
    if (r.h1) { n = fmt_str(b, n, cap, " h1="); n = fmt_hex(b, n, cap, r.h1); }
    if (r.p0 || r.p1) { n = fmt_str(b, n, cap, " p="); n = fmt_u64(b, n, cap, r.p0); n = fmt_str(b, n, cap, ","); n = fmt_u64(b, n, cap, r.p1); }
    b[n++] = '\n';
    write_all(2, b, n);
}

static void dump_gfx_info(const crumb_gfx_info *src) {
    crumb_gfx_info g;
    uint64_t s1 = atomic_load_explicit(&src->seq1, memory_order_acquire);
    memcpy(&g, src, sizeof g);
    uint64_t s0 = atomic_load_explicit(&src->seq0, memory_order_acquire);
    if (!s1 || s0 != s1) return;
    char b[512]; size_t n = 0, cap = sizeof b - 1;
    n = fmt_str(b, n, cap, "[dm] [vk-crumb]   gfx_info: ns="); n = fmt_u64(b, n, cap, g.ns);
    n = fmt_str(b, n, cap, " stages=");
    for (uint32_t i = 0; i < g.ns && i < 5; i++) {
        if (i) n = fmt_str(b, n, cap, ",");
        n = fmt_hex(b, n, cap, g.stage_flags[i]);
        n = fmt_str(b, n, cap, "@");
        n = fmt_hex(b, n, cap, g.mods[i]);
    }
    n = fmt_str(b, n, cap, " rsg="); n = fmt_hex(b, n, cap, g.has_rsg);
    n = fmt_str(b, n, cap, " spec="); n = fmt_hex(b, n, cap, g.has_spec);
    n = fmt_str(b, n, cap, " ncol="); n = fmt_u64(b, n, cap, g.ncolor);
    if (g.ncolor) {
        n = fmt_str(b, n, cap, " cfmt=");
        for (uint32_t i = 0; i < g.ncolor && i < 8; i++) { if (i) n = fmt_str(b, n, cap, ","); n = fmt_u64(b, n, cap, g.cfmt[i]); }
    }
    n = fmt_str(b, n, cap, " dfmt="); n = fmt_u64(b, n, cap, g.dfmt);
    n = fmt_str(b, n, cap, " sfmt="); n = fmt_u64(b, n, cap, g.sfmt);
    n = fmt_str(b, n, cap, " samp="); n = fmt_u64(b, n, cap, g.samples);
    n = fmt_str(b, n, cap, " topo="); n = fmt_u64(b, n, cap, g.topo);
    n = fmt_str(b, n, cap, " vin="); n = fmt_u64(b, n, cap, g.vin_static);
    n = fmt_str(b, n, cap, " fsv="); n = fmt_u64(b, n, cap, g.fs_variant);
    n = fmt_str(b, n, cap, " dyn="); n = fmt_u64(b, n, cap, g.dyn_count);
    n = fmt_str(b, n, cap, " blend="); n = fmt_u64(b, n, cap, g.blend_count);
    n = fmt_str(b, n, cap, " rp="); n = fmt_hex(b, n, cap, g.rp);
    n = fmt_str(b, n, cap, " sub="); n = fmt_u64(b, n, cap, g.subpass);
    n = fmt_str(b, n, cap, " pc="); n = fmt_hex(b, n, cap, g.pc);
    n = fmt_str(b, n, cap, " flags="); n = fmt_hex(b, n, cap, g.ci_flags);
    n = fmt_str(b, n, cap, " pNext="); n = fmt_u64(b, n, cap, g.pnext_stype);
    b[n++] = '\n';
    write_all(2, b, n);
}

void vka_crumb_dump(void) {
    if (!g_vka_crumb_on) return;
    static const char hdr[] = "[dm] [vk-crumb] in-flight ENTER records:\n";
    write_all(2, hdr, sizeof hdr - 1);
    int any = 0;
    for (int i = 0; i < CRUMB_THREADS; i++) {
        uint32_t tid = atomic_load_explicit(&g_threads[i].tid, memory_order_relaxed);
        if (!tid) continue;
        if (g_threads[i].in_flight.phase == 1) {
            dump_rec("[dm] [vk-crumb] INFLIGHT ", &g_threads[i].in_flight);
            if (g_threads[i].in_flight.api == CRUMB_CREATE_GP) dump_gfx_info(&g_threads[i].gfx);
            any = 1;
        }
    }
    if (!any) {
        static const char none[] = "[dm] [vk-crumb]   (none: no unmatched ENTER on tracked threads)\n";
        write_all(2, none, sizeof none - 1);
    }
    static const char ghdr[] = "[dm] [vk-crumb] recent cross-thread Vulkan calls (newest first):\n";
    write_all(2, ghdr, sizeof ghdr - 1);
    uint32_t cur = atomic_load_explicit(&g_gidx, memory_order_acquire);
    uint32_t cnt = cur < 24 ? cur : 24;
    for (uint32_t k = 0; k < cnt; k++) {
        uint32_t idx = (cur - 1 - k) % CRUMB_GLOBAL;
        dump_rec("[dm] [vk-crumb]   ", &g_global[idx]);
    }
}

/* Saved original function pointers */
static PFN_vkCreateComputePipelines o_ccp;
static PFN_vkCreateGraphicsPipelines o_cgp;
static PFN_vkCreateShaderModule o_csm;
static PFN_vkCreateImageView o_civ;
static PFN_vkUpdateDescriptorSets o_uds;
static PFN_vkCmdPushDescriptorSetKHR o_pds;
static PFN_vkCmdBindDescriptorSets o_bds;
static PFN_vkCmdDispatch o_disp;
static PFN_vkQueueSubmit o_qsub;
static PFN_vkDestroyPipeline o_dpipe;
static PFN_vkDestroyImageView o_div;
static PFN_vkResetDescriptorPool o_rdp;
static PFN_vkDestroyShaderModule o_dsm;

static VkResult VKAPI_CALL w_ccp(VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    uint64_t lay = (ci && n) ? (uint64_t)ci[0].layout : 0;
    uint64_t mod = (ci && n) ? (uint64_t)ci[0].stage.module : 0;
    crumb_enter(CRUMB_CREATE_CS, lay, mod, n, (ci && n) ? (uint32_t)ci[0].flags : 0);
    VkResult r = o_ccp(d, c, n, ci, a, p);
    crumb_exit(CRUMB_CREATE_CS, (int32_t)r, (p && n) ? (uint64_t)p[0] : 0, lay, n, 0);
    return r;
}
static VkResult VKAPI_CALL w_cgp(VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    uint64_t lay = (ci && n) ? (uint64_t)ci[0].layout : 0;
    crumb_enter(CRUMB_CREATE_GP, lay, 0, n, (ci && n) ? ci[0].stageCount : 0);
    VkResult r = o_cgp(d, c, n, ci, a, p);
    crumb_exit(CRUMB_CREATE_GP, (int32_t)r, (p && n) ? (uint64_t)p[0] : 0, lay, n, 0);
    return r;
}
static VkResult VKAPI_CALL w_csm(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    crumb_enter(CRUMB_CREATE_SM, 0, 0, ci ? (uint32_t)ci->codeSize : 0, 0);
    VkResult r = o_csm(d, ci, a, m);
    crumb_exit(CRUMB_CREATE_SM, (int32_t)r, m ? (uint64_t)*m : 0, 0, ci ? (uint32_t)ci->codeSize : 0, 0);
    return r;
}
static VkResult VKAPI_CALL w_civ(VkDevice d, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *v) {
    uint64_t img = ci ? (uint64_t)ci->image : 0;
    uint32_t fmt = ci ? (uint32_t)ci->format : 0;
    uint32_t vt = ci ? (uint32_t)ci->viewType : 0;
    crumb_enter(CRUMB_CREATE_IV, img, 0, fmt, vt);
    VkResult r = o_civ(d, ci, a, v);
    crumb_exit(CRUMB_CREATE_IV, (int32_t)r, v ? (uint64_t)*v : 0, img, fmt, vt);
    return r;
}
static void VKAPI_CALL w_uds(VkDevice d, uint32_t nw, const VkWriteDescriptorSet *w, uint32_t nc, const VkCopyDescriptorSet *c) {
    uint64_t ds = (w && nw) ? (uint64_t)w[0].dstSet : 0;
    uint32_t dt = (w && nw) ? (uint32_t)w[0].descriptorType : 0;
    crumb_enter(CRUMB_UPDATE_DS, ds, 0, nw, dt);
    o_uds(d, nw, w, nc, c);
    crumb_exit(CRUMB_UPDATE_DS, 0, ds, 0, nw, nc);
}
static void VKAPI_CALL w_pds(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout lay, uint32_t set, uint32_t nw, const VkWriteDescriptorSet *w) {
    uint32_t dt = (w && nw) ? (uint32_t)w[0].descriptorType : 0;
    crumb_enter(CRUMB_PUSH_DS, (uint64_t)(uintptr_t)cb, (uint64_t)lay, (uint32_t)bp, (set << 16) | (nw & 0xffffu));
    o_pds(cb, bp, lay, set, nw, w);
    crumb_exit(CRUMB_PUSH_DS, 0, (uint64_t)(uintptr_t)cb, (uint64_t)lay, nw, dt);
}
static void VKAPI_CALL w_bds(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout lay, uint32_t fs, uint32_t n, const VkDescriptorSet *ds, uint32_t nd, const uint32_t *doff) {
    crumb_enter(CRUMB_BIND_DS, (uint64_t)(uintptr_t)cb, (uint64_t)lay, (uint32_t)bp, (fs << 16) | (n & 0xffffu));
    o_bds(cb, bp, lay, fs, n, ds, nd, doff);
    crumb_exit(CRUMB_BIND_DS, 0, (uint64_t)(uintptr_t)cb, (ds && n) ? (uint64_t)ds[0] : 0, n, nd);
}
static void VKAPI_CALL w_disp(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) {
    crumb_enter(CRUMB_DISPATCH, (uint64_t)(uintptr_t)cb, 0, x, y);
    o_disp(cb, x, y, z);
    crumb_exit(CRUMB_DISPATCH, 0, (uint64_t)(uintptr_t)cb, 0, x, z);
}
static VkResult VKAPI_CALL w_qsub(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f) {
    crumb_enter(CRUMB_SUBMIT, (uint64_t)(uintptr_t)q, (uint64_t)f, n, (si && n) ? si[0].commandBufferCount : 0);
    VkResult r = o_qsub(q, n, si, f);
    crumb_exit(CRUMB_SUBMIT, (int32_t)r, (uint64_t)(uintptr_t)q, (uint64_t)f, n, 0);
    return r;
}
static void VKAPI_CALL w_dpipe(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) {
    crumb_enter(CRUMB_DESTROY_PIPE, (uint64_t)p, 0, 0, 0);
    o_dpipe(d, p, a);
    crumb_exit(CRUMB_DESTROY_PIPE, 0, (uint64_t)p, 0, 0, 0);
}
static void VKAPI_CALL w_div(VkDevice d, VkImageView v, const VkAllocationCallbacks *a) {
    crumb_enter(CRUMB_DESTROY_IV, (uint64_t)v, 0, 0, 0);
    o_div(d, v, a);
    crumb_exit(CRUMB_DESTROY_IV, 0, (uint64_t)v, 0, 0, 0);
}
static VkResult VKAPI_CALL w_rdp(VkDevice d, VkDescriptorPool p, VkDescriptorPoolResetFlags fl) {
    crumb_enter(CRUMB_RESET_DP, (uint64_t)p, 0, (uint32_t)fl, 0);
    VkResult r = o_rdp(d, p, fl);
    crumb_exit(CRUMB_RESET_DP, (int32_t)r, (uint64_t)p, 0, (uint32_t)fl, 0);
    return r;
}
static void VKAPI_CALL w_dsm(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) {
    crumb_enter(CRUMB_DESTROY_SM, (uint64_t)m, 0, 0, 0);
    o_dsm(d, m, a);
    crumb_exit(CRUMB_DESTROY_SM, 0, (uint64_t)m, 0, 0, 0);
}

void crash_set_vk_dump(void (*fn)(void));

void vka_crumb_init(void) {
    const char *e = getenv("DM_VK_BREADCRUMB");
    g_vka_crumb_on = (e && !strcmp(e, "1"));
    if (!g_vka_crumb_on) return;
    crash_set_vk_dump(vka_crumb_dump);
    if ((o_ccp = vk.vkCreateComputePipelines)) vk.vkCreateComputePipelines = w_ccp;
    if ((o_cgp = vk.vkCreateGraphicsPipelines)) vk.vkCreateGraphicsPipelines = w_cgp;
    if ((o_csm = vk.vkCreateShaderModule)) vk.vkCreateShaderModule = w_csm;
    if ((o_civ = vk.vkCreateImageView)) vk.vkCreateImageView = w_civ;
    if ((o_uds = vk.vkUpdateDescriptorSets)) vk.vkUpdateDescriptorSets = w_uds;
    if ((o_pds = vk.vkCmdPushDescriptorSetKHR)) vk.vkCmdPushDescriptorSetKHR = w_pds;
    if ((o_bds = vk.vkCmdBindDescriptorSets)) vk.vkCmdBindDescriptorSets = w_bds;
    if ((o_disp = vk.vkCmdDispatch)) vk.vkCmdDispatch = w_disp;
    if ((o_qsub = vk.vkQueueSubmit)) vk.vkQueueSubmit = w_qsub;
    if ((o_dpipe = vk.vkDestroyPipeline)) vk.vkDestroyPipeline = w_dpipe;
    if ((o_div = vk.vkDestroyImageView)) vk.vkDestroyImageView = w_div;
    if ((o_rdp = vk.vkResetDescriptorPool)) vk.vkResetDescriptorPool = w_rdp;
    if ((o_dsm = vk.vkDestroyShaderModule)) vk.vkDestroyShaderModule = w_dsm;
    VLOG("Vulkan API breadcrumbs enabled (DM_VK_BREADCRUMB=1)");
}
