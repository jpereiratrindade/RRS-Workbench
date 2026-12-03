#include "rrsw/identity.hpp"

#include <fcntl.h>
#include <pwd.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <ctime>
#include <format>
#include <limits>
#include <utility>
#include <vector>

namespace rrsw::identity {
namespace {

[[nodiscard]] std::string_view trim_ws(std::string_view v) noexcept {
    while (!v.empty() && (v.front() == ' ' || v.front() == '\t' || v.front() == '\r' || v.front() == '\n')) {
        v.remove_prefix(1);
    }
    while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r' || v.back() == '\n')) {
        v.remove_suffix(1);
    }
    return v;
}

[[nodiscard]] std::string sanitize_gecos_name(std::string_view gecos, std::string_view username) {
    const auto comma = gecos.find(',');
    std::string_view first = trim_ws(comma == std::string_view::npos ? gecos : gecos.substr(0, comma));
    std::string clean;
    clean.reserve(first.size());
    for (const unsigned char uc : first) {
        if (uc < 0x20u || uc == 0x7fu) continue;
        clean.push_back(static_cast<char>(uc));
    }
    const auto trimmed = trim_ws(clean);
    if (trimmed.empty() || trimmed == username) {
        return {};
    }
    return std::string(trimmed);
}

[[nodiscard]] std::string current_utc_iso8601() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_utc{};
    ::gmtime_r(&t, &tm_utc);
    return std::format(
        "{:04d}-{:02d}-{:02d}T{:02d}:{:02d}:{:02d}Z",
        tm_utc.tm_year + 1900,
        tm_utc.tm_mon + 1,
        tm_utc.tm_mday,
        tm_utc.tm_hour,
        tm_utc.tm_min,
        tm_utc.tm_sec);
}

struct PasswdInfo {
    std::string username;
    std::string display_name;
    std::string home_dir;
};

[[nodiscard]] PasswdInfo lookup_passwd_for_uid(uid_t uid) {
    PasswdInfo info;
    long init_size = ::sysconf(_SC_GETPW_R_SIZE_MAX);
    std::size_t buf_size = (init_size > 0) ? static_cast<std::size_t>(init_size) : 1024u;
    if (buf_size < 1024u) buf_size = 1024u;

    constexpr std::size_t kMaxBufSize = 65536u;
    std::vector<char> buf(buf_size);
    struct passwd pwd {};
    struct passwd* result = nullptr;

    while (true) {
        const int rc = ::getpwuid_r(uid, &pwd, buf.data(), buf.size(), &result);
        if (rc == 0) {
            if (result != nullptr) {
                if (pwd.pw_name != nullptr && *pwd.pw_name != '\0') {
                    info.username = pwd.pw_name;
                }
                if (pwd.pw_gecos != nullptr && *pwd.pw_gecos != '\0') {
                    info.display_name = sanitize_gecos_name(pwd.pw_gecos, info.username);
                }
                if (pwd.pw_dir != nullptr && *pwd.pw_dir != '\0') {
                    info.home_dir = pwd.pw_dir;
                }
            }
            break;
        }
        if (rc == ERANGE && buf.size() < kMaxBufSize) {
            buf_size = std::min(buf.size() * 2u, kMaxBufSize);
            buf.resize(buf_size);
            continue;
        }
        break;
    }

    if (info.username.empty()) {
        info.username = std::format("uid:{}", static_cast<std::uint64_t>(uid));
    }
    return info;
}

[[nodiscard]] bool write_all_fd(int fd, std::string_view data) {
    std::size_t written = 0;
    while (written < data.size()) {
        const ssize_t n = ::write(fd, data.data() + written, data.size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        written += static_cast<std::size_t>(n);
    }
    return true;
}

}  // namespace

std::string_view to_string(IdentityMode mode) noexcept {
    switch (mode) {
        case IdentityMode::OsEnforced: return "os-enforced";
        case IdentityMode::OsDefault: return "os-default";
    }
    return "os-enforced";
}

std::expected<IdentityMode, std::string> parse_identity_mode(std::string_view value) {
    if (value == "os-enforced") return IdentityMode::OsEnforced;
    if (value == "os-default") return IdentityMode::OsDefault;
    return std::unexpected(
        std::format("Modo de identidade invalido '{}' (use 'os-enforced' ou 'os-default')", value));
}

bool OsIdentity::matches_declared_actor(std::string_view candidate) const noexcept {
    const auto trimmed = trim_ws(candidate);
    if (trimmed.empty()) return false;
    if (trimmed == canonical_actor) return true;
    if (!account.empty() && trimmed == account) return true;
    if (!username.empty() && trimmed == username) return true;
    if (!display_name.empty() && trimmed == display_name) return true;
    return false;
}

json::Value OsIdentity::to_json() const {
    json::Object o;
    o.emplace("uid", static_cast<std::int64_t>(uid));
    o.emplace("username", username);
    o.emplace("display_name", display_name);
    o.emplace("hostname", hostname);
    o.emplace("account", account);
    o.emplace("canonical_actor", canonical_actor);
    o.emplace("source", source);
    return json::Value{std::move(o)};
}

void OsIdentity::stamp_string_metadata(
    json::Object& meta, IdentityMode mode, bool session_token_enabled) const {
    meta.insert_or_assign("os_user", json::Value{username});
    meta.insert_or_assign("os_uid", json::Value{std::to_string(uid)});
    meta.insert_or_assign("os_host", json::Value{hostname});
    meta.insert_or_assign("os_account", json::Value{account});
    if (!display_name.empty()) {
        meta.insert_or_assign("os_display_name", json::Value{display_name});
    }
    meta.insert_or_assign("identity_source", json::Value{source});
    meta.insert_or_assign("identity_mode", json::Value{std::string(to_string(mode))});
    meta.insert_or_assign(
        "session_auth",
        json::Value{session_token_enabled ? "os_session_token" : "loopback_unauthenticated"});
}

std::expected<std::string, std::string> ActorContext::resolve_actor(
    std::string_view declared, std::string_view field_name) const {
    const auto trimmed = trim_ws(declared);
    if (mode == IdentityMode::OsEnforced) {
        if (trimmed.empty() || identity.matches_declared_actor(trimmed)) {
            return identity.canonical_actor;
        }
        return std::unexpected(std::format(
            "Identidade declarada em '{}' ('{}') diverge da sessao OS autenticada ('{}')",
            field_name,
            trimmed,
            identity.account));
    }
    if (trimmed.empty()) {
        return identity.canonical_actor;
    }
    return std::string(trimmed);
}

OsIdentity detect_os_identity() {
    const uid_t euid = ::geteuid();
    const PasswdInfo pw = lookup_passwd_for_uid(euid);

    std::array<char, 256> host_buf{};
    std::string hostname = "localhost";
    if (::gethostname(host_buf.data(), host_buf.size()) == 0) {
        host_buf.back() = '\0';
        const auto h = trim_ws(std::string_view(host_buf.data()));
        if (!h.empty()) {
            hostname = std::string(h);
        }
    }

    OsIdentity id;
    id.uid = static_cast<std::uint32_t>(euid);
    id.username = pw.username;
    id.display_name = pw.display_name;
    id.hostname = std::move(hostname);
    id.account = std::format("{}@{}", id.username, id.hostname);
    id.canonical_actor = id.display_name.empty()
                             ? id.account
                             : std::format("{} ({})", id.display_name, id.account);
    id.source = "os_process_uid";
    return id;
}

std::expected<std::string, std::string> generate_session_token() {
    std::array<unsigned char, 32> bytes{};
    std::size_t filled = 0;

    while (filled < bytes.size()) {
        const ssize_t n = ::getrandom(bytes.data() + filled, bytes.size() - filled, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == ENOSYS) break;
            return std::unexpected(
                std::format("Failed generating OS session token via getrandom: {}", std::strerror(errno)));
        }
        filled += static_cast<std::size_t>(n);
    }

    if (filled < bytes.size()) {
        const int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            return std::unexpected(
                std::format("Failed opening /dev/urandom for session token: {}", std::strerror(errno)));
        }
        while (filled < bytes.size()) {
            const ssize_t n = ::read(fd, bytes.data() + filled, bytes.size() - filled);
            if (n < 0) {
                if (errno == EINTR) continue;
                const int err = errno;
                ::close(fd);
                return std::unexpected(
                    std::format("Failed reading /dev/urandom for session token: {}", std::strerror(err)));
            }
            if (n == 0) {
                ::close(fd);
                return std::unexpected("Unexpected EOF reading /dev/urandom");
            }
            filled += static_cast<std::size_t>(n);
        }
        ::close(fd);
    }

    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2u);
    for (const unsigned char b : bytes) {
        out.push_back(kHex[(b >> 4u) & 0x0fu]);
        out.push_back(kHex[b & 0x0fu]);
    }
    return out;
}

bool constant_time_equals(std::string_view a, std::string_view b) noexcept {
    const std::size_t max_len = (a.size() > b.size()) ? a.size() : b.size();
    unsigned int diff = static_cast<unsigned int>(a.size() ^ b.size());
    for (std::size_t i = 0; i < max_len; ++i) {
        const unsigned char ca = (i < a.size()) ? static_cast<unsigned char>(a[i]) : 0u;
        const unsigned char cb = (i < b.size()) ? static_cast<unsigned char>(b[i]) : 0u;
        diff |= static_cast<unsigned int>(ca ^ cb);
    }
    return diff == 0u;
}

std::filesystem::path default_session_dir() {
    if (const char* xdg = std::getenv("XDG_RUNTIME_DIR"); xdg != nullptr && *xdg != '\0') {
        return std::filesystem::path(xdg) / "rrsw";
    }
    const uid_t euid = ::geteuid();
    const PasswdInfo pw = lookup_passwd_for_uid(euid);
    if (!pw.home_dir.empty()) {
        return std::filesystem::path(pw.home_dir) / ".local/state/rrsw";
    }
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        return std::filesystem::path(home) / ".local/state/rrsw";
    }
    return std::filesystem::temp_directory_path() / std::format("rrsw-uid-{}", static_cast<std::uint64_t>(euid));
}

SessionFileGuard::~SessionFileGuard() {
    if (!path_.empty()) {
        std::error_code ec;
        std::filesystem::remove(path_, ec);
    }
}

SessionFileGuard::SessionFileGuard(SessionFileGuard&& other) noexcept
    : path_(std::exchange(other.path_, {})) {}

SessionFileGuard& SessionFileGuard::operator=(SessionFileGuard&& other) noexcept {
    if (this != &other) {
        if (!path_.empty()) {
            std::error_code ec;
            std::filesystem::remove(path_, ec);
        }
        path_ = std::exchange(other.path_, {});
    }
    return *this;
}

std::expected<SessionFileGuard, std::string> SessionFileGuard::create(
    const std::filesystem::path& path,
    const OsIdentity& id,
    std::string_view host,
    std::uint16_t port,
    std::string_view token) {
    if (path.empty()) {
        return std::unexpected("Session file path cannot be empty");
    }

    const auto parent = path.has_parent_path() ? path.parent_path() : std::filesystem::current_path();
    std::error_code ec;
    std::filesystem::create_directories(parent, ec);
    if (ec) {
        return std::unexpected(
            std::format("Cannot create session directory '{}': {}", parent.string(), ec.message()));
    }

    struct stat st {};
    if (::lstat(parent.c_str(), &st) != 0) {
        return std::unexpected(
            std::format("Cannot stat session directory '{}': {}", parent.string(), std::strerror(errno)));
    }
    if (!S_ISDIR(st.st_mode)) {
        return std::unexpected(
            std::format("Session path parent '{}' is not a real directory", parent.string()));
    }
    const uid_t euid = ::geteuid();
    if (st.st_uid != euid) {
        return std::unexpected(std::format(
            "Session directory '{}' is owned by uid {} instead of current euid {}",
            parent.string(),
            static_cast<std::uint64_t>(st.st_uid),
            static_cast<std::uint64_t>(euid)));
    }
    if (::chmod(parent.c_str(), S_IRWXU) != 0) {
        return std::unexpected(
            std::format("Cannot set 0700 permissions on '{}': {}", parent.string(), std::strerror(errno)));
    }

    const std::string base_url = std::format("http://{}:{}", host, port);
    const std::string launch_url = std::format("{}/?token={}", base_url, token);

    json::Object doc;
    doc.emplace("pid", static_cast<std::int64_t>(::getpid()));
    doc.emplace("uid", static_cast<std::int64_t>(id.uid));
    doc.emplace("username", id.username);
    doc.emplace("account", id.account);
    doc.emplace("canonical_actor", id.canonical_actor);
    doc.emplace("url", base_url);
    doc.emplace("launch_url", launch_url);
    doc.emplace("token", std::string(token));
    doc.emplace("started_at", current_utc_iso8601());
    const std::string content = json::dump(json::Value{std::move(doc)}, true) + "\n";

    const std::filesystem::path tmp_path =
        parent / std::format("{}.tmp.{}", path.filename().string(), static_cast<std::int64_t>(::getpid()));

    const int fd = ::open(
        tmp_path.c_str(),
        O_CREAT | O_WRONLY | O_TRUNC | O_NOFOLLOW | O_CLOEXEC,
        S_IRUSR | S_IWUSR);
    if (fd < 0) {
        return std::unexpected(
            std::format("Cannot create temporary session file '{}': {}", tmp_path.string(), std::strerror(errno)));
    }

    if (::fchmod(fd, S_IRUSR | S_IWUSR) != 0 || !write_all_fd(fd, content)) {
        const int err = errno;
        ::close(fd);
        std::filesystem::remove(tmp_path, ec);
        return std::unexpected(
            std::format("Failed writing session file '{}': {}", tmp_path.string(), std::strerror(err)));
    }
    ::close(fd);

    if (::rename(tmp_path.c_str(), path.c_str()) != 0) {
        const int err = errno;
        std::filesystem::remove(tmp_path, ec);
        return std::unexpected(
            std::format("Failed installing session file '{}': {}", path.string(), std::strerror(err)));
    }

    return SessionFileGuard{path};
}

}  // namespace rrsw::identity
