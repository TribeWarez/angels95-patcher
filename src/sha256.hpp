#pragma once
// Compact self-contained SHA-256 (FIPS 180-4) used to verify downloaded
// update bundles against the sha256 published in the manifest / GitHub asset
// digest. No OpenSSL/BCrypt dependency so the patcher stays one small file.

#include <cstddef>
#include <cstdint>
#include <string>

namespace patcher {

class Sha256 {
public:
    Sha256();
    void update(const void* data, size_t len);
    std::string hexDigest();

private:
    void transform(const uint8_t block[64]);
    uint32_t m_state[8];
    uint64_t m_bitlen;
    uint8_t m_buffer[64];
    size_t m_bufferLen;
};

std::string sha256Hex(const void* data, size_t len);
std::string sha256File(const std::string& path); // "" on read error

} // namespace patcher
