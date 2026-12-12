package dev.nxnative.android;
// [MALI-EXT] The fork's updater, the part that is plain Java (no Android), so its rules run on the JVM tests as on the phone (dm/tools/tests/test_mali_update.py):
//  - the fork's version, <upstream>-mali.<rev> (0.2.1-mali.1), and which of two is newer
//  - which URLs a download may come from: https on github.com or the hosts GitHub serves a release's files from, nothing else
//  - a GitHub release's JSON (releases/latest) read into the APK and the SHA256SUMS.txt it carries
//  - the SHA-256 the APK must have before the installer is called

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.URI;
import java.net.URISyntaxException;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

final class MaliUpdateLogic {
    private MaliUpdateLogic() {}

    /** The hosts a release's files come from: github.com (the asset's link), which answers with a redirect to GitHub's release storage. release-assets is where GitHub's
     *  storage moved from objects (2025); both are GitHub's own, and the SHA-256 of the sums file is checked on top whichever served the bytes */
    static final List<String> FILE_HOSTS = Arrays.asList("github.com", "objects.githubusercontent.com", "release-assets.githubusercontent.com");
    static final String API_HOST = "api.github.com";
    static final String SUMS_NAME = "SHA256SUMS.txt";
    static final long COOLDOWN_MS = 24L * 60 * 60 * 1000;
    static final long MAX_APK = 1L << 30;

    private static final Pattern VERSION = Pattern.compile("^v?(\\d{1,4})\\.(\\d{1,4})\\.(\\d{1,4})-mali\\.(\\d{1,3})$");
    private static final Pattern REPO = Pattern.compile("^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$");
    private static final Pattern SUM_LINE = Pattern.compile("^([0-9a-fA-F]{64})[ \\t]+\\*?(.+?)\\s*$");

    /** {major, minor, patch, mali revision} of "0.2.1-mali.1" (a leading v is fine, as a tag has it), null for anything else */
    static int[] version(String s) {
        if (s == null) return null;
        Matcher m = VERSION.matcher(s.trim());
        if (!m.matches()) return null;
        return new int[] {Integer.parseInt(m.group(1)), Integer.parseInt(m.group(2)), Integer.parseInt(m.group(3)), Integer.parseInt(m.group(4))};
    }

    static int compare(int[] a, int[] b) {
        for (int i = 0; i < 4; i++) if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
        return 0;
    }

    /** Whether the release's tag is a newer fork version than the installed one: false when either is not a fork version (a plain upstream tag is never offered) */
    static boolean isNewer(String installed, String tag) {
        int[] a = version(installed), b = version(tag);
        return a != null && b != null && compare(b, a) > 0;
    }

    /** "owner/name" as GitHub names a repository; null when it is not */
    static String repo(String s) { return s != null && REPO.matcher(s.trim()).matches() ? s.trim() : null; }

    /** An https URL on one of the hosts of the list, with no user information and the default port */
    static boolean allowedUrl(String url, List<String> hosts) {
        if (url == null || url.length() > 2048) return false;
        try {
            URI u = new URI(url);
            if (!"https".equals(u.getScheme()) || u.getUserInfo() != null || (u.getPort() != -1 && u.getPort() != 443) || u.getHost() == null) return false;
            return hosts.contains(u.getHost().toLowerCase(Locale.ROOT));
        } catch (URISyntaxException e) { return false; }
    }
    static boolean allowedFile(String url) { return allowedUrl(url, FILE_HOSTS); }
    static boolean allowedApi(String url) { return allowedUrl(url, Arrays.asList(API_HOST)); }

    /** The releases/latest URL of a repository */
    static String latestUrl(String repo) {
        String r = repo(repo);
        if (r == null) throw new IllegalArgumentException("not a repository: " + repo);
        return "https://" + API_HOST + "/repos/" + r + "/releases/latest";
    }

    /** What an update needs of a release */
    static final class Release {
        final String tag, notes, apkName, apkUrl, sumsUrl; final long apkSize;
        Release(String tag, String notes, String apkName, String apkUrl, long apkSize, String sumsUrl) {
            this.tag = tag; this.notes = notes; this.apkName = apkName; this.apkUrl = apkUrl; this.apkSize = apkSize; this.sumsUrl = sumsUrl;
        }
    }

    /** The release in GitHub's answer; throws IllegalArgumentException (with words a player can read) when it is not JSON, has no fork tag, or lacks the APK or its sums */
    static Release parseRelease(String json, String repo) {
        String r = repo(repo);
        if (r == null) throw new IllegalArgumentException("the update repository is not set");
        Object root;
        try { root = Json.parse(json); } catch (IllegalArgumentException e) { throw new IllegalArgumentException("GitHub's answer is not readable"); }
        if (!(root instanceof Map)) throw new IllegalArgumentException("GitHub's answer is not a release");
        Map<?, ?> m = (Map<?, ?>) root;
        String tag = Json.str(m, "tag_name");
        if (version(tag) == null) throw new IllegalArgumentException("the latest release is not a Mali build (" + tag + ")");
        if (Json.bool(m, "draft")) throw new IllegalArgumentException("the latest release is a draft");
        Object assets = m.get("assets");
        if (!(assets instanceof List)) throw new IllegalArgumentException("the release has no files");
        String prefix = "https://github.com/" + r + "/releases/download/";
        String apkName = null, apkUrl = null, sumsUrl = null; long size = 0;
        for (Object o : (List<?>) assets) {
            if (!(o instanceof Map)) continue;
            Map<?, ?> a = (Map<?, ?>) o;
            String name = Json.str(a, "name"), url = Json.str(a, "browser_download_url");
            if (name == null || url == null || !url.startsWith(prefix) || !allowedFile(url) || name.indexOf('/') >= 0 || name.indexOf('\\') >= 0) continue;
            if (name.equals(SUMS_NAME)) sumsUrl = url;
            else if (name.toLowerCase(Locale.ROOT).endsWith(".apk") && apkUrl == null) { apkName = name; apkUrl = url; size = Json.num(a, "size"); }
        }
        if (apkUrl == null) throw new IllegalArgumentException("the release has no APK on " + "github.com/" + r);
        if (sumsUrl == null) throw new IllegalArgumentException("the release has no " + SUMS_NAME);
        if (size > MAX_APK) throw new IllegalArgumentException("the APK is larger than 1 GB");
        String notes = Json.str(m, "body");
        return new Release(tag.trim(), notes == null ? "" : notes, apkName, apkUrl, size, sumsUrl);
    }

    /** The SHA-256 (lower case hex) that a SHA256SUMS.txt gives a file name ("<hex>  <name>" or "<hex> *<name>" lines); null when the file is not in it */
    static String sumFor(String sums, String file) {
        if (sums == null || file == null) return null;
        for (String line : sums.split("\r?\n")) {
            Matcher m = SUM_LINE.matcher(line);
            if (m.matches() && m.group(2).equals(file)) return m.group(1).toLowerCase(Locale.ROOT);
        }
        return null;
    }

    static String sha256(File f) throws IOException {
        MessageDigest md;
        try { md = MessageDigest.getInstance("SHA-256"); } catch (NoSuchAlgorithmException e) { throw new IOException("no SHA-256"); }
        try (InputStream in = new FileInputStream(f)) {
            byte[] b = new byte[1 << 16]; int k;
            while ((k = in.read(b)) > 0) md.update(b, 0, k);
        }
        StringBuilder h = new StringBuilder();
        for (byte x : md.digest()) h.append(String.format(Locale.ROOT, "%02x", x));
        return h.toString();
    }

    /** Whether the file has exactly the SHA-256 the release's sums give it: the one check between a download and the installer */
    static boolean verified(File apk, String expectedHex) throws IOException {
        return expectedHex != null && expectedHex.matches("[0-9a-f]{64}") && sha256(apk).equals(expectedHex);
    }

    /** Whether it is time to ask again: never asked, or a day since (a clock set back counts as time too) */
    static boolean due(long lastCheckMs, long nowMs) { return lastCheckMs <= 0 || lastCheckMs > nowMs || nowMs - lastCheckMs >= COOLDOWN_MS; }

    /** A short line for what went wrong, with no class names or traces */
    static String friendly(Throwable e) {
        if (e instanceof java.net.UnknownHostException || e instanceof java.net.ConnectException || e instanceof java.net.NoRouteToHostException) return "No network connection.";
        if (e instanceof java.net.SocketTimeoutException) return "GitHub did not answer in time.";
        if (e instanceof IllegalArgumentException && e.getMessage() != null) return e.getMessage() + ".";
        String m = e.getMessage();
        if (m != null && m.startsWith("HTTP 403")) return "GitHub refused the request for now (rate limit). Try again later.";
        if (m != null && m.startsWith("HTTP 404")) return "The update repository or its release was not found.";
        if (m != null && m.startsWith("HTTP ")) return "GitHub answered " + m + ".";
        return "The update could not be checked.";
    }
}
