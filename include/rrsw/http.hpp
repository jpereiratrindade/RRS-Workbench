#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>

namespace rrsw::http {

inline constexpr std::size_t kDefaultMaxHttpBodyBytes = 16u * 1024u * 1024u;
inline constexpr std::size_t kMaxHttpBodyBytes = kDefaultMaxHttpBodyBytes;

struct HttpRequest {
    std::string method;
    std::string target;
    std::map<std::string, std::string> headers;
    std::string body;
};

struct HttpResponse {
    int status{200};
    std::string reason{"OK"};
    std::map<std::string, std::string> headers;
    std::string body;
};

struct ParsedUrl {
    std::string scheme{"http"};
    std::string host;
    std::uint16_t port{80};

    [[nodiscard]] std::string to_string() const;
};

[[nodiscard]] std::string to_lower_ascii(std::string_view s);

[[nodiscard]] std::expected<ParsedUrl, std::string> parse_http_url(std::string_view url);

[[nodiscard]] bool is_loopback_host(std::string_view host);

[[nodiscard]] std::expected<std::string, std::string> url_decode(std::string_view s);

[[nodiscard]] std::string strip_query(std::string_view target);

[[nodiscard]] std::string json_escape(std::string_view s);

[[nodiscard]] HttpResponse json_error_response(
    int status,
    std::string reason,
    std::string_view code,
    std::string_view message);

[[nodiscard]] std::string mime_type_for_path(const std::filesystem::path& path);

/// Resolves a URL path safely within web_root, returning 403 on traversal attempts
/// or 404 when the file does not exist or is a directory.
[[nodiscard]] std::expected<std::filesystem::path, int> resolve_static_path(
    const std::filesystem::path& web_root, std::string_view url_path);

[[nodiscard]] std::expected<HttpRequest, std::pair<int, std::string>> read_http_request(
    int client_fd, std::size_t max_body_bytes = kMaxHttpBodyBytes);

[[nodiscard]] std::expected<HttpResponse, std::string> parse_http_response(
    std::string_view raw, std::size_t max_body_bytes = kMaxHttpBodyBytes);

[[nodiscard]] std::string serialize_http_response(const HttpResponse& resp);

[[nodiscard]] bool send_all(int fd, std::string_view data);

}  // namespace rrsw::http

