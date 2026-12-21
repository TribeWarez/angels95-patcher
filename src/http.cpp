#include "http.hpp"
#include "platform.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace patcher {

namespace {

struct UrlParts {
    bool secure = false;
    std::string host;
    uint16_t port = 80;
    std::string path = "/";
};

bool parseUrl(const std::string& url, UrlParts& out) {
    std::string s = url;
    if (s.rfind("https://", 0) == 0) {
        out.secure = true;
        out.port = 443;
        s = s.substr(8);
    } else if (s.rfind("http://", 0) == 0) {
        out.secure = false;
        out.port = 80;
        s = s.substr(7);
    } else {
        return false;
    }
    size_t slash = s.find('/');
    std::string hostPort = (slash == std::string::npos) ? s : s.substr(0, slash);
    out.path = (slash == std::string::npos) ? "/" : s.substr(slash);
    if (hostPort.empty()) return false;
    size_t colon = hostPort.rfind(':');
    if (colon != std::string::npos && hostPort.find(']') == std::string::npos) {
        std::string portStr = hostPort.substr(colon + 1);
        if (portStr.empty()) return false;
        char* end = nullptr;
        long p = std::strtol(portStr.c_str(), &end, 10);
        if (!end || *end != '\0' || p <= 0 || p > 65535) return false;
        out.port = (uint16_t)p;
        out.host = hostPort.substr(0, colon);
    } else {
        out.host = hostPort;
    }
    return !out.host.empty();
}

#ifdef _WIN32
std::wstring toWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n);
    return out;
}

struct WinHttpHandle {
    HINTERNET h = nullptr;
    WinHttpHandle() = default;
    ~WinHttpHandle() { if (h) WinHttpCloseHandle(h); }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    HINTERNET* addr() { return &h; }
    operator HINTERNET() const { return h; }
};

bool openWinHttpRequest(const UrlParts& u,
                        const std::string& method,
                        const std::map<std::string, std::string>& headers,
                        int timeoutMs,
                        WinHttpHandle& session,
                        WinHttpHandle& connect,
                        WinHttpHandle& request,
                        std::string& error) {
    session.h = WinHttpOpen(L"Angels95Patcher/1.0",
                            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                            WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session.h) {
        error = "WinHttpOpen failed (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    WinHttpSetTimeouts(session.h, timeoutMs, timeoutMs, timeoutMs, timeoutMs);

    std::wstring whost = toWide(u.host);
    connect.h = WinHttpConnect(session.h, whost.c_str(), u.port, 0);
    if (!connect.h) {
        error = "WinHttpConnect failed for " + u.host + " (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    std::wstring wmethod = toWide(method);
    std::wstring wpath = toWide(u.path);
    request.h = WinHttpOpenRequest(connect.h, wmethod.c_str(), wpath.c_str(), nullptr,
                                   WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                   u.secure ? WINHTTP_FLAG_SECURE : 0);
    if (!request.h) {
        error = "WinHttpOpenRequest failed (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    WinHttpSetOption(request.h, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));

    std::wstring allHeaders;
    for (const auto& kv : headers) {
        allHeaders += toWide(kv.first);
        allHeaders += L": ";
        allHeaders += toWide(kv.second);
        allHeaders += L"\r\n";
    }
    if (!allHeaders.empty()) {
        WinHttpAddRequestHeaders(request.h, allHeaders.c_str(), (DWORD)-1L,
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }
    if (!WinHttpSendRequest(request.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        error = "WinHttpSendRequest failed (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    if (!WinHttpReceiveResponse(request.h, nullptr)) {
        error = "WinHttpReceiveResponse failed (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    return true;
}

int queryStatus(HINTERNET request) {
    DWORD code = 0, len = sizeof(code);
    if (WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &code, &len, WINHTTP_NO_HEADER_INDEX)) {
        return (int)code;
    }
    return 0;
}

uint64_t queryContentLength(HINTERNET request) {
    wchar_t buf[64];
    DWORD size = sizeof(buf);
    if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                            buf, &size, WINHTTP_NO_HEADER_INDEX)) {
        buf[(sizeof(buf) / sizeof(buf[0])) - 1] = L'\0';
        return (uint64_t)_wtoi64(buf);
    }
    return 0;
}
#else
bool runCurlCapture(const std::vector<std::string>& args, std::string& out, int& exitCode) {
    int pipefd[2];
    if (pipe(pipefd) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return false;
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        std::vector<char*> argv;
        for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        _exit(127);
    }
    close(pipefd[1]);
    char buf[8192];
    ssize_t n;
    while ((n = read(pipefd[0], buf, sizeof(buf))) > 0) out.append(buf, (size_t)n);
    close(pipefd[0]);
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return false;
    exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return true;
}
#endif

} // namespace

HttpResult httpGet(const std::string& url,
                   const std::map<std::string, std::string>& headers,
                   int timeoutMs,
                   const HttpCancel& cancel) {
    HttpResult res;
    UrlParts u;
    if (!parseUrl(url, u)) {
        res.error = "invalid URL: " + url;
        return res;
    }

#ifdef _WIN32
    WinHttpHandle session, connect, request;
    if (!openWinHttpRequest(u, "GET", headers, timeoutMs, session, connect, request, res.error))
        return res;
    res.status = queryStatus(request.h);
    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(request.h, &avail) && avail > 0) {
        if (cancel && cancel()) {
            res.error = "cancelled";
            res.ok = false;
            return res;
        }
        std::string chunk(std::min<DWORD>(avail, 64 * 1024), '\0');
        DWORD got = 0;
        if (!WinHttpReadData(request.h, &chunk[0], (DWORD)chunk.size(), &got) || got == 0) break;
        res.body.append(chunk.data(), got);
        if (res.body.size() > 16u * 1024u * 1024u) {
            res.error = "HTTP response too large";
            res.ok = false;
            return res;
        }
    }
    res.ok = res.status >= 200 && res.status < 300;
    if (!res.ok && res.error.empty()) res.error = "HTTP status " + std::to_string(res.status);
    return res;
#else
    std::vector<std::string> args;
    args.push_back("curl");
    args.push_back("-fsSL");
    args.push_back("--connect-timeout");
    args.push_back(std::to_string(std::max(1, timeoutMs / 1000)));
    args.push_back("--max-time");
    args.push_back(std::to_string(std::max(1, timeoutMs / 1000 + 5)));
    args.push_back("-A");
    args.push_back("Angels95Patcher/1.0");
    for (const auto& kv : headers) {
        args.push_back("-H");
        args.push_back(kv.first + ": " + kv.second);
    }
    args.push_back(url);
    int exitCode = -1;
    if (!runCurlCapture(args, res.body, exitCode)) {
        res.error = "failed to run curl";
        return res;
    }
    if (exitCode != 0) {
        res.body.clear();
        res.error = "curl failed (exit " + std::to_string(exitCode) + ")";
        return res;
    }
    res.status = 200;
    res.ok = true;
    return res;
#endif
}

bool httpDownloadFile(const std::string& url,
                      const std::string& destPath,
                      const std::map<std::string, std::string>& headers,
                      uint64_t expectedSize,
                      const HttpProgress& progress,
                      const HttpCancel& cancel,
                      std::string& error) {
    UrlParts u;
    if (!parseUrl(url, u)) {
        error = "invalid URL: " + url;
        return false;
    }
    if (!ensureParentDirectory(destPath)) {
        error = "cannot create download directory for " + destPath;
        return false;
    }

#ifdef _WIN32
    WinHttpHandle session, connect, request;
    if (!openWinHttpRequest(u, "GET", headers, 30000, session, connect, request, error))
        return false;
    int status = queryStatus(request.h);
    if (status < 200 || status >= 300) {
        error = "HTTP status " + std::to_string(status);
        return false;
    }
    uint64_t contentLength = queryContentLength(request.h);
    uint64_t total = contentLength ? contentLength : expectedSize;

    std::ofstream out(fsPath(destPath), std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "cannot open " + destPath + " for writing";
        return false;
    }
    uint64_t downloaded = 0;
    DWORD avail = 0;
    while (true) {
        if (cancel && cancel()) {
            out.close();
            removeFile(destPath);
            error = "cancelled";
            return false;
        }
        if (!WinHttpQueryDataAvailable(request.h, &avail)) {
            out.close();
            removeFile(destPath);
            error = "WinHttpQueryDataAvailable failed (error " + std::to_string(GetLastError()) + ")";
            return false;
        }
        if (avail == 0) break;
        DWORD want = std::min<DWORD>(avail, 64 * 1024);
        std::string chunk(want, '\0');
        DWORD got = 0;
        if (!WinHttpReadData(request.h, &chunk[0], want, &got)) {
            out.close();
            removeFile(destPath);
            error = "WinHttpReadData failed (error " + std::to_string(GetLastError()) + ")";
            return false;
        }
        if (got == 0) break;
        out.write(chunk.data(), (std::streamsize)got);
        if (!out) {
            out.close();
            removeFile(destPath);
            error = "failed writing " + destPath;
            return false;
        }
        downloaded += got;
        if (progress) progress(downloaded, total);
    }
    out.close();
    if (!out) {
        removeFile(destPath);
        error = "failed closing " + destPath;
        return false;
    }
    if (total == 0) total = downloaded;
    if (progress) progress(downloaded, total);
    return true;
#else
    std::vector<std::string> args;
    args.push_back("curl");
    args.push_back("-fsSL");
    args.push_back("--retry");
    args.push_back("2");
    args.push_back("--connect-timeout");
    args.push_back("20");
    args.push_back("-A");
    args.push_back("Angels95Patcher/1.0");
    for (const auto& kv : headers) {
        args.push_back("-H");
        args.push_back(kv.first + ": " + kv.second);
    }
    args.push_back("-o");
    args.push_back(destPath);
    args.push_back(url);

    pid_t pid = fork();
    if (pid < 0) {
        error = "fork failed";
        return false;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        std::vector<char*> argv;
        for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        _exit(127);
    }
    int status = 0;
    for (;;) {
        if (cancel && cancel()) {
            kill(pid, SIGTERM);
            waitpid(pid, &status, 0);
            removeFile(destPath);
            error = "cancelled";
            return false;
        }
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) break;
        if (r < 0 && errno != EINTR) {
            removeFile(destPath);
            error = "waitpid failed";
            return false;
        }
        if (progress) progress(fileSize(destPath), expectedSize);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        removeFile(destPath);
        error = code == 127 ? "curl not found on PATH (required for HTTPS on Linux)"
                            : "curl failed (exit " + std::to_string(code) + ")";
        return false;
    }
    uint64_t finalSize = fileSize(destPath);
    if (progress) progress(finalSize, expectedSize ? expectedSize : finalSize);
    return true;
#endif
}

} // namespace patcher
