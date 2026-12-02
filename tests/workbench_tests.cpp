#include "rrsw/http.hpp"
#include "rrsw/server.hpp"
#include "rrsw/upstream.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#ifndef RRSW_WEB_DIR
#define RRSW_WEB_DIR "./web"
#endif

namespace {

void require(bool cond, std::string_view msg) {
    if (!cond) {
        std::cerr << "TEST FAILURE: " << msg << "\n";
        std::exit(1);
    }
}

class MockUpstreamClient final : public rrsw::upstream::UpstreamClient {
public:
    struct Call {
        rrsw::http::ParsedUrl target;
        std::string method;
        std::string path;
        std::string content_type;
        std::string body;
    };

    std::vector<Call> calls;
    rrsw::http::HttpResponse next_response{
        200,
        "OK",
        {{"Content-Type", "application/json; charset=utf-8"}},
        "{\"ok\":true,\"mock\":true}\n",
    };

    rrsw::http::HttpResponse forward(
        const rrsw::http::ParsedUrl& target,
        std::string_view method,
        std::string_view upstream_path,
        std::string_view content_type,
        std::string_view body) override {
        calls.push_back(Call{
            target,
            std::string(method),
            std::string(upstream_path),
            std::string(content_type),
            std::string(body),
        });
        return next_response;
    }
};

std::string tcp_http_roundtrip(std::uint16_t port, std::string_view raw_request) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    require(fd >= 0, "client socket creation failed");

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    require(::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) == 1, "inet_pton failed");
    require(::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0, "connect failed");
    require(rrsw::http::send_all(fd, raw_request), "send_all failed");

    std::string out;
    char buf[4096];
    while (true) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        out.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fd);
    return out;
}

void test_url_and_loopback() {
    auto u1 = rrsw::http::parse_http_url("http://127.0.0.1:8080");
    require(u1.has_value(), "parse valid http://127.0.0.1:8080");
    require(u1->host == "127.0.0.1" && u1->port == 8080, "parsed host and port");

    auto u2 = rrsw::http::parse_http_url("http://localhost");
    require(u2.has_value() && u2->port == 80, "default port 80");
    require(rrsw::http::is_loopback_host(u2->host), "localhost is loopback");

    require(!rrsw::http::is_loopback_host("192.168.1.10"), "non-loopback rejected");
    require(!rrsw::http::parse_http_url("https://127.0.0.1:8080").has_value(), "https rejected");
    require(!rrsw::http::parse_http_url("http://127.0.0.1:70000").has_value(), "port out of range rejected");
    require(!rrsw::http::parse_http_url("http://127.0.0.1:8080/v0.1").has_value(), "base path rejected");
}

void test_static_path_resolution() {
    const std::filesystem::path web_dir(RRSW_WEB_DIR);
    auto root = rrsw::http::resolve_static_path(web_dir, "/");
    require(root.has_value() && root->filename() == "index.html", "/ resolves to index.html");

    auto css = rrsw::http::resolve_static_path(web_dir, "/style.css?v=1");
    require(css.has_value() && css->filename() == "style.css", "/style.css resolves");

    auto trav1 = rrsw::http::resolve_static_path(web_dir, "/../CMakeLists.txt");
    require(!trav1.has_value() && trav1.error() == 403, ".. traversal returns 403");

    auto trav2 = rrsw::http::resolve_static_path(web_dir, "/%2e%2e/CMakeLists.txt");
    require(!trav2.has_value() && trav2.error() == 403, "percent-encoded traversal returns 403");

    auto missing = rrsw::http::resolve_static_path(web_dir, "/does-not-exist.js");
    require(!missing.has_value() && missing.error() == 404, "missing asset returns 404");
}

void test_router_read_first_and_upstream_controls() {
    auto mock = std::make_shared<MockUpstreamClient>();
    rrsw::server::ServerConfig cfg{
        .web_dir = std::filesystem::path(RRSW_WEB_DIR),
        .upstream = rrsw::http::parse_http_url("http://127.0.0.1:8080").value(),
        .allow_mutations = false,
        .allow_remote_upstream = false,
        .version = "0.1.0",
    };

    rrsw::server::WorkbenchRouter router(cfg, mock);

    // /workbench/info
    auto info_resp = router.handle(rrsw::http::HttpRequest{"GET", "/workbench/info", {}, ""});
    require(info_resp.status == 200, "GET /workbench/info returns 200");
    require(info_resp.body.find("\"mode\":\"read-first\"") != std::string::npos, "info reports read-first");

    // Static asset
    auto index_resp = router.handle(rrsw::http::HttpRequest{"GET", "/", {}, ""});
    require(index_resp.status == 200, "GET / returns 200");
    require(index_resp.body.find("RRS-Workbench") != std::string::npos, "index.html served");

    // GET /api/* allowed and prefix stripped
    auto spaces_resp = router.handle(rrsw::http::HttpRequest{"GET", "/api/v0.1/spaces?x=1", {}, ""});
    require(spaces_resp.status == 200, "GET /api/v0.1/spaces proxied");
    require(mock->calls.size() == 1 && mock->calls[0].path == "/v0.1/spaces?x=1", "prefix /api stripped");

    // POST /api/v0.1/bundles/import allowed even in read-first mode
    mock->next_response = {
        409,
        "Conflict",
        {{"Content-Type", "application/json; charset=utf-8"}},
        "{\"ok\":false,\"error\":{\"code\":\"MIGRATION_REQUIRED\"}}\n",
    };
    auto import_resp = router.handle(rrsw::http::HttpRequest{
        "POST",
        "/api/v0.1/bundles/import",
        {{"content-type", "application/json"}},
        "{\"bundle\":{}}"});
    require(import_resp.status == 409, "upstream 409 status preserved on bundles/import");
    require(mock->calls.size() == 2, "bundles/import forwarded in read-first mode");

    // Other POST mutations blocked in read-first mode
    auto blocked_post = router.handle(rrsw::http::HttpRequest{
        "POST",
        "/api/v0.1/spaces",
        {{"content-type", "application/json"}},
        "{\"space_id\":\"x\"}"});
    require(blocked_post.status == 405, "POST /api/v0.1/spaces blocked with 405 in read-first");
    require(mock->calls.size() == 2, "blocked mutation did not hit upstream");

    // Upstream update rejects remote host by default
    auto bad_up = router.handle(rrsw::http::HttpRequest{
        "POST",
        "/workbench/upstream",
        {{"content-type", "application/json"}},
        "{\"upstream\":\"http://10.0.0.5:8080\"}"});
    require(bad_up.status == 403, "remote upstream rejected");

    // Upstream update accepts loopback host
    auto good_up = router.handle(rrsw::http::HttpRequest{
        "POST",
        "/workbench/upstream",
        {{"content-type", "application/json"}},
        "{\"upstream\":\"http://localhost:18080\"}"});
    require(good_up.status == 200, "loopback upstream accepted");
    require(router.current_upstream().port == 18080, "upstream port updated");

    // allow_mutations = true permits POST /api/v0.1/spaces
    cfg.allow_mutations = true;
    rrsw::server::WorkbenchRouter rw_router(cfg, mock);
    mock->next_response = {201, "Created", {{"Content-Type", "application/json"}}, "{\"ok\":true}\n"};
    auto allowed_post = rw_router.handle(rrsw::http::HttpRequest{
        "POST",
        "/api/v0.1/spaces",
        {{"content-type", "application/json"}},
        "{}"});
    require(allowed_post.status == 201, "POST /api/v0.1/spaces allowed when allow_mutations=true");
}

void test_tcp_loopback_end_to_end() {
    // 1) Spin up tiny fake upstream HTTP server on ephemeral port 0
    const int up_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    require(up_fd >= 0, "upstream mock socket failed");
    const int opt = 1;
    ::setsockopt(up_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(0);
    require(::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) == 1, "inet_pton upstream");
    require(::bind(up_fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0, "bind upstream");
    require(::listen(up_fd, 4) == 0, "listen upstream");

    sockaddr_in bound{};
    socklen_t len = sizeof(bound);
    require(::getsockname(up_fd, reinterpret_cast<sockaddr*>(&bound), &len) == 0, "getsockname upstream");
    const std::uint16_t up_port = ntohs(bound.sin_port);

    std::thread up_thread([up_fd]() {
        const int cfd = ::accept(up_fd, nullptr, nullptr);
        if (cfd >= 0) {
            auto req = rrsw::http::read_http_request(cfd);
            rrsw::http::HttpResponse resp;
            if (req && req->target == "/v0.1/spaces") {
                resp.status = 200;
                resp.reason = "OK";
                resp.body = "{\"contract\":\"rrsk/0.1\",\"ok\":true,\"op\":\"list_spaces\",\"result\":{\"spaces\":[]}}\n";
            } else {
                resp.status = 404;
                resp.reason = "Not Found";
                resp.body = "{\"ok\":false}\n";
            }
            (void)rrsw::http::send_all(cfd, rrsw::http::serialize_http_response(resp));
            ::close(cfd);
        }
        ::close(up_fd);
    });

    // 2) Start real WorkbenchServer using TcpUpstreamClient on ephemeral port 0
    rrsw::server::ServerConfig cfg{
        .web_dir = std::filesystem::path(RRSW_WEB_DIR),
        .upstream = rrsw::http::parse_http_url(std::format("http://127.0.0.1:{}", up_port)).value(),
        .allow_mutations = false,
        .allow_remote_upstream = false,
        .version = "0.1.0",
    };
    rrsw::server::WorkbenchServer server(cfg, std::make_shared<rrsw::upstream::TcpUpstreamClient>());
    const auto wb_port = server.start("127.0.0.1", 0);
    require(wb_port.has_value() && *wb_port > 0, "WorkbenchServer bound ephemeral port");

    std::thread srv_thread([&server]() { server.serve_loop(); });

    const auto raw_resp = tcp_http_roundtrip(
        *wb_port, "GET /api/v0.1/spaces HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    const auto parsed = rrsw::http::parse_http_response(raw_resp);
    require(parsed.has_value(), "parsed WorkbenchServer response");
    require(parsed->status == 200, "end-to-end GET /api/v0.1/spaces returned 200");
    require(parsed->body.find("\"list_spaces\"") != std::string::npos, "upstream payload preserved");

    server.request_stop();
    srv_thread.join();
    up_thread.join();

    // 3) Once upstream is closed, WorkbenchRouter with TcpUpstreamClient returns 502
    rrsw::server::WorkbenchRouter dead_router(cfg, std::make_shared<rrsw::upstream::TcpUpstreamClient>());
    auto dead_resp = dead_router.handle(rrsw::http::HttpRequest{"GET", "/api/health", {}, ""});
    require(dead_resp.status == 502, "unavailable upstream returns 502 Bad Gateway");
}

}  // namespace

int main() {
    test_url_and_loopback();
    test_static_path_resolution();
    test_router_read_first_and_upstream_controls();
    test_tcp_loopback_end_to_end();
    std::cout << "All rrsw_tests passed.\n";
    return 0;
}

