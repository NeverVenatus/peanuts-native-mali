// Pure-C block/pixel geometry helpers for Mali BCn alias synchronization and host unit tests.
#ifndef VKA_BC_ALIAS_H
#define VKA_BC_ALIAS_H

#include <stdint.h>

typedef struct {
    uint32_t x, y, w, h;
} vka_bc_rect;

typedef struct {
    uint32_t lv, l0, nl, x, y, w, h;
} vka_bc_dirty_rect;

typedef struct {
    uint8_t full, nrect;
    vka_bc_dirty_rect r[8];
} vka_bc_dirty_queue;

static inline uint32_t vka_bc_alias_mip_dim(uint32_t n, uint32_t level) {
    if (!n) return 1;
    return level < 32 && (n >> level) ? (n >> level) : 1;
}

// One texel of the raw source image holds one compressed BCn block (bw x bh pixels in dst).
// Clips block bounds against the source mip dimensions and clips destination pixel extents to (dw, dh).
// Returns 0 on mismatched mip grids or empty/out-of-bounds rectangles.
static inline int vka_bc_alias_clip(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh,
                                    uint32_t bw, uint32_t bh,
                                    vka_bc_rect *blocks, vka_bc_rect *pixels) {
    if (!dw || !dh || !bw || !bh || !blocks || !pixels) return 0;
    if (sw != (dw - 1) / bw + 1 || sh != (dh - 1) / bh + 1) return 0;
    if (blocks->x >= sw || blocks->y >= sh || !blocks->w || !blocks->h) return 0;
    if (blocks->w > sw - blocks->x) blocks->w = sw - blocks->x;
    if (blocks->h > sh - blocks->y) blocks->h = sh - blocks->y;
    pixels->x = blocks->x * bw;
    pixels->y = blocks->y * bh;
    if (pixels->x >= dw || pixels->y >= dh) return 0;
    uint32_t right = dw - pixels->x, bottom = dh - pixels->y;
    pixels->w = (uint64_t)blocks->w * bw > right ? right : blocks->w * bw;
    pixels->h = (uint64_t)blocks->h * bh > bottom ? bottom : blocks->h * bh;
    return pixels->w > 0 && pixels->h > 0;
}

// Expands an arbitrary (possibly non-block-aligned) pixel rectangle into the minimal covering
// block-grid rectangle and exact clipped destination pixel rectangle.
static inline int vka_bc_alias_px_to_blk(uint32_t dw, uint32_t dh, uint32_t bw, uint32_t bh,
                                         vka_bc_rect px, vka_bc_rect *blocks, vka_bc_rect *aligned_px) {
    if (!dw || !dh || !bw || !bh || !blocks || !aligned_px) return 0;
    if (px.x >= dw || px.y >= dh || !px.w || !px.h) return 0;
    uint32_t x1 = px.w > dw - px.x ? dw : px.x + px.w;
    uint32_t y1 = px.h > dh - px.y ? dh : px.y + px.h;
    uint32_t bx0 = px.x / bw, by0 = px.y / bh;
    uint32_t bx1 = (x1 - 1) / bw + 1, by1 = (y1 - 1) / bh + 1;
    uint32_t sw = (dw - 1) / bw + 1, sh = (dh - 1) / bh + 1;
    *blocks = (vka_bc_rect){bx0, by0, bx1 - bx0, by1 - by0};
    return vka_bc_alias_clip(sw, sh, dw, dh, bw, bh, blocks, aligned_px);
}

// Coalesce/queue helper matching production bc_sync_queue_rect_locked semantics (up to 8 rects before full escalation).
static inline void vka_bc_alias_queue_add(vka_bc_dirty_queue *q, const vka_bc_dirty_rect *rc) {
    if (!q) return;
    if (!rc) { q->full = 1; return; }
    if (q->full) return;
    for (uint8_t k = 0; k < q->nrect; k++) {
        const vka_bc_dirty_rect *e = &q->r[k];
        if (e->lv == rc->lv && e->l0 == rc->l0 && e->nl == rc->nl &&
            e->x <= rc->x && e->y <= rc->y &&
            e->x + e->w >= rc->x + rc->w && e->y + e->h >= rc->y + rc->h)
            return;
    }
    if (q->nrect < 8) q->r[q->nrect++] = *rc;
    else q->full = 1;
}

#endif
