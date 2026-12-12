// Deterministic host unit tests for G19A SPIR-V BuiltIn ClipDistance lowering (dm/gfx/vk_android/vka_spvpatch.c).
// Validates every emitted SPIR-V module with spirv-val --target-env vulkan1.3 when available (set DM_CLIP_REQUIRE_VAL=1 to fail if absent).
#include "../vk_android/vka_spvpatch.h"
#include "../vk_android/vka_selftest_spv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_fail = 0;
static int g_val_ran = 0;
static int g_has_val = 0;

#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef struct { uint32_t *w; size_t n, cap; } buf_t;
static void bput(buf_t *b, uint32_t x) {
    if (b->n == b->cap) { b->cap = b->cap ? b->cap * 2 : 256; b->w = realloc(b->w, b->cap * 4); }
    b->w[b->n++] = x;
}
static void bins(buf_t *b, uint32_t op, const uint32_t *ops, uint32_t n) {
    bput(b, ((n + 1u) << 16) | op);
    for (uint32_t i = 0; i < n; i++) bput(b, ops[i]);
}
#define I0(b, op) do { bput((b), (1u << 16) | (op)); } while (0)
#define I(b, op, ...) do { const uint32_t a_[] = {__VA_ARGS__}; bins((b), (op), a_, (uint32_t)(sizeof a_ / 4)); } while (0)

static int have_spirv_val(void) { return system("spirv-val --version >/dev/null 2>&1") == 0; }

static int validate_spv(const uint32_t *w, size_t nw, const char *tag) {
    if (!g_has_val) return 1;
    char path[256];
    snprintf(path, sizeof path, "/tmp/t_vk_clip_emu_%d.spv", (int)getpid());
    FILE *f = fopen(path, "wb");
    if (!f) { printf("  cannot write %s\n", path); return 0; }
    fwrite(w, 4, nw, f);
    fclose(f);
    char cmd[400];
    snprintf(cmd, sizeof cmd, "spirv-val --target-env vulkan1.3 %s", path);
    int r = system(cmd);
    remove(path);
    g_val_ran++;
    if (r != 0) printf("  spirv-val FAILED on %s\n", tag);
    return r == 0;
}

static int count_op(const uint32_t *w, size_t nw, uint32_t op) {
    int c = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t len = w[i] >> 16;
        if (!len || i + len > nw) break;
        if ((w[i] & 0xffffu) == op) c++;
        i += len;
    }
    return c;
}

static uint32_t *load_file_words(const char *path, size_t *out_nw) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 20 || (sz & 3)) { fclose(f); return NULL; }
    uint32_t *w = malloc((size_t)sz);
    if (!w) { fclose(f); return NULL; }
    if (fread(w, 1, (size_t)sz, f) != (size_t)sz) { free(w); fclose(f); return NULL; }
    fclose(f);
    *out_nw = (size_t)sz / 4;
    return w;
}

// Build configurable synthetic VS with gl_PerVertex { Position, PointSize, ClipDistance[8], CullDistance[1] }
// mode flags:
//   bit 0: emit OpCapability ClipDistance
//   bit 1: write plane 1 (runtime) instead of plane 0
//   bit 2: dynamic plane index (runtime int loaded from input)
//   bit 3: emit OpCapability CullDistance
//   bit 4: write CullDistance[0]
//   bit 5: read ClipDistance[0] via OpLoad
//   bit 6: const-zero-only ClipDistance[0..1] (M3a style)
//   bit 7: out-of-bounds plane 8
//   bit 8: non-trailing ClipDistance (member 1 = ClipDistance, member 2 = PointSize)
//   bit 9: standalone BuiltIn ClipDistance var instead of gl_PerVertex member
//   bit 10: standalone BuiltIn CullDistance var
//   bit 11: multi-location outputs (mat4 at loc 0 -> 0..3, vec4[3] at loc 4 -> 4..6, struct block at loc 8..9)
//   bit 12: Geometry execution model instead of Vertex
static buf_t make_test_vs(unsigned flags) {
    buf_t b = {0};
    uint32_t hdr[5] = {0x07230203u, 0x00010300u, 0u, 80u, 0u};
    for (int i = 0; i < 5; i++) bput(&b, hdr[i]);

    I(&b, 17, 1); // OpCapability Shader
    if (flags & (1u << 12)) I(&b, 17, 2); // Geometry
    if (flags & (1u << 0)) I(&b, 17, 32); // ClipDistance
    if (flags & (1u << 3)) I(&b, 17, 33); // CullDistance
    I(&b, 14, 0, 1); // OpMemoryModel Logical GLSL450

    // OpEntryPoint
    {
        uint32_t ep[16]; uint32_t n = 0;
        ep[n++] = (flags & (1u << 12)) ? 3u : 0u; // GS or VS
        ep[n++] = 1; // %main
        ep[n++] = 0x6e69616du; ep[n++] = 0; // "main"
        ep[n++] = 20; // %pv_var
        ep[n++] = 21; // %in_v (Location 0 Input)
        if (flags & (1u << 9)) ep[n++] = 22; // standalone %clip_var
        if (flags & (1u << 10)) ep[n++] = 23; // standalone %cull_var
        if (flags & (1u << 11)) { ep[n++] = 60; ep[n++] = 61; ep[n++] = 62; }
        bins(&b, 15, ep, n);
    }
    if (flags & (1u << 12)) {
        I(&b, 16, 1, 22); // Triangles
        I(&b, 16, 1, 28); // OutputTriangleStrip
        I(&b, 16, 1, 26, 3); // OutputVertices 3
    }

    // Decorations
    I(&b, 71, 15, 2); // Block %PerVertex
    if (flags & (1u << 8)) {
        // Non-trailing: 0=Position, 1=ClipDistance, 2=PointSize
        I(&b, 72, 15, 0, 11, 0);
        I(&b, 72, 15, 1, 11, 3);
        I(&b, 72, 15, 2, 11, 1);
    } else if (flags & (1u << 9)) {
        I(&b, 72, 15, 0, 11, 0);
        I(&b, 72, 15, 1, 11, 1);
        I(&b, 71, 22, 11, 3); // standalone BuiltIn ClipDistance
    } else {
        I(&b, 72, 15, 0, 11, 0); // Position
        I(&b, 72, 15, 1, 11, 1); // PointSize
        I(&b, 72, 15, 2, 11, 3); // ClipDistance
        I(&b, 72, 15, 3, 11, 4); // CullDistance
    }
    if (flags & (1u << 10)) I(&b, 71, 23, 11, 4); // standalone BuiltIn CullDistance
    I(&b, 71, 21, 30, 0); // Location 0 on %in_v
    if (flags & (1u << 11)) {
        I(&b, 71, 60, 30, 0); // mat4 at loc 0..3
        I(&b, 71, 61, 30, 4); // vec4[3] at loc 4..6
        I(&b, 71, 55, 2);     // Block %OutBlk
        I(&b, 71, 62, 30, 8); // Block variable at loc 8 (member 0 -> loc 8, member 1 sequential -> loc 9)
    }

    // Types
    I(&b, 19, 2);       // void
    I(&b, 33, 3, 2);    // fn() -> void
    I(&b, 22, 4, 32);   // f32
    I(&b, 23, 5, 4, 4); // vec4
    I(&b, 21, 6, 32, 1);// i32
    I(&b, 21, 7, 32, 0);// u32
    I(&b, 43, 6, 8, 0); // i32 0
    I(&b, 43, 6, 9, 1); // i32 1
    I(&b, 43, 6, 10, 2);// i32 2
    I(&b, 43, 6, 11, 3);// i32 3
    I(&b, 43, 7, 12, 8);// u32 8
    I(&b, 43, 7, 13, 1);// u32 1
    I(&b, 28, 14, 4, 12); // float[8]
    I(&b, 28, 16, 4, 13); // float[1]
    if (flags & (1u << 8)) I(&b, 30, 15, 5, 14, 4);
    else if (flags & (1u << 9)) I(&b, 30, 15, 5, 4);
    else I(&b, 30, 15, 5, 4, 14, 16);

    I(&b, 32, 17, 3, 15); // ptr Output PerVertex
    I(&b, 32, 18, 1, 5);  // ptr Input vec4
    I(&b, 32, 19, 3, 4);  // ptr Output f32
    I(&b, 32, 24, 3, 5);  // ptr Output vec4
    I(&b, 32, 25, 3, 14); // ptr Output float[8]
    I(&b, 32, 26, 3, 16); // ptr Output float[1]
    I(&b, 43, 4, 27, 0);  // f32 0.0
    I(&b, 43, 6, 28, 8);  // i32 8 (OOB)

    I(&b, 59, 17, 20, 3); // %pv_var
    I(&b, 59, 18, 21, 1); // %in_v
    if (flags & (1u << 9)) I(&b, 59, 25, 22, 3);  // standalone %clip_var
    if (flags & (1u << 10)) I(&b, 59, 26, 23, 3); // standalone %cull_var
    if (flags & (1u << 11)) {
        I(&b, 24, 50, 5, 4);      // mat4
        I(&b, 43, 7, 51, 3);      // u32 3
        I(&b, 28, 52, 5, 51);     // vec4[3]
        I(&b, 32, 53, 3, 50);     // ptr Output mat4
        I(&b, 32, 54, 3, 52);     // ptr Output vec4[3]
        I(&b, 30, 55, 5, 5);      // struct { vec4; vec4; }
        I(&b, 32, 56, 3, 55);     // ptr Output struct
        I(&b, 59, 53, 60, 3);     // %out_mat4
        I(&b, 59, 54, 61, 3);     // %out_arr3
        I(&b, 59, 56, 62, 3);     // %out_blk
    }

    // Function main()
    I(&b, 54, 2, 1, 0, 3);
    I(&b, 248, 30);
    I(&b, 61, 5, 31, 21); // %v = OpLoad vec4 %in_v
    I(&b, 65, 24, 32, 20, 8); // &pv.Position
    I(&b, 62, 32, 31);        // pv.Position = %v
    I(&b, 81, 4, 33, 31, 0);  // %x = CompositeExtract %v 0

    uint32_t clip_member = (flags & (1u << 8)) ? 9u : 10u; // member 1 or 2
    if (flags & (1u << 6)) {
        // Const-zero-only stores to planes 0 and 1
        I(&b, 65, 19, 34, 20, clip_member, 8);
        I(&b, 62, 34, 27);
        I(&b, 65, 19, 35, 20, clip_member, 9);
        I(&b, 62, 35, 27);
    } else if (flags & (1u << 2)) {
        // Dynamic plane index: bitcast float %x to i32
        I(&b, 124, 6, 36, 33);
        I(&b, 65, 19, 34, 20, clip_member, 36);
        I(&b, 62, 34, 33);
    } else if (flags & (1u << 7)) {
        // OOB plane 8
        I(&b, 65, 19, 34, 20, clip_member, 28);
        I(&b, 62, 34, 33);
    } else if (flags & (1u << 9)) {
        // Standalone ClipDistance[0]
        I(&b, 65, 19, 34, 22, 8);
        I(&b, 62, 34, 27); // init 0.0
        I(&b, 65, 19, 35, 22, 8);
        I(&b, 62, 35, 33); // runtime %x
    } else {
        // Prologue 0.0 init on plane 0 and plane 1, then runtime write to plane 0 (or plane 1 if bit 1 set)
        I(&b, 65, 19, 34, 20, clip_member, 8);
        I(&b, 62, 34, 27);
        I(&b, 65, 19, 35, 20, clip_member, 9);
        I(&b, 62, 35, 27);
        uint32_t tgt_plane = (flags & (1u << 1)) ? 9u : 8u;
        I(&b, 65, 19, 37, 20, clip_member, tgt_plane);
        I(&b, 62, 37, 33);
        if (flags & (1u << 5)) {
            I(&b, 61, 4, 38, 37); // OpLoad ClipDistance[0] -> read!
        }
    }
    if (flags & (1u << 4)) {
        I(&b, 65, 19, 39, 20, 11, 8); // &pv.CullDistance[0]
        I(&b, 62, 39, 33);
    }
    I0(&b, 253); // OpReturn
    I0(&b, 56);  // OpFunctionEnd
    return b;
}

// Build synthetic FS with optional flags:
//   bit 0: EarlyFragmentTests
//   bit 1: PixelInterlockOrderedEXT
//   bit 2: OpControlBarrier
//   bit 3: BuiltIn ClipDistance input read
//   bit 4: Function-scope OpVariable + existing OpKill + OpPhi referencing %entry_lbl
//   bit 5: integer-only FS (no OpTypeFloat, no OpTypeBool)
//   bit 6: occupy Input Location 7
static buf_t make_test_fs(unsigned flags) {
    buf_t b = {0};
    uint32_t hdr[5] = {0x07230203u, 0x00010300u, 0u, 70u, 0u};
    for (int i = 0; i < 5; i++) bput(&b, hdr[i]);

    I(&b, 17, 1); // Shader
    if (flags & (1u << 1)) I(&b, 17, 5378); // FragmentShaderPixelInterlockEXT
    if (flags & (1u << 3)) I(&b, 17, 32);   // ClipDistance
    I(&b, 14, 0, 1);

    // OpEntryPoint
    {
        uint32_t ep[12]; uint32_t n = 0;
        ep[n++] = 4; ep[n++] = 1; ep[n++] = 0x6e69616du; ep[n++] = 0;
        ep[n++] = 20; // %out_col
        if (flags & (1u << 3)) ep[n++] = 21; // %in_clip
        if (flags & (1u << 6)) ep[n++] = 22; // %in_loc7
        bins(&b, 15, ep, n);
    }
    I(&b, 16, 1, 7); // OriginUpperLeft
    if (flags & (1u << 0)) I(&b, 16, 1, 9);    // EarlyFragmentTests
    if (flags & (1u << 1)) I(&b, 16, 1, 5366); // PixelInterlockOrderedEXT

    I(&b, 71, 20, 30, 0); // Location 0 on %out_col
    if (flags & (1u << 3)) I(&b, 71, 21, 11, 3); // BuiltIn ClipDistance
    if (flags & (1u << 6)) { I(&b, 71, 22, 30, 7); I(&b, 71, 22, 14); } // Location 7 Flat

    I(&b, 19, 2);    // void
    I(&b, 33, 3, 2); // fn() -> void

    if (flags & (1u << 5)) {
        // Integer-only FS (no OpTypeFloat, no OpTypeBool!)
        I(&b, 21, 4, 32, 0);     // u32
        I(&b, 23, 5, 4, 4);      // uvec4
        I(&b, 32, 6, 3, 5);      // ptr Output uvec4
        I(&b, 43, 4, 7, 1);      // u32 1
        I(&b, 44, 5, 8, 7, 7, 7, 7); // uvec4(1)
        I(&b, 59, 6, 20, 3);     // %out_col
        if (flags & (1u << 6)) {
            I(&b, 32, 9, 1, 4);  // ptr Input u32
            I(&b, 59, 9, 22, 1); // %in_loc7
        }
        I(&b, 54, 2, 1, 0, 3);
        I(&b, 248, 30);
        I(&b, 62, 20, 8);
        I0(&b, 253);
        I0(&b, 56);
        return b;
    }

    I(&b, 22, 4, 32);   // f32
    I(&b, 23, 5, 4, 4); // vec4
    I(&b, 20, 6);       // bool
    I(&b, 21, 7, 32, 0);// u32
    I(&b, 43, 7, 8, 1); // u32 1
    I(&b, 43, 7, 9, 2); // u32 2 (Scope Workgroup)
    I(&b, 43, 7, 10, 0);// u32 0
    I(&b, 43, 4, 11, 0x3f800000u); // f32 1.0
    I(&b, 44, 5, 12, 11, 11, 11, 11); // vec4(1.0)
    I(&b, 32, 13, 3, 5);  // ptr Output vec4
    I(&b, 32, 14, 7, 4);  // ptr Function f32
    I(&b, 59, 13, 20, 3); // %out_col
    if (flags & (1u << 3)) {
        I(&b, 28, 15, 4, 8);  // float[1]
        I(&b, 32, 16, 1, 15); // ptr Input float[1]
        I(&b, 59, 16, 21, 1); // %in_clip
    }
    if (flags & (1u << 6)) {
        I(&b, 32, 17, 1, 7);  // ptr Input u32
        I(&b, 59, 17, 22, 1); // %in_loc7
    }

    I(&b, 54, 2, 1, 0, 3);
    I(&b, 248, 30); // %entry_lbl
    if (flags & (1u << 4)) {
        // Function-scope OpVariable + branch into merge block with OpPhi referencing %entry_lbl + existing OpKill
        I(&b, 59, 14, 31, 7); // OpVariable Function f32
        I(&b, 62, 31, 11);    // store 1.0
        I(&b, 184, 6, 32, 11, 11); // OpFOrdLessThan 1.0 < 1.0
        I(&b, 247, 34, 0);    // OpSelectionMerge %34 None
        I(&b, 250, 32, 33, 34);    // BranchConditional %32 %33 %34
        I(&b, 248, 33);       // %33 (existing kill)
        I0(&b, 252);          // OpKill
        I(&b, 248, 34);       // %34 (OpPhi predecessor is %entry_lbl = 30!)
        I(&b, 245, 4, 35, 11, 30); // OpPhi f32 %11 %30
        I(&b, 62, 20, 12);
    } else {
        if (flags & (1u << 2)) I(&b, 224, 9, 9, 10); // OpControlBarrier
        I(&b, 62, 20, 12);
    }
    I0(&b, 253);
    I0(&b, 56);
    return b;
}

int main(void) {
    g_has_val = have_spirv_val();
    printf("t_vk_clip_emu: spirv-val=%s\n", g_has_val ? "available" : "unavailable");
    if (!g_has_val && getenv("DM_CLIP_REQUIRE_VAL") && atoi(getenv("DM_CLIP_REQUIRE_VAL"))) {
        CHECK(0, "DM_CLIP_REQUIRE_VAL=1 but spirv-val not found");
        return 1;
    }

    char err[256];
    vka_spv_clip_info vi, fi;

    // 1. Non-clipping selftest VS/FS/GS must return VKA_SPV_CLIP_NONE (unreferenced gl_PerVertex members ignored)
    CHECK(vka_spv_clip_inspect(SPV_TRI_VERT, sizeof SPV_TRI_VERT / 4, &vi) == VKA_SPV_CLIP_NONE, "SPV_TRI_VERT should be CLIP_NONE, got %d (%s)", vi.status, vi.reason);
    CHECK(vka_spv_clip_inspect(SPV_TRI_FRAG, sizeof SPV_TRI_FRAG / 4, &fi) == VKA_SPV_CLIP_NONE, "SPV_TRI_FRAG should be CLIP_NONE, got %d (%s)", fi.status, fi.reason);
    CHECK(vka_spv_clip_inspect(SPV_PASS_GEOM, sizeof SPV_PASS_GEOM / 4, &vi) == VKA_SPV_CLIP_NONE, "SPV_PASS_GEOM should be CLIP_NONE, got %d (%s)", vi.status, vi.reason);

    // 2. Synthetic supported static plane-0 VS (with & without OpCapability ClipDistance), determinism, and validation
    for (int with_cap = 0; with_cap <= 1; with_cap++) {
        buf_t vs = make_test_vs(with_cap ? 1u : 0u);
        CHECK(vka_spv_clip_inspect(vs.w, vs.n, &vi) == VKA_SPV_CLIP_SUPPORTED, "syn VS (cap=%d) should be SUPPORTED, got %d (%s)", with_cap, vi.status, vi.reason);
        CHECK(vi.clip_active_mask == 0x01u, "expected active mask 0x1, got 0x%x", vi.clip_active_mask);
        CHECK(vi.clip_written_mask == 0x03u, "expected written mask 0x3, got 0x%x", vi.clip_written_mask);
        int loc = vka_spv_clip_alloc_loc(&vi, NULL, 32);
        CHECK(loc == 0, "expected dynamic lowest free loc 0, got %d", loc);
        size_t n1 = 0, n2 = 0; uint32_t pm1 = 0, pm2 = 0;
        uint32_t *o1 = vka_spv_clip_lower_vs(vs.w, vs.n, (uint32_t)loc, 0, &pm1, &n1, err, sizeof err);
        uint32_t *o2 = vka_spv_clip_lower_vs(vs.w, vs.n, (uint32_t)loc, 0, &pm2, &n2, err, sizeof err);
        CHECK(o1 && o2, "lower_vs failed: %s", err);
        if (o1 && o2) {
            CHECK(pm1 == 0x01u && pm2 == 0x01u, "out_plane_mask mismatch");
            CHECK(n1 == n2 && memcmp(o1, o2, n1 * 4) == 0, "lower_vs not deterministic");
            CHECK(validate_spv(o1, n1, with_cap ? "syn_vs_cap" : "syn_vs_nocap"), "spirv-val failed");
            vka_spv_clip_info post;
            CHECK(vka_spv_clip_inspect(o1, n1, &post) == VKA_SPV_CLIP_NONE, "post-lower VS should be CLIP_NONE, got %d", post.status);
            CHECK((post.out_loc_mask & (1ULL << loc)) != 0, "post-lower VS should occupy loc %d", loc);
        }
        free(o1); free(o2); free(vs.w);
    }

    // 3. Standalone BuiltIn ClipDistance variable VS
    {
        buf_t vs = make_test_vs((1u << 9) | 1u);
        CHECK(vka_spv_clip_inspect(vs.w, vs.n, &vi) == VKA_SPV_CLIP_SUPPORTED, "standalone VS should be SUPPORTED, got %d (%s)", vi.status, vi.reason);
        size_t on = 0; uint32_t pm = 0;
        uint32_t *o = vka_spv_clip_lower_vs(vs.w, vs.n, 5, 0x01u, &pm, &on, err, sizeof err);
        CHECK(o != NULL, "standalone lower_vs failed: %s", err);
        if (o) {
            CHECK(validate_spv(o, on, "standalone_vs"), "spirv-val failed on standalone VS");
            CHECK(vka_spv_clip_inspect(o, on, &vi) == VKA_SPV_CLIP_NONE, "post-lower standalone VS should be NONE");
        }
        free(o); free(vs.w);
    }

    // 4. Const-zero-only M3a-style VS -> lowered cleanly (never crashes Mali, never strips semantics)
    {
        buf_t vs = make_test_vs(1u << 6);
        CHECK(vka_spv_clip_inspect(vs.w, vs.n, &vi) == VKA_SPV_CLIP_SUPPORTED, "M3a-style VS should be SUPPORTED, got %d (%s)", vi.status, vi.reason);
        size_t on = 0;
        uint32_t *o = vka_spv_clip_lower_vs(vs.w, vs.n, 3, 0x01u, NULL, &on, err, sizeof err);
        CHECK(o && validate_spv(o, on, "m3a_const_zero_vs"), "M3a-style lower_vs failed: %s", err);
        free(o); free(vs.w);
    }

    // 5. Synthesized discard-only FS (multiple locations, determinism, invalid mask rejection)
    {
        uint32_t locs[4] = {0, 4, 17, 31};
        for (int k = 0; k < 4; k++) {
            size_t n1 = 0, n2 = 0;
            uint32_t *f1 = vka_spv_clip_synth_fs(locs[k], 0x01u, &n1, err, sizeof err);
            uint32_t *f2 = vka_spv_clip_synth_fs(locs[k], 0x01u, &n2, err, sizeof err);
            CHECK(f1 && f2 && n1 == n2 && memcmp(f1, f2, n1 * 4) == 0, "synth_fs loc=%u failed/non-deterministic: %s", locs[k], err);
            if (f1) {
                CHECK(validate_spv(f1, n1, "synth_fs"), "spirv-val failed on synth_fs loc=%u", locs[k]);
                CHECK(vka_spv_clip_inspect(f1, n1, &fi) == VKA_SPV_CLIP_NONE, "synth_fs inspect not NONE");
                CHECK(!fi.has_early_z && !fi.has_frag_depth && fi.out_loc_mask == 0, "synth_fs unexpected modes/outputs");
                CHECK(fi.in_loc_mask == (1ULL << locs[k]) && fi.in_comp_mask[locs[k]] == 0x01u, "synth_fs input loc/comp mismatch");
                CHECK(count_op(f1, n1, 252) == 1, "synth_fs expected 1 OpKill");
            }
            free(f1); free(f2);
        }
        size_t on = 0;
        CHECK(!vka_spv_clip_synth_fs(0, 0x00u, &on, err, sizeof err), "synth_fs must reject mask 0");
        CHECK(!vka_spv_clip_synth_fs(0, 0x02u, &on, err, sizeof err), "synth_fs must reject plane 1");
        CHECK(!vka_spv_clip_synth_fs(64, 0x01u, &on, err, sizeof err), "synth_fs must reject loc 64");
    }

    // 6. Existing FS prologue injection: Function-scope OpVariable + existing OpKill + OpPhi referencing %entry_lbl + integer-only FS + SPV_TRI_FRAG
    {
        buf_t fs_phi = make_test_fs(1u << 4);
        CHECK(validate_spv(fs_phi.w, fs_phi.n, "orig_fs_phi"), "test fixture orig_fs_phi invalid");
        size_t n1 = 0, n2 = 0;
        uint32_t *o1 = vka_spv_clip_inject_fs(fs_phi.w, fs_phi.n, 12, 0x01u, &n1, err, sizeof err);
        uint32_t *o2 = vka_spv_clip_inject_fs(fs_phi.w, fs_phi.n, 12, 0x01u, &n2, err, sizeof err);
        CHECK(o1 && o2 && n1 == n2 && memcmp(o1, o2, n1 * 4) == 0, "inject_fs phi failed: %s", err);
        if (o1) {
            CHECK(validate_spv(o1, n1, "inject_fs_phi"), "spirv-val failed on OpPhi FS");
            CHECK(count_op(o1, n1, 252) == 2, "expected 2 OpKills (prologue + existing), got %d", count_op(o1, n1, 252));
        }
        free(o1); free(o2); free(fs_phi.w);

        buf_t fs_int = make_test_fs(1u << 5);
        CHECK(validate_spv(fs_int.w, fs_int.n, "orig_fs_int"), "test fixture orig_fs_int invalid");
        o1 = vka_spv_clip_inject_fs(fs_int.w, fs_int.n, 2, 0x01u, &n1, err, sizeof err);
        CHECK(o1 && validate_spv(o1, n1, "inject_fs_int"), "integer-only inject_fs failed: %s", err);
        free(o1); free(fs_int.w);

        o1 = vka_spv_clip_inject_fs(SPV_TRI_FRAG, sizeof SPV_TRI_FRAG / 4, 15, 0x01u, &n1, err, sizeof err);
        CHECK(o1 && validate_spv(o1, n1, "inject_spv_tri_frag"), "SPV_TRI_FRAG inject_fs failed: %s", err);
        free(o1);
    }

    // 7. Multi-location interface occupancy & location collision handling
    {
        buf_t vs = make_test_vs(1u << 11); // occupies 0..3 (mat4), 4..6 (vec4[3]), 8..9 (struct block)
        buf_t fs = make_test_fs(1u << 6);  // occupies Input loc 7
        CHECK(vka_spv_clip_inspect(vs.w, vs.n, &vi) == VKA_SPV_CLIP_SUPPORTED, "multi-loc VS inspect failed: %s", vi.reason);
        CHECK(vka_spv_clip_inspect(fs.w, fs.n, &fi) == VKA_SPV_CLIP_NONE, "loc7 FS inspect failed: %s", fi.reason);
        CHECK(vi.out_loc_mask == 0x37fu, "expected VS out_loc_mask 0x37f (0..6,8,9), got 0x%llx", (unsigned long long)vi.out_loc_mask);
        CHECK(fi.in_loc_mask == (1ULL << 7), "expected FS in_loc_mask 0x80, got 0x%llx", (unsigned long long)fi.in_loc_mask);
        CHECK(vka_spv_clip_alloc_loc(&vi, &fi, 32) == 10, "expected combined free loc 10, got %d", vka_spv_clip_alloc_loc(&vi, &fi, 32));
        CHECK(vka_spv_clip_alloc_loc(&vi, &fi, 10) == -1, "expected -1 when max_locs=10 and 0..9 occupied");
        size_t on = 0;
        CHECK(!vka_spv_clip_lower_vs(vs.w, vs.n, 2, 0x01u, NULL, &on, err, sizeof err), "lower_vs must reject colliding loc 2 (inside mat4)");
        CHECK(!vka_spv_clip_lower_vs(vs.w, vs.n, 9, 0x01u, NULL, &on, err, sizeof err), "lower_vs must reject colliding loc 9 (inside block)");
        CHECK(!vka_spv_clip_inject_fs(fs.w, fs.n, 7, 0x01u, &on, err, sizeof err), "inject_fs must reject colliding loc 7");
        uint32_t *lv = vka_spv_clip_lower_vs(vs.w, vs.n, 10, 0x01u, NULL, &on, err, sizeof err);
        CHECK(lv && validate_spv(lv, on, "multiloc_vs"), "multi-loc lower_vs at loc 10 failed: %s", err);
        free(lv);
        uint32_t *lf = vka_spv_clip_inject_fs(fs.w, fs.n, 10, 0x01u, &on, err, sizeof err);
        CHECK(lf && validate_spv(lf, on, "multiloc_fs"), "multi-loc inject_fs at loc 10 failed: %s", err);
        free(lf);
        free(vs.w); free(fs.w);
    }

    // 8. Fail-closed rejection suite (unsupported planes, dynamic idx, CullDistance, read, non-trailing, GS, EarlyZ, FS ClipDistance, interlock, barrier)
    {
        struct { unsigned flag; const char *name; } bad_vs[] = {
            {1u << 1, "plane1_active"},
            {1u << 2, "dynamic_idx"},
            {1u << 3, "cull_cap"},
            {1u << 4, "cull_store"},
            {1u << 5, "clip_read"},
            {1u << 7, "plane8_oob"},
            {1u << 8, "non_trailing_member"},
            {1u << 10, "standalone_cull"},
            {1u << 12, "geometry_stage"},
        };
        for (size_t k = 0; k < sizeof bad_vs / sizeof bad_vs[0]; k++) {
            buf_t vs = make_test_vs(bad_vs[k].flag);
            vka_spv_clip_status st = vka_spv_clip_inspect(vs.w, vs.n, &vi);
            CHECK(st == VKA_SPV_CLIP_UNSUPPORTED, "bad VS '%s' expected UNSUPPORTED, got %d (%s)", bad_vs[k].name, st, vi.reason);
            size_t on = 0;
            uint32_t *o = vka_spv_clip_lower_vs(vs.w, vs.n, 17, 0x01u, NULL, &on, err, sizeof err);
            CHECK(o == NULL, "bad VS '%s' lower_vs must fail closed", bad_vs[k].name);
            free(o); free(vs.w);
        }

        struct { unsigned flag; const char *name; } bad_fs[] = {
            {1u << 0, "early_fragment_tests"},
            {1u << 1, "pixel_interlock"},
            {1u << 2, "control_barrier"},
            {1u << 3, "fs_clip_read"},
        };
        for (size_t k = 0; k < sizeof bad_fs / sizeof bad_fs[0]; k++) {
            buf_t fs = make_test_fs(bad_fs[k].flag);
            size_t on = 0;
            uint32_t *o = vka_spv_clip_inject_fs(fs.w, fs.n, 17, 0x01u, &on, err, sizeof err);
            CHECK(o == NULL, "bad FS '%s' inject_fs must fail closed", bad_fs[k].name);
            free(o); free(fs.w);
        }
    }

    // 9. Malformed / truncated SPIR-V must return VKA_SPV_CLIP_ERROR (NEVER VKA_SPV_CLIP_NONE)
    {
        uint32_t bad_magic[5] = {0x12345678u, 0x10300u, 0, 10, 0};
        uint32_t bad_bound[5] = {0x07230203u, 0x10300u, 0, 0x7fffffffu, 0};
        uint32_t zero_inst[6] = {0x07230203u, 0x10300u, 0, 10, 0, 0x00000011u};
        uint32_t trunc_inst[6] = {0x07230203u, 0x10300u, 0, 10, 0, (4u << 16) | 17u};
        uint32_t no_ep[7] = {0x07230203u, 0x10300u, 0, 10, 0, (2u << 16) | 17u, 1u};
        CHECK(vka_spv_clip_inspect(NULL, 0, &vi) == VKA_SPV_CLIP_ERROR, "NULL must be ERROR");
        CHECK(vka_spv_clip_inspect(bad_magic, 4, &vi) == VKA_SPV_CLIP_ERROR, "short len must be ERROR");
        CHECK(vka_spv_clip_inspect(bad_magic, 5, &vi) == VKA_SPV_CLIP_ERROR, "bad magic must be ERROR");
        CHECK(vka_spv_clip_inspect(bad_bound, 5, &vi) == VKA_SPV_CLIP_ERROR, "huge bound must be ERROR");
        CHECK(vka_spv_clip_inspect(zero_inst, 6, &vi) == VKA_SPV_CLIP_ERROR, "zero-len inst must be ERROR");
        CHECK(vka_spv_clip_inspect(trunc_inst, 6, &vi) == VKA_SPV_CLIP_ERROR, "truncated inst must be ERROR");
        CHECK(vka_spv_clip_inspect(no_ep, 7, &vi) == VKA_SPV_CLIP_ERROR, "missing entry point must be ERROR");
    }

    // 10. Real HLE target shaders from IC-G18G-R Phase C (primary VS 206f0c6f284f21e1, secondary pair 7ae2d605ff360404 + d64c6e2e7d9f058c)
    {
        const char *dir = getenv("DM_CLIP_TEST_SPV_DIR");
        if (!dir || !*dir) dir = ".mali-dev/diagnostics/ic-g18gr/phase_c/spv";
        char p1[512], p2[512], p3[512];
        snprintf(p1, sizeof p1, "%s/hle_206f0c6f284f21e1.spv", dir);
        snprintf(p2, sizeof p2, "%s/hle_7ae2d605ff360404.spv", dir);
        snprintf(p3, sizeof p3, "%s/hle_d64c6e2e7d9f058c.spv", dir);
        size_t n1 = 0, n2 = 0, n3 = 0;
        uint32_t *w1 = load_file_words(p1, &n1);
        uint32_t *w2 = load_file_words(p2, &n2);
        uint32_t *w3 = load_file_words(p3, &n3);
        if (w1 && w2 && w3) {
            printf("  testing real HLE target shaders from %s\n", dir);
            // Primary VS
            CHECK(vka_spv_clip_inspect(w1, n1, &vi) == VKA_SPV_CLIP_SUPPORTED, "primary VS inspect failed: %d (%s)", vi.status, vi.reason);
            CHECK(vi.clip_active_mask == 0x01u && vi.clip_written_mask == 0xffu, "primary VS masks mismatch: act=0x%x wr=0x%x", vi.clip_active_mask, vi.clip_written_mask);
            int loc1 = vka_spv_clip_alloc_loc(&vi, NULL, 32);
            CHECK(loc1 == 17, "primary VS expected dynamic loc 17 (0..16 occupied by dm_pad), got %d", loc1);
            size_t on1 = 0, on1b = 0, sfn = 0;
            uint32_t *lv1 = vka_spv_clip_lower_vs(w1, n1, (uint32_t)loc1, 0x01u, NULL, &on1, err, sizeof err);
            uint32_t *lv1b = vka_spv_clip_lower_vs(w1, n1, (uint32_t)loc1, 0x01u, NULL, &on1b, err, sizeof err);
            uint32_t *sfs = vka_spv_clip_synth_fs((uint32_t)loc1, 0x01u, &sfn, err, sizeof err);
            CHECK(lv1 && lv1b && on1 == on1b && memcmp(lv1, lv1b, on1 * 4) == 0, "primary VS lowering/determinism failed: %s", err);
            CHECK(sfs != NULL, "primary synth FS failed: %s", err);
            if (lv1) CHECK(validate_spv(lv1, on1, "hle_206f0c6f284f21e1_lowered"), "primary VS spirv-val failed");
            if (sfs) CHECK(validate_spv(sfs, sfn, "hle_206f0c6f284f21e1_synth_fs"), "primary synth FS spirv-val failed");
            free(lv1); free(lv1b); free(sfs);

            // Secondary VS + FS
            CHECK(vka_spv_clip_inspect(w2, n2, &vi) == VKA_SPV_CLIP_SUPPORTED, "secondary VS inspect failed: %d (%s)", vi.status, vi.reason);
            CHECK(vka_spv_clip_inspect(w3, n3, &fi) == VKA_SPV_CLIP_NONE, "secondary FS inspect failed: %d (%s)", fi.status, fi.reason);
            CHECK(!fi.has_early_z && fi.has_derivatives && !fi.has_interlock, "secondary FS flags unexpected");
            int loc2 = vka_spv_clip_alloc_loc(&vi, &fi, 32);
            CHECK(loc2 == 17, "secondary pair expected dynamic loc 17, got %d", loc2);
            size_t on2 = 0, on3 = 0, on3b = 0;
            uint32_t *lv2 = vka_spv_clip_lower_vs(w2, n2, (uint32_t)loc2, 0x01u, NULL, &on2, err, sizeof err);
            uint32_t *lf3 = vka_spv_clip_inject_fs(w3, n3, (uint32_t)loc2, 0x01u, &on3, err, sizeof err);
            uint32_t *lf3b = vka_spv_clip_inject_fs(w3, n3, (uint32_t)loc2, 0x01u, &on3b, err, sizeof err);
            CHECK(lv2 != NULL, "secondary VS lower failed: %s", err);
            CHECK(lf3 && lf3b && on3 == on3b && memcmp(lf3, lf3b, on3 * 4) == 0, "secondary FS inject/determinism failed: %s", err);
            if (lv2) CHECK(validate_spv(lv2, on2, "hle_7ae2d605ff360404_lowered"), "secondary VS spirv-val failed");
            if (lf3) {
                CHECK(validate_spv(lf3, on3, "hle_d64c6e2e7d9f058c_injected"), "secondary FS spirv-val failed");
                CHECK(count_op(lf3, on3, 252) == count_op(w3, n3, 252) + 1, "secondary FS must preserve all existing OpKills + 1 prologue OpKill");
            }
            free(lv2); free(lf3); free(lf3b);
        } else {
            printf("  note: optional real HLE SPV specimens not found at %s (skipped)\n", dir);
        }
        free(w1); free(w2); free(w3);
    }

    printf("t_vk_clip_emu: %s (failures=%d, spirv-val checks=%d)\n", g_fail ? "FAIL" : "PASS", g_fail, g_val_ran);
    return g_fail ? 1 : 0;
}
