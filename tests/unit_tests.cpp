// Standalone unit tests for the Angels95 Patcher core (no framework, no GUI).
// Exit code 0 only when every check passed.

#include "core.hpp"
#include "json.hpp"
#include "platform.hpp"
#include "sha256.hpp"
#include "zip.hpp"

#include "miniz.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

using namespace patcher;
namespace fs = std::filesystem;

static int g_failures = 0;
static int g_checks = 0;

static void check(bool cond, const char* expr, const char* file, int line) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::printf("FAIL %s:%d: %s\n", file, line, expr);
    }
}

#define CHECK(cond) check((cond), #cond, __FILE__, __LINE__)

static std::string tmpPath(const std::string& name) {
    static std::string base;
    if (base.empty()) {
        std::error_code ec;
        fs::path p = fs::temp_directory_path(ec);
        if (ec) p = fs::path(".");
        p /= ("angels95_patcher_tests_" + std::to_string(processId()));
        base = pathUtf8(p);
        removeDirectoryRecursive(base);
        ensureDirectory(base);
    }
    return joinPath(base, name);
}

static void putFile(const std::string& path, const std::string& data) {
    CHECK(writeTextFile(path, data));
}

static std::string getFile(const std::string& path) {
    std::string out;
    if (!readTextFile(path, out)) return {};
    return out;
}

static bool makeZip(const std::string& zipPath, const std::vector<std::pair<std::string, std::string>>& entries) {
    std::error_code ec;
    fs::remove(fsPath(zipPath), ec);
    mz_zip_archive zip;
    std::memset(&zip, 0, sizeof(zip));
    if (!mz_zip_writer_init_file(&zip, zipPath.c_str(), 0)) return false;
    for (const auto& e : entries) {
        const void* data = e.second.empty() ? (const void*)"" : (const void*)e.second.data();
        if (!mz_zip_writer_add_mem(&zip, e.first.c_str(), data, e.second.size(),
                                   MZ_BEST_COMPRESSION)) {
            mz_zip_writer_end(&zip);
            return false;
        }
    }
    if (!mz_zip_writer_finalize_archive(&zip)) {
        mz_zip_writer_end(&zip);
        return false;
    }
    return mz_zip_writer_end(&zip) != 0;
}

static void testVersions() {
    CHECK(compareVersions("b160", "b159") > 0);
    CHECK(compareVersions("b100", "b99") > 0);
    CHECK(compareVersions("b160", "b160") == 0);
    CHECK(compareVersions("b159", "b160") < 0);
    CHECK(compareVersions("dev", "b1") < 0);
    CHECK(compareVersions("", "b1") < 0);
    CHECK(compareVersions("b1", "dev") > 0);
    CHECK(compareVersions("dev", "dev") == 0);
    CHECK(compareVersions("1.2.10", "1.2.9") > 0);
    CHECK(isUpdateAvailable("b159", "b160"));
    CHECK(!isUpdateAvailable("b160", "b160"));
    CHECK(!isUpdateAvailable("b161", "b160"));
    CHECK(isUpdateAvailable("", "b160"));
    CHECK(isUpdateAvailable("dev", "b160"));
    CHECK(!isUpdateAvailable("b160", ""));
}

static void testSha256() {
    CHECK(sha256Hex("", 0) ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256Hex("abc", 3) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const std::string hello = "hello world";
    std::string path = tmpPath("sha_test.bin");
    putFile(path, hello);
    CHECK(sha256File(path) ==
          "b94d27b9934d3e08a52e52d7da7dabfac484efe37a5380ee9088f7ace2efcde9");
    // Streaming > one block.
    Sha256 h;
    std::string big(1000, 'x');
    h.update(big.substr(0, 300).data(), 300);
    h.update(big.substr(300).data(), big.size() - 300);
    CHECK(h.hexDigest() == sha256Hex(big.data(), big.size()));
}

static void testJson() {
    JsonValue v;
    std::string err;
    CHECK(parseJson(R"({"a": 1, "b": "x\n\u00e9\ud83d\ude00", "c": [true, false, null], "d": {"e": -2.5e2}})",
                    v, err));
    CHECK(v.isObject());
    CHECK(v.getNumber("a") == 1.0);
    CHECK(v.getString("b") == std::string("x\n\xc3\xa9\xf0\x9f\x98\x80"));
    const JsonValue* c = v.get("c");
    CHECK(c && c->isArray() && c->array.size() == 3);
    CHECK(c && c->array[0].isBool() && c->array[0].boolean);
    CHECK(c && c->array[1].isBool() && !c->array[1].boolean);
    CHECK(c && c->array[2].isNull());
    const JsonValue* d = v.get("d");
    CHECK(d && d->getNumber("e") == -250.0);

    CHECK(!parseJson("{", v, err));
    CHECK(!parseJson("{\"a\": }", v, err));
    CHECK(!parseJson("[1,2,]", v, err));
    CHECK(!parseJson("{\"a\":1} trailing", v, err));
    CHECK(!parseJson("", v, err));
    CHECK(jsonString("a\"b\n") == "\"a\\\"b\\n\"");
}

static void testManifestAndAssets() {
    const std::string manifest = R"({
      "version": "b200",
      "name": "Angels95 b200",
      "published": "2026-12-21",
      "notes": "## Changes\n- **big** thing",
      "page_url": "/releases/b200",
      "news": [
        {"title": "Hello", "url": "/forum/hello", "date": "2026-12-20", "author": "oz", "tag": "game", "replies": 3},
        {"title": "Second", "url": "https://example.com/x"}
      ],
      "assets": {
        "windows-x86_64": {"url": "/files/System-b200.zip", "sha256": "SHA256:ABCDEF", "size": 12345},
        "linux-x86_64": {"url": "https://cdn.example.com/System-b200-linux-x86_64.tar.gz", "sha256": "ff", "size": "99"}
      }
    })";
    ReleaseInfo rel;
    std::vector<NewsItem> news;
    std::string err;
    CHECK(parseManifestJson(manifest, "https://angels95.tribewarez.com", rel, news, err));
    CHECK(rel.version == "b200");
    CHECK(rel.name == "Angels95 b200");
    CHECK(rel.publishedAt == "2026-12-21");
    CHECK(rel.notes.find("big") != std::string::npos);
    CHECK(rel.pageUrl == "https://angels95.tribewarez.com/releases/b200");
    CHECK(rel.assets.size() == 2);
    const ReleaseAsset* win = pickAsset(rel, "windows-x86_64");
    const ReleaseAsset* lin = pickAsset(rel, "linux-x86_64");
    CHECK(win != nullptr);
    CHECK(lin != nullptr);
    if (win) {
        CHECK(win->name == "System-b200.zip");
        CHECK(win->url == "https://angels95.tribewarez.com/files/System-b200.zip");
        CHECK(win->sha256 == "abcdef");
        CHECK(win->size == 12345);
    }
    if (lin) {
        CHECK(lin->name == "System-b200-linux-x86_64.tar.gz");
        CHECK(lin->url == "https://cdn.example.com/System-b200-linux-x86_64.tar.gz");
        CHECK(lin->size == 99);
    }
    CHECK(news.size() == 2);
    if (news.size() == 2) {
        CHECK(news[0].title == "Hello");
        CHECK(news[0].url == "https://angels95.tribewarez.com/forum/hello");
        CHECK(news[0].replies == 3);
        CHECK(news[1].url == "https://example.com/x");
    }
    CHECK(!parseManifestJson("{\"notes\":\"no version\"}", "https://x", rel, news, err));
}

static void testGithubParse() {
    const std::string json = R"([
      {"tag_name": "b300", "name": "Build b300", "draft": true, "assets": []},
      {"tag_name": "b301", "name": "Build b301", "prerelease": true, "assets": []},
      {
        "tag_name": "b302",
        "name": "Angels95 Build b302",
        "published_at": "2026-12-08T16:56:00Z",
        "body": "## Notes\n- **fix**",
        "html_url": "https://github.com/TribeWarez/Angels-95/releases/tag/b302",
        "assets": [
          {"name": "System-b302.zip", "size": 42, "browser_download_url": "https://example.com/System-b302.zip", "digest": "sha256:AABB"},
          {"name": "System-b302-linux-x86_64.tar.gz", "size": 43, "browser_download_url": "https://example.com/System-b302-linux-x86_64.tar.gz"}
        ]
      }
    ])";
    std::vector<ReleaseInfo> rels;
    std::string err;
    CHECK(parseGithubReleasesJson(json, rels, err));
    CHECK(rels.size() == 1);
    if (rels.size() == 1) {
        CHECK(rels[0].version == "b302");
        CHECK(rels[0].notes.find("fix") != std::string::npos);
        const ReleaseAsset* win = pickAsset(rels[0], "windows-x86_64");
        const ReleaseAsset* lin = pickAsset(rels[0], "linux-x86_64");
        CHECK(win && win->sha256 == "aabb" && win->size == 42);
        CHECK(lin && lin->size == 43 && lin->sha256.empty());
    }
    std::string apiErr;
    CHECK(!parseGithubReleasesJson("{\"message\":\"API rate limit exceeded\"}", rels, apiErr));
    CHECK(apiErr.find("GitHub API") != std::string::npos);
    CHECK(!parseGithubReleasesJson("[]", rels, apiErr));
    CHECK(parseGithubReleasesJson("[{\"tag_name\":\"b1\",\"assets\":[]}]", rels, apiErr));
    CHECK(rels.size() == 1);
    CHECK(pickAsset(rels[0], "windows-x86_64") == nullptr);
}

static void testForumParse() {
    const std::string json = R"({"threads": [
      {"id": 7, "slug": "welcome", "tag": "new", "sticky": true, "title": "Welcome", "author": "oz", "createdAt": "2026-09-27 23:01", "replyCount": 1},
      {"id": 8, "slug": "map", "tag": "map", "sticky": false, "title": "My map", "author": "p", "createdAt": "2026-10-01", "replyCount": 0}
    ]})";
    std::vector<NewsItem> news;
    std::string err;
    CHECK(parseForumThreadsJson(json, "https://angels95.tribewarez.com/", news, err));
    CHECK(news.size() == 2);
    if (news.size() == 2) {
        CHECK(news[0].url == "https://angels95.tribewarez.com/forum/welcome");
        CHECK(news[0].sticky);
        CHECK(news[0].replies == 1);
        CHECK(news[1].title == "My map");
    }
    CHECK(!parseForumThreadsJson("{}", "https://x", news, err));
}

static void testArchivePaths() {
    std::string out;
    CHECK(normalizeArchivePath("System/Data/a.ozpak", out) && out == "System/Data/a.ozpak");
    CHECK(normalizeArchivePath("System\\Data\\b.oztex", out) && out == "System/Data/b.oztex");
    CHECK(normalizeArchivePath("./System/x", out) && out == "System/x");
    CHECK(!normalizeArchivePath("../evil.txt", out));
    CHECK(!normalizeArchivePath("System/../../evil.txt", out));
    CHECK(!normalizeArchivePath("/etc/passwd", out));
    CHECK(!normalizeArchivePath("C:/Windows/evil", out));
    CHECK(!normalizeArchivePath("", out));
}

static void testZipExtract() {
    const std::string stage = tmpPath("zip_stage");
    removeDirectoryRecursive(stage);
    const std::string zipPath = tmpPath("good.zip");
    CHECK(makeZip(zipPath, {
        {"System/Data/world_test.ozone", "worlddata"},
        {"System/Angels95.ini", "template-ini"},
        {"System/Sub/empty.txt", ""}
    }));
    std::string err;
    CHECK(extractZip(zipPath, stage, nullptr, nullptr, err));
    CHECK(getFile(joinPath(stage, "System/Data/world_test.ozone")) == "worlddata");
    CHECK(getFile(joinPath(stage, "System/Angels95.ini")) == "template-ini");
    CHECK(getFile(joinPath(stage, "System/Sub/empty.txt")).empty());
    CHECK(pathExists(joinPath(stage, "System/Sub/empty.txt")));

    // Path traversal must be rejected before writing anything.
    const std::string badStage = tmpPath("zip_bad_stage");
    const std::string badZip = tmpPath("bad.zip");
    removeFile(joinPath(tmpPath(""), "evil.txt"));
    CHECK(makeZip(badZip, {
        {"System/ok.txt", "ok"},
        {"../evil.txt", "evil"}
    }));
    std::string badErr;
    CHECK(!extractZip(badZip, badStage, nullptr, nullptr, badErr));
    CHECK(badErr.find("unsafe") != std::string::npos);
    CHECK(!pathExists(tmpPath("evil.txt")));

    const std::string bad2 = tmpPath("bad2.zip");
    CHECK(makeZip(bad2, {{"System/../../evil2.txt", "evil"}}));
    CHECK(!extractZip(bad2, badStage, nullptr, nullptr, badErr));

    // Not a zip at all.
    const std::string notZip = tmpPath("not.zip");
    putFile(notZip, "this is not a zip archive");
    CHECK(!extractZip(notZip, badStage, nullptr, nullptr, badErr));
}

static void makeStage(const std::string& stage, const std::string& exeText, const std::string& newPkg,
                      const std::string& iniText, const std::string& patcherText) {
    removeDirectoryRecursive(stage);
    putFile(joinPath(stage, "System/Angels95.exe"), exeText);
    putFile(joinPath(stage, "System/Data/" + newPkg), "new-package");
    putFile(joinPath(stage, "System/Angels95.ini"), iniText);
    putFile(joinPath(stage, "System/OzServer.ini"), "template-server-ini");
    putFile(joinPath(stage, "System/BUILD_VERSION"), "from-archive");
    if (!patcherText.empty()) putFile(joinPath(stage, "System/Angels95Patcher.exe"), patcherText);
}

static void testApplyPreservePrune() {
    const std::string root = tmpPath("apply_root");
    removeDirectoryRecursive(root);
    putFile(joinPath(root, "System/Angels95.ini"), "user-settings");
    putFile(joinPath(root, "System/OzServer.ini"), "user-server-settings");
    putFile(joinPath(root, "System/Angels95.exe"), "old-exe");
    putFile(joinPath(root, "System/Data/old.ozpak"), "old-package");
    putFile(joinPath(root, "System/Data/Textures/old.oztex"), "old-tex");
    putFile(joinPath(root, "System/Data/imported_custom.ozpak"), "user-import");
    putFile(joinPath(root, "System/BUILD_VERSION"), "b100");
    putFile(joinPath(root, "GameData/Saves/slot1.sav"), "save-data");

    const std::string stage = tmpPath("apply_stage");
    makeStage(stage, "new-exe", "new.ozpak", "template-ini", "new-patcher");

    std::string err;
    CHECK(applyExtractedUpdate(root, stage, "b200", tmpPath("not_running.exe"), nullptr, nullptr, err));
    CHECK(getFile(joinPath(root, "System/Angels95.ini")) == "user-settings");
    CHECK(getFile(joinPath(root, "System/OzServer.ini")) == "user-server-settings");
    CHECK(getFile(joinPath(root, "System/Angels95.exe")) == "new-exe");
    CHECK(getFile(joinPath(root, "System/Data/new.ozpak")) == "new-package");
    CHECK(!pathExists(joinPath(root, "System/Data/old.ozpak")));
    CHECK(!pathExists(joinPath(root, "System/Data/Textures/old.oztex")));
    CHECK(getFile(joinPath(root, "System/Data/imported_custom.ozpak")) == "user-import");
    CHECK(getFile(joinPath(root, "System/BUILD_VERSION")) == "b200\n");
    CHECK(getFile(joinPath(root, "GameData/Saves/slot1.sav")) == "save-data");
    CHECK(directoryExists(joinPath(root, "GameData/Saves")));
    CHECK(getFile(joinPath(root, "System/Angels95Patcher.exe")) == "new-patcher");
    CHECK(readInstalledVersion(root) == "b200");

    // Fresh install: templates are installed, marker written, saves dir created.
    const std::string fresh = tmpPath("fresh_root");
    removeDirectoryRecursive(fresh);
    const std::string stage2 = tmpPath("fresh_stage");
    makeStage(stage2, "fresh-exe", "fresh.ozpak", "fresh-template-ini", "");
    CHECK(applyExtractedUpdate(fresh, stage2, "b201", "", nullptr, nullptr, err));
    CHECK(getFile(joinPath(fresh, "System/Angels95.exe")) == "fresh-exe");
    CHECK(getFile(joinPath(fresh, "System/Angels95.ini")) == "fresh-template-ini");
    CHECK(getFile(joinPath(fresh, "System/BUILD_VERSION")) == "b201\n");
    CHECK(getFile(joinPath(fresh, "System/Data/fresh.ozpak")) == "new-package");
    CHECK(directoryExists(joinPath(fresh, "GameData/Saves")));
}

static void testSelfUpdateAndRollback() {
    // Self-update: the patcher path inside the install is replaced, old image
    // is kept as ".old" for cleanup on next launch.
    const std::string root = tmpPath("self_root");
    removeDirectoryRecursive(root);
    const std::string selfExe = joinPath(root, "System/Angels95Patcher.exe");
    putFile(selfExe, "old-patcher");
    const std::string stage = tmpPath("self_stage");
    makeStage(stage, "exe", "x.ozpak", "ini", "new-patcher");
    std::string err;
    CHECK(applyExtractedUpdate(root, stage, "b300", selfExe, nullptr, nullptr, err));
    CHECK(getFile(selfExe) == "new-patcher");
    CHECK(getFile(selfExe + ".old") == "old-patcher");

    // Failure rollback: stage a file over an existing directory so the second
    // write fails after the first file was already replaced.
    const std::string rollRoot = tmpPath("roll_root");
    removeDirectoryRecursive(rollRoot);
    putFile(joinPath(rollRoot, "System/Angels95.exe"), "old-exe");
    putFile(joinPath(rollRoot, "System/BUILD_VERSION"), "b10");
    ensureDirectory(joinPath(rollRoot, "System/Data/blocker"));
    putFile(joinPath(rollRoot, "System/Data/blocker/child.txt"), "child");
    const std::string rollStage = tmpPath("roll_stage");
    removeDirectoryRecursive(rollStage);
    putFile(joinPath(rollStage, "System/Angels95.exe"), "new-exe");
    putFile(joinPath(rollStage, "System/Data/blocker"), "cannot replace a directory");
    // A valid System/Data directory must exist for the stage layout check.
    ensureDirectory(joinPath(rollStage, "System/Data"));
    // ensureDirectory made rollStage/System/Data/blocker a directory in stage too?
    // putFile(".../Data/blocker") created it as a file, so the layout check passes.
    bool ok = applyExtractedUpdate(rollRoot, rollStage, "b11", "", nullptr, nullptr, err);
    CHECK(!ok);
    CHECK(getFile(joinPath(rollRoot, "System/Angels95.exe")) == "old-exe");
    CHECK(getFile(joinPath(rollRoot, "System/BUILD_VERSION")) == "b10");
    CHECK(getFile(joinPath(rollRoot, "System/Data/blocker/child.txt")) == "child");
}

int main() {
    testVersions();
    testSha256();
    testJson();
    testManifestAndAssets();
    testGithubParse();
    testForumParse();
    testArchivePaths();
    testZipExtract();
    testApplyPreservePrune();
    testSelfUpdateAndRollback();

    // Remove the per-run temp root (tmpPath("") returns the root itself).
    removeDirectoryRecursive(tmpPath(""));

    if (g_failures == 0) {
        std::printf("PASS patcher_tests (%d checks)\n", g_checks);
        return 0;
    }
    std::printf("FAIL patcher_tests: %d of %d checks failed\n", g_failures, g_checks);
    return 1;
}
