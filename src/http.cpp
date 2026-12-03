#include "rrsw/http.hpp"

#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <format>
#include <limits>
#include <system_error>

namespace rrsw::http {
namespace {

[[nodiscard]] int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

[[nodiscard]] std::string_view trim_ows(std::string_view v) {
    while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) {
        v.remove_prefix(1);
    }
    while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r')) {
        v.remove_suffix(1);
    }
    return v;
}

}  // namespace

std::string ParsedUrl::to_string() const {
    return std::format("{}://{}:{}", scheme, host, port);
}

std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const unsigned char uc : s) {
        out.push_back(static_cast<char>(std::tolower(uc)));
    }
    return out;
}

std::expected<ParsedUrl, std::string> parse_http_url(std::string_view url) {
    constexpr std::string_view kPrefix = "http://";
    if (url.size() <= kPrefix.size() || to_lower_ascii(url.substr(0, kPrefix.size())) != kPrefix) {
        return std::unexpected("URL must start with 'http://'");
    }

    auto authority = url.substr(kPrefix.size());
    if (const auto slash = authority.find('/'); slash != std::string_view::npos) {
        const auto rest = authority.substr(slash);
        if (rest != "/") {
            return std::unexpected("Upstream URL must not include a base path");
        }
        authority = authority.substr(0, slash);
    }

    if (authority.empty()) {
        return std::unexpected("URL host is empty");
    }

    ParsedUrl parsed;
    parsed.scheme = "http";

    const auto colon = authority.rfind(':');
    if (colon != std::string_view::npos) {
        const auto host_part = authority.substr(0, colon);
        const auto port_part = authority.substr(colon + 1);
        if (host_part.empty() || port_part.empty()) {
            return std::unexpected("Invalid host:port in URL");
        }
        unsigned long port_val = 0;
        const auto [ptr, ec] =
            std::from_chars(port_part.data(), port_part.data() + port_part.size(), port_val);
        if (ec != std::errc{} || ptr != port_part.data() + port_part.size() ||
            port_val == 0 || port_val > std::numeric_limits<std::uint16_t>::max()) {
            return std::unexpected("Port must be an integer between 1 and 65535");
        }
        parsed.host = std::string(host_part);
        parsed.port = static_cast<std::uint16_t>(port_val);
    } else {
        parsed.host = std::string(authority);
        parsed.port = 80;
    }

    for (const unsigned char c : parsed.host) {
        if (std::isspace(c) != 0 || c == '/' || c == '\\' || c == '?' || c == '#') {
            return std::unexpected("Invalid character in URL host");
        }
    }
    return parsed;
}

bool is_loopback_host(std::string_view host) {
    const auto lower = to_lower_ascii(host);
    return lower == "127.0.0.1" || lower == "localhost";
}

std::expected<std::string, std::string> url_decode(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%') {
            if (i + 2 >= s.size()) {
                return std::unexpected("Truncated percent-encoding in URL");
            }
            const int hi = hex_digit(s[i + 1]);
            const int lo = hex_digit(s[i + 2]);
            if (hi < 0 || lo < 0) {
                return std::unexpected("Invalid hex digit in URL percent-encoding");
            }
            out.push_back(static_cast<char>((hi << 4) | lo));
            i += 2;
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

std::string strip_query(std::string_view target) {
    const auto q = target.find('?');
    return std::string((q == std::string_view::npos) ? target : target.substr(0, q));
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (const unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    out += std::format("\\u{:04x}", static_cast<unsigned int>(c));
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

HttpResponse json_error_response(
    int status,
    std::string reason,
    std::string_view code,
    std::string_view message) {
    HttpResponse resp;
    resp.status = status;
    resp.reason = std::move(reason);
    resp.headers.emplace("Content-Type", "application/json; charset=utf-8");
    resp.headers.emplace("Cache-Control", "no-store");
    resp.headers.emplace("Connection", "close");
    resp.headers.emplace("X-Content-Type-Options", "nosniff");
    resp.headers.emplace("Referrer-Policy", "no-referrer");
    resp.body = std::format(
        "{{\"ok\":false,\"error\":{{\"code\":\"{}\",\"message\":\"{}\"}}}}\n",
        json_escape(code),
        json_escape(message));
    return resp;
}

std::string mime_type_for_path(const std::filesystem::path& path) {
    const auto ext = to_lower_ascii(path.extension().string());
    if (ext == ".html" || ext == ".htm") return "text/html; charset=utf-8";
    if (ext == ".css") return "text/css; charset=utf-8";
    if (ext == ".js" || ext == ".mjs") return "application/javascript; charset=utf-8";
    if (ext == ".svg") return "image/svg+xml";
    if (ext == ".json") return "application/json; charset=utf-8";
    if (ext == ".png") return "image/png";
    if (ext == ".ico") return "image/x-icon";
    if (ext == ".txt" || ext == ".md") return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

std::expected<std::filesystem::path, int> resolve_static_path(
    const std::filesystem::path& web_root, std::string_view url_path) {
    const auto clean_target = strip_query(url_path);
    auto decoded = url_decode(clean_target);
    if (!decoded) {
        return std::unexpected(400);
    }

    if (decoded->find('\0') != std::string::npos || decoded->find('\\') != std::string::npos) {
        return std::unexpected(403);
    }

    std::string rel = *decoded;
    if (rel.empty() || rel == "/") {
        rel = "index.html";
    } else if (rel.front() == '/') {
        rel.erase(rel.begin());
    }

    const std::filesystem::path rel_path(rel);
    for (const auto& part : rel_path) {
        if (part == "..") {
            return std::unexpected(403);
        }
    }

    std::error_code ec;
    const auto root_canon = std::filesystem::canonical(web_root, ec);
    if (ec) {
        return std::unexpected(404);
    }

    const auto candidate = std::filesystem::weakly_canonical(root_canon / rel_path, ec);
    if (ec) {
        return std::unexpected(404);
    }

    auto root_it = root_canon.begin();
    auto cand_it = candidate.begin();
    for (; root_it != root_canon.end(); ++root_it, ++cand_it) {
        if (cand_it == candidate.end() || *root_it != *cand_it) {
            return std::unexpected(403);
        }
    }

    if (!std::filesystem::exists(candidate, ec) || std::filesystem::is_directory(candidate, ec)) {
        return std::unexpected(404);
    }
    return candidate;
}

std::expected<HttpRequest, std::pair<int, std::string>> read_http_request(
    int client_fd, std::size_t max_body_bytes) {
    std::string raw;
    raw.reserve(4096);
    std::array<char, 4096> buf{};
    std::size_t header_end = std::string::npos;

    while (header_end == std::string::npos) {
        const ssize_t n = ::recv(client_fd, buf.data(), buf.size(), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return std::unexpected(std::pair{400, std::string("Socket read error")});
        }
        if (n == 0) {
            break;
        }
        raw.append(buf.data(), static_cast<std::size_t>(n));
        if (raw.size() > 64u * 1024u) {
            return std::unexpected(std::pair{431, std::string("Request Header Fields Too Large")});
        }
        header_end = raw.find("\r\n\r\n");
    }

    if (header_end == std::string::npos) {
        return std::unexpected(std::pair{400, std::string("Malformed HTTP request headers")});
    }

    const std::string_view head_view(raw.data(), header_end);
    const auto first_crlf = head_view.find("\r\n");
    const std::string_view req_line =
        (first_crlf == std::string_view::npos) ? head_view : head_view.substr(0, first_crlf);

    const auto sp1 = req_line.find(' ');
    const auto sp2 = (sp1 == std::string_view::npos) ? std::string_view::npos : req_line.find(' ', sp1 + 1);
    if (sp1 == std::string_view::npos || sp2 == std::string_view::npos) {
        return std::unexpected(std::pair{400, std::string("Malformed HTTP request line")});
    }

    HttpRequest req;
    req.method = std::string(req_line.substr(0, sp1));
    req.target = std::string(req_line.substr(sp1 + 1, sp2 - sp1 - 1));

    std::size_t line_start = (first_crlf == std::string_view::npos) ? head_view.size() : (first_crlf + 2);
    while (line_start < head_view.size()) {
        const auto next_crlf = head_view.find("\r\n", line_start);
        const auto line = (next_crlf == std::string_view::npos)
                              ? head_view.substr(line_start)
                              : head_view.substr(line_start, next_crlf - line_start);
        if (const auto colon = line.find(':'); colon != std::string_view::npos) {
            auto key = to_lower_ascii(line.substr(0, colon));
            auto val = trim_ows(line.substr(colon + 1));
            if (key == "cookie") {
                if (auto existing = req.headers.find(key); existing != req.headers.end() && !existing->second.empty()) {
                    existing->second.append("; ");
                    existing->second.append(val);
                } else {
                    req.headers.insert_or_assign(std::move(key), std::string(val));
                }
            } else {
                req.headers.insert_or_assign(std::move(key), std::string(val));
            }
        }
        if (next_crlf == std::string_view::npos) break;
        line_start = next_crlf + 2;
    }

    std::size_t content_len = 0;
    if (const auto cl_it = req.headers.find("content-length"); cl_it != req.headers.end()) {
        const auto& s = cl_it->second;
        const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), content_len);
        if (ec != std::errc{} || ptr != s.data() + s.size()) {
            return std::unexpected(std::pair{400, std::string("Invalid Content-Length header")});
        }
        if (content_len > max_body_bytes) {
            return std::unexpected(std::pair{413, std::string("Payload Too Large")});
        }
    }

    const std::size_t body_offset = header_end + 4;
    if (raw.size() > body_offset) {
        req.body.append(raw.data() + body_offset, raw.size() - body_offset);
    }
    while (req.body.size() < content_len) {
        const ssize_t n = ::recv(client_fd, buf.data(), buf.size(), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return std::unexpected(std::pair{400, std::string("Socket error reading body")});
        }
        if (n == 0) {
            return std::unexpected(std::pair{400, std::string("Unexpected EOF while reading HTTP body")});
        }
        req.body.append(buf.data(), static_cast<std::size_t>(n));
        if (req.body.size() > max_body_bytes) {
            return std::unexpected(std::pair{413, std::string("Payload Too Large")});
        }
    }
    if (req.body.size() > content_len) {
        req.body.resize(content_len);
    }
    return req;
}

std::expected<HttpResponse, std::string> parse_http_response(
    std::string_view raw, std::size_t max_body_bytes) {
    const auto header_end = raw.find("\r\n\r\n");
    if (header_end == std::string_view::npos) {
        return std::unexpected("Malformed HTTP response headers");
    }

    const auto head_view = raw.substr(0, header_end);
    const auto first_crlf = head_view.find("\r\n");
    const auto status_line =
        (first_crlf == std::string_view::npos) ? head_view : head_view.substr(0, first_crlf);

    const auto sp1 = status_line.find(' ');
    if (sp1 == std::string_view::npos) {
        return std::unexpected("Malformed HTTP status line");
    }
    const auto rest = status_line.substr(sp1 + 1);
    const auto sp2 = rest.find(' ');
    const auto code_sv = (sp2 == std::string_view::npos) ? rest : rest.substr(0, sp2);
    const auto reason_sv = (sp2 == std::string_view::npos) ? std::string_view{} : trim_ows(rest.substr(sp2 + 1));

    int status = 0;
    const auto [ptr, ec] = std::from_chars(code_sv.data(), code_sv.data() + code_sv.size(), status);
    if (ec != std::errc{} || ptr != code_sv.data() + code_sv.size() || status < 100 || status > 599) {
        return std::unexpected("Invalid HTTP status code");
    }

    HttpResponse resp;
    resp.status = status;
    resp.reason = reason_sv.empty() ? "OK" : std::string(reason_sv);

    std::size_t line_start = (first_crlf == std::string_view::npos) ? head_view.size() : (first_crlf + 2);
    while (line_start < head_view.size()) {
        const auto next_crlf = head_view.find("\r\n", line_start);
        const auto line = (next_crlf == std::string_view::npos)
                              ? head_view.substr(line_start)
                              : head_view.substr(line_start, next_crlf - line_start);
        if (const auto colon = line.find(':'); colon != std::string_view::npos) {
            auto key = to_lower_ascii(line.substr(0, colon));
            auto val = trim_ows(line.substr(colon + 1));
            resp.headers.insert_or_assign(std::move(key), std::string(val));
        }
        if (next_crlf == std::string_view::npos) break;
        line_start = next_crlf + 2;
    }

    auto body = raw.substr(header_end + 4);
    if (body.size() > max_body_bytes) {
        return std::unexpected("Upstream response exceeds maximum size");
    }
    if (const auto cl_it = resp.headers.find("content-length"); cl_it != resp.headers.end()) {
        std::size_t cl = 0;
        const auto& s = cl_it->second;
        const auto [cl_ptr, cl_ec] = std::from_chars(s.data(), s.data() + s.size(), cl);
        if (cl_ec != std::errc{} || cl_ptr != s.data() + s.size()) {
            return std::unexpected("Invalid upstream Content-Length");
        }
        if (cl > max_body_bytes) {
            return std::unexpected("Upstream Content-Length exceeds maximum size");
        }
        if (body.size() < cl) {
            return std::unexpected("Truncated upstream response body");
        }
        body = body.substr(0, cl);
    }
    resp.body = std::string(body);
    return resp;
}

std::string serialize_http_response(const HttpResponse& resp) {
    std::string out = std::format("HTTP/1.1 {} {}\r\n", resp.status, resp.reason);
    bool has_cl = false;
    bool has_ct = false;
    bool has_conn = false;
    for (const auto& [k, v] : resp.headers) {
        const auto lk = to_lower_ascii(k);
        if (lk == "content-length") has_cl = true;
        if (lk == "content-type") has_ct = true;
        if (lk == "connection") has_conn = true;
        out += std::format("{}: {}\r\n", k, v);
    }
    if (!has_ct) out += "Content-Type: application/json; charset=utf-8\r\n";
    if (!has_cl) out += std::format("Content-Length: {}\r\n", resp.body.size());
    if (!has_conn) out += "Connection: close\r\n";
    out += "\r\n";
    out += resp.body;
    return out;
}

bool send_all(int fd, std::string_view data) {
    std::size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) {
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

}  // namespace rrsw::http

