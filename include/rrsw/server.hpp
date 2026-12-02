#pragma once

#include "rrsw/http.hpp"
#include "rrsw/upstream.hpp"

#include <atomic>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>

namespace rrsw::server {

struct ServerConfig {
    std::filesystem::path web_dir;
    http::ParsedUrl upstream;
    bool allow_mutations{false};
    bool allow_remote_upstream{false};
    std::string version{"0.1.0"};
};

/// Routes static assets, /workbench/* controls, and read-first /api/* proxy calls.
class WorkbenchRouter {
public:
    WorkbenchRouter(ServerConfig config, std::shared_ptr<upstream::UpstreamClient> upstream_client);

    [[nodiscard]] http::HttpResponse handle(const http::HttpRequest& req);
    [[nodiscard]] http::ParsedUrl current_upstream() const;

private:
    [[nodiscard]] http::HttpResponse build_info_response(const http::ParsedUrl& upstream) const;
    [[nodiscard]] http::HttpResponse handle_upstream_update(const http::HttpRequest& req);
    [[nodiscard]] http::HttpResponse handle_api_proxy(const http::HttpRequest& req);
    [[nodiscard]] http::HttpResponse handle_static(const http::HttpRequest& req) const;

    ServerConfig config_;
    std::shared_ptr<upstream::UpstreamClient> upstream_client_;
    mutable std::mutex mu_;
};

/// Minimal single-threaded POSIX TCP server for the RRS-Workbench local adapter.
class WorkbenchServer {
public:
    WorkbenchServer(ServerConfig config, std::shared_ptr<upstream::UpstreamClient> upstream_client);
    ~WorkbenchServer();

    WorkbenchServer(const WorkbenchServer&) = delete;
    WorkbenchServer& operator=(const WorkbenchServer&) = delete;

    [[nodiscard]] std::expected<std::uint16_t, std::string> start(
        std::string_view host, std::uint16_t port);

    void serve_loop();
    void request_stop();

    [[nodiscard]] std::uint16_t port() const noexcept { return bound_port_; }

private:
    WorkbenchRouter router_;
    int listen_fd_{-1};
    std::uint16_t bound_port_{0};
    std::atomic<bool> stop_requested_{false};
};

}  // namespace rrsw::server

