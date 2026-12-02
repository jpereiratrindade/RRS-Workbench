#include "rrsw/upstream.hpp"

#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <format>
#include <string>

namespace rrsw::upstream {
namespace {

struct ScopedFd {
    int fd{-1};
    ~ScopedFd() {
        if (fd >= 0) {
            ::close(fd);
        }
    }
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
    explicit ScopedFd(int f) : fd(f) {}
};

[[nodiscard]] std::expected<int, std::string> connect_tcp(
    const http::ParsedUrl& target) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    const std::string host = (target.host == "localhost") ? "127.0.0.1" : target.host;
    const std::string port_str = std::to_string(target.port);

    addrinfo* res = nullptr;
    const int rc = ::getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res);
    if (rc != 0) {
        return std::unexpected(std::format("Could not resolve {}: {}", target.host, ::gai_strerror(rc)));
    }

    int last_err = 0;
    int connected_fd = -1;
    for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
        const int fd = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) {
            last_err = errno;
            continue;
        }

        timeval rcv_tv{};
        rcv_tv.tv_sec = 120;
        rcv_tv.tv_usec = 0;
        timeval snd_tv{};
        snd_tv.tv_sec = 30;
        snd_tv.tv_usec = 0;
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rcv_tv, sizeof(rcv_tv));
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd_tv, sizeof(snd_tv));

        if (::connect(fd, p->ai_addr, p->ai_addrlen) == 0) {
            connected_fd = fd;
            break;
        }
        last_err = errno;
        ::close(fd);
    }
    ::freeaddrinfo(res);

    if (connected_fd < 0) {
        return std::unexpected(std::format(
            "Failed to connect to RRS-K at {}: {}", target.to_string(), std::strerror(last_err)));
    }
    return connected_fd;
}

}  // namespace

http::HttpResponse TcpUpstreamClient::forward(
    const http::ParsedUrl& target,
    std::string_view method,
    std::string_view upstream_path,
    std::string_view content_type,
    std::string_view body) {
    auto conn = connect_tcp(target);
    if (!conn) {
        return http::json_error_response(502, "Bad Gateway", "UPSTREAM_UNAVAILABLE", conn.error());
    }
    ScopedFd sock(*conn);

    std::string req = std::format(
        "{} {} HTTP/1.1\r\nHost: {}:{}\r\nConnection: close\r\n",
        method,
        upstream_path,
        target.host,
        target.port);
    if (!body.empty() || method == "POST" || method == "PUT" || method == "PATCH") {
        const auto ct = content_type.empty() ? std::string_view{"application/json"} : content_type;
        req += std::format("Content-Type: {}\r\nContent-Length: {}\r\n", ct, body.size());
    }
    req += "\r\n";
    req += body;

    if (!http::send_all(sock.fd, req)) {
        return http::json_error_response(
            502, "Bad Gateway", "UPSTREAM_UNAVAILABLE", "Failed to send HTTP request to RRS-K");
    }

    std::string raw;
    raw.reserve(8192);
    std::array<char, 8192> buf{};
    while (true) {
        const ssize_t n = ::recv(sock.fd, buf.data(), buf.size(), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return http::json_error_response(
                502,
                "Bad Gateway",
                "UPSTREAM_UNAVAILABLE",
                std::format("Socket error reading response from RRS-K: {}", std::strerror(errno)));
        }
        if (n == 0) {
            break;
        }
        raw.append(buf.data(), static_cast<std::size_t>(n));
        if (raw.size() > max_body_bytes_ + 64u * 1024u) {
            return http::json_error_response(
                502, "Bad Gateway", "UPSTREAM_RESPONSE_TOO_LARGE", "RRS-K response exceeded size limit");
        }
    }

    auto parsed = http::parse_http_response(raw, max_body_bytes_);
    if (!parsed) {
        return http::json_error_response(
            502, "Bad Gateway", "UPSTREAM_INVALID_RESPONSE", parsed.error());
    }
    return *parsed;
}

}  // namespace rrsw::upstream

