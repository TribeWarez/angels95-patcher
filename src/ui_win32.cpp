#ifdef _WIN32

#include "core.hpp"
#include "http.hpp"
#include "platform.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>

namespace patcher {

namespace {

enum ControlId {
    IDC_TITLE = 100,
    IDC_VERSIONS,
    IDC_ACTION,
    IDC_CHECK,
    IDC_FORUM,
    IDC_GITHUB,
    IDC_FOLDER,
    IDC_STATUS,
    IDC_PROGRESS,
    IDC_TABS,
    IDC_RELEASE_LIST,
    IDC_RELEASE_TEXT,
    IDC_NEWS_LIST,
    IDC_NEWS_OPEN,
    IDC_NEWS_HINT,
};

const UINT WM_APP_START = WM_APP + 1;
const UINT WM_APP_STATE = WM_APP + 2;
const UINT WM_APP_PROGRESS = WM_APP + 3;

enum class UiState {
    Checking,
    UpdateAvailable,
    Downloading,
    Verifying,
    Extracting,
    Applying,
    UpToDate,
    Error,
};

struct SharedState {
    UiState state = UiState::Checking;
    UpdateProgress progress;
    UpdateFeed feed;
    bool hasFeed = false;
    std::string installedVersion;
    std::string latestVersion;
    bool installedPresent = false;
    bool updateAvailable = false;
    bool appliedThisSession = false;
    std::string error;
    uint64_t feedGeneration = 0;
};

struct GuiContext {
    HWND hwnd = nullptr;
    HWND title = nullptr;
    HWND versions = nullptr;
    HWND action = nullptr;
    HWND check = nullptr;
    HWND forum = nullptr;
    HWND github = nullptr;
    HWND folder = nullptr;
    HWND status = nullptr;
    HWND progress = nullptr;
    HWND tabs = nullptr;
    HWND releaseList = nullptr;
    HWND releaseText = nullptr;
    HWND newsList = nullptr;
    HWND newsOpen = nullptr;
    HWND newsHint = nullptr;

    HFONT fontNormal = nullptr;
    HFONT fontTitle = nullptr;
    HFONT fontButton = nullptr;
    HFONT fontSmall = nullptr;

    std::string root;
    PatcherConfig cfg;
    bool autoUpdate = true;
    bool startWithUpdate = false;
    std::vector<std::string> gameArgs;

    int activeTab = 0;
    uint64_t lastFeedGeneration = 0;
    uint64_t lastProgressPostMs = 0;
    std::mutex mtx;
    SharedState shared;
    std::thread worker;
    std::atomic<bool> cancel{false};
};

GuiContext* g_ui = nullptr;

std::wstring toWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n);
    return out;
}

std::string normalizeNewlines(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 64);
    for (size_t i = 0; i < in.size(); ++i) {
        char c = in[i];
        if (c == '\r') {
            if (i + 1 < in.size() && in[i + 1] == '\n') continue;
            out += "\r\n";
        } else if (c == '\n') {
            out += "\r\n";
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string prettifyMarkdown(const std::string& in) {
    // Lightweight cleanup for the read-only edit box: strip heading markers,
    // bold/code delimiters and turn [text](url) into "text (url)".
    std::string out;
    out.reserve(in.size());
    size_t i = 0;
    auto lineStart = true;
    while (i < in.size()) {
        char c = in[i];
        if (c == '\r') { ++i; continue; }
        if (c == '\n') {
            out.push_back('\n');
            lineStart = true;
            ++i;
            continue;
        }
        if (lineStart) {
            size_t j = i;
            while (j < in.size() && in[j] == '#') ++j;
            if (j > i && (j >= in.size() || in[j] == ' ' || in[j] == '\t')) {
                while (j < in.size() && (in[j] == ' ' || in[j] == '\t')) ++j;
                i = j;
                lineStart = false;
                continue;
            }
            lineStart = false;
        }
        if (c == '*' && i + 1 < in.size() && in[i + 1] == '*') { i += 2; continue; }
        if (c == '`') { ++i; continue; }
        if (c == '[') {
            size_t close = in.find(']', i + 1);
            if (close != std::string::npos && close + 1 < in.size() && in[close + 1] == '(') {
                size_t endp = in.find(')', close + 2);
                if (endp != std::string::npos) {
                    std::string label = in.substr(i + 1, close - i - 1);
                    std::string url = in.substr(close + 2, endp - close - 2);
                    out += label;
                    if (!url.empty() && url != label) out += " (" + url + ")";
                    i = endp + 1;
                    continue;
                }
            }
        }
        out.push_back(c);
        ++i;
    }
    return out;
}

std::string shortDate(const std::string& s) {
    if (s.size() >= 10) return s.substr(0, 10);
    return s;
}

UiState busyStateForProgress(const UpdateProgress& p) {
    switch (p.stage) {
        case UpdateProgress::Downloading: return UiState::Downloading;
        case UpdateProgress::Verifying: return UiState::Verifying;
        case UpdateProgress::Extracting: return UiState::Extracting;
        case UpdateProgress::Applying: return UiState::Applying;
        default: return UiState::Applying;
    }
}

bool isBusy(UiState s) {
    return s == UiState::Checking || s == UiState::Downloading || s == UiState::Verifying ||
           s == UiState::Extracting || s == UiState::Applying;
}

void setStatusText(const std::string& text) {
    if (!g_ui || !g_ui->status) return;
    SetWindowTextW(g_ui->status, toWide(text).c_str());
}

void updateProgressControls(const SharedState& st) {
    if (!g_ui) return;
    int pos = 0;
    if (st.progress.total > 0 && st.progress.done <= st.progress.total) {
        pos = (int)((st.progress.done * 1000) / st.progress.total);
    } else if (st.state == UiState::UpToDate && !isBusy(st.state)) {
        pos = 1000;
    }
    if (pos < 0) pos = 0;
    if (pos > 1000) pos = 1000;
    SendMessageW(g_ui->progress, PBM_SETPOS, (WPARAM)pos, 0);
}

void updateActionButton(const SharedState& st) {
    if (!g_ui || !g_ui->action) return;
    bool enable = true;
    const wchar_t* label = L"PLAY";
    switch (st.state) {
        case UiState::Checking: enable = false; label = L"CHECKING..."; break;
        case UiState::Downloading:
        case UiState::Verifying:
        case UiState::Extracting:
        case UiState::Applying: enable = false; label = L"PATCHING..."; break;
        case UiState::UpdateAvailable:
            label = st.installedPresent ? L"UPDATE NOW" : L"INSTALL GAME";
            break;
        case UiState::UpToDate:
            enable = st.installedPresent;
            label = st.installedPresent ? L"PLAY" : L"INSTALL GAME";
            break;
        case UiState::Error:
            label = L"RETRY";
            break;
    }
    EnableWindow(g_ui->action, enable ? TRUE : FALSE);
    SetWindowTextW(g_ui->action, label);
    EnableWindow(g_ui->check, isBusy(st.state) ? FALSE : TRUE);
}

void refreshUi(bool rebuildLists) {
    if (!g_ui) return;
    SharedState st;
    {
        std::lock_guard<std::mutex> lock(g_ui->mtx);
        st = g_ui->shared;
    }

    std::string verText;
    if (st.installedVersion.empty()) verText = "Installed: (not installed)";
    else verText = "Installed: " + st.installedVersion;
    if (!st.latestVersion.empty()) verText += "   |   Latest: " + st.latestVersion;
    if (st.hasFeed && !st.feed.source.empty()) verText += "   |   " + st.feed.source;
    SetWindowTextW(g_ui->versions, toWide(verText).c_str());

    std::string statusText;
    switch (st.state) {
        case UiState::Checking: statusText = "Checking for updates..."; break;
        case UiState::UpdateAvailable:
            if (st.installedPresent)
                statusText = "Update available: " + st.installedVersion + " -> " + st.latestVersion;
            else
                statusText = "Ready to install Angels95 " + st.latestVersion;
            break;
        case UiState::Downloading:
        case UiState::Verifying:
        case UiState::Extracting:
        case UiState::Applying: {
            statusText = st.progress.message;
            if ((st.state == UiState::Downloading || st.state == UiState::Extracting) &&
                st.progress.total > 0) {
                int pct = (int)((st.progress.done * 100) / st.progress.total);
                if (pct > 100) pct = 100;
                char buf[64];
                std::snprintf(buf, sizeof(buf), "  %d%% (%s / %s)", pct,
                              formatBytes(st.progress.done).c_str(),
                              formatBytes(st.progress.total).c_str());
                statusText += buf;
            } else if (st.state == UiState::Downloading && st.progress.done > 0) {
                statusText += " " + formatBytes(st.progress.done);
            }
            break;
        }
        case UiState::UpToDate:
            if (st.appliedThisSession)
                statusText = "Updated to " + st.installedVersion + ". Ready to play.";
            else
                statusText = "Up to date (" + st.installedVersion + ").";
            break;
        case UiState::Error:
            statusText = "Error: " + st.error;
            break;
    }
    setStatusText(statusText);
    updateProgressControls(st);
    updateActionButton(st);

    if (rebuildLists && st.hasFeed && st.feedGeneration != g_ui->lastFeedGeneration) {
        g_ui->lastFeedGeneration = st.feedGeneration;
        // Patch notes release list.
        SendMessageW(g_ui->releaseList, LB_RESETCONTENT, 0, 0);
        for (const auto& r : st.feed.releases) {
            std::string line = r.version;
            if (!r.publishedAt.empty()) line += "  (" + shortDate(r.publishedAt) + ")";
            SendMessageW(g_ui->releaseList, LB_ADDSTRING, 0, (LPARAM)toWide(line).c_str());
        }
        if (!st.feed.releases.empty()) {
            SendMessageW(g_ui->releaseList, LB_SETCURSEL, 0, 0);
            std::string notes = prettifyMarkdown(st.feed.releases[0].notes);
            if (notes.empty()) notes = "(no release notes published for this build)";
            SetWindowTextW(g_ui->releaseText, toWide(normalizeNewlines(notes)).c_str());
        } else {
            SetWindowTextW(g_ui->releaseText, L"(no releases available)");
        }

        // News list.
        SendMessageW(g_ui->newsList, LB_RESETCONTENT, 0, 0);
        if (st.feed.news.empty()) {
            std::string line = st.feed.newsError.empty()
                ? "(no news available)"
                : ("(news unavailable: " + st.feed.newsError + ")");
            SendMessageW(g_ui->newsList, LB_ADDSTRING, 0, (LPARAM)toWide(line).c_str());
        } else {
            for (const auto& n : st.feed.news) {
                std::string line;
                if (!n.date.empty()) line += shortDate(n.date) + "  ";
                if (!n.tag.empty()) line += "[" + n.tag + "] ";
                line += n.title;
                if (!n.author.empty()) line += "  - " + n.author;
                if (n.replies > 0) line += "  (" + std::to_string(n.replies) + " replies)";
                SendMessageW(g_ui->newsList, LB_ADDSTRING, 0, (LPARAM)toWide(line).c_str());
            }
            SendMessageW(g_ui->newsList, LB_SETCURSEL, 0, 0);
        }
    }
}

void postProgress(const UpdateProgress& p) {
    if (!g_ui) return;
    {
        std::lock_guard<std::mutex> lock(g_ui->mtx);
        g_ui->shared.progress = p;
        g_ui->shared.state = busyStateForProgress(p);
    }
    uint64_t now = (uint64_t)GetTickCount64();
    bool force = (p.stage == UpdateProgress::Verifying || p.stage == UpdateProgress::Applying ||
                  p.done == p.total);
    if (force || now - g_ui->lastProgressPostMs >= 80) {
        g_ui->lastProgressPostMs = now;
        HWND hwnd = g_ui->hwnd;
        if (hwnd) PostMessageW(hwnd, WM_APP_PROGRESS, 0, 0);
    }
}

void runCheckAndMaybeUpdate(HWND hwnd) {
    GuiContext* ui = g_ui;
    if (!ui) return;
    PatcherConfig cfg = ui->cfg;
    bool autoUpdate = ui->autoUpdate;
    bool startWithUpdate = ui->startWithUpdate;
    ui->startWithUpdate = false;

    UpdateFeed feed;
    std::string err;
    HttpCancel cancelFn = [ui]() { return ui->cancel.load(); };
    bool ok = fetchFeed(cfg, feed, true, err, cancelFn);
    if (ui->cancel.load()) return;

    bool available = false;
    std::string installed;
    bool installedPresent = false;
    {
        installed = readInstalledVersion(ui->root);
        installedPresent = !findGameExecutable(ui->root).empty();
        available = ok && isUpdateAvailable(installed, feed.latest.version);
        std::lock_guard<std::mutex> lock(ui->mtx);
        ui->shared.feed = feed;
        ui->shared.hasFeed = ok;
        ui->shared.feedGeneration++;
        ui->shared.installedVersion = installed;
        ui->shared.installedPresent = installedPresent;
        ui->shared.latestVersion = ok ? feed.latest.version : std::string();
        ui->shared.updateAvailable = available;
        ui->shared.error = ok ? std::string() : err;
        ui->shared.appliedThisSession = false;
        if (!ok) {
            ui->shared.state = UiState::Error;
            ui->shared.progress = UpdateProgress{UpdateProgress::Failed, 0, 0, err};
        } else if (available) {
            ui->shared.state = UiState::UpdateAvailable;
            ui->shared.progress = UpdateProgress{
                UpdateProgress::Checking, 0, 0,
                installedPresent ? ("Update available: " + installed + " -> " + feed.latest.version)
                                 : ("Install Angels95 " + feed.latest.version)};
        } else {
            ui->shared.state = UiState::UpToDate;
            ui->shared.progress = UpdateProgress{UpdateProgress::Done, 1, 1, "Up to date"};
        }
    }
    PostMessageW(hwnd, WM_APP_STATE, 0, 0);

    if (ok && available && (autoUpdate || startWithUpdate)) {
        if (ui->cancel.load()) return;
        const ReleaseAsset* asset = pickAsset(feed.latest, cfg.platform);
        if (!asset) {
            std::lock_guard<std::mutex> lock(ui->mtx);
            ui->shared.state = UiState::Error;
            ui->shared.error = "release " + feed.latest.version + " has no bundle for " + cfg.platform;
            ui->shared.progress = UpdateProgress{UpdateProgress::Failed, 0, 0, ui->shared.error};
            PostMessageW(hwnd, WM_APP_STATE, 0, 0);
            return;
        }
        ReleaseAsset assetCopy = *asset;
        ReleaseInfo releaseCopy = feed.latest;
        std::string applyErr;
        bool applied = applyUpdate(ui->root, releaseCopy, assetCopy,
                                   [](const UpdateProgress& p) { postProgress(p); },
                                   cancelFn, applyErr);
        if (ui->cancel.load()) return;
        std::lock_guard<std::mutex> lock(ui->mtx);
        if (applied) {
            ui->shared.installedVersion = readInstalledVersion(ui->root);
            ui->shared.installedPresent = !findGameExecutable(ui->root).empty();
            ui->shared.updateAvailable = false;
            ui->shared.state = UiState::UpToDate;
            ui->shared.appliedThisSession = true;
            ui->shared.progress = UpdateProgress{UpdateProgress::Done, 1, 1,
                                                 "Updated to " + releaseCopy.version};
        } else {
            ui->shared.state = UiState::Error;
            ui->shared.error = applyErr.empty() ? "update failed" : applyErr;
            ui->shared.progress = UpdateProgress{UpdateProgress::Failed, 0, 0, ui->shared.error};
        }
        PostMessageW(hwnd, WM_APP_STATE, 0, 0);
    }
}

void startCheck(HWND hwnd, bool autoUpdate) {
    GuiContext* ui = g_ui;
    if (!ui) return;
    if (ui->worker.joinable()) {
        if (isBusy(UiState::Checking)) {
            // Only join a finished worker; busy is guarded by the UI.
        }
        ui->worker.join();
    }
    ui->cancel.store(false);
    ui->autoUpdate = autoUpdate;
    {
        std::lock_guard<std::mutex> lock(ui->mtx);
        ui->shared.state = UiState::Checking;
        ui->shared.error.clear();
        ui->shared.progress = UpdateProgress{UpdateProgress::Checking, 0, 0, "Checking for updates..."};
    }
    refreshUi(false);
    ui->worker = std::thread([hwnd]() { runCheckAndMaybeUpdate(hwnd); });
}

void startApply(HWND hwnd) {
    GuiContext* ui = g_ui;
    if (!ui) return;
    if (ui->worker.joinable()) ui->worker.join();
    ui->cancel.store(false);
    ReleaseInfo release;
    ReleaseAsset asset;
    PatcherConfig cfg = ui->cfg;
    {
        std::lock_guard<std::mutex> lock(ui->mtx);
        release = ui->shared.feed.latest;
        const ReleaseAsset* a = pickAsset(release, cfg.platform);
        if (!a) {
            ui->shared.state = UiState::Error;
            ui->shared.error = "release " + release.version + " has no bundle for " + cfg.platform;
            ui->shared.progress = UpdateProgress{UpdateProgress::Failed, 0, 0, ui->shared.error};
            refreshUi(false);
            return;
        }
        asset = *a;
        ui->shared.state = UiState::Downloading;
        ui->shared.progress = UpdateProgress{UpdateProgress::Downloading, 0, asset.size,
                                             "Downloading " + release.version + "..."};
    }
    refreshUi(false);
    std::string root = ui->root;
    ui->worker = std::thread([hwnd, root, release, asset]() {
        GuiContext* ctx = g_ui;
        if (!ctx) return;
        HttpCancel cancelFn = [ctx]() { return ctx->cancel.load(); };
        std::string err;
        bool ok = applyUpdate(root, release, asset,
                              [](const UpdateProgress& p) { postProgress(p); }, cancelFn, err);
        if (ctx->cancel.load()) return;
        {
            std::lock_guard<std::mutex> lock(ctx->mtx);
            if (ok) {
                ctx->shared.installedVersion = readInstalledVersion(root);
                ctx->shared.installedPresent = !findGameExecutable(root).empty();
                ctx->shared.updateAvailable = false;
                ctx->shared.state = UiState::UpToDate;
                ctx->shared.appliedThisSession = true;
                ctx->shared.progress = UpdateProgress{UpdateProgress::Done, 1, 1,
                                                      "Updated to " + release.version};
            } else {
                ctx->shared.state = UiState::Error;
                ctx->shared.error = err.empty() ? "update failed" : err;
                ctx->shared.progress = UpdateProgress{UpdateProgress::Failed, 0, 0, ctx->shared.error};
            }
        }
        PostMessageW(hwnd, WM_APP_STATE, 0, 0);
    });
}

void showTab(GuiContext* ui, int tab) {
    ui->activeTab = tab;
    int show = SW_HIDE;
    (void)show;
    BOOL showNotes = tab == 0;
    ShowWindow(ui->releaseList, showNotes ? SW_SHOW : SW_HIDE);
    ShowWindow(ui->releaseText, showNotes ? SW_SHOW : SW_HIDE);
    ShowWindow(ui->newsList, showNotes ? SW_HIDE : SW_SHOW);
    ShowWindow(ui->newsOpen, showNotes ? SW_HIDE : SW_SHOW);
    ShowWindow(ui->newsHint, showNotes ? SW_HIDE : SW_SHOW);
}

void showSelectedRelease() {
    GuiContext* ui = g_ui;
    if (!ui) return;
    LRESULT sel = SendMessageW(ui->releaseList, LB_GETCURSEL, 0, 0);
    if (sel == LB_ERR) return;
    UpdateFeed feed;
    {
        std::lock_guard<std::mutex> lock(ui->mtx);
        feed = ui->shared.feed;
    }
    if ((size_t)sel >= feed.releases.size()) return;
    std::string notes = prettifyMarkdown(feed.releases[(size_t)sel].notes);
    if (notes.empty()) notes = "(no release notes published for this build)";
    SetWindowTextW(ui->releaseText, toWide(normalizeNewlines(notes)).c_str());
}

void openSelectedNews() {
    GuiContext* ui = g_ui;
    if (!ui) return;
    LRESULT sel = SendMessageW(ui->newsList, LB_GETCURSEL, 0, 0);
    if (sel == LB_ERR) return;
    std::string url;
    {
        std::lock_guard<std::mutex> lock(ui->mtx);
        if ((size_t)sel < ui->shared.feed.news.size()) url = ui->shared.feed.news[(size_t)sel].url;
    }
    if (!url.empty()) openUrl(url);
}

void launchGameFromGui(HWND hwnd) {
    GuiContext* ui = g_ui;
    if (!ui) return;
    std::string exe = findGameExecutable(ui->root);
    std::string err;
    if (exe.empty()) {
        MessageBoxW(hwnd, L"Angels95 is not installed yet.\nRun the update first.", L"Angels95 Patcher",
                    MB_OK | MB_ICONWARNING);
        return;
    }
    if (!launchDetached(exe, ui->gameArgs, ui->root, err)) {
        MessageBoxW(hwnd, toWide(err).c_str(), L"Angels95 Patcher", MB_OK | MB_ICONERROR);
        return;
    }
    DestroyWindow(hwnd);
}

HWND makeControl(GuiContext* ui, LPCWSTR cls, LPCWSTR text, DWORD style, DWORD exStyle, int x, int y,
                 int w, int h, int id, HFONT font, bool visible = true) {
    HWND hwnd = CreateWindowExW(exStyle, cls, text, style | WS_CHILD | (visible ? WS_VISIBLE : 0), x,
                                y, w, h, ui->hwnd, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    if (hwnd && font) SendMessageW(hwnd, WM_SETFONT, (WPARAM)font, TRUE);
    return hwnd;
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    GuiContext* ui = g_ui;
    switch (msg) {
        case WM_CREATE: {
            if (!ui) return -1;
            ui->hwnd = hwnd;
            ui->fontNormal = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                         OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                         DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            ui->fontTitle = CreateFontW(-30, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                        DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            ui->fontButton = CreateFontW(-20, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                         OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                         DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            ui->fontSmall = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                        DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            if (!ui->fontNormal) ui->fontNormal = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
            if (!ui->fontTitle) ui->fontTitle = ui->fontNormal;
            if (!ui->fontButton) ui->fontButton = ui->fontNormal;
            if (!ui->fontSmall) ui->fontSmall = ui->fontNormal;

            ui->title = makeControl(ui, L"STATIC", L"ANGELS95", WS_VISIBLE, 0, 20, 10, 500, 40,
                                    IDC_TITLE, ui->fontTitle);
            ui->versions = makeControl(ui, L"STATIC", L"Installed: ...", WS_VISIBLE, 0, 20, 54, 900, 20,
                                       IDC_VERSIONS, ui->fontNormal);
            ui->action = makeControl(ui, L"BUTTON", L"CHECKING...",
                                     WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON | BS_CENTER | BS_VCENTER,
                                     0, 20, 80, 220, 46, IDC_ACTION, ui->fontButton);
            ui->check = makeControl(ui, L"BUTTON", L"Check for Updates",
                                    WS_VISIBLE | WS_TABSTOP, 0, 252, 89, 150, 28, IDC_CHECK, ui->fontNormal);
            ui->forum = makeControl(ui, L"BUTTON", L"Forum", WS_VISIBLE | WS_TABSTOP, 0, 412, 89, 80, 28,
                                    IDC_FORUM, ui->fontNormal);
            ui->github = makeControl(ui, L"BUTTON", L"GitHub", WS_VISIBLE | WS_TABSTOP, 0, 500, 89, 80, 28,
                                     IDC_GITHUB, ui->fontNormal);
            ui->folder = makeControl(ui, L"BUTTON", L"Folder", WS_VISIBLE | WS_TABSTOP, 0, 588, 89, 80, 28,
                                     IDC_FOLDER, ui->fontNormal);
            ui->status = makeControl(ui, L"STATIC", L"Checking for updates...",
                                     WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS, 0, 20, 134, 900, 20, IDC_STATUS,
                                     ui->fontNormal);
            ui->progress = makeControl(ui, PROGRESS_CLASSW, L"", WS_VISIBLE, 0, 20, 158, 900, 18,
                                       IDC_PROGRESS, ui->fontNormal);
            SendMessageW(ui->progress, PBM_SETRANGE32, 0, 1000);

            ui->tabs = makeControl(ui, WC_TABCONTROLW, L"", WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP, 0, 20,
                                   184, 900, 436, IDC_TABS, ui->fontNormal);
            TCITEMW tci{};
            tci.mask = TCIF_TEXT;
            wchar_t tab0[] = L"Patch Notes";
            wchar_t tab1[] = L"News";
            tci.pszText = tab0;
            SendMessageW(ui->tabs, TCM_INSERTITEMW, 0, (LPARAM)&tci);
            tci.pszText = tab1;
            SendMessageW(ui->tabs, TCM_INSERTITEMW, 1, (LPARAM)&tci);

            ui->releaseList = makeControl(ui, L"LISTBOX", L"",
                                          WS_VISIBLE | WS_VSCROLL | WS_BORDER | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                                          WS_EX_CLIENTEDGE, 34, 218, 220, 386, IDC_RELEASE_LIST, ui->fontNormal);
            ui->releaseText = makeControl(ui, L"EDIT", L"",
                                          WS_VISIBLE | WS_VSCROLL | WS_BORDER | ES_MULTILINE | ES_READONLY |
                                              ES_AUTOVSCROLL | ES_LEFT | ES_NOHIDESEL,
                                          WS_EX_CLIENTEDGE, 264, 218, 642, 386, IDC_RELEASE_TEXT, ui->fontNormal);
            ui->newsList = makeControl(ui, L"LISTBOX", L"",
                                       WS_VSCROLL | WS_BORDER | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, WS_EX_CLIENTEDGE,
                                       34, 218, 872, 320, IDC_NEWS_LIST, ui->fontNormal, false);
            ui->newsOpen = makeControl(ui, L"BUTTON", L"Open Selected Thread", WS_TABSTOP, 0, 34, 548, 190,
                                       28, IDC_NEWS_OPEN, ui->fontNormal, false);
            ui->newsHint = makeControl(ui, L"STATIC", L"Double-click a thread to open it in your browser.",
                                       SS_LEFT, 0, 240, 554, 500, 20, IDC_NEWS_HINT, ui->fontSmall, false);
            showTab(ui, 0);
            PostMessageW(hwnd, WM_APP_START, 0, 0);
            return 0;
        }
        case WM_APP_START: {
            if (ui) startCheck(hwnd, ui->autoUpdate);
            return 0;
        }
        case WM_APP_STATE: {
            refreshUi(true);
            return 0;
        }
        case WM_APP_PROGRESS: {
            refreshUi(false);
            return 0;
        }
        case WM_COMMAND: {
            if (!ui) break;
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);
            if (id == IDC_ACTION && code == BN_CLICKED) {
                SharedState st;
                {
                    std::lock_guard<std::mutex> lock(ui->mtx);
                    st.state = ui->shared.state;
                    st.installedPresent = ui->shared.installedPresent;
                }
                if (st.state == UiState::UpdateAvailable) startApply(hwnd);
                else if (st.state == UiState::UpToDate) {
                    if (st.installedPresent) launchGameFromGui(hwnd);
                    else startCheck(hwnd, ui->autoUpdate);
                } else if (st.state == UiState::Error) {
                    startCheck(hwnd, ui->autoUpdate);
                }
            } else if (id == IDC_CHECK && code == BN_CLICKED) {
                SharedState st;
                {
                    std::lock_guard<std::mutex> lock(ui->mtx);
                    st.state = ui->shared.state;
                }
                if (!isBusy(st.state)) startCheck(hwnd, ui->autoUpdate);
            } else if (id == IDC_FORUM && code == BN_CLICKED) {
                openUrl(ui->cfg.websiteBase);
            } else if (id == IDC_GITHUB && code == BN_CLICKED) {
                openUrl("https://github.com/TribeWarez/Angels-95");
            } else if (id == IDC_FOLDER && code == BN_CLICKED) {
                openFolder(ui->root);
            } else if (id == IDC_NEWS_OPEN && code == BN_CLICKED) {
                openSelectedNews();
            } else if (id == IDC_RELEASE_LIST && code == LBN_SELCHANGE) {
                showSelectedRelease();
            } else if (id == IDC_NEWS_LIST && code == LBN_DBLCLK) {
                openSelectedNews();
            }
            return 0;
        }
        case WM_NOTIFY: {
            if (!ui) break;
            NMHDR* nm = (NMHDR*)lParam;
            if (nm && nm->hwndFrom == ui->tabs && nm->code == TCN_SELCHANGE) {
                int sel = TabCtrl_GetCurSel(ui->tabs);
                if (sel != ui->activeTab) showTab(ui, sel);
            }
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            HDC hdc = (HDC)wParam;
            SetBkMode(hdc, TRANSPARENT);
            return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
        }
        case WM_CLOSE: {
            if (ui) {
                ui->cancel.store(true);
                if (ui->worker.joinable()) ui->worker.join();
            }
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_DESTROY: {
            if (ui) {
                ui->cancel.store(true);
                if (ui->worker.joinable()) ui->worker.join();
                if (ui->fontNormal) DeleteObject(ui->fontNormal);
                if (ui->fontTitle) DeleteObject(ui->fontTitle);
                if (ui->fontButton) DeleteObject(ui->fontButton);
                if (ui->fontSmall) DeleteObject(ui->fontSmall);
            }
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int runGui(const std::string& installRoot,
           const PatcherConfig& cfg,
           bool autoUpdate,
           bool startWithUpdate,
           const std::vector<std::string>& gameArgs) {
    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS | ICC_TAB_CLASSES | ICC_WIN95_CLASSES;
    InitCommonControlsEx(&icc);

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
    wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"Angels95PatcherWindow";
    if (!RegisterClassExW(&wc)) return 1;

    GuiContext ctx;
    ctx.root = installRoot;
    ctx.cfg = cfg;
    ctx.autoUpdate = autoUpdate;
    ctx.startWithUpdate = startWithUpdate;
    ctx.gameArgs = gameArgs;
    ctx.shared.progress = UpdateProgress{UpdateProgress::Checking, 0, 0, "Checking for updates..."};
    g_ui = &ctx;

    RECT rc{0, 0, 940, 640};
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRectEx(&rc, style, FALSE, 0);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Angels95 Patcher", style, x, y, w, h, nullptr,
                                nullptr, hInst, nullptr);
    if (!hwnd) {
        g_ui = nullptr;
        return 1;
    }
    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (ctx.worker.joinable()) ctx.worker.join();
    g_ui = nullptr;
    return 0;
}

} // namespace patcher

#endif // _WIN32
