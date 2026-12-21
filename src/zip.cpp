#include "zip.hpp"
#include "platform.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#include "miniz.h"

#ifndef _WIN32
#include <cerrno>
#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace patcher {

namespace fs = std::filesystem;

bool normalizeArchivePath(const std::string& raw, std::string& out) {
    if (raw.empty()) return false;
    std::string s = raw;
    std::replace(s.begin(), s.end(), '\\', '/');
    if (s[0] == '/') return false;
    // Drive-qualified ("C:/...") or UNC-ish inputs.
    if (s.size() >= 2 && s[1] == ':' && ((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z')))
        return false;

    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= s.size()) {
        size_t slash = s.find('/', start);
        std::string part = (slash == std::string::npos) ? s.substr(start) : s.substr(start, slash - start);
        if (!part.empty() && part != ".") {
            if (part == "..") return false;
            if (part.find('\0') != std::string::npos) return false;
            parts.push_back(part);
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    if (parts.empty()) return false;
    out.clear();
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out.push_back('/');
        out += parts[i];
    }
    return true;
}

namespace {

struct ZipStream {
    std::ifstream* in = nullptr;
};

size_t zipReadCallback(void* opaque, mz_uint64 ofs, void* buf, size_t n) {
    auto* z = static_cast<ZipStream*>(opaque);
    if (!z || !z->in) return 0;
    std::ifstream& in = *z->in;
    in.clear();
    in.seekg((std::streamoff)ofs, std::ios::beg);
    if (!in) return 0;
    in.read(static_cast<char*>(buf), (std::streamsize)n);
    std::streamsize got = in.gcount();
    return got > 0 ? (size_t)got : 0;
}

} // namespace

bool extractZip(const std::string& archivePath,
                const std::string& destDir,
                const HttpProgress& progress,
                const HttpCancel& cancel,
                std::string& error) {
    std::ifstream in(fsPath(archivePath), std::ios::binary);
    if (!in) {
        error = "cannot open archive: " + archivePath;
        return false;
    }
    in.seekg(0, std::ios::end);
    std::streamoff fileLen = in.tellg();
    if (fileLen <= 0) {
        error = "archive is empty or unreadable: " + archivePath;
        return false;
    }
    in.seekg(0, std::ios::beg);

    ZipStream stream{&in};
    mz_zip_archive zip;
    std::memset(&zip, 0, sizeof(zip));
    zip.m_pRead = zipReadCallback;
    zip.m_pIO_opaque = &stream;
    if (!mz_zip_reader_init(&zip, (mz_uint64)fileLen, 0)) {
        error = "unrecognised or corrupt ZIP archive: " + archivePath;
        return false;
    }

    struct Entry {
        mz_uint index;
        std::string relPath;
        uint64_t size;
    };
    std::vector<Entry> entries;
    uint64_t totalBytes = 0;

    mz_uint count = mz_zip_reader_get_num_files(&zip);
    for (mz_uint i = 0; i < count; ++i) {
        if (mz_zip_reader_is_file_a_directory(&zip, i)) continue;
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, i, &st)) {
            error = "corrupt ZIP directory entry";
            mz_zip_reader_end(&zip);
            return false;
        }
        // POSIX symlink mode bits in the external attributes: refuse.
        mz_uint32 mode = st.m_external_attr >> 16;
        if ((mode & 0170000u) == 0120000u) {
            error = "archive contains a symbolic link entry: " + std::string(st.m_filename);
            mz_zip_reader_end(&zip);
            return false;
        }
        mz_uint nameLen = mz_zip_reader_get_filename(&zip, i, nullptr, 0);
        if (nameLen == 0) {
            error = "ZIP entry with empty name";
            mz_zip_reader_end(&zip);
            return false;
        }
        std::vector<char> nameBuf(nameLen + 1, '\0');
        mz_zip_reader_get_filename(&zip, i, nameBuf.data(), nameLen + 1);
        std::string rawName(nameBuf.data());
        std::string rel;
        if (!normalizeArchivePath(rawName, rel)) {
            error = "unsafe path in archive: " + rawName;
            mz_zip_reader_end(&zip);
            return false;
        }
        entries.push_back(Entry{i, rel, (uint64_t)st.m_uncomp_size});
        totalBytes += (uint64_t)st.m_uncomp_size;
    }
    if (entries.empty()) {
        error = "archive contains no files";
        mz_zip_reader_end(&zip);
        return false;
    }

    if (!ensureDirectory(destDir)) {
        error = "cannot create staging directory: " + destDir;
        mz_zip_reader_end(&zip);
        return false;
    }

    std::vector<char> buffer(256 * 1024);
    uint64_t doneBytes = 0;
    for (const Entry& e : entries) {
        if (cancel && cancel()) {
            error = "cancelled";
            mz_zip_reader_end(&zip);
            return false;
        }
        std::string destPath = joinPath(destDir, e.relPath);
        if (!ensureParentDirectory(destPath)) {
            error = "cannot create directory for " + e.relPath;
            mz_zip_reader_end(&zip);
            return false;
        }
        std::ofstream out(fsPath(destPath), std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "cannot write extracted file: " + e.relPath;
            mz_zip_reader_end(&zip);
            return false;
        }
        mz_zip_reader_extract_iter_state* it = mz_zip_reader_extract_iter_new(&zip, e.index, 0);
        if (!it) {
            out.close();
            error = "failed to decompress " + e.relPath;
            mz_zip_reader_end(&zip);
            return false;
        }
        uint64_t written = 0;
        for (;;) {
            if (cancel && cancel()) {
                mz_zip_reader_extract_iter_free(it);
                out.close();
                removeFile(destPath);
                error = "cancelled";
                mz_zip_reader_end(&zip);
                return false;
            }
            size_t n = mz_zip_reader_extract_iter_read(it, buffer.data(), buffer.size());
            if (n == 0) break;
            out.write(buffer.data(), (std::streamsize)n);
            if (!out) {
                mz_zip_reader_extract_iter_free(it);
                out.close();
                removeFile(destPath);
                error = "write failed for " + e.relPath;
                mz_zip_reader_end(&zip);
                return false;
            }
            written += n;
            doneBytes += n;
            if (progress && totalBytes > 0) progress(doneBytes, totalBytes);
        }
        mz_zip_reader_extract_iter_free(it);
        out.close();
        if (!out) {
            removeFile(destPath);
            error = "close failed for " + e.relPath;
            mz_zip_reader_end(&zip);
            return false;
        }
        (void)written;
    }

    mz_zip_reader_end(&zip);
    if (progress) progress(totalBytes, totalBytes);
    return true;
}

#ifndef _WIN32
namespace {

bool runProcessCapture(const std::vector<std::string>& args, std::string& out, int& exitCode) {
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

uint64_t directoryBytes(const std::string& dir) {
    std::error_code ec;
    uint64_t total = 0;
    for (auto it = fs::recursive_directory_iterator(fsPath(dir), fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        auto sz = it->file_size(ec);
        if (!ec) total += (uint64_t)sz;
    }
    return total;
}

} // namespace

bool extractTarGz(const std::string& archivePath,
                  const std::string& destDir,
                  const HttpProgress& progress,
                  const HttpCancel& cancel,
                  std::string& error) {
    if (!fileExists(archivePath)) {
        error = "archive not found: " + archivePath;
        return false;
    }
    // 1. List names and validate every one before extracting a byte.
    std::string names;
    int rc = -1;
    if (!runProcessCapture({"tar", "-tzf", archivePath}, names, rc) || rc != 0) {
        error = "tar -tzf failed (tar missing or corrupt archive)";
        return false;
    }
    size_t start = 0;
    while (start < names.size()) {
        size_t nl = names.find('\n', start);
        std::string line = (nl == std::string::npos) ? names.substr(start) : names.substr(start, nl - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) {
            std::string rel;
            if (!normalizeArchivePath(line, rel)) {
                error = "unsafe path in archive: " + line;
                return false;
            }
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    // 2. Refuse symlink/hardlink/device members (only regular files and dirs).
    std::string verbose;
    if (!runProcessCapture({"tar", "-tvzf", archivePath}, verbose, rc) || rc != 0) {
        error = "tar -tvzf failed";
        return false;
    }
    start = 0;
    while (start < verbose.size()) {
        size_t nl = verbose.find('\n', start);
        std::string line = (nl == std::string::npos) ? verbose.substr(start) : verbose.substr(start, nl - start);
        if (!line.empty()) {
            char t = line[0];
            if (t != '-' && t != 'd') {
                error = "archive contains a non-regular member: " + line.substr(0, 80);
                return false;
            }
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    if (!ensureDirectory(destDir)) {
        error = "cannot create staging directory: " + destDir;
        return false;
    }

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
        execlp("tar", "tar", "-xzf", archivePath.c_str(), "-C", destDir.c_str(), "--no-same-owner", (char*)nullptr);
        _exit(127);
    }
    int status = 0;
    for (;;) {
        if (cancel && cancel()) {
            kill(pid, SIGTERM);
            waitpid(pid, &status, 0);
            error = "cancelled";
            return false;
        }
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) break;
        if (r < 0 && errno != EINTR) {
            error = "waitpid failed";
            return false;
        }
        if (progress) {
            uint64_t done = directoryBytes(destDir);
            progress(done, 0);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        error = "tar extraction failed (exit " +
                std::to_string(WIFEXITED(status) ? WEXITSTATUS(status) : -1) + ")";
        return false;
    }
    if (progress) {
        uint64_t done = directoryBytes(destDir);
        progress(done, done);
    }
    return true;
}

#else

bool extractTarGz(const std::string&,
                  const std::string&,
                  const HttpProgress&,
                  const HttpCancel&,
                  std::string& error) {
    error = "tar.gz archives are not supported on Windows (expected a .zip bundle)";
    return false;
}

#endif

} // namespace patcher
