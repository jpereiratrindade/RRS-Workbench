#include "rrsw/zip.hpp"

#include <array>
#include <format>
#include <set>

namespace rrsw::zip {
namespace {

constexpr std::array<std::uint32_t, 256> make_crc32_table() noexcept {
    std::array<std::uint32_t, 256> t{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t c = i;
        for (int k = 0; k < 8; ++k) {
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1u)) : (c >> 1u);
        }
        t[i] = c;
    }
    return t;
}

constexpr auto kCrcTable = make_crc32_table();

// Fixed DOS timestamp (2026-12-02 00:00:00) for reproducible archives
constexpr std::uint16_t kDosTime = 0x0000u;
constexpr std::uint16_t kDosDate = ((2026u - 1980u) << 9u) | (12u << 5u) | 2u;
constexpr std::uint16_t kUtf8Flag = 0x0800u;

void append_u16(std::string& out, std::uint16_t v) {
    out.push_back(static_cast<char>(v & 0xffu));
    out.push_back(static_cast<char>((v >> 8u) & 0xffu));
}

void append_u32(std::string& out, std::uint32_t v) {
    out.push_back(static_cast<char>(v & 0xffu));
    out.push_back(static_cast<char>((v >> 8u) & 0xffu));
    out.push_back(static_cast<char>((v >> 16u) & 0xffu));
    out.push_back(static_cast<char>((v >> 24u) & 0xffu));
}

[[nodiscard]] bool is_safe_zip_path(std::string_view p) noexcept {
    if (p.empty() || p.front() == '/' || p.back() == '/') return false;
    if (p.find('\\') != std::string_view::npos || p.find('\0') != std::string_view::npos) {
        return false;
    }
    std::size_t pos = 0;
    while (pos <= p.size()) {
        const auto slash = p.find('/', pos);
        const auto seg = (slash == std::string_view::npos) ? p.substr(pos) : p.substr(pos, slash - pos);
        if (seg.empty() || seg == "." || seg == "..") {
            return false;
        }
        if (slash == std::string_view::npos) break;
        pos = slash + 1;
    }
    return true;
}

}  // namespace

std::uint32_t crc32_ieee(std::string_view data) noexcept {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const unsigned char b : data) {
        crc = kCrcTable[(crc ^ b) & 0xffu] ^ (crc >> 8u);
    }
    return crc ^ 0xFFFFFFFFu;
}

std::expected<std::string, std::string> build_deterministic_zip(
    const std::vector<Entry>& entries) {
    struct Meta {
        std::string path;
        std::uint32_t crc;
        std::uint32_t size;
        std::uint32_t offset;
    };

    std::set<std::string> seen;
    std::string out;
    std::vector<Meta> metas;
    metas.reserve(entries.size());

    for (const auto& entry : entries) {
        if (!is_safe_zip_path(entry.path)) {
            return std::unexpected(std::format("Unsafe ZIP entry path '{}'", entry.path));
        }
        if (!seen.insert(entry.path).second) {
            return std::unexpected(std::format("Duplicate ZIP entry path '{}'", entry.path));
        }
        if (entry.bytes.size() > 0xFFFFFFFFull || entry.path.size() > 0xFFFFu) {
            return std::unexpected(std::format("ZIP entry '{}' exceeds format limits", entry.path));
        }

        const std::uint32_t offset = static_cast<std::uint32_t>(out.size());
        const std::uint32_t crc = crc32_ieee(entry.bytes);
        const std::uint32_t sz = static_cast<std::uint32_t>(entry.bytes.size());
        const std::uint16_t name_len = static_cast<std::uint16_t>(entry.path.size());

        // Local file header
        append_u32(out, 0x04034B50u);
        append_u16(out, 20u);  // version needed
        append_u16(out, kUtf8Flag);
        append_u16(out, 0u);   // method 0 = Store
        append_u16(out, kDosTime);
        append_u16(out, kDosDate);
        append_u32(out, crc);
        append_u32(out, sz);
        append_u32(out, sz);
        append_u16(out, name_len);
        append_u16(out, 0u);   // extra length
        out += entry.path;
        out += entry.bytes;

        metas.push_back(Meta{entry.path, crc, sz, offset});
    }

    const std::uint32_t cd_offset = static_cast<std::uint32_t>(out.size());
    for (const auto& m : metas) {
        const std::uint16_t name_len = static_cast<std::uint16_t>(m.path.size());
        // Central directory file header
        append_u32(out, 0x02014B50u);
        append_u16(out, 20u);  // version made by
        append_u16(out, 20u);  // version needed
        append_u16(out, kUtf8Flag);
        append_u16(out, 0u);   // Store
        append_u16(out, kDosTime);
        append_u16(out, kDosDate);
        append_u32(out, m.crc);
        append_u32(out, m.size);
        append_u32(out, m.size);
        append_u16(out, name_len);
        append_u16(out, 0u);  // extra len
        append_u16(out, 0u);  // comment len
        append_u16(out, 0u);  // disk start
        append_u16(out, 0u);  // internal attrs
        append_u32(out, 0u);  // external attrs
        append_u32(out, m.offset);
        out += m.path;
    }

    const std::uint32_t cd_size = static_cast<std::uint32_t>(out.size()) - cd_offset;
    const std::uint16_t count = static_cast<std::uint16_t>(metas.size());

    // End of central directory record
    append_u32(out, 0x06054B50u);
    append_u16(out, 0u);
    append_u16(out, 0u);
    append_u16(out, count);
    append_u16(out, count);
    append_u32(out, cd_size);
    append_u32(out, cd_offset);
    append_u16(out, 0u);

    return out;
}

}  // namespace rrsw::zip
