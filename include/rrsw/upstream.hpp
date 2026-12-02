#pragma once

#include "rrsw/http.hpp"

#include <string_view>

namespace rrsw::upstream {

/// Abstract HTTP client forwarding workbench /api/* requests to an RRS-K instance.
class UpstreamClient {
public:
    virtual ~UpstreamClient() = default;

    [[nodiscard]] virtual http::HttpResponse forward(
        const http::ParsedUrl& target,
        std::string_view method,
        std::string_view upstream_path,
        std::string_view content_type,
        std::string_view body) = 0;
};

/// POSIX TCP HTTP/1.1 client preserving upstream status codes, headers, and JSON payloads.
class TcpUpstreamClient final : public UpstreamClient {
public:
    [[nodiscard]] http::HttpResponse forward(
        const http::ParsedUrl& target,
        std::string_view method,
        std::string_view upstream_path,
        std::string_view content_type,
        std::string_view body) override;
};

}  // namespace rrsw::upstream

