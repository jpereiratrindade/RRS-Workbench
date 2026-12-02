#include "rrsw/http.hpp"
#include "rrsw/server.hpp"
#include "rrsw/upstream.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <format>
#include <iostream>
#include <map>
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
    rrsw::http::HttpResponse health_response{
        200,
        "OK",
        {{"Content-Type", "application/json; charset=utf-8"}},
        "{\"contract\":\"rrsk/0.1\",\"ok\":true,\"status\":\"healthy\"}\n",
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
        if (method == "GET" && upstream_path == "/health") {
            return health_response;
        }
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

void test_router_modes_upstream_probe_and_security() {
    auto mock = std::make_shared<MockUpstreamClient>();
    rrsw::server::ServerConfig cfg{
        .web_dir = std::filesystem::path(RRSW_WEB_DIR),
        .upstream = rrsw::http::parse_http_url("http://127.0.0.1:8080").value(),
        .allow_import = false,
        .allow_mutations = false,
        .allow_remote_upstream = false,
        .version = "0.1.0",
    };

    rrsw::server::WorkbenchRouter router(cfg, mock);

    // /workbench/info reports strict read-only by default
    auto info_resp = router.handle(rrsw::http::HttpRequest{"GET", "/workbench/info", {}, ""});
    require(info_resp.status == 200, "GET /workbench/info returns 200");
    require(info_resp.body.find("\"mode\":\"read-only\"") != std::string::npos, "info reports read-only");
    require(info_resp.body.find("\"allow_import\":false") != std::string::npos, "info reports allow_import=false");

    // Static asset includes CSP and nosniff
    auto index_resp = router.handle(rrsw::http::HttpRequest{"GET", "/", {}, ""});
    require(index_resp.status == 200, "GET / returns 200");
    require(index_resp.body.find("RRS-Workbench") != std::string::npos, "index.html served");
    require(index_resp.headers.contains("Content-Security-Policy"), "CSP header present");
    require(index_resp.headers.contains("X-Content-Type-Options"), "nosniff header present");

    // GET /api/* allowed and prefix stripped
    auto spaces_resp = router.handle(rrsw::http::HttpRequest{"GET", "/api/v0.1/spaces?x=1", {}, ""});
    require(spaces_resp.status == 200, "GET /api/v0.1/spaces proxied");
    require(mock->calls.size() == 1 && mock->calls[0].path == "/v0.1/spaces?x=1", "prefix /api stripped");

    // POST /api/v0.1/bundles/import is blocked in strict read-only mode
    auto blocked_import = router.handle(rrsw::http::HttpRequest{
        "POST",
        "/api/v0.1/bundles/import",
        {{"content-type", "application/json"}},
        "{\"bundle\":{}}"});
    require(blocked_import.status == 405, "bundles/import blocked with 405 in read-only mode");
    require(mock->calls.size() == 1, "blocked import did not hit upstream");

    // allow_import=true permits bundles/import while still blocking other mutations
    cfg.allow_import = true;
    rrsw::server::WorkbenchRouter import_router(cfg, mock);
    auto import_info = import_router.handle(rrsw::http::HttpRequest{"GET", "/workbench/info", {}, ""});
    require(import_info.body.find("\"mode\":\"read+import\"") != std::string::npos, "info reports read+import");
    require(import_info.body.find("\"allow_import\":true") != std::string::npos, "info reports allow_import=true");

    mock->next_response = {
        409,
        "Conflict",
        {{"Content-Type", "application/json; charset=utf-8"}},
        "{\"ok\":false,\"error\":{\"code\":\"MIGRATION_REQUIRED\"}}\n",
    };
    auto import_resp = import_router.handle(rrsw::http::HttpRequest{
        "POST",
        "/api/v0.1/bundles/import",
        {{"content-type", "application/json"}},
        "{\"bundle\":{}}"});
    require(import_resp.status == 409, "upstream 409 status preserved on bundles/import");
    require(mock->calls.size() == 2, "bundles/import forwarded in read+import mode");

    auto blocked_post = import_router.handle(rrsw::http::HttpRequest{
        "POST",
        "/api/v0.1/spaces",
        {{"content-type", "application/json"}},
        "{\"space_id\":\"x\"}"});
    require(blocked_post.status == 405, "POST /api/v0.1/spaces blocked with 405 in read+import");

    // CSRF / Origin / Content-Type protections on mutating routes
    auto cross_site = router.handle(rrsw::http::HttpRequest{
        "POST",
        "/workbench/upstream",
        {{"sec-fetch-site", "cross-site"}, {"content-type", "application/json"}},
        "{\"upstream\":\"http://127.0.0.1:8099\"}"});
    require(cross_site.status == 403, "Sec-Fetch-Site: cross-site rejected with 403");

    auto bad_origin = router.handle(rrsw::http::HttpRequest{
        "POST",
        "/workbench/upstream",
        {{"host", "127.0.0.1:8090"}, {"origin", "http://evil.example:8090"}, {"content-type", "application/json"}},
        "{\"upstream\":\"http://127.0.0.1:8099\"}"});
    require(bad_origin.status == 403, "mismatched Origin rejected with 403");

    auto wrong_ct = router.handle(rrsw::http::HttpRequest{
        "POST",
        "/workbench/upstream",
        {{"content-type", "text/plain"}},
        "{\"upstream\":\"http://127.0.0.1:8099\"}"});
    require(wrong_ct.status == 415, "non-JSON Content-Type rejected with 415");

    // Upstream update rejects remote host by default
    auto bad_up = router.handle(rrsw::http::HttpRequest{
        "POST",
        "/workbench/upstream",
        {{"content-type", "application/json"}},
        "{\"upstream\":\"http://10.0.0.5:8080\"}"});
    require(bad_up.status == 403, "remote upstream rejected");

    // Upstream probe failure (502) preserves previous upstream
    mock->health_response = {502, "Bad Gateway", {{"Content-Type", "application/json"}}, "{\"ok\":false}\n"};
    auto unreachable_up = router.handle(rrsw::http::HttpRequest{
        "POST",
        "/workbench/upstream",
        {{"content-type", "application/json"}},
        "{\"upstream\":\"http://localhost:18081\"}"});
    require(unreachable_up.status == 502, "unreachable upstream rejected with 502");
    require(router.current_upstream().port == 8080, "previous upstream preserved after 502 probe");

    // Upstream probe incompatible contract (422) preserves previous upstream
    mock->health_response = {200, "OK", {{"Content-Type", "application/json"}}, "{\"ok\":true,\"service\":\"other\"}\n"};
    auto incompatible_up = router.handle(rrsw::http::HttpRequest{
        "POST",
        "/workbench/upstream",
        {{"content-type", "application/json"}},
        "{\"upstream\":\"http://localhost:18082\"}"});
    require(incompatible_up.status == 422, "incompatible upstream rejected with 422");
    require(router.current_upstream().port == 8080, "previous upstream preserved after 422 probe");

    // Valid upstream probe succeeds and allows loopback Origin equivalence
    mock->health_response = {
        200,
        "OK",
        {{"Content-Type", "application/json"}},
        "{\"contract\":\"rrsk/0.1\",\"ok\":true,\"status\":\"healthy\"}\n",
    };
    auto good_up = router.handle(rrsw::http::HttpRequest{
        "POST",
        "/workbench/upstream",
        {{"host", "127.0.0.1:8090"},
         {"origin", "http://localhost:8090"},
         {"content-type", "application/json"}},
        "{\"upstream\":\"http://localhost:18080\"}"});
    require(good_up.status == 200, "loopback upstream with valid contract accepted");
    require(router.current_upstream().port == 18080, "upstream port updated");

    // allow_mutations = true requires JSON content-type and permits POST /api/v0.1/spaces
    cfg.allow_mutations = true;
    rrsw::server::WorkbenchRouter rw_router(cfg, mock);
    auto non_json_mut = rw_router.handle(rrsw::http::HttpRequest{
        "POST",
        "/api/v0.1/spaces",
        {{"content-type", "text/plain"}},
        "{}"});
    require(non_json_mut.status == 415, "non-JSON mutation rejected with 415");

    mock->next_response = {201, "Created", {{"Content-Type", "application/json"}}, "{\"ok\":true}\n"};
    auto allowed_post = rw_router.handle(rrsw::http::HttpRequest{
        "POST",
        "/api/v0.1/spaces",
        {{"content-type", "application/json"}},
        "{}"});
    require(allowed_post.status == 201, "POST /api/v0.1/spaces allowed when allow_mutations=true");
}

void test_tcp_loopback_concurrency_and_body_limit() {
    // 1) Spin up tiny fake upstream HTTP server handling 2 sequential/concurrent connections
    const int up_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    require(up_fd >= 0, "upstream mock socket failed");
    const int opt = 1;
    ::setsockopt(up_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(0);
    require(::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) == 1, "inet_pton upstream");
    require(::bind(up_fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0, "bind upstream");
    require(::listen(up_fd, 8) == 0, "listen upstream");

    sockaddr_in bound{};
    socklen_t len = sizeof(bound);
    require(::getsockname(up_fd, reinterpret_cast<sockaddr*>(&bound), &len) == 0, "getsockname upstream");
    const std::uint16_t up_port = ntohs(bound.sin_port);

    std::thread up_thread([up_fd]() {
        for (int i = 0; i < 2; ++i) {
            const int cfd = ::accept(up_fd, nullptr, nullptr);
            if (cfd < 0) break;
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

    // 2) Start real WorkbenchServer with max_body_bytes = 256
    rrsw::server::ServerConfig cfg{
        .web_dir = std::filesystem::path(RRSW_WEB_DIR),
        .upstream = rrsw::http::parse_http_url(std::format("http://127.0.0.1:{}", up_port)).value(),
        .allow_import = true,
        .allow_mutations = false,
        .allow_remote_upstream = false,
        .max_body_bytes = 256,
        .version = "0.1.0",
    };
    rrsw::server::WorkbenchServer server(cfg, std::make_shared<rrsw::upstream::TcpUpstreamClient>(256));
    const auto wb_port = server.start("127.0.0.1", 0);
    require(wb_port.has_value() && *wb_port > 0, "WorkbenchServer bound ephemeral port");

    std::thread srv_thread([&server]() { server.serve_loop(); });

    // Oversized body hits configured max_body_bytes (413)
    const std::string big_body(512, 'a');
    const auto big_req = std::format(
        "POST /workbench/upstream HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
        big_body.size(),
        big_body);
    const auto big_resp = rrsw::http::parse_http_response(tcp_http_roundtrip(*wb_port, big_req));
    require(big_resp.has_value() && big_resp->status == 413, "oversized body returns 413");

    // 2 concurrent GET /api/v0.1/spaces requests
    std::string r1;
    std::string r2;
    std::thread c1([&]() {
        r1 = tcp_http_roundtrip(
            *wb_port, "GET /api/v0.1/spaces HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    });
    std::thread c2([&]() {
        r2 = tcp_http_roundtrip(
            *wb_port, "GET /api/v0.1/spaces HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    });
    c1.join();
    c2.join();

    const auto p1 = rrsw::http::parse_http_response(r1);
    const auto p2 = rrsw::http::parse_http_response(r2);
    require(p1.has_value() && p1->status == 200 && p1->body.find("\"list_spaces\"") != std::string::npos,
            "concurrent request 1 succeeded");
    require(p2.has_value() && p2->status == 200 && p2->body.find("\"list_spaces\"") != std::string::npos,
            "concurrent request 2 succeeded");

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
    test_router_modes_upstream_probe_and_security();
    test_tcp_loopback_concurrency_and_body_limit();
    std::cout << "All rrsw_tests passed.\n";
    return 0;
}
