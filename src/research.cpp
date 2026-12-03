#include "rrsw/research.hpp"
#include "rrsw/ingest.hpp"
#include "rrsw/process.hpp"
#include "rrsw/sha256.hpp"
#include "rrsw/zip.hpp"

#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace rrsw::research {
namespace {

constexpr std::size_t kMaxTranscriptBytes = 4u * 1024u * 1024u;

[[nodiscard]] std::string_view trim_ws(std::string_view v) {
    while (!v.empty() && (v.front() == ' ' || v.front() == '\t' || v.front() == '\r' || v.front() == '\n')) {
        v.remove_prefix(1);
    }
    while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r' || v.back() == '\n')) {
        v.remove_suffix(1);
    }
    return v;
}

[[nodiscard]] bool is_safe_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 64) return false;
    for (const unsigned char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) return false;
    }
    return true;
}

[[nodiscard]] std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

[[nodiscard]] std::string current_utc_iso8601() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_utc{};
    ::gmtime_r(&t, &tm_utc);
    return std::format(
        "{:04d}-{:02d}-{:02d}T{:02d}:{:02d}:{:02d}Z",
        tm_utc.tm_year + 1900,
        tm_utc.tm_mon + 1,
        tm_utc.tm_mday,
        tm_utc.tm_hour,
        tm_utc.tm_min,
        tm_utc.tm_sec);
}

[[nodiscard]] std::string current_utc_compact() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_utc{};
    ::gmtime_r(&t, &tm_utc);
    return std::format(
        "{:04d}{:02d}{:02d}T{:02d}{:02d}{:02d}Z",
        tm_utc.tm_year + 1900,
        tm_utc.tm_mon + 1,
        tm_utc.tm_mday,
        tm_utc.tm_hour,
        tm_utc.tm_min,
        tm_utc.tm_sec);
}

[[nodiscard]] std::expected<std::string, std::string> read_file_bytes(const std::filesystem::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) return std::unexpected(std::format("Cannot open '{}'", p.string()));
    return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

[[nodiscard]] std::expected<void, std::string> write_file_bytes(
    const std::filesystem::path& p, std::string_view data) {
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    if (!ofs) return std::unexpected(std::format("Cannot write '{}'", p.string()));
    ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
    ofs.flush();
    if (!ofs) return std::unexpected(std::format("Failed writing '{}'", p.string()));
    return {};
}

[[nodiscard]] http::HttpResponse json_response(
    const json::Value& body, int status = 200, std::string reason = "OK") {
    http::HttpResponse resp;
    resp.status = status;
    resp.reason = std::move(reason);
    resp.headers.emplace("Content-Type", "application/json; charset=utf-8");
    resp.headers.emplace("Cache-Control", "no-store");
    resp.headers.emplace("Connection", "close");
    resp.headers.emplace("X-Content-Type-Options", "nosniff");
    resp.headers.emplace("Referrer-Policy", "no-referrer");
    resp.body = json::dump(body, false) + "\n";
    return resp;
}

struct ScopedTempDir {
    std::filesystem::path path;
    bool keep{false};
    ScopedTempDir() = default;
    explicit ScopedTempDir(std::filesystem::path p) : path(std::move(p)) {}
    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;
    ScopedTempDir(ScopedTempDir&& other) noexcept : path(std::exchange(other.path, {})), keep(other.keep) {}
    ~ScopedTempDir() {
        if (!path.empty() && !keep) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
};

[[nodiscard]] bool keep_failed_staging_enabled() noexcept {
    const char* env = std::getenv("RRSW_KEEP_FAILED_STAGING");
    if (!env) return false;
    const std::string_view sv(env);
    return sv == "1" || sv == "true" || sv == "TRUE" || sv == "yes";
}

[[nodiscard]] std::uint64_t safe_file_size(const std::filesystem::path& p) noexcept {
    std::error_code ec;
    const auto sz = std::filesystem::file_size(p, ec);
    return ec ? 0u : static_cast<std::uint64_t>(sz);
}

[[nodiscard]] std::string utf8_snippet(std::string_view s, std::size_t max_bytes = 2048) {
    s = trim_ws(s);
    if (s.size() <= max_bytes) return std::string(s);
    std::size_t i = 0;
    while (i < s.size()) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        std::size_t cp_len = 1;
        if ((b & 0x80u) == 0u) cp_len = 1;
        else if ((b & 0xE0u) == 0xC0u) cp_len = 2;
        else if ((b & 0xF0u) == 0xE0u) cp_len = 3;
        else if ((b & 0xF8u) == 0xF0u) cp_len = 4;
        if (i + cp_len > max_bytes || i + cp_len > s.size()) break;
        i += cp_len;
    }
    return std::format("{}…", s.substr(0, i));
}

[[nodiscard]] std::expected<ScopedTempDir, std::string> make_temp_dir() {
    std::string tmpl = (std::filesystem::temp_directory_path() / "rrsw-res-XXXXXX").string();
    char* created = ::mkdtemp(tmpl.data());
    if (created == nullptr) return std::unexpected("Failed to create temp directory");
    return ScopedTempDir{std::filesystem::path(created)};
}

[[nodiscard]] std::string join_csv(const std::vector<std::string>& items) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out += ",";
        out += items[i];
    }
    return out;
}

[[nodiscard]] std::string_view obj_str(const json::Object& obj, const std::string& key, std::string_view fallback = "") {
    const auto it = obj.find(key);
    if (it == obj.end()) return fallback;
    return it->second.as_string().value_or(fallback);
}

[[nodiscard]] std::string short_label(std::string_view s, std::size_t max_chars = 64) {
    std::string out;
    out.reserve(std::min(s.size(), max_chars * 2 + 4));
    std::size_t chars = 0;
    std::size_t i = 0;
    while (i < s.size() && chars < max_chars) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        std::size_t cp_len = 1;
        if ((b & 0x80u) == 0u) cp_len = 1;
        else if ((b & 0xE0u) == 0xC0u) cp_len = 2;
        else if ((b & 0xF0u) == 0xE0u) cp_len = 3;
        else if ((b & 0xF8u) == 0xF0u) cp_len = 4;
        if (i + cp_len > s.size()) break;
        if (cp_len == 1) {
            const char c = s[i];
            out.push_back((c == '\n' || c == '\r' || c == '\t') ? ' ' : c);
        } else {
            out.append(s.substr(i, cp_len));
        }
        i += cp_len;
        ++chars;
    }
    if (i < s.size()) out += "…";
    return out;
}

[[nodiscard]] std::expected<json::Value, http::HttpResponse> fetch_rrsk_space_state(
    upstream::UpstreamClient& client, const http::ParsedUrl& upstream, std::string_view space_id) {
    const auto resp = client.forward(upstream, "GET", std::format("/v0.1/spaces/{}", space_id), "", "");
    if (resp.status == 404) {
        return std::unexpected(http::json_error_response(
            404, "Not Found", "SPACE_NOT_FOUND", std::format("Space '{}' not found in RRS-K", space_id)));
    }
    if (resp.status != 200) {
        return std::unexpected(http::json_error_response(
            502, "Bad Gateway", "UPSTREAM_ERROR",
            std::format("RRS-K returned HTTP {} fetching space '{}'", resp.status, space_id)));
    }
    const auto parsed = json::parse(resp.body);
    const auto* res = parsed ? parsed->find("result") : nullptr;
    if (!res || !res->is_object()) {
        return std::unexpected(http::json_error_response(
            502, "Bad Gateway", "UPSTREAM_INVALID_RESPONSE", "Malformed space state JSON from RRS-K"));
    }
    return *res;
}

[[nodiscard]] std::expected<std::vector<std::string>, http::HttpResponse> fetch_rrsk_space_ids(
    upstream::UpstreamClient& client, const http::ParsedUrl& upstream) {
    const auto resp = client.forward(upstream, "GET", "/v0.1/spaces", "", "");
    if (resp.status != 200) {
        return std::unexpected(http::json_error_response(
            502, "Bad Gateway", "UPSTREAM_UNAVAILABLE",
            std::format("RRS-K unavailable (HTTP {} on GET /v0.1/spaces)", resp.status)));
    }
    const auto parsed = json::parse(resp.body);
    const auto* res = parsed ? parsed->find("result") : nullptr;
    const auto* sps = res ? res->find("spaces") : nullptr;
    if (!sps || !sps->as_array()) {
        return std::unexpected(http::json_error_response(
            502, "Bad Gateway", "UPSTREAM_INVALID_RESPONSE", "Malformed /v0.1/spaces JSON"));
    }
    std::vector<std::string> ids;
    for (const auto& sp : *sps->as_array()) {
        if (const auto sid = sp.get_string("space_id"); sid && !sid->empty()) {
            ids.emplace_back(*sid);
        }
    }
    return ids;
}

[[nodiscard]] http::HttpResponse run_atomic_rrsk_batch(
    const std::filesystem::path& rrsk_bin,
    upstream::UpstreamClient& upstream_client,
    const http::ParsedUrl& upstream,
    const std::vector<std::string>& seed_space_ids,
    const json::Value& ops_array,
    std::string_view root_space_id,
    const std::filesystem::path& diag_out_dir = {}) {
    if (rrsk_bin.empty() || ::access(rrsk_bin.c_str(), X_OK) != 0) {
        return http::json_error_response(
            503, "Service Unavailable", "RRSK_BINARY_UNAVAILABLE",
            "Executable 'rrsk' binary is not configured or unavailable (--rrsk-bin)");
    }

    auto tmp_dir = make_temp_dir();
    if (!tmp_dir) {
        return http::json_error_response(500, "Internal Server Error", "STAGING_ERROR", tmp_dir.error());
    }

    const auto stage_store = tmp_dir->path / "stage_store.json";
    const auto ops_file = tmp_dir->path / "ops.json";
    const auto bundle_file = tmp_dir->path / "bundle.json";
    const std::size_t op_count = ops_array.as_array() ? ops_array.as_array()->size() : 0;

    json::Object diag;
    diag.emplace("root_space_id", std::string(root_space_id));
    diag.emplace("op_count", static_cast<std::int64_t>(op_count));
    diag.emplace("seed_space_count", static_cast<std::int64_t>(seed_space_ids.size()));

    auto elapsed_ms = [](std::chrono::steady_clock::time_point t0) -> std::int64_t {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - t0)
            .count();
    };

    auto fail_with_diag = [&](int status,
                              std::string reason,
                              std::string code,
                              std::string_view stage,
                              std::string message,
                              const std::optional<process::ProcessResult>& pr = std::nullopt,
                              std::optional<json::Value> extra_rrsk = std::nullopt,
                              std::int64_t failed_idx = -1) -> http::HttpResponse {
        diag.insert_or_assign("failed_stage", json::Value{std::string(stage)});
        diag.insert_or_assign("stage_store_bytes",
                              json::Value{static_cast<std::int64_t>(safe_file_size(stage_store))});
        diag.insert_or_assign("bundle_bytes",
                              json::Value{static_cast<std::int64_t>(safe_file_size(bundle_file))});
        if (pr) {
            diag.insert_or_assign("exit_code", json::Value{static_cast<std::int64_t>(pr->exit_code)});
            diag.insert_or_assign("timed_out", json::Value{pr->timed_out});
            diag.insert_or_assign("output_truncated", json::Value{pr->output_truncated});
            diag.insert_or_assign("stdout_snippet", json::Value{utf8_snippet(pr->stdout_text)});
            diag.insert_or_assign("stderr_snippet", json::Value{utf8_snippet(pr->stderr_text)});
        }
        if (keep_failed_staging_enabled()) {
            tmp_dir->keep = true;
            diag.insert_or_assign("staging_dir", json::Value{tmp_dir->path.string()});
        }

        const json::Value diag_val{diag};
        if (!diag_out_dir.empty()) {
            (void)write_file_bytes(diag_out_dir / "last_diagnostics.json", json::dump(diag_val, true) + "\n");
        }

        json::Object err_obj;
        err_obj.emplace("code", std::move(code));
        err_obj.emplace("message", std::move(message));
        json::Object fail_out;
        fail_out.emplace("ok", false);
        fail_out.emplace("error", json::Value{std::move(err_obj)});
        fail_out.emplace("partial_live_mutation", false);
        fail_out.emplace("diagnostics", diag_val);
        if (failed_idx >= 0) fail_out.emplace("failed_op_index", failed_idx);
        if (extra_rrsk) fail_out.emplace("rrsk_response", std::move(*extra_rrsk));
        return json_response(json::Value{std::move(fail_out)}, status, std::move(reason));
    };

    const std::string ops_dump = json::dump(ops_array, true) + "\n";
    diag.emplace("ops_bytes", static_cast<std::int64_t>(ops_dump.size()));
    if (auto w = write_file_bytes(ops_file, ops_dump); !w) {
        return fail_with_diag(500, "Internal Server Error", "STAGING_ERROR", "write_ops", w.error());
    }

    auto t0 = std::chrono::steady_clock::now();
    const auto init_res = process::run_process(rrsk_bin, {"init", "--store", stage_store.string()}, 30000);
    diag.emplace("init_ms", elapsed_ms(t0));
    if (!init_res || init_res->exit_code != 0 || init_res->timed_out) {
        const std::string detail = init_res
                                       ? (init_res->timed_out
                                              ? "rrsk init excedeu o tempo limite (30s)"
                                              : (!trim_ws(init_res->stderr_text).empty()
                                                     ? std::string(trim_ws(init_res->stderr_text))
                                                     : (!trim_ws(init_res->stdout_text).empty()
                                                            ? std::string(trim_ws(init_res->stdout_text))
                                                            : std::format("rrsk init falhou com código {}", init_res->exit_code))))
                                       : init_res.error();
        return fail_with_diag(init_res && init_res->timed_out ? 504 : 500,
                              init_res && init_res->timed_out ? "Gateway Timeout" : "Internal Server Error",
                              "STAGING_INIT_FAILED",
                              "init",
                              detail,
                              init_res ? std::optional{*init_res} : std::nullopt);
    }

    std::int64_t total_seed_ms = 0;
    int dep_idx = 0;
    for (const auto& dep_sp : seed_space_ids) {
        const auto dep_resp = upstream_client.forward(
            upstream, "GET", std::format("/v0.1/spaces/{}/bundle", dep_sp), "", "");
        if (dep_resp.status != 200) {
            return fail_with_diag(
                502, "Bad Gateway", "DEPENDENCY_FETCH_FAILED", "seed_fetch",
                std::format("Falha ao obter SpaceBundle de dependência '{}' do RRS-K (HTTP {})", dep_sp, dep_resp.status));
        }
        const auto dep_parsed = json::parse(dep_resp.body);
        const auto* bundle_ptr = dep_parsed ? dep_parsed->find("result") : nullptr;
        if (!bundle_ptr || !bundle_ptr->is_object()) {
            return fail_with_diag(
                502, "Bad Gateway", "DEPENDENCY_FETCH_FAILED", "seed_fetch",
                std::format("SpaceBundle inválido retornado pelo RRS-K para '{}'", dep_sp));
        }
        const auto dep_path = tmp_dir->path / std::format("dep_{}.json", dep_idx++);
        if (auto w = write_file_bytes(dep_path, json::dump(*bundle_ptr, false) + "\n"); !w) {
            return fail_with_diag(500, "Internal Server Error", "STAGING_ERROR", "seed_write", w.error());
        }
        auto ts0 = std::chrono::steady_clock::now();
        const auto imp_res = process::run_process(
            rrsk_bin, {"import-bundle", "--store", stage_store.string(), "--input", dep_path.string()}, 60000);
        total_seed_ms += elapsed_ms(ts0);
        if (!imp_res || imp_res->exit_code != 0 || imp_res->timed_out) {
            const std::string detail = imp_res
                                           ? (imp_res->timed_out
                                                  ? std::format("rrsk import-bundle excedeu o limite de 60s para '{}'", dep_sp)
                                                  : (!trim_ws(imp_res->stderr_text).empty()
                                                         ? std::string(trim_ws(imp_res->stderr_text))
                                                         : (!trim_ws(imp_res->stdout_text).empty()
                                                                ? std::string(trim_ws(imp_res->stdout_text))
                                                                : std::format("rrsk import-bundle falhou com código {}", imp_res->exit_code))))
                                           : imp_res.error();
            return fail_with_diag(
                imp_res && imp_res->timed_out ? 504 : 422,
                imp_res && imp_res->timed_out ? "Gateway Timeout" : "Unprocessable Entity",
                "DEPENDENCY_IMPORT_FAILED",
                "seed_import",
                detail,
                imp_res ? std::optional{*imp_res} : std::nullopt);
        }
    }
    diag.emplace("seed_import_ms", total_seed_ms);

    t0 = std::chrono::steady_clock::now();
    constexpr int kBatchTimeoutMs = 120000;
    const auto exec_res = process::run_process(
        rrsk_bin, {"exec", "--store", stage_store.string(), "--input", ops_file.string()}, kBatchTimeoutMs);
    diag.emplace("exec_ms", elapsed_ms(t0));
    if (!exec_res) {
        return fail_with_diag(500, "Internal Server Error", "EXECUTION_ERROR", "exec", exec_res.error());
    }
    diag.emplace("exec_exit_code", static_cast<std::int64_t>(exec_res->exit_code));
    if (exec_res->timed_out) {
        return fail_with_diag(
            504, "Gateway Timeout", "EXECUTION_TIMEOUT", "exec",
            std::format("rrsk exec excedeu o tempo limite de {} ms para {} operações em '{}'",
                        kBatchTimeoutMs, op_count, root_space_id),
            *exec_res);
    }
    if (exec_res->exit_code != 0) {
        const auto parsed_exec = json::parse(exec_res->stdout_text);
        std::int64_t failed_idx = -1;
        std::string msg = !trim_ws(exec_res->stderr_text).empty()
                              ? std::string(trim_ws(exec_res->stderr_text))
                              : (!trim_ws(exec_res->stdout_text).empty()
                                     ? std::string(trim_ws(exec_res->stdout_text))
                                     : std::format("rrsk exec encerrou com código {}", exec_res->exit_code));
        if (parsed_exec) {
            if (const auto* results = parsed_exec->find("results"); results && results->as_array() &&
                !results->as_array()->empty()) {
                failed_idx = static_cast<std::int64_t>(results->as_array()->size() - 1);
                const auto& last = results->as_array()->back();
                if (const auto* err = last.find("error")) {
                    msg = std::format("Operação #{} falhou ({}): {}",
                                      failed_idx,
                                      err->get_string("code").value_or("ERROR"),
                                      err->get_string("message").value_or(""));
                }
            }
        }
        return fail_with_diag(
            422,
            "Unprocessable Entity",
            "EXECUTION_FAILED",
            "exec",
            msg,
            *exec_res,
            parsed_exec ? std::optional{*parsed_exec} : std::nullopt,
            failed_idx);
    }

    t0 = std::chrono::steady_clock::now();
    const auto ver_res = process::run_process(
        rrsk_bin, {"verify", "--store", stage_store.string()}, kBatchTimeoutMs);
    diag.emplace("verify_ms", elapsed_ms(t0));
    if (!ver_res) {
        return fail_with_diag(500, "Internal Server Error", "STAGING_VERIFY_FAILED", "verify", ver_res.error());
    }
    diag.emplace("verify_exit_code", static_cast<std::int64_t>(ver_res->exit_code));
    if (ver_res->timed_out || ver_res->exit_code != 0) {
        const std::string detail = ver_res->timed_out
                                       ? std::format("rrsk verify excedeu o tempo limite de {} ms ({} ms decorridos)",
                                                     kBatchTimeoutMs, diag.at("verify_ms").as_int().value_or(0))
                                       : (!trim_ws(ver_res->stdout_text).empty()
                                              ? std::string(trim_ws(ver_res->stdout_text))
                                              : (!trim_ws(ver_res->stderr_text).empty()
                                                     ? std::string(trim_ws(ver_res->stderr_text))
                                                     : std::format("rrsk verify falhou com código {}", ver_res->exit_code)));
        return fail_with_diag(
            ver_res->timed_out ? 504 : 422,
            ver_res->timed_out ? "Gateway Timeout" : "Unprocessable Entity",
            ver_res->timed_out ? "STAGING_VERIFY_TIMEOUT" : "STAGING_VERIFY_FAILED",
            "verify",
            detail,
            *ver_res);
    }

    t0 = std::chrono::steady_clock::now();
    const auto exp_res = process::run_process(
        rrsk_bin,
        {"export-bundle", "--store", stage_store.string(), "--space", std::string(root_space_id), "--output", bundle_file.string()},
        kBatchTimeoutMs);
    diag.emplace("export_bundle_ms", elapsed_ms(t0));
    if (!exp_res) {
        return fail_with_diag(
            500, "Internal Server Error", "BUNDLE_EXPORT_FAILED", "export-bundle", exp_res.error());
    }
    diag.emplace("export_exit_code", static_cast<std::int64_t>(exp_res->exit_code));
    if (exp_res->timed_out || exp_res->exit_code != 0) {
        const std::string detail = exp_res->timed_out
                                       ? std::format("rrsk export-bundle excedeu o tempo limite de {} ms após {} operações ({} ms decorridos)",
                                                     kBatchTimeoutMs, op_count, diag.at("export_bundle_ms").as_int().value_or(0))
                                       : (!trim_ws(exp_res->stderr_text).empty()
                                              ? std::string(trim_ws(exp_res->stderr_text))
                                              : (!trim_ws(exp_res->stdout_text).empty()
                                                     ? std::string(trim_ws(exp_res->stdout_text))
                                                     : std::format("rrsk export-bundle falhou com código {}", exp_res->exit_code)));
        return fail_with_diag(
            exp_res->timed_out ? 504 : 500,
            exp_res->timed_out ? "Gateway Timeout" : "Internal Server Error",
            exp_res->timed_out ? "BUNDLE_EXPORT_TIMEOUT" : "BUNDLE_EXPORT_FAILED",
            "export-bundle",
            detail,
            *exp_res);
    }

    const auto bundle_raw = read_file_bytes(bundle_file);
    if (!bundle_raw) {
        return fail_with_diag(500, "Internal Server Error", "BUNDLE_EXPORT_FAILED", "read_bundle", bundle_raw.error());
    }
    diag.emplace("bundle_bytes", static_cast<std::int64_t>(bundle_raw->size()));
    const auto bundle_json = json::parse(*bundle_raw);
    if (!bundle_json || !bundle_json->is_object()) {
        return fail_with_diag(
            500, "Internal Server Error", "BUNDLE_EXPORT_FAILED", "parse_bundle", "SpaceBundle JSON inválido gerado pelo rrsk");
    }

    json::Object import_req;
    import_req.emplace("bundle", *bundle_json);
    const std::string import_payload = json::dump(json::Value{std::move(import_req)}, false);
    diag.emplace("import_payload_bytes", static_cast<std::int64_t>(import_payload.size()));

    t0 = std::chrono::steady_clock::now();
    auto import_resp = upstream_client.forward(
        upstream, "POST", "/v0.1/bundles/import", "application/json", import_payload);
    diag.emplace("live_import_ms", elapsed_ms(t0));

    if (import_resp.status != 200 && import_resp.status != 201) {
        const auto parsed_imp_err = json::parse(import_resp.body);
        std::string msg;
        std::string err_code = "LIVE_IMPORT_FAILED";
        if (parsed_imp_err) {
            if (const auto* err = parsed_imp_err->find("error")) {
                err_code = std::string(err->get_string("code").value_or("LIVE_IMPORT_FAILED"));
                msg = std::string(err->get_string("message").value_or(""));
            }
        }
        if (trim_ws(msg).empty()) {
            msg = !trim_ws(import_resp.body).empty()
                      ? utf8_snippet(import_resp.body, 512)
                      : std::format("RRS-K retornou HTTP {} durante POST /v0.1/bundles/import ({} bytes)",
                                    import_resp.status, import_payload.size());
        }
        return fail_with_diag(
            import_resp.status > 0 ? import_resp.status : 502,
            import_resp.reason.empty() ? "Bad Gateway" : import_resp.reason,
            err_code,
            "live_import",
            msg,
            std::nullopt,
            parsed_imp_err ? std::optional{*parsed_imp_err} : std::nullopt);
    }

    diag.emplace("stage_store_bytes", static_cast<std::int64_t>(safe_file_size(stage_store)));
    if (!diag_out_dir.empty()) {
        (void)write_file_bytes(diag_out_dir / "last_diagnostics.json", json::dump(json::Value{diag}, true) + "\n");
    }

    import_resp.headers.insert_or_assign("Cache-Control", "no-store");
    import_resp.headers.insert_or_assign("Connection", "close");
    import_resp.headers.erase("transfer-encoding");
    import_resp.headers.erase("content-length");
    return import_resp;
}

[[nodiscard]] json::Object build_transcript_summary_from_state(const json::Value& st) {
    json::Object item;
    const std::string space_id = std::string(st.get_string("space_id").value_or(""));
    const std::string state_id = std::string(st.get_string("state_id").value_or(""));
    const std::string state_digest = std::string(st.get_string("state_digest").value_or(""));

    const auto* smeta = st.find("metadata");
    std::string record_id = smeta ? std::string(smeta->get_string("record_id").value_or("")) : std::string{};
    if (record_id.empty() && space_id.starts_with("tr_")) {
        record_id = space_id.substr(3);
    }

    item.emplace("record_id", record_id);
    item.emplace("space_id", space_id);
    item.emplace("state_id", state_id);
    item.emplace("state_digest", state_digest);

    if (const auto* mats = st.find("materialities"); mats && mats->as_array() && !mats->as_array()->empty()) {
        const auto& m = mats->as_array()->front();
        const auto* mmeta = m.find("metadata");
        const auto txt = mmeta ? mmeta->get_string("text_utf8").value_or("") : std::string_view{};
        item.emplace("materiality_id", std::string(m.get_string("id").value_or("")));
        item.emplace("sha256", std::string(m.get_string("digest").value_or("")));
        item.emplace("size_bytes", static_cast<std::int64_t>(txt.size()));
        item.emplace("original_filename",
                     mmeta ? std::string(mmeta->get_string("original_filename").value_or("")) : std::string{});
        item.emplace("encoding", mmeta ? std::string(mmeta->get_string("encoding").value_or("UTF-8")) : "UTF-8");
        item.emplace("registered_at",
                     mmeta ? std::string(mmeta->get_string("registered_at").value_or("")) : std::string{});
        item.emplace("registered_by",
                     mmeta ? std::string(mmeta->get_string("registered_by").value_or("")) : std::string{});
        item.emplace("os_account",
                     mmeta ? std::string(mmeta->get_string("os_account").value_or("")) : std::string{});
        item.emplace("usage_authorization",
                     mmeta ? std::string(mmeta->get_string("usage_authorization").value_or("authorized_for_analysis"))
                           : "authorized_for_analysis");
        item.emplace("context_label",
                     mmeta ? std::string(mmeta->get_string("context_label").value_or("")) : std::string{});
        item.emplace("project", mmeta ? std::string(mmeta->get_string("project").value_or("")) : std::string{});
        item.emplace("event", mmeta ? std::string(mmeta->get_string("event").value_or("")) : std::string{});
        item.emplace("period_or_date",
                     mmeta ? std::string(mmeta->get_string("period_or_date").value_or("")) : std::string{});
        item.emplace("declared_author",
                     mmeta ? std::string(mmeta->get_string("declared_author").value_or("")) : std::string{});
        item.emplace("location", mmeta ? std::string(mmeta->get_string("location").value_or("")) : std::string{});
        item.emplace("language", mmeta ? std::string(mmeta->get_string("language").value_or("")) : std::string{});
        item.emplace("tags", mmeta ? std::string(mmeta->get_string("tags").value_or("")) : std::string{});
        item.emplace("duplicate_of_record_id",
                     mmeta ? std::string(mmeta->get_string("duplicate_of_record_id").value_or("")) : std::string{});
        item.emplace("derived_from_record_id",
                     mmeta ? std::string(mmeta->get_string("derived_from_record_id").value_or("")) : std::string{});
        if (mmeta) {
            item.emplace("metadata", *mmeta);
        }
    }
    return item;
}

void add_val_issue(json::Array& arr, std::string code, std::string path, std::string message) {
    json::Object o;
    o.emplace("code", std::move(code));
    o.emplace("path", std::move(path));
    o.emplace("message", std::move(message));
    arr.push_back(json::Value{std::move(o)});
}

[[nodiscard]] std::set<std::string> tokenize_words(std::string_view s) {
    std::set<std::string> tokens;
    std::string cur;
    for (const unsigned char uc : s) {
        if (std::isalnum(uc) || uc >= 0x80u) {
            cur.push_back(static_cast<char>(std::tolower(uc)));
        } else {
            if (cur.size() >= 4) tokens.insert(cur);
            cur.clear();
        }
    }
    if (cur.size() >= 4) tokens.insert(cur);
    return tokens;
}

[[nodiscard]] double jaccard_similarity(const std::set<std::string>& a, const std::set<std::string>& b) {
    if (a.empty() || b.empty()) return 0.0;
    std::size_t inter = 0;
    for (const auto& t : a) {
        if (b.contains(t)) ++inter;
    }
    const std::size_t uni = a.size() + b.size() - inter;
    return uni == 0 ? 0.0 : static_cast<double>(inter) / static_cast<double>(uni);
}

[[nodiscard]] std::string build_instructions_markdown(
    const json::Value& request_meta,
    const json::Value& manifest_obj,
    std::string_view manifest_sha256) {
    const std::string req_id = std::string(request_meta.get_string("request_id").value_or(""));
    const std::string mode = std::string(request_meta.get_string("mode").value_or("individual"));
    const std::string objective = std::string(request_meta.get_string("objective").value_or(""));
    const std::string restrictions = std::string(request_meta.get_string("disclosure_restrictions").value_or(""));

    std::string md;
    md += std::format("# Solicitação de Investigação Externa — `{}`\n\n", req_id);
    md += std::format("- **Protocolo de retorno:** `rrsw-analysis/0.1`\n");
    md += std::format("- **Modo:** `{}`\n", mode);
    md += std::format("- **SHA-256 do `manifest.json`:** `{}`\n", manifest_sha256);
    md += std::format("- **Objetivo:** {}\n", objective);
    if (!restrictions.empty()) {
        md += std::format("- **Restrições de divulgação:** {}\n", restrictions);
    }

    if (const auto* qs = request_meta.find("questions"); qs && qs->as_array() && !qs->as_array()->empty()) {
        md += "\n## Perguntas orientadoras\n\n";
        for (const auto& q : *qs->as_array()) {
            if (const auto s = q.as_string()) md += std::format("- {}\n", *s);
        }
    }

    md += "\n## Fontes primárias congeladas (`transcricoes/`)\n\n";
    md += "| `record_id` | Arquivo no pacote | SHA-256 exato |\n| --- | --- | --- |\n";
    if (const auto* srcs = manifest_obj.find("sources"); srcs && srcs->as_array()) {
        for (const auto& s : *srcs->as_array()) {
            md += std::format(
                "| `{}` | `{}` | `{}` |\n",
                s.get_string("record_id").value_or(""),
                s.get_string("path").value_or(""),
                s.get_string("sha256").value_or(""));
        }
    }

    if (const auto* priors = manifest_obj.find("prior_analyses"); priors && priors->as_array() && !priors->as_array()->empty()) {
        md += "\n## Análises anteriores selecionadas (`analises_anteriores/`)\n\n";
        for (const auto& p : *priors->as_array()) {
            md += std::format("- `{}` (`{}` · `{}`)\n",
                              p.get_string("space_id").value_or(""),
                              p.get_string("state_id").value_or(""),
                              p.get_string("path").value_or(""));
        }
        md += "\n> Distinção obrigatória: análises anteriores são interpretações derivadas; não as converta em evidência primária independente.\n";
    }

    md += R"(
## Contrato de retorno (`rrsw-analysis/0.1`)

Devolva um único arquivo JSON seguindo estritamente `rrsw-analysis/0.1`:

1. Copie exatamente `request_id`, `manifest_sha256`, `mode` e a lista `sources` (`record_id` + `sha256`).
2. Declare um `response_id` único (`[A-Za-z0-9_-]{1,64}`) e `elaborator: { "name": "...", "model": "..." }`.
3. **Não inclua `authorized_by` preenchido** — a autorização humana ocorre exclusivamente no RRS-W.
4. Declare `coverage` para **todas** as fontes (`analyzed`, `partial` ou `not_analyzed`, com `reason` obrigatória nos dois últimos).
5. Classifique cada afirmação em `epistemic_class`: `explicit_report`, `narrator_perception`, `analytical_inference`, `hypothesis` ou `divergence`. Questões em aberto vão em `open_questions`.
6. Em cada item de `evidences`, informe `record_id`, `sha256` e `quote` literal **exato** da transcrição (não invente offsets; o RRS-W calcula os bytes UTF-8). Se o trecho ocorrer mais de uma vez no texto, informe `occurrence` (1, 2, ...) ou `context_before`/`context_after`.
7. Candidatos em `findings` são opcionais (`findings: []` é válido se não houver achado). Não presuma causalidade por mera sucessão temporal; explicite lacunas em `gaps` e incertezas em `limitations`.
8. **Prevenção de degeneração:** não repita afirmações idênticas, não crie IDs duplicados, respeite os limites (`assertions <= 300`, `findings <= 100`, `relations <= 600`, `open_questions <= 150`).
)";
    return md;
}

[[nodiscard]] std::string make_short_tag(std::string_view req_id, std::string_view resp_id) {
    return crypto::sha256_hex(std::format("{}:{}", req_id, resp_id)).substr(0, 10);
}

}  // namespace

json::Value validate_analysis_response(
    std::string_view raw_json,
    const json::Value& request_meta,
    const std::map<std::string, std::string>& transcript_texts_by_record_id,
    ValidationLimits limits) {
    json::Object out;
    json::Array errors;
    json::Array warnings;

    if (raw_json.size() > limits.max_response_bytes) {
        add_val_issue(errors, "RESPONSE_TOO_LARGE", "$",
                      std::format("Resposta excede o limite de {} bytes", limits.max_response_bytes));
        out.emplace("valid", false);
        out.emplace("errors", json::Value{std::move(errors)});
        out.emplace("warnings", json::Value{std::move(warnings)});
        return json::Value{std::move(out)};
    }

    auto parsed = json::parse(raw_json);
    if (!parsed || !parsed->is_object()) {
        add_val_issue(errors, "INVALID_JSON", "$",
                      parsed ? "O retorno deve ser um objeto JSON" : std::format("JSON inválido: {}", parsed.error()));
        out.emplace("valid", false);
        out.emplace("errors", json::Value{std::move(errors)});
        out.emplace("warnings", json::Value{std::move(warnings)});
        return json::Value{std::move(out)};
    }

    const auto& doc = *parsed;
    const std::string expected_req_id = std::string(request_meta.get_string("request_id").value_or(""));
    const std::string expected_manifest_sha = std::string(request_meta.get_string("manifest_sha256").value_or(""));
    const std::string expected_mode = std::string(request_meta.get_string("mode").value_or(""));

    if (doc.get_string("protocol") != "rrsw-analysis/0.1") {
        add_val_issue(errors, "INVALID_PROTOCOL", "$.protocol", "Campo 'protocol' deve ser exatamente 'rrsw-analysis/0.1'");
    }
    if (doc.get_string("request_id") != expected_req_id) {
        add_val_issue(errors, "REQUEST_ID_MISMATCH", "$.request_id",
                      std::format("Esperado request_id '{}'", expected_req_id));
    }
    const auto resp_id = doc.get_string("response_id").value_or("");
    if (!is_safe_id(resp_id)) {
        add_val_issue(errors, "INVALID_RESPONSE_ID", "$.response_id",
                      "Campo 'response_id' obrigatório (1..64 chars [A-Za-z0-9_-])");
    }
    if (doc.get_string("manifest_sha256") != expected_manifest_sha) {
        add_val_issue(errors, "MANIFEST_DIGEST_MISMATCH", "$.manifest_sha256",
                      "manifest_sha256 não corresponde ao manifesto congelado desta solicitação");
    }
    if (doc.get_string("mode") != expected_mode) {
        add_val_issue(errors, "MODE_MISMATCH", "$.mode",
                      std::format("Modo divergente (esperado '{}')", expected_mode));
    }

    if (const auto auth = doc.get_string("authorized_by"); auth.has_value() && !trim_ws(*auth).empty()) {
        add_val_issue(errors, "UNAUTHORIZED_SELF_APPROVAL", "$.authorized_by",
                      "Elaborador externo não pode preencher 'authorized_by'");
    }

    const auto* elab = doc.find("elaborator");
    if (!elab || !elab->is_object() || trim_ws(elab->get_string("name").value_or("")).empty()) {
        add_val_issue(errors, "MISSING_ELABORATOR", "$.elaborator.name",
                      "Campo obrigatório 'elaborator.name' ausente ou vazio");
    }

    // Build expected frozen source map
    std::map<std::string, std::string> frozen_hashes;
    if (const auto* fsrcs = request_meta.find("sources"); fsrcs && fsrcs->as_array()) {
        for (const auto& fs : *fsrcs->as_array()) {
            const auto rid = fs.get_string("record_id").value_or("");
            const auto sha = fs.get_string("sha256").value_or("");
            if (!rid.empty()) frozen_hashes.emplace(std::string(rid), std::string(sha));
        }
    }

    // Validate sources exact match
    std::set<std::string> declared_sources;
    const auto* srcs_arr = doc.find("sources") ? doc.find("sources")->as_array() : nullptr;
    if (!srcs_arr || srcs_arr->empty()) {
        add_val_issue(errors, "MISSING_SOURCES", "$.sources", "Campo obrigatório 'sources' ausente ou vazio");
    } else {
        for (std::size_t i = 0; i < srcs_arr->size(); ++i) {
            const auto& s = (*srcs_arr)[i];
            const std::string rid = std::string(s.get_string("record_id").value_or(""));
            const std::string sha = std::string(s.get_string("sha256").value_or(""));
            const std::string p = std::format("$.sources[{}]", i);
            auto fit = frozen_hashes.find(rid);
            if (fit == frozen_hashes.end()) {
                add_val_issue(errors, "FOREIGN_SOURCE", p,
                              std::format("Fonte '{}' não faz parte da seleção congelada", rid));
                continue;
            }
            if (!declared_sources.insert(rid).second) {
                add_val_issue(errors, "DUPLICATE_SOURCE", p,
                              std::format("Fonte '{}' listada mais de uma vez em sources", rid));
            }
            if (sha != fit->second) {
                add_val_issue(errors, "SOURCE_HASH_MISMATCH", p,
                              std::format("Hash divergente para '{}' (esperado {})", rid, fit->second));
            }
        }
        for (const auto& [rid, _] : frozen_hashes) {
            if (!declared_sources.contains(rid)) {
                add_val_issue(errors, "MISSING_FROZEN_SOURCE", "$.sources",
                              std::format("Fonte congelada '{}' omitida em sources", rid));
            }
        }
    }

    // Validate coverage
    std::set<std::string> covered;
    const auto* cov_arr = doc.find("coverage") ? doc.find("coverage")->as_array() : nullptr;
    if (!cov_arr || cov_arr->empty()) {
        add_val_issue(errors, "MISSING_COVERAGE", "$.coverage", "Campo obrigatório 'coverage' ausente ou vazio");
    } else {
        for (std::size_t i = 0; i < cov_arr->size(); ++i) {
            const auto& c = (*cov_arr)[i];
            const std::string rid = std::string(c.get_string("record_id").value_or(""));
            const std::string st = std::string(c.get_string("status").value_or(""));
            const std::string reason = std::string(c.get_string("reason").value_or(""));
            const std::string p = std::format("$.coverage[{}]", i);
            if (!frozen_hashes.contains(rid)) {
                add_val_issue(errors, "FOREIGN_COVERAGE_SOURCE", p,
                              std::format("Cobertura referencia fonte estranha '{}'", rid));
                continue;
            }
            if (!covered.insert(rid).second) {
                add_val_issue(errors, "DUPLICATE_COVERAGE", p,
                              std::format("Cobertura duplicada para '{}'", rid));
            }
            if (st != "analyzed" && st != "partial" && st != "not_analyzed") {
                add_val_issue(errors, "INVALID_COVERAGE_STATUS", p,
                              std::format("Status de cobertura inválido '{}'", st));
            } else if ((st == "partial" || st == "not_analyzed") && trim_ws(reason).empty()) {
                add_val_issue(errors, "MISSING_COVERAGE_REASON", p,
                              std::format("Status '{}' em '{}' exige campo 'reason' não vazio", st, rid));
            }
        }
        for (const auto& [rid, _] : frozen_hashes) {
            if (!covered.contains(rid)) {
                add_val_issue(errors, "INCOMPLETE_COVERAGE", "$.coverage",
                              std::format("Cobertura não declarada para a fonte '{}'", rid));
            }
        }
    }

    // Helper to resolve and enrich evidence items
    auto resolve_evidences = [&](const json::Value* ev_val, std::string_view base_path, bool required) -> json::Array {
        json::Array resolved_list;
        const auto* ev_arr = ev_val ? ev_val->as_array() : nullptr;
        if (!ev_arr) {
            if (required) {
                add_val_issue(errors, "MISSING_EVIDENCES", std::string(base_path), "Campo obrigatório 'evidences' ausente");
            }
            return resolved_list;
        }
        if (required && ev_arr->empty()) {
            add_val_issue(errors, "EMPTY_EVIDENCES", std::string(base_path), "É obrigatória ao menos uma evidência");
            return resolved_list;
        }
        if (ev_arr->size() > limits.max_evidences_per_item) {
            add_val_issue(errors, "TOO_MANY_EVIDENCES", std::string(base_path),
                          std::format("Limite de {} evidências por item excedido", limits.max_evidences_per_item));
            return resolved_list;
        }

        for (std::size_t k = 0; k < ev_arr->size(); ++k) {
            const auto& ev = (*ev_arr)[k];
            const std::string ep = std::format("{}.evidences[{}]", base_path, k);
            const std::string rid = std::string(ev.get_string("record_id").value_or(""));
            const std::string sha = std::string(ev.get_string("sha256").value_or(""));
            const std::string quote = std::string(ev.get_string("quote").value_or(""));

            if (rid.empty() || !frozen_hashes.contains(rid)) {
                add_val_issue(errors, "FOREIGN_EVIDENCE_SOURCE", ep,
                              std::format("Evidência referencia fonte '{}' fora da seleção congelada", rid));
                continue;
            }
            if (sha != frozen_hashes.at(rid)) {
                add_val_issue(errors, "EVIDENCE_HASH_MISMATCH", ep,
                              std::format("Hash de evidência divergente para '{}'", rid));
                continue;
            }
            if (quote.empty()) {
                add_val_issue(errors, "EMPTY_QUOTE", ep, "Trecho 'quote' da evidência não pode ser vazio");
                continue;
            }

            const auto txt_it = transcript_texts_by_record_id.find(rid);
            if (txt_it == transcript_texts_by_record_id.end()) {
                add_val_issue(errors, "MISSING_SOURCE_TEXT", ep,
                              std::format("Texto integral de '{}' indisponível para resolução de offset", rid));
                continue;
            }
            const std::string& src_text = txt_it->second;

            // Find all exact matches of `quote` in `src_text`
            std::vector<std::size_t> matches;
            std::size_t search_pos = 0;
            while (search_pos <= src_text.size()) {
                const auto hit = src_text.find(quote, search_pos);
                if (hit == std::string::npos) break;
                matches.push_back(hit);
                search_pos = hit + 1;
            }

            if (matches.empty()) {
                add_val_issue(errors, "UNRESOLVED_QUOTE", ep,
                              std::format("Trecho literal não encontrado exatamente na fonte '{}'", rid));
                continue;
            }

            std::optional<std::size_t> chosen_idx;
            const auto occ_opt = ev.get_int("occurrence");
            const auto ctx_before = ev.get_string("context_before").value_or("");
            const auto ctx_after = ev.get_string("context_after").value_or("");

            if (matches.size() == 1) {
                if (occ_opt.has_value() && *occ_opt != 1) {
                    add_val_issue(errors, "INVALID_OCCURRENCE", ep,
                                  std::format("Ocorrência {} solicitada, mas há apenas 1 ocorrência do trecho", *occ_opt));
                    continue;
                }
                chosen_idx = 0;
            } else {
                // Multiple occurrences — disambiguate explicitly, never silently!
                std::vector<std::size_t> filtered;
                for (std::size_t m_i = 0; m_i < matches.size(); ++m_i) {
                    const std::size_t start = matches[m_i];
                    const std::size_t end = start + quote.size();
                    bool ok = true;
                    if (!ctx_before.empty()) {
                        if (start < ctx_before.size() ||
                            src_text.substr(start - ctx_before.size(), ctx_before.size()) != ctx_before) {
                            ok = false;
                        }
                    }
                    if (ok && !ctx_after.empty()) {
                        if (end + ctx_after.size() > src_text.size() ||
                            src_text.substr(end, ctx_after.size()) != ctx_after) {
                            ok = false;
                        }
                    }
                    if (ok) filtered.push_back(m_i);
                }

                if (occ_opt.has_value()) {
                    const std::int64_t occ = *occ_opt;
                    if (occ < 1 || static_cast<std::size_t>(occ) > matches.size()) {
                        add_val_issue(errors, "INVALID_OCCURRENCE", ep,
                                      std::format("Ocorrência {} fora do intervalo [1..{}] em '{}'",
                                                  occ, matches.size(), rid));
                        continue;
                    }
                    chosen_idx = static_cast<std::size_t>(occ - 1);
                } else if (!ctx_before.empty() || !ctx_after.empty()) {
                    if (filtered.size() == 1) {
                        chosen_idx = filtered[0];
                    } else {
                        add_val_issue(errors, "AMBIGUOUS_QUOTE_OFFSET", ep,
                                      std::format("Trecho ocorre {} vezes em '{}' e contexto não isolou ocorrência única",
                                                  matches.size(), rid));
                        continue;
                    }
                } else {
                    add_val_issue(errors, "AMBIGUOUS_QUOTE_OFFSET", ep,
                                  std::format("Trecho ocorre {} vezes em '{}'; informe 'occurrence' (1..{}) ou contexto",
                                              matches.size(), rid, matches.size()));
                    continue;
                }
            }

            const std::size_t bstart = matches[*chosen_idx];
            const std::size_t bend = bstart + quote.size();

            json::Object ev_out;
            ev_out.emplace("record_id", rid);
            ev_out.emplace("sha256", sha);
            ev_out.emplace("quote", quote);
            ev_out.emplace("occurrence", static_cast<std::int64_t>(*chosen_idx + 1));
            ev_out.emplace("utf8_byte_start", static_cast<std::int64_t>(bstart));
            ev_out.emplace("utf8_byte_end_exclusive", static_cast<std::int64_t>(bend));
            if (!ctx_before.empty()) ev_out.emplace("context_before", std::string(ctx_before));
            if (!ctx_after.empty()) ev_out.emplace("context_after", std::string(ctx_after));
            resolved_list.push_back(json::Value{std::move(ev_out)});
        }
        return resolved_list;
    };

    const std::set<std::string> valid_kinds = {
        "entity", "event", "condition", "observed_state", "decision",
        "practice", "technology", "process", "relation", "divergence", "temporality"
    };
    const std::set<std::string> valid_epistemic = {
        "explicit_report", "narrator_perception", "analytical_inference", "hypothesis", "divergence"
    };

    std::set<std::string> all_ids;
    std::set<std::string> assertion_ids;
    std::set<std::string> seen_exact_assertions;
    std::vector<std::pair<std::string, std::set<std::string>>> assertion_tokens;

    json::Array resolved_assertions;
    const auto* asserts_arr = doc.find("assertions") ? doc.find("assertions")->as_array() : nullptr;
    if (!asserts_arr) {
        add_val_issue(errors, "MISSING_ASSERTIONS", "$.assertions", "Campo obrigatório 'assertions' deve ser um array");
    } else if (asserts_arr->size() > limits.max_assertions) {
        add_val_issue(errors, "TOO_MANY_ASSERTIONS", "$.assertions",
                      std::format("Limite de {} afirmações excedido", limits.max_assertions));
    } else {
        for (std::size_t i = 0; i < asserts_arr->size(); ++i) {
            const auto& a = (*asserts_arr)[i];
            const std::string p = std::format("$.assertions[{}]", i);
            const std::string id = std::string(a.get_string("id").value_or(""));
            const std::string kind = std::string(a.get_string("kind").value_or(""));
            const std::string content = std::string(a.get_string("content").value_or(""));
            const std::string ep_cls = std::string(a.get_string("epistemic_class").value_or(""));

            if (!is_safe_id(id)) {
                add_val_issue(errors, "INVALID_ID", p, "ID de afirmação inválido");
            } else {
                if (!all_ids.insert(id).second) {
                    add_val_issue(errors, "DUPLICATE_ID", p, std::format("ID duplicado '{}'", id));
                }
                assertion_ids.insert(id);
            }
            if (!valid_kinds.contains(kind)) {
                add_val_issue(errors, "INVALID_ASSERTION_KIND", p, std::format("Tipo '{}' inválido", kind));
            }
            if (trim_ws(content).empty()) {
                add_val_issue(errors, "EMPTY_CONTENT", p, "Conteúdo da afirmação vazio");
            }
            if (!valid_epistemic.contains(ep_cls)) {
                add_val_issue(errors, "INVALID_EPISTEMIC_CLASS", p,
                              std::format("Classificação epistêmica inválida '{}'", ep_cls));
            }

            const std::string norm_key = std::format("{}|{}|{}", kind, ep_cls, to_lower_ascii(trim_ws(content)));
            if (!trim_ws(content).empty() && !seen_exact_assertions.insert(norm_key).second) {
                add_val_issue(errors, "EXACT_DUPLICATE_ASSERTION", p,
                              std::format("Afirmação '{}' duplica exatamente outra afirmação do mesmo lote", id));
            }

            auto cur_tokens = tokenize_words(content);
            if (cur_tokens.size() >= 6) {
                for (const auto& [prev_id, prev_toks] : assertion_tokens) {
                    if (jaccard_similarity(cur_tokens, prev_toks) >= 0.85) {
                        add_val_issue(warnings, "SEMANTIC_REPETITION_WARNING", p,
                                      std::format("Afirmação '{}' tem alta sobreposição léxica com '{}'", id, prev_id));
                        break;
                    }
                }
            }
            assertion_tokens.emplace_back(id, std::move(cur_tokens));

            json::Array res_evs = resolve_evidences(a.find("evidences"), p, true);
            json::Object ao = a.as_object() ? *a.as_object() : json::Object{};
            ao.insert_or_assign("evidences", json::Value{std::move(res_evs)});
            resolved_assertions.push_back(json::Value{std::move(ao)});
        }
    }

    // Validate findings (optional; empty array allowed!)
    json::Array resolved_findings;
    const auto* findings_arr = doc.find("findings") ? doc.find("findings")->as_array() : nullptr;
    if (!findings_arr) {
        add_val_issue(errors, "MISSING_FINDINGS", "$.findings", "Campo obrigatório 'findings' deve ser um array");
    } else if (findings_arr->size() > limits.max_findings) {
        add_val_issue(errors, "TOO_MANY_FINDINGS", "$.findings",
                      std::format("Limite de {} achados excedido", limits.max_findings));
    } else {
        for (std::size_t i = 0; i < findings_arr->size(); ++i) {
            const auto& f = (*findings_arr)[i];
            const std::string p = std::format("$.findings[{}]", i);
            const std::string id = std::string(f.get_string("id").value_or(""));
            const std::string title = std::string(f.get_string("title").value_or(""));
            const std::string kind = std::string(f.get_string("kind").value_or(""));

            if (!is_safe_id(id)) {
                add_val_issue(errors, "INVALID_ID", p, "ID de achado inválido");
            } else if (!all_ids.insert(id).second) {
                add_val_issue(errors, "DUPLICATE_ID", p, std::format("ID duplicado '{}'", id));
            }
            if (trim_ws(title).empty()) {
                add_val_issue(errors, "EMPTY_FINDING_TITLE", p, "Título do achado não pode ser vazio");
            }
            if (kind != "transformation" && kind != "eureka" && kind != "actr_candidate" && kind != "hypothesis") {
                add_val_issue(errors, "INVALID_FINDING_KIND", p, std::format("Tipo de achado inválido '{}'", kind));
            }

            const auto* aids = f.find("assertion_ids") ? f.find("assertion_ids")->as_array() : nullptr;
            if (!aids || aids->empty()) {
                add_val_issue(errors, "MISSING_FINDING_ASSERTIONS", p,
                              "Achado candidato exige ao menos uma referência em 'assertion_ids'");
            } else {
                for (const auto& aid_v : *aids) {
                    const std::string aid = std::string(aid_v.as_string().value_or(""));
                    if (aid == id) {
                        add_val_issue(errors, "OPERATIONAL_CYCLE", p, "Achado não pode referenciar a si mesmo");
                    } else if (!assertion_ids.contains(aid)) {
                        add_val_issue(errors, "UNKNOWN_ASSERTION_REF", p,
                                      std::format("Achado '{}' referencia afirmação inexistente '{}'", id, aid));
                    }
                }
            }

            json::Object fo = f.as_object() ? *f.as_object() : json::Object{};
            if (f.find("evidences")) {
                fo.insert_or_assign("evidences", json::Value{resolve_evidences(f.find("evidences"), p, false)});
            }
            resolved_findings.push_back(json::Value{std::move(fo)});
        }
    }

    // Pre-register open_question IDs so relations may reference assertions, findings, or open questions
    json::Array resolved_oqs;
    const auto* oq_arr = doc.find("open_questions") ? doc.find("open_questions")->as_array() : nullptr;
    if (!oq_arr) {
        add_val_issue(errors, "MISSING_OPEN_QUESTIONS", "$.open_questions", "Campo obrigatório 'open_questions' deve ser um array");
    } else if (oq_arr->size() > limits.max_open_questions) {
        add_val_issue(errors, "TOO_MANY_OPEN_QUESTIONS", "$.open_questions",
                      std::format("Limite de {} questões excedido", limits.max_open_questions));
    } else {
        for (std::size_t i = 0; i < oq_arr->size(); ++i) {
            const auto& q = (*oq_arr)[i];
            const std::string p = std::format("$.open_questions[{}]", i);
            const std::string id = std::string(q.get_string("id").value_or(""));
            const std::string qtxt = std::string(q.get_string("question").value_or(""));
            if (!is_safe_id(id)) {
                add_val_issue(errors, "INVALID_ID", p, "ID de questão em aberto inválido");
            } else if (!all_ids.insert(id).second) {
                add_val_issue(errors, "DUPLICATE_ID", p, std::format("ID duplicado '{}'", id));
            }
            if (trim_ws(qtxt).empty()) {
                add_val_issue(errors, "EMPTY_QUESTION", p, "Texto da questão em aberto vazio");
            }
            json::Object qo = q.as_object() ? *q.as_object() : json::Object{};
            if (q.find("evidences")) {
                qo.insert_or_assign("evidences", json::Value{resolve_evidences(q.find("evidences"), p, false)});
            }
            resolved_oqs.push_back(json::Value{std::move(qo)});
        }
    }

    // Validate relations (cycles in domain relations are ALLOWED)
    json::Array resolved_relations;
    if (const auto* rels_val = doc.find("relations")) {
        const auto* rels_arr = rels_val->as_array();
        if (!rels_arr) {
            add_val_issue(errors, "INVALID_RELATIONS", "$.relations", "'relations' deve ser um array");
        } else if (rels_arr->size() > limits.max_relations) {
            add_val_issue(errors, "TOO_MANY_RELATIONS", "$.relations",
                          std::format("Limite de {} relações excedido", limits.max_relations));
        } else {
            for (std::size_t i = 0; i < rels_arr->size(); ++i) {
                const auto& r = (*rels_arr)[i];
                const std::string p = std::format("$.relations[{}]", i);
                const std::string id = std::string(r.get_string("id").value_or(""));
                const std::string kind = std::string(r.get_string("kind").value_or(""));
                const std::string src = std::string(r.get_string("source_id").value_or(""));
                const std::string tgt = std::string(r.get_string("target_id").value_or(""));
                const std::string origin = std::string(r.get_string("origin").value_or(""));

                if (!is_safe_id(id)) {
                    add_val_issue(errors, "INVALID_ID", p, "ID de relação inválido");
                } else if (!all_ids.insert(id).second) {
                    add_val_issue(errors, "DUPLICATE_ID", p, std::format("ID duplicado '{}'", id));
                }
                if (trim_ws(kind).empty()) add_val_issue(errors, "INVALID_RELATION_KIND", p, "Tipo de relação vazio");
                if (!all_ids.contains(src)) {
                    add_val_issue(errors, "UNKNOWN_RELATION_SOURCE", p,
                                  std::format("Origem '{}' não declarada", src));
                }
                if (!all_ids.contains(tgt)) {
                    add_val_issue(errors, "UNKNOWN_RELATION_TARGET", p,
                                  std::format("Destino '{}' não declarado", tgt));
                }
                if (origin != "explicit" && origin != "inferred") {
                    add_val_issue(errors, "INVALID_RELATION_ORIGIN", p,
                                  "Relação exige origin 'explicit' ou 'inferred'");
                }
                json::Object ro = r.as_object() ? *r.as_object() : json::Object{};
                ro.insert_or_assign("evidences", json::Value{resolve_evidences(r.find("evidences"), p, true)});
                resolved_relations.push_back(json::Value{std::move(ro)});
            }
        }
    }

    // Validate limitations
    json::Array resolved_lims;
    const auto* lim_arr = doc.find("limitations") ? doc.find("limitations")->as_array() : nullptr;
    if (!lim_arr) {
        add_val_issue(errors, "MISSING_LIMITATIONS", "$.limitations", "Campo obrigatório 'limitations' deve ser um array");
    } else {
        for (std::size_t i = 0; i < lim_arr->size(); ++i) {
            const auto& l = (*lim_arr)[i];
            const std::string p = std::format("$.limitations[{}]", i);
            const std::string id = std::string(l.get_string("id").value_or(""));
            const std::string desc = std::string(l.get_string("description").value_or(""));
            if (!is_safe_id(id)) {
                add_val_issue(errors, "INVALID_ID", p, "ID de limitação inválido");
            } else if (!all_ids.insert(id).second) {
                add_val_issue(errors, "DUPLICATE_ID", p, std::format("ID duplicado '{}'", id));
            }
            if (trim_ws(desc).empty()) {
                add_val_issue(errors, "EMPTY_LIMITATION", p, "Descrição de limitação vazia");
            }
            resolved_lims.push_back(l);
        }
    }

    json::Object resolved_doc = doc.as_object() ? *doc.as_object() : json::Object{};
    resolved_doc.insert_or_assign("assertions", json::Value{std::move(resolved_assertions)});
    resolved_doc.insert_or_assign("findings", json::Value{std::move(resolved_findings)});
    resolved_doc.insert_or_assign("relations", json::Value{std::move(resolved_relations)});
    resolved_doc.insert_or_assign("open_questions", json::Value{std::move(resolved_oqs)});
    resolved_doc.insert_or_assign("limitations", json::Value{std::move(resolved_lims)});

    out.emplace("valid", errors.empty());
    out.emplace("errors", json::Value{std::move(errors)});
    out.emplace("warnings", json::Value{std::move(warnings)});
    out.emplace("resolved_analysis", json::Value{std::move(resolved_doc)});
    return json::Value{std::move(out)};
}

json::Value compile_analysis_to_rrsk_ops(
    const json::Value& validated_analysis,
    const json::Value& request_meta,
    std::string_view raw_response_json) {
    const auto* doc_ptr = validated_analysis.find("resolved_analysis");
    const auto& doc = doc_ptr ? *doc_ptr : validated_analysis;

    const std::string req_id = std::string(request_meta.get_string("request_id").value_or(""));
    const std::string resp_id = std::string(doc.get_string("response_id").value_or("resp"));
    const std::string tag = make_short_tag(req_id, resp_id);
    const std::string env_space = std::format("env_{}", tag);
    const std::string mat_resp_id = std::format("mat_resp_{}", tag);
    const std::string an_space = std::format("an_{}", tag);
    const std::string prefix = std::format("r_{}_", tag);
    const std::string resp_sha = crypto::sha256_hex(raw_response_json);
    const std::string now_ts = current_utc_iso8601();

    const auto* elab = doc.find("elaborator");
    const std::string elab_name = elab ? std::string(elab->get_string("name").value_or("external")) : "external";
    const std::string elab_model = elab ? std::string(elab->get_string("model").value_or("unknown")) : "unknown";
    const std::string manifest_sha = std::string(request_meta.get_string("manifest_sha256").value_or(""));
    const std::string mode = std::string(request_meta.get_string("mode").value_or("individual"));
    const std::string objective = std::string(request_meta.get_string("objective").value_or(""));

    std::vector<std::string> constituent_states;
    std::vector<std::string> source_record_ids;
    std::vector<std::string> prior_spaces;
    std::map<std::string, std::string> source_mat_by_record;

    if (const auto* fsrcs = request_meta.find("sources"); fsrcs && fsrcs->as_array()) {
        for (const auto& fs : *fsrcs->as_array()) {
            const std::string rid = std::string(fs.get_string("record_id").value_or(""));
            const std::string stid = std::string(fs.get_string("state_id").value_or(""));
            const std::string mid = std::string(fs.get_string("materiality_id").value_or(""));
            if (!rid.empty()) {
                source_record_ids.push_back(rid);
                source_mat_by_record.emplace(rid, mid);
            }
            if (!stid.empty()) constituent_states.push_back(stid);
        }
    }
    if (const auto* priors = request_meta.find("prior_analyses"); priors && priors->as_array()) {
        for (const auto& pa : *priors->as_array()) {
            const std::string stid = std::string(pa.get_string("state_id").value_or(""));
            const std::string spid = std::string(pa.get_string("space_id").value_or(""));
            if (!spid.empty()) prior_spaces.push_back(spid);
            if (!stid.empty()) constituent_states.push_back(stid);
        }
    }
    constituent_states.push_back(std::format("{}@r1", env_space));

    auto make_prov = [&](const std::vector<std::string>& mat_ids,
                         std::string method,
                         json::Object extra_meta = {}) -> json::Value {
        json::Array mids;
        for (const auto& m : mat_ids) mids.emplace_back(m);
        extra_meta.emplace("authorization_status", "pending");
        extra_meta.emplace("elaborator_model", elab_model);
        extra_meta.emplace("request_id", req_id);
        extra_meta.emplace("response_id", resp_id);

        json::Object p;
        p.emplace("materiality_ids", json::Value{std::move(mids)});
        p.emplace("method", std::move(method));
        p.emplace("elaborated_by", elab_name);
        p.emplace("authorized_by", "");
        p.emplace("rationale_ref", std::format("urn:sha256:{}", resp_sha));
        p.emplace("timestamp", now_ts);
        p.emplace("metadata", json::Value{std::move(extra_meta)});
        return json::Value{std::move(p)};
    };

    auto make_op = [](std::string op_name, json::Object params) -> json::Value {
        json::Object o;
        o.emplace("contract", "rrsk/0.1");
        o.emplace("op", std::move(op_name));
        o.emplace("params", json::Value{std::move(params)});
        return json::Value{std::move(o)};
    };

    json::Array ops;

    // 1) Derived envelope space + materiality holding exact rrsw-analysis/0.1 response
    {
        json::Object sm;
        sm.emplace("rrsw_role", "analysis_envelope");
        sm.emplace("request_id", req_id);
        sm.emplace("response_id", resp_id);
        json::Object p;
        p.emplace("space_id", env_space);
        p.emplace("metadata", json::Value{std::move(sm)});
        p.emplace("provenance", make_prov({}, "recepcao_analise_externa"));
        ops.push_back(make_op("create_space", std::move(p)));
    }
    {
        json::Object mm;
        mm.emplace("rrsw_role", "external_analysis_response");
        mm.emplace("protocol", "rrsw-analysis/0.1");
        mm.emplace("request_id", req_id);
        mm.emplace("response_id", resp_id);
        mm.emplace("manifest_sha256", manifest_sha);
        mm.emplace("elaborator_name", elab_name);
        mm.emplace("elaborator_model", elab_model);
        mm.emplace("sha256", resp_sha);
        mm.emplace("size_bytes", std::to_string(raw_response_json.size()));
        json::Object p;
        p.emplace("space_id", env_space);
        p.emplace("id", mat_resp_id);
        p.emplace("kind", "resposta_analise_externa");
        p.emplace("locator", std::format("urn:sha256:{}", resp_sha));
        p.emplace("digest", resp_sha);
        p.emplace("metadata", json::Value{std::move(mm)});
        p.emplace("provenance", make_prov({}, "registro_analise_externa"));
        ops.push_back(make_op("register_materiality", std::move(p)));
    }

    // 2) Compose target analysis space from frozen sources, prior analyses, and derived response
    {
        json::Array cids;
        for (const auto& cs : constituent_states) cids.emplace_back(cs);

        std::string cov_summary;
        if (const auto* cov = doc.find("coverage"); cov && cov->as_array()) {
            for (std::size_t i = 0; i < cov->as_array()->size(); ++i) {
                const auto& c = (*cov->as_array())[i];
                if (i > 0) cov_summary += "; ";
                cov_summary += std::format("{}:{}",
                                           c.get_string("record_id").value_or(""),
                                           c.get_string("status").value_or(""));
            }
        }

        json::Object am;
        am.emplace("rrsw_role", "analysis_space");
        am.emplace("request_id", req_id);
        am.emplace("response_id", resp_id);
        am.emplace("mode", mode);
        am.emplace("objective", objective);
        am.emplace("manifest_sha256", manifest_sha);
        am.emplace("elaborator_name", elab_name);
        am.emplace("elaborator_model", elab_model);
        am.emplace("source_record_ids", join_csv(source_record_ids));
        am.emplace("prior_analysis_spaces", join_csv(prior_spaces));
        am.emplace("coverage_summary", cov_summary);
        am.emplace("response_materiality_id", mat_resp_id);

        json::Object p;
        p.emplace("new_space_id", an_space);
        p.emplace("constituent_state_ids", json::Value{std::move(cids)});
        p.emplace("metadata", json::Value{std::move(am)});
        p.emplace("provenance", make_prov({}, "composicao_investigacao_externa"));
        ops.push_back(make_op("compose_spaces", std::move(p)));
    }

    auto append_evidence_anchors = [&](const std::string& target_res_id, const json::Array* ev_arr) {
        if (!ev_arr) return;
        for (std::size_t k = 0; k < ev_arr->size(); ++k) {
            const auto& ev = (*ev_arr)[k];
            const std::string rid = std::string(ev.get_string("record_id").value_or(""));
            const std::string sha = std::string(ev.get_string("sha256").value_or(""));
            const std::string quote = std::string(ev.get_string("quote").value_or(""));
            const auto bstart = ev.get_int("utf8_byte_start").value_or(0);
            const auto bend = ev.get_int("utf8_byte_end_exclusive").value_or(0);
            const auto occ = ev.get_int("occurrence").value_or(1);
            const std::string mat_id = source_mat_by_record.contains(rid)
                                           ? source_mat_by_record.at(rid)
                                           : mat_resp_id;

            json::Object pm;
            pm.emplace("record_id", rid);
            pm.emplace("source_sha256", sha);
            pm.emplace("evidence_quote", quote);
            pm.emplace("utf8_byte_start", std::to_string(bstart));
            pm.emplace("utf8_byte_end_exclusive", std::to_string(bend));
            pm.emplace("occurrence", std::to_string(occ));

            json::Object dm;
            dm.emplace("record_id", rid);
            dm.emplace("utf8_byte_start", std::to_string(bstart));
            dm.emplace("utf8_byte_end_exclusive", std::to_string(bend));

            json::Object cp;
            cp.emplace("space_id", an_space);
            cp.emplace("id", std::format("{}_ev{}", target_res_id, k + 1));
            cp.emplace("target_id", target_res_id);
            cp.emplace("dimension", "evidence_anchor");
            cp.emplace("value", quote);
            cp.emplace("metadata", json::Value{std::move(dm)});
            cp.emplace("provenance", make_prov({mat_id}, "ancoragem_evidencia", std::move(pm)));
            ops.push_back(make_op("characterize", std::move(cp)));
        }
    };

    auto set_meta_if_nonempty = [](json::Object& m, std::string key, std::string_view val) {
        if (!val.empty()) m.insert_or_assign(std::move(key), json::Value{std::string(val)});
    };
    auto set_meta_csv = [&](json::Object& m, const std::string& key, const json::Value* arr_val) {
        if (!arr_val || !arr_val->as_array() || arr_val->as_array()->empty()) return;
        std::vector<std::string> items;
        for (const auto& v : *arr_val->as_array()) {
            if (const auto s = v.as_string(); s && !s->empty()) items.emplace_back(*s);
        }
        set_meta_if_nonempty(m, key, join_csv(items));
    };

    // 3) Assertions (scalar fields preserved losslessly in identity.metadata; 1 evidence_anchor per quote)
    if (const auto* asserts = doc.find("assertions"); asserts && asserts->as_array()) {
        for (const auto& a : *asserts->as_array()) {
            const std::string raw_id = std::string(a.get_string("id").value_or(""));
            const std::string res_id = prefix + raw_id;
            const std::string kind = std::string(a.get_string("kind").value_or(""));
            const std::string content = std::string(a.get_string("content").value_or(""));
            const std::string ep_cls = std::string(a.get_string("epistemic_class").value_or(""));
            const std::string temp = std::string(a.get_string("temporality").value_or(""));
            const std::string notes = std::string(a.get_string("notes").value_or(""));

            std::vector<std::string> mat_ids;
            std::set<std::string> seen_mats;
            std::vector<std::string> src_rids;
            std::set<std::string> seen_rids;
            const auto* ev_arr = a.find("evidences") ? a.find("evidences")->as_array() : nullptr;
            if (ev_arr) {
                for (const auto& ev : *ev_arr) {
                    const std::string rid = std::string(ev.get_string("record_id").value_or(""));
                    if (seen_rids.insert(rid).second) src_rids.push_back(rid);
                    if (source_mat_by_record.contains(rid)) {
                        const auto& mid = source_mat_by_record.at(rid);
                        if (seen_mats.insert(mid).second) mat_ids.push_back(mid);
                    }
                }
            }
            if (mat_ids.empty()) mat_ids.push_back(mat_resp_id);

            json::Object im;
            im.emplace("rrsw_item_type", "assertion");
            im.emplace("local_id", raw_id);
            im.emplace("assertion_kind", kind);
            im.emplace("epistemic_class", ep_cls);
            im.emplace("label", std::format("[{}] {}", ep_cls, short_label(content, 48)));
            im.emplace("content", content);
            im.emplace("source_record_ids", join_csv(src_rids));
            im.emplace("evidence_count", std::to_string(ev_arr ? ev_arr->size() : 0));
            set_meta_if_nonempty(im, "temporality", temp);
            set_meta_if_nonempty(im, "notes", notes);
            set_meta_csv(im, "subjects", a.find("subjects"));
            set_meta_csv(im, "objects", a.find("objects"));

            json::Object ip;
            ip.emplace("space_id", an_space);
            ip.emplace("id", res_id);
            ip.emplace("metadata", json::Value{std::move(im)});
            ip.emplace("provenance", make_prov(mat_ids, "elaboracao_externa_afirmacao"));
            ops.push_back(make_op("constitute_identity", std::move(ip)));

            append_evidence_anchors(res_id, ev_arr);
        }
    }

    // 4) Findings (ACTR / Eureka candidates)
    if (const auto* findings = doc.find("findings"); findings && findings->as_array()) {
        for (const auto& f : *findings->as_array()) {
            const std::string raw_id = std::string(f.get_string("id").value_or(""));
            const std::string res_id = prefix + raw_id;
            const std::string title = std::string(f.get_string("title").value_or(""));
            const std::string fkind = std::string(f.get_string("kind").value_or(""));

            std::vector<std::string> mat_ids{mat_resp_id};
            const auto* ev_arr = f.find("evidences") ? f.find("evidences")->as_array() : nullptr;
            if (ev_arr) {
                for (const auto& ev : *ev_arr) {
                    const std::string rid = std::string(ev.get_string("record_id").value_or(""));
                    if (source_mat_by_record.contains(rid)) {
                        const auto& mid = source_mat_by_record.at(rid);
                        if (std::find(mat_ids.begin(), mat_ids.end(), mid) == mat_ids.end()) {
                            mat_ids.push_back(mid);
                        }
                    }
                }
            }

            json::Object fm;
            fm.emplace("rrsw_item_type", "finding");
            fm.emplace("local_id", raw_id);
            fm.emplace("finding_kind", fkind);
            set_meta_if_nonempty(fm, "label", title);
            set_meta_if_nonempty(fm, "antecedent_state", f.get_string("antecedent_state").value_or(""));
            set_meta_if_nonempty(fm, "process", f.get_string("process").value_or(""));
            set_meta_if_nonempty(fm, "resulting_state", f.get_string("resulting_state").value_or(""));
            set_meta_if_nonempty(fm, "conditions", f.get_string("conditions").value_or(""));
            set_meta_if_nonempty(fm, "triggers", f.get_string("triggers").value_or(""));
            set_meta_if_nonempty(fm, "mechanisms", f.get_string("mechanisms").value_or(""));
            set_meta_if_nonempty(fm, "alternative_explanations", f.get_string("alternative_explanations").value_or(""));
            set_meta_if_nonempty(fm, "support_summary", f.get_string("support_summary").value_or(""));
            set_meta_if_nonempty(fm, "gaps", f.get_string("gaps").value_or(""));

            json::Object fp;
            fp.emplace("space_id", an_space);
            fp.emplace("id", res_id);
            fp.emplace("metadata", json::Value{std::move(fm)});
            fp.emplace("provenance", make_prov(mat_ids, "elaboracao_externa_achado"));
            ops.push_back(make_op("constitute_identity", std::move(fp)));

            append_evidence_anchors(res_id, ev_arr);

            if (const auto* aids = f.find("assertion_ids"); aids && aids->as_array()) {
                for (std::size_t k = 0; k < aids->as_array()->size(); ++k) {
                    const std::string aid = std::string((*aids->as_array())[k].as_string().value_or(""));
                    if (aid.empty()) continue;
                    json::Object rp;
                    rp.emplace("space_id", an_space);
                    rp.emplace("id", std::format("{}_sup{}", res_id, k + 1));
                    rp.emplace("kind", "supported_by");
                    rp.emplace("source_id", res_id);
                    rp.emplace("target_id", prefix + aid);
                    json::Object rm;
                    rm.emplace("relation_origin", "inferred");
                    rp.emplace("metadata", json::Value{std::move(rm)});
                    rp.emplace("provenance", make_prov(mat_ids, "vinculo_achado_afirmacao"));
                    ops.push_back(make_op("relate", std::move(rp)));
                }
            }
        }
    }

    // 5) Relations (explicit vs inferred)
    if (const auto* rels = doc.find("relations"); rels && rels->as_array()) {
        for (const auto& r : *rels->as_array()) {
            const std::string raw_id = std::string(r.get_string("id").value_or(""));
            const std::string res_id = prefix + raw_id;
            const std::string origin = std::string(r.get_string("origin").value_or("inferred"));

            std::vector<std::string> mat_ids;
            const auto* ev_arr = r.find("evidences") ? r.find("evidences")->as_array() : nullptr;
            if (ev_arr) {
                for (const auto& ev : *ev_arr) {
                    const std::string rid = std::string(ev.get_string("record_id").value_or(""));
                    if (source_mat_by_record.contains(rid)) {
                        const auto& mid = source_mat_by_record.at(rid);
                        if (std::find(mat_ids.begin(), mat_ids.end(), mid) == mat_ids.end()) {
                            mat_ids.push_back(mid);
                        }
                    }
                }
            }
            if (mat_ids.empty()) mat_ids.push_back(mat_resp_id);

            json::Object rm;
            rm.emplace("local_id", raw_id);
            rm.emplace("relation_origin", origin);
            if (const auto notes = r.get_string("notes"); notes && !notes->empty()) {
                rm.emplace("notes", std::string(*notes));
            }
            json::Object rp;
            rp.emplace("space_id", an_space);
            rp.emplace("id", res_id);
            rp.emplace("kind", std::string(r.get_string("kind").value_or("relates_to")));
            rp.emplace("source_id", prefix + std::string(r.get_string("source_id").value_or("")));
            rp.emplace("target_id", prefix + std::string(r.get_string("target_id").value_or("")));
            rp.emplace("metadata", json::Value{std::move(rm)});
            rp.emplace("provenance", make_prov(mat_ids, "elaboracao_externa_relacao"));
            ops.push_back(make_op("relate", std::move(rp)));
            append_evidence_anchors(res_id, ev_arr);
        }
    }

    // 6) Open Questions (kept distinct from factual assertions)
    if (const auto* oqs = doc.find("open_questions"); oqs && oqs->as_array()) {
        for (const auto& q : *oqs->as_array()) {
            const std::string raw_id = std::string(q.get_string("id").value_or(""));
            const std::string res_id = prefix + raw_id;
            const std::string qtxt = std::string(q.get_string("question").value_or(""));
            const std::string rat = std::string(q.get_string("rationale").value_or(""));

            std::vector<std::string> mat_ids{mat_resp_id};
            const auto* ev_arr = q.find("evidences") ? q.find("evidences")->as_array() : nullptr;
            if (ev_arr) {
                for (const auto& ev : *ev_arr) {
                    const std::string rid = std::string(ev.get_string("record_id").value_or(""));
                    if (source_mat_by_record.contains(rid)) {
                        const auto& mid = source_mat_by_record.at(rid);
                        if (std::find(mat_ids.begin(), mat_ids.end(), mid) == mat_ids.end()) {
                            mat_ids.push_back(mid);
                        }
                    }
                }
            }

            json::Object qm;
            qm.emplace("rrsw_item_type", "open_question");
            qm.emplace("local_id", raw_id);
            qm.emplace("epistemic_class", "open_question");
            qm.emplace("label", std::format("[questão] {}", short_label(qtxt, 48)));
            set_meta_if_nonempty(qm, "question", qtxt);
            set_meta_if_nonempty(qm, "rationale", rat);
            set_meta_csv(qm, "related_ids", q.find("related_ids"));

            json::Object qp;
            qp.emplace("space_id", an_space);
            qp.emplace("id", res_id);
            qp.emplace("metadata", json::Value{std::move(qm)});
            qp.emplace("provenance", make_prov(mat_ids, "elaboracao_externa_questao"));
            ops.push_back(make_op("constitute_identity", std::move(qp)));

            append_evidence_anchors(res_id, ev_arr);
        }
    }

    // 7) Limitations
    if (const auto* lims = doc.find("limitations"); lims && lims->as_array()) {
        for (const auto& l : *lims->as_array()) {
            const std::string raw_id = std::string(l.get_string("id").value_or(""));
            const std::string res_id = prefix + raw_id;
            const std::string desc = std::string(l.get_string("description").value_or(""));
            const std::string scope = std::string(l.get_string("scope").value_or(""));

            json::Object lm;
            lm.emplace("rrsw_item_type", "limitation");
            lm.emplace("local_id", raw_id);
            lm.emplace("label", std::format("[limitação] {}", short_label(desc, 48)));
            set_meta_if_nonempty(lm, "description", desc);
            set_meta_if_nonempty(lm, "scope", scope);

            json::Object lp;
            lp.emplace("space_id", an_space);
            lp.emplace("id", res_id);
            lp.emplace("metadata", json::Value{std::move(lm)});
            lp.emplace("provenance", make_prov({mat_resp_id}, "elaboracao_externa_limitacao"));
            ops.push_back(make_op("constitute_identity", std::move(lp)));
        }
    }

    // 8) Context enclosing scope
    {
        json::Array members;
        if (const auto* asserts = doc.find("assertions"); asserts && asserts->as_array()) {
            for (const auto& a : *asserts->as_array()) {
                members.emplace_back(prefix + std::string(a.get_string("id").value_or("")));
            }
        }
        if (const auto* findings = doc.find("findings"); findings && findings->as_array()) {
            for (const auto& f : *findings->as_array()) {
                members.emplace_back(prefix + std::string(f.get_string("id").value_or("")));
            }
        }
        json::Object cm;
        cm.emplace("request_id", req_id);
        cm.emplace("response_id", resp_id);
        cm.emplace("mode", mode);
        json::Object cp;
        cp.emplace("space_id", an_space);
        cp.emplace("id", std::format("ctx_{}_scope", tag));
        cp.emplace("kind", "analysis_scope");
        cp.emplace("member_ids", json::Value{std::move(members)});
        cp.emplace("metadata", json::Value{std::move(cm)});
        cp.emplace("provenance", make_prov({mat_resp_id}, "contexto_analise_externa"));
        ops.push_back(make_op("define_context", std::move(cp)));
    }

    return json::Value{std::move(ops)};
}

ResearchStore::ResearchStore(std::filesystem::path base_dir)
    : requests_dir_(std::move(base_dir) / "requests") {}

http::HttpResponse ResearchStore::list_transcripts(
    upstream::UpstreamClient& upstream_client, const http::ParsedUrl& upstream) const {
    auto space_ids = fetch_rrsk_space_ids(upstream_client, upstream);
    if (!space_ids) return space_ids.error();

    json::Array transcripts;
    json::Array analyses;
    std::map<std::string, std::vector<json::Value>> linked_analyses_by_tr_space;

    std::vector<std::string> tr_spaces;
    std::vector<std::string> an_spaces;
    for (const auto& sid : *space_ids) {
        if (sid.starts_with("tr_")) tr_spaces.push_back(sid);
        else if (sid.starts_with("an_")) an_spaces.push_back(sid);
    }

    for (const auto& aid : an_spaces) {
        auto st = fetch_rrsk_space_state(upstream_client, upstream, aid);
        if (!st) continue;
        const auto* smeta = st->find("metadata");
        if (!smeta || smeta->get_string("rrsw_role") != "analysis_space") continue;

        json::Object a_item;
        a_item.emplace("space_id", aid);
        a_item.emplace("state_id", std::string(st->get_string("state_id").value_or("")));
        a_item.emplace("state_digest", std::string(st->get_string("state_digest").value_or("")));
        a_item.emplace("request_id", std::string(smeta->get_string("request_id").value_or("")));
        a_item.emplace("response_id", std::string(smeta->get_string("response_id").value_or("")));
        a_item.emplace("mode", std::string(smeta->get_string("mode").value_or("")));
        a_item.emplace("objective", std::string(smeta->get_string("objective").value_or("")));
        a_item.emplace("elaborator_name", std::string(smeta->get_string("elaborator_name").value_or("")));
        a_item.emplace("source_record_ids", std::string(smeta->get_string("source_record_ids").value_or("")));
        a_item.emplace("coverage_summary", std::string(smeta->get_string("coverage_summary").value_or("")));

        if (const auto* cons = st->find("constituent_states"); cons && cons->as_array()) {
            for (const auto& cv : *cons->as_array()) {
                if (const auto csv = cv.as_string()) {
                    const auto at = csv->find('@');
                    const std::string origin = std::string(at == std::string_view::npos ? *csv : csv->substr(0, at));
                    if (origin.starts_with("tr_")) {
                        linked_analyses_by_tr_space[origin].push_back(json::Value{a_item});
                    }
                }
            }
        }
        analyses.push_back(json::Value{std::move(a_item)});
    }

    for (const auto& tid : tr_spaces) {
        auto st = fetch_rrsk_space_state(upstream_client, upstream, tid);
        if (!st) continue;
        const auto* smeta = st->find("metadata");
        if (!smeta || smeta->get_string("rrsw_role") != "primary_transcript") continue;

        json::Object item = build_transcript_summary_from_state(*st);
        const auto lit = linked_analyses_by_tr_space.find(tid);
        json::Array linked = (lit != linked_analyses_by_tr_space.end()) ? lit->second : json::Array{};
        item.emplace("analysis_count", static_cast<std::int64_t>(linked.size()));
        item.emplace("analyses", json::Value{std::move(linked)});
        transcripts.push_back(json::Value{std::move(item)});
    }

    std::sort(transcripts.begin(), transcripts.end(), [](const json::Value& a, const json::Value& b) {
        const auto ra = a.get_string("registered_at").value_or("");
        const auto rb = b.get_string("registered_at").value_or("");
        if (ra != rb) return ra > rb;
        return a.get_string("record_id").value_or("") < b.get_string("record_id").value_or("");
    });

    json::Object out;
    out.emplace("ok", true);
    out.emplace("transcripts", json::Value{std::move(transcripts)});
    out.emplace("analyses", json::Value{std::move(analyses)});
    return json_response(json::Value{std::move(out)});
}

http::HttpResponse ResearchStore::get_transcript(
    std::string_view record_id,
    upstream::UpstreamClient& upstream_client,
    const http::ParsedUrl& upstream) const {
    if (!is_safe_id(record_id)) {
        return http::json_error_response(400, "Bad Request", "INVALID_RECORD_ID", "Malformed record_id");
    }
    const std::string space_id = std::format("tr_{}", record_id);
    auto st = fetch_rrsk_space_state(upstream_client, upstream, space_id);
    if (!st) return st.error();

    json::Object summary = build_transcript_summary_from_state(*st);
    std::string text_utf8;
    if (const auto* mats = st->find("materialities"); mats && mats->as_array() && !mats->as_array()->empty()) {
        const auto& m = mats->as_array()->front();
        if (const auto* mmeta = m.find("metadata")) {
            text_utf8 = std::string(mmeta->get_string("text_utf8").value_or(""));
        }
        if (const auto* prov = m.find("provenance")) {
            summary.emplace("provenance", *prov);
        }
    }

    // Collect linked analyses from RRS-K
    json::Array linked;
    if (auto space_ids = fetch_rrsk_space_ids(upstream_client, upstream)) {
        for (const auto& aid : *space_ids) {
            if (!aid.starts_with("an_")) continue;
            auto ast = fetch_rrsk_space_state(upstream_client, upstream, aid);
            if (!ast) continue;
            if (const auto* cons = ast->find("constituent_states"); cons && cons->as_array()) {
                for (const auto& cv : *cons->as_array()) {
                    const auto csv = cv.as_string().value_or("");
                    if (csv == space_id || csv.starts_with(space_id + "@")) {
                        json::Object ao;
                        ao.emplace("space_id", aid);
                        ao.emplace("state_id", std::string(ast->get_string("state_id").value_or("")));
                        if (const auto* am = ast->find("metadata")) {
                            ao.emplace("mode", std::string(am->get_string("mode").value_or("")));
                            ao.emplace("objective", std::string(am->get_string("objective").value_or("")));
                            ao.emplace("elaborator_name", std::string(am->get_string("elaborator_name").value_or("")));
                        }
                        linked.push_back(json::Value{std::move(ao)});
                        break;
                    }
                }
            }
        }
    }

    json::Object out;
    out.emplace("ok", true);
    out.emplace("transcript", json::Value{std::move(summary)});
    out.emplace("text_utf8", std::move(text_utf8));
    out.emplace("linked_analyses", json::Value{std::move(linked)});
    return json_response(json::Value{std::move(out)});
}

http::HttpResponse ResearchStore::register_transcript(
    std::string_view body_json,
    const identity::ActorContext& actor,
    const std::filesystem::path& rrsk_bin,
    upstream::UpstreamClient& upstream_client,
    const http::ParsedUrl& upstream) {
    const auto parsed = json::parse(body_json);
    if (!parsed || !parsed->is_object()) {
        return http::json_error_response(400, "Bad Request", "INVALID_JSON", "Body must be a JSON object");
    }

    const std::string raw_fname = std::string(
        parsed->get_string("filename").value_or(parsed->get_string("original_filename").value_or("")));
    const std::string filename = std::filesystem::path(raw_fname).filename().string();
    if (filename.empty() || !to_lower_ascii(filename).ends_with(".txt")) {
        return http::json_error_response(
            415, "Unsupported Media Type", "UNSUPPORTED_MEDIA_FORMAT",
            "Formato não suportado: envie arquivo .txt UTF-8");
    }

    const auto text_opt = parsed->get_string("text_utf8");
    if (!text_opt || text_opt->empty()) {
        return http::json_error_response(
            400, "Bad Request", "EMPTY_TRANSCRIPT", "Transcrição vazia");
    }
    if (text_opt->size() > kMaxTranscriptBytes) {
        return http::json_error_response(
            413, "Payload Too Large", "TRANSCRIPT_TOO_LARGE",
            std::format("Transcrição excede o limite de {} bytes", kMaxTranscriptBytes));
    }
    if (!ingest::is_valid_utf8(*text_opt)) {
        return http::json_error_response(
            422, "Unprocessable Entity", "INVALID_UTF8_ENCODING",
            "Arquivo não contém UTF-8 válido (ou contém bytes NUL)");
    }

    const auto declared_reg_by = parsed->get_string("registered_by").value_or("");
    const auto resolved_reg = actor.resolve_actor(declared_reg_by, "registered_by");
    if (!resolved_reg) {
        return http::json_error_response(
            403, "Forbidden", "IDENTITY_MISMATCH", resolved_reg.error());
    }
    const std::string registered_by = std::string(trim_ws(*resolved_reg));
    if (registered_by.empty()) {
        return http::json_error_response(
            400, "Bad Request", "MISSING_AGENT", "Campo obrigatório 'registered_by' ausente ou vazio");
    }

    const std::string sha = crypto::sha256_hex(*text_opt);
    const bool allow_dup = parsed->get_bool("allow_duplicate_acquisition").value_or(false);
    const std::string dup_just = std::string(trim_ws(parsed->get_string("duplicate_justification").value_or("")));
    const std::string derived_from = std::string(trim_ws(parsed->get_string("derived_from_record_id").value_or("")));
    const std::string requested_id = std::string(trim_ws(parsed->get_string("record_id").value_or("")));

    auto existing_spaces = fetch_rrsk_space_ids(upstream_client, upstream);
    if (!existing_spaces) return existing_spaces.error();

    std::set<std::string> existing_set(existing_spaces->begin(), existing_spaces->end());
    std::string dup_existing_rec;
    std::string dup_existing_space;

    for (const auto& sid : *existing_spaces) {
        if (!sid.starts_with("tr_")) continue;
        auto st = fetch_rrsk_space_state(upstream_client, upstream, sid);
        if (!st) continue;
        const auto sum = build_transcript_summary_from_state(*st);
        const auto esha = obj_str(sum, "sha256");
        if (esha == sha) {
            if (dup_existing_rec.empty()) {
                const auto rec = obj_str(sum, "record_id");
                dup_existing_rec = rec.empty() ? sid.substr(3) : std::string(rec);
                dup_existing_space = sid;
            }
        }
    }

    if (!dup_existing_rec.empty()) {
        if (!allow_dup) {
            json::Object err_obj;
            err_obj.emplace("code", "DUPLICATE_TRANSCRIPT_HASH");
            err_obj.emplace("message",
                            std::format("Transcrição idêntica (SHA-256 {}) já registrada em '{}'. Use justificativa explícita para registrar outra ocorrência de aquisição.",
                                        sha.substr(0, 12), dup_existing_rec));
            json::Object res;
            res.emplace("ok", false);
            res.emplace("error", json::Value{std::move(err_obj)});
            res.emplace("existing_record_id", dup_existing_rec);
            res.emplace("existing_space_id", dup_existing_space);
            res.emplace("sha256", sha);
            return json_response(json::Value{std::move(res)}, 409, "Conflict");
        }
        if (dup_just.empty()) {
            return http::json_error_response(
                400, "Bad Request", "DUPLICATE_JUSTIFICATION_REQUIRED",
                "Nova ocorrência de arquivo idêntico exige 'duplicate_justification' não vazia");
        }
    }

    if (!derived_from.empty()) {
        if (!is_safe_id(derived_from) || !existing_set.contains(std::format("tr_{}", derived_from))) {
            return http::json_error_response(
                404, "Not Found", "DERIVED_SOURCE_NOT_FOUND",
                std::format("Transcrição de origem '{}' não encontrada para derivação", derived_from));
        }
    }

    std::string record_id;
    if (!requested_id.empty()) {
        if (!is_safe_id(requested_id)) {
            return http::json_error_response(400, "Bad Request", "INVALID_RECORD_ID", "Malformed record_id");
        }
        if (existing_set.contains(std::format("tr_{}", requested_id))) {
            return http::json_error_response(
                409, "Conflict", "RECORD_ID_EXISTS", std::format("record_id '{}' já existe", requested_id));
        }
        record_id = requested_id;
    } else {
        const std::string base = std::format("tr-{}", sha.substr(0, 8));
        record_id = base;
        for (int s = 2; existing_set.contains(std::format("tr_{}", record_id)); ++s) {
            record_id = std::format("{}-{}", base, s);
        }
    }

    const std::string space_id = std::format("tr_{}", record_id);
    const std::string mat_id = std::format("mat_tr_{}", record_id);
    const std::string now_ts = current_utc_iso8601();

    json::Object space_meta;
    space_meta.emplace("rrsw_role", "primary_transcript");
    space_meta.emplace("record_id", record_id);
    space_meta.emplace("original_filename", filename);
    space_meta.emplace("sha256", sha);
    actor.identity.stamp_string_metadata(space_meta, actor.mode, actor.session_token_enabled);

    json::Object mat_meta;
    mat_meta.emplace("rrsw_role", "primary_transcript");
    mat_meta.emplace("record_id", record_id);
    mat_meta.emplace("original_filename", filename);
    mat_meta.emplace("sha256", sha);
    mat_meta.emplace("digest_algorithm", "SHA-256");
    mat_meta.emplace("encoding", "UTF-8");
    mat_meta.emplace("size_bytes", std::to_string(text_opt->size()));
    mat_meta.emplace("registered_at", now_ts);
    mat_meta.emplace("registered_by", registered_by);
    mat_meta.emplace("text_utf8", std::string(*text_opt));
    mat_meta.emplace("factual_endorsement", "false (primary_record_only)");

    if (!dup_existing_rec.empty()) {
        mat_meta.emplace("duplicate_of_record_id", dup_existing_rec);
        mat_meta.emplace("duplicate_justification", dup_just);
    }
    if (!derived_from.empty()) {
        mat_meta.emplace("derived_from_record_id", derived_from);
    }

    if (const auto* req_meta = parsed->find("metadata"); req_meta && req_meta->as_object()) {
        for (const auto& [k, v] : *req_meta->as_object()) {
            if (k == "text_utf8" || k == "sha256" || k == "record_id" || k == "rrsw_role" ||
                k == "registered_by" || k == "registered_at" || k == "os_user" || k == "os_uid" ||
                k == "os_host" || k == "os_account" || k == "os_display_name" ||
                k == "identity_source" || k == "identity_mode" || k == "session_auth") {
                continue;
            }
            if (const auto sv = v.as_string()) {
                mat_meta.insert_or_assign(k, std::string(*sv));
            } else if (const auto bv = v.as_bool()) {
                mat_meta.insert_or_assign(k, *bv ? "true" : "false");
            } else if (const auto iv = v.as_int()) {
                mat_meta.insert_or_assign(k, std::to_string(*iv));
            }
        }
    }
    actor.identity.stamp_string_metadata(mat_meta, actor.mode, actor.session_token_enabled);
    if (const auto top_auth = parsed->get_string("usage_authorization");
        top_auth.has_value() && !trim_ws(*top_auth).empty()) {
        mat_meta.insert_or_assign("usage_authorization", std::string(trim_ws(*top_auth)));
    }
    if (!mat_meta.contains("usage_authorization") || mat_meta.at("usage_authorization").as_string()->empty()) {
        mat_meta.emplace("usage_authorization", "authorized_for_analysis");
    }
    const std::string usage_auth_val = std::string(*mat_meta.at("usage_authorization").as_string());
    if (usage_auth_val != "authorized_for_analysis" && usage_auth_val != "restricted_no_external") {
        return http::json_error_response(
            400, "Bad Request", "INVALID_USAGE_AUTHORIZATION",
            "usage_authorization deve ser 'authorized_for_analysis' ou 'restricted_no_external'");
    }

    auto make_prov = [&](std::string method) {
        json::Object pm;
        pm.emplace("authorization_status", "authorized");
        pm.emplace("epistemic_status", "primary_source_record");
        actor.identity.stamp_string_metadata(pm, actor.mode, actor.session_token_enabled);
        json::Object p;
        p.emplace("materiality_ids", json::Array{});
        p.emplace("method", std::move(method));
        p.emplace("elaborated_by", registered_by);
        p.emplace("authorized_by", registered_by);
        p.emplace("rationale_ref", std::format("urn:sha256:{}", sha));
        p.emplace("timestamp", now_ts);
        p.emplace("metadata", json::Value{std::move(pm)});
        return json::Value{std::move(p)};
    };

    json::Array ops;
    {
        json::Object p;
        p.emplace("space_id", space_id);
        p.emplace("metadata", json::Value{std::move(space_meta)});
        p.emplace("provenance", make_prov("registro_acervo_primario"));
        json::Object op;
        op.emplace("contract", "rrsk/0.1");
        op.emplace("op", "create_space");
        op.emplace("params", json::Value{std::move(p)});
        ops.push_back(json::Value{std::move(op)});
    }
    {
        json::Object p;
        p.emplace("space_id", space_id);
        p.emplace("id", mat_id);
        p.emplace("kind", "transcricao_primaria");
        p.emplace("locator", std::format("urn:sha256:{}", sha));
        p.emplace("digest", sha);
        p.emplace("metadata", json::Value{std::move(mat_meta)});
        p.emplace("provenance", make_prov("registro_materialidade_primaria"));
        json::Object op;
        op.emplace("contract", "rrsk/0.1");
        op.emplace("op", "register_materiality");
        op.emplace("params", json::Value{std::move(p)});
        ops.push_back(json::Value{std::move(op)});
    }

    const auto imp_resp = run_atomic_rrsk_batch(
        rrsk_bin, upstream_client, upstream, {}, json::Value{std::move(ops)}, space_id);
    if (imp_resp.status != 200 && imp_resp.status != 201) {
        return imp_resp;
    }

    const auto parsed_imp = json::parse(imp_resp.body);
    const auto* res = parsed_imp ? parsed_imp->find("result") : nullptr;
    json::Object out;
    out.emplace("ok", true);
    out.emplace("record_id", record_id);
    out.emplace("space_id", space_id);
    out.emplace("materiality_id", mat_id);
    out.emplace("state_id", res ? std::string(res->get_string("head_state_id").value_or(space_id + "@r1"))
                                : (space_id + "@r1"));
    out.emplace("state_digest", res ? std::string(res->get_string("state_digest").value_or("")) : std::string{});
    out.emplace("sha256", sha);
    out.emplace("size_bytes", text_opt->size());
    out.emplace("original_filename", filename);
    out.emplace("registered_by", registered_by);
    out.emplace("os_identity", actor.identity.to_json());
    return json_response(json::Value{std::move(out)}, 201, "Created");
}

http::HttpResponse ResearchStore::list_requests() const {
    std::lock_guard lock(mu_);
    std::error_code ec;
    json::Array list;

    if (std::filesystem::is_directory(requests_dir_, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(requests_dir_, ec)) {
            if (!entry.is_directory(ec)) continue;
            auto raw = read_file_bytes(entry.path() / "request.json");
            if (!raw) continue;
            auto parsed = json::parse(*raw);
            if (parsed && parsed->is_object()) list.push_back(std::move(*parsed));
        }
    }

    std::sort(list.begin(), list.end(), [](const json::Value& a, const json::Value& b) {
        const auto ca = a.get_string("created_at").value_or("");
        const auto cb = b.get_string("created_at").value_or("");
        if (ca != cb) return ca > cb;
        return a.get_string("request_id").value_or("") > b.get_string("request_id").value_or("");
    });

    json::Object out;
    out.emplace("ok", true);
    out.emplace("requests", json::Value{std::move(list)});
    return json_response(json::Value{std::move(out)});
}

http::HttpResponse ResearchStore::get_request(std::string_view request_id) const {
    if (!is_safe_id(request_id)) {
        return http::json_error_response(400, "Bad Request", "INVALID_REQUEST_ID", "Malformed request_id");
    }
    std::lock_guard lock(mu_);
    const auto rdir = requests_dir_ / std::string(request_id);
    auto raw_req = read_file_bytes(rdir / "request.json");
    if (!raw_req) {
        return http::json_error_response(404, "Not Found", "REQUEST_NOT_FOUND", "Request not found");
    }
    auto req_json = json::parse(*raw_req);
    if (!req_json || !req_json->is_object()) {
        return http::json_error_response(500, "Internal Server Error", "REQUEST_IO_ERROR", "Corrupted request.json");
    }

    auto manifest_raw = read_file_bytes(rdir / "manifest.json");
    auto instr_raw = read_file_bytes(rdir / "INSTRUCOES_ANALISE.md");

    json::Array responses;
    std::error_code ec;
    const auto resps_dir = rdir / "responses";
    if (std::filesystem::is_directory(resps_dir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(resps_dir, ec)) {
            if (!entry.is_directory(ec)) continue;
            auto meta_raw = read_file_bytes(entry.path() / "response_meta.json");
            if (!meta_raw) continue;
            auto meta_json = json::parse(*meta_raw);
            if (!meta_json || !meta_json->is_object()) continue;
            json::Object r_entry = *meta_json->as_object();
            if (auto val_raw = read_file_bytes(entry.path() / "validation.json")) {
                if (auto val_json = json::parse(*val_raw)) {
                    r_entry.emplace("validation", std::move(*val_json));
                }
            }
            if (auto ops_raw = read_file_bytes(entry.path() / "compiled_ops.json")) {
                if (auto ops_json = json::parse(*ops_raw)) {
                    r_entry.emplace("compiled_ops", std::move(*ops_json));
                }
            }
            responses.push_back(json::Value{std::move(r_entry)});
        }
    }
    std::sort(responses.begin(), responses.end(), [](const json::Value& a, const json::Value& b) {
        return a.get_string("received_at").value_or("") > b.get_string("received_at").value_or("");
    });

    json::Object out;
    out.emplace("ok", true);
    out.emplace("request", std::move(*req_json));
    if (manifest_raw) {
        if (auto mj = json::parse(*manifest_raw)) out.emplace("manifest", std::move(*mj));
    }
    if (instr_raw) out.emplace("instructions_md", *instr_raw);
    out.emplace("responses", json::Value{std::move(responses)});
    return json_response(json::Value{std::move(out)});
}

http::HttpResponse ResearchStore::create_request(
    std::string_view body_json,
    const identity::ActorContext& actor,
    upstream::UpstreamClient& upstream_client,
    const http::ParsedUrl& upstream) {
    const auto parsed = json::parse(body_json);
    if (!parsed || !parsed->is_object()) {
        return http::json_error_response(400, "Bad Request", "INVALID_JSON", "Body must be a JSON object");
    }

    const std::string mode = std::string(parsed->get_string("mode").value_or(""));
    if (mode != "individual" && mode != "collective") {
        return http::json_error_response(
            400, "Bad Request", "INVALID_MODE", "Campo 'mode' deve ser 'individual' ou 'collective'");
    }

    const std::string objective = std::string(trim_ws(parsed->get_string("objective").value_or("")));
    const auto declared_req_by = parsed->get_string("requested_by").value_or("");
    const auto resolved_req = actor.resolve_actor(declared_req_by, "requested_by");
    if (!resolved_req) {
        return http::json_error_response(
            403, "Forbidden", "IDENTITY_MISMATCH", resolved_req.error());
    }
    const std::string requested_by = std::string(trim_ws(*resolved_req));
    const std::string target_elab = std::string(trim_ws(parsed->get_string("target_elaborator").value_or("ChatGPT")));
    const std::string title = std::string(trim_ws(parsed->get_string("title").value_or("")));
    const std::string restrictions = std::string(trim_ws(parsed->get_string("disclosure_restrictions").value_or("")));

    if (objective.empty() || requested_by.empty()) {
        return http::json_error_response(
            400, "Bad Request", "INVALID_PARAMETER",
            "Campos obrigatórios 'objective' e 'requested_by' não podem estar vazios");
    }

    const auto* rids_arr = parsed->find("record_ids") ? parsed->find("record_ids")->as_array() : nullptr;
    if (!rids_arr || rids_arr->empty()) {
        return http::json_error_response(
            400, "Bad Request", "MISSING_SOURCES", "Selecione ao menos uma transcrição em 'record_ids'");
    }
    if (mode == "individual" && rids_arr->size() != 1) {
        return http::json_error_response(
            400, "Bad Request", "INVALID_INDIVIDUAL_SELECTION",
            "Modo 'individual' exige exatamente 1 record_id");
    }

    std::vector<std::string> record_ids;
    std::set<std::string> seen_rids;
    for (const auto& v : *rids_arr) {
        const std::string rid = std::string(v.as_string().value_or(""));
        if (!is_safe_id(rid)) {
            return http::json_error_response(400, "Bad Request", "INVALID_RECORD_ID", "Malformed record_id");
        }
        if (seen_rids.insert(rid).second) record_ids.push_back(rid);
    }

    std::vector<zip::Entry> zip_entries;
    json::Array frozen_sources;
    json::Array manifest_sources;

    for (const auto& rid : record_ids) {
        const std::string space_id = std::format("tr_{}", rid);
        auto st = fetch_rrsk_space_state(upstream_client, upstream, space_id);
        if (!st) return st.error();

        const auto sum = build_transcript_summary_from_state(*st);
        const std::string auth_use = std::string(obj_str(sum, "usage_authorization", "authorized_for_analysis"));
        if (auth_use == "restricted_no_external") {
            return http::json_error_response(
                403, "Forbidden", "SOURCE_RESTRICTED",
                std::format("Fonte '{}' possui restrição 'restricted_no_external' e não pode ser exportada", rid));
        }

        std::string exact_text;
        std::string mat_id;
        std::string sha;
        if (const auto* mats = st->find("materialities"); mats && mats->as_array() && !mats->as_array()->empty()) {
            const auto& m = mats->as_array()->front();
            mat_id = std::string(m.get_string("id").value_or(""));
            sha = std::string(m.get_string("digest").value_or(""));
            if (const auto* mm = m.find("metadata")) {
                exact_text = std::string(mm->get_string("text_utf8").value_or(""));
            }
        }
        if (exact_text.empty() || sha != crypto::sha256_hex(exact_text)) {
            return http::json_error_response(
                500, "Internal Server Error", "SOURCE_INTEGRITY_ERROR",
                std::format("Materialidade da fonte '{}' falhou na verificação de integridade", rid));
        }

        const std::string rel_path = std::format("transcricoes/{}.txt", rid);
        zip_entries.push_back(zip::Entry{rel_path, exact_text});

        json::Object fs;
        fs.emplace("record_id", rid);
        fs.emplace("space_id", space_id);
        fs.emplace("state_id", std::string(st->get_string("state_id").value_or("")));
        fs.emplace("state_digest", std::string(st->get_string("state_digest").value_or("")));
        fs.emplace("materiality_id", mat_id);
        fs.emplace("sha256", sha);
        fs.emplace("size_bytes", exact_text.size());
        fs.emplace("original_filename", std::string(obj_str(sum, "original_filename")));
        fs.emplace("path", rel_path);
        fs.emplace("usage_authorization", auth_use);
        frozen_sources.push_back(json::Value{fs});

        json::Object ms;
        ms.emplace("record_id", rid);
        ms.emplace("space_id", space_id);
        ms.emplace("state_id", std::string(st->get_string("state_id").value_or("")));
        ms.emplace("materiality_id", mat_id);
        ms.emplace("path", rel_path);
        ms.emplace("sha256", sha);
        ms.emplace("size_bytes", exact_text.size());
        manifest_sources.push_back(json::Value{std::move(ms)});
    }

    // Optional prior analyses explicitly selected
    json::Array frozen_priors;
    json::Array manifest_priors;
    if (const auto* priors_v = parsed->find("prior_analysis_space_ids"); priors_v && priors_v->as_array()) {
        std::set<std::string> seen_priors;
        for (const auto& pv : *priors_v->as_array()) {
            const std::string spid = std::string(pv.as_string().value_or(""));
            if (!is_safe_id(spid)) {
                return http::json_error_response(400, "Bad Request", "INVALID_SPACE_ID", "Malformed prior analysis space_id");
            }
            if (!seen_priors.insert(spid).second) continue;

            auto ast = fetch_rrsk_space_state(upstream_client, upstream, spid);
            if (!ast) return ast.error();

            const std::string rel_path = std::format("analises_anteriores/{}.json", spid);
            json::Object derived_doc;
            derived_doc.emplace("derivation_notice", "Analise derivada anteriormente constituida; nao equivale a fonte primaria");
            derived_doc.emplace("space_id", spid);
            derived_doc.emplace("state_id", std::string(ast->get_string("state_id").value_or("")));
            derived_doc.emplace("state_digest", std::string(ast->get_string("state_digest").value_or("")));
            derived_doc.emplace("state", *ast);
            const std::string prior_bytes = json::dump(json::Value{std::move(derived_doc)}, true) + "\n";
            const std::string prior_sha = crypto::sha256_hex(prior_bytes);
            zip_entries.push_back(zip::Entry{rel_path, prior_bytes});

            json::Object po;
            po.emplace("space_id", spid);
            po.emplace("state_id", std::string(ast->get_string("state_id").value_or("")));
            po.emplace("state_digest", std::string(ast->get_string("state_digest").value_or("")));
            po.emplace("path", rel_path);
            po.emplace("sha256", prior_sha);
            po.emplace("size_bytes", prior_bytes.size());
            frozen_priors.push_back(json::Value{po});
            manifest_priors.push_back(json::Value{std::move(po)});
        }
    }

    const std::string created_at = current_utc_iso8601();
    const std::string ts_compact = current_utc_compact();
    const std::string seed_hash = crypto::sha256_hex(
        std::format("{}|{}|{}|{}", mode, objective, created_at, join_csv(record_ids)));

    std::lock_guard lock(mu_);
    std::error_code ec;
    std::filesystem::create_directories(requests_dir_, ec);
    if (ec) {
        return http::json_error_response(500, "Internal Server Error", "REQUEST_IO_ERROR", ec.message());
    }

    std::string request_id = std::format("req-{}-{}", ts_compact, seed_hash.substr(0, 6));
    for (int s = 2; std::filesystem::exists(requests_dir_ / request_id, ec); ++s) {
        request_id = std::format("req-{}-{}-{}", ts_compact, seed_hash.substr(0, 6), s);
    }

    json::Object manifest_obj;
    manifest_obj.emplace("protocol", "rrsw-analysis/0.1");
    manifest_obj.emplace("request_id", request_id);
    manifest_obj.emplace("mode", mode);
    manifest_obj.emplace("objective", objective);
    manifest_obj.emplace("requested_by", requested_by);
    manifest_obj.emplace("requested_os_account", actor.identity.account);
    manifest_obj.emplace("target_elaborator", target_elab);
    manifest_obj.emplace("disclosure_restrictions", restrictions);
    manifest_obj.emplace("created_at", created_at);
    manifest_obj.emplace("sources", json::Value{std::move(manifest_sources)});
    manifest_obj.emplace("prior_analyses", json::Value{std::move(manifest_priors)});

    const json::Value manifest_val{std::move(manifest_obj)};
    const std::string manifest_bytes = json::dump(manifest_val, true) + "\n";
    const std::string manifest_sha = crypto::sha256_hex(manifest_bytes);

    json::Array questions;
    if (const auto* qv = parsed->find("questions"); qv && qv->as_array()) {
        questions = *qv->as_array();
    }

    json::Array history;
    {
        json::Object h;
        h.emplace("from", "");
        h.emplace("to", "prepared");
        h.emplace("at", created_at);
        h.emplace("actor", requested_by);
        h.emplace("os_account", actor.identity.account);
        h.emplace("detail", "Seleção congelada e pacote ZIP preparado");
        history.push_back(json::Value{std::move(h)});
    }

    json::Object req_meta;
    req_meta.emplace("request_id", request_id);
    req_meta.emplace("protocol", "rrsw-analysis/0.1");
    req_meta.emplace("mode", mode);
    req_meta.emplace("title", title.empty() ? std::format("Solicitação {} ({})", request_id, mode) : title);
    req_meta.emplace("objective", objective);
    req_meta.emplace("questions", json::Value{std::move(questions)});
    req_meta.emplace("requested_by", requested_by);
    req_meta.emplace("requested_os_identity", actor.identity.to_json());
    req_meta.emplace("target_elaborator", target_elab);
    req_meta.emplace("disclosure_restrictions", restrictions);
    req_meta.emplace("created_at", created_at);
    req_meta.emplace("status", "prepared");
    req_meta.emplace("manifest_sha256", manifest_sha);
    req_meta.emplace("sources", json::Value{std::move(frozen_sources)});
    req_meta.emplace("prior_analyses", json::Value{std::move(frozen_priors)});
    req_meta.emplace("history", json::Value{std::move(history)});
    req_meta.emplace("incorporated_space_id", "");
    req_meta.emplace("head_state_id", "");
    req_meta.emplace("state_digest", "");
    req_meta.emplace("last_error", "");

    const json::Value req_meta_val{req_meta};
    const std::string instructions_md = build_instructions_markdown(req_meta_val, manifest_val, manifest_sha);

    zip_entries.push_back(zip::Entry{"manifest.json", manifest_bytes});
    zip_entries.push_back(zip::Entry{"INSTRUCOES_ANALISE.md", instructions_md});
    std::sort(zip_entries.begin(), zip_entries.end(), [](const zip::Entry& a, const zip::Entry& b) {
        return a.path < b.path;
    });

    auto zip_bytes = zip::build_deterministic_zip(zip_entries);
    if (!zip_bytes) {
        return http::json_error_response(500, "Internal Server Error", "ZIP_BUILD_FAILED", zip_bytes.error());
    }

    const std::string zip_sha = crypto::sha256_hex(*zip_bytes);
    req_meta.emplace("export_zip_sha256", zip_sha);
    req_meta.emplace("export_zip_size_bytes", zip_bytes->size());

    const auto rdir = requests_dir_ / request_id;
    std::filesystem::create_directories(rdir / "responses", ec);
    if (ec) {
        return http::json_error_response(500, "Internal Server Error", "REQUEST_IO_ERROR", ec.message());
    }
    const std::string zip_name = std::format("RRS_REQUEST_{}.zip", request_id);
    if (auto w = write_file_bytes(rdir / "manifest.json", manifest_bytes); !w) {
        return http::json_error_response(500, "Internal Server Error", "REQUEST_IO_ERROR", w.error());
    }
    if (auto w = write_file_bytes(rdir / "INSTRUCOES_ANALISE.md", instructions_md); !w) {
        return http::json_error_response(500, "Internal Server Error", "REQUEST_IO_ERROR", w.error());
    }
    if (auto w = write_file_bytes(rdir / zip_name, *zip_bytes); !w) {
        return http::json_error_response(500, "Internal Server Error", "REQUEST_IO_ERROR", w.error());
    }
    const json::Value final_meta{std::move(req_meta)};
    if (auto w = write_file_bytes(rdir / "request.json", json::dump(final_meta, true) + "\n"); !w) {
        return http::json_error_response(500, "Internal Server Error", "REQUEST_IO_ERROR", w.error());
    }

    json::Object out;
    out.emplace("ok", true);
    out.emplace("request", final_meta);
    out.emplace("manifest", manifest_val);
    return json_response(json::Value{std::move(out)}, 201, "Created");
}

http::HttpResponse ResearchStore::export_request_zip(
    std::string_view request_id, const identity::ActorContext& actor) {
    if (!is_safe_id(request_id)) {
        return http::json_error_response(400, "Bad Request", "INVALID_REQUEST_ID", "Malformed request_id");
    }
    std::lock_guard lock(mu_);
    const auto rdir = requests_dir_ / std::string(request_id);
    auto raw_req = read_file_bytes(rdir / "request.json");
    if (!raw_req) {
        return http::json_error_response(404, "Not Found", "REQUEST_NOT_FOUND", "Request not found");
    }
    const std::string zip_name = std::format("RRS_REQUEST_{}.zip", request_id);
    auto zip_bytes = read_file_bytes(rdir / zip_name);
    if (!zip_bytes) {
        return http::json_error_response(404, "Not Found", "ZIP_NOT_FOUND", "Request ZIP not found");
    }

    if (auto parsed = json::parse(*raw_req); parsed && parsed->as_object_mut()) {
        auto* obj = parsed->as_object_mut();
        const std::string cur_status = std::string(parsed->get_string("status").value_or(""));
        if (cur_status == "prepared" || cur_status == "exported") {
            const std::string now = current_utc_iso8601();
            auto* hist = obj->at("history").as_array_mut();
            if (cur_status == "prepared") {
                json::Object h1;
                h1.emplace("from", "prepared");
                h1.emplace("to", "exported");
                h1.emplace("at", now);
                h1.emplace("actor", actor.identity.canonical_actor);
                h1.emplace("os_account", actor.identity.account);
                h1.emplace("detail", "Pacote ZIP exportado");
                hist->push_back(json::Value{std::move(h1)});
            }
            json::Object h2;
            h2.emplace("from", "exported");
            h2.emplace("to", "awaiting_return");
            h2.emplace("at", now);
            h2.emplace("actor", actor.identity.canonical_actor);
            h2.emplace("os_account", actor.identity.account);
            h2.emplace("detail", "Aguardando retorno manual do elaborador externo");
            hist->push_back(json::Value{std::move(h2)});
            obj->insert_or_assign("status", json::Value{"awaiting_return"});
            (void)write_file_bytes(rdir / "request.json", json::dump(*parsed, true) + "\n");
        }
    }

    http::HttpResponse resp;
    resp.status = 200;
    resp.reason = "OK";
    resp.headers.emplace("Content-Type", "application/zip");
    resp.headers.emplace("Content-Disposition", std::format("attachment; filename=\"{}\"", zip_name));
    resp.headers.emplace("Cache-Control", "no-store");
    resp.headers.emplace("Connection", "close");
    resp.headers.emplace("X-Content-Type-Options", "nosniff");
    resp.body = std::move(*zip_bytes);
    return resp;
}

http::HttpResponse ResearchStore::cancel_request(
    std::string_view request_id, std::string_view reason, const identity::ActorContext& actor) {
    if (!is_safe_id(request_id)) {
        return http::json_error_response(400, "Bad Request", "INVALID_REQUEST_ID", "Malformed request_id");
    }
    std::lock_guard lock(mu_);
    const auto rdir = requests_dir_ / std::string(request_id);
    auto raw_req = read_file_bytes(rdir / "request.json");
    if (!raw_req) {
        return http::json_error_response(404, "Not Found", "REQUEST_NOT_FOUND", "Request not found");
    }
    auto parsed = json::parse(*raw_req);
    if (!parsed || !parsed->as_object_mut()) {
        return http::json_error_response(500, "Internal Server Error", "REQUEST_IO_ERROR", "Corrupted request.json");
    }
    auto* obj = parsed->as_object_mut();
    const std::string cur = std::string(parsed->get_string("status").value_or(""));
    if (cur == "incorporated") {
        return http::json_error_response(409, "Conflict", "ALREADY_INCORPORATED",
                                         "Solicitação já incorporada não pode ser cancelada");
    }
    const std::string now = current_utc_iso8601();
    if (auto* hist = obj->at("history").as_array_mut()) {
        json::Object h;
        h.emplace("from", cur);
        h.emplace("to", "cancelled");
        h.emplace("at", now);
        h.emplace("actor", actor.identity.canonical_actor);
        h.emplace("os_account", actor.identity.account);
        h.emplace("detail", trim_ws(reason).empty() ? "Cancelada pelo investigador" : std::string(trim_ws(reason)));
        hist->push_back(json::Value{std::move(h)});
    }
    obj->insert_or_assign("status", json::Value{"cancelled"});
    obj->insert_or_assign("cancelled_by", json::Value{actor.identity.canonical_actor});
    obj->insert_or_assign("cancelled_at", json::Value{now});
    obj->insert_or_assign("cancelled_os_identity", actor.identity.to_json());
    (void)write_file_bytes(rdir / "request.json", json::dump(*parsed, true) + "\n");

    json::Object out;
    out.emplace("ok", true);
    out.emplace("request", *parsed);
    return json_response(json::Value{std::move(out)});
}

http::HttpResponse ResearchStore::receive_response(
    std::string_view request_id,
    std::string_view body_json,
    const identity::ActorContext& actor,
    upstream::UpstreamClient& upstream_client,
    const http::ParsedUrl& upstream) {
    if (!is_safe_id(request_id)) {
        return http::json_error_response(400, "Bad Request", "INVALID_REQUEST_ID", "Malformed request_id");
    }
    const auto wrapper = json::parse(body_json);
    if (!wrapper || !wrapper->is_object()) {
        return http::json_error_response(400, "Bad Request", "INVALID_JSON", "Body must be a JSON object");
    }

    std::string filename = "response.json";
    std::string raw_resp;
    if (const auto rj = wrapper->get_string("raw_json")) {
        raw_resp = std::string(*rj);
        filename = std::filesystem::path(std::string(wrapper->get_string("filename").value_or("response.json")))
                       .filename()
                       .string();
    } else {
        raw_resp = std::string(body_json);
    }

    if (trim_ws(raw_resp).empty()) {
        return http::json_error_response(400, "Bad Request", "EMPTY_RESPONSE", "Empty analysis response");
    }

    json::Value req_meta;
    std::filesystem::path rdir;
    {
        std::lock_guard lock(mu_);
        rdir = requests_dir_ / std::string(request_id);
        auto raw_req = read_file_bytes(rdir / "request.json");
        if (!raw_req) {
            return http::json_error_response(404, "Not Found", "REQUEST_NOT_FOUND", "Request not found");
        }
        auto pr = json::parse(*raw_req);
        if (!pr || !pr->is_object()) {
            return http::json_error_response(500, "Internal Server Error", "REQUEST_IO_ERROR", "Corrupted request.json");
        }
        req_meta = std::move(*pr);
    }

    if (req_meta.get_string("status") == "cancelled") {
        return http::json_error_response(409, "Conflict", "REQUEST_CANCELLED", "Request is cancelled");
    }

    // Load exact transcript texts from live RRS-K to resolve UTF-8 byte offsets
    std::map<std::string, std::string> source_texts;
    if (const auto* fsrcs = req_meta.find("sources"); fsrcs && fsrcs->as_array()) {
        for (const auto& fs : *fsrcs->as_array()) {
            const std::string rid = std::string(fs.get_string("record_id").value_or(""));
            const std::string sid = std::string(fs.get_string("space_id").value_or(""));
            auto st = fetch_rrsk_space_state(upstream_client, upstream, sid);
            if (st) {
                if (const auto* mats = st->find("materialities"); mats && mats->as_array() && !mats->as_array()->empty()) {
                    if (const auto* mm = mats->as_array()->front().find("metadata")) {
                        source_texts.emplace(rid, std::string(mm->get_string("text_utf8").value_or("")));
                    }
                }
            }
        }
    }

    const std::string resp_sha = crypto::sha256_hex(raw_resp);
    const json::Value val_report = validate_analysis_response(raw_resp, req_meta, source_texts);
    const bool valid = val_report.get_bool("valid").value_or(false);

    // Determine response_id (or fallback hash id when JSON invalid)
    std::string response_id;
    if (const auto pj = json::parse(raw_resp); pj && pj->is_object()) {
        const auto cand = pj->get_string("response_id").value_or("");
        if (is_safe_id(cand)) response_id = std::string(cand);
    }
    if (response_id.empty()) {
        response_id = std::format("invalid-{}", resp_sha.substr(0, 8));
    }

    std::lock_guard lock(mu_);
    // Re-read latest request.json inside lock
    if (auto rr = read_file_bytes(rdir / "request.json")) {
        if (auto pr = json::parse(*rr)) req_meta = std::move(*pr);
    }

    const auto resp_dir = rdir / "responses" / response_id;
    std::error_code ec;
    if (std::filesystem::exists(resp_dir / "response_meta.json", ec)) {
        if (auto old_raw = read_file_bytes(resp_dir / "response_meta.json")) {
            if (auto old_meta = json::parse(*old_raw)) {
                const auto old_sha = old_meta->get_string("original_sha256").value_or("");
                if (old_sha == resp_sha) {
                    auto old_val = read_file_bytes(resp_dir / "validation.json");
                    json::Object idemp;
                    idemp.emplace("ok", valid);
                    idemp.emplace("idempotent", true);
                    idemp.emplace("response", std::move(*old_meta));
                    if (old_val) {
                        if (auto ov = json::parse(*old_val)) idemp.emplace("validation", std::move(*ov));
                    }
                    return json_response(json::Value{std::move(idemp)}, valid ? 200 : 422,
                                         valid ? "OK" : "Unprocessable Entity");
                }
                return http::json_error_response(
                    409, "Conflict", "RESPONSE_ID_CONFLICT",
                    std::format("Já existe uma resposta diferente sob response_id '{}'; envie uma nova versão com outro response_id",
                                response_id));
            }
        }
    }

    std::filesystem::create_directories(resp_dir, ec);
    if (ec) {
        return http::json_error_response(500, "Internal Server Error", "REQUEST_IO_ERROR", ec.message());
    }
    if (auto w = write_file_bytes(resp_dir / "original.json", raw_resp); !w) {
        return http::json_error_response(500, "Internal Server Error", "REQUEST_IO_ERROR", w.error());
    }
    if (auto w = write_file_bytes(resp_dir / "validation.json", json::dump(val_report, true) + "\n"); !w) {
        return http::json_error_response(500, "Internal Server Error", "REQUEST_IO_ERROR", w.error());
    }

    const std::string now = current_utc_iso8601();
    const std::string target_status = valid ? "ready_for_review" : "validation_failed";

    if (valid) {
        const json::Value ops = compile_analysis_to_rrsk_ops(val_report, req_meta, raw_resp);
        (void)write_file_bytes(resp_dir / "compiled_ops.json", json::dump(ops, true) + "\n");
    }

    json::Object rmeta;
    rmeta.emplace("response_id", response_id);
    rmeta.emplace("request_id", std::string(request_id));
    rmeta.emplace("filename", filename);
    rmeta.emplace("received_at", now);
    rmeta.emplace("received_by", actor.identity.canonical_actor);
    rmeta.emplace("received_os_identity", actor.identity.to_json());
    rmeta.emplace("original_sha256", resp_sha);
    rmeta.emplace("size_bytes", raw_resp.size());
    rmeta.emplace("compiled_format", "compact/1");
    rmeta.emplace("valid", valid);
    rmeta.emplace("status", target_status);
    rmeta.emplace("authorized_by", "");
    rmeta.emplace("authorized_at", "");
    rmeta.emplace("incorporated_space_id", "");
    rmeta.emplace("head_state_id", "");
    rmeta.emplace("state_digest", "");
    rmeta.emplace("rejection_reason", "");

    const json::Value rmeta_val{rmeta};
    (void)write_file_bytes(resp_dir / "response_meta.json", json::dump(rmeta_val, true) + "\n");

    if (auto* req_obj = req_meta.as_object_mut()) {
        const std::string prev = std::string(req_meta.get_string("status").value_or(""));
        if (auto* hist = req_obj->at("history").as_array_mut()) {
            json::Object h1;
            h1.emplace("from", prev);
            h1.emplace("to", "received");
            h1.emplace("at", now);
            h1.emplace("actor", actor.identity.canonical_actor);
            h1.emplace("os_account", actor.identity.account);
            h1.emplace("detail", std::format("Resposta '{}' recebida (SHA-256 {})", response_id, resp_sha.substr(0, 12)));
            hist->push_back(json::Value{std::move(h1)});

            json::Object h2;
            h2.emplace("from", "received");
            h2.emplace("to", target_status);
            h2.emplace("at", now);
            h2.emplace("actor", actor.identity.canonical_actor);
            h2.emplace("os_account", actor.identity.account);
            h2.emplace("detail", valid ? "Validação estrutural e offsets aprovados; pronta para revisão humana"
                                       : "Validação encontrou erros impeditivos");
            hist->push_back(json::Value{std::move(h2)});
        }
        req_obj->insert_or_assign("status", json::Value{target_status});
        (void)write_file_bytes(rdir / "request.json", json::dump(req_meta, true) + "\n");
    }

    json::Object out;
    out.emplace("ok", valid);
    out.emplace("response", rmeta_val);
    out.emplace("validation", val_report);
    if (!valid) {
        json::Object err_obj;
        err_obj.emplace("code", "VALIDATION_FAILED");
        err_obj.emplace("message", "Retorno externo falhou na validação estrutural ou de evidências");
        out.emplace("error", json::Value{std::move(err_obj)});
        return json_response(json::Value{std::move(out)}, 422, "Unprocessable Entity");
    }
    return json_response(json::Value{std::move(out)}, 201, "Created");
}

http::HttpResponse ResearchStore::reject_response(
    std::string_view request_id,
    std::string_view response_id,
    std::string_view reason,
    const identity::ActorContext& actor) {
    if (!is_safe_id(request_id) || !is_safe_id(response_id)) {
        return http::json_error_response(400, "Bad Request", "INVALID_ID", "Malformed request_id or response_id");
    }
    std::lock_guard lock(mu_);
    const auto rdir = requests_dir_ / std::string(request_id);
    const auto resp_dir = rdir / "responses" / std::string(response_id);
    auto raw_rm = read_file_bytes(resp_dir / "response_meta.json");
    auto raw_req = read_file_bytes(rdir / "request.json");
    if (!raw_rm || !raw_req) {
        return http::json_error_response(404, "Not Found", "RESPONSE_NOT_FOUND", "Response not found");
    }
    auto rm_json = json::parse(*raw_rm);
    auto req_json = json::parse(*raw_req);
    if (!rm_json || !rm_json->as_object_mut() || !req_json || !req_json->as_object_mut()) {
        return http::json_error_response(500, "Internal Server Error", "REQUEST_IO_ERROR", "Corrupted metadata");
    }
    if (rm_json->get_string("status") == "incorporated") {
        return http::json_error_response(409, "Conflict", "ALREADY_INCORPORATED",
                                         "Resposta já incorporada não pode ser rejeitada");
    }

    const std::string now = current_utc_iso8601();
    const std::string why = trim_ws(reason).empty() ? "Revisão solicitada pelo investigador" : std::string(trim_ws(reason));
    rm_json->as_object_mut()->insert_or_assign("status", json::Value{"rejected"});
    rm_json->as_object_mut()->insert_or_assign("rejection_reason", json::Value{why});
    rm_json->as_object_mut()->insert_or_assign("rejected_by", json::Value{actor.identity.canonical_actor});
    rm_json->as_object_mut()->insert_or_assign("rejected_at", json::Value{now});
    rm_json->as_object_mut()->insert_or_assign("rejected_os_identity", actor.identity.to_json());
    (void)write_file_bytes(resp_dir / "response_meta.json", json::dump(*rm_json, true) + "\n");

    auto* req_obj = req_json->as_object_mut();
    const std::string prev = std::string(req_json->get_string("status").value_or(""));
    if (auto* hist = req_obj->at("history").as_array_mut()) {
        json::Object h;
        h.emplace("from", prev);
        h.emplace("to", "awaiting_return");
        h.emplace("at", now);
        h.emplace("actor", actor.identity.canonical_actor);
        h.emplace("os_account", actor.identity.account);
        h.emplace("detail", std::format("Resposta '{}' rejeitada ({})", response_id, why));
        hist->push_back(json::Value{std::move(h)});
    }
    req_obj->insert_or_assign("status", json::Value{"awaiting_return"});
    (void)write_file_bytes(rdir / "request.json", json::dump(*req_json, true) + "\n");

    json::Object out;
    out.emplace("ok", true);
    out.emplace("response", *rm_json);
    out.emplace("request", *req_json);
    return json_response(json::Value{std::move(out)});
}

http::HttpResponse ResearchStore::incorporate_response(
    std::string_view request_id,
    std::string_view response_id,
    std::string_view authorized_by,
    std::string_view authorization_note,
    bool confirm,
    const identity::ActorContext& actor,
    const std::filesystem::path& rrsk_bin,
    upstream::UpstreamClient& upstream_client,
    const http::ParsedUrl& upstream) {
    if (!is_safe_id(request_id) || !is_safe_id(response_id)) {
        return http::json_error_response(400, "Bad Request", "INVALID_ID", "Malformed request_id or response_id");
    }
    if (!confirm) {
        return http::json_error_response(
            400, "Bad Request", "INVALID_PARAMETER",
            "Autorização exige 'confirm': true");
    }
    const auto resolved_auth = actor.resolve_actor(authorized_by, "authorized_by");
    if (!resolved_auth) {
        return http::json_error_response(
            403, "Forbidden", "IDENTITY_MISMATCH", resolved_auth.error());
    }
    const auto auth_trimmed = trim_ws(*resolved_auth);
    if (auth_trimmed.empty()) {
        return http::json_error_response(
            400, "Bad Request", "INVALID_PARAMETER",
            "Autorização exige 'authorized_by' não vazio e 'confirm': true");
    }

    std::filesystem::path rdir;
    std::filesystem::path resp_dir;
    json::Value req_meta;
    json::Value rmeta;
    json::Value compiled_ops;

    {
        std::lock_guard lock(mu_);
        rdir = requests_dir_ / std::string(request_id);
        resp_dir = rdir / "responses" / std::string(response_id);
        auto rr = read_file_bytes(rdir / "request.json");
        auto rm = read_file_bytes(resp_dir / "response_meta.json");
        auto ops_raw = read_file_bytes(resp_dir / "compiled_ops.json");
        if (!rr || !rm) {
            return http::json_error_response(404, "Not Found", "RESPONSE_NOT_FOUND", "Response not found");
        }
        auto pr = json::parse(*rr);
        auto pm = json::parse(*rm);
        if (!pr || !pm || !pr->is_object() || !pm->is_object()) {
            return http::json_error_response(500, "Internal Server Error", "REQUEST_IO_ERROR", "Corrupted metadata");
        }
        req_meta = std::move(*pr);
        rmeta = std::move(*pm);

        if (rmeta.get_string("status") == "incorporated") {
            json::Object idemp;
            idemp.emplace("ok", true);
            idemp.emplace("idempotent", true);
            idemp.emplace("request_id", std::string(request_id));
            idemp.emplace("response_id", std::string(response_id));
            idemp.emplace("incorporated_space_id", std::string(rmeta.get_string("incorporated_space_id").value_or("")));
            idemp.emplace("head_state_id", std::string(rmeta.get_string("head_state_id").value_or("")));
            idemp.emplace("state_digest", std::string(rmeta.get_string("state_digest").value_or("")));
            return json_response(json::Value{std::move(idemp)});
        }

        if (!rmeta.get_bool("valid").value_or(false)) {
            return http::json_error_response(
                422, "Unprocessable Entity", "RESPONSE_NOT_VALID",
                "Apenas respostas validadas podem ser autorizadas e incorporadas");
        }
        if (rmeta.get_string("compiled_format") != "compact/1" || !ops_raw) {
            const auto val_raw = read_file_bytes(resp_dir / "validation.json");
            const auto orig_raw = read_file_bytes(resp_dir / "original.json");
            if (!val_raw || !orig_raw) {
                return http::json_error_response(
                    500, "Internal Server Error", "REQUEST_IO_ERROR",
                    "Missing validation.json or original.json to build compact compiled_ops");
            }
            const auto pv = json::parse(*val_raw);
            if (!pv) {
                return http::json_error_response(
                    500, "Internal Server Error", "REQUEST_IO_ERROR",
                    "Corrupted validation.json for compact recompilation");
            }
            compiled_ops = compile_analysis_to_rrsk_ops(*pv, req_meta, *orig_raw);
            (void)write_file_bytes(resp_dir / "compiled_ops.json", json::dump(compiled_ops, true) + "\n");
            if (auto* ro = rmeta.as_object_mut()) {
                ro->insert_or_assign("compiled_format", json::Value{"compact/1"});
                (void)write_file_bytes(resp_dir / "response_meta.json", json::dump(rmeta, true) + "\n");
            }
        } else {
            auto po = json::parse(*ops_raw);
            if (!po || !po->as_array_mut()) {
                return http::json_error_response(500, "Internal Server Error", "REQUEST_IO_ERROR", "Corrupted compiled_ops.json");
            }
            compiled_ops = std::move(*po);
        }
    }

    const std::string tag = make_short_tag(request_id, response_id);
    const std::string an_space = std::format("an_{}", tag);
    const std::string now = current_utc_iso8601();
    const std::string auth_by_str(auth_trimmed);
    const std::string note_str(trim_ws(authorization_note));
    const std::string orig_sha = std::string(rmeta.get_string("original_sha256").value_or(""));

    // Fill authorization provenance without altering original elaboration metadata or original.json
    for (auto& op_val : *compiled_ops.as_array_mut()) {
        auto* op_obj = op_val.as_object_mut();
        if (!op_obj) continue;
        auto* params = op_obj->at("params").as_object_mut();
        auto* prov = params->at("provenance").as_object_mut();
        prov->insert_or_assign("authorized_by", json::Value{auth_by_str});
        auto md_it = prov->find("metadata");
        if (md_it == prov->end() || !md_it->second.is_object()) {
            prov->insert_or_assign("metadata", json::Value{json::Object{}});
            md_it = prov->find("metadata");
        }
        auto* pmeta = md_it->second.as_object_mut();
        pmeta->insert_or_assign("authorization_status", json::Value{"authorized"});
        pmeta->insert_or_assign("authorized_at", json::Value{now});
        pmeta->insert_or_assign("original_response_sha256", json::Value{orig_sha});
        actor.identity.stamp_string_metadata(*pmeta, actor.mode, actor.session_token_enabled);
        if (!note_str.empty()) {
            pmeta->insert_or_assign("authorization_note", json::Value{note_str});
        }
    }

    // Collect constituent spaces from frozen sources and prior analyses to seed staging
    std::vector<std::string> seed_spaces;
    std::set<std::string> seen_seeds;
    if (const auto* fsrcs = req_meta.find("sources"); fsrcs && fsrcs->as_array()) {
        for (const auto& fs : *fsrcs->as_array()) {
            const std::string sid = std::string(fs.get_string("space_id").value_or(""));
            if (!sid.empty() && seen_seeds.insert(sid).second) seed_spaces.push_back(sid);
        }
    }
    if (const auto* priors = req_meta.find("prior_analyses"); priors && priors->as_array()) {
        for (const auto& pa : *priors->as_array()) {
            const std::string sid = std::string(pa.get_string("space_id").value_or(""));
            if (!sid.empty() && seen_seeds.insert(sid).second) seed_spaces.push_back(sid);
        }
    }

    {
        std::lock_guard lock(mu_);
        (void)write_file_bytes(resp_dir / "authorized_ops.json", json::dump(compiled_ops, true) + "\n");
    }

    const auto imp_resp = run_atomic_rrsk_batch(
        rrsk_bin, upstream_client, upstream, seed_spaces, compiled_ops, an_space, resp_dir);

    if (imp_resp.status != 200 && imp_resp.status != 201) {
        std::lock_guard lock(mu_);
        if (auto* req_obj = req_meta.as_object_mut()) {
            const std::string prev = std::string(req_meta.get_string("status").value_or(""));
            if (auto* hist = req_obj->at("history").as_array_mut()) {
                json::Object h;
                h.emplace("from", prev);
                h.emplace("to", "incorporation_failed");
                h.emplace("at", current_utc_iso8601());
                h.emplace("detail", std::format("Falha na incorporação (HTTP {})", imp_resp.status));
                hist->push_back(json::Value{std::move(h)});
            }
            req_obj->insert_or_assign("status", json::Value{"incorporation_failed"});
            req_obj->insert_or_assign("last_error", json::Value{imp_resp.body});
            (void)write_file_bytes(rdir / "request.json", json::dump(req_meta, true) + "\n");
        }
        return imp_resp;
    }

    // Verify invariants & replay on live RRS-K after incorporation
    const auto live_verify = upstream_client.forward(upstream, "GET", "/v0.1/verify", "", "");
    const bool verify_ok = (live_verify.status == 200);

    const auto imp_parsed = json::parse(imp_resp.body);
    const auto* res = imp_parsed ? imp_parsed->find("result") : nullptr;
    const std::string head_state_id =
        res ? std::string(res->get_string("head_state_id").value_or("")) : std::string{};
    const std::string state_digest =
        res ? std::string(res->get_string("state_digest").value_or("")) : std::string{};
    const std::int64_t applied_transitions =
        res ? res->get_int("applied_transitions").value_or(0) : 0;

    {
        std::lock_guard lock(mu_);
        if (auto* ro = rmeta.as_object_mut()) {
            ro->insert_or_assign("status", json::Value{"incorporated"});
            ro->insert_or_assign("authorized_by", json::Value{auth_by_str});
            ro->insert_or_assign("authorized_at", json::Value{now});
            ro->insert_or_assign("authorized_os_identity", actor.identity.to_json());
            ro->insert_or_assign("authorization_note", json::Value{note_str});
            ro->insert_or_assign("incorporated_space_id", json::Value{an_space});
            ro->insert_or_assign("head_state_id", json::Value{head_state_id});
            ro->insert_or_assign("state_digest", json::Value{state_digest});
            ro->insert_or_assign("applied_transitions", json::Value{applied_transitions});
            (void)write_file_bytes(resp_dir / "response_meta.json", json::dump(rmeta, true) + "\n");
        }
        if (auto* req_obj = req_meta.as_object_mut()) {
            const std::string prev = std::string(req_meta.get_string("status").value_or(""));
            if (auto* hist = req_obj->at("history").as_array_mut()) {
                json::Object h1;
                h1.emplace("from", prev);
                h1.emplace("to", "authorized");
                h1.emplace("at", now);
                h1.emplace("actor", auth_by_str);
                h1.emplace("os_account", actor.identity.account);
                h1.emplace("detail", std::format("Autorizado por '{}'", auth_by_str));
                hist->push_back(json::Value{std::move(h1)});

                json::Object h2;
                h2.emplace("from", "authorized");
                h2.emplace("to", "incorporated");
                h2.emplace("at", now);
                h2.emplace("actor", auth_by_str);
                h2.emplace("os_account", actor.identity.account);
                h2.emplace("detail", std::format("Constituído em '{}' ({})", an_space, head_state_id));
                hist->push_back(json::Value{std::move(h2)});
            }
            req_obj->insert_or_assign("status", json::Value{"incorporated"});
            req_obj->insert_or_assign("incorporated_space_id", json::Value{an_space});
            req_obj->insert_or_assign("head_state_id", json::Value{head_state_id});
            req_obj->insert_or_assign("state_digest", json::Value{state_digest});
            req_obj->insert_or_assign("last_error", json::Value{""});
            (void)write_file_bytes(rdir / "request.json", json::dump(req_meta, true) + "\n");
        }
    }

    json::Object out;
    out.emplace("ok", true);
    out.emplace("request_id", std::string(request_id));
    out.emplace("response_id", std::string(response_id));
    out.emplace("incorporated_space_id", an_space);
    out.emplace("head_state_id", head_state_id);
    out.emplace("state_digest", state_digest);
    out.emplace("applied_transitions", applied_transitions);
    out.emplace("authorized_by", auth_by_str);
    out.emplace("authorized_at", now);
    out.emplace("os_identity", actor.identity.to_json());
    out.emplace("live_verify_ok", verify_ok);
    return json_response(json::Value{std::move(out)});
}

http::HttpResponse ResearchStore::investigate_space(
    std::string_view space_id,
    upstream::UpstreamClient& upstream_client,
    const http::ParsedUrl& upstream) const {
    if (!is_safe_id(space_id)) {
        return http::json_error_response(400, "Bad Request", "INVALID_SPACE_ID", "Malformed space_id");
    }
    auto st_res = fetch_rrsk_space_state(upstream_client, upstream, space_id);
    if (!st_res) return st_res.error();
    const auto& st = *st_res;

    // Collect primary transcript texts & metadata
    json::Array primary_sources;
    std::map<std::string, std::string> source_texts;
    if (const auto* mats = st.find("materialities"); mats && mats->as_array()) {
        for (const auto& m : *mats->as_array()) {
            const auto* mm = m.find("metadata");
            const auto role = mm ? mm->get_string("rrsw_role").value_or("") : std::string_view{};
            if (role == "primary_transcript") {
                const std::string rid = std::string(mm->get_string("record_id").value_or(""));
                const std::string txt = std::string(mm->get_string("text_utf8").value_or(""));
                source_texts.emplace(rid, txt);
                json::Object ps;
                ps.emplace("record_id", rid);
                ps.emplace("materiality_id", std::string(m.get_string("id").value_or("")));
                ps.emplace("sha256", std::string(m.get_string("digest").value_or("")));
                ps.emplace("original_filename", std::string(mm->get_string("original_filename").value_or("")));
                ps.emplace("text_utf8", txt);
                primary_sources.push_back(json::Value{std::move(ps)});
            }
        }
    }

    // Group active descriptors by target_id
    std::map<std::string, std::vector<json::Value>> descs_by_target;
    if (const auto* descs = st.find("descriptors"); descs && descs->as_array()) {
        for (const auto& d : *descs->as_array()) {
            const std::string tid = std::string(d.get_string("target_id").value_or(""));
            if (!tid.empty()) descs_by_target[tid].push_back(d);
        }
    }

    auto extract_anchors = [&](const std::string& target_id) -> std::pair<json::Array, std::set<std::string>> {
        json::Array anchors;
        std::set<std::string> rec_ids;
        const auto it = descs_by_target.find(target_id);
        if (it == descs_by_target.end()) return {anchors, rec_ids};
        for (const auto& d : it->second) {
            if (d.get_string("dimension") != "evidence_anchor") continue;
            const auto* pm = d.find("provenance") ? d.find("provenance")->find("metadata") : nullptr;
            const auto* dm = d.find("metadata");
            const std::string rid = pm ? std::string(pm->get_string("record_id").value_or(""))
                                       : (dm ? std::string(dm->get_string("record_id").value_or("")) : std::string{});
            if (!rid.empty()) rec_ids.insert(rid);
            json::Object ao;
            ao.emplace("descriptor_id", std::string(d.get_string("id").value_or("")));
            ao.emplace("record_id", rid);
            ao.emplace("quote", std::string(d.get_string("value").value_or("")));
            ao.emplace("utf8_byte_start", pm ? std::string(pm->get_string("utf8_byte_start").value_or("0")) : "0");
            ao.emplace("utf8_byte_end_exclusive",
                       pm ? std::string(pm->get_string("utf8_byte_end_exclusive").value_or("0")) : "0");
            ao.emplace("occurrence", pm ? std::string(pm->get_string("occurrence").value_or("1")) : "1");
            anchors.push_back(json::Value{std::move(ao)});
        }
        return {anchors, rec_ids};
    };

    auto get_dim = [&](const std::string& target_id, std::string_view dim) -> std::string {
        const auto it = descs_by_target.find(target_id);
        if (it == descs_by_target.end()) return {};
        for (const auto& d : it->second) {
            if (d.get_string("dimension") == dim) {
                return std::string(d.get_string("value").value_or(""));
            }
        }
        return {};
    };

    auto get_field = [&](const std::string& target_id,
                         const json::Value* meta_obj,
                         std::string_view dim) -> std::string {
        const std::string dv = get_dim(target_id, dim);
        if (!dv.empty()) return dv;
        if (meta_obj) {
            return std::string(meta_obj->get_string(dim).value_or(""));
        }
        return {};
    };

    auto split_csv_arr = [&](std::string_view csv) -> json::Array {
        json::Array arr;
        std::size_t pos = 0;
        while (pos < csv.size()) {
            const auto comma = csv.find(',', pos);
            const auto item = trim_ws((comma == std::string_view::npos) ? csv.substr(pos) : csv.substr(pos, comma - pos));
            if (!item.empty()) arr.emplace_back(std::string(item));
            if (comma == std::string_view::npos) break;
            pos = comma + 1;
        }
        return arr;
    };

    const std::string space_prefix = std::format("{}_", space_id);
    auto infer_local_id = [&](const std::string& full_id, const json::Value* meta_obj) -> std::string {
        if (meta_obj) {
            const auto lid = meta_obj->get_string("local_id").value_or("");
            if (!lid.empty()) return std::string(lid);
        }
        if (full_id.starts_with(space_prefix)) {
            return full_id.substr(space_prefix.size());
        }
        return full_id;
    };

    std::size_t assertion_anchor_count = 0;
    std::size_t finding_anchor_count = 0;
    std::size_t question_anchor_count = 0;
    std::size_t relation_anchor_count = 0;
    std::size_t analytical_rel_count = 0;
    std::size_t support_rel_count = 0;

    json::Array assertions;
    json::Array findings;
    json::Array open_questions;
    json::Array limitations;
    json::Array divergences;
    json::Array convergences;

    if (const auto* idents = st.find("identities"); idents && idents->as_array()) {
        for (const auto& id : *idents->as_array()) {
            const std::string iid = std::string(id.get_string("id").value_or(""));
            const auto* imeta = id.find("metadata");
            const std::string item_type = imeta ? std::string(imeta->get_string("rrsw_item_type").value_or("")) : "";

            if (item_type == "assertion") {
                auto [anchors, rec_ids] = extract_anchors(iid);
                assertion_anchor_count += anchors.size();
                const std::string ep_cls = get_field(iid, imeta, "epistemic_class");
                const std::string content = get_field(iid, imeta, "content");
                const std::string temp = get_field(iid, imeta, "temporality");
                const std::string notes = get_field(iid, imeta, "notes");
                const std::string kind = imeta ? std::string(imeta->get_string("assertion_kind").value_or("")) : "";
                json::Array rids_arr;
                for (const auto& r : rec_ids) rids_arr.emplace_back(r);

                json::Object ao;
                ao.emplace("id", iid);
                ao.emplace("local_id", infer_local_id(iid, imeta));
                ao.emplace("kind", kind);
                ao.emplace("epistemic_class", ep_cls);
                ao.emplace("content", content);
                ao.emplace("temporality", temp);
                ao.emplace("notes", notes);
                ao.emplace("subjects", json::Value{split_csv_arr(get_field(iid, imeta, "subjects"))});
                ao.emplace("objects", json::Value{split_csv_arr(get_field(iid, imeta, "objects"))});
                ao.emplace("source_record_ids", json::Value{std::move(rids_arr)});
                ao.emplace("anchors", json::Value{std::move(anchors)});
                if (const auto* prov = id.find("provenance")) ao.emplace("provenance", *prov);

                if (ep_cls == "divergence" || kind == "divergence") {
                    divergences.push_back(json::Value{ao});
                }
                if (rec_ids.size() >= 2) {
                    convergences.push_back(json::Value{ao});
                }
                assertions.push_back(json::Value{std::move(ao)});
            } else if (item_type == "finding") {
                auto [anchors, rec_ids] = extract_anchors(iid);
                finding_anchor_count += anchors.size();
                json::Object fo;
                fo.emplace("id", iid);
                fo.emplace("local_id", infer_local_id(iid, imeta));
                fo.emplace("title", get_field(iid, imeta, "label"));
                fo.emplace("kind", get_field(iid, imeta, "finding_kind"));
                fo.emplace("antecedent_state", get_field(iid, imeta, "antecedent_state"));
                fo.emplace("process", get_field(iid, imeta, "process"));
                fo.emplace("resulting_state", get_field(iid, imeta, "resulting_state"));
                fo.emplace("conditions", get_field(iid, imeta, "conditions"));
                fo.emplace("triggers", get_field(iid, imeta, "triggers"));
                fo.emplace("mechanisms", get_field(iid, imeta, "mechanisms"));
                fo.emplace("alternative_explanations", get_field(iid, imeta, "alternative_explanations"));
                fo.emplace("support_summary", get_field(iid, imeta, "support_summary"));
                fo.emplace("gaps", get_field(iid, imeta, "gaps"));
                fo.emplace("anchors", json::Value{std::move(anchors)});
                if (const auto* prov = id.find("provenance")) fo.emplace("provenance", *prov);

                // Find supported assertion IDs via supported_by relations
                json::Array sup_ids;
                if (const auto* rels = st.find("relations"); rels && rels->as_array()) {
                    for (const auto& r : *rels->as_array()) {
                        if (r.get_string("source_id") == iid && r.get_string("kind") == "supported_by") {
                            sup_ids.emplace_back(std::string(r.get_string("target_id").value_or("")));
                        }
                    }
                }
                fo.emplace("supported_assertion_ids", json::Value{std::move(sup_ids)});
                findings.push_back(json::Value{std::move(fo)});
            } else if (item_type == "open_question") {
                auto [anchors, _] = extract_anchors(iid);
                question_anchor_count += anchors.size();
                json::Object qo;
                qo.emplace("id", iid);
                qo.emplace("local_id", infer_local_id(iid, imeta));
                qo.emplace("question", get_field(iid, imeta, "question"));
                qo.emplace("rationale", get_field(iid, imeta, "rationale"));
                qo.emplace("related_ids", json::Value{split_csv_arr(get_field(iid, imeta, "related_ids"))});
                qo.emplace("anchors", json::Value{std::move(anchors)});
                open_questions.push_back(json::Value{std::move(qo)});
            } else if (item_type == "limitation") {
                json::Object lo;
                lo.emplace("id", iid);
                lo.emplace("local_id", infer_local_id(iid, imeta));
                lo.emplace("description", get_field(iid, imeta, "description"));
                lo.emplace("scope", get_field(iid, imeta, "scope"));
                limitations.push_back(json::Value{std::move(lo)});
            }
        }
    }

    json::Array relations;
    if (const auto* rels = st.find("relations"); rels && rels->as_array()) {
        for (const auto& r : *rels->as_array()) {
            const std::string rid = std::string(r.get_string("id").value_or(""));
            const std::string rkind = std::string(r.get_string("kind").value_or(""));
            if (rkind == "supported_by") ++support_rel_count;
            else ++analytical_rel_count;

            auto [anchors, _] = extract_anchors(rid);
            relation_anchor_count += anchors.size();
            const auto* rm = r.find("metadata");
            json::Object ro;
            ro.emplace("id", rid);
            ro.emplace("local_id", infer_local_id(rid, rm));
            ro.emplace("kind", rkind);
            ro.emplace("source_id", std::string(r.get_string("source_id").value_or("")));
            ro.emplace("target_id", std::string(r.get_string("target_id").value_or("")));
            ro.emplace("origin", rm ? std::string(rm->get_string("relation_origin").value_or("inferred")) : "inferred");
            ro.emplace("notes", rm ? std::string(rm->get_string("notes").value_or("")) : "");
            ro.emplace("anchors", json::Value{std::move(anchors)});
            relations.push_back(json::Value{std::move(ro)});
        }
    }

    auto arr_count = [&](std::string_view key) -> std::int64_t {
        const auto* v = st.find(key);
        return (v && v->as_array()) ? static_cast<std::int64_t>(v->as_array()->size()) : 0;
    };
    json::Object rcounts;
    rcounts.emplace("identities", arr_count("identities"));
    rcounts.emplace("descriptors", arr_count("descriptors"));
    rcounts.emplace("relations", arr_count("relations"));
    rcounts.emplace("analytical_relations", static_cast<std::int64_t>(analytical_rel_count));
    rcounts.emplace("support_relations", static_cast<std::int64_t>(support_rel_count));
    rcounts.emplace("materialities", arr_count("materialities"));
    rcounts.emplace("contexts", arr_count("contexts"));
    rcounts.emplace("assertion_anchors", static_cast<std::int64_t>(assertion_anchor_count));
    rcounts.emplace("relation_anchors", static_cast<std::int64_t>(relation_anchor_count));
    rcounts.emplace("finding_anchors", static_cast<std::int64_t>(finding_anchor_count));
    rcounts.emplace("question_anchors", static_cast<std::int64_t>(question_anchor_count));
    rcounts.emplace("total_anchors",
                    static_cast<std::int64_t>(assertion_anchor_count + relation_anchor_count +
                                              finding_anchor_count + question_anchor_count));

    json::Object out;
    out.emplace("ok", true);
    out.emplace("space_id", std::string(space_id));
    out.emplace("state_id", std::string(st.get_string("state_id").value_or("")));
    out.emplace("state_digest", std::string(st.get_string("state_digest").value_or("")));
    if (const auto* sm = st.find("metadata")) out.emplace("metadata", *sm);
    if (const auto* cs = st.find("constituent_states")) out.emplace("constituent_states", *cs);
    out.emplace("resource_counts", json::Value{std::move(rcounts)});
    out.emplace("primary_sources", json::Value{std::move(primary_sources)});
    out.emplace("assertions", json::Value{std::move(assertions)});
    out.emplace("findings", json::Value{std::move(findings)});
    out.emplace("relations", json::Value{std::move(relations)});
    out.emplace("open_questions", json::Value{std::move(open_questions)});
    out.emplace("limitations", json::Value{std::move(limitations)});
    out.emplace("convergences", json::Value{std::move(convergences)});
    out.emplace("divergences", json::Value{std::move(divergences)});
    return json_response(json::Value{std::move(out)});
}

}  // namespace rrsw::research
