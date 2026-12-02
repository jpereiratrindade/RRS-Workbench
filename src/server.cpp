#include "rrsw/server.hpp"
#include "rrsw/json.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <thread>
#include <utility>

namespace rrsw::server {
namespace {

[[nodiscard]] std::string_view trim_ws(std::string_view v) {
    while (!v.empty() && (v.front() == ' ' || v.front() == '\t' || v.front() == '\r' || v.front() == '\n')) {
        v.remove_prefix(1);
    }
    while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r' || v.back() == '\n')) {
        v.remove_suffix(1);
    }
    return v;
}

[[nodiscard]] std::optional<std::size_t> find_json_field_value_pos(
    std::string_view json_text, std::string_view field_name) {
    const std::string needle = std::format("\"{}\"", field_name);
    std::size_t search_from = 0;
    while (search_from < json_text.size()) {
        const auto key_pos = json_text.find(needle, search_from);
        if (key_pos == std::string_view::npos) {
            return std::nullopt;
        }
        std::size_t pos = key_pos + needle.size();
        while (pos < json_text.size() &&
               (json_text[pos] == ' ' || json_text[pos] == '\t' ||
                json_text[pos] == '\r' || json_text[pos] == '\n')) {
            ++pos;
        }
        if (pos < json_text.size() && json_text[pos] == ':') {
            ++pos;
            while (pos < json_text.size() &&
                   (json_text[pos] == ' ' || json_text[pos] == '\t' ||
                    json_text[pos] == '\r' || json_text[pos] == '\n')) {
                ++pos;
            }
            return pos;
        }
        search_from = key_pos + needle.size();
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<std::string> extract_json_string_field(
    std::string_view json_text, std::string_view field_name) {
    const auto start = find_json_field_value_pos(json_text, field_name);
    if (!start.has_value() || *start >= json_text.size() || json_text[*start] != '"') {
        return std::nullopt;
    }
    std::size_t pos = *start + 1;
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

[[nodiscard]] std::optional<bool> extract_json_bool_field(
    std::string_view json_text, std::string_view field_name) {
    const auto start = find_json_field_value_pos(json_text, field_name);
    if (!start.has_value()) {
        return std::nullopt;
    }
    const auto rest = json_text.substr(*start);
    auto is_delim = [](char c) {
        return c == ',' || c == '}' || c == ']' || c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    if (rest.starts_with("true") && (rest.size() == 4 || is_delim(rest[4]))) {
        return true;
    }
    if (rest.starts_with("false") && (rest.size() == 5 || is_delim(rest[5]))) {
        return false;
    }
    return std::nullopt;
}

[[nodiscard]] bool is_json_content_type(std::string_view content_type) {
    const auto semi = content_type.find(';');
    const auto media = http::to_lower_ascii(trim_ws(
        semi == std::string_view::npos ? content_type : content_type.substr(0, semi)));
    return media == "application/json";
}

[[nodiscard]] bool is_mutating_method(std::string_view method) {
    return method == "POST" || method == "PUT" || method == "PATCH" || method == "DELETE";
}

[[nodiscard]] std::optional<std::pair<std::string, std::uint16_t>> parse_authority(
    std::string_view authority, std::uint16_t default_port) {
    authority = trim_ws(authority);
    if (authority.empty()) {
        return std::nullopt;
    }
    const auto colon = authority.rfind(':');
    if (colon != std::string_view::npos) {
        const auto host_part = authority.substr(0, colon);
        const auto port_part = authority.substr(colon + 1);
        if (host_part.empty() || port_part.empty()) {
            return std::nullopt;
        }
        unsigned long port_val = 0;
        const auto [ptr, ec] =
            std::from_chars(port_part.data(), port_part.data() + port_part.size(), port_val);
        if (ec != std::errc{} || ptr != port_part.data() + port_part.size() ||
            port_val == 0 || port_val > 65535) {
            return std::nullopt;
        }
        return std::pair{http::to_lower_ascii(host_part), static_cast<std::uint16_t>(port_val)};
    }
    return std::pair{http::to_lower_ascii(authority), default_port};
}

[[nodiscard]] bool is_same_origin(std::string_view origin_hdr, std::string_view host_hdr) {
    const auto origin = trim_ws(origin_hdr);
    if (origin == "null" || origin.empty()) {
        return false;
    }

    std::uint16_t default_port = 80;
    std::string_view origin_auth;
    const auto lower_origin = http::to_lower_ascii(origin);
    if (lower_origin.starts_with("http://")) {
        origin_auth = origin.substr(7);
        default_port = 80;
    } else if (lower_origin.starts_with("https://")) {
        origin_auth = origin.substr(8);
        default_port = 443;
    } else {
        return false;
    }

    if (origin_auth.find('/') != std::string_view::npos) {
        return false;
    }

    const auto orig = parse_authority(origin_auth, default_port);
    const auto host = parse_authority(host_hdr, default_port);
    if (!orig.has_value() || !host.has_value()) {
        return false;
    }
    if (orig->second != host->second) {
        return false;
    }
    if (orig->first == host->first) {
        return true;
    }
    return http::is_loopback_host(orig->first) && http::is_loopback_host(host->first);
}

[[nodiscard]] bool is_method_allowed(
    const ServerConfig& cfg, std::string_view method, std::string_view upstream_path) {
    if (method == "GET" || method == "HEAD") {
        return true;
    }
    if (method == "POST" && http::strip_query(upstream_path) == "/v0.1/bundles/import") {
        return cfg.allow_import || cfg.allow_mutations;
    }
    return cfg.allow_mutations;
}

void apply_security_headers(http::HttpResponse& resp) {
    resp.headers.insert_or_assign("X-Content-Type-Options", "nosniff");
    resp.headers.insert_or_assign("Referrer-Policy", "no-referrer");
}

struct ActiveConnectionGuard {
    std::atomic<int>& counter;
    int fd;
    ~ActiveConnectionGuard() {
        if (fd >= 0) {
            ::close(fd);
        }
        counter.fetch_sub(1, std::memory_order_relaxed);
    }
};

}  // namespace

WorkbenchRouter::WorkbenchRouter(
    ServerConfig config, std::shared_ptr<upstream::UpstreamClient> upstream_client)
    : config_(std::move(config)),
      upstream_client_(std::move(upstream_client)),
      proposal_store_(config_.ingest_dir.empty()
                          ? (std::filesystem::temp_directory_path() / "rrsw-ingest")
                          : config_.ingest_dir),
      research_store_(config_.ingest_dir.empty()
                          ? (std::filesystem::temp_directory_path() / "rrsw-ingest")
                          : config_.ingest_dir) {}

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
    apply_security_headers(resp);

    const bool effective_allow_import = config_.allow_import || config_.allow_mutations;
    const bool effective_allow_ingest = config_.allow_ingest || config_.allow_mutations;
    const bool ingest_ready = effective_allow_ingest && !config_.rrsk_bin.empty() &&
                              (::access(config_.rrsk_bin.c_str(), X_OK) == 0);

    std::string_view mode = "read-only";
    if (config_.allow_mutations) {
        mode = "read-write";
    } else if (config_.allow_import && config_.allow_ingest) {
        mode = "read+import+ingest";
    } else if (config_.allow_import) {
        mode = "read+import";
    } else if (config_.allow_ingest) {
        mode = "read+ingest";
    }

    resp.body = std::format(
        "{{\"ok\":true,\"version\":\"{}\",\"mode\":\"{}\",\"allow_import\":{},\"allow_ingest\":{},\"ingest_ready\":{},\"allow_mutations\":{},\"allow_remote_upstream\":{},\"max_body_bytes\":{},\"upstream_url\":\"{}\"}}\n",
        http::json_escape(config_.version),
        mode,
        effective_allow_import ? "true" : "false",
        effective_allow_ingest ? "true" : "false",
        ingest_ready ? "true" : "false",
        config_.allow_mutations ? "true" : "false",
        config_.allow_remote_upstream ? "true" : "false",
        config_.max_body_bytes,
        http::json_escape(upstream.to_string()));
    return resp;
}

http::HttpResponse WorkbenchRouter::handle_upstream_update(const http::HttpRequest& req) {
    const auto ct_it = req.headers.find("content-type");
    if (ct_it == req.headers.end() || !is_json_content_type(ct_it->second)) {
        return http::json_error_response(
            415, "Unsupported Media Type", "UNSUPPORTED_MEDIA_TYPE", "Content-Type must be application/json");
    }

    const auto trimmed_body = trim_ws(req.body);
    if (trimmed_body.empty() || trimmed_body.front() != '{' || trimmed_body.back() != '}') {
        return http::json_error_response(
            400, "Bad Request", "INVALID_JSON", "Body must be a JSON object");
    }

    const auto upstream_str = extract_json_string_field(trimmed_body, "upstream");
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

    // Probe candidate upstream before committing the switch.
    const auto probe = upstream_client_->forward(*parsed, "GET", "/health", "", "");
    if (probe.status != 200) {
        return http::json_error_response(
            502,
            "Bad Gateway",
            "UPSTREAM_UNREACHABLE",
            std::format("Candidate upstream {} did not return HTTP 200 on GET /health (status {})",
                        parsed->to_string(),
                        probe.status));
    }

    const auto contract = extract_json_string_field(probe.body, "contract");
    const auto ok_flag = extract_json_bool_field(probe.body, "ok");
    if (!contract.has_value() || *contract != "rrsk/0.1" || !ok_flag.has_value() || !*ok_flag) {
        return http::json_error_response(
            422,
            "Unprocessable Entity",
            "INCOMPATIBLE_UPSTREAM",
            "Candidate upstream does not expose a healthy rrsk/0.1 contract at /health");
    }

    {
        std::lock_guard lock(mu_);
        config_.upstream = *parsed;
    }
    return build_info_response(*parsed);
}

http::HttpResponse WorkbenchRouter::handle_ingest_route(
    const http::HttpRequest& req, std::string_view path) {
    constexpr std::string_view kPrefix = "/workbench/ingest/proposals";
    if (path == kPrefix) {
        if (req.method == "GET") {
            return proposal_store_.list_proposals();
        }
        if (req.method == "POST") {
            const auto ct_it = req.headers.find("content-type");
            if (ct_it == req.headers.end() || !is_json_content_type(ct_it->second)) {
                return http::json_error_response(
                    415, "Unsupported Media Type", "UNSUPPORTED_MEDIA_TYPE", "Content-Type must be application/json");
            }
            const auto parsed = json::parse(req.body);
            if (!parsed) {
                return http::json_error_response(
                    400, "Bad Request", "INVALID_JSON", std::format("Invalid JSON body: {}", parsed.error()));
            }
            if (parsed->is_array()) {
                return proposal_store_.stage_proposal("proposal.json", req.body);
            }
            const auto raw_json = parsed->get_string("raw_json");
            if (!raw_json.has_value()) {
                return http::json_error_response(
                    400, "Bad Request", "INVALID_PARAMETER", "Body must contain string field 'raw_json'");
            }
            const auto filename = parsed->get_string("filename").value_or("proposal.json");
            return proposal_store_.stage_proposal(filename, *raw_json);
        }
        return http::json_error_response(
            405, "Method Not Allowed", "METHOD_NOT_ALLOWED", "Use GET or POST for /workbench/ingest/proposals");
    }

    if (!path.starts_with("/workbench/ingest/proposals/")) {
        return http::json_error_response(404, "Not Found", "NOT_FOUND", "Ingest endpoint not found");
    }

    const auto tail = path.substr(std::string_view{"/workbench/ingest/proposals/"}.size());
    const auto slash = tail.find('/');
    if (slash == std::string_view::npos) {
        if (req.method != "GET") {
            return http::json_error_response(
                405, "Method Not Allowed", "METHOD_NOT_ALLOWED", "Use GET for /workbench/ingest/proposals/{id}");
        }
        return proposal_store_.get_proposal(tail);
    }

    const auto proposal_id = tail.substr(0, slash);
    const auto action = tail.substr(slash + 1);
    if (action == "incorporate") {
        if (req.method != "POST") {
            return http::json_error_response(
                405, "Method Not Allowed", "METHOD_NOT_ALLOWED", "Use POST for incorporate");
        }
        if (!config_.allow_ingest && !config_.allow_mutations) {
            return http::json_error_response(
                405,
                "Method Not Allowed",
                "INGEST_DISABLED",
                "Proposal incorporation is disabled (restart rrsw with --allow-ingest or --allow-mutations)");
        }
        const auto ct_it = req.headers.find("content-type");
        if (ct_it == req.headers.end() || !is_json_content_type(ct_it->second)) {
            return http::json_error_response(
                415, "Unsupported Media Type", "UNSUPPORTED_MEDIA_TYPE", "Content-Type must be application/json");
        }
        const auto parsed = json::parse(req.body);
        if (!parsed || !parsed->is_object()) {
            return http::json_error_response(
                400, "Bad Request", "INVALID_JSON", "Body must be a JSON object");
        }
        const auto authorized_by = parsed->get_string("authorized_by").value_or("");
        const auto note = parsed->get_string("authorization_note").value_or("");
        const bool confirm = parsed->get_bool("confirm").value_or(false);
        return proposal_store_.incorporate_proposal(
            proposal_id,
            authorized_by,
            note,
            confirm,
            config_.rrsk_bin,
            *upstream_client_,
            current_upstream());
    }

    return http::json_error_response(404, "Not Found", "NOT_FOUND", "Ingest endpoint not found");
}

http::HttpResponse WorkbenchRouter::handle_research_route(
    const http::HttpRequest& req, std::string_view path) {
    auto require_json_ct = [&]() -> std::optional<http::HttpResponse> {
        const auto ct_it = req.headers.find("content-type");
        if (ct_it == req.headers.end() || !is_json_content_type(ct_it->second)) {
            return http::json_error_response(
                415, "Unsupported Media Type", "UNSUPPORTED_MEDIA_TYPE", "Content-Type must be application/json");
        }
        return std::nullopt;
    };
    auto require_ingest_enabled = [&]() -> std::optional<http::HttpResponse> {
        if (!config_.allow_ingest && !config_.allow_mutations) {
            return http::json_error_response(
                405,
                "Method Not Allowed",
                "INGEST_DISABLED",
                "Kernel constitution is disabled (restart rrsw with --allow-ingest or --allow-mutations)");
        }
        return std::nullopt;
    };

    if (path == "/workbench/transcripts") {
        if (req.method == "GET") {
            return research_store_.list_transcripts(*upstream_client_, current_upstream());
        }
        if (req.method == "POST") {
            if (auto err = require_ingest_enabled()) return *err;
            if (auto err = require_json_ct()) return *err;
            return research_store_.register_transcript(
                req.body, config_.rrsk_bin, *upstream_client_, current_upstream());
        }
        return http::json_error_response(405, "Method Not Allowed", "METHOD_NOT_ALLOWED", "Use GET or POST");
    }

    if (path.starts_with("/workbench/transcripts/")) {
        if (req.method != "GET") {
            return http::json_error_response(405, "Method Not Allowed", "METHOD_NOT_ALLOWED", "Use GET");
        }
        const auto record_id = path.substr(std::string_view{"/workbench/transcripts/"}.size());
        return research_store_.get_transcript(record_id, *upstream_client_, current_upstream());
    }

    if (path == "/workbench/requests") {
        if (req.method == "GET") {
            return research_store_.list_requests();
        }
        if (req.method == "POST") {
            if (auto err = require_json_ct()) return *err;
            return research_store_.create_request(req.body, *upstream_client_, current_upstream());
        }
        return http::json_error_response(405, "Method Not Allowed", "METHOD_NOT_ALLOWED", "Use GET or POST");
    }

    if (path.starts_with("/workbench/requests/")) {
        const auto tail = path.substr(std::string_view{"/workbench/requests/"}.size());
        const auto slash1 = tail.find('/');
        if (slash1 == std::string_view::npos) {
            if (req.method != "GET") {
                return http::json_error_response(405, "Method Not Allowed", "METHOD_NOT_ALLOWED", "Use GET");
            }
            return research_store_.get_request(tail);
        }
        const auto request_id = tail.substr(0, slash1);
        const auto rest = tail.substr(slash1 + 1);
        if (rest == "export") {
            if (req.method != "GET") {
                return http::json_error_response(405, "Method Not Allowed", "METHOD_NOT_ALLOWED", "Use GET");
            }
            return research_store_.export_request_zip(request_id);
        }
        if (rest == "cancel") {
            if (req.method != "POST") {
                return http::json_error_response(405, "Method Not Allowed", "METHOD_NOT_ALLOWED", "Use POST");
            }
            std::string reason;
            if (!req.body.empty()) {
                if (const auto pj = json::parse(req.body); pj && pj->is_object()) {
                    reason = std::string(pj->get_string("reason").value_or(""));
                }
            }
            return research_store_.cancel_request(request_id, reason);
        }
        if (rest == "responses") {
            if (req.method != "POST") {
                return http::json_error_response(405, "Method Not Allowed", "METHOD_NOT_ALLOWED", "Use POST");
            }
            if (auto err = require_json_ct()) return *err;
            return research_store_.receive_response(
                request_id, req.body, *upstream_client_, current_upstream());
        }
        if (rest.starts_with("responses/")) {
            const auto rtail = rest.substr(std::string_view{"responses/"}.size());
            const auto slash2 = rtail.find('/');
            if (slash2 != std::string_view::npos) {
                const auto response_id = rtail.substr(0, slash2);
                const auto action = rtail.substr(slash2 + 1);
                if (action == "reject") {
                    if (req.method != "POST") {
                        return http::json_error_response(405, "Method Not Allowed", "METHOD_NOT_ALLOWED", "Use POST");
                    }
                    std::string reason;
                    if (!req.body.empty()) {
                        if (const auto pj = json::parse(req.body); pj && pj->is_object()) {
                            reason = std::string(pj->get_string("reason").value_or(""));
                        }
                    }
                    return research_store_.reject_response(request_id, response_id, reason);
                }
                if (action == "incorporate") {
                    if (req.method != "POST") {
                        return http::json_error_response(405, "Method Not Allowed", "METHOD_NOT_ALLOWED", "Use POST");
                    }
                    if (auto err = require_ingest_enabled()) return *err;
                    if (auto err = require_json_ct()) return *err;
                    const auto parsed = json::parse(req.body);
                    if (!parsed || !parsed->is_object()) {
                        return http::json_error_response(400, "Bad Request", "INVALID_JSON", "Body must be JSON object");
                    }
                    return research_store_.incorporate_response(
                        request_id,
                        response_id,
                        parsed->get_string("authorized_by").value_or(""),
                        parsed->get_string("authorization_note").value_or(""),
                        parsed->get_bool("confirm").value_or(false),
                        config_.rrsk_bin,
                        *upstream_client_,
                        current_upstream());
                }
            }
        }
    }

    if (path.starts_with("/workbench/investigate/")) {
        if (req.method != "GET") {
            return http::json_error_response(405, "Method Not Allowed", "METHOD_NOT_ALLOWED", "Use GET");
        }
        const auto space_id = path.substr(std::string_view{"/workbench/investigate/"}.size());
        return research_store_.investigate_space(space_id, *upstream_client_, current_upstream());
    }

    return http::json_error_response(404, "Not Found", "NOT_FOUND", "Research endpoint not found");
}

http::HttpResponse WorkbenchRouter::handle_api_proxy(const http::HttpRequest& req) {
    std::string upstream_path = req.target.substr(4);  // strip "/api"
    if (upstream_path.empty() || upstream_path.front() == '?') {
        upstream_path.insert(upstream_path.begin(), '/');
    }

    if (!is_method_allowed(config_, req.method, upstream_path)) {
        const auto clean_path = http::strip_query(upstream_path);
        const std::string msg =
            (req.method == "POST" && clean_path == "/v0.1/bundles/import")
                ? "Workbench is running in read-only mode; POST /v0.1/bundles/import is disabled (restart with --allow-import or --allow-mutations)"
                : std::format(
                      "Workbench is running in {} mode; {} {} is blocked (restart with --allow-mutations to enable)",
                      config_.allow_import ? "read+import" : "read-only",
                      req.method,
                      clean_path);
        return http::json_error_response(405, "Method Not Allowed", "READ_ONLY_MODE", msg);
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
    apply_security_headers(resp);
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
    apply_security_headers(resp);
    resp.headers.emplace(
        "Content-Security-Policy",
        "default-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; connect-src 'self'");
    if (req.method == "GET") {
        resp.body.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
    }
    return resp;
}

http::HttpResponse WorkbenchRouter::handle(const http::HttpRequest& req) {
    const auto path = http::strip_query(req.target);

    if (is_mutating_method(req.method)) {
        if (const auto sfs = req.headers.find("sec-fetch-site"); sfs != req.headers.end()) {
            const auto v = http::to_lower_ascii(trim_ws(sfs->second));
            if (v != "same-origin" && v != "none") {
                return http::json_error_response(
                    403, "Forbidden", "CROSS_ORIGIN_FORBIDDEN", "Cross-site mutating request rejected");
            }
        }
        if (const auto origin_it = req.headers.find("origin"); origin_it != req.headers.end()) {
            const auto host_it = req.headers.find("host");
            if (host_it == req.headers.end() || !is_same_origin(origin_it->second, host_it->second)) {
                return http::json_error_response(
                    403, "Forbidden", "CROSS_ORIGIN_FORBIDDEN", "Cross-origin mutating request rejected");
            }
        }
        if ((path == "/api" || path.starts_with("/api/")) && !req.body.empty() &&
            (req.method == "POST" || req.method == "PUT" || req.method == "PATCH")) {
            const auto ct_it = req.headers.find("content-type");
            if (ct_it == req.headers.end() || !is_json_content_type(ct_it->second)) {
                return http::json_error_response(
                    415, "Unsupported Media Type", "UNSUPPORTED_MEDIA_TYPE", "Content-Type must be application/json");
            }
        }
    }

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

    if (path == "/workbench/ingest/proposals" || path.starts_with("/workbench/ingest/proposals/")) {
        return handle_ingest_route(req, path);
    }

    if (path == "/workbench/transcripts" || path.starts_with("/workbench/transcripts/") ||
        path == "/workbench/requests" || path.starts_with("/workbench/requests/") ||
        path.starts_with("/workbench/investigate/")) {
        return handle_research_route(req, path);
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
    request_stop();
    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    while (active_connections_.load(std::memory_order_relaxed) > 0 &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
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

void WorkbenchServer::handle_client(int client_fd) {
    ActiveConnectionGuard guard{active_connections_, client_fd};

    timeval rcv_tv{};
    rcv_tv.tv_sec = 30;
    rcv_tv.tv_usec = 0;
    timeval snd_tv{};
    snd_tv.tv_sec = 30;
    snd_tv.tv_usec = 0;
    ::setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &rcv_tv, sizeof(rcv_tv));
    ::setsockopt(client_fd, SOL_SOCKET, SO_SNDTIMEO, &snd_tv, sizeof(snd_tv));

    auto req = http::read_http_request(client_fd, router_.max_body_bytes());
    http::HttpResponse resp;
    if (!req) {
        const int err_status = req.error().first;
        const std::string reason = (err_status == 413)
                                       ? "Payload Too Large"
                                       : (err_status == 431 ? "Request Header Fields Too Large" : "Bad Request");
        const std::string_view code = (err_status == 413)
                                          ? "PAYLOAD_TOO_LARGE"
                                          : (err_status == 431 ? "HEADERS_TOO_LARGE" : "INVALID_HTTP_REQUEST");
        resp = http::json_error_response(err_status, reason, code, req.error().second);
    } else {
        resp = router_.handle(*req);
    }
    const auto wire = http::serialize_http_response(resp);
    (void)http::send_all(client_fd, wire);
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

        if (active_connections_.load(std::memory_order_relaxed) >= kMaxConcurrentConnections) {
            const auto busy = http::json_error_response(
                503, "Service Unavailable", "SERVER_BUSY", "Too many concurrent connections");
            (void)http::send_all(client_fd, http::serialize_http_response(busy));
            ::close(client_fd);
            continue;
        }

        active_connections_.fetch_add(1, std::memory_order_relaxed);
        std::thread(&WorkbenchServer::handle_client, this, client_fd).detach();
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    while (active_connections_.load(std::memory_order_relaxed) > 0 &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

void WorkbenchServer::request_stop() {
    stop_requested_.store(true);
}

}  // namespace rrsw::server
