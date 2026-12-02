#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace rrsw::zip {

struct Entry {
    std::string path;
    std::string bytes;
};

/// Builds a deterministic PKZIP (Store / method 0, CRC-32, UTF-8) archive in memory.
/// Rejects absolute paths, parent traversals ('..'), backslashes, or duplicate entry paths.
[[nodiscard]] std::expected<std::string, std::string> build_deterministic_zip(
    const std::vector<Entry>& entries);

[[nodiscard]] std::uint32_t crc32_ieee(std::string_view data) noexcept;

}  // namespace rrsw::zip
