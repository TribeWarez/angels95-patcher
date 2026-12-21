#include "core.hpp"
#include "http.hpp"
#include "json.hpp"
#include "platform.hpp"
#include "sha256.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <fcntl.h>
#include <io.h>
#include <cstdio>
#endif

namespace patcher {
#ifdef _WIN32
int runGui(const std::string& installRoot,
           const PatcherConfig& cfg,
           bool autoUpdate,
           bool startWithUpdate,
           const std::vector<std::string>& gameArgs,
           bool allowFirstRunSetup);
#endif
} // namespace patcher

namespace {

using namespace patcher;

#ifdef _WIN32
// GUI-subsystem builds have no usable CRT stdout/stderr (UCRT's fd 1/2 are
// not duplicated by _dup2 in a -mwindows process), so CLI output is written
// directly to the inherited pipe/file handle or to the parent console.
HANDLE g_outHandle = nullptr;
HANDLE g_errHandle = nullptr;

void writeHandle(HANDLE h, const char* data, size_t len) {
    if (!h) return;
    size_t off = 0;
    while (off < len) {
        DWORD chunk = (DWORD)((len - off) > (1u << 20) ? (1u << 20) : (len - off));
        DWORD wrote = 0;
        if (!WriteFile(h, data + off, chunk, &wrote, nullptr) || wrote == 0) break;
        off += wrote;
    }
}
#endif

void outStr(const std::string& s) {
#ifdef _WIN32
    if (g_outHandle) {
        writeHandle(g_outHandle, s.data(), s.size());
        return;
    }
    std::fwrite(s.data(), 1, s.size(), stdout);
#else
    std::fwrite(s.data(), 1, s.size(), stdout);
#endif
}

void errStr(const std::string& s) {
#ifdef _WIN32
    if (g_errHandle) {
        writeHandle(g_errHandle, s.data(), s.size());
        return;
    }
    std::fwrite(s.data(), 1, s.size(), stderr);
#else
    std::fwrite(s.data(), 1, s.size(), stderr);
#endif
}

void outf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = std::vsnprintf(nullptr, 0, fmt, ap);
    va_end(ap);
    if (n < 0) {
        va_end(ap2);
        return;
    }
    std::string buf((size_t)n, '\0');
    std::vsnprintf(&buf[0], (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    outStr(buf);
}

void errf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = std::vsnprintf(nullptr, 0, fmt, ap);
    va_end(ap);
    if (n < 0) {
        va_end(ap2);
        return;
    }
    std::string buf((size_t)n, '\0');
    std::vsnprintf(&buf[0], (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    errStr(buf);
}

struct CliOptions {
    bool check = false;
    bool update = false;
    bool play = false;
    bool json = false;
    bool noAutoUpdate = false;
    bool gui = false;
    bool cliRequested = false;
    bool guiRequested = false;
    bool help = false;
    bool version = false;
    std::string dir;
    std::string manifest;
    std::string githubApi;
    std::string forumApi;
    std::vector<std::string> gameArgs;
};

void printUsage() {
    outf(
        "Angels95Patcher %s - headless launcher/patcher for Angels95\n"
        "\n"
        "Usage: Angels95Patcher [mode] [options] [-- game-args...]\n"
        "\n"
        "Modes:\n"
        "  --gui                 Open the launcher window (Windows; default with no args)\n"
        "  --cli                 Run in the terminal (same as --check unless --update)\n"
        "  --check               Check for updates and print patch notes/news\n"
        "  --update              Download and apply the newest release if available\n"
        "  --play                Launch the game (after --update if both are given)\n"
        "  --version             Print patcher version\n"
        "  --help                Show this help\n"
        "\n"
        "Options:\n"
        "  --dir <path>          Install root (folder containing System/ and GameData/)\n"
        "  --manifest <url>      Website manifest URL (default %s)\n"
        "  --github-api <url>    GitHub API repo base (default %s)\n"
        "  --forum-api <url>     AetherNet threads API (default %s)\n"
        "  --json                Machine-readable output for --check\n"
        "  --no-auto-update      (GUI) only check; do not start patching automatically\n"
        "\n"
        "Exit codes: 0 success, 1 command failed, 2 invalid arguments.\n",
        kPatcherVersion, kManifestUrlDefault, kGithubApiDefault, kForumApiDefault);
}

std::string detectInstallRoot(const std::string& overrideDir) {
    if (!overrideDir.empty()) return absolutePath(overrideDir);
    std::string saved = loadSavedInstallRoot();
    if (!saved.empty()) return absolutePath(saved);
    std::string exe = executablePath();
    if (!exe.empty()) {
        std::string exeDir = parentPath(exe);
        // Patcher inside <root>/System/
        if (!exeDir.empty()) {
            std::string parent = parentPath(exeDir);
            if (!parent.empty() &&
                (directoryExists(joinPath(parent, "System")) ||
                 directoryExists(joinPath(exeDir, "Data")) ||
                 fileExists(joinPath(exeDir, "Angels95.exe")) ||
                 fileExists(joinPath(exeDir, "Angels95")))) {
                return absolutePath(parent);
            }
            // Patcher at <root>/Angels95Patcher(.exe)
            if (directoryExists(joinPath(exeDir, "System"))) return absolutePath(exeDir);
            // Dev checkout: <repo>/AngelPatcher/Angels95Patcher(.exe)
            std::string grandparent = parentPath(exeDir);
            if (!grandparent.empty() && directoryExists(joinPath(grandparent, "System")))
                return absolutePath(grandparent);
        }
    }
    std::string reg = registryInstallRoot();
    if (!reg.empty() && directoryExists(joinPath(reg, "System"))) return absolutePath(reg);
    return absolutePath(defaultInstallRoot());
}

PatcherConfig configFromOptions(const CliOptions& o) {
    PatcherConfig cfg = defaultConfig();
    if (!o.manifest.empty()) cfg.manifestUrl = o.manifest;
    if (!o.githubApi.empty()) cfg.githubApi = o.githubApi;
    if (!o.forumApi.empty()) cfg.forumApi = o.forumApi;
    return cfg;
}

class CliProgress {
public:
    void operator()(const UpdateProgress& p) {
        if (p.stage != m_stage) {
            if (m_hasLine) {
                outf("\n");
                m_hasLine = false;
            }
            if (p.stage == UpdateProgress::Applying) m_printedApply = false;
            m_stage = p.stage;
            m_lastPct = -1;
            m_lastUnknown = 0;
        }
        if (p.stage == UpdateProgress::Downloading || p.stage == UpdateProgress::Extracting) {
            if (p.total > 0) {
                int pct = (int)((p.done * 100) / p.total);
                if (pct > 100) pct = 100;
                if (m_lastPct < 0 || pct / 5 != m_lastPct / 5 || pct == 100) {
                    outf("\r  %s %3d%% (%s / %s)   ", p.message.c_str(), pct,
                                formatBytes(p.done).c_str(), formatBytes(p.total).c_str());
                    m_hasLine = true;
                    m_lastPct = pct;
                }
            } else if (p.done == 0 || p.done - m_lastUnknown >= 4ull * 1024ull * 1024ull) {
                outf("\r  %s %s   ", p.message.c_str(), formatBytes(p.done).c_str());
                m_hasLine = true;
                m_lastUnknown = p.done;
            }
        } else if (p.stage == UpdateProgress::Verifying) {
            if (!p.message.empty()) {
                outf("  %s\n", p.message.c_str());
            }
        } else if (p.stage == UpdateProgress::Applying) {
            if (!m_printedApply) {
                outf("  Installing files...\n");
                m_printedApply = true;
            }
        }
    }
    ~CliProgress() {
        if (m_hasLine) outf("\n");
    }

private:
    UpdateProgress::Stage m_stage = UpdateProgress::Checking;
    int m_lastPct = -1;
    uint64_t m_lastUnknown = 0;
    bool m_hasLine = false;
    bool m_printedApply = false;
};

void printInstalledLabel(const std::string& installed) {
    outf("  Installed   : %s\n", installed.empty() ? "(not installed)" : installed.c_str());
}

void printCheckOutput(const std::string& root, const PatcherConfig& cfg, const UpdateFeed& feed,
                      const std::string& installed, bool available, bool json) {
    const ReleaseInfo& latest = feed.latest;
    if (json) {
        std::string out = "{\n";
        out += "  \"installDir\": " + jsonString(root) + ",\n";
        out += "  \"platform\": " + jsonString(cfg.platform) + ",\n";
        out += "  \"installed\": " + jsonString(installed) + ",\n";
        out += "  \"latest\": " + jsonString(latest.version) + ",\n";
        out += "  \"updateAvailable\": " + std::string(available ? "true" : "false") + ",\n";
        out += "  \"source\": " + jsonString(feed.source) + ",\n";
        out += "  \"fromWebsiteManifest\": " + std::string(feed.fromWebsiteManifest ? "true" : "false") + ",\n";
        out += "  \"notes\": " + jsonString(latest.notes) + ",\n";
        out += "  \"releases\": [";
        for (size_t i = 0; i < feed.releases.size(); ++i) {
            const auto& r = feed.releases[i];
            if (i) out += ", ";
            out += "{\"version\": " + jsonString(r.version) + ", \"name\": " + jsonString(r.name) +
                   ", \"publishedAt\": " + jsonString(r.publishedAt) + ", \"notes\": " +
                   jsonString(r.notes) + "}";
        }
        out += "],\n";
        out += "  \"news\": [";
        for (size_t i = 0; i < feed.news.size(); ++i) {
            const auto& n = feed.news[i];
            if (i) out += ", ";
            out += "{\"title\": " + jsonString(n.title) + ", \"url\": " + jsonString(n.url) +
                   ", \"author\": " + jsonString(n.author) + ", \"date\": " + jsonString(n.date) +
                   ", \"tag\": " + jsonString(n.tag) + ", \"replies\": " + std::to_string(n.replies) + "}";
        }
        out += "]\n}\n";
        outStr(out);
        return;
    }
    outf("Install dir : %s\n", root.c_str());
    printInstalledLabel(installed);
    outf("  Latest      : %s (%s)\n", latest.version.c_str(), feed.source.c_str());
    if (available) {
        if (installed.empty())
            outf("  Status      : update available (install %s)\n", latest.version.c_str());
        else
            outf("  Status      : update available (%s -> %s)\n", installed.c_str(),
                        latest.version.c_str());
    } else {
        outf("  Status      : up to date\n");
    }
    outf("\nPatch notes (%s):\n", latest.version.c_str());
    if (latest.notes.empty()) outf("  (no release notes)\n");
    else outf("%s\n", latest.notes.c_str());
    if (feed.releases.size() > 1) {
        outf("\nRelease history: ");
        for (size_t i = 0; i < feed.releases.size() && i < 12; ++i) {
            if (i) outf(", ");
            outf("%s", feed.releases[i].version.c_str());
        }
        outf("\n");
    }
    outf("\nNews:\n");
    if (!feed.newsError.empty() && feed.news.empty())
        outf("  (news unavailable: %s)\n", feed.newsError.c_str());
    else if (feed.news.empty())
        outf("  (no news)\n");
    for (size_t i = 0; i < feed.news.size() && i < 12; ++i) {
        const auto& n = feed.news[i];
        outf("  - %s%s%s%s\n", n.tag.empty() ? "" : ("[" + n.tag + "] ").c_str(),
                    n.title.c_str(), n.date.empty() ? "" : ("  (" + n.date + ")").c_str(),
                    n.url.empty() ? "" : ("  " + n.url).c_str());
    }
}

bool launchGame(const std::string& root, const std::vector<std::string>& gameArgs, std::string& error) {
    std::string exe = findGameExecutable(root);
    if (exe.empty()) {
        error = "game is not installed in " + root + " (System/Angels95" +
#ifdef _WIN32
                ".exe"
#else
                ""
#endif
                " not found)";
        return false;
    }
    return launchDetached(exe, gameArgs, root, error);
}

int runCli(const CliOptions& opts) {
    if (opts.version) {
        outf("%s\n", kPatcherVersion);
        return 0;
    }
    if (opts.help) {
        printUsage();
        return 0;
    }
    std::string root = detectInstallRoot(opts.dir);
    PatcherConfig cfg = configFromOptions(opts);

    if (!opts.check && !opts.update && !opts.play) {
        // Bare --cli: check only (safe default).
        return runCli(([&]() {
            CliOptions o = opts;
            o.check = true;
            return o;
        })());
    }

    if (opts.play && !opts.check && !opts.update) {
        std::string err;
        if (!launchGame(root, opts.gameArgs, err)) {
            errf("ERROR: %s\n", err.c_str());
            return 1;
        }
        return 0;
    }

    UpdateFeed feed;
    std::string err;
    bool fetched = fetchFeed(cfg, feed, true, err);
    if (!fetched) {
        errf("ERROR: %s\n", err.c_str());
        if (!feed.news.empty()) {
            outf("News (still available):\n");
            for (const auto& n : feed.news) outf("  - %s\n", n.title.c_str());
        }
        return 1;
    }
    std::string installed = readInstalledVersion(root);
    bool available = isUpdateAvailable(installed, feed.latest.version);

    if (opts.check || !opts.update) {
        printCheckOutput(root, cfg, feed, installed, available, opts.json);
        if (!opts.update) {
            if (opts.play) {
                if (available) {
                    errf("ERROR: update %s is available; run with --update --play first\n",
                                 feed.latest.version.c_str());
                    return 1;
                }
                std::string lerr;
                if (!launchGame(root, opts.gameArgs, lerr)) {
                    errf("ERROR: %s\n", lerr.c_str());
                    return 1;
                }
            }
            return 0;
        }
        if (!opts.json) outf("\n");
    }

    if (!available) {
        outf("Already up to date (installed: %s, latest: %s).\n",
                    installed.empty() ? "(none)" : installed.c_str(), feed.latest.version.c_str());
        if (opts.play) {
            std::string lerr;
            if (!launchGame(root, opts.gameArgs, lerr)) {
                errf("ERROR: %s\n", lerr.c_str());
                return 1;
            }
        }
        return 0;
    }

    const ReleaseAsset* asset = pickAsset(feed.latest, cfg.platform);
    if (!asset) {
        errf("ERROR: release %s has no downloadable bundle for platform %s\n",
                     feed.latest.version.c_str(), cfg.platform.c_str());
        return 1;
    }
    outf("Updating %s -> %s from %s\n",
                installed.empty() ? "(not installed)" : installed.c_str(),
                feed.latest.version.c_str(), feed.source.c_str());
    outf("  Asset: %s (%s)\n", asset->name.c_str(), formatBytes(asset->size).c_str());

    CliProgress progress;
    HttpCancel cancel = []() { return false; };
    std::string applyErr;
    if (!applyUpdate(root, feed.latest, *asset, [&](const UpdateProgress& p) { progress(p); }, cancel,
                     applyErr)) {
        errf("ERROR: %s\n", applyErr.c_str());
        return 1;
    }
    outf("Updated to %s in %s\n", feed.latest.version.c_str(), root.c_str());
    if (opts.play) {
        std::string lerr;
        if (!launchGame(root, opts.gameArgs, lerr)) {
            errf("ERROR: %s\n", lerr.c_str());
            return 1;
        }
    }
    return 0;
}

bool parseArgs(const std::vector<std::string>& args, CliOptions& o, std::string& err) {
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--") {
            for (size_t k = i + 1; k < args.size(); ++k) o.gameArgs.push_back(args[k]);
            break;
        }
        auto needValue = [&](const char* name, std::string& out) -> bool {
            if (i + 1 >= args.size()) {
                err = std::string("missing value for ") + name;
                return false;
            }
            out = args[++i];
            return true;
        };
        if (a == "--gui") { o.guiRequested = true; o.gui = true; }
        else if (a == "--cli") { o.cliRequested = true; }
        else if (a == "--check") { o.check = true; o.cliRequested = true; }
        else if (a == "--update") { o.update = true; o.cliRequested = true; }
        else if (a == "--play" || a == "--launch") { o.play = true; o.cliRequested = true; }
        else if (a == "--json") { o.json = true; }
        else if (a == "--no-auto-update") { o.noAutoUpdate = true; }
        else if (a == "--version") { o.version = true; o.cliRequested = true; }
        else if (a == "--help" || a == "-h") { o.help = true; o.cliRequested = true; }
        else if (a == "--dir") { if (!needValue("--dir", o.dir)) return false; }
        else if (a == "--manifest") { if (!needValue("--manifest", o.manifest)) return false; }
        else if (a == "--github-api") { if (!needValue("--github-api", o.githubApi)) return false; }
        else if (a == "--forum-api") { if (!needValue("--forum-api", o.forumApi)) return false; }
        else {
            err = "unknown argument: " + a + " (use --help)";
            return false;
        }
    }
    return true;
}

#ifdef _WIN32
void setupCliConsole() {
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE hErr = GetStdHandle(STD_ERROR_HANDLE);
    DWORD outType = (hOut && hOut != INVALID_HANDLE_VALUE) ? GetFileType(hOut) : FILE_TYPE_UNKNOWN;
    DWORD errType = (hErr && hErr != INVALID_HANDLE_VALUE) ? GetFileType(hErr) : FILE_TYPE_UNKNOWN;

    // Redirected stdout/stderr (pipe or file): use the inherited handles.
    if (outType == FILE_TYPE_PIPE || outType == FILE_TYPE_DISK) g_outHandle = hOut;
    if (errType == FILE_TYPE_PIPE || errType == FILE_TYPE_DISK) g_errHandle = hErr;

    // Anything left goes to the parent console (attach if this GUI-subsystem
    // process was started from cmd/PowerShell without redirection).
    if (!g_outHandle || !g_errHandle) {
        if (GetConsoleWindow() == nullptr) AttachConsole(ATTACH_PARENT_PROCESS);
        if (GetConsoleWindow() != nullptr) {
            SetConsoleOutputCP(CP_UTF8);
            HANDLE con = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                     OPEN_EXISTING, 0, nullptr);
            if (con != INVALID_HANDLE_VALUE) {
                if (!g_outHandle) g_outHandle = con;
                if (!g_errHandle) g_errHandle = con;
            }
        }
    }
    if (!g_outHandle && outType != FILE_TYPE_UNKNOWN) g_outHandle = hOut;
    if (!g_errHandle && errType != FILE_TYPE_UNKNOWN) g_errHandle = hErr;
}

std::vector<std::string> windowsArgs() {
    int argc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::string> out;
    if (!wargv) return out;
    for (int i = 1; i < argc; ++i) {
        int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
        if (n <= 0) {
            out.emplace_back();
            continue;
        }
        std::string s((size_t)n - 1, '\0');
        if (n > 1) WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, &s[0], n - 1, nullptr, nullptr);
        out.push_back(std::move(s));
    }
    LocalFree(wargv);
    return out;
}

// If a previous self-update could not swap the running executable and staged
// "<exe>.new", swap it now and relaunch the new patcher. Also removes the
// ".old" image left by a successful self-update (it is only unlocked after the
// old process exits).
bool handlePendingSelfUpdate(const std::vector<std::string>& args) {
    std::string exe = executablePath();
    if (exe.empty()) return false;
    std::string oldPath = exe + ".old";
    std::string newPath = exe + ".new";
    removeFile(oldPath);
    if (!fileExists(newPath)) return false;
    if (fileExists(oldPath)) removeFile(oldPath);
    if (!renamePath(exe, oldPath)) return false;
    if (!renamePath(newPath, exe)) {
        renamePath(oldPath, exe);
        return false;
    }
    std::string err;
    if (launchDetached(exe, args, parentPath(exe), err)) return true;
    // Relaunch failed: put the old binary back so we are not stranded.
    removeFile(exe);
    renamePath(oldPath, exe);
    return false;
}
#else
bool handlePendingSelfUpdate(const std::vector<std::string>& args) {
    std::string exe = executablePath();
    if (exe.empty()) return false;
    std::string oldPath = exe + ".old";
    std::string newPath = exe + ".new";
    removeFile(oldPath);
    if (!fileExists(newPath)) return false;
    if (!renamePath(exe, oldPath)) return false;
    if (!renamePath(newPath, exe)) {
        renamePath(oldPath, exe);
        return false;
    }
    std::string err;
    if (launchDetached(exe, args, parentPath(exe), err)) return true;
    removeFile(exe);
    renamePath(oldPath, exe);
    return false;
}
#endif

int runMain(const std::vector<std::string>& args) {
    CliOptions opts;
    std::string err;
    if (!parseArgs(args, opts, err)) {
        errf("ERROR: %s\n", err.c_str());
        return 2;
    }
    if (opts.version) {
        outf("%s\n", kPatcherVersion);
        return 0;
    }
    if (opts.help) {
        // GUI-subsystem builds still print help to the inherited stdout/console.
        printUsage();
        return 0;
    }
    if (handlePendingSelfUpdate(args)) return 0;

#ifdef _WIN32
    bool useGui = opts.guiRequested || (!opts.cliRequested && !opts.guiRequested);
    if (useGui) {
        std::string root = detectInstallRoot(opts.dir);
        PatcherConfig cfg = configFromOptions(opts);
        return runGui(root, cfg, !opts.noAutoUpdate, opts.update, opts.gameArgs,
                      opts.dir.empty());
    }
#else
    if (opts.guiRequested) {
        errf("ERROR: the GUI is only available in the Windows build; use --cli/--check/--update\n");
        return 2;
    }
    if (!opts.cliRequested && !opts.guiRequested) {
        // No arguments on Linux: act like a launcher update pass.
        opts.update = true;
        opts.check = false;
    }
#endif
    return runCli(opts);
}

} // namespace

#ifdef _WIN32
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    std::vector<std::string> args = windowsArgs();
    CliOptions probe;
    std::string perr;
    bool cli = false;
    if (parseArgs(args, probe, perr)) {
        cli = probe.cliRequested && !probe.guiRequested;
    } else {
        cli = !args.empty();
    }
    if (cli) {
        setupCliConsole();
    }
    return runMain(args);
}
#else
int main(int argc, char** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.push_back(argv[i]);
    return runMain(args);
}
#endif
