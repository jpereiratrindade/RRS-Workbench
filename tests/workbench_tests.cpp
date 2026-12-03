#include "rrsw/http.hpp"
#include "rrsw/identity.hpp"
#include "rrsw/ingest.hpp"
#include "rrsw/json.hpp"
#include "rrsw/process.hpp"
#include "rrsw/research.hpp"
#include "rrsw/server.hpp"
#include "rrsw/sha256.hpp"
#include "rrsw/upstream.hpp"
#include "rrsw/zip.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#ifndef RRSW_WEB_DIR
#define RRSW_WEB_DIR "./web"
#endif

#ifndef RRSW_FIXTURES_DIR
#define RRSW_FIXTURES_DIR "./tests/fixtures"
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
        .allow_ingest = false,
        .allow_mutations = false,
        .allow_remote_upstream = false,
        .max_body_bytes = rrsw::http::kDefaultMaxHttpBodyBytes,
        .ingest_dir = {},
        .rrsk_bin = {},
        .version = "0.1.0",
        .os_identity = rrsw::identity::detect_os_identity(),
        .identity_mode = rrsw::identity::IdentityMode::OsEnforced,
        .session_token = {},
        .session_file = {},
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
        .allow_ingest = false,
        .allow_mutations = false,
        .allow_remote_upstream = false,
        .max_body_bytes = 256,
        .ingest_dir = {},
        .rrsk_bin = {},
        .version = "0.1.0",
        .os_identity = rrsw::identity::detect_os_identity(),
        .identity_mode = rrsw::identity::IdentityMode::OsEnforced,
        .session_token = {},
        .session_file = {},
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

void test_sha256_json_and_ingest_analysis() {
    const std::filesystem::path fixtures_dir(RRSW_FIXTURES_DIR);
    std::ifstream txt_ifs(fixtures_dir / "rrsw-fonte-experimental-001.txt", std::ios::binary);
    require(bool(txt_ifs), "open rrsw-fonte-experimental-001.txt");
    const std::string fonte_bytes((std::istreambuf_iterator<char>(txt_ifs)), std::istreambuf_iterator<char>());
    require(
        rrsw::crypto::sha256_hex(fonte_bytes) ==
            "ad9717dc2041d6e89b272973d946bd606356adb50870065b5cd632b0431b2b2d",
        "sha256_hex matches experimental source text");

    auto parsed_utf8 = rrsw::json::parse("{\"msg\":\"ação \\u00e7 \\ud83d\\ude00\",\"n\":42}");
    require(parsed_utf8.has_value(), "json parser handles escapes and surrogate pairs");
    require(parsed_utf8->get_int("n") == 42, "json int parsed");

    std::ifstream json_ifs(fixtures_dir / "rrsw-ingest-experimental-001.json", std::ios::binary);
    require(bool(json_ifs), "open rrsw-ingest-experimental-001.json");
    const std::string proposal_raw((std::istreambuf_iterator<char>(json_ifs)), std::istreambuf_iterator<char>());

    const auto analysis = rrsw::ingest::analyze_proposal(proposal_raw);
    require(analysis.get_bool("conforming") == true, "experimental proposal is conforming");
    require(analysis.get_int("operation_count") == 12, "experimental proposal has 12 ops");
    require(analysis.get_string("root_space_id") == "rrsw_experimento_ingestao_001", "root_space_id extracted");
    require(analysis.get_int("pending_authorization_count") == 12, "all 12 ops pending authorization");

    const auto* mats = analysis.find("materialities")->as_array();
    require(mats != nullptr && mats->size() == 1, "1 materiality in experimental proposal");
    require((*mats)[0].get_bool("digest_verified") == true, "materiality SHA-256 verified");

    const auto* idents = analysis.find("identities")->as_array();
    require(idents != nullptr && idents->size() == 3, "3 identities in experimental proposal");
    for (const auto& id : *idents) {
        const auto* prov = id.find("provenance");
        require(prov && prov->get_bool("quote_verified") == true, "identity quote UTF-8 byte range verified");
    }

    // Invalid proposal shapes & ordering checks
    const auto bad_json = rrsw::ingest::analyze_proposal("{not-array");
    require(bad_json.get_bool("conforming") == false, "malformed JSON rejected");

    const auto out_of_order = rrsw::ingest::analyze_proposal(R"([
      {"contract":"rrsk/0.1","op":"create_space","params":{"space_id":"s1","provenance":{"method":"m","elaborated_by":"a","timestamp":"2026-12-02"}}},
      {"contract":"rrsk/0.1","op":"constitute_identity","params":{"space_id":"s1","id":"i1","provenance":{"materiality_ids":["missing_mat"],"method":"m","elaborated_by":"a","timestamp":"2026-12-02"}}}
    ])");
    require(out_of_order.get_bool("conforming") == false, "out-of-order materiality rejected");

    const auto disjoint = rrsw::ingest::analyze_proposal(R"([
      {"contract":"rrsk/0.1","op":"create_space","params":{"space_id":"s1","provenance":{"method":"m","elaborated_by":"a","timestamp":"2026-12-02"}}},
      {"contract":"rrsk/0.1","op":"create_space","params":{"space_id":"s2","provenance":{"method":"m","elaborated_by":"a","timestamp":"2026-12-02"}}}
    ])");
    require(disjoint.get_bool("conforming") == false, "disjoint multi-space batch rejected");

    // Router staging & read-only block on incorporate
    const auto tmp_ingest = std::filesystem::temp_directory_path() / "rrsw-unit-ingest";
    std::filesystem::remove_all(tmp_ingest);
    auto mock = std::make_shared<MockUpstreamClient>();
    rrsw::server::ServerConfig cfg{
        .web_dir = std::filesystem::path(RRSW_WEB_DIR),
        .upstream = rrsw::http::parse_http_url("http://127.0.0.1:8080").value(),
        .allow_import = false,
        .allow_ingest = false,
        .allow_mutations = false,
        .allow_remote_upstream = false,
        .max_body_bytes = rrsw::http::kDefaultMaxHttpBodyBytes,
        .ingest_dir = tmp_ingest,
        .rrsk_bin = {},
        .version = "0.1.0",
        .os_identity = rrsw::identity::detect_os_identity(),
        .identity_mode = rrsw::identity::IdentityMode::OsDefault,
        .session_token = {},
        .session_file = {},
    };
    rrsw::server::WorkbenchRouter router(cfg, mock);

    rrsw::json::Object stage_body;
    stage_body.emplace("filename", "rrsw-ingest-experimental-001.json");
    stage_body.emplace("raw_json", proposal_raw);
    const auto staged = router.handle(rrsw::http::HttpRequest{
        "POST",
        "/workbench/ingest/proposals",
        {{"content-type", "application/json"}},
        rrsw::json::dump(rrsw::json::Value{std::move(stage_body)}, false)});
    require(staged.status == 201, "POST /workbench/ingest/proposals returns 201");

    const auto staged_json = rrsw::json::parse(staged.body);
    require(staged_json.has_value(), "staged response is valid JSON");
    const auto prop_id = std::string(staged_json->find("proposal")->get_string("proposal_id").value_or(""));
    require(!prop_id.empty(), "staged proposal_id returned");

    const auto blocked_inc = router.handle(rrsw::http::HttpRequest{
        "POST",
        std::format("/workbench/ingest/proposals/{}/incorporate", prop_id),
        {{"content-type", "application/json"}},
        "{\"authorized_by\":\"tester\",\"confirm\":true}"});
    require(blocked_inc.status == 405, "incorporate blocked with 405 when allow_ingest=false");

    std::filesystem::remove_all(tmp_ingest);
}

std::string read_fixture(const std::filesystem::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    require(bool(ifs), std::format("open fixture {}", p.string()));
    return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

std::string replace_all_str(std::string s, std::string_view from, std::string_view to) {
    std::size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

bool has_issue_code(const rrsw::json::Value& val_report, std::string_view key, std::string_view code) {
    const auto* arr = val_report.find(key) ? val_report.find(key)->as_array() : nullptr;
    if (!arr) return false;
    for (const auto& item : *arr) {
        if (item.get_string("code") == code) return true;
    }
    return false;
}

void test_process_zip_utf8_and_analysis_validation() {
    // 1) run_process concurrent >128 KiB stdout + stderr without pipe deadlock
    const auto big_proc = rrsw::process::run_process(
        "/bin/sh",
        {"-c", "python3 -c 'import sys; sys.stdout.write(\"O\"*150000); sys.stderr.write(\"E\"*150000)'"},
        10000);
    require(big_proc.has_value(), "big_proc ran");
    require(!big_proc->timed_out && big_proc->exit_code == 0, "big_proc exited 0 without deadlock");
    require(big_proc->stdout_text.size() == 150000 && big_proc->stderr_text.size() == 150000,
            "big_proc captured full concurrent 150 KiB stdout & stderr");

    // 2) run_process effective timeout
    const auto t_proc = rrsw::process::run_process("/bin/sleep", {"30"}, 250);
    require(t_proc.has_value() && t_proc->timed_out, "run_process enforces deadline timeout");

    // 3) Deterministic ZIP & path traversal rejection
    const std::vector<rrsw::zip::Entry> entries{
        {"b.txt", "hello"},
        {"a/manifest.json", "{\"k\":1}\n"},
    };
    const auto z1 = rrsw::zip::build_deterministic_zip(entries);
    const auto z2 = rrsw::zip::build_deterministic_zip(entries);
    require(z1.has_value() && z2.has_value() && *z1 == *z2, "deterministic zip reproducible");
    require(z1->size() > 30 && (*z1)[0] == 'P' && (*z1)[1] == 'K', "valid PKZIP magic");

    const auto z_bad1 = rrsw::zip::build_deterministic_zip({{"../evil.txt", "x"}});
    const auto z_bad2 = rrsw::zip::build_deterministic_zip({{"/abs.txt", "x"}});
    require(!z_bad1.has_value() && !z_bad2.has_value(), "zip rejects path traversal and absolute paths");

    // 4) UTF-8 validation
    require(rrsw::ingest::is_valid_utf8("\xEF\xBB\xBF" "ação\r\n"), "accepts UTF-8 with BOM and accents");
    require(!rrsw::ingest::is_valid_utf8("abc\xFF" "xyz"), "rejects invalid UTF-8 byte 0xFF");
    require(!rrsw::ingest::is_valid_utf8("abc\xC3"), "rejects truncated UTF-8 sequence");

    // 5) Synthetic rrsw-analysis/0.1 validation
    const std::filesystem::path syn_dir = std::filesystem::path(RRSW_FIXTURES_DIR) / "synthetic";
    const std::string text_a = read_fixture(syn_dir / "relato_sintetico_a.txt");
    const std::string text_b = read_fixture(syn_dir / "relato_sintetico_b.txt");
    const std::string sha_a = rrsw::crypto::sha256_hex(text_a);
    const std::string sha_b = rrsw::crypto::sha256_hex(text_b);
    const std::string rec_a = "rec_syn_a";
    const std::string rec_b = "rec_syn_b";

    auto make_req_meta = [&](std::string_view req_id, std::string_view mode, bool inc_a, bool inc_b) {
        rrsw::json::Array srcs;
        auto push_src = [&](const std::string& rid, const std::string& sha, const std::string& fname) {
            rrsw::json::Object s;
            s.emplace("record_id", rid);
            s.emplace("sha256", sha);
            s.emplace("filename", fname);
            srcs.push_back(rrsw::json::Value{std::move(s)});
        };
        if (inc_a) push_src(rec_a, sha_a, "relato_sintetico_a.txt");
        if (inc_b) push_src(rec_b, sha_b, "relato_sintetico_b.txt");

        rrsw::json::Object rm;
        rm.emplace("request_id", std::string(req_id));
        rm.emplace("mode", std::string(mode));
        rm.emplace("sources", rrsw::json::Value{std::move(srcs)});
        rm.emplace("manifest_sha256", std::string(64, 'a'));
        const std::string msha = rrsw::crypto::sha256_hex(std::string(req_id) + "|" + std::string(mode));
        rm["manifest_sha256"] = rrsw::json::Value{msha};
        return rrsw::json::Value{std::move(rm)};
    };

    auto sub_tokens = [&](std::string s, const rrsw::json::Value& rm) {
        s = replace_all_str(std::move(s), "{{REQ_ID}}", rm.get_string("request_id").value_or(""));
        s = replace_all_str(std::move(s), "{{MANIFEST_SHA}}", rm.get_string("manifest_sha256").value_or(""));
        s = replace_all_str(std::move(s), "{{RECORD_A}}", rec_a);
        s = replace_all_str(std::move(s), "{{SHA_A}}", sha_a);
        s = replace_all_str(std::move(s), "{{RECORD_B}}", rec_b);
        s = replace_all_str(std::move(s), "{{SHA_B}}", sha_b);
        return s;
    };

    const std::map<std::string, std::string> texts_all{{rec_a, text_a}, {rec_b, text_b}};

    // 5a) Individual A (valid, disambiguated 2nd occurrence)
    const auto rm_a = make_req_meta("req-syn-a", "individual", true, false);
    const std::string raw_a = sub_tokens(read_fixture(syn_dir / "analise_individual_a.json"), rm_a);
    const auto val_a = rrsw::research::validate_analysis_response(raw_a, rm_a, texts_all);
    require(val_a.get_bool("valid") == true, "synthetic analise_individual_a validates cleanly");

    // 5b) Individual B without Eureka/findings (valid with findings: [])
    const auto rm_b = make_req_meta("req-syn-b", "individual", false, true);
    const std::string raw_b = sub_tokens(read_fixture(syn_dir / "analise_individual_b_sem_eureka.json"), rm_b);
    const auto val_b = rrsw::research::validate_analysis_response(raw_b, rm_b, texts_all);
    require(val_b.get_bool("valid") == true, "synthetic analise_individual_b_sem_eureka validates cleanly");

    // 5c) Collective A+B (valid with cyclic domain relations)
    const auto rm_ab = make_req_meta("req-syn-ab", "collective", true, true);
    const std::string raw_ab = sub_tokens(read_fixture(syn_dir / "analise_coletiva_ab.json"), rm_ab);
    const auto val_ab = rrsw::research::validate_analysis_response(raw_ab, rm_ab, texts_all);
    require(val_ab.get_bool("valid") == true, "synthetic analise_coletiva_ab (with domain cycle) validates cleanly");

    // 5d) Negative cases
    require(has_issue_code(rrsw::research::validate_analysis_response("{bad", rm_a, texts_all), "errors", "INVALID_JSON"),
            "invalid json rejected");

    const std::string raw_foreign = replace_all_str(raw_a, rec_a, "foreign_rec");
    require(has_issue_code(rrsw::research::validate_analysis_response(raw_foreign, rm_a, texts_all),
                           "errors", "FOREIGN_SOURCE"),
            "foreign source rejected");

    const std::string raw_bad_hash = replace_all_str(raw_a, sha_a, std::string(64, '0'));
    require(has_issue_code(rrsw::research::validate_analysis_response(raw_bad_hash, rm_a, texts_all),
                           "errors", "SOURCE_HASH_MISMATCH"),
            "source hash mismatch rejected");

    const std::string raw_unresolved =
        replace_all_str(raw_a, "Em 2018 a pastagem estava degradada", "Em 2018 a pastagem NAO EXISTE NO TEXTO");
    require(has_issue_code(rrsw::research::validate_analysis_response(raw_unresolved, rm_a, texts_all),
                           "errors", "UNRESOLVED_QUOTE"),
            "tampered quote rejected as UNRESOLVED_QUOTE");

    // Ambiguous repeated quote without occurrence or context
    const std::string raw_ambig = replace_all_str(
        raw_a,
        "\"quote\": \"mudou o manejo\",\n          \"occurrence\": 2,\n          \"context_before\": \"2020 a gente \",\n          \"context_after\": \" também no talhão alto\"",
        "\"quote\": \"mudou o manejo\"");
    require(has_issue_code(rrsw::research::validate_analysis_response(raw_ambig, rm_a, texts_all),
                           "errors", "AMBIGUOUS_QUOTE_OFFSET"),
            "ambiguous repeated quote rejected");

    // Self-authorized
    const std::string raw_self_auth =
        replace_all_str(raw_a, "\"mode\": \"individual\",", "\"mode\": \"individual\", \"authorized_by\": \"LLM\",");
    require(has_issue_code(rrsw::research::validate_analysis_response(raw_self_auth, rm_a, texts_all),
                           "errors", "UNAUTHORIZED_SELF_APPROVAL"),
            "self authorized_by rejected");

    // Anti-loop limit exceeded
    rrsw::research::ValidationLimits tight_limits;
    tight_limits.max_assertions = 1;
    require(has_issue_code(rrsw::research::validate_analysis_response(raw_a, rm_a, texts_all, tight_limits),
                           "errors", "TOO_MANY_ASSERTIONS"),
            "anti-loop assertion cap enforced");

    // Duplicate ID, exact duplicate assertion, operational self-cycle, semantic repetition warning
    auto doc_ab = *rrsw::json::parse(raw_ab);
    auto* ab_obj = doc_ab.as_object_mut();
    auto* asserts_arr = (*ab_obj)["assertions"].as_array_mut();
    auto dup_a = (*asserts_arr)[0];
    (*dup_a.as_object_mut())["id"] = rrsw::json::Value{"ab_dup_id"};
    asserts_arr->push_back(dup_a);  // exact duplicate content with new id
    auto near_dup = (*asserts_arr)[0];
    (*near_dup.as_object_mut())["id"] = rrsw::json::Value{"ab_near_dup"};
    (*near_dup.as_object_mut())["content"] = rrsw::json::Value{
        "Divergência temporal entre A e B quanto ao início da transformação no Vale Verde: Joana situa em 2018 enquanto Marcos situa mudança em 2019 com rolo-faca."};
    asserts_arr->push_back(near_dup);
    auto* find_arr = (*ab_obj)["findings"].as_array_mut();
    (*(*find_arr)[0].as_object_mut())["assertion_ids"].as_array_mut()->push_back(
        rrsw::json::Value{"find_ab_convergencia_cobertura"});
    const auto val_loop =
        rrsw::research::validate_analysis_response(rrsw::json::dump(doc_ab, false), rm_ab, texts_all);
    require(has_issue_code(val_loop, "errors", "EXACT_DUPLICATE_ASSERTION"), "exact duplicate assertion rejected");
    require(has_issue_code(val_loop, "errors", "OPERATIONAL_CYCLE"), "operational cycle on finding rejected");
    require(has_issue_code(val_loop, "warnings", "SEMANTIC_REPETITION_WARNING"),
            "near-duplicate assertion emits semantic repetition warning");

    // Duplicate ID check
    auto doc_dup_id = *rrsw::json::parse(raw_a);
    auto* a_asserts = (*doc_dup_id.as_object_mut())["assertions"].as_array_mut();
    a_asserts->push_back((*a_asserts)[0]);
    require(has_issue_code(
                rrsw::research::validate_analysis_response(rrsw::json::dump(doc_dup_id, false), rm_a, texts_all),
                "errors", "DUPLICATE_ID"),
            "duplicate ID rejected");

    // 6) Ingest analyze_proposal with compose_spaces contract shape
    const std::string compose_prop = R"([
      {"contract":"rrsk/0.1","op":"create_space","params":{"space_id":"s1","provenance":{"method":"m","elaborated_by":"a","timestamp":"2026-12-02"}}},
      {"contract":"rrsk/0.1","op":"create_space","params":{"space_id":"s2","provenance":{"method":"m","elaborated_by":"a","timestamp":"2026-12-02"}}},
      {"contract":"rrsk/0.1","op":"compose_spaces","params":{"new_space_id":"s_comp","constituent_state_ids":["s1_st0","s2_st0"],"provenance":{"method":"m","elaborated_by":"a","timestamp":"2026-12-02"}}}
    ])";
    const auto comp_analysis = rrsw::ingest::analyze_proposal(compose_prop);
    require(comp_analysis.get_bool("conforming") == true, "compose_spaces proposal accepted cleanly");
}

void test_os_identity_and_session_token() {
    const auto id = rrsw::identity::detect_os_identity();
    require(!id.username.empty(), "os identity username populated");
    require(!id.hostname.empty(), "os identity hostname populated");
    require(id.account == std::format("{}@{}", id.username, id.hostname), "account formatted as user@host");
    require(!id.canonical_actor.empty(), "canonical_actor populated");
    require(id.source == "os_process_uid", "identity source is os_process_uid");
    require(id.matches_declared_actor(id.username), "matches username");
    require(id.matches_declared_actor(id.account), "matches user@host");
    require(id.matches_declared_actor(id.canonical_actor), "matches canonical_actor");
    require(!id.matches_declared_actor("outro_usuario_falso"), "rejects foreign actor");

    require(rrsw::identity::constant_time_equals("secret-abc", "secret-abc"), "constant_time_equals equal");
    require(!rrsw::identity::constant_time_equals("secret-abc", "secret-abd"), "constant_time_equals diff");
    require(!rrsw::identity::constant_time_equals("secret-abc", "secret-ab"), "constant_time_equals length");

    const auto tok1 = rrsw::identity::generate_session_token();
    const auto tok2 = rrsw::identity::generate_session_token();
    require(tok1.has_value() && tok1->size() == 64, "token1 is 64 hex chars");
    require(tok2.has_value() && tok2->size() == 64 && *tok1 != *tok2, "tokens are unique");

    const auto tmp_sess_dir = std::filesystem::temp_directory_path() / "rrsw-unit-session";
    std::filesystem::remove_all(tmp_sess_dir);
    const auto sess_path = tmp_sess_dir / "session.json";
    {
        auto guard = rrsw::identity::SessionFileGuard::create(sess_path, id, "127.0.0.1", 8090, *tok1);
        require(guard.has_value(), "SessionFileGuard created session file");
        struct stat st {};
        require(::stat(sess_path.c_str(), &st) == 0, "session file exists on disk");
        require((st.st_mode & 0777) == 0600, "session file has strict 0600 permissions");
    }
    require(!std::filesystem::exists(sess_path), "SessionFileGuard cleans up session file on destruction");
    std::filesystem::remove_all(tmp_sess_dir);
}

void test_session_auth_and_identity_enforcement() {
    const auto tmp_ingest = std::filesystem::temp_directory_path() / "rrsw-unit-auth-ingest";
    std::filesystem::remove_all(tmp_ingest);

    auto mock = std::make_shared<MockUpstreamClient>();
    const auto os_id = rrsw::identity::detect_os_identity();
    const std::string tok = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

    rrsw::server::ServerConfig cfg{
        .web_dir = std::filesystem::path(RRSW_WEB_DIR),
        .upstream = rrsw::http::parse_http_url("http://127.0.0.1:8080").value(),
        .allow_import = true,
        .allow_ingest = true,
        .allow_mutations = false,
        .allow_remote_upstream = false,
        .max_body_bytes = rrsw::http::kDefaultMaxHttpBodyBytes,
        .ingest_dir = tmp_ingest,
        .rrsk_bin = {},
        .version = "0.1.0",
        .os_identity = os_id,
        .identity_mode = rrsw::identity::IdentityMode::OsEnforced,
        .session_token = tok,
        .session_file = {},
    };
    rrsw::server::WorkbenchRouter router(cfg, mock);

    // 1) Unauthenticated requests to /workbench/info and /api/* return 401 SESSION_AUTH_REQUIRED
    auto unauth_info = router.handle(rrsw::http::HttpRequest{"GET", "/workbench/info", {}, ""});
    require(unauth_info.status == 401 && unauth_info.body.find("SESSION_AUTH_REQUIRED") != std::string::npos,
            "unauthenticated /workbench/info rejected with 401");
    auto unauth_api = router.handle(rrsw::http::HttpRequest{"GET", "/api/v0.1/spaces", {}, ""});
    require(unauth_api.status == 401, "unauthenticated /api/* rejected with 401");

    // 2) GET /workbench/session returns 200 with authenticated=false
    auto sess_get = router.handle(rrsw::http::HttpRequest{"GET", "/workbench/session", {}, ""});
    require(sess_get.status == 200, "GET /workbench/session returns 200");
    auto sess_json = rrsw::json::parse(sess_get.body);
    require(sess_json.has_value() && sess_json->get_bool("authenticated") == false &&
                sess_json->get_bool("session_required") == true,
            "session status reports unauthenticated and required");

    // 3) GET /?token=... bootstrap (bad -> 401, good -> 303 + Set-Cookie)
    auto bad_boot = router.handle(rrsw::http::HttpRequest{"GET", "/?token=wrong", {}, ""});
    require(bad_boot.status == 401, "bad bootstrap token returns 401");
    auto good_boot = router.handle(rrsw::http::HttpRequest{"GET", "/?token=" + tok, {}, ""});
    require(good_boot.status == 303, "valid bootstrap token returns 303");
    require(good_boot.headers.at("Location") == "/", "bootstrap redirects to /");
    const auto set_cookie = good_boot.headers.at("Set-Cookie");
    require(set_cookie.find("rrsw_session=" + tok) != std::string::npos &&
                set_cookie.find("HttpOnly") != std::string::npos &&
                set_cookie.find("SameSite=Strict") != std::string::npos,
            "bootstrap sets HttpOnly SameSite=Strict cookie");

    // 4) Cookie, Bearer, and X-RRSW-Token all authenticate /workbench/info
    auto cookie_info = router.handle(rrsw::http::HttpRequest{
        "GET", "/workbench/info", {{"cookie", "other=1; rrsw_session=" + tok}}, ""});
    require(cookie_info.status == 200, "cookie authenticates /workbench/info");
    auto info_parsed = rrsw::json::parse(cookie_info.body);
    require(info_parsed.has_value() &&
                info_parsed->get_string("identity_mode") == "os-enforced" &&
                info_parsed->get_bool("session_auth_required") == true &&
                info_parsed->find("os_identity")->get_string("account") == os_id.account,
            "info exposes os_identity and mode");

    auto bearer_info = router.handle(rrsw::http::HttpRequest{
        "GET", "/workbench/info", {{"authorization", "Bearer " + tok}}, ""});
    require(bearer_info.status == 200, "Bearer token authenticates /workbench/info");

    auto hdr_info = router.handle(rrsw::http::HttpRequest{
        "GET", "/workbench/info", {{"x-rrsw-token", tok}}, ""});
    require(hdr_info.status == 200, "X-RRSW-Token authenticates /workbench/info");

    // 5) POST /workbench/session + logout
    auto post_sess_ok = router.handle(rrsw::http::HttpRequest{
        "POST", "/workbench/session", {{"content-type", "application/json"}},
        std::format("{{\"token\":\"{}\"}}", tok)});
    require(post_sess_ok.status == 200 && post_sess_ok.headers.contains("Set-Cookie"),
            "POST /workbench/session sets cookie");
    auto post_logout = router.handle(rrsw::http::HttpRequest{
        "POST", "/workbench/session/logout", {}, ""});
    require(post_logout.status == 200 &&
                post_logout.headers.at("Set-Cookie").find("Max-Age=0") != std::string::npos,
            "logout clears cookie");

    // 6) In os-enforced mode, spoofed actor names are rejected with 403 IDENTITY_MISMATCH
    std::ifstream prop_ifs(std::filesystem::path(RRSW_FIXTURES_DIR) / "rrsw-ingest-experimental-001.json");
    std::string prop_raw((std::istreambuf_iterator<char>(prop_ifs)), std::istreambuf_iterator<char>());
    rrsw::json::Object st_body;
    st_body.emplace("filename", "p.json");
    st_body.emplace("raw_json", prop_raw);
    auto staged = router.handle(rrsw::http::HttpRequest{
        "POST", "/workbench/ingest/proposals",
        {{"content-type", "application/json"}, {"x-rrsw-token", tok}},
        rrsw::json::dump(rrsw::json::Value{std::move(st_body)}, false)});
    require(staged.status == 201, "authenticated staging returns 201");
    const auto pid = std::string(rrsw::json::parse(staged.body)->find("proposal")->get_string("proposal_id").value_or(""));

    auto spoof_inc = router.handle(rrsw::http::HttpRequest{
        "POST", std::format("/workbench/ingest/proposals/{}/incorporate", pid),
        {{"content-type", "application/json"}, {"x-rrsw-token", tok}},
        "{\"authorized_by\":\"Impostor\",\"confirm\":true}"});
    require(spoof_inc.status == 403 && spoof_inc.body.find("IDENTITY_MISMATCH") != std::string::npos,
            "spoofed authorized_by rejected with 403 IDENTITY_MISMATCH");

    // Empty authorized_by resolves to OS canonical_actor and proceeds past identity check (hits 503 missing rrsk_bin)
    auto os_inc = router.handle(rrsw::http::HttpRequest{
        "POST", std::format("/workbench/ingest/proposals/{}/incorporate", pid),
        {{"content-type", "application/json"}, {"x-rrsw-token", tok}},
        "{\"authorized_by\":\"\",\"confirm\":true}"});
    require(os_inc.status == 503, "empty authorized_by resolved to OS identity in os-enforced mode");

    // 7) Spoofed requested_by in create_request returns 403 IDENTITY_MISMATCH
    auto spoof_req = router.handle(rrsw::http::HttpRequest{
        "POST", "/workbench/requests",
        {{"content-type", "application/json"}, {"x-rrsw-token", tok}},
        "{\"mode\":\"individual\",\"objective\":\"Obj\",\"requested_by\":\"Outra Pessoa\",\"record_ids\":[\"tr-1\"]}"});
    require(spoof_req.status == 403 && spoof_req.body.find("IDENTITY_MISMATCH") != std::string::npos,
            "spoofed requested_by rejected with 403 IDENTITY_MISMATCH");

    // 8) Audit trail records authenticated mutations and is readable via GET /workbench/audit
    auto audit_resp = router.handle(rrsw::http::HttpRequest{
        "GET", "/workbench/audit", {{"x-rrsw-token", tok}}, ""});
    require(audit_resp.status == 200, "GET /workbench/audit returns 200");
    auto audit_json = rrsw::json::parse(audit_resp.body);
    require(audit_json.has_value() && audit_json->find("events")->as_array()->size() >= 4,
            "audit trail recorded mutating requests");
    const auto& latest_ev = audit_json->find("events")->as_array()->front();
    require(latest_ev.get_string("os_account") == os_id.account &&
                latest_ev.get_string("identity_mode") == "os-enforced",
            "audit event carries verified os_account and identity_mode");

    std::filesystem::remove_all(tmp_ingest);
}

}  // namespace

int main() {
    test_url_and_loopback();
    test_static_path_resolution();
    test_router_modes_upstream_probe_and_security();
    test_tcp_loopback_concurrency_and_body_limit();
    test_sha256_json_and_ingest_analysis();
    test_process_zip_utf8_and_analysis_validation();
    test_os_identity_and_session_token();
    test_session_auth_and_identity_enforcement();
    std::cout << "All rrsw_tests passed.\n";
    return 0;
}
