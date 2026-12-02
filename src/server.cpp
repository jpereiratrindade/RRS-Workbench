#include "rrsw/server.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <utility>

namespace rrsw::server {
namespace {

[[nodiscard]] std::optional<std::string> extract_json_string_field(
    std::string_view json_text, std::string_view field_name) {
    const std::string needle = std::format("\"{}\"", field_name);
    const auto key_pos = json_text.find(needle);
    if (key_pos == std::string_view::npos) {
        return std::nullopt;
    }
    std::size_t pos = key_pos + needle.size();
    while (pos < json_text.size() &&
           (json_text[pos] == ' ' || json_text[pos] == '\t' ||
            json_text[pos] == '\r' || json_text[pos] == '\n')) {
        ++pos;
    }
    if (pos >= json_text.size() || json_text[pos] != ':') {
        return std::nullopt;
    }
    ++pos;
    while (pos < json_text.size() &&
           (json_text[pos] == ' ' || json_text[pos] == '\t' ||
            json_text[pos] == '\r' || json_text[pos] == '\n')) {
        ++pos;
    }
    if (pos >= json_text.size() || json_text[pos] != '"') {
        return std::nullopt;
    }
    ++pos;
    std::string out;
    while (pos < json_text.size()) {
        const char c = json_text[pos++];
        if (c == '"') {
            return out;
        }
        if (c == '\\') {
            if (pos >= json_text.size()) {
                return std::nullopt;
            }
            const char esc = json_text[pos++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                default: return std::nullopt;
            }
        } else {
            out.push_back(c);
        }
    }
    return std::nullopt;
}

[[nodiscard]] bool is_mutation_allowed_in_read_first(
    std::string_view method, std::string_view upstream_path) {
    if (method == "GET" || method == "HEAD") {
        return true;
    }
    return method == "POST" && http::strip_query(upstream_path) == "/v0.1/bundles/import";
}

}  // namespace

WorkbenchRouter::WorkbenchRouter(
    ServerConfig config, std::shared_ptr<upstream::UpstreamClient> upstream_client)
    : config_(std::move(config)), upstream_client_(std::move(upstream_client)) {}

http::ParsedUrl WorkbenchRouter::current_upstream() const {
    std::lock_guard lock(mu_);
    return config_.upstream;
}

http::HttpResponse WorkbenchRouter::build_info_response(const http::ParsedUrl& upstream) const {
    http::HttpResponse resp;
    resp.status = 200;
    resp.reason = "OK";
    resp.headers.emplace("Content-Type", "application/json; charset=utf-8");
    resp.headers.emplace("Cache-Control", "no-store");
    resp.headers.emplace("Connection", "close");
    const std::string_view mode = config_.allow_mutations ? "read-write" : "read-first";
    resp.body = std::format(
        "{{\"ok\":true,\"version\":\"{}\",\"mode\":\"{}\",\"allow_mutations\":{},\"allow_remote_upstream\":{},\"upstream_url\":\"{}\"}}\n",
        http::json_escape(config_.version),
        mode,
        config_.allow_mutations ? "true" : "false",
        config_.allow_remote_upstream ? "true" : "false",
        http::json_escape(upstream.to_string()));
    return resp;
}

http::HttpResponse WorkbenchRouter::handle_upstream_update(const http::HttpRequest& req) {
    const auto upstream_str = extract_json_string_field(req.body, "upstream");
    if (!upstream_str.has_value()) {
        return http::json_error_response(
            400, "Bad Request", "INVALID_PARAMETER", "Body must be JSON containing string field 'upstream'");
    }
    auto parsed = http::parse_http_url(*upstream_str);
    if (!parsed) {
        return http::json_error_response(
            400, "Bad Request", "INVALID_UPSTREAM_URL", parsed.error());
    }
    if (!config_.allow_remote_upstream && !http::is_loopback_host(parsed->host)) {
        return http::json_error_response(
            403,
            "Forbidden",
            "REMOTE_UPSTREAM_DISABLED",
            "Remote upstream hosts are disabled; use 127.0.0.1/localhost or start rrsw with --allow-remote-upstream");
    }
    {
        std::lock_guard lock(mu_);
        config_.upstream = *parsed;
    }
    return build_info_response(*parsed);
}

http::HttpResponse WorkbenchRouter::handle_api_proxy(const http::HttpRequest& req) {
    std::string upstream_path = req.target.substr(4);  // strip "/api"
    if (upstream_path.empty() || upstream_path.front() == '?') {
        upstream_path.insert(upstream_path.begin(), '/');
    }

    if (!config_.allow_mutations && !is_mutation_allowed_in_read_first(req.method, upstream_path)) {
        return http::json_error_response(
            405,
            "Method Not Allowed",
            "READ_FIRST_MODE",
            std::format(
                "Workbench is running in read-first mode; {} {} is blocked (restart with --allow-mutations to enable)",
                req.method,
                http::strip_query(upstream_path)));
    }

    const auto target = current_upstream();
    std::string content_type;
    if (const auto ct = req.headers.find("content-type"); ct != req.headers.end()) {
        content_type = ct->second;
    }

    auto resp = upstream_client_->forward(target, req.method, upstream_path, content_type, req.body);
    resp.headers.insert_or_assign("Cache-Control", "no-store");
    resp.headers.insert_or_assign("Connection", "close");
    resp.headers.erase("transfer-encoding");
    resp.headers.erase("content-length");
    return resp;
}

http::HttpResponse WorkbenchRouter::handle_static(const http::HttpRequest& req) const {
    if (req.method != "GET" && req.method != "HEAD") {
        return http::json_error_response(
            405, "Method Not Allowed", "METHOD_NOT_ALLOWED", "Only GET/HEAD allowed for static assets");
    }

    const auto resolved = http::resolve_static_path(config_.web_dir, req.target);
    if (!resolved) {
        if (resolved.error() == 403) {
            return http::json_error_response(403, "Forbidden", "FORBIDDEN", "Access denied");
        }
        if (resolved.error() == 400) {
            return http::json_error_response(400, "Bad Request", "INVALID_PATH", "Malformed URL path");
        }
        return http::json_error_response(404, "Not Found", "NOT_FOUND", "Asset not found");
    }

    std::ifstream ifs(*resolved, std::ios::binary);
    if (!ifs) {
        return http::json_error_response(404, "Not Found", "NOT_FOUND", "Asset could not be opened");
    }

    http::HttpResponse resp;
    resp.status = 200;
    resp.reason = "OK";
    resp.headers.emplace("Content-Type", http::mime_type_for_path(*resolved));
    resp.headers.emplace("Cache-Control", "no-store");
    resp.headers.emplace("Connection", "close");
    if (req.method == "GET") {
        resp.body.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
    }
    return resp;
}

http::HttpResponse WorkbenchRouter::handle(const http::HttpRequest& req) {
    const auto path = http::strip_query(req.target);

    if (path == "/workbench/info") {
        if (req.method != "GET") {
            return http::json_error_response(
                405, "Method Not Allowed", "METHOD_NOT_ALLOWED", "Use GET for /workbench/info");
        }
        return build_info_response(current_upstream());
    }

    if (path == "/workbench/upstream") {
        if (req.method != "POST") {
            return http::json_error_response(
                405, "Method Not Allowed", "METHOD_NOT_ALLOWED", "Use POST for /workbench/upstream");
        }
        return handle_upstream_update(req);
    }

    if (path == "/api" || path.starts_with("/api/")) {
        return handle_api_proxy(req);
    }

    return handle_static(req);
}

WorkbenchServer::WorkbenchServer(
    ServerConfig config, std::shared_ptr<upstream::UpstreamClient> upstream_client)
    : router_(std::move(config), std::move(upstream_client)) {}

WorkbenchServer::~WorkbenchServer() {
    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
}

std::expected<std::uint16_t, std::string> WorkbenchServer::start(
    std::string_view host, std::uint16_t port) {
    if (listen_fd_ >= 0) {
        return bound_port_;
    }

    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return std::unexpected(std::format("Failed to create socket: {}", std::strerror(errno)));
    }

    const int opt = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (host == "0.0.0.0") {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else {
        const std::string host_str{host == "localhost" ? "127.0.0.1" : host};
        if (::inet_pton(AF_INET, host_str.c_str(), &addr.sin_addr) != 1) {
            ::close(fd);
            return std::unexpected(std::format("Invalid IPv4 bind address '{}'", host));
        }
    }

    if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        const int err = errno;
        ::close(fd);
        return std::unexpected(std::format("Failed to bind {}:{}: {}", host, port, std::strerror(err)));
    }

    if (::listen(fd, 64) != 0) {
        const int err = errno;
        ::close(fd);
        return std::unexpected(std::format("Failed to listen on socket: {}", std::strerror(err)));
    }

    sockaddr_in bound{};
    socklen_t bound_len = sizeof(bound);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &bound_len) != 0) {
        ::close(fd);
        return std::unexpected("Failed to inspect bound socket port");
    }

    listen_fd_ = fd;
    bound_port_ = ntohs(bound.sin_port);
    stop_requested_.store(false);
    return bound_port_;
}

void WorkbenchServer::serve_loop() {
    if (listen_fd_ < 0) {
        return;
    }

    while (!stop_requested_.load()) {
        pollfd pfd{};
        pfd.fd = listen_fd_;
        pfd.events = POLLIN;
        const int ready = ::poll(&pfd, 1, 100);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ready == 0 || (pfd.revents & POLLIN) == 0) {
            continue;
        }

        sockaddr_in client_addr{};
        socklen_t client_len = sizeof(client_addr);
        const int client_fd =
            ::accept(listen_fd_, reinterpret_cast<sockaddr*>(&client_addr), &client_len);
        if (client_fd < 0) {
            if (errno == EINTR) continue;
            break;
        }

        timeval tv{};
        tv.tv_sec = 5;
        tv.tv_usec = 0;
        ::setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::setsockopt(client_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

        auto req = http::read_http_request(client_fd);
        http::HttpResponse resp;
        if (!req) {
            resp = http::json_error_response(
                req.error().first, "Bad Request", "INVALID_HTTP_REQUEST", req.error().second);
        } else {
            resp = router_.handle(*req);
        }
        const auto wire = http::serialize_http_response(resp);
        (void)http::send_all(client_fd, wire);
        ::close(client_fd);
    }
}

void WorkbenchServer::request_stop() {
    stop_requested_.store(true);
}

}  // namespace rrsw::server

