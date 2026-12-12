#ifdef FREESTANDING_WIN
static int g_err = 0;
#define assert(cond) do { if (!(cond)) { g_err++; } } while (0)
#else
#include <assert.h>
#include <stdio.h>
#include <string.h>
#endif
#include "../../mali_ext/vka_bc_alias.h"

static void test_clip_and_edges(void) {
    // 1. Edge block on 13x7 BCn mip 0 (4x4 blocks => 4x2 grid; block (3,1) is 1x3 pixels at (12,4))
    vka_bc_rect b = {3, 1, 2, 2}, p = {0};
    assert(vka_bc_alias_clip(4, 2, 13, 7, 4, 4, &b, &p));
    assert(b.x == 3 && b.y == 1 && b.w == 1 && b.h == 1);
    assert(p.x == 12 && p.y == 4 && p.w == 1 && p.h == 3);

    // 2. Tail mip 1x1 from 3x3 -> 1x1
    b = (vka_bc_rect){0, 0, 1, 1};
    assert(vka_bc_alias_clip(1, 1, 1, 1, 4, 4, &b, &p));
    assert(p.x == 0 && p.y == 0 && p.w == 1 && p.h == 1);

    // 3. Tail mip 3x3 (partial edge < 4x4)
    b = (vka_bc_rect){0, 0, 1, 1};
    assert(vka_bc_alias_clip(1, 1, 3, 3, 4, 4, &b, &p));
    assert(p.x == 0 && p.y == 0 && p.w == 3 && p.h == 3);

    // 4. Divergent mip grid rejection (e.g. 2x2 source blocks for 4x4 dest pixels)
    b = (vka_bc_rect){0, 0, 1, 1};
    assert(!vka_bc_alias_clip(2, 2, 4, 4, 4, 4, &b, &p));

    // 5. Out-of-bounds rectangle rejection
    b = (vka_bc_rect){4, 0, 1, 1};
    assert(!vka_bc_alias_clip(4, 2, 13, 7, 4, 4, &b, &p));
}

static void test_non_block_aligned_expansion(void) {
    // Unaligned pixel rect [5..13, 2..7) on 13x7 => blocks [1..4, 0..2) = x=1,y=0,w=3,h=2 => aligned pixels [4..13, 0..7)
    vka_bc_rect b = {0}, p = {0};
    assert(vka_bc_alias_px_to_blk(13, 7, 4, 4, (vka_bc_rect){5, 2, 8, 5}, &b, &p));
    assert(b.x == 1 && b.y == 0 && b.w == 3 && b.h == 2);
    assert(p.x == 4 && p.y == 0 && p.w == 9 && p.h == 7);

    // 1x1 unaligned pixel at (12, 6) -> edge block (3,1) -> pixel (12,4) size 1x3
    assert(vka_bc_alias_px_to_blk(13, 7, 4, 4, (vka_bc_rect){12, 6, 1, 1}, &b, &p));
    assert(b.x == 3 && b.y == 1 && b.w == 1 && b.h == 1);
    assert(p.x == 12 && p.y == 4 && p.w == 1 && p.h == 3);
}

static void test_queue_overlap_and_escalation(void) {
    vka_bc_dirty_queue q = {0};
    vka_bc_dirty_rect tile = {0, 0, 1, 1000, 1080, 16, 16};
    vka_bc_dirty_rect inner = {0, 0, 1, 1015, 1095, 1, 1};
    vka_bc_dirty_rect corner = {0, 0, 1, 0, 0, 1, 1};

    vka_bc_alias_queue_add(&q, &tile);
    assert(!q.full && q.nrect == 1);
    // Repeated/contained write is subsumed by outer rect while keeping latest content read at flush
    vka_bc_alias_queue_add(&q, &inner);
    assert(!q.full && q.nrect == 1);

    // Distinct rects accumulate up to 8, 9th triggers full escalation
    vka_bc_alias_queue_add(&q, &corner);
    assert(q.nrect == 2);
    for (uint32_t i = 2; i < 8; i++) {
        vka_bc_dirty_rect extra = {0, 0, 1, i * 10, 0, 1, 1};
        vka_bc_alias_queue_add(&q, &extra);
    }
    assert(!q.full && q.nrect == 8);
    vka_bc_dirty_rect ninth = {0, 0, 1, 90, 0, 1, 1};
    vka_bc_alias_queue_add(&q, &ninth);
    assert(q.full);
}

static void test_synthetic_4488_geometry(void) {
    const uint32_t w = 4488, h = 4488;
    const uint32_t sw = vka_bc_alias_mip_dim((w + 3) / 4, 0), sh = vka_bc_alias_mip_dim((h + 3) / 4, 0);
    assert(sw == 1122 && sh == 1122);
    assert((uint64_t)sw * sh == 1258884ull);

    vka_bc_rect full_b = {0, 0, sw, sh}, full_p = {0};
    assert(vka_bc_alias_clip(sw, sh, w, h, 4, 4, &full_b, &full_p));
    assert(full_p.x == 0 && full_p.y == 0 && full_p.w == 4488 && full_p.h == 4488);

    // 257-block representative dirty pattern (16x16 + 1x1)
    vka_bc_rect b0 = {1000, 1080, 16, 16}, p0 = {0};
    vka_bc_rect b1 = {0, 0, 1, 1}, p1 = {0};
    assert(vka_bc_alias_clip(sw, sh, w, h, 4, 4, &b0, &p0));
    assert(vka_bc_alias_clip(sw, sh, w, h, 4, 4, &b1, &p1));
    assert((uint64_t)b0.w * b0.h + (uint64_t)b1.w * b1.h == 257ull);
    assert(p0.w == 64 && p0.h == 64 && p1.w == 4 && p1.h == 4);
}

#ifdef FREESTANDING_WIN
int mainCRTStartup(void) {
    test_clip_and_edges();
    test_non_block_aligned_expansion();
    test_queue_overlap_and_escalation();
    test_synthetic_4488_geometry();
    return g_err;
}
#else
int main(void) {
    test_clip_and_edges();
    test_non_block_aligned_expansion();
    test_queue_overlap_and_escalation();
    test_synthetic_4488_geometry();
    printf("t_vk_bc_alias PASS\n");
    return 0;
}
#endif
