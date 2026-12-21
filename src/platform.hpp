#pragma once
// ---------------------------------------------------------------------------
// platform.hpp - thin OS layer for the Angels95 patcher.
//
// Everything that is not pure C++ std::filesystem lives here: locating the
// executable/host platform, registry install discovery (Windows), detached
// process launch, opening URLs, and UTF-8 <-> native path conversion.
// ---------------------------------------------------------------------------

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace patcher {

// UTF-8 string <-> std::filesystem::path (Windows paths are UTF-16 internally).
inline std::filesystem::path fsPath(const std::string& utf8) {
#if defined(__cpp_lib_char8_t)
    return std::filesystem::path(
        std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
#else
    return std::filesystem::u8path(utf8);
#endif
}

inline std::string pathUtf8(const std::filesystem::path& p) {
    auto s = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

std::string executablePath();
unsigned long processId();
std::string hostPlatformId();            // "windows-x86_64" / "linux-x86_64"
std::string defaultInstallRoot();
std::string registryInstallRoot();       // Windows uninstall key; "" elsewhere

// Patcher GUI settings (persisted user choices, currently the install root).
std::string patcherSettingsPath();       // e.g. %APPDATA%/Angels95/patcher.ini
std::string loadSavedInstallRoot();      // "" when no override is saved
bool saveInstallRoot(const std::string& root);

bool pathExists(const std::string& path);
bool directoryExists(const std::string& path);
bool fileExists(const std::string& path);
bool ensureDirectory(const std::string& path);
bool ensureParentDirectory(const std::string& filePath);
bool readTextFile(const std::string& path, std::string& out);
bool writeTextFile(const std::string& path, const std::string& data);
uint64_t fileSize(const std::string& path);
bool removeFile(const std::string& path);
bool removeDirectoryRecursive(const std::string& path);
bool renamePath(const std::string& from, const std::string& to);
bool copyFileReplacing(const std::string& from, const std::string& to, std::string& error);
std::string absolutePath(const std::string& path);
std::string parentPath(const std::string& path);
std::string joinPath(const std::string& a, const std::string& b);
std::string fileName(const std::string& path);

bool launchDetached(const std::string& exe,
                    const std::vector<std::string>& args,
                    const std::string& cwd,
                    std::string& error);
bool openUrl(const std::string& url);
bool openFolder(const std::string& path);

std::string trim(const std::string& s);
std::string lowerAscii(std::string s);
std::string formatBytes(uint64_t bytes);

} // namespace patcher
