#ifdef _WIN32

#include "core.hpp"
#include "http.hpp"
#include "platform.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <initializer_list>
#include <memory>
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
#include <windowsx.h>
#include <objbase.h>
#include <objidl.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <shlobj.h>

using namespace Gdiplus;

namespace patcher {

namespace {

// ---------------------------------------------------------------------------
// Palette - kept in step with https://angels95.tribewarez.com css/win95.css
// (retro Windows 95 / cyber-goth: silver bevels, teal/cyan/green terminal,
//  navy-black desktop with a cyan grid and an amber/blood accent palette).
// ---------------------------------------------------------------------------
inline Color col(int r, int g, int b, int a = 255) {
    return Color((BYTE)a, (BYTE)r, (BYTE)g, (BYTE)b);
}
inline Color CTeal()   { return col(0, 229, 255); }
inline Color CCyan()   { return col(0, 255, 208); }
inline Color CGreen()  { return col(0, 255, 136); }
inline Color CBlood()  { return col(255, 32, 64); }
inline Color CAmber()  { return col(255, 208, 0); }
inline Color CSilver() { return col(192, 192, 192); }
inline Color CHi()     { return col(255, 255, 255); }
inline Color CLo()     { return col(64, 64, 64); }
inline Color CBlack()  { return col(0, 0, 0); }
inline Color CDark()   { return col(10, 10, 18); }
inline Color CTerm()   { return col(0, 16, 20); }
inline Color CLine()   { return col(6, 70, 90); }
inline Color CText()   { return col(176, 224, 230); }
inline Color CTextMid(){ return col(143, 216, 232); }
inline Color CMuted()  { return col(64, 152, 170); }
inline Color CDim()    { return col(38, 112, 128); }
inline Color CPanel()  { return col(3, 10, 14); }
inline Color CPanel2() { return col(2, 16, 20); }

constexpr int kReleaseRowH = 34;
constexpr int kNewsRowH = 58;
constexpr int kTaskbarH = 36;

// ---------------------------------------------------------------------------
// Basic structs
// ---------------------------------------------------------------------------
struct RectI {
    int x = 0, y = 0, w = 0, h = 0;
    int right() const { return x + w; }
    int bottom() const { return y + h; }
    bool contains(int px, int py) const {
        return px >= x && px < x + w && py >= y && py < y + h;
    }
};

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

enum ControlId {
    ID_NONE = 0,
    ID_ACTION = 100,
    ID_CHECK,
    ID_FORUM,
    ID_GITHUB,
    ID_FOLDER,
    ID_TAB_NOTES,
    ID_TAB_NEWS,
    ID_TITLE_MIN,
    ID_TITLE_MAX,
    ID_TITLE_CLOSE,
    ID_TASK_START,
    ID_TASK_BTN,
    ID_NEWS_OPEN,
    ID_SETTINGS_BTN,
    ID_SETTINGS_FIELD,
    ID_SETTINGS_CLOSE,
    ID_SETTINGS_BROWSE,
    ID_SETTINGS_DEFAULT,
    ID_SETTINGS_SAVE,
    ID_SETTINGS_CANCEL,
    ID_START_CHECK = 200,
    ID_START_FORUM,
    ID_START_GITHUB,
    ID_START_FOLDER,
    ID_START_SETTINGS,
    ID_START_EXIT,
};

enum class CaptureKind { None, Button, Scroll };

struct ScrollView {
    RectI area;
    int offset = 0;
    int contentH = 0;
    int pageH = 0;
    bool visible = false;
    int step = 48;
};

struct SBarGeom {
    bool visible = false;
    RectI track, up, down, thumb;
};

struct HitInfo {
    int id = 0;
    int row = -1;       // list row under the cursor (release/news)
    int scrollView = 0; // 1 release, 2 notes, 3 news
    int scrollPart = 0; // 1 up, 2 down, 3 track, 4 thumb
};

struct Textures {
    Bitmap* blueTL = nullptr;
    Bitmap* blueT = nullptr;
    Bitmap* blueTR = nullptr;
    Bitmap* blueL = nullptr;
    Bitmap* blueR = nullptr;
    Bitmap* blueBL = nullptr;
    Bitmap* blueB = nullptr;
    Bitmap* blueBR = nullptr;
    Bitmap* blueArea = nullptr;
    Bitmap* blueLine = nullptr;
    Bitmap* blueButton = nullptr;
    Bitmap* goldButton = nullptr;
    Bitmap* blueBarL = nullptr;
    Bitmap* blueBarTile = nullptr;
    Bitmap* activeFrame = nullptr;
    Bitmap* tempBg = nullptr;
    Bitmap* moonBg = nullptr;   // embedded key art (RCDATA 2, assets/patcher_bg.jpg) - fallback when no slides load
    // Background slideshow: map previews compiled in as RCDATA 3.. (assets/slide_*.jpg), crossfaded in order.
    static constexpr int kMaxSlides = 3;
    Bitmap* slides[kMaxSlides] = {};
    const wchar_t* slideNames[kMaxSlides] = {};
    int slideCount = 0;
    Bitmap* checked = nullptr;
    Bitmap* unchecked = nullptr;
    bool any() const { return blueTL != nullptr || blueButton != nullptr || tempBg != nullptr || moonBg != nullptr || slideCount > 0; }
    bool hasFrame() const {
        return blueTL && blueT && blueTR && blueL && blueR && blueBL && blueB && blueBR;
    }
};

enum DocStyle {
    DS_Normal = 0,
    DS_H1,
    DS_H2,
    DS_H3,
    DS_Bullet,
    DS_Code,
    DS_Quote,
    DS_Divider,
    DS_Spacer,
    DS_Muted,
};

struct DocLine {
    std::wstring text;
    int style = DS_Normal;
    int lineH = 18;
    int indent = 0;
    bool bullet = false;
};

struct NotesDoc {
    std::vector<DocLine> lines;
    int totalH = 0;
};

struct Fonts {
    FontFamily* famUi = nullptr;
    FontFamily* famTitle = nullptr;
    FontFamily* famMono = nullptr;
    Font* titleBig = nullptr;
    Font* subtitle = nullptr;
    Font* chipLabel = nullptr;
    Font* chipValue = nullptr;
    Font* primary = nullptr;
    Font* secondary = nullptr;
    Font* tab = nullptr;
    Font* termHeader = nullptr;
    Font* termLine = nullptr;
    Font* termDetail = nullptr;
    Font* listHeader = nullptr;
    Font* listVersion = nullptr;
    Font* listDate = nullptr;
    Font* newsTitle = nullptr;
    Font* newsMeta = nullptr;
    Font* newsTag = nullptr;
    Font* notesBody = nullptr;
    Font* notesH1 = nullptr;
    Font* notesH2 = nullptr;
    Font* notesH3 = nullptr;
    Font* notesCode = nullptr;
    Font* notesQuote = nullptr;
    Font* small = nullptr;
    Font* hint = nullptr;
    Font* clock = nullptr;
    Font* startItem = nullptr;
    Font* startTitle = nullptr;
    Font* startHead = nullptr;
    Font* taskTitle = nullptr;
    Font* taskStart = nullptr;
    Font* input = nullptr;
};

struct GuiContext {
    HWND hwnd = nullptr;
    int clientW = 1100;
    int clientH = 720;
    int mouseX = -1;
    int mouseY = -1;
    bool mouseInside = false;
    bool trackingMouse = false;
    bool startMenuOpen = false;
    int startMenuHover = -1;
    int hoverId = 0;
    int hoverReleaseRow = -1;
    int hoverNewsRow = -1;
    int hoverScrollPart = 0;
    int hoverScrollView = 0;
    int pressedId = 0;
    CaptureKind captureKind = CaptureKind::None;

    // Scrollbar drag state.
    int dragView = 0;
    int dragStartY = 0;
    int dragStartOffset = 0;
    double dragRatio = 0.0;

    // Settings modal state.
    bool settingsOpen = false;
    bool settingsFirstRun = false;
    bool deferredStartCheck = false;
    bool allowFirstRunSetup = true;
    int lastCaretBlink = -1;
    std::wstring settingsPath;
    size_t settingsCaret = 0;
    std::string settingsError;

    // Layout rectangles (computed from client size).
    RectI taskbarRect, startRect, taskBtnRect, clockRect;
    RectI startMenuRect, startMenuItem[6];
    RectI winRect, titleRect, bodyRect;
    RectI titleBtn[3]; // min, max, close
    RectI contentRect, heroRect, termRect, progressRect;
    RectI actionRect, checkRect, forumRect, githubRect, folderRect;
    RectI tabsRect, tabRect[2], settingsBtnRect;
    RectI panelRect, innerRect;
    RectI releaseBox, releaseHeaderRect, releaseArea, notesArea;
    RectI newsArea, newsOpenRect;
    RectI startBtnRect;
    RectI settingsRect, settingsTitleRect, settingsBodyRect, settingsInnerRect;
    RectI settingsCloseRect, settingsFieldRect, settingsBrowseRect;
    RectI settingsDefaultRect, settingsSaveRect, settingsCancelRect;

    bool maximized = false;
    RECT restoreRect{};
    int lastClockSecond = -1;
    bool docDirty = true;

    // Background slideshow clock (see slideState). slideTimerOn: the 33 ms fade timer (id 2) is running.
    ULONGLONG slideEpoch = 0;
    int lastSlideIndex = -1;
    bool slideTimerOn = false;

    ScrollView relSv, notesSv, newsSv;
    NotesDoc doc;

    Textures tex;
    Fonts fonts;

    Bitmap* back = nullptr;
    int backW = 0;
    int backH = 0;

    std::string root;
    PatcherConfig cfg;
    bool autoUpdate = true;
    bool startWithUpdate = false;
    std::vector<std::string> gameArgs;

    int activeTab = 0;
    int selectedRelease = 0;
    int selectedNews = 0;
    uint64_t lastFeedGeneration = 0;
    uint64_t lastProgressPostMs = 0;
    std::mutex mtx;
    SharedState shared;
    std::thread worker;
    std::atomic<bool> cancel{false};
};

GuiContext* g_ui = nullptr;
StringFormat* g_sfTypo = nullptr;

// ---------------------------------------------------------------------------
// Text / UTF-8 helpers
// ---------------------------------------------------------------------------
std::wstring toWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n);
    return out;
}

std::string wideToUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr,
                                nullptr);
    if (n <= 0) return {};
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n, nullptr, nullptr);
    return out;
}

std::string shortDate(const std::string& s) {
    if (s.size() >= 10) return s.substr(0, 10);
    return s;
}

float textWidth(Graphics& g, const std::wstring& s, Font* f) {
    if (s.empty() || !f) return 0.0f;
    RectF layout(0, 0, 100000.0f, 100000.0f);
    RectF bound(0, 0, 0, 0);
    g.MeasureString(s.c_str(), (INT)s.size(), f, layout, g_sfTypo, &bound);
    return bound.Width;
}

void drawText(Graphics& g, const std::wstring& s, Font* f, float x, float y, Color c) {
    if (s.empty() || !f) return;
    SolidBrush brush(c);
    g.DrawString(s.c_str(), (INT)s.size(), f, PointF(x, y), g_sfTypo, &brush);
}

float drawSpacedText(Graphics& g, const std::wstring& s, Font* f, float x, float y, Color c,
                     float spacing) {
    SolidBrush brush(c);
    float cx = x;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L' ') {
            cx += textWidth(g, L" ", f) + spacing;
            continue;
        }
        std::wstring one(1, s[i]);
        g.DrawString(one.c_str(), 1, f, PointF(cx, y), g_sfTypo, &brush);
        cx += textWidth(g, one, f) + spacing;
    }
    return cx;
}

void drawTextCentered(Graphics& g, const std::wstring& s, Font* f, const RectI& r, Color c,
                      float dy = 0.0f) {
    if (s.empty() || !f) return;
    float tw = textWidth(g, s, f);
    float th = f->GetHeight(&g);
    float x = (float)r.x + ((float)r.w - tw) * 0.5f;
    float y = (float)r.y + ((float)r.h - th) * 0.5f + dy;
    drawText(g, s, f, x, y, c);
}

void drawTextRight(Graphics& g, const std::wstring& s, Font* f, const RectI& r, Color c,
                   int rightPad = 0) {
    if (s.empty() || !f) return;
    float tw = textWidth(g, s, f);
    float th = f->GetHeight(&g);
    float x = (float)(r.right() - rightPad) - tw;
    float y = (float)r.y + ((float)r.h - th) * 0.5f;
    drawText(g, s, f, x, y, c);
}

std::wstring ellipsize(Graphics& g, const std::wstring& s, Font* f, float maxW) {
    if (maxW <= 0.0f) return {};
    if (textWidth(g, s, f) <= maxW) return s;
    const std::wstring dots = L"...";
    if (textWidth(g, dots, f) >= maxW) return {};
    size_t lo = 0, hi = s.size();
    while (lo < hi) {
        size_t mid = (lo + hi + 1) / 2;
        if (textWidth(g, s.substr(0, mid) + dots, f) <= maxW)
            lo = mid;
        else
            hi = mid - 1;
    }
    return s.substr(0, lo) + dots;
}

std::vector<std::wstring> splitWords(const std::wstring& s) {
    std::vector<std::wstring> words;
    std::wstring cur;
    for (wchar_t ch : s) {
        if (ch == L' ' || ch == L'\t') {
            if (!cur.empty()) {
                words.push_back(cur);
                cur.clear();
            }
        } else if (ch >= 32) {
            cur.push_back(ch);
        }
    }
    if (!cur.empty()) words.push_back(cur);
    return words;
}

std::vector<std::wstring> wrapWords(Graphics& g, const std::wstring& text, Font* f, float maxW) {
    std::vector<std::wstring> out;
    if (!f || maxW < 8.0f) maxW = 8.0f;
    std::vector<std::wstring> words = splitWords(text);
    if (words.empty()) return out;
    std::wstring cur;
    auto pushLongWord = [&](const std::wstring& word) {
        std::wstring chunk;
        for (wchar_t ch : word) {
            std::wstring cand = chunk;
            cand.push_back(ch);
            if (!chunk.empty() && textWidth(g, cand, f) > maxW) {
                out.push_back(chunk);
                chunk.clear();
            }
            chunk.push_back(ch);
        }
        cur = chunk;
    };
    for (const auto& word : words) {
        if (cur.empty()) {
            if (textWidth(g, word, f) <= maxW) {
                cur = word;
            } else {
                pushLongWord(word);
            }
        } else {
            std::wstring cand = cur + L" " + word;
            if (textWidth(g, cand, f) <= maxW) {
                cur = std::move(cand);
            } else {
                out.push_back(cur);
                cur.clear();
                if (textWidth(g, word, f) <= maxW)
                    cur = word;
                else
                    pushLongWord(word);
            }
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

std::wstring decodeEntities(std::wstring s) {
    struct Ent { const wchar_t* from; const wchar_t* to; };
    static const Ent ents[] = {
        {L"&amp;", L"&"}, {L"&lt;", L"<"}, {L"&gt;", L">"},
        {L"&quot;", L"\""}, {L"&#39;", L"'"}, {L"&nbsp;", L" "},
    };
    for (const auto& e : ents) {
        size_t pos = 0;
        size_t fl = std::wcslen(e.from);
        while ((pos = s.find(e.from, pos)) != std::wstring::npos) {
            s.replace(pos, fl, e.to);
            pos += std::wcslen(e.to);
        }
    }
    return s;
}

std::wstring cleanInlineMarkdown(const std::wstring& in) {
    std::wstring out;
    out.reserve(in.size());
    size_t i = 0;
    while (i < in.size()) {
        wchar_t c = in[i];
        if (c == L'*' && i + 1 < in.size() && in[i + 1] == L'*') {
            i += 2;
            continue;
        }
        if (c == L'_' && i + 1 < in.size() && in[i + 1] == L'_') {
            i += 2;
            continue;
        }
        if (c == L'`') {
            ++i;
            continue;
        }
        if (c == L'~' && i + 1 < in.size() && in[i + 1] == L'~') {
            i += 2;
            continue;
        }
        if (c == L'[') {
            size_t close = in.find(L']', i + 1);
            if (close != std::wstring::npos && close + 1 < in.size() && in[close + 1] == L'(') {
                size_t endp = in.find(L')', close + 2);
                if (endp != std::wstring::npos) {
                    std::wstring label = in.substr(i + 1, close - i - 1);
                    std::wstring url = in.substr(close + 2, endp - close - 2);
                    out += label;
                    if (!url.empty() && url != label) {
                        out += L" (" + url + L")";
                    }
                    i = endp + 1;
                    continue;
                }
            }
        }
        out.push_back(c);
        ++i;
    }
    return decodeEntities(out);
}

std::wstring trimWs(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r')) ++a;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r')) --b;
    return s.substr(a, b - a);
}

// ---------------------------------------------------------------------------
// GDI+ object management
// ---------------------------------------------------------------------------
Bitmap* loadBitmapCopy(const std::string& path) {
    std::wstring wpath = toWide(path);
    if (wpath.empty()) return nullptr;
    Bitmap* tmp = Bitmap::FromFile(wpath.c_str(), FALSE);
    if (!tmp) return nullptr;
    if (tmp->GetLastStatus() != Ok || tmp->GetWidth() == 0 || tmp->GetHeight() == 0) {
        delete tmp;
        return nullptr;
    }
    // Clone into an independent in-memory bitmap so the file handle is released
    // immediately (the updater may replace GameData files while we run).
    Bitmap* copy = tmp->Clone(0, 0, (INT)tmp->GetWidth(), (INT)tmp->GetHeight(),
                              PixelFormat32bppPARGB);
    delete tmp;
    if (!copy || copy->GetLastStatus() != Ok) {
        delete copy;
        return nullptr;
    }
    return copy;
}

std::string findTextureDir(const std::string& root) {
    std::vector<std::string> candidates;
    auto add = [&](const std::string& c) {
        if (c.empty()) return;
        if (std::find(candidates.begin(), candidates.end(), c) == candidates.end())
            candidates.push_back(c);
    };
    std::string exe = executablePath();
    std::string exeDir = exe.empty() ? std::string() : parentPath(exe);
    std::string exeParent = exeDir.empty() ? std::string() : parentPath(exeDir);
    if (!root.empty()) {
        add(joinPath(joinPath(joinPath(root, "GameData"), "Tex"), "Menu"));
        add(joinPath(joinPath(joinPath(root, "GameData"), "tex"), "Menu"));
    }
    if (!exeDir.empty()) {
        add(joinPath(joinPath(joinPath(exeDir, "GameData"), "Tex"), "Menu"));
        add(joinPath(joinPath(joinPath(exeDir, ".."), "GameData"), "Tex").append("\\Menu"));
        add(joinPath(exeDir, "Menu"));
    }
    if (!exeParent.empty()) {
        add(joinPath(joinPath(joinPath(exeParent, "GameData"), "Tex"), "Menu"));
    }
    add("GameData/Tex/Menu");
    add("GameData\\Tex\\Menu");
    for (const auto& c : candidates) {
        if (fileExists(joinPath(c, "BlueMenuTL.png")) || fileExists(joinPath(c, "TempBG.png")))
            return c;
    }
    return {};
}

void destroyTextures(Textures& t) {
    auto d = [](Bitmap*& b) {
        if (b) {
            delete b;
            b = nullptr;
        }
    };
    d(t.blueTL); d(t.blueT); d(t.blueTR); d(t.blueL); d(t.blueR);
    d(t.blueBL); d(t.blueB); d(t.blueBR); d(t.blueArea); d(t.blueLine);
    d(t.blueButton); d(t.goldButton); d(t.blueBarL); d(t.blueBarTile);
    d(t.activeFrame); d(t.tempBg); d(t.moonBg); d(t.checked); d(t.unchecked);
    for (int i = 0; i < Textures::kMaxSlides; ++i) d(t.slides[i]);
    t.slideCount = 0;
}

// Key art compiled into the exe so the patcher looks right on a fresh machine (no GameData yet).
Bitmap* loadEmbeddedBitmap(int resId) {
    HMODULE mod = GetModuleHandleW(nullptr);
    HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(resId), MAKEINTRESOURCEW(10)); // RT_RCDATA
    if (!res) return nullptr;
    HGLOBAL loaded = LoadResource(mod, res);
    DWORD size = SizeofResource(mod, res);
    const void* data = loaded ? LockResource(loaded) : nullptr;
    if (!data || size == 0) return nullptr;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!mem) return nullptr;
    void* dst = GlobalLock(mem);
    if (!dst) { GlobalFree(mem); return nullptr; }
    memcpy(dst, data, size);
    GlobalUnlock(mem);
    IStream* stream = nullptr;
    if (CreateStreamOnHGlobal(mem, TRUE, &stream) != S_OK || !stream) {
        GlobalFree(mem);
        return nullptr;
    }
    Bitmap* tmp = Bitmap::FromStream(stream, FALSE);
    Bitmap* copy = nullptr;
    if (tmp && tmp->GetLastStatus() == Ok && tmp->GetWidth() > 0 && tmp->GetHeight() > 0)
        copy = tmp->Clone(0, 0, (INT)tmp->GetWidth(), (INT)tmp->GetHeight(), PixelFormat32bppPARGB);
    delete tmp;
    stream->Release();   // frees the HGLOBAL (deleteOnRelease = TRUE); the clone owns its own pixels
    if (copy && copy->GetLastStatus() != Ok) { delete copy; copy = nullptr; }
    return copy;
}

void initTextures(GuiContext* ui) {
    // RCDATA 3..5: Silent Pines, Northwind Refinery, Moonlit Hill (campaign) - see patcher.rc.
    static const wchar_t* kSlideNames[Textures::kMaxSlides] = {L"SILENT PINES", L"NORTHWIND REFINERY", L"MOONLIT HILL"};
    for (int i = 0; i < Textures::kMaxSlides; ++i) {
        if (Bitmap* b = loadEmbeddedBitmap(3 + i)) {
            ui->tex.slideNames[ui->tex.slideCount] = kSlideNames[i];
            ui->tex.slides[ui->tex.slideCount++] = b;
        }
    }
    if (ui->tex.slideCount == 0) ui->tex.moonBg = loadEmbeddedBitmap(2);
    ui->slideEpoch = GetTickCount64();
    std::string dir = findTextureDir(ui->root);
    if (dir.empty()) return;
    auto t = [&](const char* name) { return loadBitmapCopy(joinPath(dir, name)); };
    ui->tex.blueTL = t("BlueMenuTL.png");
    ui->tex.blueT = t("BlueMenuT.png");
    ui->tex.blueTR = t("BlueMenuTR.png");
    ui->tex.blueL = t("BlueMenuL.png");
    ui->tex.blueR = t("BlueMenuR.png");
    ui->tex.blueBL = t("BlueMenuBL.png");
    ui->tex.blueB = t("BlueMenuB.png");
    ui->tex.blueBR = t("BlueMenuBR.png");
    ui->tex.blueArea = t("BlueMenuArea.png");
    ui->tex.blueLine = t("BlueMenuLine.png");
    ui->tex.blueButton = t("BlueButton.png");
    ui->tex.goldButton = t("GoldButton.png");
    ui->tex.blueBarL = t("BlueBarL.png");
    ui->tex.blueBarTile = t("BlueBarTile.png");
    ui->tex.activeFrame = t("BlueActiveFrame.png");
    ui->tex.tempBg = t("TempBG.png");
    ui->tex.checked = t("ChkChecked.png");
    ui->tex.unchecked = t("ChkUnchecked.png");
}

FontFamily* makeFamily(const wchar_t* preferred, std::initializer_list<const wchar_t*> fallbacks) {
    std::vector<const wchar_t*> names;
    names.push_back(preferred);
    for (auto f : fallbacks) names.push_back(f);
    for (auto n : names) {
        FontFamily* fam = new FontFamily(n);
        if (fam->GetLastStatus() == Ok) return fam;
        delete fam;
    }
    return new FontFamily(L"Arial");
}

Font* makeFont(FontFamily* fam, float px, int style = FontStyleRegular) {
    return new Font(fam, px, style, UnitPixel);
}

void initFonts(GuiContext* ui) {
    Fonts& f = ui->fonts;
    f.famUi = makeFamily(L"Microsoft Sans Serif", {L"MS Sans Serif", L"Tahoma", L"Segoe UI", L"Arial"});
    f.famTitle = makeFamily(L"Times New Roman", {L"Georgia", L"Arial"});
    f.famMono = makeFamily(L"Consolas", {L"Lucida Console", L"Courier New"});

    f.titleBig = makeFont(f.famTitle, 43.0f, FontStyleBold);
    f.subtitle = makeFont(f.famMono, 10.5f, FontStyleBold);
    f.chipLabel = makeFont(f.famUi, 9.0f, FontStyleBold);
    f.chipValue = makeFont(f.famMono, 10.5f, FontStyleBold);
    f.primary = makeFont(f.famUi, 17.0f, FontStyleBold);
    f.secondary = makeFont(f.famUi, 11.0f);
    f.tab = makeFont(f.famUi, 11.5f, FontStyleBold);
    f.termHeader = makeFont(f.famTitle, 11.5f, FontStyleBold);
    f.termLine = makeFont(f.famMono, 10.5f);
    f.termDetail = makeFont(f.famMono, 9.5f);
    f.listHeader = makeFont(f.famMono, 9.0f, FontStyleBold);
    f.listVersion = makeFont(f.famMono, 12.0f, FontStyleBold);
    f.listDate = makeFont(f.famMono, 9.0f);
    f.newsTitle = makeFont(f.famUi, 12.0f, FontStyleBold);
    f.newsMeta = makeFont(f.famMono, 9.5f);
    f.newsTag = makeFont(f.famMono, 8.5f, FontStyleBold);
    f.notesBody = makeFont(f.famUi, 12.5f);
    f.notesH1 = makeFont(f.famTitle, 17.0f, FontStyleBold);
    f.notesH2 = makeFont(f.famTitle, 14.0f, FontStyleBold);
    f.notesH3 = makeFont(f.famTitle, 12.5f, FontStyleBold);
    f.notesCode = makeFont(f.famMono, 10.5f);
    f.notesQuote = makeFont(f.famUi, 12.5f, FontStyleItalic);
    f.small = makeFont(f.famUi, 10.0f);
    f.hint = makeFont(f.famUi, 10.5f);
    f.clock = makeFont(f.famUi, 11.0f, FontStyleBold);
    f.startItem = makeFont(f.famUi, 11.5f);
    f.startTitle = makeFont(f.famUi, 10.0f, FontStyleBold);
    f.startHead = makeFont(f.famTitle, 10.5f, FontStyleBold);
    f.taskTitle = makeFont(f.famUi, 11.0f);
    f.taskStart = makeFont(f.famUi, 11.5f, FontStyleBold);
    f.input = makeFont(f.famMono, 12.0f);
}

void destroyFonts(Fonts& f) {
    auto d = [](Font*& p) {
        if (p) {
            delete p;
            p = nullptr;
        }
    };
    d(f.titleBig); d(f.subtitle); d(f.chipLabel); d(f.chipValue); d(f.primary);
    d(f.secondary); d(f.tab); d(f.termHeader); d(f.termLine); d(f.termDetail);
    d(f.listHeader); d(f.listVersion); d(f.listDate); d(f.newsTitle); d(f.newsMeta);
    d(f.newsTag); d(f.notesBody); d(f.notesH1); d(f.notesH2); d(f.notesH3);
    d(f.notesCode); d(f.notesQuote); d(f.small); d(f.hint); d(f.clock);
    d(f.startItem); d(f.startTitle); d(f.startHead); d(f.taskTitle); d(f.taskStart);
    d(f.input);
    auto df = [](FontFamily*& p) {
        if (p) {
            delete p;
            p = nullptr;
        }
    };
    df(f.famUi); df(f.famTitle); df(f.famMono);
}

// ---------------------------------------------------------------------------
// Drawing primitives
// ---------------------------------------------------------------------------
void fillRect(Graphics& g, int x, int y, int w, int h, Color c) {
    if (w <= 0 || h <= 0) return;
    SolidBrush b(c);
    g.FillRectangle(&b, x, y, w, h);
}
void fillRect(Graphics& g, const RectI& r, Color c) { fillRect(g, r.x, r.y, r.w, r.h, c); }

void strokeRect(Graphics& g, int x, int y, int w, int h, Color c, float width = 1.0f) {
    if (w <= 0 || h <= 0) return;
    Pen p(c, width);
    g.DrawRectangle(&p, x, y, w - 1, h - 1);
}
void strokeRect(Graphics& g, const RectI& r, Color c, float width = 1.0f) {
    strokeRect(g, r.x, r.y, r.w, r.h, c, width);
}

void drawLine(Graphics& g, int x1, int y1, int x2, int y2, Color c, float width = 1.0f) {
    Pen p(c, width);
    g.DrawLine(&p, x1, y1, x2, y2);
}

void drawBevel(Graphics& g, const RectI& r, bool raised, bool hover = false, bool disabled = false) {
    Color face = CSilver();
    if (disabled) face = col(184, 184, 184);
    else if (hover) face = col(209, 236, 243);
    fillRect(g, r, face);
    Color tl = raised ? CHi() : CBlack();
    Color br = raised ? CBlack() : CHi();
    // outer 2px bevel (classic Win95 look, matching the site's .btn borders)
    for (int i = 0; i < 2; ++i) {
        drawLine(g, r.x + i, r.y + i, r.right() - 1 - i, r.y + i, tl);
        drawLine(g, r.x + i, r.y + i, r.x + i, r.bottom() - 1 - i, tl);
        drawLine(g, r.x + i, r.bottom() - 1 - i, r.right() - 1 - i, r.bottom() - 1 - i, br);
        drawLine(g, r.right() - 1 - i, r.y + i, r.right() - 1 - i, r.bottom() - 1 - i, br);
    }
    if (!raised) {
        // subtle pressed inset shadow
        fillRect(g, r.x + 2, r.y + 2, r.w - 4, 1, col(150, 150, 150));
    }
}

void drawInsetBevel(Graphics& g, const RectI& r, Color face) {
    fillRect(g, r, face);
    drawLine(g, r.x, r.y, r.right() - 1, r.y, CBlack());
    drawLine(g, r.x, r.y, r.x, r.bottom() - 1, CBlack());
    drawLine(g, r.x, r.bottom() - 1, r.right() - 1, r.bottom() - 1, CHi());
    drawLine(g, r.right() - 1, r.y, r.right() - 1, r.bottom() - 1, CHi());
}

void drawImageRect(Graphics& g, Bitmap* bmp, const RectI& dst, int sx, int sy, int sw, int sh) {
    if (!bmp || dst.w <= 0 || dst.h <= 0) return;
    g.DrawImage(bmp, Rect(dst.x, dst.y, dst.w, dst.h), sx, sy, sw, sh, UnitPixel);
}

void drawBlueMenuFrame(Graphics& g, const GuiContext* ui, const RectI& r, Color fill) {
    fillRect(g, r, fill);
    const Textures& t = ui->tex;
    if (t.hasFrame()) {
        const int e = 8; // 4px source corners scaled 2x
        if (r.w <= e * 2 || r.h <= e * 2) {
            strokeRect(g, r, col(52, 176, 204));
            return;
        }
        auto draw = [&](Bitmap* b, const RectI& d) {
            drawImageRect(g, b, d, 0, 0, (int)b->GetWidth(), (int)b->GetHeight());
        };
        draw(t.blueTL, {r.x, r.y, e, e});
        draw(t.blueTR, {r.right() - e, r.y, e, e});
        draw(t.blueBL, {r.x, r.bottom() - e, e, e});
        draw(t.blueBR, {r.right() - e, r.bottom() - e, e, e});
        draw(t.blueT, {r.x + e, r.y, r.w - 2 * e, e});
        draw(t.blueB, {r.x + e, r.bottom() - e, r.w - 2 * e, e});
        draw(t.blueL, {r.x, r.y + e, e, r.h - 2 * e});
        draw(t.blueR, {r.right() - e, r.y + e, e, r.h - 2 * e});
    } else {
        strokeRect(g, r, col(2, 126, 154), 2.0f);
        strokeRect(g, {r.x + 2, r.y + 2, r.w - 4, r.h - 4}, col(128, 234, 234));
        strokeRect(g, {r.x + 3, r.y + 3, r.w - 6, r.h - 6}, col(0, 112, 120));
    }
}

void drawMenuLineH(Graphics& g, const GuiContext* ui, int x, int y, int w) {
    const Textures& t = ui->tex;
    if (t.blueLine && w > 0) {
        drawImageRect(g, t.blueLine, {x, y, w, 2}, 0, 0, (int)t.blueLine->GetWidth(), 2);
    } else {
        fillRect(g, x, y, w, 1, CLine());
        fillRect(g, x, y + 1, w, 1, col(128, 234, 234, 90));
    }
}

void drawTexturedButton(Graphics& g, Bitmap* sheet, const RectI& r, const std::wstring& label,
                        Font* font, bool hover, bool pressed, bool disabled, bool goldText) {
    // Button textures are 64x64 atlases with 48x16 faces at y=0 (normal),
    // y=17 (hover) and y=34 (disabled). Draw a 3-slice so any width works.
    int srcY = disabled ? 34 : (hover ? 17 : 0);
    if (!sheet) {
        // Fallback: teal/gold bevel drawn procedurally.
        Color base = goldText ? col(255, 195, 31) : col(62, 186, 210);
        if (hover) base = goldText ? col(255, 232, 29) : col(98, 216, 234);
        if (disabled) base = col(143, 143, 143);
        RectI rr = r;
        if (pressed) rr.y += 1;
        fillRect(g, rr, base);
        strokeRect(g, rr, col(255, 255, 127), 2.0f);
        strokeRect(g, {rr.x + 2, rr.y + 2, rr.w - 4, rr.h - 4}, col(0, 80, 100));
    } else {
        RectI rr = r;
        if (pressed) rr.y += 1;
        int cornerW = 18; // 6px source * 3
        if (cornerW * 2 > rr.w) cornerW = rr.w / 2;
        // left, center, right slices
        drawImageRect(g, sheet, {rr.x, rr.y, cornerW, rr.h}, 0, srcY, 6, 16);
        drawImageRect(g, sheet, {rr.x + cornerW, rr.y, rr.w - 2 * cornerW, rr.h}, 6, srcY, 36, 16);
        drawImageRect(g, sheet, {rr.right() - cornerW, rr.y, cornerW, rr.h}, 42, srcY, 6, 16);
        if (pressed) {
            SolidBrush dark(col(0, 0, 0, 50));
            g.FillRectangle(&dark, rr.x, rr.y, rr.w, rr.h);
        }
    }
    if (disabled) {
        drawTextCentered(g, label, font, r, col(255, 255, 255, 200), pressed ? 1.0f : 0.0f);
    } else if (goldText) {
        // dark text with a subtle bright emboss on the gold face
        drawTextCentered(g, label, font, {r.x + 1, r.y + 2, r.w, r.h}, col(255, 255, 210, 180),
                         pressed ? 1.0f : 0.0f);
        drawTextCentered(g, label, font, r, col(26, 16, 0), pressed ? 1.0f : 0.0f);
    } else {
        drawTextCentered(g, label, font, {r.x + 1, r.y + 2, r.w, r.h}, col(0, 32, 52, 200),
                         pressed ? 1.0f : 0.0f);
        drawTextCentered(g, label, font, r, col(255, 255, 255), pressed ? 1.0f : 0.0f);
    }
}

void drawSilverButton(Graphics& g, const RectI& r, const std::wstring& label, Font* font,
                      bool hover, bool pressed, bool disabled,
                      Color textColor = Color(255, 0, 0, 0)) {
    drawBevel(g, r, !pressed, hover && !disabled, disabled);
    if (disabled) textColor = col(122, 122, 122);
    drawTextCentered(g, label, font, r, textColor, pressed ? 1.0f : 0.0f);
}

// ---------------------------------------------------------------------------
// State / layout helpers
// ---------------------------------------------------------------------------
bool isBusy(UiState s) {
    return s == UiState::Checking || s == UiState::Downloading || s == UiState::Verifying ||
           s == UiState::Extracting || s == UiState::Applying;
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

SBarGeom computeBar(const ScrollView& sv) {
    SBarGeom b;
    b.visible = sv.visible && sv.area.h >= 20;
    if (!b.visible) return b;
    b.track = {sv.area.right() - 12, sv.area.y, 12, sv.area.h};
    b.up = {b.track.x, b.track.y, 12, 12};
    b.down = {b.track.x, b.track.bottom() - 12, 12, 12};
    int innerY = b.up.bottom();
    int innerH = std::max(1, b.down.y - innerY);
    int contentH = std::max(1, sv.contentH);
    int thumbH = (int)((long long)innerH * sv.pageH / contentH);
    if (thumbH < 20) thumbH = 20;
    if (thumbH > innerH) thumbH = innerH;
    int maxScroll = std::max(1, sv.contentH - sv.pageH);
    int thumbY = innerY + (int)((long long)(innerH - thumbH) * sv.offset / maxScroll);
    b.thumb = {b.track.x, thumbY, 12, thumbH};
    return b;
}

void clampScroll(ScrollView& sv) {
    int maxOff = std::max(0, sv.contentH - sv.pageH);
    if (sv.offset > maxOff) sv.offset = maxOff;
    if (sv.offset < 0) sv.offset = 0;
}

void layoutUi(GuiContext* ui) {
    int W = ui->clientW, H = ui->clientH;
    ui->taskbarRect = {0, H - kTaskbarH, W, kTaskbarH};
    ui->winRect = {8, 8, std::max(200, W - 16), std::max(200, H - kTaskbarH - 16)};
    ui->titleRect = {ui->winRect.x + 2, ui->winRect.y + 2, ui->winRect.w - 4, 26};
    ui->bodyRect = {ui->winRect.x + 3, ui->winRect.y + 29, ui->winRect.w - 6,
                    ui->winRect.h - 32};

    // Title bar buttons (18x16, 2px gaps at the right of the title bar).
    int by = ui->titleRect.y + 5;
    int bx = ui->titleRect.right() - 4;
    ui->titleBtn[2] = {bx - 18, by, 18, 16}; bx -= 20;
    ui->titleBtn[1] = {bx - 18, by, 18, 16}; bx -= 20;
    ui->titleBtn[0] = {bx - 18, by, 18, 16};

    int pad = 14;
    ui->contentRect = {ui->bodyRect.x + pad, ui->bodyRect.y + pad,
                       std::max(100, ui->bodyRect.w - 2 * pad),
                       std::max(100, ui->bodyRect.h - 2 * pad)};

    RectI content = ui->contentRect;
    int heroH = 190;
    ui->heroRect = {content.x, content.y, content.w, heroH};
    ui->progressRect = {ui->heroRect.x + 14, ui->heroRect.bottom() - 14 - 16,
                        ui->heroRect.w - 28, 16};
    int termW = std::min(340, std::max(220, ui->heroRect.w / 3));
    ui->termRect = {ui->heroRect.right() - 14 - termW, ui->heroRect.y + 12, termW,
                    ui->progressRect.y - 10 - (ui->heroRect.y + 12)};

    RectI hr = ui->heroRect;
    int heroLeftX = hr.x + 18;
    int heroLeftRight = ui->termRect.x - 18;
    (void)heroLeftRight;
    int buttonsY = hr.y + 96;
    ui->actionRect = {heroLeftX, buttonsY, 228, 48};
    int secY = buttonsY + 8;
    int sx = ui->actionRect.right() + 10;
    ui->checkRect = {sx, secY, 140, 32}; sx += 140 + 8;
    ui->forumRect = {sx, secY, 70, 32}; sx += 70 + 8;
    ui->githubRect = {sx, secY, 78, 32}; sx += 78 + 8;
    ui->folderRect = {sx, secY, 76, 32};

    int tabsY = ui->heroRect.bottom() + 12;
    ui->tabsRect = {content.x, tabsY, content.w, 34};
    int tw0 = 170, tw1 = 130;
    ui->tabRect[0] = {content.x, tabsY, tw0, 34};
    ui->tabRect[1] = {content.x + tw0 + 6, tabsY, tw1, 34};
    ui->settingsBtnRect = {content.right() - 88, tabsY + 1, 88, 32};
    int panelY = tabsY + 34;
    ui->panelRect = {content.x, panelY, content.w, std::max(120, content.bottom() - panelY)};
    ui->innerRect = {ui->panelRect.x + 10, ui->panelRect.y + 10,
                     ui->panelRect.w - 20, ui->panelRect.h - 20};

    RectI inner = ui->innerRect;
    int releaseW = std::min(258, std::max(200, inner.w / 4));
    ui->releaseBox = {inner.x, inner.y, releaseW, inner.h};
    ui->releaseHeaderRect = {inner.x, inner.y, releaseW, 24};
    ui->releaseArea = {inner.x, inner.y + 24, releaseW, std::max(10, inner.h - 24)};
    int notesX = inner.x + releaseW + 10;
    ui->notesArea = {notesX, inner.y, std::max(80, inner.right() - notesX), inner.h};

    ui->newsArea = {inner.x, inner.y, inner.w, std::max(40, inner.h - 40)};
    ui->newsOpenRect = {inner.right() - 144, inner.bottom() - 34, 136, 30};

    // Taskbar.
    int ty = ui->taskbarRect.y;
    ui->startRect = {6, ty + 4, 86, 28};
    ui->taskBtnRect = {ui->startRect.right() + 6, ty + 4, 238, 28};
    ui->clockRect = {ui->taskbarRect.right() - 6 - 98, ty + 5, 98, 26};

    // Start menu (dismissed by default).
    int smH = 6 * 30 + 8 + 28;
    ui->startMenuRect = {6, ty - 4 - smH, 260, smH};
    for (int i = 0; i < 6; ++i) {
        ui->startMenuItem[i] = {ui->startMenuRect.x + 36, ui->startMenuRect.y + 5 + i * 30,
                                ui->startMenuRect.w - 42, 28};
    }

    // Settings modal window (centred in the desktop area above the taskbar).
    int sW = std::min(680, std::max(520, W - 100));
    int sH = 292;
    int sX = (W - sW) / 2;
    int sY = std::max(8, (H - kTaskbarH - sH) / 2);
    ui->settingsRect = {sX, sY, sW, sH};
    ui->settingsTitleRect = {sX + 2, sY + 2, sW - 4, 26};
    ui->settingsBodyRect = {sX + 3, sY + 29, sW - 6, sH - 32};
    ui->settingsCloseRect = {ui->settingsTitleRect.right() - 4 - 18,
                             ui->settingsTitleRect.y + 5, 18, 16};
    RectI si = {ui->settingsBodyRect.x + 16, ui->settingsBodyRect.y + 16,
                ui->settingsBodyRect.w - 32, ui->settingsBodyRect.h - 32};
    ui->settingsInnerRect = si;
    int fieldY = si.y + 88;
    ui->settingsBrowseRect = {si.right() - 112, fieldY, 112, 34};
    ui->settingsFieldRect = {si.x, fieldY, si.w - 112 - 10, 34};
    int btnY = si.bottom() - 34;
    ui->settingsDefaultRect = {si.x, btnY, 124, 34};
    ui->settingsSaveRect = {si.right() - 136, btnY, 136, 34};
    ui->settingsCancelRect = {ui->settingsSaveRect.x - 10 - 88, btnY, 88, 34};

    ui->relSv.area = ui->releaseArea;
    ui->notesSv.area = ui->notesArea;
    ui->newsSv.area = ui->newsArea;
    ui->relSv.step = kReleaseRowH;
    ui->notesSv.step = 54;
    ui->newsSv.step = kNewsRowH;
}

void buildNotesDoc(GuiContext* ui, Graphics& g, const std::string& notes);
void ensureDoc(GuiContext* ui) {
    if (!ui->docDirty) return;
    std::string notes;
    {
        std::lock_guard<std::mutex> lock(ui->mtx);
        if (ui->shared.hasFeed && ui->selectedRelease >= 0 &&
            (size_t)ui->selectedRelease < ui->shared.feed.releases.size()) {
            notes = ui->shared.feed.releases[(size_t)ui->selectedRelease].notes;
        }
    }
    if (ui->hwnd) {
        HDC hdc = GetDC(ui->hwnd);
        if (hdc) {
            Graphics g(hdc);
            buildNotesDoc(ui, g, notes);
            ReleaseDC(ui->hwnd, hdc);
        }
    }
    ui->docDirty = false;
}

void updateMetrics(GuiContext* ui) {
    ensureDoc(ui);
    size_t nrel = 0, nnews = 0;
    {
        std::lock_guard<std::mutex> lock(ui->mtx);
        nrel = ui->shared.feed.releases.size();
        nnews = ui->shared.feed.news.size();
    }
    ui->relSv.area = ui->releaseArea;
    ui->relSv.contentH = (int)nrel * kReleaseRowH;
    ui->relSv.pageH = ui->releaseArea.h;
    ui->relSv.visible = ui->relSv.contentH > ui->relSv.pageH;
    clampScroll(ui->relSv);

    ui->notesSv.area = ui->notesArea;
    ui->notesSv.contentH = ui->doc.totalH;
    ui->notesSv.pageH = ui->notesArea.h;
    ui->notesSv.visible = ui->notesSv.contentH > ui->notesSv.pageH;
    clampScroll(ui->notesSv);

    ui->newsSv.area = ui->newsArea;
    ui->newsSv.contentH = (int)nnews * kNewsRowH;
    ui->newsSv.pageH = ui->newsArea.h;
    ui->newsSv.visible = ui->newsSv.contentH > ui->newsSv.pageH;
    clampScroll(ui->newsSv);

    if (ui->selectedRelease < 0) ui->selectedRelease = 0;
    if (nrel > 0 && (size_t)ui->selectedRelease >= nrel) ui->selectedRelease = (int)nrel - 1;
    if (ui->selectedNews < 0) ui->selectedNews = 0;
    if (nnews > 0 && (size_t)ui->selectedNews >= nnews) ui->selectedNews = (int)nnews - 1;
}

void recreateBackBuffer(GuiContext* ui) {
    if (ui->back && ui->backW == ui->clientW && ui->backH == ui->clientH) return;
    delete ui->back;
    ui->back = nullptr;
    ui->backW = ui->clientW;
    ui->backH = ui->clientH;
    if (ui->backW <= 0 || ui->backH <= 0) return;
    Bitmap* b = new Bitmap(ui->backW, ui->backH, PixelFormat32bppPARGB);
    if (b->GetLastStatus() == Ok) {
        ui->back = b;
    } else {
        delete b;
    }
}

// ---------------------------------------------------------------------------
// Markdown-ish patch notes document
// ---------------------------------------------------------------------------
Font* notesFontFor(GuiContext* ui, int style) {
    switch (style) {
        case DS_H1: return ui->fonts.notesH1;
        case DS_H2: return ui->fonts.notesH2;
        case DS_H3: return ui->fonts.notesH3;
        case DS_Code: return ui->fonts.notesCode;
        case DS_Quote: return ui->fonts.notesQuote;
        case DS_Muted: return ui->fonts.notesBody;
        default: return ui->fonts.notesBody;
    }
}

int notesLineHeight(int style) {
    switch (style) {
        case DS_H1: return 26;
        case DS_H2: return 22;
        case DS_H3: return 19;
        case DS_Code: return 16;
        case DS_Divider: return 14;
        case DS_Spacer: return 7;
        default: return 18;
    }
}

void buildNotesDoc(GuiContext* ui, Graphics& g, const std::string& notes) {
    NotesDoc& doc = ui->doc;
    doc.lines.clear();
    doc.totalH = 0;
    float rightPad = 10.0f;
    float scrollReserve = 14.0f;
    float contentW = std::max(60.0f, (float)ui->notesArea.w - 14.0f - rightPad - scrollReserve);

    auto addWrapped = [&](const std::wstring& text, int style, int indent, bool bullet) {
        Font* f = notesFontFor(ui, style);
        int lineH = notesLineHeight(style);
        float maxW = std::max(30.0f, contentW - (float)indent);
        std::vector<std::wstring> lines = wrapWords(g, text, f, maxW);
        if (lines.empty()) lines.push_back(L"");
        bool first = true;
        for (auto& l : lines) {
            DocLine dl;
            dl.text = l;
            dl.style = style;
            dl.lineH = lineH;
            dl.indent = indent;
            dl.bullet = bullet && first;
            doc.lines.push_back(std::move(dl));
            first = false;
        }
    };

    auto addSpacer = [&]() {
        if (doc.lines.empty()) return;
        if (!doc.lines.empty() && doc.lines.back().style == DS_Spacer) return;
        DocLine dl;
        dl.style = DS_Spacer;
        dl.lineH = notesLineHeight(DS_Spacer);
        doc.lines.push_back(std::move(dl));
    };

    if (notes.empty()) {
        std::wstring msg = ui->shared.hasFeed
                               ? L"(no release notes published for this build)"
                               : L"(no release notes available)";
        DocLine dl;
        dl.text = msg;
        dl.style = DS_Muted;
        dl.lineH = 20;
        doc.lines.push_back(std::move(dl));
        doc.totalH = 20 + 10;
        return;
    }

    std::wstring raw = toWide(notes);
    // Strip BOM / normalise newlines.
    if (!raw.empty() && raw[0] == 0xFEFF) raw.erase(raw.begin());
    raw.erase(std::remove(raw.begin(), raw.end(), L'\r'), raw.end());
    bool inCode = false;
    size_t pos = 0;
    while (pos <= raw.size()) {
        size_t nl = raw.find(L'\n', pos);
        std::wstring line = (nl == std::wstring::npos) ? raw.substr(pos) : raw.substr(pos, nl - pos);
        pos = (nl == std::wstring::npos) ? raw.size() + 1 : nl + 1;

        std::wstring trimmed = trimWs(line);
        if (trimmed.rfind(L"```", 0) == 0) {
            inCode = !inCode;
            addSpacer();
            continue;
        }
        if (inCode) {
            DocLine dl;
            dl.text = line;
            dl.style = DS_Code;
            dl.lineH = notesLineHeight(DS_Code);
            dl.indent = 10;
            doc.lines.push_back(std::move(dl));
            continue;
        }
        if (trimmed.empty()) {
            addSpacer();
            continue;
        }
        if (trimmed == L"---" || trimmed == L"***" || trimmed == L"___") {
            addSpacer();
            DocLine dl;
            dl.style = DS_Divider;
            dl.lineH = notesLineHeight(DS_Divider);
            doc.lines.push_back(std::move(dl));
            continue;
        }
        int heading = 0;
        {
            size_t h = 0;
            while (h < trimmed.size() && trimmed[h] == L'#') ++h;
            if (h >= 1 && h <= 3 && (h == trimmed.size() || trimmed[h] == L' ' || trimmed[h] == L'\t')) {
                heading = (int)h;
            }
        }
        if (heading > 0) {
            addSpacer();
            size_t h = (size_t)heading;
            while (h < trimmed.size() && (trimmed[h] == L' ' || trimmed[h] == L'\t')) ++h;
            std::wstring text = cleanInlineMarkdown(trimmed.substr(h));
            int style = heading == 1 ? DS_H1 : (heading == 2 ? DS_H2 : DS_H3);
            addWrapped(text, style, 0, false);
            continue;
        }
        // Leading indentation for nested bullets.
        int leadSpaces = 0;
        for (wchar_t ch : line) {
            if (ch == L' ') leadSpaces += 1;
            else if (ch == L'\t') leadSpaces += 4;
            else break;
        }
        if (trimmed.rfind(L"- ", 0) == 0 || trimmed.rfind(L"* ", 0) == 0 ||
            trimmed.rfind(L"+ ", 0) == 0) {
            std::wstring text = trimmed.substr(2);
            if (text.rfind(L"[ ] ", 0) == 0) text = L"[ ] " + text.substr(4);
            else if (text.rfind(L"[x] ", 0) == 0 || text.rfind(L"[X] ", 0) == 0)
                text = L"[x] " + text.substr(4);
            int level = std::min(3, leadSpaces / 2);
            addWrapped(cleanInlineMarkdown(text), DS_Bullet, 16 + level * 12, true);
            continue;
        }
        if (trimmed.rfind(L"> ", 0) == 0) {
            addWrapped(cleanInlineMarkdown(trimmed.substr(2)), DS_Quote, 14, false);
            continue;
        }
        addWrapped(cleanInlineMarkdown(trimmed), DS_Normal, 0, false);
    }
    // Trim trailing spacer.
    while (!doc.lines.empty() && doc.lines.back().style == DS_Spacer) doc.lines.pop_back();
    int total = 0;
    for (const auto& l : doc.lines) total += l.lineH;
    doc.totalH = total + 10;
}

// Background slideshow timing: each map preview holds for kSlideHoldMs, then crossfades into the next one over
// kSlideFadeMs. The state is a pure function of the clock, so every panel drawn in one frame agrees on it.
constexpr ULONGLONG kSlideHoldMs = 8000;
constexpr ULONGLONG kSlideFadeMs = 1500;

struct SlideState {
    Bitmap* cur = nullptr;
    Bitmap* next = nullptr;          // non-null only while fading
    float fade = 0.0f;               // 0..1 weight of `next`
    int index = -1;
    const wchar_t* curName = nullptr;
    const wchar_t* nextName = nullptr;
};

SlideState slideState(const GuiContext* ui) {
    SlideState st;
    const Textures& t = ui->tex;
    if (t.slideCount <= 0) {
        st.cur = t.moonBg;
        st.index = t.moonBg ? 0 : -1;
        return st;
    }
    ULONGLONG period = kSlideHoldMs + kSlideFadeMs;
    ULONGLONG el = GetTickCount64() - ui->slideEpoch;
    int idx = (int)((el / period) % (ULONGLONG)t.slideCount);
    ULONGLONG phase = el % period;
    st.cur = t.slides[idx];
    st.curName = t.slideNames[idx];
    st.index = idx;
    if (t.slideCount > 1 && phase >= kSlideHoldMs) {
        int n = (idx + 1) % t.slideCount;
        float f = (float)(phase - kSlideHoldMs) / (float)kSlideFadeMs;
        f = std::min(1.0f, std::max(0.0f, f));
        st.next = t.slides[n];
        st.nextName = t.slideNames[n];
        st.fade = f * f * (3.0f - 2.0f * f);   // smoothstep
    }
    return st;
}

bool hasBackdropArt(const GuiContext* ui) { return ui->tex.slideCount > 0 || ui->tex.moonBg != nullptr; }

// Draws the part of `bmp` that a full-client cover-fit (scale to fill, centre-crop) puts under `r`, at `alpha`.
void drawCoverSlice(Graphics& g, Bitmap* bmp, int W, int H, const RectI& r, float alpha) {
    if (!bmp || r.w <= 0 || r.h <= 0 || W <= 0 || H <= 0 || alpha <= 0.0f) return;
    int bw = (int)bmp->GetWidth(), bh = (int)bmp->GetHeight();
    if (bw <= 0 || bh <= 0) return;
    double sc = std::max((double)W / bw, (double)H / bh);      // image px per client px is 1/sc
    double offX = (bw - W / sc) * 0.5, offY = (bh - H / sc) * 0.5;
    int sx = std::max(0, (int)std::lround(offX + r.x / sc));
    int sy = std::max(0, (int)std::lround(offY + r.y / sc));
    int sw = std::max(1, std::min(bw - sx, (int)std::lround(r.w / sc)));
    int sh = std::max(1, std::min(bh - sy, (int)std::lround(r.h / sc)));
    if (alpha >= 0.999f) {
        drawImageRect(g, bmp, r, sx, sy, sw, sh);
        return;
    }
    ColorMatrix cm = {{{1, 0, 0, 0, 0}, {0, 1, 0, 0, 0}, {0, 0, 1, 0, 0}, {0, 0, 0, alpha, 0}, {0, 0, 0, 0, 1}}};
    ImageAttributes ia;
    ia.SetColorMatrix(&cm, ColorMatrixFlagsDefault, ColorAdjustTypeBitmap);
    g.DrawImage(bmp, Rect(r.x, r.y, r.w, r.h), sx, sy, sw, sh, UnitPixel, &ia);
}

// Current slide (plus the incoming one while crossfading) under `r`. Bilinear during fades keeps them cheap.
bool drawBackdropArt(GuiContext* ui, Graphics& g, const RectI& r) {
    SlideState st = slideState(ui);
    if (!st.cur) return false;
    InterpolationMode oldMode = g.GetInterpolationMode();
    g.SetInterpolationMode(st.next ? InterpolationModeBilinear : InterpolationModeHighQualityBicubic);
    drawCoverSlice(g, st.cur, ui->clientW, ui->clientH, r, 1.0f);
    if (st.next) drawCoverSlice(g, st.next, ui->clientW, ui->clientH, r, st.fade);
    g.SetInterpolationMode(oldMode);
    return true;
}

// Fills `r` with the matching slice of the backdrop art (same cover-fit mapping as the desktop backdrop, so the
// panel reads as a darkened window onto the picture and follows the slideshow) under a dark scrim that keeps list
// text legible. Falls back to the flat panel colour when no art is embedded.
void drawArtPanel(GuiContext* ui, Graphics& g, const RectI& r, int scrimAlpha) {
    if (hasBackdropArt(ui) && r.w > 0 && r.h > 0 && ui->clientW > 0 && ui->clientH > 0 && drawBackdropArt(ui, g, r)) {
        SolidBrush scrim(col(2, 10, 18, (BYTE)scrimAlpha));
        g.FillRectangle(&scrim, r.x, r.y, r.w, r.h);
        return;
    }
    fillRect(g, r, CPanel2());
}

void drawNotesDoc(GuiContext* ui, Graphics& g, const SharedState& st) {
    (void)st;
    RectI r = ui->notesArea;
    drawArtPanel(ui, g, r, 190);
    strokeRect(g, r, CLine());

    GraphicsState saved = g.Save();
    g.SetClip(RectF((REAL)(r.x + 1), (REAL)(r.y + 1), (REAL)(r.w - 2), (REAL)(r.h - 2)));
    int x0 = r.x + 14;
    int y = r.y + 8 - ui->notesSv.offset;
    const NotesDoc& doc = ui->doc;
    if (doc.lines.empty()) {
        drawText(g, L"(no release notes available)", ui->fonts.notesBody,
                 (float)(r.x + 14), (float)(y), CMuted());
    }
    for (const auto& dl : doc.lines) {
        int lineTop = y;
        int lineBottom = y + dl.lineH;
        y += dl.lineH;
        if (lineBottom < r.y || lineTop > r.bottom()) continue;
        Font* font = notesFontFor(ui, dl.style);
        switch (dl.style) {
            case DS_Spacer:
                break;
            case DS_Divider:
                drawMenuLineH(g, ui, r.x + 14, lineTop + dl.lineH / 2, r.w - 28 - 14);
                break;
            case DS_H1:
                drawText(g, dl.text, font, (float)(x0 + dl.indent), (float)(lineTop - 1),
                         CTeal());
                break;
            case DS_H2:
                drawText(g, dl.text, font, (float)(x0 + dl.indent), (float)lineTop, CCyan());
                break;
            case DS_H3:
                drawText(g, dl.text, font, (float)(x0 + dl.indent), (float)lineTop, CCyan());
                break;
            case DS_Bullet: {
                if (dl.bullet) {
                    fillRect(g, x0 + dl.indent - 10, lineTop + 7, 4, 4, CTeal());
                }
                drawText(g, dl.text, font, (float)(x0 + dl.indent), (float)lineTop, CText());
                break;
            }
            case DS_Code:
                fillRect(g, x0, lineTop, r.w - 14 - 14 - 2, dl.lineH, col(0, 16, 20, 190));
                drawText(g, dl.text, font, (float)(x0 + dl.indent), (float)lineTop + 1, CGreen());
                break;
            case DS_Quote:
                fillRect(g, x0 + 4, lineTop + 2, 2, dl.lineH - 4, CTeal());
                drawText(g, dl.text, font, (float)(x0 + dl.indent + 4), (float)lineTop, CTextMid());
                break;
            case DS_Muted:
                drawText(g, dl.text, font, (float)(x0 + dl.indent), (float)lineTop,
                         col(100, 160, 174));
                break;
            default:
                drawText(g, dl.text, font, (float)(x0 + dl.indent), (float)lineTop, CText());
                break;
        }
    }
    g.Restore(saved);
}

void drawScrollbar(GuiContext* ui, Graphics& g, const ScrollView& sv, int viewIndex) {
    SBarGeom b = computeBar(sv);
    if (!b.visible) return;
    bool hover = (ui->hoverScrollView == viewIndex && ui->hoverScrollPart != 0);
    fillRect(g, b.track, CSilver());
    // classic inset bevel around the track
    drawLine(g, b.track.x, b.track.y, b.track.right() - 1, b.track.y, col(128, 128, 128));
    drawLine(g, b.track.x, b.track.y, b.track.x, b.track.bottom() - 1, col(128, 128, 128));
    drawLine(g, b.track.x, b.track.bottom() - 1, b.track.right() - 1, b.track.bottom() - 1, CHi());
    drawLine(g, b.track.right() - 1, b.track.y, b.track.right() - 1, b.track.bottom() - 1, CHi());

    auto arrowBtn = [&](const RectI& r, bool up, bool pressed) {
        drawBevel(g, r, !pressed, hover, false);
        int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
        Color ink = CBlack();
        SolidBrush bm(ink);
        Point pts[3];
        if (up) {
            pts[0] = Point(cx, cy - 3); pts[1] = Point(cx + 4, cy + 3); pts[2] = Point(cx - 4, cy + 3);
        } else {
            pts[0] = Point(cx, cy + 3); pts[1] = Point(cx + 4, cy - 3); pts[2] = Point(cx - 4, cy - 3);
        }
        g.FillPolygon(&bm, pts, 3);
    };
    arrowBtn(b.up, true, false);
    arrowBtn(b.down, false, false);
    bool thumbHot = (ui->hoverScrollView == viewIndex && ui->hoverScrollPart == 4);
    drawBevel(g, b.thumb, true, thumbHot ||
                                      (ui->captureKind == CaptureKind::Scroll &&
                                       ui->dragView == viewIndex),
              false);
    // grip lines in the centre of the thumb
    int midY = b.thumb.y + b.thumb.h / 2;
    for (int i = -1; i <= 1; ++i) {
        fillRect(g, b.thumb.x + 3, midY + i * 3, 6, 1, col(120, 120, 120));
    }
}

// ---------------------------------------------------------------------------
// Texture / desktop / window chrome drawing
// ---------------------------------------------------------------------------
void drawDesktopBackdrop(GuiContext* ui, Graphics& g) {
    int W = ui->clientW, H = ui->clientH;
    fillRect(g, 0, 0, W, H, CDark());
    if (hasBackdropArt(ui) && drawBackdropArt(ui, g, {0, 0, W, H})) {
        // Light scrim: keeps panels and text legible while the picture stays visible.
        SolidBrush overlay(col(4, 4, 14, 96));
        g.FillRectangle(&overlay, 0, 0, W, H);
    } else if (ui->tex.tempBg) {
        int tw = (int)ui->tex.tempBg->GetWidth();
        int th = (int)ui->tex.tempBg->GetHeight();
        if (tw > 0 && th > 0) {
            for (int y = 0; y < H; y += th)
                for (int x = 0; x < W; x += tw)
                    drawImageRect(g, ui->tex.tempBg, {x, y, tw, th}, 0, 0, tw, th);
        }
        // Mute the texture so the cyan grid / panels stay legible.
        SolidBrush overlay(col(4, 4, 10, 185));
        g.FillRectangle(&overlay, 0, 0, W, H);
    }
    // Cyan 22px grid (same spacing as the website desktop).
    Pen grid(col(0, 229, 255, 22), 1.0f);
    for (int x = 0; x < W; x += 22) g.DrawLine(&grid, x, 0, x, H);
    for (int y = 0; y < H; y += 22) g.DrawLine(&grid, 0, y, W, y);
    // Darken the edges slightly (cheap CRT vignette).
    SolidBrush top(col(0, 0, 0, 70));
    g.FillRectangle(&top, 0, 0, W, 10);
    g.FillRectangle(&top, 0, H - kTaskbarH - 10, W, 10);
}

void drawTitlebarButton(GuiContext* ui, Graphics& g, const RectI& r, int which) {
    int id = which == 0 ? ID_TITLE_MIN : (which == 1 ? ID_TITLE_MAX : ID_TITLE_CLOSE);
    bool hover = ui->hoverId == id;
    bool pressed = ui->pressedId == id;
    drawBevel(g, r, !pressed, hover, false);
    Color ink = CBlack();
    if (which == 2 && hover) {
        fillRect(g, {r.x + 2, r.y + 2, r.w - 4, r.h - 4}, col(160, 34, 48));
        ink = col(255, 240, 240);
    } else if (hover && which != 2) {
        fillRect(g, {r.x + 2, r.y + 2, r.w - 4, r.h - 4}, col(58, 110, 128));
        ink = col(240, 252, 255);
    }
    Pen p(ink, 1.5f);
    int cx = r.x + r.w / 2;
    int cy = r.y + r.h / 2 + (pressed ? 1 : 0);
    if (which == 0) { // minimize
        g.DrawLine(&p, cx - 3, cy + 3, cx + 3, cy + 3);
    } else if (which == 1) { // maximize / restore
        if (!ui->maximized) {
            g.DrawRectangle(&p, cx - 4, cy - 4, 8, 8);
            g.DrawLine(&p, cx - 4, cy - 4, cx - 4, cy - 4);
        } else {
            g.DrawRectangle(&p, cx - 4, cy - 2, 6, 6);
            g.DrawRectangle(&p, cx - 2, cy - 4, 6, 6);
        }
    } else { // close
        g.DrawLine(&p, cx - 3, cy - 3, cx + 3, cy + 3);
        g.DrawLine(&p, cx + 3, cy - 3, cx - 3, cy + 3);
    }
}

void drawWindowChrome(GuiContext* ui, Graphics& g, const SharedState& st) {
    RectI wr = ui->winRect;
    // Drop shadow.
    SolidBrush shadow(col(0, 0, 0, 130));
    g.FillRectangle(&shadow, wr.x + 5, wr.y + 5, wr.w, wr.h);
    // Silver window body with classic raised bevel.
    drawBevel(g, wr, true, false, false);
    // 1px inner dark frame lines around the body.
    strokeRect(g, {wr.x + 1, wr.y + 1, wr.w - 2, wr.h - 2}, col(128, 128, 128));

    // Title bar gradient.
    RectI tr = ui->titleRect;
    {
        Color c1 = col(0, 62, 86);
        Color c2 = col(0, 150, 196);
        LinearGradientBrush br(Point(tr.x, tr.y), Point(tr.right(), tr.y), c1, c2);
        g.FillRectangle(&br, tr.x, tr.y, tr.w, tr.h);
    }
    drawLine(g, tr.x, tr.bottom(), tr.right() - 1, tr.bottom(), col(0, 40, 54));
    // Tiny app icon: use the PS1 BlueActiveFrame menu art if available.
    if (ui->tex.activeFrame) {
        RectI ir = {tr.x + 4, tr.y + 5, 16, 16};
        fillRect(g, {ir.x - 1, ir.y - 1, ir.w + 2, ir.h + 2}, col(0, 20, 28));
        drawImageRect(g, ui->tex.activeFrame, ir, 0, 0, 128, 128);
        strokeRect(g, ir, col(0, 229, 255, 120));
    } else {
        RectI ir = {tr.x + 5, tr.y + 6, 14, 14};
        fillRect(g, ir, col(0, 16, 22));
        strokeRect(g, ir, CTeal());
        fillRect(g, {ir.x + 3, ir.y + 3, 8, 8}, col(0, 120, 145));
    }
    float titleEnd = drawSpacedText(g, L"ANGELS95 // LAUNCHER", ui->fonts.taskStart,
                                    (float)(tr.x + 27), (float)(tr.y + 6), CTeal(), 1.2f);
    if (st.state == UiState::Error) {
        drawSpacedText(g, L"[OFFLINE]", ui->fonts.chipLabel, titleEnd + 12.0f,
                       (float)(tr.y + 8), CBlood(), 1.0f);
    }
    for (int i = 0; i < 3; ++i) drawTitlebarButton(ui, g, ui->titleBtn[i], i);

    // Body interior.
    RectI br = ui->bodyRect;
    fillRect(g, br, CPanel());
    // Very subtle grid + scanline texture inside the client area.
    Pen grid(col(0, 229, 255, 9), 1.0f);
    for (int x = br.x + 11; x < br.right(); x += 22) g.DrawLine(&grid, x, br.y, x, br.bottom());
    for (int y = br.y + 11; y < br.bottom(); y += 22) g.DrawLine(&grid, br.x, y, br.right(), y);
    // inset bevel of the website's .window-body
    drawLine(g, br.x, br.y, br.right() - 1, br.y, CBlack());
    drawLine(g, br.x, br.y, br.x, br.bottom() - 1, CBlack());
    drawLine(g, br.x, br.bottom() - 1, br.right() - 1, br.bottom() - 1, CHi());
    drawLine(g, br.right() - 1, br.y, br.right() - 1, br.bottom() - 1, CHi());
}

// ---------------------------------------------------------------------------
// State text helpers
// ---------------------------------------------------------------------------
std::string statusTextFor(const SharedState& st) {
    switch (st.state) {
        case UiState::Checking: return "Checking for updates...";
        case UiState::UpdateAvailable:
            if (st.installedPresent)
                return "Update available: " + st.installedVersion + " -> " + st.latestVersion;
            return "Ready to install Angels95 " + st.latestVersion;
        case UiState::Downloading:
        case UiState::Verifying:
        case UiState::Extracting:
        case UiState::Applying: {
            std::string s = st.progress.message;
            if ((st.state == UiState::Downloading || st.state == UiState::Extracting) &&
                st.progress.total > 0) {
                int pct = (int)((st.progress.done * 100) / st.progress.total);
                if (pct > 100) pct = 100;
                char buf[80];
                std::snprintf(buf, sizeof(buf), "  %d%% (%s / %s)", pct,
                              formatBytes(st.progress.done).c_str(),
                              formatBytes(st.progress.total).c_str());
                s += buf;
            } else if (st.state == UiState::Downloading && st.progress.done > 0) {
                s += " " + formatBytes(st.progress.done);
            }
            return s;
        }
        case UiState::UpToDate:
            if (st.appliedThisSession) return "Updated to " + st.installedVersion + ". Ready to play.";
            return "Up to date (" + st.installedVersion + ").";
        case UiState::Error: return "Error: " + st.error;
    }
    return {};
}

std::wstring shortStateLabel(const SharedState& st, Color& color) {
    switch (st.state) {
        case UiState::Checking: color = CAmber(); return L"CHECKING";
        case UiState::UpdateAvailable: color = CAmber(); return L"UPDATE READY";
        case UiState::Downloading: color = CTeal(); return L"DOWNLOADING";
        case UiState::Verifying: color = CTeal(); return L"VERIFYING";
        case UiState::Extracting: color = CTeal(); return L"EXTRACTING";
        case UiState::Applying: color = CTeal(); return L"INSTALLING";
        case UiState::UpToDate: color = CGreen(); return L"UP TO DATE";
        case UiState::Error: color = CBlood(); return L"ERROR";
    }
    color = CTeal();
    return L"READY";
}

void drawWrappedLimited(Graphics& g, const std::wstring& text, Font* font, Color color, int x,
                        int y, int maxW, int maxLines, int lineH) {
    if (!font || maxLines <= 0) return;
    std::vector<std::wstring> lines = wrapWords(g, text, font, (float)maxW);
    if (lines.empty()) lines.push_back(L"");
    bool truncated = (int)lines.size() > maxLines;
    if (truncated) {
        lines.resize((size_t)maxLines);
        lines.back() = ellipsize(g, lines.back() + L"...", font, (float)maxW);
        if (lines.back().size() < 3) lines.back() += L"...";
    }
    int cy = y;
    for (const auto& l : lines) {
        drawText(g, l, font, (float)x, (float)cy, color);
        cy += lineH;
    }
}

// ---------------------------------------------------------------------------
// Hero / terminal / progress
// ---------------------------------------------------------------------------
void drawHero(GuiContext* ui, Graphics& g, const SharedState& st) {
    RectI hr = ui->heroRect;
    drawBlueMenuFrame(g, ui, hr, CPanel2());

    int leftX = hr.x + 18;
    int termX = ui->termRect.x;
    int maxLeftW = std::max(100, termX - 22 - leftX);

    // Big spaced title with a faint teal glow.
    {
        const std::wstring title = L"ANGELS95";
        float tx = (float)leftX;
        float ty = (float)(hr.y + 2);
        Color glow = col(0, 229, 255, 42);
        drawSpacedText(g, title, ui->fonts.titleBig, tx - 1, ty, glow, 6.0f);
        drawSpacedText(g, title, ui->fonts.titleBig, tx + 1, ty, glow, 6.0f);
        drawSpacedText(g, title, ui->fonts.titleBig, tx, ty - 1, glow, 6.0f);
        drawSpacedText(g, title, ui->fonts.titleBig, tx, ty + 2, glow, 6.0f);
        drawSpacedText(g, title, ui->fonts.titleBig, tx + 2, ty + 2, col(0, 0, 0, 200), 6.0f);
        drawSpacedText(g, title, ui->fonts.titleBig, tx, ty, CTeal(), 6.0f);
    }
    drawSpacedText(g, L"OMEGATECH ENGINE  //  DISSOCIATING & ETHEREAL MULTIPLAYER FPS",
                   ui->fonts.subtitle, (float)leftX, (float)(hr.y + 51), CCyan(), 1.2f);

    // Info chips row.
    {
        int cx = leftX;
        int cy = hr.y + 67;
        int ch = 21;
        auto chip = [&](const wchar_t* label, const std::wstring& value, Color valueColor) {
            float lw = textWidth(g, label, ui->fonts.chipLabel);
            float vw = textWidth(g, value, ui->fonts.chipValue);
            int w = (int)(lw + vw + 22.0f);
            if (w < 74) w = 74;
            if (cx + w > leftX + maxLeftW) return;
            RectI r = {cx, cy, w, ch};
            fillRect(g, r, CTerm());
            strokeRect(g, r, CLine());
            drawText(g, label, ui->fonts.chipLabel, (float)(r.x + 7), (float)(r.y + 5),
                     col(78, 164, 180));
            float vx = (float)r.x + 7.0f + lw + 7.0f;
            drawText(g, value, ui->fonts.chipValue, vx, (float)(r.y + 4), valueColor);
            cx += w + 6;
        };
        std::wstring installed = st.installedVersion.empty()
                                     ? L"(not installed)"
                                     : toWide(st.installedVersion);
        chip(L"INSTALLED", installed,
             st.installedVersion.empty() ? CAmber() : CTeal());
        std::wstring latest = st.latestVersion.empty() ? L"-" : toWide(st.latestVersion);
        Color latestColor = CTeal();
        if (st.state == UiState::UpdateAvailable) latestColor = CAmber();
        else if (st.state == UiState::UpToDate) latestColor = CGreen();
        chip(L"LATEST", latest, latestColor);
        std::wstring source;
        if (st.hasFeed && !st.feed.source.empty()) source = toWide(st.feed.source);
        else source = st.state == UiState::Error ? L"unavailable" : L"connecting...";
        chip(L"SOURCE", source, CTextMid());
    }

    // Primary action button.
    bool primaryEnabled = true;
    const wchar_t* primaryLabel = L"PLAY";
    bool goldPrimary = false;
    switch (st.state) {
        case UiState::Checking:
            primaryEnabled = false; primaryLabel = L"CHECKING..."; break;
        case UiState::Downloading:
        case UiState::Verifying:
        case UiState::Extracting:
        case UiState::Applying:
            primaryEnabled = false; primaryLabel = L"PATCHING..."; break;
        case UiState::UpdateAvailable:
            primaryLabel = st.installedPresent ? L"UPDATE NOW" : L"INSTALL GAME";
            goldPrimary = true;
            break;
        case UiState::UpToDate:
            primaryEnabled = st.installedPresent;
            primaryLabel = st.installedPresent ? L"PLAY" : L"INSTALL GAME";
            if (!st.installedPresent) goldPrimary = true;
            break;
        case UiState::Error:
            primaryLabel = L"RETRY"; goldPrimary = true; break;
    }
    bool actionHover = ui->hoverId == ID_ACTION && primaryEnabled;
    bool actionPressed = ui->pressedId == ID_ACTION && primaryEnabled;
    Bitmap* sheet = goldPrimary ? ui->tex.goldButton : ui->tex.blueButton;
    drawTexturedButton(g, sheet, ui->actionRect, primaryLabel, ui->fonts.primary, actionHover,
                       actionPressed, !primaryEnabled, goldPrimary);

    // Secondary silver buttons.
    auto silver = [&](const RectI& r, int id, const wchar_t* label, bool enabled = true) {
        bool hover = ui->hoverId == id && enabled;
        bool pressed = ui->pressedId == id && enabled;
        drawSilverButton(g, r, label, ui->fonts.secondary, hover, pressed, !enabled);
    };
    bool busy = isBusy(st.state);
    silver(ui->checkRect, ID_CHECK, L"Check for Updates", !busy);
    silver(ui->forumRect, ID_FORUM, L"Forum");
    silver(ui->githubRect, ID_GITHUB, L"GitHub");
    silver(ui->folderRect, ID_FOLDER, L"Folder");

    // AetherNet status terminal.
    {
        RectI tr = ui->termRect;
        fillRect(g, tr, CTerm());
        strokeRect(g, tr, CLine());
        int tx = tr.x + 10;
        int ty = tr.y + 7;
        drawSpacedText(g, L"AETHERNET // UPDATE CHANNEL", ui->fonts.termHeader, (float)tx,
                       (float)ty, CCyan(), 1.0f);
        drawMenuLineH(g, ui, tr.x + 8, tr.y + 24, tr.w - 16);
        int rowY = tr.y + 30;
        const int labelW = 72;
        const int rowH = 16;
        auto row = [&](const wchar_t* label, const std::wstring& value, Color vc) {
            drawText(g, L">", ui->fonts.termLine, (float)tx, (float)rowY, CTeal());
            drawText(g, label, ui->fonts.termLine, (float)(tx + 12), (float)rowY,
                     col(92, 170, 185));
            std::wstring val = ellipsize(g, value, ui->fonts.termLine,
                                         (float)(tr.w - 20 - labelW));
            drawText(g, val, ui->fonts.termLine, (float)(tx + labelW), (float)rowY, vc);
            rowY += rowH;
        };
        std::wstring installed = st.installedVersion.empty()
                                     ? L"(not installed)"
                                     : toWide(st.installedVersion);
        row(L"installed", installed, st.installedVersion.empty() ? CAmber() : CTextMid());
        row(L"latest", st.latestVersion.empty() ? L"-" : toWide(st.latestVersion),
            st.state == UiState::UpdateAvailable ? CAmber()
            : (st.state == UiState::UpToDate ? CGreen() : CTextMid()));
        row(L"source", st.hasFeed && !st.feed.source.empty() ? toWide(st.feed.source)
                                                             : L"-",
            CTextMid());
        Color statusColor = CTeal();
        std::wstring statusLabel = shortStateLabel(st, statusColor);
        row(L"status", statusLabel, statusColor);

        int detailY = rowY + 2;
        int detailH = std::max(12, tr.bottom() - 7 - detailY);
        int maxLines = detailH >= 26 ? 2 : 1;
        Color detailColor = st.state == UiState::Error
                                ? col(255, 128, 148)
                                : (st.state == UiState::UpToDate ? col(140, 226, 190)
                                                                 : col(150, 210, 222));
        drawWrappedLimited(g, toWide(statusTextFor(st)), ui->fonts.termDetail, detailColor,
                           tx, detailY, tr.w - 20, maxLines, 13);
    }

    // Progress bar.
    {
        RectI pr = ui->progressRect;
        fillRect(g, pr, CTerm());
        strokeRect(g, pr, CLine());
        RectI inner = {pr.x + 2, pr.y + 2, pr.w - 4, pr.h - 4};
        Color fillA = CTeal(), fillB = CCyan();
        float frac = 0.0f;
        bool indeterminate = false;
        bool haveFill = true;
        switch (st.state) {
            case UiState::Checking:
                indeterminate = true; break;
            case UiState::UpdateAvailable:
                frac = 1.0f; fillA = col(255, 190, 30); fillB = col(255, 232, 110); break;
            case UiState::Downloading:
            case UiState::Verifying:
            case UiState::Extracting:
            case UiState::Applying:
                if (st.progress.total > 0 && st.progress.done <= st.progress.total) {
                    frac = (float)((double)st.progress.done / (double)st.progress.total);
                    if (st.state == UiState::Extracting) {
                        fillA = col(0, 210, 180); fillB = CGreen();
                    }
                } else {
                    indeterminate = true;
                    if (st.state == UiState::Applying) {
                        fillA = col(0, 200, 180); fillB = CGreen();
                    }
                }
                break;
            case UiState::UpToDate:
                frac = 1.0f; break;
            case UiState::Error:
                frac = 1.0f; fillA = col(150, 20, 36); fillB = col(255, 70, 90); break;
            default: haveFill = false; break;
        }
        if (frac < 0.0f) frac = 0.0f;
        if (frac > 1.0f) frac = 1.0f;

        int fillX = inner.x;
        int fillW = 0;
        if (indeterminate) {
            int segW = std::min(180, std::max(70, inner.w / 4));
            int travel = inner.w + segW;
            uint64_t tick = (uint64_t)GetTickCount64();
            int pos = (int)((tick / 9) % (uint64_t)travel);
            fillX = inner.x + pos - segW;
            fillW = segW;
        } else if (haveFill) {
            fillW = (int)((float)inner.w * frac);
        }
        if (fillW > 0) {
            GraphicsState stt = g.Save();
            g.SetClip(Rect(inner.x, inner.y, inner.w, inner.h));
            int drawX = fillX;
            int drawR = fillX + fillW;
            if (drawX < inner.x) drawX = inner.x;
            if (drawR > inner.right()) drawR = inner.right();
            int dw = drawR - drawX;
            if (dw > 0) {
                {
                    Color ca = fillA, cb = fillB;
                    LinearGradientBrush br(Point(drawX, inner.y), Point(drawR, inner.y), ca, cb);
                    g.FillRectangle(&br, drawX, inner.y, dw, inner.h);
                }
                // Overlay the PS1 BlueBarTile texture as a subtle vertical sheen
                // for the normal teal states; amber/red states keep their own
                // colour so the state reads at a glance.
                bool tealState = !(st.state == UiState::UpdateAvailable ||
                                   st.state == UiState::Error);
                if (ui->tex.blueBarTile && tealState) {
                    for (int x = drawX; x < drawR; x += 4) {
                        int w = std::min(4, drawR - x);
                        drawImageRect(g, ui->tex.blueBarTile, {x, inner.y, w, inner.h},
                                      0, 0, 1, 16);
                    }
                    SolidBrush tint(col(0, 229, 255, 40));
                    g.FillRectangle(&tint, drawX, inner.y, dw, inner.h);
                }
                if (!tealState) {
                    // gloss line across the coloured bar
                    fillRect(g, drawX, inner.y, dw, 2, col(255, 255, 255, 70));
                    fillRect(g, drawX, inner.y + inner.h - 2, dw, 2, col(0, 0, 0, 60));
                }
                // Glowing leading cap from BlueBarL.
                if (ui->tex.blueBarL && !indeterminate && tealState) {
                    int capW = std::min(16, inner.w);
                    int capX = std::min(std::max(drawX, inner.x), inner.right() - capW);
                    drawImageRect(g, ui->tex.blueBarL, {capX, inner.y - 1, capW, inner.h + 2},
                                  0, 0, 16, 16);
                }
            }
            g.Restore(stt);
        }
    }
}

// ---------------------------------------------------------------------------
// Tabs / patch notes / news
// ---------------------------------------------------------------------------
void drawTabs(GuiContext* ui, Graphics& g, const SharedState& st) {
    (void)st;
    auto tab = [&](int i, const wchar_t* label) {
        RectI r = ui->tabRect[i];
        bool active = ui->activeTab == i;
        int id = i == 0 ? ID_TAB_NOTES : ID_TAB_NEWS;
        bool hover = ui->hoverId == id && !active;
        bool pressed = ui->pressedId == id;
        drawBevel(g, r, !pressed, hover, false);
        if (active) {
            // Active tab uses the menu-area texture as a teal fill.
            if (ui->tex.blueArea) {
                drawImageRect(g, ui->tex.blueArea,
                              {r.x + 2, r.y + 2, r.w - 4, r.h - 4},
                              0, 0, (int)ui->tex.blueArea->GetWidth(), 1);
                SolidBrush ov(col(8, 52, 66, 90));
                g.FillRectangle(&ov, r.x + 2, r.y + 2, r.w - 4, r.h - 4);
                strokeRect(g, {r.x + 2, r.y + 2, r.w - 4, r.h - 4}, col(150, 230, 240, 130));
            } else {
                fillRect(g, {r.x + 2, r.y + 2, r.w - 4, r.h - 4}, col(58, 110, 128));
            }
            drawTextCentered(g, label, ui->fonts.tab, r, col(255, 255, 255), pressed ? 1.0f : 0.0f);
        } else {
            drawTextCentered(g, label, ui->fonts.tab, r, col(0, 0, 0), pressed ? 1.0f : 0.0f);
        }
    };
    tab(0, L"PATCH NOTES");
    tab(1, L"NEWS");

    // Install path hint + Settings button on the right of the tab strip.
    std::wstring path = L"INSTALL: " + toWide(ui->root);
    float pathRight = (float)(ui->settingsBtnRect.x - 12);
    float maxW = pathRight - (float)(ui->tabRect[1].right() + 16);
    if (maxW > 30) {
        std::wstring fit = ellipsize(g, path, ui->fonts.listDate, maxW);
        int th = (int)ui->fonts.listDate->GetHeight(&g);
        drawText(g, fit, ui->fonts.listDate, pathRight - textWidth(g, fit, ui->fonts.listDate),
                 (float)(ui->tabsRect.y + (ui->tabsRect.h - th) / 2), col(84, 154, 168));
    }
    bool setHover = ui->hoverId == ID_SETTINGS_BTN;
    bool setPressed = ui->pressedId == ID_SETTINGS_BTN;
    drawSilverButton(g, ui->settingsBtnRect, L"SETTINGS", ui->fonts.secondary, setHover,
                     setPressed, false);
}

void drawReleaseList(GuiContext* ui, Graphics& g, const SharedState& st) {
    RectI box = ui->releaseBox;
    RectI area = ui->releaseArea;
    drawArtPanel(ui, g, box, 190);
    strokeRect(g, box, CLine());
    // header
    fillRect(g, ui->releaseHeaderRect, col(4, 26, 34));
    drawSpacedText(g, L"RELEASE HISTORY", ui->fonts.listHeader,
                   (float)(ui->releaseHeaderRect.x + 10),
                   (float)(ui->releaseHeaderRect.y + 7), CCyan(), 0.8f);
    drawLine(g, box.x, ui->releaseHeaderRect.bottom(), box.right() - 1,
             ui->releaseHeaderRect.bottom(), CLine());

    const auto& releases = st.feed.releases;
    if (releases.empty()) {
        drawText(g, L"(no releases available)", ui->fonts.small,
                 (float)(area.x + 10), (float)(area.y + 10), CMuted());
        drawScrollbar(ui, g, ui->relSv, 1);
        return;
    }

    GraphicsState saved = g.Save();
    g.SetClip(RectF((REAL)(area.x + 1), (REAL)(area.y + 1), (REAL)(area.w - 2),
                    (REAL)(area.h - 2)));
    int first = std::max(0, ui->relSv.offset / kReleaseRowH - 1);
    for (int i = first; i < (int)releases.size(); ++i) {
        int y = area.y + i * kReleaseRowH - ui->relSv.offset;
        if (y > area.bottom()) break;
        if (y + kReleaseRowH < area.y) continue;
        RectI rr = {area.x, y, area.w, kReleaseRowH};
        bool selected = i == ui->selectedRelease;
        bool hover = (i == ui->hoverReleaseRow && ui->hoverId == 0);
        if (selected) {
            if (ui->tex.blueArea) {
                drawImageRect(g, ui->tex.blueArea, rr, 0, 0,
                              (int)ui->tex.blueArea->GetWidth(), 1);
                SolidBrush ov(col(6, 48, 62, 70));
                g.FillRectangle(&ov, rr.x, rr.y, rr.w, rr.h);
            } else {
                fillRect(g, rr, col(10, 126, 163));
            }
            fillRect(g, {rr.x, rr.y, 3, rr.h}, CTeal());
        } else if (hover) {
            fillRect(g, rr, col(0, 229, 255, 22));
            fillRect(g, {rr.x, rr.y, 2, rr.h}, col(0, 229, 255, 130));
        }
        Color vc = selected ? col(255, 255, 255) : CText();
        Color dc = selected ? col(214, 251, 255) : col(84, 158, 174);
        const ReleaseInfo& rel = releases[(size_t)i];
        int textX = rr.x + 12;
        int rightEdge = rr.right() - (ui->relSv.visible ? 16 : 8);
        std::wstring date = toWide(shortDate(rel.publishedAt));
        float dw = textWidth(g, date, ui->fonts.listDate);
        float verY = (float)rr.y + 9.0f;
        drawText(g, toWide(rel.version), ui->fonts.listVersion, (float)textX, verY, vc);
        if (!date.empty()) {
            drawText(g, date, ui->fonts.listDate, (float)rightEdge - dw,
                     (float)rr.y + 12.0f, dc);
        }
        if (i > 0) {
            drawLine(g, rr.x + 8, rr.y, rr.right() - 8, rr.y, col(6, 52, 64));
        }
    }
    g.Restore(saved);
    drawScrollbar(ui, g, ui->relSv, 1);
}

void drawNewsList(GuiContext* ui, Graphics& g, const SharedState& st) {
    RectI area = ui->newsArea;
    drawArtPanel(ui, g, area, 176);
    strokeRect(g, area, CLine());
    const auto& news = st.feed.news;
    if (news.empty()) {
        std::wstring msg = st.feed.newsError.empty()
                               ? L"(no news available)"
                               : L"(news unavailable: " + toWide(st.feed.newsError) + L")";
        drawText(g, ellipsize(g, msg, ui->fonts.newsTitle, (float)(area.w - 30)),
                 ui->fonts.newsTitle, (float)(area.x + 14), (float)(area.y + 14), CMuted());
    } else {
        GraphicsState saved = g.Save();
        g.SetClip(RectF((REAL)(area.x + 1), (REAL)(area.y + 1), (REAL)(area.w - 2),
                        (REAL)(area.h - 2)));
        int first = std::max(0, ui->newsSv.offset / kNewsRowH - 1);
        for (int i = first; i < (int)news.size(); ++i) {
            int y = area.y + i * kNewsRowH - ui->newsSv.offset;
            if (y > area.bottom()) break;
            if (y + kNewsRowH < area.y) continue;
            RectI rr = {area.x, y, area.w, kNewsRowH};
            bool selected = i == ui->selectedNews;
            bool hover = (i == ui->hoverNewsRow && ui->hoverId == 0);
            if (selected) {
                fillRect(g, rr, col(0, 229, 255, 38));
                fillRect(g, {rr.x, rr.y, 3, rr.h}, CTeal());
            } else if (hover) {
                fillRect(g, rr, col(0, 229, 255, 16));
                fillRect(g, {rr.x, rr.y, 2, rr.h}, col(0, 229, 255, 150));
            } else {
                fillRect(g, {rr.x + 1, rr.y + 8, 2, rr.h - 16}, col(0, 229, 255, 120));
            }
            if (i > 0) drawLine(g, rr.x + 8, rr.y, rr.right() - 8, rr.y, col(6, 52, 64));

            const NewsItem& n = news[(size_t)i];
            int leftPad = 18;
            int rightEdge = rr.right() - (ui->newsSv.visible ? 18 : 10);
            int textX = rr.x + leftPad;
            int dateW = 86;
            int titleMaxW = rightEdge - dateW - textX;

            Color tagBorder = CTeal();
            Color tagColor = CTeal();
            std::wstring tag = toWide(n.tag);
            std::wstring tagLower = tag;
            for (auto& ch : tagLower) ch = (wchar_t)towlower(ch);
            if (tagLower == L"new" || tagLower == L"build" || tagLower == L"game") {
                tagBorder = CGreen(); tagColor = CGreen();
            } else if (tagLower == L"hot" || tagLower == L"bug") {
                tagBorder = CBlood(); tagColor = CBlood();
            } else if (tagLower == L"sticky" || tagLower == L"map") {
                tagBorder = CAmber(); tagColor = CAmber();
            } else if (tagLower == L"help") {
                tagBorder = CCyan(); tagColor = CCyan();
            }
            float tagW = 0.0f;
            bool hasTag = !tag.empty();
            float titleX = (float)textX;
            if (hasTag) {
                tagW = std::max(26.0f, textWidth(g, tag, ui->fonts.newsTag) + 10.0f);
                RectI tr = {textX, rr.y + 8, (int)tagW, 15};
                fillRect(g, tr, col(0, 16, 20));
                strokeRect(g, tr, tagBorder);
                drawTextCentered(g, tag, ui->fonts.newsTag, tr, tagColor, -0.5f);
                titleX += tagW + 7.0f;
            }
            float titleAvail = (float)(textX + titleMaxW) - titleX;
            std::wstring title = ellipsize(g, toWide(n.title), ui->fonts.newsTitle,
                                           std::max(20.0f, titleAvail));
            drawText(g, title, ui->fonts.newsTitle, titleX, (float)(rr.y + 7),
                     selected ? col(255, 255, 255) : col(204, 240, 246));

            // Date on the right.
            std::wstring date = toWide(shortDate(n.date));
            drawTextRight(g, date, ui->fonts.newsMeta,
                          {rightEdge - dateW, rr.y + 8, dateW, 14}, col(88, 162, 178), 0);

            // Meta line.
            int metaY = rr.y + 33;
            std::wstring meta;
            if (!n.author.empty()) meta += L"by " + toWide(n.author);
            if (n.replies > 0) {
                if (!meta.empty()) meta += L"   //   ";
                meta += std::to_wstring(n.replies) + (n.replies == 1 ? L" reply" : L" replies");
            }
            if (meta.empty()) meta = L"ANGELS95 // AETHERNET";
            drawText(g, ellipsize(g, meta, ui->fonts.newsMeta, (float)(rightEdge - textX)),
                     ui->fonts.newsMeta, (float)textX, (float)metaY, col(110, 176, 190));
            if (n.sticky) {
                std::wstring sticon = L"STICKY";
                float sw = textWidth(g, sticon, ui->fonts.newsTag);
                drawText(g, sticon, ui->fonts.newsTag,
                         (float)rightEdge - sw, (float)(rr.y + 32), CAmber());
            }
        }
        g.Restore(saved);
    }
    drawScrollbar(ui, g, ui->newsSv, 3);

    // Bottom bar: hint + Open Thread button.
    RectI bar = {area.x, area.bottom() + 6, area.w, ui->innerRect.bottom() - (area.bottom() + 6)};
    drawText(g, L"Double-click a thread to open it in your browser.", ui->fonts.hint,
             (float)(bar.x + 4), (float)(bar.y + 7), CCyan());
    bool hasUrl = false;
    if (!news.empty() && ui->selectedNews >= 0 && (size_t)ui->selectedNews < news.size())
        hasUrl = !news[(size_t)ui->selectedNews].url.empty();
    bool openHover = ui->hoverId == ID_NEWS_OPEN && hasUrl;
    bool openPressed = ui->pressedId == ID_NEWS_OPEN && hasUrl;
    drawSilverButton(g, ui->newsOpenRect, L"OPEN THREAD", ui->fonts.secondary, openHover,
                     openPressed, !hasUrl);
}

void drawPanel(GuiContext* ui, Graphics& g, const SharedState& st) {
    drawBlueMenuFrame(g, ui, ui->panelRect, col(2, 12, 16));
    if (ui->activeTab == 0) {
        drawReleaseList(ui, g, st);
        drawNotesDoc(ui, g, st);
    } else {
        drawNewsList(ui, g, st);
    }
}

// ---------------------------------------------------------------------------
// Taskbar / start menu
// ---------------------------------------------------------------------------
void drawTaskbar(GuiContext* ui, Graphics& g) {
    RectI tb = ui->taskbarRect;
    fillRect(g, tb, CSilver());
    // top edge bevel (2px white like the website taskbar)
    fillRect(g, tb.x, tb.y, tb.w, 2, CHi());
    drawLine(g, tb.x, tb.y + 2, tb.right() - 1, tb.y + 2, col(128, 128, 128));

    // START button.
    bool startActive = ui->startMenuOpen || ui->pressedId == ID_TASK_START;
    bool startHover = ui->hoverId == ID_TASK_START;
    drawBevel(g, ui->startRect, !startActive, startHover, false);
    if (startActive) {
        fillRect(g, {ui->startRect.x + 2, ui->startRect.y + 2,
                     ui->startRect.w - 4, ui->startRect.h - 4}, col(184, 184, 184));
    }
    RectI glyph = {ui->startRect.x + 8, ui->startRect.y + 6, 16, 16};
    fillRect(g, glyph, col(0, 0, 0));
    strokeRect(g, glyph, CLine());
    fillRect(g, {glyph.x + 4, glyph.y + 4, 8, 8}, CTeal());
    drawText(g, L"START", ui->fonts.taskStart, (float)(glyph.right() + 6),
             (float)(ui->startRect.y + 6), col(0, 0, 0));

    // Active task button.
    bool taskHover = ui->hoverId == ID_TASK_BTN;
    drawBevel(g, ui->taskBtnRect, false, taskHover, false);
    fillRect(g, {ui->taskBtnRect.x + 2, ui->taskBtnRect.y + 2,
                 ui->taskBtnRect.w - 4, ui->taskBtnRect.h - 4}, col(184, 184, 184));
    drawText(g, L"\u25C6  ANGELS95 // LAUNCHER", ui->fonts.taskTitle,
             (float)(ui->taskBtnRect.x + 9), (float)(ui->taskBtnRect.y + 7), col(0, 0, 0));

    // Clock (inset bevel).
    drawInsetBevel(g, ui->clockRect, CSilver());
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[32];
    std::swprintf(buf, 32, L"%02u:%02u:%02u", (unsigned)st.wHour, (unsigned)st.wMinute,
                  (unsigned)st.wSecond);
    drawTextCentered(g, buf, ui->fonts.clock, ui->clockRect, col(0, 0, 0));
}

void drawStartMenu(GuiContext* ui, Graphics& g) {
    RectI r = ui->startMenuRect;
    // shadow
    SolidBrush sh(col(0, 0, 0, 140));
    g.FillRectangle(&sh, r.x + 4, r.y + 4, r.w, r.h);
    drawBevel(g, r, true, false, false);
    // vertical gradient title strip
    RectI strip = {r.x + 3, r.y + 3, 28, r.h - 6};
    {
        Color c1 = col(0, 80, 106);
        Color c2 = col(0, 180, 228);
        LinearGradientBrush br(Point(strip.x, strip.y), Point(strip.x, strip.bottom()), c1, c2);
        g.FillRectangle(&br, strip.x, strip.y, strip.w, strip.h);
    }
    const wchar_t* brand = L"ANGELS95 OS";
    float by = (float)(strip.y + 9);
    for (size_t i = 0; brand[i]; ++i) {
        std::wstring ch(1, brand[i]);
        if (brand[i] == L' ') {
            by += 8.0f;
            continue;
        }
        float cw = textWidth(g, ch, ui->fonts.taskStart);
        drawText(g, ch, ui->fonts.taskStart, (float)strip.x + ((float)strip.w - cw) * 0.5f,
                 by, col(0, 0, 0));
        by += 14.0f;
    }

    const wchar_t* labels[6] = {L"Check for Updates", L"Open Forum", L"GitHub Releases",
                                L"Open Install Folder", L"Settings / Install Path",
                                L"Exit Launcher"};
    const int ids[6] = {ID_START_CHECK, ID_START_FORUM, ID_START_GITHUB, ID_START_FOLDER,
                        ID_START_SETTINGS, ID_START_EXIT};
    bool busy = false;
    {
        std::lock_guard<std::mutex> lock(ui->mtx);
        busy = isBusy(ui->shared.state);
    }
    for (int i = 0; i < 6; ++i) {
        RectI ir = ui->startMenuItem[i];
        bool hover = ui->hoverId == ids[i];
        bool disabled = (i == 0 && busy);
        if (hover && !disabled) {
            fillRect(g, ir, CTeal());
            drawText(g, labels[i], ui->fonts.startItem, (float)(ir.x + 28), (float)(ir.y + 6),
                     col(0, 0, 0));
        } else {
            drawText(g, labels[i], ui->fonts.startItem, (float)(ir.x + 28), (float)(ir.y + 6),
                     disabled ? col(120, 120, 120) : col(0, 0, 0));
        }
        // small icon square
        RectI ic = {ir.x + 4, ir.y + 6, 16, 16};
        fillRect(g, ic, col(0, 16, 22));
        strokeRect(g, ic, hover && !disabled ? col(0, 0, 0) : CLine());
        if (i == 0) {
            fillRect(g, {ic.x + 4, ic.y + 4, 8, 8}, CTeal());
        } else if (i == 1) {
            fillRect(g, {ic.x + 3, ic.y + 4, 10, 2}, CTeal());
            fillRect(g, {ic.x + 3, ic.y + 8, 10, 2}, CTeal());
        } else if (i == 2) {
            fillRect(g, {ic.x + 5, ic.y + 6, 6, 6}, CTeal());
            fillRect(g, {ic.x + 7, ic.y + 3, 2, 10}, CTeal());
        } else if (i == 3) {
            strokeRect(g, {ic.x + 4, ic.y + 5, 8, 7}, CTeal());
            fillRect(g, {ic.x + 6, ic.y + 3, 4, 2}, CTeal());
        } else if (i == 4) {
            // sliders / settings glyph
            fillRect(g, {ic.x + 3, ic.y + 4, 10, 2}, CTeal());
            fillRect(g, {ic.x + 5, ic.y + 3, 3, 4}, CTeal());
            fillRect(g, {ic.x + 3, ic.y + 10, 10, 2}, CTeal());
            fillRect(g, {ic.x + 8, ic.y + 9, 3, 4}, CTeal());
        } else {
            drawLine(g, ic.x + 4, ic.y + 4, ic.x + 11, ic.y + 11, CBlood(), 2.0f);
            drawLine(g, ic.x + 11, ic.y + 4, ic.x + 4, ic.y + 11, CBlood(), 2.0f);
        }
        if (i == 0 || i == 3 || i == 4) {
            drawLine(g, r.x + 36, ir.bottom() + 1, r.right() - 6, ir.bottom() + 1,
                     col(128, 128, 128));
        }
    }
    // Footer
    int fy = r.bottom() - 24;
    drawLine(g, r.x + 36, fy, r.right() - 6, fy, col(128, 128, 128));
    std::wstring ver = toWide(std::string("PATCHER v") + kPatcherVersion);
    drawText(g, ver, ui->fonts.listDate, (float)(r.x + 42), (float)(fy + 7),
             col(80, 80, 90));
}

// ---------------------------------------------------------------------------
// Settings modal / text input view
// ---------------------------------------------------------------------------
bool settingsBusy(GuiContext* ui) {
    bool busy = false;
    {
        std::lock_guard<std::mutex> lock(ui->mtx);
        busy = isBusy(ui->shared.state);
    }
    return busy && !ui->deferredStartCheck;
}

struct InputView {
    int scrollStart = 0;
    int visibleChars = 1;
    float charW = 8.0f;
};

InputView computeInputView(GuiContext* ui, Graphics& g) {
    InputView v;
    v.charW = textWidth(g, L"0", ui->fonts.input);
    if (v.charW <= 0.0f) v.charW = 8.0f;
    int innerW = std::max(10, ui->settingsFieldRect.w - 16);
    v.visibleChars = std::max(1, (int)((float)innerW / v.charW));
    int caret = (int)std::min(ui->settingsCaret, ui->settingsPath.size());
    int len = (int)ui->settingsPath.size();
    if (caret >= v.visibleChars) v.scrollStart = caret - v.visibleChars + 1;
    if (v.scrollStart < 0) v.scrollStart = 0;
    if (v.scrollStart > len) v.scrollStart = len;
    return v;
}

void drawSettings(GuiContext* ui, Graphics& g) {
    RectI r = ui->settingsRect;
    SolidBrush shadow(col(0, 0, 0, 160));
    g.FillRectangle(&shadow, r.x + 6, r.y + 6, r.w, r.h);
    drawBevel(g, r, true, false, false);
    strokeRect(g, {r.x + 1, r.y + 1, r.w - 2, r.h - 2}, col(128, 128, 128));

    // Title bar.
    RectI tr = ui->settingsTitleRect;
    {
        Color c1 = col(0, 62, 86);
        Color c2 = col(0, 150, 196);
        LinearGradientBrush br(Point(tr.x, tr.y), Point(tr.right(), tr.y), c1, c2);
        g.FillRectangle(&br, tr.x, tr.y, tr.w, tr.h);
    }
    drawLine(g, tr.x, tr.bottom(), tr.right() - 1, tr.bottom(), col(0, 40, 54));
    RectI ic = {tr.x + 4, tr.y + 5, 16, 16};
    fillRect(g, ic, col(0, 16, 22));
    strokeRect(g, ic, CTeal());
    fillRect(g, {ic.x + 3, ic.y + 5, 10, 2}, CTeal());
    fillRect(g, {ic.x + 5, ic.y + 3, 3, 5}, CTeal());
    fillRect(g, {ic.x + 3, ic.y + 10, 10, 2}, CTeal());
    fillRect(g, {ic.x + 8, ic.y + 9, 3, 5}, CTeal());
    drawSpacedText(g, L"ANGELS95 // SETTINGS - INSTALL PATH", ui->fonts.taskStart,
                   (float)(tr.x + 27), (float)(tr.y + 6), CTeal(), 1.1f);

    RectI cr = ui->settingsCloseRect;
    bool closeHover = ui->hoverId == ID_SETTINGS_CLOSE;
    bool closePressed = ui->pressedId == ID_SETTINGS_CLOSE;
    drawBevel(g, cr, !closePressed, closeHover, false);
    Color ink = CBlack();
    if (closeHover && !closePressed) {
        fillRect(g, {cr.x + 2, cr.y + 2, cr.w - 4, cr.h - 4}, col(160, 34, 48));
        ink = col(255, 240, 240);
    }
    {
        Pen p(ink, 1.5f);
        int cx = cr.x + cr.w / 2;
        int cy = cr.y + cr.h / 2 + (closePressed ? 1 : 0);
        g.DrawLine(&p, cx - 3, cy - 3, cx + 3, cy + 3);
        g.DrawLine(&p, cx + 3, cy - 3, cx - 3, cy + 3);
    }

    // Body.
    RectI br = ui->settingsBodyRect;
    drawArtPanel(ui, g, br, 220);
    strokeRect(g, br, CLine());
    drawLine(g, br.x, br.y, br.right() - 1, br.y, CBlack());
    drawLine(g, br.x, br.y, br.x, br.bottom() - 1, CBlack());
    drawLine(g, br.x, br.bottom() - 1, br.right() - 1, br.bottom() - 1, CHi());
    drawLine(g, br.right() - 1, br.y, br.right() - 1, br.bottom() - 1, CHi());

    RectI si = ui->settingsInnerRect;
    drawSpacedText(g, L"INSTALL LOCATION", ui->fonts.notesH2, (float)si.x,
                   (float)(si.y + 1), CTeal(), 2.0f);
    drawText(g, L"Choose where Angels95 is installed, updated and launched from.",
             ui->fonts.hint, (float)si.x, (float)(si.y + 29), CCyan());
    drawText(g, ellipsize(g, L"This folder holds System\\ and GameData\\. On first install it is created if missing.",
                          ui->fonts.small, (float)si.w),
             ui->fonts.small, (float)si.x, (float)(si.y + 47), CTextMid());
    drawSpacedText(g, L"INSTALL ROOT FOLDER", ui->fonts.listHeader, (float)si.x,
                   (float)(si.y + 71), col(120, 200, 214), 0.8f);

    // Path input field.
    RectI fr = ui->settingsFieldRect;
    fillRect(g, fr, CTerm());
    strokeRect(g, fr, CTeal());
    strokeRect(g, {fr.x + 1, fr.y + 1, fr.w - 2, fr.h - 2}, col(0, 80, 100));
    {
        GraphicsState saved = g.Save();
        g.SetClip(RectF((REAL)(fr.x + 3), (REAL)(fr.y + 3), (REAL)(fr.w - 6),
                        (REAL)(fr.h - 6)));
        InputView v = computeInputView(ui, g);
        float tx = (float)(fr.x + 8);
        float ty = (float)fr.y + ((float)fr.h - ui->fonts.input->GetHeight(&g)) * 0.5f;
        std::wstring shown = ui->settingsPath.substr((size_t)v.scrollStart);
        drawText(g, shown, ui->fonts.input, tx, ty, CText());
        if (((GetTickCount64() / 500) & 1) == 0) {
            int caret = (int)std::min(ui->settingsCaret, ui->settingsPath.size());
            float cx = tx + (float)(caret - v.scrollStart) * v.charW;
            fillRect(g, (int)cx, fr.y + 6, 2, fr.h - 12, CTeal());
        }
        g.Restore(saved);
    }

    bool bHover = ui->hoverId == ID_SETTINGS_BROWSE;
    bool bPressed = ui->pressedId == ID_SETTINGS_BROWSE;
    drawSilverButton(g, ui->settingsBrowseRect, L"Browse...", ui->fonts.secondary, bHover,
                     bPressed, false);

    // Live validation / hint messages.
    std::wstring status;
    Color statusColor = CTextMid();
    if (!ui->settingsError.empty()) {
        status = toWide(ui->settingsError);
        statusColor = CBlood();
    } else {
        std::wstring raw = trimWs(ui->settingsPath);
        if (raw.size() >= 2 && raw.front() == L'"' && raw.back() == L'"')
            raw = trimWs(raw.substr(1, raw.size() - 2));
        std::string p = wideToUtf8(raw);
        if (p.empty()) {
            status = L"Install path cannot be empty.";
            statusColor = CAmber();
        } else if (fileExists(p) || (pathExists(p) && !directoryExists(p))) {
            status = L"That path is a file, not a folder.";
            statusColor = CBlood();
        } else {
            std::string abs = absolutePath(p);
            if (directoryExists(joinPath(abs, "System"))) {
                std::string ver = readInstalledVersion(abs);
                if (!findGameExecutable(abs).empty()) {
                    status = ver.empty() ? L"Angels95 is installed here."
                                         : (L"Angels95 " + toWide(ver) + L" found here.");
                    statusColor = CGreen();
                } else {
                    status = L"System\\ folder found - not a complete install yet.";
                    statusColor = CAmber();
                }
            } else if (directoryExists(abs)) {
                status = L"Folder exists - Angels95 is not installed here yet.";
                statusColor = CTextMid();
            } else {
                status = L"Folder does not exist yet - it will be created when installing.";
                statusColor = CTextMid();
            }
        }
        if (settingsBusy(ui)) {
            status = L"Update in progress - wait before changing the install path.";
            statusColor = CAmber();
        }
    }
    int statusY = si.y + 130;
    drawText(g, ellipsize(g, status, ui->fonts.small, (float)(si.w - 4)),
             ui->fonts.small, (float)si.x, (float)statusY, statusColor);
    std::wstring defHint = L"Default: " + toWide(defaultInstallRoot());
    drawText(g, ellipsize(g, defHint, ui->fonts.listDate, (float)(si.w - 4)),
             ui->fonts.listDate, (float)si.x, (float)(statusY + 21), CMuted());

    // Keyboard hint above the buttons.
    {
        const std::wstring kb = L"ENTER = SAVE & APPLY   ESC = CANCEL";
        float kw = textWidth(g, kb, ui->fonts.listDate);
        drawText(g, kb, ui->fonts.listDate, (float)si.right() - kw,
                 (float)(ui->settingsSaveRect.y - 16), col(84, 154, 168));
    }

    // Buttons.
    bool busy = settingsBusy(ui);
    bool dHover = ui->hoverId == ID_SETTINGS_DEFAULT;
    bool dPressed = ui->pressedId == ID_SETTINGS_DEFAULT;
    drawSilverButton(g, ui->settingsDefaultRect, L"Use Default", ui->fonts.secondary,
                     dHover, dPressed, false);
    bool cHover = ui->hoverId == ID_SETTINGS_CANCEL;
    bool cPressed = ui->pressedId == ID_SETTINGS_CANCEL;
    drawSilverButton(g, ui->settingsCancelRect, L"Cancel", ui->fonts.secondary, cHover,
                     cPressed, false);
    bool sHover = ui->hoverId == ID_SETTINGS_SAVE && !busy;
    bool sPressed = ui->pressedId == ID_SETTINGS_SAVE && !busy;
    drawTexturedButton(g, ui->tex.blueButton, ui->settingsSaveRect, L"SAVE & APPLY",
                       ui->fonts.tab, sHover, sPressed, busy, false);
}

// ---------------------------------------------------------------------------
// Main paint
// ---------------------------------------------------------------------------
void paintAll(GuiContext* ui, Graphics& g) {
    SharedState st;
    {
        std::lock_guard<std::mutex> lock(ui->mtx);
        st = ui->shared;
    }
    ensureDoc(ui);
    updateMetrics(ui);

    g.SetSmoothingMode(SmoothingModeNone);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    g.SetInterpolationMode(InterpolationModeNearestNeighbor);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);

    drawDesktopBackdrop(ui, g);
    drawWindowChrome(ui, g, st);
    drawHero(ui, g, st);
    drawTabs(ui, g, st);
    drawPanel(ui, g, st);
    drawTaskbar(ui, g);
    if (ui->startMenuOpen) drawStartMenu(ui, g);
    if (ui->settingsOpen) {
        SolidBrush scrim(col(0, 0, 0, 150));
        g.FillRectangle(&scrim, 0, 0, ui->clientW, ui->clientH);
        drawSettings(ui, g);
    }
}

// ---------------------------------------------------------------------------
// Interaction
// ---------------------------------------------------------------------------
bool actionEnabled(const SharedState& st) {
    if (isBusy(st.state)) return false;
    if (st.state == UiState::UpToDate && !st.installedPresent) return true;
    return true;
}

int scrollPartAt(const ScrollView& sv, int x, int y) {
    SBarGeom b = computeBar(sv);
    if (!b.visible) return 0;
    if (x < b.track.x || x >= b.track.right() || y < b.track.y || y >= b.track.bottom())
        return 0;
    if (b.up.contains(x, y)) return 1;
    if (b.down.contains(x, y)) return 2;
    if (b.thumb.contains(x, y)) return 4;
    return 3;
}

HitInfo hitTest(GuiContext* ui, int x, int y) {
    HitInfo h;
    if (ui->settingsOpen) {
        if (ui->settingsCloseRect.contains(x, y)) { h.id = ID_SETTINGS_CLOSE; return h; }
        if (ui->settingsFieldRect.contains(x, y)) { h.id = ID_SETTINGS_FIELD; return h; }
        if (ui->settingsBrowseRect.contains(x, y)) { h.id = ID_SETTINGS_BROWSE; return h; }
        if (ui->settingsDefaultRect.contains(x, y)) { h.id = ID_SETTINGS_DEFAULT; return h; }
        if (ui->settingsSaveRect.contains(x, y)) { h.id = ID_SETTINGS_SAVE; return h; }
        if (ui->settingsCancelRect.contains(x, y)) { h.id = ID_SETTINGS_CANCEL; return h; }
        return h;
    }
    if (ui->startMenuOpen) {
        const int ids[6] = {ID_START_CHECK, ID_START_FORUM, ID_START_GITHUB, ID_START_FOLDER,
                            ID_START_SETTINGS, ID_START_EXIT};
        for (int i = 0; i < 6; ++i) {
            if (ui->startMenuItem[i].contains(x, y)) {
                h.id = ids[i];
                return h;
            }
        }
        if (ui->startRect.contains(x, y)) {
            h.id = ID_TASK_START;
            return h;
        }
        return h;
    }
    // Title bar buttons first.
    const int tids[3] = {ID_TITLE_MIN, ID_TITLE_MAX, ID_TITLE_CLOSE};
    for (int i = 0; i < 3; ++i) {
        if (ui->titleBtn[i].contains(x, y)) {
            h.id = tids[i];
            return h;
        }
    }
    if (ui->startRect.contains(x, y)) { h.id = ID_TASK_START; return h; }
    if (ui->taskBtnRect.contains(x, y)) { h.id = ID_TASK_BTN; return h; }
    if (ui->actionRect.contains(x, y)) { h.id = ID_ACTION; return h; }
    if (ui->checkRect.contains(x, y)) { h.id = ID_CHECK; return h; }
    if (ui->forumRect.contains(x, y)) { h.id = ID_FORUM; return h; }
    if (ui->githubRect.contains(x, y)) { h.id = ID_GITHUB; return h; }
    if (ui->folderRect.contains(x, y)) { h.id = ID_FOLDER; return h; }
    if (ui->tabRect[0].contains(x, y)) { h.id = ID_TAB_NOTES; return h; }
    if (ui->tabRect[1].contains(x, y)) { h.id = ID_TAB_NEWS; return h; }
    if (ui->settingsBtnRect.contains(x, y)) { h.id = ID_SETTINGS_BTN; return h; }
    if (ui->activeTab == 1 && ui->newsOpenRect.contains(x, y)) {
        h.id = ID_NEWS_OPEN;
        return h;
    }

    if (ui->activeTab == 0) {
        int p = scrollPartAt(ui->relSv, x, y);
        if (p) {
            h.scrollView = 1; h.scrollPart = p; return h;
        }
        if (ui->notesArea.contains(x, y)) {
            p = scrollPartAt(ui->notesSv, x, y);
            if (p) {
                h.scrollView = 2; h.scrollPart = p; return h;
            }
        }
        if (ui->releaseArea.contains(x, y)) {
            int row = (y - ui->releaseArea.y + ui->relSv.offset) / kReleaseRowH;
            size_t n = 0;
            { std::lock_guard<std::mutex> lock(ui->mtx); n = ui->shared.feed.releases.size(); }
            if (row >= 0 && (size_t)row < n) h.row = row;
            return h;
        }
    } else {
        int p = scrollPartAt(ui->newsSv, x, y);
        if (p) {
            h.scrollView = 3; h.scrollPart = p; return h;
        }
        if (ui->newsArea.contains(x, y)) {
            int row = (y - ui->newsArea.y + ui->newsSv.offset) / kNewsRowH;
            size_t n = 0;
            { std::lock_guard<std::mutex> lock(ui->mtx); n = ui->shared.feed.news.size(); }
            if (row >= 0 && (size_t)row < n) h.row = row;
            return h;
        }
    }
    return h;
}

bool isClickableId(GuiContext* ui, int id, const SharedState& st) {
    switch (id) {
        case ID_ACTION: return actionEnabled(st);
        case ID_CHECK: return !isBusy(st.state);
        case ID_FORUM:
        case ID_GITHUB:
        case ID_FOLDER:
        case ID_TAB_NOTES:
        case ID_TAB_NEWS:
        case ID_TITLE_MIN:
        case ID_TITLE_MAX:
        case ID_TITLE_CLOSE:
        case ID_TASK_START:
        case ID_TASK_BTN:
        case ID_START_FORUM:
        case ID_START_GITHUB:
        case ID_START_FOLDER:
        case ID_START_SETTINGS:
        case ID_START_EXIT:
        case ID_SETTINGS_BTN:
        case ID_SETTINGS_FIELD:
        case ID_SETTINGS_CLOSE:
        case ID_SETTINGS_BROWSE:
        case ID_SETTINGS_DEFAULT:
        case ID_SETTINGS_CANCEL:
            return true;
        case ID_SETTINGS_SAVE:
            return !settingsBusy(ui);
        case ID_START_CHECK:
            return !isBusy(st.state);
        case ID_NEWS_OPEN: {
            std::lock_guard<std::mutex> lock(ui->mtx);
            const auto& news = ui->shared.feed.news;
            return ui->selectedNews >= 0 && (size_t)ui->selectedNews < news.size() &&
                   !news[(size_t)ui->selectedNews].url.empty();
        }
        default: return false;
    }
}

bool isClickableAt(GuiContext* ui, int x, int y) {
    SharedState st;
    {
        std::lock_guard<std::mutex> lock(ui->mtx);
        st = ui->shared;
    }
    HitInfo h = hitTest(ui, x, y);
    if (h.id) return isClickableId(ui, h.id, st);
    if (h.scrollPart) return true;
    if (h.row >= 0) return true;
    return false;
}

struct HoverState {
    int id = 0;
    int relRow = -1;
    int newsRow = -1;
    int scrollPart = 0;
    int scrollView = 0;
    bool operator==(const HoverState& o) const {
        return id == o.id && relRow == o.relRow && newsRow == o.newsRow &&
               scrollPart == o.scrollPart && scrollView == o.scrollView;
    }
};

HoverState computeHover(GuiContext* ui, int x, int y) {
    HoverState hs;
    if (x < 0 || y < 0 || x >= ui->clientW || y >= ui->clientH) return hs;
    updateMetrics(ui);
    HitInfo h = hitTest(ui, x, y);
    hs.id = h.id;
    hs.relRow = h.row;
    hs.newsRow = h.row;
    hs.scrollPart = h.scrollPart;
    hs.scrollView = h.scrollView;
    // Only treat release rows as hover when tab 0 and not on scrollbar.
    if (ui->activeTab != 0) hs.relRow = -1;
    if (ui->activeTab != 1) hs.newsRow = -1;
    return hs;
}

void applyHover(GuiContext* ui, int x, int y) {
    HoverState hs = computeHover(ui, x, y);
    if (hs.id != ui->hoverId || hs.relRow != ui->hoverReleaseRow ||
        hs.newsRow != ui->hoverNewsRow || hs.scrollPart != ui->hoverScrollPart ||
        hs.scrollView != ui->hoverScrollView) {
        ui->hoverId = hs.id;
        ui->hoverReleaseRow = hs.relRow;
        ui->hoverNewsRow = hs.newsRow;
        ui->hoverScrollPart = hs.scrollPart;
        ui->hoverScrollView = hs.scrollView;
        if (ui->hwnd) InvalidateRect(ui->hwnd, nullptr, FALSE);
    }
}

void refreshUi(bool rebuildLists);
void startCheck(HWND hwnd, bool autoUpdate);
void startApply(HWND hwnd);
void launchGameFromGui(HWND hwnd);
void openSelectedNews();

// ---------------------------------------------------------------------------
// Settings modal (install path)
// ---------------------------------------------------------------------------
void applyInstallRootToUi(GuiContext* ui, const std::string& newRoot) {
    std::string installed = readInstalledVersion(newRoot);
    bool present = !findGameExecutable(newRoot).empty();
    std::lock_guard<std::mutex> lock(ui->mtx);
    ui->shared.installedVersion = installed;
    ui->shared.installedPresent = present;
    if (ui->shared.hasFeed && !ui->shared.feed.latest.version.empty()) {
        bool available = isUpdateAvailable(installed, ui->shared.feed.latest.version);
        ui->shared.updateAvailable = available;
        ui->shared.appliedThisSession = false;
        if (available) {
            ui->shared.state = UiState::UpdateAvailable;
            ui->shared.progress = UpdateProgress{
                UpdateProgress::Checking, 0, 0,
                present ? ("Update available: " + installed + " -> " + ui->shared.feed.latest.version)
                        : ("Install Angels95 " + ui->shared.feed.latest.version)};
        } else {
            ui->shared.state = UiState::UpToDate;
            ui->shared.progress = UpdateProgress{UpdateProgress::Done, 1, 1, "Up to date"};
        }
    }
}

void closeSettings(GuiContext* ui) {
    ui->settingsOpen = false;
    ui->settingsFirstRun = false;
    ui->settingsError.clear();
    ui->pressedId = 0;
    ui->captureKind = CaptureKind::None;
    if (ui->deferredStartCheck) {
        ui->deferredStartCheck = false;
        if (ui->hwnd) startCheck(ui->hwnd, ui->autoUpdate);
    }
    if (ui->hwnd) InvalidateRect(ui->hwnd, nullptr, FALSE);
}

void openSettings(GuiContext* ui, bool firstRun) {
    ui->settingsOpen = true;
    ui->settingsFirstRun = firstRun;
    ui->startMenuOpen = false;
    ui->settingsPath = toWide(ui->root);
    ui->settingsCaret = ui->settingsPath.size();
    ui->settingsError.clear();
    ui->pressedId = 0;
    ui->captureKind = CaptureKind::None;
    ui->lastCaretBlink = (int)((GetTickCount64() / 500) & 1);
    if (ui->hwnd) InvalidateRect(ui->hwnd, nullptr, FALSE);
}

void setSettingsCaretFromPoint(GuiContext* ui, int x) {
    if (!ui->hwnd) return;
    HDC hdc = GetDC(ui->hwnd);
    if (!hdc) return;
    {
        Graphics g(hdc);
        InputView v = computeInputView(ui, g);
        int dx = x - (ui->settingsFieldRect.x + 8);
        int idx = v.scrollStart;
        if (dx > 0) idx += (int)((float)dx / v.charW + 0.5f);
        int len = (int)ui->settingsPath.size();
        if (idx < 0) idx = 0;
        if (idx > len) idx = len;
        ui->settingsCaret = (size_t)idx;
    }
    ReleaseDC(ui->hwnd, hdc);
    ui->lastCaretBlink = (int)((GetTickCount64() / 500) & 1);
}

void pasteSettingsPath(GuiContext* ui) {
    if (!ui->hwnd || !OpenClipboard(ui->hwnd)) return;
    std::wstring text;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const wchar_t* p = (const wchar_t*)GlobalLock(h);
        if (p) {
            text = p;
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    for (auto& ch : text) {
        if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
    }
    text.erase(std::remove_if(text.begin(), text.end(),
                              [](wchar_t c) { return c < 32; }),
               text.end());
    if (ui->settingsCaret > ui->settingsPath.size()) ui->settingsCaret = ui->settingsPath.size();
    const size_t kMaxPath = 1024;
    if (ui->settingsPath.size() + text.size() > kMaxPath) {
        if (ui->settingsPath.size() >= kMaxPath) text.clear();
        else text.resize(kMaxPath - ui->settingsPath.size());
    }
    ui->settingsPath.insert(ui->settingsCaret, text);
    ui->settingsCaret += text.size();
    ui->settingsError.clear();
    ui->lastCaretBlink = (int)((GetTickCount64() / 500) & 1);
}

int CALLBACK browseFolderCallback(HWND hwnd, UINT msg, LPARAM, LPARAM data) {
    if (msg == BFFM_INITIALIZED && data)
        SendMessageW(hwnd, BFFM_SETSELECTIONW, TRUE, data);
    return 0;
}

std::string browseForFolder(HWND owner, const std::string& initial) {
    std::string start = initial;
    while (!start.empty() && !directoryExists(start)) {
        std::string parent = parentPath(start);
        if (parent.empty() || parent == start) break;
        start = parent;
    }
    std::wstring startW = toWide(start);
    BROWSEINFOW bi{};
    bi.hwndOwner = owner;
    bi.lpszTitle = L"Select the Angels95 install folder";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_EDITBOX;
    bi.lpfn = browseFolderCallback;
    bi.lParam = (LPARAM)(startW.empty() ? nullptr : startW.c_str());
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    std::string out;
    if (pidl) {
        wchar_t buf[32768];
        buf[0] = 0;
        if (SHGetPathFromIDListW(pidl, buf)) out = wideToUtf8(buf);
        CoTaskMemFree(pidl);
    }
    if (SUCCEEDED(hr)) CoUninitialize();
    return out;
}

void browseSettingsPath(GuiContext* ui) {
    std::wstring raw = trimWs(ui->settingsPath);
    if (raw.size() >= 2 && raw.front() == L'"' && raw.back() == L'"')
        raw = trimWs(raw.substr(1, raw.size() - 2));
    std::string cur = wideToUtf8(raw);
    if (!cur.empty()) cur = absolutePath(cur);
    std::string picked = browseForFolder(ui->hwnd, cur);
    if (!picked.empty()) {
        ui->settingsPath = toWide(picked);
        ui->settingsCaret = ui->settingsPath.size();
        ui->settingsError.clear();
        ui->lastCaretBlink = (int)((GetTickCount64() / 500) & 1);
    }
}

bool isValidInstallPathChars(const std::string& p) {
    for (size_t i = 0; i < p.size(); ++i) {
        char c = p[i];
        if (c == '<' || c == '>' || c == '|' || c == '?' || c == '*' || c == '"') return false;
        if (c == ':' && i != 1) return false;
    }
    return true;
}

void saveSettings(GuiContext* ui) {
    if (settingsBusy(ui)) {
        ui->settingsError = "Wait for the current update to finish before changing the path.";
        if (ui->hwnd) InvalidateRect(ui->hwnd, nullptr, FALSE);
        return;
    }
    std::wstring raw = trimWs(ui->settingsPath);
    if (raw.size() >= 2 && raw.front() == L'"' && raw.back() == L'"')
        raw = trimWs(raw.substr(1, raw.size() - 2));
    if (raw.empty()) {
        ui->settingsError = "Install path cannot be empty.";
        if (ui->hwnd) InvalidateRect(ui->hwnd, nullptr, FALSE);
        return;
    }
    std::string p = wideToUtf8(raw);
    if (p.empty() || !isValidInstallPathChars(p)) {
        ui->settingsError = "Path contains characters that are not allowed.";
        if (ui->hwnd) InvalidateRect(ui->hwnd, nullptr, FALSE);
        return;
    }
    if (fileExists(p) || (pathExists(p) && !directoryExists(p))) {
        ui->settingsError = "That path is a file, not a folder.";
        if (ui->hwnd) InvalidateRect(ui->hwnd, nullptr, FALSE);
        return;
    }
    p = absolutePath(p);
    if (!saveInstallRoot(p)) {
        ui->settingsError = "Could not save settings to " + patcherSettingsPath();
        if (ui->hwnd) InvalidateRect(ui->hwnd, nullptr, FALSE);
        return;
    }
    ui->root = p;
    ui->settingsError.clear();
    applyInstallRootToUi(ui, p);
    closeSettings(ui);
    if (ui->hwnd) InvalidateRect(ui->hwnd, nullptr, FALSE);
}

void selectRelease(GuiContext* ui, int index) {
    if (index < 0) return;
    {
        std::lock_guard<std::mutex> lock(ui->mtx);
        if ((size_t)index >= ui->shared.feed.releases.size()) return;
    }
    if (ui->selectedRelease != index) {
        ui->selectedRelease = index;
        ui->notesSv.offset = 0;
        ui->docDirty = true;
        ensureDoc(ui);
    }
    // Keep selected row visible.
    int top = index * kReleaseRowH;
    int bottom = top + kReleaseRowH;
    if (top < ui->relSv.offset) ui->relSv.offset = top;
    if (bottom > ui->relSv.offset + ui->relSv.pageH)
        ui->relSv.offset = bottom - ui->relSv.pageH;
    clampScroll(ui->relSv);
}

void selectNews(GuiContext* ui, int index) {
    if (index < 0) return;
    {
        std::lock_guard<std::mutex> lock(ui->mtx);
        if ((size_t)index >= ui->shared.feed.news.size()) return;
    }
    ui->selectedNews = index;
    int top = index * kNewsRowH;
    int bottom = top + kNewsRowH;
    if (top < ui->newsSv.offset) ui->newsSv.offset = top;
    if (bottom > ui->newsSv.offset + ui->newsSv.pageH)
        ui->newsSv.offset = bottom - ui->newsSv.pageH;
    clampScroll(ui->newsSv);
}

void activateId(GuiContext* ui, int id) {
    HWND hwnd = ui->hwnd;
    switch (id) {
        case ID_ACTION: {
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
            break;
        }
        case ID_CHECK:
        case ID_START_CHECK: {
            SharedState st;
            {
                std::lock_guard<std::mutex> lock(ui->mtx);
                st.state = ui->shared.state;
            }
            if (!isBusy(st.state)) startCheck(hwnd, ui->autoUpdate);
            break;
        }
        case ID_FORUM:
        case ID_START_FORUM:
            openUrl(ui->cfg.websiteBase);
            break;
        case ID_GITHUB:
        case ID_START_GITHUB:
            openUrl("https://github.com/TribeWarez/Angels-95");
            break;
        case ID_FOLDER:
        case ID_START_FOLDER:
            openFolder(ui->root);
            break;
        case ID_TAB_NOTES:
            ui->activeTab = 0;
            break;
        case ID_TAB_NEWS:
            ui->activeTab = 1;
            break;
        case ID_TITLE_MIN:
            ShowWindow(hwnd, SW_MINIMIZE);
            break;
        case ID_TITLE_MAX: {
            if (!ui->maximized) {
                GetWindowRect(hwnd, &ui->restoreRect);
                RECT wa{};
                SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
                ui->maximized = true;
                SetWindowPos(hwnd, nullptr, wa.left, wa.top, wa.right - wa.left,
                             wa.bottom - wa.top, SWP_NOZORDER | SWP_NOACTIVATE);
            } else {
                ui->maximized = false;
                SetWindowPos(hwnd, nullptr, ui->restoreRect.left, ui->restoreRect.top,
                             ui->restoreRect.right - ui->restoreRect.left,
                             ui->restoreRect.bottom - ui->restoreRect.top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            break;
        }
        case ID_TITLE_CLOSE:
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            break;
        case ID_TASK_START:
            ui->startMenuOpen = !ui->startMenuOpen;
            break;
        case ID_TASK_BTN:
            ShowWindow(hwnd, SW_MINIMIZE);
            break;
        case ID_NEWS_OPEN:
            openSelectedNews();
            break;
        case ID_SETTINGS_BTN:
        case ID_START_SETTINGS:
            openSettings(ui, false);
            break;
        case ID_SETTINGS_CLOSE:
        case ID_SETTINGS_CANCEL:
            closeSettings(ui);
            break;
        case ID_SETTINGS_BROWSE:
            browseSettingsPath(ui);
            break;
        case ID_SETTINGS_DEFAULT:
            ui->settingsPath = toWide(defaultInstallRoot());
            ui->settingsCaret = ui->settingsPath.size();
            ui->settingsError.clear();
            ui->lastCaretBlink = (int)((GetTickCount64() / 500) & 1);
            break;
        case ID_SETTINGS_SAVE:
            saveSettings(ui);
            break;
        case ID_START_EXIT:
            ui->startMenuOpen = false;
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            break;
        default:
            break;
    }
    if (id >= ID_START_CHECK && ui->startMenuOpen && id != ID_TASK_START)
        ui->startMenuOpen = false;
    if (ui->hwnd) InvalidateRect(ui->hwnd, nullptr, FALSE);
}

ScrollView* scrollViewByIndex(GuiContext* ui, int idx) {
    if (idx == 1) return &ui->relSv;
    if (idx == 2) return &ui->notesSv;
    if (idx == 3) return &ui->newsSv;
    return nullptr;
}

void beginScrollbarClick(GuiContext* ui, const HitInfo& h, int my) {
    ScrollView* sv = scrollViewByIndex(ui, h.scrollView);
    if (!sv) return;
    if (h.scrollPart == 1) {
        sv->offset -= sv->step;
    } else if (h.scrollPart == 2) {
        sv->offset += sv->step;
    } else if (h.scrollPart == 3) {
        SBarGeom b = computeBar(*sv);
        if (my < b.thumb.y) sv->offset -= std::max(1, sv->pageH - sv->step);
        else sv->offset += std::max(1, sv->pageH - sv->step);
    } else if (h.scrollPart == 4) {
        SBarGeom b = computeBar(*sv);
        int innerH = std::max(1, b.down.y - b.up.bottom());
        int thumbH = b.thumb.h;
        int span = std::max(1, innerH - thumbH);
        int maxScroll = std::max(1, sv->contentH - sv->pageH);
        ui->captureKind = CaptureKind::Scroll;
        ui->dragView = h.scrollView;
        ui->dragStartY = my;
        ui->dragStartOffset = sv->offset;
        ui->dragRatio = (double)maxScroll / (double)span;
        SetCapture(ui->hwnd);
    }
    clampScroll(*sv);
}

// ---------------------------------------------------------------------------
// Data / worker plumbing (ported from the previous launcher)
// ---------------------------------------------------------------------------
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
        if (hwnd) PostMessageW(hwnd, WM_APP + 3, 0, 0);
    }
}

void refreshUi(bool rebuildLists) {
    if (!g_ui) return;
    SharedState st;
    {
        std::lock_guard<std::mutex> lock(g_ui->mtx);
        st = g_ui->shared;
    }
    if (rebuildLists && st.feedGeneration != g_ui->lastFeedGeneration) {
        g_ui->lastFeedGeneration = st.feedGeneration;
        g_ui->selectedRelease = 0;
        g_ui->selectedNews = 0;
        g_ui->relSv.offset = 0;
        g_ui->notesSv.offset = 0;
        g_ui->newsSv.offset = 0;
        g_ui->docDirty = true;
        ensureDoc(g_ui);
        updateMetrics(g_ui);
    }
    if (g_ui->hwnd) InvalidateRect(g_ui->hwnd, nullptr, FALSE);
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
    PostMessageW(hwnd, WM_APP + 2, 0, 0);

    if (ok && available && (autoUpdate || startWithUpdate)) {
        if (ui->cancel.load()) return;
        const ReleaseAsset* asset = pickAsset(feed.latest, cfg.platform);
        if (!asset) {
            std::lock_guard<std::mutex> lock(ui->mtx);
            ui->shared.state = UiState::Error;
            ui->shared.error = "release " + feed.latest.version + " has no bundle for " + cfg.platform;
            ui->shared.progress = UpdateProgress{UpdateProgress::Failed, 0, 0, ui->shared.error};
            PostMessageW(hwnd, WM_APP + 2, 0, 0);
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
        PostMessageW(hwnd, WM_APP + 2, 0, 0);
    }
}

void startCheck(HWND hwnd, bool autoUpdate) {
    GuiContext* ui = g_ui;
    if (!ui) return;
    if (ui->worker.joinable()) ui->worker.join();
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
        PostMessageW(hwnd, WM_APP + 2, 0, 0);
    });
}

void openSelectedNews() {
    GuiContext* ui = g_ui;
    if (!ui) return;
    std::string url;
    {
        std::lock_guard<std::mutex> lock(ui->mtx);
        if (ui->selectedNews >= 0 && (size_t)ui->selectedNews < ui->shared.feed.news.size())
            url = ui->shared.feed.news[(size_t)ui->selectedNews].url;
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

// ---------------------------------------------------------------------------
// Window procedure
// ---------------------------------------------------------------------------
void handleMouseDown(GuiContext* ui, int x, int y, bool doubleClick) {
    updateMetrics(ui);
    ui->mouseX = x;
    ui->mouseY = y;
    if (ui->settingsOpen) {
        HitInfo h = hitTest(ui, x, y);
        if (h.id == ID_SETTINGS_FIELD) {
            setSettingsCaretFromPoint(ui, x);
            ui->lastCaretBlink = (int)((GetTickCount64() / 500) & 1);
            InvalidateRect(ui->hwnd, nullptr, FALSE);
            return;
        }
        if (h.id) {
            SharedState st;
            {
                std::lock_guard<std::mutex> lock(ui->mtx);
                st = ui->shared;
            }
            if (!isClickableId(ui, h.id, st)) return;
            ui->pressedId = h.id;
            ui->captureKind = CaptureKind::Button;
            SetCapture(ui->hwnd);
            InvalidateRect(ui->hwnd, nullptr, FALSE);
        }
        return;
    }
    if (ui->startMenuOpen) {
        HitInfo h = hitTest(ui, x, y);
        if (h.id) {
            ui->pressedId = h.id;
            ui->captureKind = CaptureKind::Button;
            SetCapture(ui->hwnd);
            InvalidateRect(ui->hwnd, nullptr, FALSE);
        } else {
            ui->startMenuOpen = false;
            InvalidateRect(ui->hwnd, nullptr, FALSE);
        }
        return;
    }
    HitInfo h = hitTest(ui, x, y);
    if (h.scrollPart) {
        beginScrollbarClick(ui, h, y);
        InvalidateRect(ui->hwnd, nullptr, FALSE);
        return;
    }
    if (doubleClick && h.row >= 0 && ui->activeTab == 1) {
        selectNews(ui, h.row);
        openSelectedNews();
        InvalidateRect(ui->hwnd, nullptr, FALSE);
        return;
    }
    if (h.row >= 0) {
        if (ui->activeTab == 0) {
            selectRelease(ui, h.row);
        } else {
            selectNews(ui, h.row);
        }
        InvalidateRect(ui->hwnd, nullptr, FALSE);
        return;
    }
    if (h.id) {
        SharedState st;
        {
            std::lock_guard<std::mutex> lock(ui->mtx);
            st = ui->shared;
        }
        if (!isClickableId(ui, h.id, st)) return;
        ui->pressedId = h.id;
        ui->captureKind = CaptureKind::Button;
        SetCapture(ui->hwnd);
        InvalidateRect(ui->hwnd, nullptr, FALSE);
    }
}

void handleMouseUp(GuiContext* ui, int x, int y) {
    if (ui->captureKind == CaptureKind::Scroll) {
        ui->captureKind = CaptureKind::None;
        ui->dragView = 0;
        ReleaseCapture();
        InvalidateRect(ui->hwnd, nullptr, FALSE);
        return;
    }
    if (ui->captureKind == CaptureKind::Button) {
        int id = ui->pressedId;
        ui->pressedId = 0;
        ui->captureKind = CaptureKind::None;
        ReleaseCapture();
        HitInfo h = hitTest(ui, x, y);
        if (h.id == id && id != 0) {
            activateId(ui, id);
        }
        InvalidateRect(ui->hwnd, nullptr, FALSE);
    }
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    GuiContext* ui = g_ui;
    switch (msg) {
        case WM_CREATE: {
            if (!ui) return -1;
            ui->hwnd = hwnd;
            ui->shared.progress = UpdateProgress{UpdateProgress::Checking, 0, 0,
                                                 "Checking for updates..."};
            RECT rc{};
            GetClientRect(hwnd, &rc);
            ui->clientW = std::max(1, (int)(rc.right - rc.left));
            ui->clientH = std::max(1, (int)(rc.bottom - rc.top));
            layoutUi(ui);
            recreateBackBuffer(ui);
            ui->docDirty = true;
            SetTimer(hwnd, 1, 100, nullptr);
            PostMessageW(hwnd, WM_APP + 1, 0, 0);
            return 0;
        }
        case WM_SIZE: {
            if (!ui) break;
            ui->clientW = std::max(1, (int)LOWORD(lParam));
            ui->clientH = std::max(1, (int)HIWORD(lParam));
            layoutUi(ui);
            recreateBackBuffer(ui);
            ui->docDirty = true;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_GETMINMAXINFO: {
            MINMAXINFO* mmi = (MINMAXINFO*)lParam;
            mmi->ptMinTrackSize.x = 900;
            mmi->ptMinTrackSize.y = 620;
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            if (ui && ui->back) {
                recreateBackBuffer(ui);
                if (ui->back) {
                    Graphics g(ui->back);
                    paintAll(ui, g);
                    Graphics screen(hdc);
                    screen.SetCompositingMode(CompositingModeSourceCopy);
                    screen.DrawImage(ui->back, 0, 0);
                }
            } else if (ui) {
                Graphics g(hdc);
                paintAll(ui, g);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_APP + 1: {
            if (ui) {
                bool installed = !findGameExecutable(ui->root).empty();
                bool hasSaved = !loadSavedInstallRoot().empty();
                if (ui->allowFirstRunSetup && !installed && !hasSaved &&
                    !ui->startWithUpdate) {
                    ui->deferredStartCheck = true;
                    openSettings(ui, true);
                } else {
                    startCheck(hwnd, ui->autoUpdate);
                }
            }
            return 0;
        }
        case WM_APP + 2: {
            refreshUi(true);
            return 0;
        }
        case WM_APP + 3: {
            refreshUi(false);
            return 0;
        }
        case WM_TIMER: {
            if (!ui) break;
            if (wParam == 2) {   // slideshow crossfade frame
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wParam != 1) break;
            {
                SlideState ss = slideState(ui);
                bool fading = ss.next != nullptr && !IsIconic(hwnd);
                if (fading != ui->slideTimerOn) {
                    if (fading) SetTimer(hwnd, 2, 33, nullptr);
                    else KillTimer(hwnd, 2);
                    ui->slideTimerOn = fading;
                }
                if (ss.index != ui->lastSlideIndex) {
                    ui->lastSlideIndex = ss.index;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            SYSTEMTIME st{};
            GetLocalTime(&st);
            bool busy = false;
            {
                std::lock_guard<std::mutex> lock(ui->mtx);
                busy = isBusy(ui->shared.state);
            }
            if (ui->deferredStartCheck) busy = false;
            if (busy || st.wSecond != ui->lastClockSecond) {
                ui->lastClockSecond = st.wSecond;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            if (ui->settingsOpen) {
                int blink = (int)((GetTickCount64() / 500) & 1);
                if (blink != ui->lastCaretBlink) {
                    ui->lastCaretBlink = blink;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!ui) break;
            int x = GET_X_LPARAM(lParam), y = GET_Y_LPARAM(lParam);
            ui->mouseX = x;
            ui->mouseY = y;
            if (ui->captureKind == CaptureKind::Scroll) {
                ScrollView* sv = scrollViewByIndex(ui, ui->dragView);
                if (sv) {
                    int delta = (int)((double)(y - ui->dragStartY) * ui->dragRatio);
                    sv->offset = ui->dragStartOffset + delta;
                    clampScroll(*sv);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            } else {
                applyHover(ui, x, y);
            }
            if (!ui->trackingMouse) {
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                if (TrackMouseEvent(&tme)) ui->trackingMouse = true;
            }
            return 0;
        }
        case WM_MOUSELEAVE: {
            if (!ui) break;
            ui->trackingMouse = false;
            ui->mouseInside = false;
            ui->hoverId = 0;
            ui->hoverReleaseRow = -1;
            ui->hoverNewsRow = -1;
            ui->hoverScrollPart = 0;
            ui->hoverScrollView = 0;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_SETCURSOR: {
            if (ui && LOWORD(lParam) == HTCLIENT) {
                POINT pt{};
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                LPCWSTR cur = MAKEINTRESOURCEW(32512); // IDC_ARROW
                if (ui->settingsOpen && ui->settingsFieldRect.contains(pt.x, pt.y))
                    cur = MAKEINTRESOURCEW(32513); // IDC_IBEAM
                else if (isClickableAt(ui, pt.x, pt.y))
                    cur = MAKEINTRESOURCEW(32649); // IDC_HAND
                SetCursor(LoadCursorW(nullptr, cur));
                return TRUE;
            }
            break;
        }
        case WM_LBUTTONDOWN: {
            if (!ui) break;
            int x = GET_X_LPARAM(lParam), y = GET_Y_LPARAM(lParam);
            handleMouseDown(ui, x, y, false);
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            if (!ui) break;
            int x = GET_X_LPARAM(lParam), y = GET_Y_LPARAM(lParam);
            handleMouseDown(ui, x, y, true);
            return 0;
        }
        case WM_LBUTTONUP: {
            if (!ui) break;
            int x = GET_X_LPARAM(lParam), y = GET_Y_LPARAM(lParam);
            handleMouseUp(ui, x, y);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            if (!ui) break;
            if (ui->settingsOpen) return 0;
            updateMetrics(ui);
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(hwnd, &pt);
            int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            int steps = delta / WHEEL_DELTA;
            if (steps == 0) steps = delta > 0 ? 1 : -1;
            bool handled = false;
            if (ui->activeTab == 0) {
                if (ui->releaseBox.contains(pt.x, pt.y)) {
                    ui->relSv.offset -= steps * kReleaseRowH;
                    clampScroll(ui->relSv);
                    handled = true;
                } else if (ui->notesArea.contains(pt.x, pt.y)) {
                    ui->notesSv.offset -= steps * 54;
                    clampScroll(ui->notesSv);
                    handled = true;
                }
            } else if (ui->newsArea.contains(pt.x, pt.y)) {
                ui->newsSv.offset -= steps * 44;
                clampScroll(ui->newsSv);
                handled = true;
            }
            if (handled) {
                applyHover(ui, ui->mouseX, ui->mouseY);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_CHAR: {
            if (!ui || !ui->settingsOpen) break;
            wchar_t ch = (wchar_t)wParam;
            if (ch >= 32 && ch != 127) {
                if (ui->settingsCaret > ui->settingsPath.size())
                    ui->settingsCaret = ui->settingsPath.size();
                if (ui->settingsPath.size() < 1024) {
                    ui->settingsPath.insert(ui->settingsCaret, 1, ch);
                    ui->settingsCaret++;
                    ui->settingsError.clear();
                    ui->lastCaretBlink = (int)((GetTickCount64() / 500) & 1);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        }
        case WM_KEYDOWN: {
            if (!ui) break;
            if (ui->settingsOpen) {
                bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                if (ui->settingsCaret > ui->settingsPath.size())
                    ui->settingsCaret = ui->settingsPath.size();
                if (wParam == VK_ESCAPE) {
                    closeSettings(ui);
                    return 0;
                }
                if (wParam == VK_RETURN) {
                    if (!settingsBusy(ui)) saveSettings(ui);
                    return 0;
                }
                bool changed = false;
                if (wParam == VK_BACK) {
                    if (ui->settingsCaret > 0) {
                        ui->settingsPath.erase(ui->settingsCaret - 1, 1);
                        ui->settingsCaret--;
                        changed = true;
                    }
                } else if (wParam == VK_DELETE) {
                    if (ui->settingsCaret < ui->settingsPath.size()) {
                        ui->settingsPath.erase(ui->settingsCaret, 1);
                        changed = true;
                    }
                } else if (wParam == VK_LEFT) {
                    if (ui->settingsCaret > 0) ui->settingsCaret--;
                } else if (wParam == VK_RIGHT) {
                    if (ui->settingsCaret < ui->settingsPath.size()) ui->settingsCaret++;
                } else if (wParam == VK_HOME) {
                    ui->settingsCaret = 0;
                } else if (wParam == VK_END) {
                    ui->settingsCaret = ui->settingsPath.size();
                } else if (ctrl && (wParam == 'V' || wParam == 'v')) {
                    pasteSettingsPath(ui);
                    changed = true;
                }
                if (changed) ui->settingsError.clear();
                ui->lastCaretBlink = (int)((GetTickCount64() / 500) & 1);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wParam == VK_ESCAPE) {
                if (ui->startMenuOpen) {
                    ui->startMenuOpen = false;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }
            if (wParam == VK_LEFT) {
                if (ui->activeTab != 0) { ui->activeTab = 0; InvalidateRect(hwnd, nullptr, FALSE); }
                return 0;
            }
            if (wParam == VK_RIGHT) {
                if (ui->activeTab != 1) { ui->activeTab = 1; InvalidateRect(hwnd, nullptr, FALSE); }
                return 0;
            }
            if (wParam == VK_UP || wParam == VK_DOWN || wParam == VK_HOME || wParam == VK_END) {
                updateMetrics(ui);
                size_t n = 0;
                {
                    std::lock_guard<std::mutex> lock(ui->mtx);
                    n = ui->activeTab == 0 ? ui->shared.feed.releases.size()
                                           : ui->shared.feed.news.size();
                }
                if (n > 0) {
                    int cur = ui->activeTab == 0 ? ui->selectedRelease : ui->selectedNews;
                    if (wParam == VK_UP) cur = std::max(0, cur - 1);
                    else if (wParam == VK_DOWN) cur = std::min((int)n - 1, cur + 1);
                    else if (wParam == VK_HOME) cur = 0;
                    else cur = (int)n - 1;
                    if (ui->activeTab == 0) selectRelease(ui, cur);
                    else selectNews(ui, cur);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }
            if (wParam == VK_RETURN) {
                SharedState st;
                {
                    std::lock_guard<std::mutex> lock(ui->mtx);
                    st = ui->shared;
                }
                if (actionEnabled(st)) {
                    int id = ID_ACTION;
                    if (st.state == UiState::UpToDate && !st.installedPresent) id = ID_ACTION;
                    activateId(ui, id);
                }
                return 0;
            }
            return 0;
        }
        case WM_NCHITTEST: {
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(hwnd, &pt);
            if (ui && !ui->settingsOpen) {
                if (ui->titleRect.contains(pt.x, pt.y)) {
                    bool onBtn = false;
                    for (int i = 0; i < 3; ++i)
                        if (ui->titleBtn[i].contains(pt.x, pt.y)) onBtn = true;
                    if (!onBtn) return HTCAPTION;
                }
            }
            return HTCLIENT;
        }
        case WM_NCLBUTTONDBLCLK: {
            if (ui) activateId(ui, ID_TITLE_MAX);
            return 0;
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
            KillTimer(hwnd, 1);
            KillTimer(hwnd, 2);
            PostQuitMessage(0);
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int runGui(const std::string& installRoot,
           const PatcherConfig& cfg,
           bool autoUpdate,
           bool startWithUpdate,
           const std::vector<std::string>& gameArgs,
           bool allowFirstRunSetup) {
    GdiplusStartupInput gdipInput;
    ULONG_PTR gdipToken = 0;
    if (GdiplusStartup(&gdipToken, &gdipInput, nullptr) != Ok) return 1;
    g_sfTypo = StringFormat::GenericTypographic()->Clone();
    if (g_sfTypo) {
        g_sfTypo->SetFormatFlags(g_sfTypo->GetFormatFlags() | StringFormatFlagsNoWrap |
                                 StringFormatFlagsMeasureTrailingSpaces);
    }

    GuiContext ctx;
    ctx.root = installRoot;
    ctx.cfg = cfg;
    ctx.autoUpdate = autoUpdate;
    ctx.startWithUpdate = startWithUpdate;
    ctx.gameArgs = gameArgs;
    ctx.allowFirstRunSetup = allowFirstRunSetup;
    initFonts(&ctx);
    initTextures(&ctx);
    g_ui = &ctx;

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS | CS_DROPSHADOW;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
    wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"Angels95PatcherWindow";
    if (!RegisterClassExW(&wc)) {
        g_ui = nullptr;
        if (g_sfTypo) { delete g_sfTypo; g_sfTypo = nullptr; }
        destroyTextures(ctx.tex);
        destroyFonts(ctx.fonts);
        GdiplusShutdown(gdipToken);
        return 1;
    }

    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int workW = std::max(900, (int)(wa.right - wa.left));
    int workH = std::max(620, (int)(wa.bottom - wa.top));
    int w = std::min(1120, std::max(900, workW - 24));
    int h = std::min(720, std::max(620, workH - 24));
    int x = wa.left + (workW - w) / 2;
    int y = wa.top + (workH - h) / 2;

    DWORD style = WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN;
    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, wc.lpszClassName, L"Angels95 Patcher", style, x,
                                y, w, h, nullptr, nullptr, hInst, nullptr);
    if (!hwnd) {
        g_ui = nullptr;
        if (g_sfTypo) { delete g_sfTypo; g_sfTypo = nullptr; }
        destroyTextures(ctx.tex);
        destroyFonts(ctx.fonts);
        GdiplusShutdown(gdipToken);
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
    delete ctx.back;
    ctx.back = nullptr;
    destroyTextures(ctx.tex);
    destroyFonts(ctx.fonts);
    if (g_sfTypo) { delete g_sfTypo; g_sfTypo = nullptr; }
    g_ui = nullptr;
    GdiplusShutdown(gdipToken);
    return 0;
}

} // namespace patcher

#endif // _WIN32
