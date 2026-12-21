#pragma once
// Core update logic: version comparison, feed parsing (website manifest /
// GitHub releases / AetherNet forum news), and applying a downloaded bundle.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "http.hpp"
#include "platform.hpp"

namespace patcher {

inline constexpr const char* kPatcherVersion = "1.0.0";
inline constexpr const char* kWebsiteBaseDefault = "https://angels95.tribewarez.com";
inline constexpr const char* kManifestUrlDefault = "https://angels95.tribewarez.com/patcher/manifest.json";
inline constexpr const char* kGithubApiDefault = "https://api.github.com/repos/TribeWarez/Angels-95";
inline constexpr const char* kForumApiDefault = "https://angels95.tribewarez.com/api/threads";

struct ReleaseAsset {
    std::string name;
    std::string url;
    std::string sha256; // lowercase hex, empty if not published
    uint64_t size = 0;
};

struct ReleaseInfo {
    std::string version;      // tag, e.g. "b160"
    std::string name;         // display title
    std::string publishedAt;
    std::string notes;        // markdown release notes / patchlog
    std::string pageUrl;
    std::vector<ReleaseAsset> assets;
};

struct NewsItem {
    std::string title;
    std::string url;
    std::string author;
    std::string date;
    std::string tag;
    int replies = 0;
    bool sticky = false;
};

struct UpdateFeed {
    bool fromWebsiteManifest = false;
    std::string source;       // "website manifest" / "GitHub releases"
    ReleaseInfo latest;
    std::vector<ReleaseInfo> releases; // newest first, includes latest
    std::vector<NewsItem> news;
    std::string newsError;
};

struct PatcherConfig {
    std::string websiteBase = kWebsiteBaseDefault;
    std::string manifestUrl = kManifestUrlDefault;
    std::string githubApi = kGithubApiDefault;
    std::string forumApi = kForumApiDefault;
    std::string platform = "windows-x86_64";
};

struct UpdateProgress {
    enum Stage { Checking, Downloading, Verifying, Extracting, Applying, Done, Failed };
    Stage stage = Checking;
    uint64_t done = 0;
    uint64_t total = 0;
    std::string message;
};

using ProgressCallback = std::function<void(const UpdateProgress&)>;

PatcherConfig defaultConfig();

// ---- parsing (exposed for unit tests) ----
bool parseManifestJson(const std::string& text,
                       const std::string& originBase,
                       ReleaseInfo& outRelease,
                       std::vector<NewsItem>& outNews,
                       std::string& error);
bool parseGithubReleasesJson(const std::string& text,
                             std::vector<ReleaseInfo>& out,
                             std::string& error);
bool parseForumThreadsJson(const std::string& text,
                           const std::string& websiteBase,
                           std::vector<NewsItem>& out,
                           std::string& error);
const ReleaseAsset* pickAsset(const ReleaseInfo& release, const std::string& platform);

// ---- versions ----
std::string readInstalledVersion(const std::string& root);
bool writeInstalledVersion(const std::string& root, const std::string& version);
int compareVersions(const std::string& a, const std::string& b);
bool isUpdateAvailable(const std::string& installed, const std::string& latest);
std::string findGameExecutable(const std::string& root);

// ---- network ----
bool fetchFeed(const PatcherConfig& cfg,
               UpdateFeed& feed,
               bool includeNews,
               std::string& error,
               const HttpCancel& cancel = {});

// ---- apply ----
// Overlays an already-extracted bundle stage onto root (preserving user INIs,
// saves and editor imports; pruning stale non-imported .oz* packages), writes
// System/BUILD_VERSION and rolls back on failure.
bool applyExtractedUpdate(const std::string& root,
                          const std::string& stageDir,
                          const std::string& version,
                          const std::string& runningExePath,
                          const ProgressCallback& progress,
                          const HttpCancel& cancel,
                          std::string& error);

bool applyUpdate(const std::string& root,
                 const ReleaseInfo& release,
                 const ReleaseAsset& asset,
                 const ProgressCallback& progress,
                 const HttpCancel& cancel,
                 std::string& error);

} // namespace patcher
