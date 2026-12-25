#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace lessmsi {

// Pure C++ cryptographic hash helpers (zero OpenSSL / external dependencies)
std::string sha256_hex(const uint8_t* data, size_t len);
std::string md5_hex(const uint8_t* data, size_t len);
void md5_raw(const uint8_t* data, size_t len, uint8_t out16[16]);

// Pure C++ RFC 8259 JSON escaping & formatting helpers (#181)
std::string json_escape(const std::string& s);
std::string json_quote(const std::string& s);

} // namespace lessmsi
