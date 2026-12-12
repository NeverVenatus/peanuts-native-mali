// [MALI-EXT] Dragon's Dogma: Dark Arisen 1.0.0 live probes, included by dm/host/hle_fpslock.c (it uses that file's rd(), fpslocker_store(), g_mod and LOG): fscan_tick (DM_FPS_SCAN research
// scan of where the float 30.0f lives) and ddda_tick (the MT Framework time manager probe and the wide-screen camera scale). Both run only on opt-in switches and write nothing otherwise.

// research aid (DM_FPS_SCAN=<seconds>, DM_FPS_SCAN_FILE=<path>): once, that long after the first present, lists where main's data/bss words hold the float 30.0f, and where an
// object a main global points to (its first 28 KB) does: "B <main offset>" for a global holding it, "O <global's main offset> <object address> <field offset>" for a member. A build whose
// engine limiter has no known row (DDDA 1.0.0) is searched this way; each hit is then checked against the code that reads it, and the confirmed one becomes a k_locks row
static void fscan_tick(void) {
    static int st; static uint64_t t0;
    if (st < 0) return;
    const char *e = getenv("DM_FPS_SCAN"), *path = getenv("DM_FPS_SCAN_FILE");
    if (!e || !path || atoi(e) <= 0) { st = -1; return; }
    uint64_t now = plat_abs_time();
    if (!t0) { t0 = now; return; }
    if (now - t0 < (uint64_t)atoi(e) * 1000000000ull) return;
    st = -1;
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) {
        const module_t *m = &g_mod[i]; uint64_t lo = m->data_off, hi = m->key_page_off ? m->key_page_off : m->size;
        FILE *f = fopen(path, "w"); if (!f) { LOG("[RED] DM_FPS_SCAN_FILE: cannot open %s", path); return; }
        fprintf(f, "# build %s main base %p data %#llx..%#llx\n", m->build_id, (void *)m->base, (unsigned long long)lo, (unsigned long long)hi);
        enum { HS = 1 << 20 }; uint64_t *seen = calloc(HS, sizeof *seen); static uint8_t buf[0x7000];
        uint64_t nptr = 0, nobj = 0, nhit = 0, nbss = 0, lastobj = 0;
        static uint64_t chunk[0x2000]; uint64_t cbase = ~0ull;
        const char *fe = getenv("DM_FPS_SCAN_FIELD"); uint64_t fld = fe ? strtoull(fe, NULL, 0) : 0x168, nh = 0, mb = 0, nraw = 0;
        uint64_t vr[8][2]; int nvr = 0, nvo = 0; const char *ve = getenv("DM_FPS_SCAN_VT");   // "lo-hi,lo-hi" (main offsets, hex)
        for (const char *p = ve; p && *p && nvr < 8;) { char *e3; vr[nvr][0] = strtoull(p, &e3, 16); if (*e3 != '-') break; vr[nvr][1] = strtoull(e3 + 1, &e3, 16); nvr++; p = *e3 == ',' ? e3 + 1 : e3; if (!*e3) break; }
        for (uint64_t g = lo; g + 8 <= hi && nhit < 20000; g += 8) {
            if (g < cbase || g >= cbase + sizeof chunk) {   // 64 KB of main's data/bss at a time (one read each)
                cbase = g; size_t want = hi - g < sizeof chunk ? (size_t)(hi - g) : sizeof chunk; memset(chunk, 0, sizeof chunk);
                if (!rd((uint64_t)(uintptr_t)(m->base + g), chunk, want & ~(size_t)7)) { g += sizeof chunk - 8; continue; }
            }
            uint64_t v = chunk[(g - cbase) >> 3]; if (!v) continue;
            if ((uint32_t)v == 0x41F00000u && nbss < 2000) { fprintf(f, "B %#llx\n", (unsigned long long)g); nbss++; }
            for (int k = 0; k < nvr; k++) if (v >= (uint64_t)(uintptr_t)m->base + vr[k][0] && v < (uint64_t)(uintptr_t)m->base + vr[k][1]) {   // a static object of such a class: the first word of it is the vtable
                uint32_t fv = 0; uint64_t c118 = 0; rd((uint64_t)(uintptr_t)(m->base + g + fld), &fv, 4); rd((uint64_t)(uintptr_t)(m->base + g + 0x118), &c118, 8);
                fprintf(f, "G %#llx vt=%#llx f%#llx=%08x x118=%#llx\n", (unsigned long long)g, (unsigned long long)(v - (uint64_t)(uintptr_t)m->base), (unsigned long long)fld, fv, (unsigned long long)c118);
            }
            if (v < 0x10000000ull || v >= 0x8000000000ull || (v & 7) || (v >= (uint64_t)(uintptr_t)m->base && v < (uint64_t)(uintptr_t)m->base + m->size)) continue;
            nptr++;
            uint64_t h = (v >> 3) * 0x9E3779B97F4A7C15ull >> 44; int dup = 0;
            for (;; h = (h + 1) & (HS - 1)) { if (!seen[h]) { seen[h] = v; break; } if (seen[h] == v) { dup = 1; break; } }
            if (dup || v == lastobj) continue;
            lastobj = v; nobj++;
            size_t n = sizeof buf;
            if (!rd(v, buf, n)) {   // a shorter object at the end of its mapping: page by page up to the first unreadable one
                size_t k = 0; while (k + 0x1000 <= n && rd(v + k, buf + k, 0x1000)) k += 0x1000;
                n = k; if (!n) continue;
            }
            for (size_t o = 0; o + 4 <= n; o += 4) if (*(uint32_t *)(buf + o) == 0x41F00000u && nhit < 20000) { fprintf(f, "O %#llx %#llx %#zx\n", (unsigned long long)g, (unsigned long long)v, o); nhit++; }
        }
        fprintf(f, "# pointers %llu objects %llu member hits %llu bss hits %llu\n", (unsigned long long)nptr, (unsigned long long)nobj, (unsigned long long)nhit, (unsigned long long)nbss);
        // The same float anywhere in the process's anonymous read-write memory (the guest heap), for the objects whose word at DM_FPS_SCAN_FIELD (default 0x168) holds it and whose
        // first word points into main's read-only data (a vtable): "H <object> <vtable - main> <second word at +0x118>"
        FILE *mp = fopen("/proc/self/maps", "re"); char ln[512]; static uint8_t hb[1 << 20];
        while (mp && fgets(ln, sizeof ln, mp) && nh < 4000) {
            unsigned long long s, e2; char pr[8], rest[400] = ""; int pos = 0;
            if (sscanf(ln, "%llx-%llx %7s %*s %*s %*s %n", &s, &e2, pr, &pos) < 3) continue;
            if (pr[0] != 'r' || pr[1] != 'w') continue;
            if (pos > 0) snprintf(rest, sizeof rest, "%s", ln + pos);
            if (strstr(rest, "/dev/") || strstr(rest, "dmabuf") || strstr(rest, "mali") || strstr(rest, "gpu") || strstr(rest, "kgsl") || strstr(rest, ".so") || strstr(rest, "stack") || strstr(rest, "ashmem")) continue;
            if (s >= (uint64_t)(uintptr_t)m->base && e2 <= (uint64_t)(uintptr_t)m->base + m->size + 0x4000000) continue;
            if (e2 - s >= (64ull << 20)) fprintf(f, "# region %llx-%llx %s %s", s, e2, pr, rest[0] ? rest : "(anon)\n");
            for (uint64_t a = s; a < e2 && nh < 4000; a += sizeof hb) {
                size_t n = e2 - a < sizeof hb ? (size_t)(e2 - a) : sizeof hb; if (rd(a, hb, n)) mb += n; else continue;
                for (size_t o = 0; o + 4 <= n; o += 4) {
                    uint32_t w = *(uint32_t *)(hb + o);
                    if (nvr && !(o & 7) && o + 8 <= n) {   // DM_FPS_SCAN_VT: an object of a class whose vtable lies in one of the ranges, whatever its +fld holds
                        uint64_t p = *(uint64_t *)(hb + o), q = (uint64_t)(uintptr_t)m->base;
                        for (int v = 0; v < nvr; v++) if (p >= q + vr[v][0] && p < q + vr[v][1]) {
                            uint64_t ob = a + o, fv = 0, c118 = 0; rd(ob + fld, &fv, 4); rd(ob + 0x118, &c118, 8);
                            if (nvo++ < 4000) fprintf(f, "V %#llx vt=%#llx f%#llx=%08x x118=%#llx\n", (unsigned long long)ob, (unsigned long long)(p - q), (unsigned long long)fld, (unsigned)fv, (unsigned long long)c118);
                        }
                    }
                    if (w != 0x41F00000u && w != 0x42700000u) continue;
                    uint64_t ob = a + o - fld, vt = 0, x118 = 0; nraw++;
                    if ((ob & 7) || !rd(ob, &vt, 8) || vt < (uint64_t)(uintptr_t)m->base + 0x1593000 || vt >= (uint64_t)(uintptr_t)m->base + hi) continue;   // a vtable: in main's read-only data or its data segment
                    rd(ob + 0x118, &x118, 8);
                    fprintf(f, "H %#llx vt=%#llx %s x118=%#llx\n", (unsigned long long)ob, (unsigned long long)(vt - (uint64_t)(uintptr_t)m->base), w == 0x41F00000u ? "30" : "60", (unsigned long long)x118); nh++;
                }
            }
        }
        if (mp) fclose(mp);
        fprintf(f, "# heap bytes scanned %llu, 30.0f/60.0f words %llu, object candidates %llu\n", (unsigned long long)mb, (unsigned long long)nraw, (unsigned long long)nh);
        fclose(f); free(seen);
        LOG("main: DM_FPS_SCAN: %llu objects scanned from main's data/bss, %llu member hits and %llu direct hits of 30.0f → %s", (unsigned long long)nobj, (unsigned long long)nhit, (unsigned long long)nbss, path);
    }
}

// Dragon's Dogma: Dark Arisen 1.0.0 (main BID DEB6B520BB1E0352...): live probe and the wide-screen camera scale (docs/UPSTREAM_AUDIT.md section 6; static analysis only, so
// everything here logs what it reads before it writes, and DM_DDDA_ASPECT unset writes nothing)
//  - DM_FPS_SCAN (any value, no file needed): every 5 s, 12 times, logs the MT Framework time manager S = [main+0x24a6840]: +0x48 mFps, +0x4c mMaxFps, +0x54 mActualFps, +0x78 the
//    frame-time scale, and the camera aspect field [[main+0x24a6828]+0xdb8], so the first validation run shows which field is the limiter and what the game holds
//  - DM_DDDA_ASPECT=<w>:<h> (e.g. 20:9; the launcher's Screen › Ultrawide 20:9 3D (Experimental)): the 3D camera's aspect scale at [[main+0x24a6828]+0xdb8]. The static reading
//    is a factor of 16/9 (camera aspect = 16/9 * s, 1.0 by default; the pillarbox bars are max(0, (s * h - w) / 2)), but it could also hold the absolute aspect (1.7778): the value read
//    first is logged and decides (near 1.0: a factor, written as ratio / (16/9); near 1.7778: the ratio itself; anything else: not written). The game may put its own value back
//    at a scene change, so it is checked on every tick and written again when it differs
#define DDDA_BUILD "deb6b520bb1e0352"
#define DDDA_ASPECT_GLOBAL 0x24a6828ull
#define DDDA_ASPECT_FIELD 0xdb8ull
#define DDDA_FPS_GLOBAL 0x24a6840ull
static void ddda_tick(void) {
    static int st, nprobe, nwrite, kind; static uint64_t t_probe; static float orig, want_f; static const module_t *m;
    if (st < 0) return;
    if (!st) {
        st = -1;
        for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main") && !strncmp(g_mod[i].build_id, DDDA_BUILD, sizeof DDDA_BUILD - 1)) m = &g_mod[i];
        if (!m) return;
        const char *a = getenv("DM_DDDA_ASPECT"); int w = 0, h = 0;
        if (a && sscanf(a, "%d:%d", &w, &h) == 2 && w > 0 && h > 0) { want_f = (float)w / (float)h; if (want_f < 1.0f || want_f > 3.0f) want_f = 0; }
        if (!getenv("DM_FPS_SCAN") && want_f <= 0) return;
        st = 1; LOG("main: DDDA 1.0.0 probe on (DM_FPS_SCAN %s, DM_DDDA_ASPECT %s)", getenv("DM_FPS_SCAN") ? "set" : "off", want_f > 0 ? a : "off");
    }
    uint64_t now = plat_abs_time(), base = (uint64_t)(uintptr_t)m->base, obj = 0, cam = 0; uint32_t u[4] = {0}; float f[4] = {0}, cur = 0;
    rd(base + DDDA_FPS_GLOBAL, &obj, sizeof obj); rd(base + DDDA_ASPECT_GLOBAL, &cam, sizeof cam);
    int have_cam = cam >= 0x10000 && rd(cam + DDDA_ASPECT_FIELD, &cur, sizeof cur);
    if (getenv("DM_FPS_SCAN") && nprobe < 12 && now - t_probe >= 5000000000ull) {
        t_probe = now; nprobe++;
        if (obj >= 0x10000) { rd(obj + 0x48, &u[0], 4); rd(obj + 0x4c, &u[1], 4); rd(obj + 0x54, &u[2], 4); rd(obj + 0x78, &u[3], 4); memcpy(f, u, sizeof f); }
        LOG("main: DDDA probe %d: S=%#llx +0x48 mFps %g +0x4c mMaxFps %g +0x54 mActualFps %g +0x78 %g | camera %#llx +0xdb8 %g", nprobe, (unsigned long long)obj, f[0], f[1], f[2], f[3], (unsigned long long)cam, have_cam ? cur : -1.0f);
    }
    if (want_f <= 0 || !have_cam || !(cur > 0.5f && cur < 3.5f)) return;
    if (!kind) {   // the value read first, before any write of ours
        orig = cur;
        kind = fabsf(cur - 1.0f) < 0.06f ? 1 : fabsf(cur - 16.0f / 9.0f) < 0.06f ? 2 : -1;
        LOG("main: DDDA aspect: [[main+0x24a6828]+0xdb8] = %g before any write: %s", cur, kind == 1 ? "a factor of 16/9 (written as ratio / 1.7778)" : kind == 2 ? "the absolute aspect (written as the ratio)" : "neither 1.0 nor 1.7778: not written");
    }
    if (kind < 0) return;
    float want = kind == 1 ? want_f / (16.0f / 9.0f) : want_f;
    if (fabsf(cur - want) < 0.0005f) return;
    uint32_t bits; memcpy(&bits, &want, sizeof bits); fpslocker_store(cam + DDDA_ASPECT_FIELD, bits);
    if (nwrite++ < 8) LOG("main: DDDA aspect: [[main+0x24a6828]+0xdb8] %g → %g (original %g, target %g:1)", cur, want, orig, want_f);
}
