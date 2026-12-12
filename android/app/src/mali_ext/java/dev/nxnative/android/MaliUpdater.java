package dev.nxnative.android;
// [MALI-EXT] The fork's own updater. Upstream's Updater is for upstream's release app only (it is off for this applicationId, so it never offers an official APK, which lacks
// the Mali patches). This one reads the fork's GitHub releases (BuildConfig.MALI_UPDATE_REPO, "owner/repo"; empty: off, silently), and installs a newer <upstream>-mali.<rev>
// over the app on the phone, so the saves and packs stay. Rules, in MaliUpdateLogic (JVM tests):
//  - the query runs on a background thread, short timeouts, at most once a day (and once a process); no network, a refusal (HTTP 403), a JSON that is not a release: a line, never a crash
//  - the APK and SHA256SUMS.txt come only from https on github.com or GitHub's own release storage; the APK's SHA-256 must be the sums' before the installer is called
//  - the installer is the system's (ACTION_VIEW on MaliFileProvider's URI): the player confirms there; Android only installs it over this app if it is signed with the same key
// No token and no secret: the releases of a public repository need none.

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.util.Log;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;

import javax.net.ssl.HttpsURLConnection;

final class MaliUpdater {
    private MaliUpdater() {}

    private static final String TAG = "nxupdate";
    static final String KEY_ON = "mali_update_on", KEY_LAST = "mali_update_last";
    private static final int API_CONNECT_MS = 6000, API_READ_MS = 8000, DL_CONNECT_MS = 10000, DL_READ_MS = 30000, MAX_HOPS = 5;
    private static final long MAX_TEXT = 1 << 20;
    private static final Handler UI = new Handler(Looper.getMainLooper());

    private static boolean checkedThisStart;
    private static File pending;       // a verified download waiting for "Install unknown apps"
    private static String state = "";  // the line the Settings row shows: checking, up to date, an update, or why not

    /** Whether the fork has a repository to read (a build without one has no updater at all) */
    static boolean enabled() { return MaliUpdateLogic.repo(BuildConfig.MALI_UPDATE_REPO) != null; }
    static boolean autoOn(Context c) { return Prefs.of(c).getBoolean(KEY_ON, true); }

    static String versionLine(Context c) { return "MaliPeanutGPT " + BuildConfig.VERSION_NAME + (state.isEmpty() ? "" : " · " + state); }

    /** Settings › Updates: the switch that lets the app look for a newer release at start (on by default) */
    static void addSettings(MainActivity a, LinearLayout card) {
        if (!enabled()) return;
        card.addView(new Ui.Setting(a, "🌐", "Buscar actualizaciones de la app", null).toggle(a, autoOn(a), (b, on) -> Prefs.of(a).edit().putBoolean(KEY_ON, on).commit())
                .says("Busca una versión nueva en GitHub al abrir la app, como mucho una vez al día (" + BuildConfig.MALI_UPDATE_REPO + ")", "No se busca nada al abrir la app").view);
    }

    // ---- the check ----

    /** MainActivity.onCreate: the background check of a start, when the switch is on and a day has passed. Silent unless there is an update */
    static void onStart(Activity a) {
        if (!enabled() || checkedThisStart || !autoOn(a)) return;
        checkedThisStart = true;
        long last = Prefs.of(a).getLong(KEY_LAST, 0);
        if (!MaliUpdateLogic.due(last, System.currentTimeMillis())) return;
        query(a, false);
    }

    /** The Settings row: a check now, with every state shown */
    static void checkNow(Activity a) {
        if (!enabled()) { msg(a, "Actualizaciones", "Esta compilación no tiene un repositorio de actualizaciones configurado."); return; }
        query(a, true);
    }

    private static void query(Activity a, boolean manual) {
        Context app = a.getApplicationContext();
        AlertDialog[] wait = {null};
        if (manual) wait[0] = new dev.peanuts.ui.Sheet(a).setTitle("Actualizaciones").setMessage("Buscando una versión nueva…").setCancelable(true).show();
        state = "buscando…";
        new Thread(() -> {
            MaliUpdateLogic.Release r = null; String err = null; boolean done = false;
            try {
                String json = httpText(MaliUpdateLogic.latestUrl(BuildConfig.MALI_UPDATE_REPO), true, API_CONNECT_MS, API_READ_MS);
                r = MaliUpdateLogic.parseRelease(json, BuildConfig.MALI_UPDATE_REPO);
                done = true;
            } catch (Throwable e) {
                err = MaliUpdateLogic.friendly(e);
                done = e instanceof IllegalArgumentException || String.valueOf(e.getMessage()).startsWith("HTTP 403");   // an answer, even a refusal, counts as asked today
                Log.w(TAG, "update check: " + e);
            }
            if (done) Prefs.of(app).edit().putLong(KEY_LAST, System.currentTimeMillis()).commit();
            final MaliUpdateLogic.Release rel = r; final String fail = err;
            UI.post(() -> {
                if (wait[0] != null && wait[0].isShowing()) wait[0].dismiss();
                if (gone(a)) return;
                if (fail != null) { state = manual ? "no se pudo comprobar" : ""; if (manual) msg(a, "Actualizaciones", fail); return; }
                if (MaliUpdateLogic.isNewer(BuildConfig.VERSION_NAME, rel.tag)) { state = "disponible " + rel.tag; offer(a, rel); }
                else { state = "al día"; if (manual) msg(a, "Actualizaciones", "Estás al día: " + BuildConfig.VERSION_NAME + "."); }
            });
        }, "mali-update-check").start();
    }

    private static void offer(Activity a, MaliUpdateLogic.Release r) {
        String notes = r.notes.length() > 1500 ? r.notes.substring(0, 1500) + "…" : r.notes;
        new dev.peanuts.ui.Sheet(a).setTitle("Actualización " + r.tag).setMessage(notes.isEmpty() ? "Hay una versión nueva (" + r.tag + ")." : notes)
                .setPositiveButton("Actualizar", (d, w) -> download(a, r)).setNegativeButton("Ahora no", null).show();
    }

    // ---- the download ----

    private static void download(Activity a, MaliUpdateLogic.Release r) {
        dev.peanuts.ui.Sheet.Body box = new dev.peanuts.ui.Sheet.Body(a);
        TextView st = box.text("Descargando…");
        ProgressBar bar = Ui.progress(a);
        bar.setMax(1000);
        box.under(bar);
        final boolean[] cancel = {false};
        AlertDialog d = Ui.sheet(a, "Descargando " + r.tag, box).setCancelable(false).setNegativeButton("Cancelar", (x, w) -> cancel[0] = true).show();
        Context app = a.getApplicationContext();
        new Thread(() -> {
            File f = null; String err = null;
            try {
                f = fetch(app, r, cancel, (n, total) -> UI.post(() -> {
                    bar.setProgress(total > 0 ? (int) (n * 1000 / total) : 0);
                    st.setText((n >> 20) + " MB" + (total > 0 ? " de " + (total >> 20) + " MB" : ""));
                }));
            } catch (Throwable e) { err = e instanceof IOException && "cancelled".equals(e.getMessage()) ? null : MaliUpdateLogic.friendly(e); Log.w(TAG, "download failed: " + e); }
            final File got = f; final String fail = err;
            UI.post(() -> {
                if (d.isShowing()) d.dismiss();
                if (cancel[0] || gone(a)) return;
                if (fail != null || got == null) { msg(a, "Actualización no instalada", fail != null ? fail : "La descarga no se completó."); return; }
                install(a, got);
            });
        }, "mali-update-download").start();
    }

    interface Progress { void at(long n, long total); }

    /** The sums, then the APK, into the app's cache; only an APK with the sums' SHA-256 is returned (a mismatch deletes it) */
    static File fetch(Context c, MaliUpdateLogic.Release r, boolean[] cancel, Progress p) throws IOException {
        String sums = httpText(r.sumsUrl, false, API_CONNECT_MS, API_READ_MS);
        String want = MaliUpdateLogic.sumFor(sums, r.apkName);
        if (want == null) throw new IllegalArgumentException("the release's " + MaliUpdateLogic.SUMS_NAME + " does not list " + r.apkName);
        File dir = dir(c);
        if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot make " + dir);
        cleanup(c);
        String name = "mali-" + r.tag.replaceAll("[^A-Za-z0-9._-]", "_");
        File part = new File(dir, name + ".part"), apk = new File(dir, name + ".apk");
        HttpsURLConnection conn = open(r.apkUrl, "application/octet-stream", DL_CONNECT_MS, DL_READ_MS);
        long n = 0, shown = 0;
        try (InputStream in = conn.getInputStream(); OutputStream out = new FileOutputStream(part)) {
            byte[] b = new byte[1 << 16]; int k;
            while ((k = in.read(b)) > 0) {
                if (cancel[0]) throw new IOException("cancelled");
                n += k;
                if (n > MaliUpdateLogic.MAX_APK || (r.apkSize > 0 && n > r.apkSize)) throw new IllegalArgumentException("the download is larger than the release says");
                out.write(b, 0, k);
                if (n - shown >= (256 << 10)) { shown = n; p.at(n, r.apkSize); }
            }
        } catch (IOException | RuntimeException e) { part.delete(); throw e; }
        finally { conn.disconnect(); }
        p.at(n, r.apkSize);
        if (r.apkSize > 0 && n != r.apkSize) { part.delete(); throw new IllegalArgumentException("the download is incomplete (" + n + " of " + r.apkSize + " bytes)"); }
        if (!MaliUpdateLogic.verified(part, want)) { part.delete(); throw new IllegalArgumentException("the APK's SHA-256 is not the one in " + MaliUpdateLogic.SUMS_NAME + ", so it is not installed"); }
        apk.delete();
        if (!part.renameTo(apk)) { part.delete(); throw new IOException("cannot rename the download"); }
        Log.i(TAG, r.apkName + ": " + n + " bytes, SHA-256 matches");
        return apk;
    }

    // ---- the install ----

    private static void install(Activity a, File apk) {
        if (!a.getPackageManager().canRequestPackageInstalls()) {
            pending = apk;
            new dev.peanuts.ui.Sheet(a).setTitle("Permitir instalaciones")
                    .setMessage("Para instalar la actualización, permite que esta app instale aplicaciones (\"Instalar apps desconocidas\") y vuelve.")
                    .setPositiveButton("Abrir ajustes", (d, w) -> a.startActivity(new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, Uri.parse("package:" + a.getPackageName()))))
                    .setNegativeButton("Cancelar", (d, w) -> { pending = null; apk.delete(); }).setCancelable(false).show();
            return;
        }
        pending = null;
        try {
            Uri u = MaliFileProvider.uri(a, apk);
            Intent i = new Intent(Intent.ACTION_VIEW).setDataAndType(u, "application/vnd.android.package-archive").addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_ACTIVITY_NEW_TASK);
            a.startActivity(i);
        } catch (RuntimeException e) { Log.w(TAG, "install failed: " + e); msg(a, "Actualización no instalada", "El instalador del sistema no se pudo abrir."); }
    }

    /** MainActivity.onResume: back from "Install unknown apps" with a verified download waiting */
    static void resume(Activity a) {
        File f = pending;
        if (f == null) return;
        if (!f.isFile()) { pending = null; return; }
        if (a.getPackageManager().canRequestPackageInstalls()) install(a, f);
        else { pending = null; f.delete(); }
    }

    // ---- the network ----

    private static File dir(Context c) { return new File(c.getCacheDir(), MaliFileProvider.DIR); }

    private static void cleanup(Context c) {
        File[] l = dir(c).listFiles();
        if (l != null) for (File f : l) if (!f.equals(pending)) f.delete();
    }

    private static boolean gone(Activity a) { return a.isFinishing() || a.isDestroyed(); }

    private static void msg(Activity a, String title, String text) { new dev.peanuts.ui.Sheet(a).setTitle(title).setMessage(text).setPositiveButton("OK", null).show(); }

    /** An https connection to an allowed host; redirects are followed by hand, each hop checked against the same list */
    private static HttpsURLConnection open(String url, String accept, int connectMs, int readMs) throws IOException {
        String cur = url;
        for (int hop = 0; hop <= MAX_HOPS; hop++) {
            boolean api = MaliUpdateLogic.allowedApi(cur);
            if (!api && !MaliUpdateLogic.allowedFile(cur)) throw new IllegalArgumentException("the link is not on GitHub");
            HttpsURLConnection c = (HttpsURLConnection) new URL(cur).openConnection();
            c.setInstanceFollowRedirects(false);
            c.setConnectTimeout(connectMs); c.setReadTimeout(readMs);
            c.setRequestProperty("Accept", accept);
            c.setRequestProperty("User-Agent", "MaliPeanutGPT/" + BuildConfig.VERSION_NAME);
            if (api) { c.setRequestProperty("X-GitHub-Api-Version", "2022-11-28"); c.setRequestProperty("Cache-Control", "no-cache"); }
            int code = c.getResponseCode();
            if (code >= 300 && code < 400) {
                String loc = c.getHeaderField("Location"); c.disconnect();
                if (loc == null) throw new IOException("HTTP " + code);
                cur = new URL(new URL(cur), loc).toString();
                continue;
            }
            if (code != HttpURLConnection.HTTP_OK) { c.disconnect(); throw new IOException("HTTP " + code); }
            return c;
        }
        throw new IOException("too many redirects");
    }

    private static String httpText(String url, boolean api, int connectMs, int readMs) throws IOException {
        HttpsURLConnection c = open(url, api ? "application/vnd.github+json" : "text/plain, application/octet-stream", connectMs, readMs);
        try (InputStream in = c.getInputStream()) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] b = new byte[8192]; int k;
            while ((k = in.read(b)) > 0) {
                out.write(b, 0, k);
                if (out.size() > MAX_TEXT) throw new IllegalArgumentException("GitHub's answer is too large");
            }
            return new String(out.toByteArray(), StandardCharsets.UTF_8);
        } finally { c.disconnect(); }
    }
}
