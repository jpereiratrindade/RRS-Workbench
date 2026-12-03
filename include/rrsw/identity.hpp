#pragma once

#include "rrsw/json.hpp"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

namespace rrsw::identity {

enum class IdentityMode {
    OsEnforced,
    OsDefault,
};

[[nodiscard]] std::string_view to_string(IdentityMode mode) noexcept;
[[nodiscard]] std::expected<IdentityMode, std::string> parse_identity_mode(std::string_view value);

struct OsIdentity {
    std::uint32_t uid{0};
    std::string username;
    std::string display_name;
    std::string hostname;
    std::string account;
    std::string canonical_actor;
    std::string source{"os_process_uid"};

    [[nodiscard]] bool matches_declared_actor(std::string_view candidate) const noexcept;
    [[nodiscard]] json::Value to_json() const;
    void stamp_string_metadata(
        json::Object& meta, IdentityMode mode, bool session_token_enabled) const;
};

struct ActorContext {
    OsIdentity identity;
    IdentityMode mode{IdentityMode::OsEnforced};
    bool session_token_enabled{false};

    [[nodiscard]] std::expected<std::string, std::string> resolve_actor(
        std::string_view declared, std::string_view field_name) const;
};

[[nodiscard]] OsIdentity detect_os_identity();
[[nodiscard]] std::expected<std::string, std::string> generate_session_token();
[[nodiscard]] bool constant_time_equals(std::string_view a, std::string_view b) noexcept;
[[nodiscard]] std::filesystem::path default_session_dir();

class SessionFileGuard {
public:
    SessionFileGuard() = default;
    ~SessionFileGuard();

    SessionFileGuard(const SessionFileGuard&) = delete;
    SessionFileGuard& operator=(const SessionFileGuard&) = delete;
    SessionFileGuard(SessionFileGuard&& other) noexcept;
    SessionFileGuard& operator=(SessionFileGuard&& other) noexcept;

    [[nodiscard]] static std::expected<SessionFileGuard, std::string> create(
        const std::filesystem::path& path,
        const OsIdentity& id,
        std::string_view host,
        std::uint16_t port,
        std::string_view token);

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

private:
    explicit SessionFileGuard(std::filesystem::path p) : path_(std::move(p)) {}
    std::filesystem::path path_;
};

}  // namespace rrsw::identity
