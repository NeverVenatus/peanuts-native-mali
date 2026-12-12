// The frame rate the launcher's overlay shows (nxhost_fps, vk_android.h): the present thread counts each image it hands to the swapchain (vka_fps_note), the game's own
// frames apart from frames the frame generation made (vka_framegen.c), and publishes the counts once a second. Nothing is drawn here: the launcher reads the numbers through JNI,
// draws its text into a bitmap and hands it back (nxhost_overlay_set), and the present draws that into the game's images (vka_present.c ovl_draw). The log gets the same
// numbers every 15 s ("[vk] fps: ...")
#if defined(__ANDROID__)
#include "vka.h"
#include "vk_android.h"

static uint64_t g_win_t0, g_base_n, g_ren_n, g_out_n, g_base_ns_sum, g_last_base, g_log_t;   // present thread only
static _Atomic uint32_t g_pub_base, g_pub_out, g_pub_ft;   // published: fps x 100, fps x 100, frame time in µs
static _Atomic uint64_t g_pub_t;                          // when they were published (now_ns)
static _Atomic int g_fg_state, g_fg_mult;                 // frame generation: 0 off, 1 generating, 2 on but not generating (warming up, paced out), -1 unavailable; frames per game frame
static _Atomic float g_fg_gpu_ms = -1.0f;
static _Atomic uint64_t g_fg_real, g_fg_gen, g_fg_drop;

void vka_fps_fg(int state, int mult) { atomic_store(&g_fg_state, state); atomic_store(&g_fg_mult, mult); }
void vka_fps_note_rendered(void) { g_ren_n++; }
void vka_fps_fg_metrics(float fg_gpu_ms, uint64_t real_n, uint64_t gen_n, uint64_t drop_n) {
    atomic_store(&g_fg_gpu_ms, fg_gpu_ms);
    atomic_store(&g_fg_real, real_n);
    atomic_store(&g_fg_gen, gen_n);
    atomic_store(&g_fg_drop, drop_n);
}

void vka_fps_note(int shown, int generated) {
    if (!shown) return;
    uint64_t t = now_ns();
    if (!g_win_t0) g_win_t0 = t;
    g_out_n++;
    if (!generated) {
        if (g_last_base && t - g_last_base < 1000000000ull) g_base_ns_sum += t - g_last_base;
        g_last_base = t; g_base_n++;
    }
    uint64_t dt = t - g_win_t0;
    if (dt < 1000000000ull) return;
    double s = dt / 1e9;
    uint64_t real_cnt = g_ren_n > g_base_n ? g_ren_n : g_base_n;
    atomic_store(&g_pub_base, (uint32_t)(real_cnt / s * 100 + 0.5));
    atomic_store(&g_pub_out, (uint32_t)(g_out_n / s * 100 + 0.5));
    atomic_store(&g_pub_ft, g_base_n ? (uint32_t)(g_base_ns_sum / g_base_n / 1000) : (real_cnt ? (uint32_t)(1000000.0 * s / real_cnt) : 0));
    atomic_store(&g_pub_t, t);
    if (t - g_log_t >= 15000000000ull) {
        g_log_t = t;
        int st = atomic_load(&g_fg_state);
        VLOG("fps: %.1f game frames a second (%.1f ms), %.1f presented%s", real_cnt / s, real_cnt ? (1000.0 * s / real_cnt) : 0.0, g_out_n / s,
             st == 1 ? " (frame generation on)" : st == 2 ? " (frame generation on, not generating)" : st < 0 ? " (frame generation unavailable)" : "");
        if (st != 0) {
            VLOG("[mali-diag] fg: state=%d real_fps=%.1f out_fps=%.1f fg_gpu=%.2fms real=%llu gen=%llu drop=%llu",
                 st, real_cnt / s, g_out_n / s, atomic_load(&g_fg_gpu_ms),
                 (unsigned long long)atomic_load(&g_fg_real),
                 (unsigned long long)atomic_load(&g_fg_gen),
                 (unsigned long long)atomic_load(&g_fg_drop));
        }
    }
    g_win_t0 = t; g_base_n = g_ren_n = g_out_n = g_base_ns_sum = 0;
}

// The GPU's busy time a frame, averaged over up to 32 recent frames whose time is in (vka_exec.c reads two timestamps per submission; a frame's time is in 8 frames
// later): only when the overlay asks (twice a second), a few atomic loads a frame. -1 without GPU timestamps
uint64_t vka_frame(void); double mtl_gpu_ms(uint64_t f);
static float gpu_ms(void) {
    uint64_t f = vka_frame(); double sum = 0; int n = 0;
    for (uint64_t i = f > 41 ? f - 41 : 0; i + 9 <= f; i++) { double g = mtl_gpu_ms(i); if (g >= 0) { sum += g; n++; } }
    return n ? (float)(sum / n) : -1;
}

int nxhost_fps(float *out, int n) {
    float v[7];
    uint64_t t = atomic_load(&g_pub_t);
    int fresh = t && now_ns() - t < 2500000000ull;   // no present for 2.5 s (a load, the app in the background): nothing to show
    v[0] = fresh ? atomic_load(&g_pub_base) / 100.0f : 0;
    v[1] = fresh ? atomic_load(&g_pub_out) / 100.0f : 0;
    v[2] = fresh ? atomic_load(&g_pub_ft) / 1000.0f : 0;
    v[3] = (float)atomic_load(&g_fg_state);
    v[4] = (float)atomic_load(&g_fg_mult);
    v[5] = fresh && n > 5 ? gpu_ms() : -1;
    v[6] = fresh && n > 6 ? atomic_load(&g_fg_gpu_ms) : -1;
    for (int i = 0; i < n && i < 7; i++) out[i] = v[i];
    return fresh;
}
#endif
