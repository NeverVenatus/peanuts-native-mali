package dev.nxnative.android;
// [MALI-EXT] MaliUpdateLogic on the JVM: version compare, URL allowlist, release JSON, SHA256SUMS, the SHA-256 gate. Prints "ok" or fails with an exception.

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

public final class MaliUpdateJvmTest {
    static void check(boolean c, String what) { if (!c) throw new AssertionError(what); }

    static String release(String tag, String apkUrl, String sumsUrl, boolean draft) {
        return "{\"tag_name\":\"" + tag + "\",\"draft\":" + draft + ",\"body\":\"Notes\\nline\",\"assets\":["
                + "{\"name\":\"app-mali.apk\",\"size\":1234,\"browser_download_url\":\"" + apkUrl + "\"},"
                + "{\"name\":\"SHA256SUMS.txt\",\"size\":100,\"browser_download_url\":\"" + sumsUrl + "\"}]}";
    }

    static void expectBad(String json, String repo, String why) {
        try { MaliUpdateLogic.parseRelease(json, repo); throw new AssertionError("accepted: " + why); }
        catch (IllegalArgumentException e) { check(e.getMessage() != null && !e.getMessage().isEmpty(), "message for " + why); }
    }

    public static void main(String[] args) throws Exception {
        // semantic compare of <upstream>-mali.<rev>
        check(MaliUpdateLogic.isNewer("0.2.1-mali.1", "v0.2.1-mali.2"), "rev bump");
        check(MaliUpdateLogic.isNewer("0.2.1-mali.9", "0.2.2-mali.1"), "patch beats rev");
        check(MaliUpdateLogic.isNewer("0.2.9-mali.1", "0.10.0-mali.1"), "numeric, not textual");
        check(!MaliUpdateLogic.isNewer("0.2.1-mali.2", "0.2.1-mali.2"), "same");
        check(!MaliUpdateLogic.isNewer("0.2.1-mali.2", "0.2.1-mali.1"), "older");
        check(!MaliUpdateLogic.isNewer("0.2.1-mali.1", "v0.2.2-1"), "an upstream tag is not offered");
        check(!MaliUpdateLogic.isNewer("0.2.1-mali.1", null) && !MaliUpdateLogic.isNewer("junk", "0.2.1-mali.2"), "garbage");
        check(MaliUpdateLogic.version("0.2.1-mali.1-evil") == null, "trailing text");

        // URLs: https on GitHub's hosts only
        check(MaliUpdateLogic.allowedFile("https://github.com/o/r/releases/download/v1/a.apk"), "github.com");
        check(MaliUpdateLogic.allowedFile("https://objects.githubusercontent.com/x"), "objects");
        check(MaliUpdateLogic.allowedFile("https://release-assets.githubusercontent.com/x"), "release-assets");
        check(!MaliUpdateLogic.allowedFile("http://github.com/o/r/a.apk"), "http");
        check(!MaliUpdateLogic.allowedFile("https://github.com.evil.example/a.apk"), "lookalike suffix");
        check(!MaliUpdateLogic.allowedFile("https://evil.example/github.com/a.apk"), "path");
        check(!MaliUpdateLogic.allowedFile("https://user@github.com/a.apk"), "userinfo");
        check(!MaliUpdateLogic.allowedFile("https://github.com:8443/a.apk"), "port");
        check(!MaliUpdateLogic.allowedFile("ftp://github.com/a.apk") && !MaliUpdateLogic.allowedFile(null) && !MaliUpdateLogic.allowedFile("file:///sdcard/a.apk"), "scheme");
        check(MaliUpdateLogic.allowedApi("https://api.github.com/repos/o/r/releases/latest") && !MaliUpdateLogic.allowedApi("https://github.com/x"), "api host");
        check(MaliUpdateLogic.latestUrl("o/r").equals("https://api.github.com/repos/o/r/releases/latest"), "latest url");
        check(MaliUpdateLogic.repo("o/r") != null && MaliUpdateLogic.repo("") == null && MaliUpdateLogic.repo("o/r/../x") == null && MaliUpdateLogic.repo(null) == null, "repo");

        // the release JSON
        String ok = "https://github.com/o/r/releases/download/v0.2.1-mali.2/";
        MaliUpdateLogic.Release r = MaliUpdateLogic.parseRelease(release("v0.2.1-mali.2", ok + "app-mali.apk", ok + "SHA256SUMS.txt", false), "o/r");
        check(r.tag.equals("v0.2.1-mali.2") && r.apkName.equals("app-mali.apk") && r.apkSize == 1234 && r.notes.startsWith("Notes\n"), "release fields");
        check(r.apkUrl.equals(ok + "app-mali.apk") && r.sumsUrl.equals(ok + "SHA256SUMS.txt"), "release urls");
        expectBad(release("v0.2.1-mali.2", "https://evil.example/a.apk", ok + "SHA256SUMS.txt", false), "o/r", "apk off GitHub");
        expectBad(release("v0.2.1-mali.2", "https://github.com/other/repo/releases/download/v1/a.apk", ok + "SHA256SUMS.txt", false), "o/r", "apk of another repo");
        expectBad(release("v0.2.1-mali.2", ok + "app-mali.apk", "http://github.com/o/r/releases/download/x/SHA256SUMS.txt", false), "o/r", "sums over http");
        expectBad(release("v0.2.2-1", ok + "app-mali.apk", ok + "SHA256SUMS.txt", false), "o/r", "upstream tag");
        expectBad(release("v0.2.1-mali.2", ok + "app-mali.apk", ok + "SHA256SUMS.txt", true), "o/r", "draft");
        expectBad("{\"tag_name\":\"v0.2.1-mali.2\",\"assets\":[]}", "o/r", "no assets");
        expectBad("not json {{{", "o/r", "invalid JSON");
        expectBad("[1,2]", "o/r", "not an object");
        expectBad("", "o/r", "empty");
        expectBad(release("v0.2.1-mali.2", ok + "app-mali.apk", ok + "SHA256SUMS.txt", false), "", "no repository");
        String friendly = MaliUpdateLogic.friendly(new java.net.UnknownHostException("api.github.com"));
        check(friendly.equals("No network connection.") && !friendly.contains("Exception"), "friendly offline");
        check(MaliUpdateLogic.friendly(new java.io.IOException("HTTP 403")).contains("rate limit"), "friendly 403");

        // SHA256SUMS.txt and the gate before the installer
        File f = File.createTempFile("mali-update", ".apk");
        try {
            Files.write(f.toPath(), "apk bytes".getBytes(StandardCharsets.UTF_8));
            String h = MaliUpdateLogic.sha256(f);
            check(h.matches("[0-9a-f]{64}"), "sha shape");
            String sums = "# note\r\n" + h.toUpperCase() + "  app-mali.apk\r\n" + "0".repeat(64) + " *other.apk\n";
            check(h.equals(MaliUpdateLogic.sumFor(sums, "app-mali.apk")), "sums lookup, upper case hex");
            check(("0".repeat(64)).equals(MaliUpdateLogic.sumFor(sums, "other.apk")), "binary-mode star");
            check(MaliUpdateLogic.sumFor(sums, "missing.apk") == null && MaliUpdateLogic.sumFor(null, "a") == null, "not listed");
            check(MaliUpdateLogic.verified(f, h), "matching hash verifies");
            check(!MaliUpdateLogic.verified(f, "0".repeat(64)), "wrong hash is rejected");
            check(!MaliUpdateLogic.verified(f, null) && !MaliUpdateLogic.verified(f, h.toUpperCase()) && !MaliUpdateLogic.verified(f, "abc"), "malformed expected hash");
            Files.write(f.toPath(), "tampered".getBytes(StandardCharsets.UTF_8));
            check(!MaliUpdateLogic.verified(f, h), "tampered file is rejected");
        } finally { f.delete(); }

        // the daily cooldown
        long day = MaliUpdateLogic.COOLDOWN_MS;
        check(MaliUpdateLogic.due(0, 1000) && MaliUpdateLogic.due(5000, 1000) && MaliUpdateLogic.due(1000, 1000 + day) && !MaliUpdateLogic.due(1000, 1000 + day - 1), "cooldown");
        System.out.println("ok");
    }
}
