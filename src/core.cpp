#include "core.hpp"

#include "json.hpp"
#include "sha256.hpp"
#include "zip.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <set>
#include <system_error>
#include <utility>

namespace patcher {

namespace fs = std::filesystem;

namespace {

bool endsWithNoCase(const std::string& s, const std::string& suffix) {
    if (s.size() < suffix.size()) return false;
    return lowerAscii(s.substr(s.size() - suffix.size())) == lowerAscii(suffix);
}

std::string normalizeSha256(std::string s) {
    s = lowerAscii(trim(s));
    if (s.rfind("sha256:", 0) == 0) s = s.substr(7);
    return s;
}

std::string urlOrigin(const std::string& url) {
    size_t schemeEnd = url.find("://");
    if (schemeEnd == std::string::npos) {
        size_t slash = url.find('/');
        return slash == std::string::npos ? url : url.substr(0, slash);
    }
    size_t hostStart = schemeEnd + 3;
    size_t slash = url.find('/', hostStart);
    if (slash == std::string::npos) return url;
    return url.substr(0, slash);
}

std::string resolveUrl(const std::string& originBase, const std::string& ref) {
    std::string r = trim(ref);
    if (r.empty()) return {};
    if (r.rfind("http://", 0) == 0 || r.rfind("https://", 0) == 0) return r;
    std::string base = originBase;
    while (!base.empty() && base.back() == '/') base.pop_back();
    if (r.rfind("//", 0) == 0) {
        size_t sep = base.find("://");
        std::string scheme = sep == std::string::npos ? "https" : base.substr(0, sep);
        return scheme + ":" + r;
    }
    if (r[0] == '/') return base + r;
    return base + "/" + r;
}

std::string urlFileName(const std::string& url) {
    std::string s = url;
    size_t q = s.find_first_of("?#");
    if (q != std::string::npos) s = s.substr(0, q);
    while (!s.empty() && s.back() == '/') s.pop_back();
    size_t slash = s.rfind('/');
    std::string name = slash == std::string::npos ? s : s.substr(slash + 1);
    return name.empty() ? "download.bin" : name;
}

uint64_t jsonSizeValue(const JsonValue* v) {
    if (!v) return 0;
    if (v->isNumber()) {
        if (v->number <= 0 || v->number > 1.8e19) return 0;
        return (uint64_t)v->number;
    }
    if (v->isString()) {
        std::string s = trim(v->string);
        if (s.empty()) return 0;
        char* end = nullptr;
        unsigned long long n = std::strtoull(s.c_str(), &end, 10);
        if (!end || *end != '\0') return 0;
        return (uint64_t)n;
    }
    return 0;
}

std::string jsonFirstString(const JsonValue& obj, std::initializer_list<const char*> keys) {
    for (const char* k : keys) {
        std::string s = obj.getString(k);
        if (!s.empty()) return s;
    }
    return {};
}

bool parseAssetObject(const JsonValue& v, const std::string& originBase, ReleaseAsset& out) {
    std::string url;
    if (v.isString()) {
        url = v.string;
    } else if (v.isObject()) {
        url = v.getString("url");
        if (url.empty()) url = v.getString("browser_download_url");
        if (url.empty()) return false;
        out.name = v.getString("name");
        std::string sha = v.getString("sha256");
        if (sha.empty()) sha = v.getString("digest");
        out.sha256 = normalizeSha256(sha);
        out.size = jsonSizeValue(v.get("size"));
    } else {
        return false;
    }
    out.url = resolveUrl(originBase, url);
    if (out.name.empty()) out.name = urlFileName(out.url);
    return !out.url.empty();
}

bool parseBuildDigits(const std::string& s, long long& out) {
    if (s.size() < 2 || s[0] != 'b') return false;
    long long v = 0;
    for (size_t i = 1; i < s.size(); ++i) {
        if (!std::isdigit((unsigned char)s[i])) return false;
        if (v > 100000000000LL) return false;
        v = v * 10 + (s[i] - '0');
    }
    out = v;
    return true;
}

std::string stripLeadingZeros(const std::string& s) {
    size_t i = 0;
    while (i + 1 < s.size() && s[i] == '0') ++i;
    return s.substr(i);
}

bool isSelfPath(const std::string& selfNorm, const std::string& dest) {
    if (selfNorm.empty()) return false;
    return lowerAscii(absolutePath(dest)) == selfNorm;
}

bool moveIntoPlace(const std::string& src, const std::string& dest, std::string& error) {
    if (!ensureParentDirectory(dest)) {
        error = "cannot create parent directory for " + dest;
        return false;
    }
    if (renamePath(src, dest)) return true;
    std::string copyErr;
    if (!copyFileReplacing(src, dest, copyErr)) {
        error = copyErr;
        return false;
    }
    removeFile(src);
    return true;
}

bool moveToBackup(const std::string& src, const std::string& backup, std::string& error) {
    if (!ensureParentDirectory(backup)) {
        error = "cannot create backup directory for " + backup;
        return false;
    }
    if (renamePath(src, backup)) return true;
    if (!copyFileReplacing(src, backup, error)) return false;
    removeFile(src);
    return true;
}

void report(const ProgressCallback& cb, UpdateProgress::Stage stage, uint64_t done, uint64_t total,
            const std::string& msg) {
    if (!cb) return;
    UpdateProgress p;
    p.stage = stage;
    p.done = done;
    p.total = total;
    p.message = msg;
    cb(p);
}

struct TempDirCleanup {
    std::string path;
    ~TempDirCleanup() {
        if (!path.empty()) removeDirectoryRecursive(path);
    }
};

} // namespace

PatcherConfig defaultConfig() {
    PatcherConfig cfg;
    cfg.platform = hostPlatformId();
    return cfg;
}

bool parseManifestJson(const std::string& text,
                       const std::string& originBase,
                       ReleaseInfo& outRelease,
                       std::vector<NewsItem>& outNews,
                       std::string& error) {
    JsonValue root;
    if (!parseJson(text, root, error)) return false;
    if (!root.isObject()) {
        error = "manifest is not a JSON object";
        return false;
    }
    ReleaseInfo r;
    r.version = trim(jsonFirstString(root, {"version", "tag", "tag_name"}));
    if (r.version.empty()) {
        error = "manifest has no 'version'";
        return false;
    }
    r.name = jsonFirstString(root, {"name", "title"});
    if (r.name.empty()) r.name = "Angels95 " + r.version;
    r.publishedAt = jsonFirstString(root, {"published_at", "published", "date", "released"});
    r.notes = jsonFirstString(root, {"notes", "body", "changelog", "patchlog"});
    r.pageUrl = resolveUrl(originBase, jsonFirstString(root, {"page_url", "html_url", "url"}));

    std::vector<NewsItem> news;
    if (const JsonValue* nv = root.get("news"); nv && nv->isArray()) {
        for (const auto& item : nv->array) {
            if (!item.isObject()) continue;
            NewsItem n;
            n.title = item.getString("title");
            std::string url = item.getString("url");
            n.url = resolveUrl(originBase, url);
            n.author = item.getString("author");
            n.date = jsonFirstString(item, {"date", "createdAt", "created_at"});
            n.tag = item.getString("tag");
            n.replies = (int)item.getNumber("replies", item.getNumber("replyCount", 0));
            n.sticky = item.getBool("sticky", false);
            if (!n.title.empty()) news.push_back(std::move(n));
        }
    }

    const JsonValue* assets = root.get("assets");
    if (assets && assets->isObject()) {
        for (const auto& kv : assets->object) {
            ReleaseAsset a;
            if (parseAssetObject(kv.second, originBase, a)) r.assets.push_back(std::move(a));
        }
    } else if (assets && assets->isArray()) {
        for (const auto& item : assets->array) {
            ReleaseAsset a;
            if (parseAssetObject(item, originBase, a)) r.assets.push_back(std::move(a));
        }
    }

    outRelease = std::move(r);
    outNews = std::move(news);
    return true;
}

bool parseGithubReleasesJson(const std::string& text,
                             std::vector<ReleaseInfo>& out,
                             std::string& error) {
    JsonValue root;
    if (!parseJson(text, root, error)) return false;
    if (root.isObject()) {
        std::string msg = root.getString("message");
        error = msg.empty() ? "unexpected GitHub API response" : ("GitHub API: " + msg);
        return false;
    }
    if (!root.isArray()) {
        error = "GitHub releases response is not an array";
        return false;
    }
    std::vector<ReleaseInfo> releases;
    for (const auto& item : root.array) {
        if (!item.isObject()) continue;
        if (item.getBool("draft", false) || item.getBool("prerelease", false)) continue;
        ReleaseInfo r;
        r.version = trim(item.getString("tag_name"));
        if (r.version.empty()) continue;
        r.name = item.getString("name");
        if (r.name.empty()) r.name = "Angels95 " + r.version;
        r.publishedAt = item.getString("published_at");
        r.notes = item.getString("body");
        r.pageUrl = item.getString("html_url");
        if (const JsonValue* assets = item.get("assets"); assets && assets->isArray()) {
            for (const auto& av : assets->array) {
                if (!av.isObject()) continue;
                ReleaseAsset a;
                a.name = av.getString("name");
                std::string url = av.getString("browser_download_url");
                if (url.empty()) url = av.getString("url");
                if (url.empty()) continue;
                a.url = url;
                if (a.name.empty()) a.name = urlFileName(url);
                a.size = jsonSizeValue(av.get("size"));
                std::string digest = av.getString("digest");
                if (digest.empty()) digest = av.getString("sha256");
                a.sha256 = normalizeSha256(digest);
                r.assets.push_back(std::move(a));
            }
        }
        releases.push_back(std::move(r));
    }
    if (releases.empty()) {
        error = "no published releases found";
        return false;
    }
    out = std::move(releases);
    return true;
}

bool parseForumThreadsJson(const std::string& text,
                           const std::string& websiteBase,
                           std::vector<NewsItem>& out,
                           std::string& error) {
    JsonValue root;
    if (!parseJson(text, root, error)) return false;
    if (!root.isObject()) {
        error = "forum response is not a JSON object";
        return false;
    }
    const JsonValue* threads = root.get("threads");
    if (!threads || !threads->isArray()) {
        error = "forum response has no 'threads' array";
        return false;
    }
    std::string base = websiteBase;
    while (!base.empty() && base.back() == '/') base.pop_back();
    std::vector<NewsItem> news;
    for (const auto& t : threads->array) {
        if (!t.isObject()) continue;
        NewsItem n;
        n.title = t.getString("title");
        std::string slug = t.getString("slug");
        std::string url = t.getString("url");
        if (!url.empty()) n.url = resolveUrl(base, url);
        else if (!slug.empty()) n.url = base + "/forum/" + slug;
        n.author = t.getString("author");
        n.date = jsonFirstString(t, {"createdAt", "created_at", "date"});
        n.tag = t.getString("tag");
        n.replies = (int)t.getNumber("replyCount", t.getNumber("replies", 0));
        n.sticky = t.getBool("sticky", false);
        if (!n.title.empty()) news.push_back(std::move(n));
    }
    out = std::move(news);
    return true;
}

const ReleaseAsset* pickAsset(const ReleaseInfo& release, const std::string& platform) {
    auto findExact = [&](const std::string& wanted) -> const ReleaseAsset* {
        for (const auto& a : release.assets) {
            if (lowerAscii(a.name) == lowerAscii(wanted)) return &a;
        }
        return nullptr;
    };
    const std::string& ver = release.version;
    if (platform.rfind("windows", 0) == 0) {
        if (const ReleaseAsset* a = findExact("System-" + ver + ".zip")) return a;
        for (const auto& a : release.assets) {
            if (lowerAscii(a.name).rfind("system-", 0) == 0 && endsWithNoCase(a.name, ".zip")) return &a;
        }
        for (const auto& a : release.assets) {
            if (endsWithNoCase(a.name, ".zip")) return &a;
        }
        return nullptr;
    }
    if (platform.rfind("linux", 0) == 0) {
        if (const ReleaseAsset* a = findExact("System-" + ver + "-" + platform + ".tar.gz")) return a;
        for (const auto& a : release.assets) {
            if (lowerAscii(a.name).rfind("system-", 0) == 0 &&
                (endsWithNoCase(a.name, ".tar.gz") || endsWithNoCase(a.name, ".tgz"))) return &a;
        }
        for (const auto& a : release.assets) {
            if (endsWithNoCase(a.name, ".tar.gz") || endsWithNoCase(a.name, ".tgz")) return &a;
        }
        return nullptr;
    }
    for (const auto& a : release.assets) {
        if (lowerAscii(a.name).find(lowerAscii(platform)) != std::string::npos) return &a;
    }
    return nullptr;
}

std::string readInstalledVersion(const std::string& root) {
    std::string text;
    if (readTextFile(joinPath(root, "System/BUILD_VERSION"), text)) {
        return trim(text);
    }
    return {};
}

bool writeInstalledVersion(const std::string& root, const std::string& version) {
    return writeTextFile(joinPath(root, "System/BUILD_VERSION"), version + "\n");
}

int compareVersions(const std::string& aIn, const std::string& bIn) {
    std::string a = lowerAscii(trim(aIn));
    std::string b = lowerAscii(trim(bIn));
    if (a == b) return 0;
    auto isDev = [](const std::string& s) { return s.empty() || s == "dev"; };
    if (isDev(a) && isDev(b)) return 0;
    if (isDev(a)) return -1;
    if (isDev(b)) return 1;

    long long na = 0, nb = 0;
    bool pa = parseBuildDigits(a, na);
    bool pb = parseBuildDigits(b, nb);
    if (pa && pb) return na < nb ? -1 : (na > nb ? 1 : 0);

    size_t i = 0, j = 0;
    while (true) {
        while (i < a.size() && !std::isalnum((unsigned char)a[i])) ++i;
        while (j < b.size() && !std::isalnum((unsigned char)b[j])) ++j;
        if (i >= a.size() || j >= b.size()) break;
        bool da = std::isdigit((unsigned char)a[i]) != 0;
        bool db = std::isdigit((unsigned char)b[j]) != 0;
        if (da != db) return da ? 1 : -1;
        size_t i2 = i, j2 = j;
        while (i2 < a.size() && (std::isdigit((unsigned char)a[i2]) != 0) == da) ++i2;
        while (j2 < b.size() && (std::isdigit((unsigned char)b[j2]) != 0) == db) ++j2;
        std::string ta = a.substr(i, i2 - i);
        std::string tb = b.substr(j, j2 - j);
        if (da) {
            ta = stripLeadingZeros(ta);
            tb = stripLeadingZeros(tb);
            if (ta.size() != tb.size()) return ta.size() < tb.size() ? -1 : 1;
            if (ta != tb) return ta < tb ? -1 : 1;
        } else if (ta != tb) {
            return ta < tb ? -1 : 1;
        }
        i = i2;
        j = j2;
    }
    while (i < a.size() && !std::isalnum((unsigned char)a[i])) ++i;
    while (j < b.size() && !std::isalnum((unsigned char)b[j])) ++j;
    if (i < a.size() && j >= b.size()) return 1;
    if (j < b.size() && i >= a.size()) return -1;
    return 0;
}

bool isUpdateAvailable(const std::string& installed, const std::string& latest) {
    if (trim(latest).empty()) return false;
    if (trim(installed).empty()) return true;
    return compareVersions(latest, installed) > 0;
}

std::string findGameExecutable(const std::string& root) {
#ifdef _WIN32
    const char* name = "System/Angels95.exe";
#else
    const char* name = "System/Angels95";
#endif
    std::string p = joinPath(root, name);
    return fileExists(p) ? p : std::string();
}

bool fetchFeed(const PatcherConfig& cfg,
               UpdateFeed& feed,
               bool includeNews,
               std::string& error,
               const HttpCancel& cancel) {
    feed = UpdateFeed{};
    bool haveLatest = false;
    std::vector<NewsItem> manifestNews;
    std::string manifestErr;
    std::string githubErr;

    // 1. Optional website manifest (preferred when present: it can mirror the
    //    download to angels95.tribewarez.com and is operator-controlled).
    {
        std::string origin = urlOrigin(cfg.manifestUrl);
        if (origin.empty()) {
            origin = cfg.websiteBase;
            while (!origin.empty() && origin.back() == '/') origin.pop_back();
        }
        HttpResult mr = httpGet(cfg.manifestUrl, {{"Accept", "application/json"}}, 6000, cancel);
        if (mr.ok && mr.status == 200) {
            ReleaseInfo rel;
            std::string parseErr;
            if (parseManifestJson(mr.body, origin, rel, manifestNews, parseErr)) {
                feed.latest = rel;
                feed.fromWebsiteManifest = true;
                feed.source = "website manifest";
                haveLatest = true;
            } else {
                manifestErr = "invalid manifest: " + parseErr;
            }
        } else {
            manifestErr = mr.error.empty() ? ("HTTP status " + std::to_string(mr.status)) : mr.error;
        }
    }

    // 2. GitHub releases: authoritative fallback for the update and the source
    //    of the release-history patch notes.
    {
        std::string url = cfg.githubApi;
        while (!url.empty() && url.back() == '/') url.pop_back();
        url += "/releases?per_page=12";
        HttpResult gr = httpGet(url, {{"Accept", "application/vnd.github+json"}}, 15000, cancel);
        if (gr.ok && gr.status == 200) {
            std::vector<ReleaseInfo> releases;
            std::string parseErr;
            if (parseGithubReleasesJson(gr.body, releases, parseErr)) {
                if (!haveLatest && !releases.empty()) {
                    feed.latest = releases.front();
                    feed.fromWebsiteManifest = false;
                    feed.source = "GitHub releases";
                    haveLatest = true;
                }
                feed.releases = releases;
            } else {
                githubErr = parseErr;
            }
        } else {
            githubErr = gr.error.empty() ? ("HTTP status " + std::to_string(gr.status)) : gr.error;
        }
    }

    if (!haveLatest) {
        error = "could not fetch update info (";
        error += "website manifest: " + (manifestErr.empty() ? "unavailable" : manifestErr);
        error += "; GitHub: " + (githubErr.empty() ? "unavailable" : githubErr) + ")";
    }

    if (haveLatest) {
        // Merge the manifest's latest entry into the release history so the
        // patch-notes tab always lists it first, preferring manifest notes
        // when the manifest supplied any.
        bool found = false;
        for (auto& r : feed.releases) {
            if (r.version == feed.latest.version) {
                if (!feed.latest.notes.empty()) r.notes = feed.latest.notes;
                if (!feed.latest.name.empty()) r.name = feed.latest.name;
                if (!feed.latest.publishedAt.empty()) r.publishedAt = feed.latest.publishedAt;
                if (!feed.latest.assets.empty()) r.assets = feed.latest.assets;
                if (!feed.latest.pageUrl.empty()) r.pageUrl = feed.latest.pageUrl;
                found = true;
                break;
            }
        }
        if (!found) feed.releases.insert(feed.releases.begin(), feed.latest);
        // Move the latest release to the front if GitHub listed something
        // different (e.g. manifest pins a newer/older tag).
        for (size_t i = 0; i < feed.releases.size(); ++i) {
            if (feed.releases[i].version == feed.latest.version) {
                if (i > 0) {
                    ReleaseInfo tmp = std::move(feed.releases[i]);
                    feed.releases.erase(feed.releases.begin() + (long)i);
                    feed.releases.insert(feed.releases.begin(), std::move(tmp));
                }
                break;
            }
        }
    }

    if (includeNews) {
        std::string base = cfg.websiteBase;
        while (!base.empty() && base.back() == '/') base.pop_back();
        HttpResult nr = httpGet(cfg.forumApi, {{"Accept", "application/json"}}, 8000, cancel);
        if (nr.ok && nr.status == 200) {
            std::vector<NewsItem> forumNews;
            std::string parseErr;
            if (parseForumThreadsJson(nr.body, base, forumNews, parseErr)) {
                // Manifest-curated news first, then forum threads (dedup by URL).
                std::set<std::string> seen;
                for (auto& n : manifestNews) {
                    if (!n.url.empty()) seen.insert(n.url);
                    feed.news.push_back(std::move(n));
                }
                for (auto& n : forumNews) {
                    if (!n.url.empty() && seen.count(n.url)) continue;
                    feed.news.push_back(std::move(n));
                }
            } else {
                feed.news = manifestNews;
                feed.newsError = parseErr;
            }
        } else {
            feed.news = manifestNews;
            if (manifestNews.empty()) {
                feed.newsError = nr.error.empty() ? ("HTTP status " + std::to_string(nr.status)) : nr.error;
            }
        }
    }
    return haveLatest;
}

bool applyExtractedUpdate(const std::string& root,
                          const std::string& stageDir,
                          const std::string& version,
                          const std::string& runningExePath,
                          const ProgressCallback& progress,
                          const HttpCancel& cancel,
                          std::string& error) {
    if (root.empty() || stageDir.empty()) {
        error = "internal error: empty root or staging dir";
        return false;
    }
    std::string stageSystem = joinPath(stageDir, "System");
    if (!directoryExists(stageSystem) ||
        (!directoryExists(joinPath(stageSystem, "Data")) &&
         !fileExists(joinPath(stageSystem, "Angels95.exe")) &&
         !fileExists(joinPath(stageSystem, "Angels95")))) {
        error = "update archive does not contain a System/ install";
        return false;
    }

    std::error_code ec;
    fs::path stagePath = fsPath(stageDir);
    std::vector<std::string> stageFiles;
    for (auto it = fs::recursive_directory_iterator(stagePath, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const auto& entry = *it;
        std::error_code e2;
        if (entry.is_symlink(e2)) {
            error = "staging directory contains a symbolic link";
            return false;
        }
        if (!entry.is_regular_file(e2)) continue;
        fs::path rel = entry.path().lexically_relative(stagePath);
        std::string relStr = pathUtf8(rel);
        std::string normalized;
        if (!normalizeArchivePath(relStr, normalized)) {
            error = "invalid staged path: " + relStr;
            return false;
        }
        stageFiles.push_back(normalized);
    }
    if (ec) {
        error = "failed to enumerate staging directory: " + ec.message();
        return false;
    }
    if (stageFiles.empty()) {
        error = "update staging directory is empty";
        return false;
    }
    std::sort(stageFiles.begin(), stageFiles.end());
    std::set<std::string> extractedLower;
    for (const auto& f : stageFiles) extractedLower.insert(lowerAscii(f));

    std::string backupDir = joinPath(root, ".patcher-backup-" + std::to_string(processId()));
    removeDirectoryRecursive(backupDir);
    if (!ensureDirectory(backupDir)) {
        error = "cannot create backup directory: " + backupDir;
        return false;
    }
    struct BackupCleanup {
        std::string path;
        bool keep = false;
        ~BackupCleanup() {
            if (!keep && !path.empty()) removeDirectoryRecursive(path);
        }
    } backupCleanup{backupDir, false};

    const std::string selfNorm = runningExePath.empty() ? std::string() : lowerAscii(absolutePath(runningExePath));
    struct AppliedFile {
        std::string dest;
        std::string backup;
        bool selfSwap = false;
        bool newFile = true;
    };
    std::vector<AppliedFile> applied;
    std::vector<std::pair<std::string, std::string>> staleMoved; // dest, backup
    std::string markerPath = joinPath(root, "System/BUILD_VERSION");
    std::string markerBackup;
    bool markerWritten = false;

    auto rollback = [&]() {
        if (markerWritten) {
            removeFile(markerPath);
            if (!markerBackup.empty()) {
                ensureParentDirectory(markerPath);
                renamePath(markerBackup, markerPath);
            }
        }
        for (auto it = applied.rbegin(); it != applied.rend(); ++it) {
            if (it->newFile) removeFile(it->dest);
            if (!it->backup.empty()) {
                ensureParentDirectory(it->dest);
                renamePath(it->backup, it->dest);
            }
        }
        for (auto it = staleMoved.rbegin(); it != staleMoved.rend(); ++it) {
            ensureParentDirectory(it->first);
            renamePath(it->second, it->first);
        }
    };

    const uint64_t fileCount = (uint64_t)stageFiles.size();
    for (size_t idx = 0; idx < stageFiles.size(); ++idx) {
        if (cancel && cancel()) {
            error = "cancelled";
            rollback();
            return false;
        }
        const std::string& rel = stageFiles[idx];
        const std::string relLower = lowerAscii(rel);
        if (relLower == "system/build_version") continue; // generated below
        std::string src = joinPath(stageDir, rel);
        std::string dest = joinPath(root, rel);

        // Never overwrite user configuration or saves.
        if (relLower.rfind("gamedata/saves/", 0) == 0) continue;
        if (relLower == "system/angels95.ini" || relLower == "system/angeled.ini" ||
            relLower == "system/ozserver.ini") {
            if (fileExists(dest)) continue;
        }

        report(progress, UpdateProgress::Applying, (uint64_t)idx, fileCount,
               "Installing " + rel);

        if (isSelfPath(selfNorm, dest)) {
            // The running patcher cannot be deleted in place, but it can be
            // renamed (Windows) and replaced; the old image is cleaned up on
            // the next launch. If even the rename is refused, stage as .new
            // and let the next launch swap it in.
            std::string oldPath = dest + ".old";
            removeFile(oldPath);
            if (fileExists(dest) && renamePath(dest, oldPath)) {
                std::string moveErr;
                if (moveIntoPlace(src, dest, moveErr)) {
                    AppliedFile a;
                    a.dest = dest;
                    a.backup = oldPath;
                    a.selfSwap = true;
                    a.newFile = true;
                    applied.push_back(std::move(a));
                } else {
                    renamePath(oldPath, dest);
                    error = moveErr;
                    rollback();
                    return false;
                }
            } else if (fileExists(dest)) {
                std::string newPath = dest + ".new";
                std::string copyErr;
                if (!copyFileReplacing(src, newPath, copyErr)) {
                    error = "cannot stage patcher self-update: " + copyErr;
                    rollback();
                    return false;
                }
            } else {
                std::string moveErr;
                if (!moveIntoPlace(src, dest, moveErr)) {
                    error = moveErr;
                    rollback();
                    return false;
                }
                AppliedFile a;
                a.dest = dest;
                applied.push_back(std::move(a));
            }
            continue;
        }

        bool hadBackup = false;
        std::string backupFile;
        if (fileExists(dest)) {
            backupFile = joinPath(backupDir, rel);
            if (!moveToBackup(dest, backupFile, error)) {
                rollback();
                return false;
            }
            hadBackup = true;
        }
        if (!moveIntoPlace(src, dest, error)) {
            if (hadBackup) {
                ensureParentDirectory(dest);
                renamePath(backupFile, dest);
            }
            rollback();
            return false;
        }
        AppliedFile a;
        a.dest = dest;
        a.backup = hadBackup ? backupFile : std::string();
        a.newFile = true;
        applied.push_back(std::move(a));
    }

    // Prune stale packaged data (.oz*) that the new release no longer ships,
    // except editor imports (imported_*) which belong to the user. Mirrors
    // build-data.ps1's pruning rule: PackageAssetLoader opens every .oz* under
    // System/Data, so a stale container could shadow a removed/renamed asset.
    {
        std::string dataDir = joinPath(root, "System/Data");
        if (directoryExists(dataDir)) {
            std::error_code wec;
            fs::path dataPath = fsPath(dataDir);
            for (auto it = fs::recursive_directory_iterator(dataPath, wec);
                 !wec && it != fs::recursive_directory_iterator(); it.increment(wec)) {
                std::error_code e2;
                if (!it->is_regular_file(e2)) continue;
                std::string name = pathUtf8(it->path().filename());
                std::string nameLower = lowerAscii(name);
                if (nameLower.rfind("imported_", 0) == 0) continue;
                if (nameLower.find(".oz") == std::string::npos) continue;
                fs::path relToRoot = it->path().lexically_relative(fsPath(root));
                std::string rel = pathUtf8(relToRoot);
                if (extractedLower.count(lowerAscii(rel))) continue;
                std::string backupFile = joinPath(backupDir, rel);
                std::string moveErr;
                if (!moveToBackup(joinPath(root, rel), backupFile, moveErr)) {
                    error = "cannot prune stale package " + rel + ": " + moveErr;
                    rollback();
                    return false;
                }
                staleMoved.emplace_back(joinPath(root, rel), backupFile);
            }
        }
    }

    // Version marker: always generated here, so it is accurate even if the
    // archive did not contain one (older bundles) or came from a website mirror.
    if (fileExists(markerPath)) {
        markerBackup = joinPath(backupDir, "System/BUILD_VERSION");
        if (!moveToBackup(markerPath, markerBackup, error)) {
            rollback();
            return false;
        }
    }
    if (!writeTextFile(markerPath, version + "\n")) {
        error = "cannot write version marker " + markerPath;
        if (!markerBackup.empty()) renamePath(markerBackup, markerPath);
        rollback();
        return false;
    }
    markerWritten = true;

    ensureDirectory(joinPath(root, "GameData/Saves"));

    // Commit: drop the backup (stale packages + replaced files).
    backupCleanup.keep = false; // destructor removes backupDir
    report(progress, UpdateProgress::Applying, fileCount, fileCount, "Installed " + version);
    return true;
}

bool applyUpdate(const std::string& root,
                 const ReleaseInfo& release,
                 const ReleaseAsset& asset,
                 const ProgressCallback& progress,
                 const HttpCancel& cancel,
                 std::string& error) {
    if (root.empty()) {
        error = "no install directory";
        return false;
    }
    if (asset.url.empty()) {
        error = "release " + release.version + " has no download URL for this platform";
        return false;
    }
    if (!ensureDirectory(root)) {
        error = "cannot create install directory: " + root;
        return false;
    }
    std::string tempDir = joinPath(root, ".patcher-tmp-" + std::to_string(processId()));
    removeDirectoryRecursive(tempDir);
    if (!ensureDirectory(tempDir)) {
        error = "cannot create temporary directory under " + root;
        return false;
    }
    TempDirCleanup tempCleanup{tempDir};

    std::string safeName = fileName(asset.name);
    if (safeName.empty() || safeName == "." || safeName == "..") safeName = "update.bin";
    for (char& c : safeName) {
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' ||
            c == '>' || c == '|') c = '_';
    }
    std::string downloadPath = joinPath(tempDir, safeName);

    report(progress, UpdateProgress::Downloading, 0, asset.size, "Downloading " + release.version + "...");
    HttpProgress dlProgress = [&](uint64_t done, uint64_t total) {
        if (progress) {
            UpdateProgress p;
            p.stage = UpdateProgress::Downloading;
            p.done = done;
            p.total = total ? total : asset.size;
            p.message = "Downloading " + release.version + "...";
            progress(p);
        }
    };
    std::string dlErr;
    bool downloaded = httpDownloadFile(asset.url, downloadPath, {}, asset.size, dlProgress, cancel, dlErr);
    if (!downloaded) {
        error = dlErr.empty() ? "download failed" : ("download failed: " + dlErr);
        report(progress, UpdateProgress::Failed, 0, 0, error);
        return false;
    }

    uint64_t actualSize = fileSize(downloadPath);
    if (asset.size > 0 && actualSize != asset.size) {
        error = "download size mismatch for " + safeName + " (expected " +
                std::to_string(asset.size) + " bytes, got " + std::to_string(actualSize) + ")";
        report(progress, UpdateProgress::Failed, 0, 0, error);
        return false;
    }
    if (actualSize == 0) {
        error = "downloaded file is empty: " + safeName;
        report(progress, UpdateProgress::Failed, 0, 0, error);
        return false;
    }

    std::string expectedSha = normalizeSha256(asset.sha256);
    if (!expectedSha.empty()) {
        report(progress, UpdateProgress::Verifying, 0, actualSize, "Verifying SHA-256...");
        std::string gotSha = sha256File(downloadPath);
        if (gotSha.empty()) {
            error = "could not read downloaded file for SHA-256 verification";
            report(progress, UpdateProgress::Failed, 0, 0, error);
            return false;
        }
        if (lowerAscii(gotSha) != expectedSha) {
            error = "SHA-256 mismatch for " + safeName + " (expected " + expectedSha + ", got " +
                    lowerAscii(gotSha) + ")";
            report(progress, UpdateProgress::Failed, 0, 0, error);
            return false;
        }
    } else {
        report(progress, UpdateProgress::Verifying, 0, actualSize,
               "No checksum published; skipping verification...");
    }

    // Pick extractor from the file extension, falling back to magic bytes.
    std::string lowerName = lowerAscii(safeName);
    bool useZip = endsWithNoCase(lowerName, ".zip");
    bool useTar = endsWithNoCase(lowerName, ".tar.gz") || endsWithNoCase(lowerName, ".tgz");
    if (!useZip && !useTar) {
        std::ifstream f(fsPath(downloadPath), std::ios::binary);
        unsigned char magic[4] = {0, 0, 0, 0};
        f.read(reinterpret_cast<char*>(magic), 4);
        std::streamsize n = f.gcount();
        if (n >= 4 && magic[0] == 'P' && magic[1] == 'K') useZip = true;
        else if (n >= 2 && magic[0] == 0x1f && magic[1] == 0x8b) useTar = true;
        else useZip = true;
    }

    std::string stageDir = joinPath(tempDir, "stage");
    report(progress, UpdateProgress::Extracting, 0, 0, "Extracting update...");
    HttpProgress extractProgress = [&](uint64_t done, uint64_t total) {
        if (progress) {
            UpdateProgress p;
            p.stage = UpdateProgress::Extracting;
            p.done = done;
            p.total = total;
            p.message = total ? "Extracting update..." : "Extracting update... " + formatBytes(done);
            progress(p);
        }
    };
    std::string exErr;
    bool extracted = useTar ? extractTarGz(downloadPath, stageDir, extractProgress, cancel, exErr)
                            : extractZip(downloadPath, stageDir, extractProgress, cancel, exErr);
    if (!extracted) {
        error = exErr.empty() ? "failed to extract update archive" : exErr;
        report(progress, UpdateProgress::Failed, 0, 0, error);
        return false;
    }

    report(progress, UpdateProgress::Applying, 0, 0, "Installing " + release.version + "...");
    std::string applyErr;
    bool applied = applyExtractedUpdate(root, stageDir, release.version, executablePath(),
                                        progress, cancel, applyErr);
    if (!applied) {
        error = applyErr.empty() ? "failed to apply update" : applyErr;
        report(progress, UpdateProgress::Failed, 0, 0, error);
        return false;
    }

    report(progress, UpdateProgress::Done, 1, 1, "Updated to " + release.version);
    return true;
}

} // namespace patcher
