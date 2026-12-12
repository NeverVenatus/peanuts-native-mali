package dev.nxnative.android;
// [MALI-EXT] The launcher side of the Dragon's Dogma: Dark Arisen / Mali-G720 work, in one file so the upstream ones (GameActivity, GameSettings) get a one-line hook each:
//  - Screen mode (16:9 Original / Zoom proporcional suave / Ultrawide 20:9 3D (Experimental), the last one only for DDDA 1.0.0) and the colour grade (brightness, contrast,
//    saturation, neutral 100 %): DM_VK_ZOOM_FILL, DM_DDDA_ASPECT + DM_VK_STRETCH, DM_VK_GRADE (the host: vka_present.c, hle_fpslock.c ddda_tick)
//  - Texture alpha (Chimera's neck and mane): DM_VK_MALI_ASTC_ALPHA2P / DM_VK_MALI_ASTC_SKIP_ALPHA (vka_astc_gpu.c, vka_tex.c; docs/UPSTREAM_AUDIT.md)
//  - Experimental Mali switches, all OFF by default, with a boot guard: a start that does not reach 15 s of play counts as a failure (exp_boot_failures); after two in a row
//    every experimental switch is turned off again (an explicit OFF) and the next Settings visit says so
//  - The game's own offline and audio choices (DM_OFFLINE, PN_AUDIO_FOLLOW=0), and the engine's frame cap above 30 (DM_FPS_TARGET)
// Every value is a per-game launcher choice (Prefs.gameKey), read at the start (an env.txt line comes later and still wins).

import android.content.Context;
import android.content.SharedPreferences;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.SeekBar;
import android.widget.TextView;

import java.util.List;
import java.util.Locale;
import java.util.function.Consumer;

final class DddaOptions {
    private DddaOptions() {}

    static final String DDDA = "010032C00AC58000";
    static boolean isDdda(String id) { return DDDA.equalsIgnoreCase(id); }

    // ---- Mali's default resolution scale ----
    /** DDDA on a Mali GPU (Arm, PCI vendor 0x13b5) starts at 0.75x unless the player chose a scale (Resolution scale, the game's own or the default): the stock Mali driver's budget.
     *  Upstream's launcher has no recommend key for the scale, so the fork's default is applied here, only where the GPU is Mali (other GPUs: the launcher's own 1x) */
    static final String MALI_SCALE = "0.75";
    static boolean mali(Context c) {
        try {
            String v = Prefs.facts(c, Recommend.SYSTEM).get("gpu.vendor");
            return v != null && Long.decode(v.trim()) == 0x13b5L;
        } catch (RuntimeException e) { return false; }
    }
    static boolean maliScaleDefault(Context c, String id) { return isDdda(id) && mali(c) && !ResScale.own(c, id) && ResScale.global(c) == ResScale.ONE; }

    // ---- Screen mode ----
    static final int SCREEN_ORIGINAL = 0, SCREEN_ZOOM = 1, SCREEN_ULTRAWIDE = 2;
    static final String[] SCREEN_NAMES = {"16:9 Original", "Zoom proporcional suave", "Ultrawide 20:9 3D (Experimental)"};
    static final String SCREEN_KEY = "screen_mode";
    /** How far the soft zoom goes from the fitted picture to the filled one (DM_VK_ZOOM_FILL, percent): bars narrower, a little cut at the edges, nothing stretched */
    static final int ZOOM_SOFT_PCT = 60;

    static int screenMode(Context c, String id) {
        int v = Prefs.of(c).getInt(Prefs.gameKey(SCREEN_KEY, id), SCREEN_ORIGINAL);
        if (v < 0 || v >= SCREEN_NAMES.length || v == SCREEN_ULTRAWIDE && !isDdda(id)) return SCREEN_ORIGINAL;
        return v;
    }
    static void screenMode(Context c, String id, int v) { Prefs.of(c).edit().putInt(Prefs.gameKey(SCREEN_KEY, id), v).commit(); }

    // ---- Colour grade, in percent (100 = neutral) ----
    static final String[] GRADE_KEYS = {"grade_b", "grade_c", "grade_s"};
    static final int[] GRADE_MIN = {50, 50, 0}, GRADE_MAX = {160, 160, 200};   // the host clamps the same (vka_present.c grade_get)
    static int grade(Context c, String id, int i) {
        int v = Prefs.of(c).getInt(Prefs.gameKey(GRADE_KEYS[i], id), 100);
        return Math.max(GRADE_MIN[i], Math.min(GRADE_MAX[i], v));
    }
    static boolean gradeNeutral(Context c, String id) { return grade(c, id, 0) == 100 && grade(c, id, 1) == 100 && grade(c, id, 2) == 100; }
    static String gradeEnv(Context c, String id) {
        return String.format(Locale.ROOT, "%.2f,%.2f,%.2f", grade(c, id, 0) / 100.0, grade(c, id, 1) / 100.0, grade(c, id, 2) / 100.0);
    }

    // ---- Mali texture alpha and experimental switches ----
    /** One per-game on/off switch: its stored key, its host switch, and what it says */
    static final class Flag {
        final String key, env, icon, title, on, off, onVal, offVal;
        final boolean experimental;
        Flag(String key, String env, String icon, String title, String on, String off, boolean experimental) { this(key, env, icon, title, on, off, experimental, "1", "0"); }
        /** onVal / offVal: the host switch's value for each state (a count, not only 1 / 0) */
        Flag(String key, String env, String icon, String title, String on, String off, boolean experimental, String onVal, String offVal) {
            this.key = key; this.env = env; this.icon = icon; this.title = title; this.on = on; this.off = off; this.experimental = experimental; this.onVal = onVal; this.offVal = offVal;
        }
    }
    static final Flag ALPHA2P = new Flag("exp_alpha2p", "DM_VK_MALI_ASTC_ALPHA2P", "🦁", "Quimera: alfa BC en ASTC (2 planos)",
            "BC1/2/3/7 con alfa: color en un plano ASTC y alfa en el otro (cuello y melena)", "Un solo plano de pesos: el alfa arrastra el color", true);
    static final Flag SKIP_ALPHA = new Flag("exp_skip_alpha", "DM_VK_MALI_ASTC_SKIP_ALPHA", "🦁", "Quimera: BC con alfa sin ASTC",
            "Las texturas BC con alfa quedan en RGBA8 (más memoria, sin artefactos de ASTC)", "Las texturas BC con alfa también se recodifican a ASTC", false);
    // Mali engine switches ported from the reference ports (docs/UPSTREAM_AUDIT.md), all OFF by default and all with a fallback in the host
    static final Flag AHB_ALIAS = new Flag("exp_ahb_alias", "DM_VK_MALI_AHB_ALIAS", "🧠", "Memoria AHardwareBuffer (sin copias)",
            "Intenta mapear la memoria del juego como un buffer compartido con la GPU en vez del modo staging; si la sonda falla, vuelve al staging (Mali r49p1: por validar)", "Modo staging de Mali (copias entre memoria del juego y GPU)", true);
    static final Flag UB_PARTIAL = new Flag("exp_ub_partial", "DM_VK_EXP_UB_PARTIAL", "🧩", "Copias parciales de uniformes",
            "Las copias diferidas de buffers uniformes solo llevan los bytes que el shader lee", "Se copia el rango completo del buffer uniforme", true);
    static final Flag KEEP_RTVIEW = new Flag("exp_keep_rtview", "DM_VK_MALI_KEEP_RTVIEW", "🛡", "Conservar vistas de render targets",
            "No destruye las vistas usadas como destino de render (errata 3786926 de Arm: handles reciclados)", "Se destruyen todas las vistas al liberar la imagen", true);
    static final Flag TEX_WAYS = new Flag("exp_tex_ways", "DM_VK_TEX_MEMO_WAYS", "🗂", "Caché de vistas de textura (4 vías)",
            "Memoria de vistas de textura asociativa de 4 vías (menos choques entre texturas)", "Memoria de vistas de textura de correspondencia directa", true, "4", "1");
    static final Flag BG_PIN = new Flag("exp_bg_pin", "DM_VK_COMPILER_BG_CORES", "🧵", "Compilar shaders fuera del núcleo rápido",
            "Los hilos que compilan shaders/pipelines no usan los núcleos más rápidos", "Los hilos de compilación van donde decida el sistema", true, "1", "0");
    /** Every experimental switch (OFF by default; the boot guard turns them all off after two starts that did not last 15 s) */
    static final Flag[] FLAGS = {ALPHA2P, SKIP_ALPHA, AHB_ALIAS, UB_PARTIAL, KEEP_RTVIEW, TEX_WAYS, BG_PIN};

    static boolean flag(Context c, String id, Flag f) { return Prefs.of(c).getBoolean(Prefs.gameKey(f.key, id), false); }
    static void flag(Context c, String id, Flag f, boolean on) { Prefs.of(c).edit().putBoolean(Prefs.gameKey(f.key, id), on).commit(); }
    static boolean anyExperimental(Context c, String id) {
        for (Flag f : FLAGS) if (f.experimental && flag(c, id, f)) return true;
        return false;
    }

    // ---- The boot guard ----
    static final String FAILS_KEY = "exp_boot_failures", TRIPPED_KEY = "exp_guard_tripped";
    static final int FAIL_LIMIT = 2;
    static final long STABLE_MS = 15000;

    /** Once a start, before the environment is built: counts this start as a failure until it has run STABLE_MS; two failures in a row turn every experimental switch off */
    static void begin(Context c, String id) {
        if (!isDdda(id) || !anyExperimental(c, id)) return;
        SharedPreferences sp = Prefs.of(c);
        String key = Prefs.gameKey(FAILS_KEY, id);
        int fails = sp.getInt(key, 0);
        if (fails >= FAIL_LIMIT) {
            SharedPreferences.Editor e = sp.edit();
            for (Flag f : FLAGS) if (f.experimental) e.putBoolean(Prefs.gameKey(f.key, id), false);   // an explicit OFF: a seed line of the same switch steps aside
            e.putInt(key, 0).putBoolean(Prefs.gameKey(TRIPPED_KEY, id), true).commit();
            android.util.Log.w("nxlaunch", "ddda-options: " + fails + " starts in a row did not reach " + STABLE_MS / 1000 + " s: every experimental switch is OFF again");
        } else {
            sp.edit().putInt(key, fails + 1).commit();
            android.util.Log.i("nxlaunch", "ddda-options: experimental switches on, start counts as failure " + (fails + 1) + "/" + FAIL_LIMIT + " until " + STABLE_MS / 1000 + " s of play");
        }
    }
    /** The game has run STABLE_MS (or the player left it): the count starts again. Posted once a start, on the main looper, whatever happens to the activity */
    static void stable(Context c, String id) { Prefs.of(c).edit().putInt(Prefs.gameKey(FAILS_KEY, id), 0).commit(); }
    static void stableLater(Context c, String id) {
        if (!isDdda(id) || Prefs.of(c).getInt(Prefs.gameKey(FAILS_KEY, id), 0) == 0) return;
        final Context app = c.getApplicationContext();
        new android.os.Handler(android.os.Looper.getMainLooper()).postDelayed(() -> stable(app, id), STABLE_MS);
    }
    /** A start the player ended (Stop): not a crash */
    static void cleanExit(Context c, String id) { if (isDdda(id) && !failedStart) stable(c, id); }
    private static boolean failedStart;
    /** GameActivity.fail: a start that could not go on is not a player's exit */
    static void startFailed() { failedStart = true; }
    static boolean tripped(Context c, String id) { return Prefs.of(c).getBoolean(Prefs.gameKey(TRIPPED_KEY, id), false); }

    // ---- The environment ----
    /** The switches of this file for a start (after Prefs.stretch's DM_VK_STRETCH: a later line wins, and the launcher's choices stand against the bootstrap seed) */
    static void env(android.app.Activity a, String id, List<String> env) {
        failedStart = false;
        begin(a, id);   // counts this start as a failure until it has run STABLE_MS
        if (isDdda(id)) {
            env.add("DM_OFFLINE=1");        // the game's network calls answer "offline" (hle_net.c), whatever the app updater does
            env.add("PN_AUDIO_FOLLOW=0");   // the sound keeps its own speed: no time-stretch of the DDDA audio at 30 fps
        }
        stableLater(a, id);
        if (maliScaleDefault(a, id)) env.add("DM_RES_SCALE=" + MALI_SCALE);   // before ResScale's own line of a chosen scale, which never coexists with it (own / global)
        int mode = screenMode(a, id);
        if (mode == SCREEN_ZOOM) env.add("DM_VK_ZOOM_FILL=" + ZOOM_SOFT_PCT);
        else if (mode == SCREEN_ULTRAWIDE) {
            env.add("DM_DDDA_ASPECT=" + ultrawideRatio(a));
            env.add("DM_VK_STRETCH=1");   // the wide 3D picture fills the display: the 2D interface is stretched with it (experimental)
        }
        if (!gradeNeutral(a, id)) env.add("DM_VK_GRADE=" + gradeEnv(a, id));
        if (isDdda(id)) for (Flag f : FLAGS) env.add(f.env + "=" + (flag(a, id, f) ? f.onVal : f.offVal));
        android.util.Log.i("nxnative", "ddda-options: screen=" + SCREEN_NAMES[mode] + " grade=" + gradeEnv(a, id)
                + (isDdda(id) ? " flags=" + flagList(a, id) : ""));
    }
    private static String flagList(Context c, String id) {
        StringBuilder s = new StringBuilder();
        for (Flag f : FLAGS) if (flag(c, id, f)) s.append(s.length() > 0 ? "," : "").append(f.env);
        return s.length() == 0 ? "none" : s.toString();
    }
    /** "<w>:<h>" of the window's own shape (at least 16:9, at most 2.6:1), so a 20:9 or a 19.5:9 phone gets its own picture; 20:9 when the window cannot be read */
    private static String ultrawideRatio(android.app.Activity a) {
        try {
            android.graphics.Rect b = a.getWindowManager().getCurrentWindowMetrics().getBounds();
            double r = (double) Math.max(b.width(), b.height()) / Math.max(1, Math.min(b.width(), b.height()));
            r = Math.max(16.0 / 9.0, Math.min(2.6, r));
            return Math.round(r * 1000) + ":1000";
        } catch (RuntimeException e) { return "20:9"; }
    }
    /** The DDDA engine's frame cap needs the host's target as well as its present limit (hle_fpslock.c "MT Framework mMaxFps"); only above the game's own 30 */
    /** A DDDA frame-rate limit above 30 (the "Frame rate cap" 40 / 45 / 60) also becomes DM_FPS_TARGET: the host raises the engine's mMaxFps (fps_lock rows) to it. Reads the DM_FPS_LIMIT the caller added. */
    static void fpsTarget(String id, List<String> env) {
        if (!isDdda(id)) return;
        int rate = 0;
        for (String e : env) {
            if (e.startsWith("DM_FPS_TARGET=")) return;
            if (e.startsWith("DM_FPS_LIMIT=")) try { rate = Integer.parseInt(e.substring(13).trim()); } catch (NumberFormatException ignored) { rate = 0; }
        }
        if (rate > 30) env.add("DM_FPS_TARGET=" + rate);
    }

    // ---- Settings rows ----
    /** Picture: Screen and Brightness / Contrast / Saturation */
    static void pictureRows(MainActivity a, Game g, Runnable again, Consumer<Ui.Setting> add) {
        String id = g.titleId;
        add.accept(new Ui.Setting(a, "📐", "Pantalla", v -> screenDialog(a, g, again)).value(SCREEN_NAMES[screenMode(a, id)]).chevron(a)
                .note("Aplica al siguiente inicio. El zoom recorta un poco los bordes sin estirar; Ultrawide amplía solo la cámara 3D de DDDA 1.0.0 y estira la interfaz."));
        if (maliScaleDefault(a, id)) add.accept(new Ui.Setting(a, "🔍", "Escala por defecto en Mali", null).value("0,75x")
                .note("Esta GPU es Mali: el juego arranca a 0,75x. Elige otra en \"Resolution scale\" (o 1x) para cambiarlo."));
        String gv = gradeNeutral(a, id) ? "Neutro" : "Brillo " + grade(a, id, 0) + " % · Contraste " + grade(a, id, 1) + " % · Saturación " + grade(a, id, 2) + " %";
        add.accept(new Ui.Setting(a, "🎨", "Brillo, contraste y saturación", v -> gradeDialog(a, g, again)).value(gv).chevron(a)
                .note("Neutro (100 %) no cuesta nada. No se aplica con CRT ni FSR 1."));
    }

    private static void screenDialog(MainActivity a, Game g, Runnable done) {
        String id = g.titleId;
        int n = isDdda(id) ? SCREEN_NAMES.length : SCREEN_ULTRAWIDE;
        String[] labels = java.util.Arrays.copyOf(SCREEN_NAMES, n);
        new dev.peanuts.ui.Sheet(a).setTitle("Pantalla · " + g.name).setSingleChoiceItems(labels, screenMode(a, id), (x, w) -> {
            screenMode(a, id, w);
            x.dismiss();
            done.run();
        }).setNegativeButton("Cancelar", null).show();
    }

    private static void gradeDialog(MainActivity a, Game g, Runnable done) {
        String id = g.titleId;
        String[] names = {"Brillo", "Contraste", "Saturación"};
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.addView(Ui.small(a, "100 % es neutro. Se aplica en la presentación, sin coste con los valores neutros."));
        SeekBar[] bars = new SeekBar[3];
        for (int i = 0; i < 3; i++) {
            final int k = i;
            TextView hdr = Ui.small(a, "\n" + names[k] + ": " + grade(a, id, k) + " %");
            box.addView(hdr);
            SeekBar sb = new SeekBar(a);
            sb.setMax(GRADE_MAX[k] - GRADE_MIN[k]);
            sb.setProgress(grade(a, id, k) - GRADE_MIN[k]);
            sb.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
                @Override public void onProgressChanged(SeekBar s, int p, boolean fromUser) { hdr.setText("\n" + names[k] + ": " + (p + GRADE_MIN[k]) + " %"); }
                @Override public void onStartTrackingTouch(SeekBar s) {}
                @Override public void onStopTrackingTouch(SeekBar s) {}
            });
            bars[k] = sb;
            box.addView(sb);
        }
        Ui.sheet(a, "Brillo, contraste y saturación · " + g.name, box)
                .setPositiveButton("Aplicar", (d, w) -> {
                    SharedPreferences.Editor e = Prefs.of(a).edit();
                    for (int i = 0; i < 3; i++) e.putInt(Prefs.gameKey(GRADE_KEYS[i], id), bars[i].getProgress() + GRADE_MIN[i]);
                    e.commit();
                    done.run();
                })
                .setNeutralButton("Neutro", (d, w) -> {
                    SharedPreferences.Editor e = Prefs.of(a).edit();
                    for (int i = 0; i < 3; i++) e.putInt(Prefs.gameKey(GRADE_KEYS[i], id), 100);
                    e.commit();
                    done.run();
                })
                .setNegativeButton("Cancelar", null)
                .show();
    }

    /** Advanced (DDDA): the Mali texture alpha and experimental switches, the effective configuration and the recommended profile's button */
    static void advancedRows(MainActivity a, Game g, Runnable again, Consumer<Ui.Setting> add) {
        String id = g.titleId;
        if (!isDdda(id)) return;
        if (tripped(a, id)) {
            add.accept(new Ui.Setting(a, "🛑", "Interruptor de seguridad", null).value("Se apagaron los interruptores experimentales")
                    .note("Dos inicios seguidos no llegaron a " + STABLE_MS / 1000 + " s con interruptores experimentales activos: se apagaron. Actívalos de nuevo a mano si quieres reintentar."));
            Prefs.of(a).edit().remove(Prefs.gameKey(TRIPPED_KEY, id)).commit();
        }
        for (Flag f : FLAGS) {
            Ui.Setting s = new Ui.Setting(a, f.icon, f.title, null).toggle(a, flag(a, id, f), (b, on) -> { flag(a, id, f, on); again.run(); }).says(f.on, f.off);
            if (f.experimental) s.badge("Experimental");
            add.accept(s);
        }
        add.accept(new Ui.Setting(a, "⭐", "Restaurar perfil recomendado", v -> Ui.confirmDanger(a, "Restaurar perfil recomendado · " + g.name,
                "Tus elecciones para este juego (escala, upscaler, pantalla, color, interruptores experimentales) vuelven al perfil recomendado para Mali. "
                        + "Extra environment y los saves no se tocan.", "Restaurar", () -> { restore(a, id); again.run(); })).chevron(a));
    }

    /** The launcher's stored choices that make up the Mali profile, removed so the recommended profile (the profile's recommend row and the bootstrap seed) applies again */
    private static final String[] PROFILE_KEYS = {SCREEN_KEY, "grade_b", "grade_c", "grade_s", FAILS_KEY, TRIPPED_KEY};
    static void restore(Context c, String id) {
        Prefs.resetGame(c, id);   // the upstream choices (resolution scale, upscaler, frame cap, console mode …): the profile's recommend row decides again
        SharedPreferences.Editor e = Prefs.of(c).edit();
        for (String k : PROFILE_KEYS) e.remove(Prefs.gameKey(k, id));
        for (Flag f : FLAGS) e.remove(Prefs.gameKey(f.key, id));
        e.commit();
    }
}
