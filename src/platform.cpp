#include "platform.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace patcher {

namespace fs = std::filesystem;

static std::string wideToUtf8(const std::wstring& w) {
#ifdef _WIN32
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &out[0], n, nullptr, nullptr);
    return out;
#else
    (void)w;
    return {};
#endif
}

#ifdef _WIN32
static std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n);
    return out;
}
#endif

std::string executablePath() {
#ifdef _WIN32
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        DWORD n = GetModuleFileNameW(nullptr, &buf[0], (DWORD)buf.size());
        if (n == 0) return {};
        if (n < buf.size() - 1) {
            buf.resize(n);
            return wideToUtf8(buf);
        }
        buf.resize(buf.size() * 2);
    }
#else
    std::error_code ec;
    fs::path p = fs::read_symlink("/proc/self/exe", ec);
    if (!ec && !p.empty()) return pathUtf8(p);
    return {};
#endif
}

unsigned long processId() {
#ifdef _WIN32
    return (unsigned long)GetCurrentProcessId();
#else
    return (unsigned long)getpid();
#endif
}

std::string hostPlatformId() {
#ifdef _WIN32
#if defined(_WIN64) || defined(__x86_64__)
    return "windows-x86_64";
#else
    return "windows-x86";
#endif
#else
#if defined(__aarch64__)
    return "linux-aarch64";
#else
    return "linux-x86_64";
#endif
#endif
}

std::string defaultInstallRoot() {
#ifdef _WIN32
    wchar_t buf[32768];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    std::string base;
    if (n > 0 && n < (DWORD)(sizeof(buf) / sizeof(buf[0]))) {
        base = wideToUtf8(std::wstring(buf, n));
    } else {
        n = GetEnvironmentVariableW(L"USERPROFILE", buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
        if (n > 0 && n < (DWORD)(sizeof(buf) / sizeof(buf[0])))
            base = wideToUtf8(std::wstring(buf, n));
    }
    if (base.empty()) base = ".";
    return joinPath(base, "Angels95");
#else
    const char* home = std::getenv("HOME");
    if (!home || !*home) home = ".";
    return joinPath(home, "Angels95");
#endif
}

std::string patcherSettingsPath() {
#ifdef _WIN32
    wchar_t buf[32768];
    auto env = [&](const wchar_t* name) -> std::string {
        DWORD n = GetEnvironmentVariableW(name, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
        if (n > 0 && n < (DWORD)(sizeof(buf) / sizeof(buf[0])))
            return wideToUtf8(std::wstring(buf, n));
        return {};
    };
    std::string base = env(L"APPDATA");
    if (base.empty()) base = env(L"LOCALAPPDATA");
    if (base.empty()) base = ".";
    return joinPath(joinPath(base, "Angels95"), "patcher.ini");
#else
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    const char* home = std::getenv("HOME");
    std::string base;
    if (xdg && *xdg) base = xdg;
    else if (home && *home) base = joinPath(home, ".config");
    else base = ".";
    return joinPath(joinPath(base, "angels95"), "patcher.ini");
#endif
}

std::string loadSavedInstallRoot() {
    std::string text;
    if (!readTextFile(patcherSettingsPath(), text)) return {};
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        std::string t = trim(line);
        if (t.empty() || t[0] == '#' || t[0] == ';' || t[0] == '[') continue;
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = lowerAscii(trim(t.substr(0, eq)));
        if (key == "install_root") {
            std::string val = trim(t.substr(eq + 1));
            if (val.size() >= 2 && val.front() == '"' && val.back() == '"')
                val = trim(val.substr(1, val.size() - 2));
            return val;
        }
    }
    return {};
}

bool saveInstallRoot(const std::string& root) {
    std::string data;
    data += "# Angels95 Patcher settings\n";
    data += "install_root=" + root + "\n";
    return writeTextFile(patcherSettingsPath(), data);
}

std::string registryInstallRoot() {
#ifdef _WIN32
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Angels95",
                      0, KEY_READ, &key) != ERROR_SUCCESS) {
        return {};
    }
    wchar_t buf[32768];
    DWORD type = 0, size = (DWORD)sizeof(buf);
    std::string out;
    if (RegQueryValueExW(key, L"InstallLocation", nullptr, &type, (LPBYTE)buf, &size) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        size_t chars = size / sizeof(wchar_t);
        while (chars > 0 && buf[chars - 1] == L'\0') --chars;
        out = wideToUtf8(std::wstring(buf, chars));
    }
    RegCloseKey(key);
    return out;
#else
    return {};
#endif
}

bool pathExists(const std::string& path) {
    std::error_code ec;
    return fs::exists(fsPath(path), ec);
}

bool directoryExists(const std::string& path) {
    std::error_code ec;
    return fs::is_directory(fsPath(path), ec);
}

bool fileExists(const std::string& path) {
    std::error_code ec;
    return fs::is_regular_file(fsPath(path), ec);
}

bool ensureDirectory(const std::string& path) {
    if (path.empty()) return false;
    std::error_code ec;
    fs::create_directories(fsPath(path), ec);
    return !ec || fs::is_directory(fsPath(path), ec);
}

bool ensureParentDirectory(const std::string& filePath) {
    fs::path p = fsPath(filePath).parent_path();
    if (p.empty()) return true;
    std::error_code ec;
    fs::create_directories(p, ec);
    return !ec || fs::is_directory(p, ec);
}

bool readTextFile(const std::string& path, std::string& out) {
    std::ifstream in(fsPath(path), std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    if (in.bad()) return false;
    out = ss.str();
    return true;
}

bool writeTextFile(const std::string& path, const std::string& data) {
    if (!ensureParentDirectory(path)) return false;
    std::ofstream out(fsPath(path), std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(data.data(), (std::streamsize)data.size());
    out.flush();
    return (bool)out;
}

uint64_t fileSize(const std::string& path) {
    std::error_code ec;
    auto n = fs::file_size(fsPath(path), ec);
    if (ec) return 0;
    return (uint64_t)n;
}

bool removeFile(const std::string& path) {
    std::error_code ec;
    fs::remove(fsPath(path), ec);
    return !ec;
}

bool removeDirectoryRecursive(const std::string& path) {
    std::error_code ec;
    fs::remove_all(fsPath(path), ec);
    return !ec;
}

bool renamePath(const std::string& from, const std::string& to) {
    std::error_code ec;
    fs::rename(fsPath(from), fsPath(to), ec);
    return !ec;
}

bool copyFileReplacing(const std::string& from, const std::string& to, std::string& error) {
    std::error_code ec;
    if (!ensureParentDirectory(to)) {
        error = "cannot create parent directory for " + to;
        return false;
    }
    fs::copy_file(fsPath(from), fsPath(to), fs::copy_options::overwrite_existing, ec);
    if (ec) {
        error = "copy failed: " + from + " -> " + to + ": " + ec.message();
        return false;
    }
    return true;
}

std::string absolutePath(const std::string& path) {
    std::error_code ec;
    fs::path p = fs::absolute(fsPath(path), ec);
    if (ec) p = fsPath(path);
    p = p.lexically_normal();
    std::string s = pathUtf8(p);
    while (s.size() > 1 && (s.back() == '/' || s.back() == '\\')) s.pop_back();
    return s;
}

std::string parentPath(const std::string& path) {
    return pathUtf8(fsPath(path).parent_path());
}

std::string joinPath(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    return pathUtf8(fsPath(a) / fsPath(b));
}

std::string fileName(const std::string& path) {
    return pathUtf8(fsPath(path).filename());
}

#ifdef _WIN32
static std::wstring quoteWindowsArg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
        } else if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            backslashes = 0;
            out.push_back(c);
        }
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}
#endif

bool launchDetached(const std::string& exe,
                    const std::vector<std::string>& args,
                    const std::string& cwd,
                    std::string& error) {
#ifdef _WIN32
    std::wstring cmdline = quoteWindowsArg(utf8ToWide(exe));
    for (const auto& a : args) {
        cmdline.push_back(L' ');
        cmdline += quoteWindowsArg(utf8ToWide(a));
    }
    std::wstring wcwd = utf8ToWide(cwd);
    std::wstring wexe = utf8ToWide(exe);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> mutableCmd(cmdline.begin(), cmdline.end());
    mutableCmd.push_back(L'\0');
    BOOL ok = CreateProcessW(wexe.c_str(), mutableCmd.data(), nullptr, nullptr, FALSE, 0,
                             nullptr, wcwd.empty() ? nullptr : wcwd.c_str(), &si, &pi);
    if (!ok) {
        error = "CreateProcess failed for '" + exe + "' (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
#else
    if (access(exe.c_str(), X_OK) != 0) {
        error = "executable not found or not executable: " + exe;
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        error = "fork failed";
        return false;
    }
    if (pid == 0) {
        if (!cwd.empty()) (void)chdir(cwd.c_str());
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>(exe.c_str()));
        for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        execv(exe.c_str(), argv.data());
        _exit(127);
    }
    return true;
#endif
}

bool openUrl(const std::string& url) {
#ifdef _WIN32
    std::wstring wurl = utf8ToWide(url);
    HINSTANCE r = ShellExecuteW(nullptr, L"open", wurl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return (INT_PTR)r > 32;
#else
    std::string error;
    return launchDetached("/usr/bin/xdg-open", {url}, "", error) ||
           launchDetached("/usr/bin/sensible-browser", {url}, "", error);
#endif
}

bool openFolder(const std::string& path) {
#ifdef _WIN32
    std::wstring wp = utf8ToWide(path);
    HINSTANCE r = ShellExecuteW(nullptr, L"open", wp.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return (INT_PTR)r > 32;
#else
    std::string error;
    return launchDetached("/usr/bin/xdg-open", {path}, "", error);
#endif
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::string lowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return s;
}

std::string formatBytes(uint64_t bytes) {
    static const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    double v = (double)bytes;
    int u = 0;
    while (v >= 1024.0 && u < 4) {
        v /= 1024.0;
        ++u;
    }
    char buf[64];
    if (u == 0)
        std::snprintf(buf, sizeof(buf), "%llu %s", (unsigned long long)bytes, units[u]);
    else
        std::snprintf(buf, sizeof(buf), "%.1f %s", v, units[u]);
    return buf;
}

} // namespace patcher
