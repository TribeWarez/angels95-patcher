#pragma once
// Archive extraction for update bundles.
//   *.zip            extracted with vendored miniz (all platforms)
//   *.tar.gz/*.tgz   extracted with the system `tar` on POSIX
// Every member path is validated before anything is written: no absolute
// paths, no drive letters, no ".." components, no symlink members.

#include <cstdint>
#include <functional>
#include <string>

#include "http.hpp"

namespace patcher {

bool extractZip(const std::string& archivePath,
                const std::string& destDir,
                const HttpProgress& progress,
                const HttpCancel& cancel,
                std::string& error);

bool extractTarGz(const std::string& archivePath,
                  const std::string& destDir,
                  const HttpProgress& progress,
                  const HttpCancel& cancel,
                  std::string& error);

// Validates/normalises one archive member path. Returns false for absolute,
// drive-qualified or parent-traversing paths.
bool normalizeArchivePath(const std::string& raw, std::string& out);

} // namespace patcher
