#pragma once

#include <string>
#include <string_view>

namespace rrsw::crypto {

/// Computes lowercase hex-encoded SHA-256 (FIPS 180-4) of the given byte sequence.
[[nodiscard]] std::string sha256_hex(std::string_view data);

}  // namespace rrsw::crypto
