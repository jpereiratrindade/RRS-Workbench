#pragma once

#include "rrsw/http.hpp"
#include "rrsw/identity.hpp"
#include "rrsw/ingest.hpp"
#include "rrsw/research.hpp"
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
    bool allow_import{false};
    bool allow_ingest{false};
    bool allow_mutations{false};
    bool allow_remote_upstream{false};
    std::size_t max_body_bytes{http::kDefaultMaxHttpBodyBytes};
    std::filesystem::path ingest_dir;
    std::filesystem::path rrsk_bin;
    std::string version{"0.1.0"};
    identity::OsIdentity os_identity{identity::detect_os_identity()};
    identity::IdentityMode identity_mode{identity::IdentityMode::OsEnforced};
    std::string session_token;
    std::filesystem::path session_file;
};

/// Routes static assets, /workbench/* controls, and read-only/read+import/read+ingest/read-write /api/* proxy calls.
class WorkbenchRouter {
public:
    WorkbenchRouter(ServerConfig config, std::shared_ptr<upstream::UpstreamClient> upstream_client);

    [[nodiscard]] http::HttpResponse handle(const http::HttpRequest& req);
    [[nodiscard]] http::ParsedUrl current_upstream() const;
    [[nodiscard]] std::size_t max_body_bytes() const noexcept { return config_.max_body_bytes; }

private:
    [[nodiscard]] identity::ActorContext actor_context() const;
    [[nodiscard]] bool is_session_authenticated(const http::HttpRequest& req) const noexcept;
    [[nodiscard]] http::HttpResponse build_info_response(const http::ParsedUrl& upstream) const;
    [[nodiscard]] http::HttpResponse handle_session_route(
        const http::HttpRequest& req, std::string_view path) const;
    [[nodiscard]] http::HttpResponse handle_audit_route(const http::HttpRequest& req) const;
    [[nodiscard]] http::HttpResponse handle_upstream_update(const http::HttpRequest& req);
    [[nodiscard]] http::HttpResponse handle_ingest_route(
        const http::HttpRequest& req, std::string_view path);
    [[nodiscard]] http::HttpResponse handle_research_route(
        const http::HttpRequest& req, std::string_view path);
    [[nodiscard]] http::HttpResponse handle_api_proxy(const http::HttpRequest& req);
    [[nodiscard]] http::HttpResponse handle_static(const http::HttpRequest& req) const;
    void record_audit_event(
        std::string_view action,
        std::string_view method,
        std::string_view path,
        int status,
        std::string_view detail = "") const;

    ServerConfig config_;
    std::shared_ptr<upstream::UpstreamClient> upstream_client_;
    ingest::ProposalStore proposal_store_;
    research::ResearchStore research_store_;
    mutable std::mutex mu_;
    mutable std::mutex audit_mu_;
};

/// Minimal multi-connection POSIX TCP server for the RRS-Workbench local adapter.
class WorkbenchServer {
public:
    static constexpr int kMaxConcurrentConnections = 32;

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
    void handle_client(int client_fd);

    WorkbenchRouter router_;
    int listen_fd_{-1};
    std::uint16_t bound_port_{0};
    std::atomic<bool> stop_requested_{false};
    std::atomic<int> active_connections_{0};
};

}  // namespace rrsw::server

