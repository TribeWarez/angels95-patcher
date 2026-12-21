#pragma once
// Blocking HTTP/HTTPS GET + streaming file download.
//   Windows: WinHTTP (Schannel TLS, built into Windows)
//   POSIX:   the `curl` binary via fork/exec (same approach as the engine's
//            MasterHttp.hpp; no vendored TLS library)
// Both paths follow redirects but refuse an HTTPS -> HTTP downgrade.

#include <cstdint>
#include <functional>
#include <map>
#include <string>

namespace patcher {

struct HttpResult {
    bool ok = false;
    int status = 0;
    std::string body;
    std::string error;
};

using HttpProgress = std::function<void(uint64_t downloaded, uint64_t total)>;
using HttpCancel = std::function<bool()>;

HttpResult httpGet(const std::string& url,
                   const std::map<std::string, std::string>& headers,
                   int timeoutMs,
                   const HttpCancel& cancel = {});

bool httpDownloadFile(const std::string& url,
                      const std::string& destPath,
                      const std::map<std::string, std::string>& headers,
                      uint64_t expectedSize,
                      const HttpProgress& progress,
                      const HttpCancel& cancel,
                      std::string& error);

} // namespace patcher
