#include "rrsw/ingest.hpp"
#include "rrsw/process.hpp"
#include "rrsw/sha256.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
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

namespace rrsw::ingest {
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
    if (!ifs) {
        return std::unexpected(std::format("Cannot open file '{}'", p.string()));
    }
    return std::string(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
}

[[nodiscard]] std::expected<void, std::string> write_file_bytes(
    const std::filesystem::path& p, std::string_view data) {
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        return std::unexpected(std::format("Cannot write file '{}'", p.string()));
    }
    ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
    ofs.flush();
    if (!ofs) {
        return std::unexpected(std::format("Failed writing file '{}'", p.string()));
    }
    return {};
}

[[nodiscard]] http::HttpResponse json_ok_response(const json::Value& body, int status = 200, std::string reason = "OK") {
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

[[nodiscard]] bool is_supported_op(std::string_view op) noexcept {
    return op == "create_space" || op == "register_materiality" ||
           op == "constitute_identity" || op == "characterize" ||
           op == "relate" || op == "define_context" ||
           op == "transition_status" || op == "compose_spaces" ||
           op == "correspond";
}

[[nodiscard]] bool op_requires_materiality_ids(std::string_view op) noexcept {
    return op == "constitute_identity" || op == "characterize" ||
           op == "relate" || op == "define_context" ||
           op == "transition_status" || op == "correspond";
}

[[nodiscard]] std::optional<std::size_t> parse_byte_offset(const json::Value* v) {
    if (!v) return std::nullopt;
    if (const auto iv = v->as_int(); iv.has_value() && *iv >= 0) {
        return static_cast<std::size_t>(*iv);
    }
    if (const auto sv = v->as_string(); sv.has_value() && !sv->empty()) {
        std::size_t out = 0;
        const auto [ptr, ec] = std::from_chars(sv->data(), sv->data() + sv->size(), out);
        if (ec == std::errc{} && ptr == sv->data() + sv->size()) {
            return out;
        }
    }
    return std::nullopt;
}

struct ScopedTempDir {
    std::filesystem::path path;
    ScopedTempDir() = default;
    explicit ScopedTempDir(std::filesystem::path p) : path(std::move(p)) {}
    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;
    ScopedTempDir(ScopedTempDir&& other) noexcept : path(std::exchange(other.path, {})) {}
    ScopedTempDir& operator=(ScopedTempDir&& other) noexcept {
        if (this != &other) {
            if (!path.empty()) {
                std::error_code ec;
                std::filesystem::remove_all(path, ec);
            }
            path = std::exchange(other.path, {});
        }
        return *this;
    }
    ~ScopedTempDir() {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
};

[[nodiscard]] std::expected<ScopedTempDir, std::string> make_temp_dir() {
    std::string tmpl = (std::filesystem::temp_directory_path() / "rrsw-stage-XXXXXX").string();
    char* created = ::mkdtemp(tmpl.data());
    if (created == nullptr) {
        return std::unexpected("Failed to create temporary staging directory");
    }
    return ScopedTempDir{std::filesystem::path(created)};
}

struct MaterialityTextInfo {
    std::string id;
    std::string text_utf8;
};

void add_error(json::Array& errors, std::size_t idx, std::string code, std::string message) {
    json::Object e;
    e.emplace("op_index", static_cast<std::int64_t>(idx));
    e.emplace("code", std::move(code));
    e.emplace("message", std::move(message));
    errors.push_back(json::Value{std::move(e)});
}

void add_warning(json::Array& warnings, std::size_t idx, std::string code, std::string message) {
    json::Object w;
    w.emplace("op_index", static_cast<std::int64_t>(idx));
    w.emplace("code", std::move(code));
    w.emplace("message", std::move(message));
    warnings.push_back(json::Value{std::move(w)});
}

}  // namespace

bool is_valid_proposal_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 96) {
        return false;
    }
    for (const unsigned char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) return false;
    }
    return true;
}

bool is_valid_utf8(std::string_view bytes) noexcept {
    std::size_t i = 0;
    while (i < bytes.size()) {
        const unsigned char c = static_cast<unsigned char>(bytes[i]);
        if (c == 0x00u) {
            return false;
        }
        if (c <= 0x7Fu) {
            ++i;
            continue;
        }
        std::size_t len = 0;
        std::uint32_t cp = 0;
        std::uint32_t min_cp = 0;
        if ((c & 0xE0u) == 0xC0u) {
            len = 2;
            cp = c & 0x1Fu;
            min_cp = 0x80u;
        } else if ((c & 0xF0u) == 0xE0u) {
            len = 3;
            cp = c & 0x0Fu;
            min_cp = 0x800u;
        } else if ((c & 0xF8u) == 0xF0u) {
            len = 4;
            cp = c & 0x07u;
            min_cp = 0x10000u;
        } else {
            return false;
        }
        if (i + len > bytes.size()) {
            return false;
        }
        for (std::size_t j = 1; j < len; ++j) {
            const unsigned char cc = static_cast<unsigned char>(bytes[i + j]);
            if ((cc & 0xC0u) != 0x80u) {
                return false;
            }
            cp = (cp << 6u) | (cc & 0x3Fu);
        }
        if (cp < min_cp || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            return false;
        }
        i += len;
    }
    return true;
}

json::Value analyze_proposal(std::string_view raw_json) {
    json::Object out;
    json::Array errors;
    json::Array warnings;
    json::Array materialities;
    json::Array identities;
    json::Array descriptors;
    json::Array relations;
    json::Array contexts;
    json::Array correspondences;
    json::Array other_ops;
    json::Array operations_summary;

    std::set<std::string> target_spaces;
    std::set<std::string> created_spaces;
    std::set<std::string> composed_spaces;
    std::set<std::string> elaborators;
    std::set<std::string> compose_targets;
    std::size_t pending_auth_count = 0;

    // Per-space in-batch state tracking for ordering checks
    std::map<std::string, std::set<std::string>> batch_mats;
    std::map<std::string, std::set<std::string>> batch_idents;
    std::map<std::string, std::map<std::string, std::string>> mat_texts;  // space_id -> mat_id -> text_utf8

    auto parsed = json::parse(raw_json);
    if (!parsed) {
        add_error(errors, 0, "INVALID_JSON", std::format("JSON inválido: {}", parsed.error()));
        out.emplace("conforming", false);
        out.emplace("errors", json::Value{std::move(errors)});
        out.emplace("warnings", json::Value{std::move(warnings)});
        out.emplace("operation_count", 0);
        out.emplace("root_space_id", "");
        out.emplace("target_spaces", json::Array{});
        out.emplace("created_spaces", json::Array{});
        out.emplace("elaborators", json::Array{});
        out.emplace("pending_authorization_count", 0);
        out.emplace("materialities", json::Array{});
        out.emplace("identities", json::Array{});
        out.emplace("descriptors", json::Array{});
        out.emplace("relations", json::Array{});
        out.emplace("contexts", json::Array{});
        out.emplace("correspondences", json::Array{});
        out.emplace("other_ops", json::Array{});
        out.emplace("operations_summary", json::Array{});
        return json::Value{std::move(out)};
    }

    const auto* arr = parsed->as_array();
    if (!arr || arr->empty()) {
        add_error(errors, 0, "INVALID_SHAPE", "O arquivo de ingestão deve ser um array JSON não vazio de operações rrsk/0.1");
        out.emplace("conforming", false);
        out.emplace("errors", json::Value{std::move(errors)});
        out.emplace("warnings", json::Value{std::move(warnings)});
        out.emplace("operation_count", 0);
        out.emplace("root_space_id", "");
        out.emplace("target_spaces", json::Array{});
        out.emplace("created_spaces", json::Array{});
        out.emplace("elaborators", json::Array{});
        out.emplace("pending_authorization_count", 0);
        out.emplace("materialities", json::Array{});
        out.emplace("identities", json::Array{});
        out.emplace("descriptors", json::Array{});
        out.emplace("relations", json::Array{});
        out.emplace("contexts", json::Array{});
        out.emplace("correspondences", json::Array{});
        out.emplace("other_ops", json::Array{});
        out.emplace("operations_summary", json::Array{});
        return json::Value{std::move(out)};
    }

    std::set<std::string> all_batch_registered_mats;
    for (const auto& item : *arr) {
        if (item.get_string("op") == "register_materiality") {
            if (const auto* pv = item.find("params")) {
                if (const auto mid = pv->get_string("id"); mid && !mid->empty()) {
                    all_batch_registered_mats.emplace(*mid);
                }
            }
        }
    }

    for (std::size_t i = 0; i < arr->size(); ++i) {
        const auto& item = (*arr)[i];
        const auto* obj = item.as_object();
        if (!obj) {
            add_error(errors, i, "INVALID_OP_OBJECT", "Cada item da sequência deve ser um objeto JSON");
            continue;
        }

        const auto contract = item.get_string("contract");
        if (!contract || *contract != "rrsk/0.1") {
            add_error(errors, i, "UNSUPPORTED_CONTRACT", "Campo 'contract' deve ser exatamente 'rrsk/0.1'");
        }

        const auto op = item.get_string("op");
        if (!op || !is_supported_op(*op)) {
            add_error(errors, i, "UNSUPPORTED_OP",
                      std::format("Operação '{}' não reconhecida no contrato rrsk/0.1", op.value_or("")));
            continue;
        }

        const auto* params_val = item.find("params");
        const auto* params_obj = params_val ? params_val->as_object() : nullptr;
        if (!params_obj) {
            add_error(errors, i, "MISSING_PARAMS", "Operação sem objeto 'params'");
            continue;
        }

        auto space_id_sv = params_val->get_string("space_id");
        if (!space_id_sv && *op == "compose_spaces") {
            space_id_sv = params_val->get_string("new_space_id");
        }
        const std::string space_id = space_id_sv ? std::string(*space_id_sv) : std::string{};
        if (space_id.empty()) {
            add_error(errors, i, "MISSING_SPACE_ID",
                      *op == "compose_spaces"
                          ? "Campo obrigatório 'params.new_space_id' ausente ou vazio"
                          : "Campo obrigatório 'params.space_id' ausente ou vazio");
        } else {
            target_spaces.insert(space_id);
        }

        // Validate provenance
        const auto* prov_val = params_val->find("provenance");
        const auto* prov_obj = prov_val ? prov_val->as_object() : nullptr;
        std::string method;
        std::string elaborated_by;
        std::string authorized_by;
        std::string timestamp;
        std::string rationale_ref;
        json::Array mat_ids_arr;
        std::string evidence_quote;
        std::optional<std::size_t> byte_start;
        std::optional<std::size_t> byte_end;
        std::optional<bool> quote_verified;

        if (!prov_obj) {
            add_error(errors, i, "MISSING_PROVENANCE", "Campo obrigatório 'params.provenance' ausente");
        } else {
            method = std::string(prov_val->get_string("method").value_or(""));
            elaborated_by = std::string(prov_val->get_string("elaborated_by").value_or(""));
            authorized_by = std::string(prov_val->get_string("authorized_by").value_or(""));
            timestamp = std::string(prov_val->get_string("timestamp").value_or(""));
            rationale_ref = std::string(prov_val->get_string("rationale_ref").value_or(""));

            if (trim_ws(method).empty() || trim_ws(elaborated_by).empty() || trim_ws(timestamp).empty()) {
                add_error(errors, i, "INCOMPLETE_PROVENANCE",
                          "Proveniência requer 'method', 'elaborated_by' e 'timestamp' não vazios");
            } else {
                elaborators.insert(elaborated_by);
            }
            if (trim_ws(authorized_by).empty()) {
                ++pending_auth_count;
            }

            if (const auto* mids = prov_val->find("materiality_ids"); mids && mids->as_array()) {
                mat_ids_arr = *mids->as_array();
            }
            if (op_requires_materiality_ids(*op) && mat_ids_arr.empty()) {
                add_error(errors, i, "MISSING_MATERIALITY_REF",
                          std::format("Operação '{}' exige ao menos uma materialidade em provenance.materiality_ids", *op));
            }

            // Check materiality references within newly created spaces (or composed spaces referencing batch mats)
            const bool space_created_in_batch = created_spaces.contains(space_id) && !composed_spaces.contains(space_id);
            const bool is_composed_space = composed_spaces.contains(space_id);
            for (const auto& mid_val : mat_ids_arr) {
                const auto mid = mid_val.as_string();
                if (!mid || mid->empty()) {
                    add_error(errors, i, "INVALID_MATERIALITY_ID", "Elemento inválido em provenance.materiality_ids");
                    continue;
                }
                if (space_created_in_batch && !is_composed_space && !batch_mats[space_id].contains(std::string(*mid))) {
                    add_error(errors, i, "OUT_OF_ORDER_MATERIALITY",
                              std::format("Materialidade '{}' referenciada antes de ser registrada no espaço '{}'", *mid, space_id));
                } else if (is_composed_space && !batch_mats[space_id].contains(std::string(*mid)) &&
                           all_batch_registered_mats.contains(std::string(*mid))) {
                    add_error(errors, i, "OUT_OF_ORDER_MATERIALITY",
                              std::format("Materialidade '{}' do lote não foi composta antes do uso em '{}'", *mid, space_id));
                }
            }

            if (const auto* pmeta = prov_val->find("metadata"); pmeta && pmeta->is_object()) {
                evidence_quote = std::string(pmeta->get_string("evidence_quote").value_or(""));
                byte_start = parse_byte_offset(pmeta->find("utf8_byte_start"));
                byte_end = parse_byte_offset(pmeta->find("utf8_byte_end_exclusive"));

                if (!evidence_quote.empty() && byte_start.has_value() && byte_end.has_value()) {
                    for (const auto& mid_val : mat_ids_arr) {
                        const auto mid = mid_val.as_string();
                        if (!mid) continue;
                        const auto sp_it = mat_texts.find(space_id);
                        if (sp_it == mat_texts.end()) continue;
                        const auto mt_it = sp_it->second.find(std::string(*mid));
                        if (mt_it == sp_it->second.end()) continue;
                        const auto& txt = mt_it->second;
                        if (*byte_start <= *byte_end && *byte_end <= txt.size()) {
                            const bool ok = (txt.substr(*byte_start, *byte_end - *byte_start) == evidence_quote);
                            quote_verified = ok;
                            if (!ok) {
                                add_warning(warnings, i, "QUOTE_OFFSET_MISMATCH",
                                            std::format("Trecho citado não coincide com os bytes [{}, {}) de '{}'",
                                                        *byte_start, *byte_end, *mid));
                            }
                        } else {
                            quote_verified = false;
                            add_warning(warnings, i, "QUOTE_OFFSET_OUT_OF_RANGE",
                                        std::format("Intervalo de bytes [{}, {}) fora dos limites de '{}'",
                                                    *byte_start, *byte_end, *mid));
                        }
                        break;
                    }
                }
            }
        }

        const std::string res_id = std::string(params_val->get_string("id").value_or(""));

        json::Object summary_item;
        summary_item.emplace("index", static_cast<std::int64_t>(i));
        summary_item.emplace("op", std::string(*op));
        summary_item.emplace("space_id", space_id);
        summary_item.emplace("id", res_id);
        operations_summary.push_back(json::Value{std::move(summary_item)});

        auto build_prov_view = [&]() -> json::Object {
            json::Object pv;
            pv.emplace("method", method);
            pv.emplace("elaborated_by", elaborated_by);
            pv.emplace("authorized_by", authorized_by);
            pv.emplace("timestamp", timestamp);
            pv.emplace("rationale_ref", rationale_ref);
            pv.emplace("materiality_ids", json::Value{mat_ids_arr});
            if (!evidence_quote.empty()) pv.emplace("evidence_quote", evidence_quote);
            if (byte_start.has_value()) pv.emplace("utf8_byte_start", static_cast<std::int64_t>(*byte_start));
            if (byte_end.has_value()) pv.emplace("utf8_byte_end_exclusive", static_cast<std::int64_t>(*byte_end));
            if (quote_verified.has_value()) pv.emplace("quote_verified", *quote_verified);
            if (prov_val) {
                if (const auto* pm = prov_val->find("metadata"); pm && pm->is_object()) {
                    pv.emplace("metadata", *pm);
                }
            }
            return pv;
        };

        const bool space_created_in_batch = created_spaces.contains(space_id) && !composed_spaces.contains(space_id);

        if (*op == "create_space") {
            if (!space_id.empty()) {
                if (created_spaces.contains(space_id)) {
                    add_error(errors, i, "DUPLICATE_CREATE_SPACE",
                              std::format("Espaço '{}' criado mais de uma vez na mesma proposta", space_id));
                }
                created_spaces.insert(space_id);
            }
            json::Object o;
            o.emplace("op_index", static_cast<std::int64_t>(i));
            o.emplace("op", std::string(*op));
            o.emplace("space_id", space_id);
            if (const auto* md = params_val->find("metadata")) o.emplace("metadata", *md);
            o.emplace("provenance", json::Value{build_prov_view()});
            other_ops.push_back(json::Value{std::move(o)});
        } else if (*op == "register_materiality") {
            const std::string kind = std::string(params_val->get_string("kind").value_or(""));
            const std::string locator = std::string(params_val->get_string("locator").value_or(""));
            const std::string digest = std::string(params_val->get_string("digest").value_or(""));
            if (res_id.empty() || kind.empty() || locator.empty() || digest.empty()) {
                add_error(errors, i, "INVALID_MATERIALITY_PARAMS",
                          "register_materiality requer 'id', 'kind', 'locator' e 'digest'");
            } else if (!space_id.empty()) {
                batch_mats[space_id].insert(res_id);
            }

            std::string text_utf8;
            std::string filename;
            std::string source;
            std::optional<bool> digest_verified;
            std::string computed_sha256;
            if (const auto* md = params_val->find("metadata"); md && md->is_object()) {
                text_utf8 = std::string(md->get_string("text_utf8").value_or(""));
                filename = std::string(md->get_string("filename").value_or(""));
                source = std::string(md->get_string("source").value_or(""));
                if (!text_utf8.empty()) {
                    computed_sha256 = crypto::sha256_hex(text_utf8);
                    digest_verified = (computed_sha256 == digest);
                    if (!*digest_verified) {
                        add_error(errors, i, "MATERIALITY_DIGEST_MISMATCH",
                                  std::format("Digest SHA-256 de '{}' não confere com text_utf8 (esperado {}, calculado {})",
                                              res_id, digest, computed_sha256));
                    }
                    if (!space_id.empty() && !res_id.empty()) {
                        mat_texts[space_id][res_id] = text_utf8;
                    }
                }
            }

            json::Object m;
            m.emplace("op_index", static_cast<std::int64_t>(i));
            m.emplace("space_id", space_id);
            m.emplace("id", res_id);
            m.emplace("kind", kind);
            m.emplace("locator", locator);
            m.emplace("digest", digest);
            if (!computed_sha256.empty()) m.emplace("computed_sha256", computed_sha256);
            if (digest_verified.has_value()) m.emplace("digest_verified", *digest_verified);
            if (!text_utf8.empty()) m.emplace("text_utf8", text_utf8);
            if (!filename.empty()) m.emplace("filename", filename);
            if (!source.empty()) m.emplace("source", source);
            if (const auto* md = params_val->find("metadata")) m.emplace("metadata", *md);
            m.emplace("provenance", json::Value{build_prov_view()});
            materialities.push_back(json::Value{std::move(m)});
        } else if (*op == "constitute_identity") {
            if (res_id.empty()) {
                add_error(errors, i, "MISSING_RESOURCE_ID", "constitute_identity requer 'id'");
            } else if (!space_id.empty()) {
                batch_idents[space_id].insert(res_id);
            }
            json::Object id_obj;
            id_obj.emplace("op_index", static_cast<std::int64_t>(i));
            id_obj.emplace("space_id", space_id);
            id_obj.emplace("id", res_id);
            if (const auto* md = params_val->find("metadata")) id_obj.emplace("metadata", *md);
            id_obj.emplace("provenance", json::Value{build_prov_view()});
            identities.push_back(json::Value{std::move(id_obj)});
        } else if (*op == "characterize") {
            const std::string target_id = std::string(params_val->get_string("target_id").value_or(""));
            const std::string dimension = std::string(params_val->get_string("dimension").value_or(""));
            const std::string value = std::string(params_val->get_string("value").value_or(""));
            if (target_id.empty() || dimension.empty() || value.empty()) {
                add_error(errors, i, "INVALID_DESCRIPTOR_PARAMS",
                          "characterize requer 'target_id', 'dimension' e 'value'");
            } else if (space_created_in_batch && !batch_idents[space_id].contains(target_id)) {
                add_error(errors, i, "OUT_OF_ORDER_TARGET",
                          std::format("Descritor '{}' referencia identidade '{}' antes de sua constituição", res_id, target_id));
            }
            json::Object d;
            d.emplace("op_index", static_cast<std::int64_t>(i));
            d.emplace("space_id", space_id);
            d.emplace("id", res_id);
            d.emplace("target_id", target_id);
            d.emplace("dimension", dimension);
            d.emplace("value", value);
            if (const auto* md = params_val->find("metadata")) d.emplace("metadata", *md);
            d.emplace("provenance", json::Value{build_prov_view()});
            descriptors.push_back(json::Value{std::move(d)});
        } else if (*op == "relate") {
            const std::string kind = std::string(params_val->get_string("kind").value_or(""));
            const std::string source_id = std::string(params_val->get_string("source_id").value_or(""));
            const std::string target_id = std::string(params_val->get_string("target_id").value_or(""));
            if (kind.empty() || source_id.empty() || target_id.empty()) {
                add_error(errors, i, "INVALID_RELATION_PARAMS",
                          "relate requer 'kind', 'source_id' e 'target_id'");
            } else if (space_created_in_batch) {
                if (!batch_idents[space_id].contains(source_id)) {
                    add_error(errors, i, "OUT_OF_ORDER_SOURCE",
                              std::format("Relação '{}' referencia origem '{}' antes de sua constituição", res_id, source_id));
                }
                if (!batch_idents[space_id].contains(target_id)) {
                    add_error(errors, i, "OUT_OF_ORDER_TARGET",
                              std::format("Relação '{}' referencia destino '{}' antes de sua constituição", res_id, target_id));
                }
            }
            json::Object r;
            r.emplace("op_index", static_cast<std::int64_t>(i));
            r.emplace("space_id", space_id);
            r.emplace("id", res_id);
            r.emplace("kind", kind);
            r.emplace("source_id", source_id);
            r.emplace("target_id", target_id);
            if (const auto* md = params_val->find("metadata")) r.emplace("metadata", *md);
            r.emplace("provenance", json::Value{build_prov_view()});
            relations.push_back(json::Value{std::move(r)});
        } else if (*op == "define_context") {
            json::Object c;
            c.emplace("op_index", static_cast<std::int64_t>(i));
            c.emplace("space_id", space_id);
            c.emplace("id", res_id);
            c.emplace("kind", std::string(params_val->get_string("kind").value_or("")));
            if (const auto* mem = params_val->find("member_ids")) c.emplace("member_ids", *mem);
            if (const auto* md = params_val->find("metadata")) c.emplace("metadata", *md);
            c.emplace("provenance", json::Value{build_prov_view()});
            contexts.push_back(json::Value{std::move(c)});
        } else if (*op == "correspond") {
            json::Object c;
            c.emplace("op_index", static_cast<std::int64_t>(i));
            c.emplace("space_id", space_id);
            c.emplace("id", res_id);
            c.emplace("kind", std::string(params_val->get_string("kind").value_or("")));
            c.emplace("left_state_id", std::string(params_val->get_string("left_state_id").value_or("")));
            c.emplace("left_resource_id", std::string(params_val->get_string("left_resource_id").value_or("")));
            c.emplace("right_state_id", std::string(params_val->get_string("right_state_id").value_or("")));
            c.emplace("right_resource_id", std::string(params_val->get_string("right_resource_id").value_or("")));
            if (const auto* md = params_val->find("metadata")) c.emplace("metadata", *md);
            c.emplace("provenance", json::Value{build_prov_view()});
            correspondences.push_back(json::Value{std::move(c)});
        } else {
            if (*op == "compose_spaces" && !space_id.empty()) {
                created_spaces.insert(space_id);
                composed_spaces.insert(space_id);
                compose_targets.insert(space_id);
                if (const auto* cons = params_val->find("constituent_state_ids"); cons && cons->as_array()) {
                    for (const auto& cv : *cons->as_array()) {
                        if (const auto csv = cv.as_string()) {
                            const auto at = csv->find('@');
                            const std::string origin =
                                std::string(at == std::string_view::npos ? *csv : csv->substr(0, at));
                            for (const auto& [mid, mtxt] : mat_texts[origin]) {
                                mat_texts[space_id].insert_or_assign(mid, mtxt);
                            }
                            for (const auto& mid : batch_mats[origin]) {
                                batch_mats[space_id].insert(mid);
                            }
                        }
                    }
                }
            }
            json::Object o;
            o.emplace("op_index", static_cast<std::int64_t>(i));
            o.emplace("op", std::string(*op));
            o.emplace("space_id", space_id);
            o.emplace("id", res_id);
            if (const auto* md = params_val->find("metadata")) o.emplace("metadata", *md);
            o.emplace("provenance", json::Value{build_prov_view()});
            other_ops.push_back(json::Value{std::move(o)});
        }
    }

    std::string root_space_id;
    if (compose_targets.size() == 1) {
        root_space_id = *compose_targets.begin();
    } else if (target_spaces.size() == 1) {
        root_space_id = *target_spaces.begin();
    } else if (target_spaces.size() > 1) {
        add_error(errors, 0, "DISJOINT_MULTI_SPACE_BATCH",
                  "Lote referencia múltiplos espaços sem uma operação única de composição (compose_spaces) que garanta incorporação atômica");
    }

    auto to_json_array = [](const std::set<std::string>& s) {
        json::Array a;
        for (const auto& item : s) a.emplace_back(item);
        return json::Value{std::move(a)};
    };

    out.emplace("conforming", errors.empty());
    out.emplace("errors", json::Value{std::move(errors)});
    out.emplace("warnings", json::Value{std::move(warnings)});
    out.emplace("operation_count", arr->size());
    out.emplace("root_space_id", root_space_id);
    out.emplace("target_spaces", to_json_array(target_spaces));
    out.emplace("created_spaces", to_json_array(created_spaces));
    out.emplace("elaborators", to_json_array(elaborators));
    out.emplace("pending_authorization_count", pending_auth_count);
    out.emplace("materialities", json::Value{std::move(materialities)});
    out.emplace("identities", json::Value{std::move(identities)});
    out.emplace("descriptors", json::Value{std::move(descriptors)});
    out.emplace("relations", json::Value{std::move(relations)});
    out.emplace("contexts", json::Value{std::move(contexts)});
    out.emplace("correspondences", json::Value{std::move(correspondences)});
    out.emplace("other_ops", json::Value{std::move(other_ops)});
    out.emplace("operations_summary", json::Value{std::move(operations_summary)});
    return json::Value{std::move(out)};
}

ProposalStore::ProposalStore(std::filesystem::path ingest_dir)
    : ingest_dir_(std::move(ingest_dir)) {}

http::HttpResponse ProposalStore::list_proposals() const {
    std::lock_guard lock(mu_);
    std::error_code ec;
    json::Array list;

    if (std::filesystem::is_directory(ingest_dir_, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(ingest_dir_, ec)) {
            if (!entry.is_directory(ec)) continue;
            const auto meta_path = entry.path() / "meta.json";
            auto raw_meta = read_file_bytes(meta_path);
            if (!raw_meta) continue;
            auto parsed = json::parse(*raw_meta);
            if (parsed && parsed->is_object()) {
                list.push_back(std::move(*parsed));
            }
        }
    }

    std::sort(list.begin(), list.end(), [](const json::Value& a, const json::Value& b) {
        const auto ra = a.get_string("received_at").value_or("");
        const auto rb = b.get_string("received_at").value_or("");
        if (ra != rb) return ra > rb;
        return a.get_string("proposal_id").value_or("") > b.get_string("proposal_id").value_or("");
    });

    json::Object out;
    out.emplace("ok", true);
    out.emplace("proposals", json::Value{std::move(list)});
    return json_ok_response(json::Value{std::move(out)});
}

http::HttpResponse ProposalStore::stage_proposal(
    std::string_view filename,
    std::string_view raw_json,
    const identity::ActorContext& actor) {
    if (trim_ws(raw_json).empty()) {
        return http::json_error_response(
            400, "Bad Request", "EMPTY_PROPOSAL", "Proposal JSON content is empty");
    }

    const std::string original_sha = crypto::sha256_hex(raw_json);
    const json::Value analysis = analyze_proposal(raw_json);

    std::lock_guard lock(mu_);
    std::error_code ec;
    std::filesystem::create_directories(ingest_dir_, ec);
    if (ec) {
        return http::json_error_response(
            500, "Internal Server Error", "INGEST_IO_ERROR",
            std::format("Cannot create ingest directory '{}': {}", ingest_dir_.string(), ec.message()));
    }

    const std::string ts = current_utc_compact();
    const std::string short_hash = original_sha.substr(0, 8);
    std::string proposal_id = std::format("prop-{}-{}", ts, short_hash);
    for (int suffix = 1; std::filesystem::exists(ingest_dir_ / proposal_id, ec); ++suffix) {
        proposal_id = std::format("prop-{}-{}-{}", ts, short_hash, suffix);
    }

    const auto prop_dir = ingest_dir_ / proposal_id;
    std::filesystem::create_directories(prop_dir, ec);
    if (ec) {
        return http::json_error_response(
            500, "Internal Server Error", "INGEST_IO_ERROR",
            std::format("Cannot create proposal directory: {}", ec.message()));
    }

    if (auto w = write_file_bytes(prop_dir / "original.json", raw_json); !w) {
        return http::json_error_response(500, "Internal Server Error", "INGEST_IO_ERROR", w.error());
    }

    const std::string clean_filename = filename.empty()
                                           ? "proposal.json"
                                           : std::filesystem::path(filename).filename().string();

    json::Object meta;
    meta.emplace("proposal_id", proposal_id);
    meta.emplace("filename", clean_filename);
    meta.emplace("received_at", current_utc_iso8601());
    meta.emplace("original_sha256", original_sha);
    meta.emplace("status", "staged");
    meta.emplace("root_space_id", std::string(analysis.get_string("root_space_id").value_or("")));
    if (const auto* ts_arr = analysis.find("target_spaces")) {
        meta.emplace("target_spaces", *ts_arr);
    } else {
        meta.emplace("target_spaces", json::Array{});
    }
    meta.emplace("operation_count", analysis.get_int("operation_count").value_or(0));
    meta.emplace("conforming", analysis.get_bool("conforming").value_or(false));
    meta.emplace("staged_by", actor.identity.canonical_actor);
    meta.emplace("staged_os_identity", actor.identity.to_json());
    meta.emplace("authorized_by", "");
    meta.emplace("authorized_at", "");
    meta.emplace("authorization_note", "");
    meta.emplace("head_state_id", "");
    meta.emplace("state_digest", "");
    meta.emplace("applied_transitions", 0);
    meta.emplace("last_error", "");

    const json::Value meta_val{std::move(meta)};
    if (auto w = write_file_bytes(prop_dir / "meta.json", json::dump(meta_val, true) + "\n"); !w) {
        return http::json_error_response(500, "Internal Server Error", "INGEST_IO_ERROR", w.error());
    }

    json::Object out;
    out.emplace("ok", true);
    out.emplace("proposal", meta_val);
    out.emplace("analysis", analysis);
    out.emplace("raw_json_preserved", true);
    return json_ok_response(json::Value{std::move(out)}, 201, "Created");
}

http::HttpResponse ProposalStore::get_proposal(std::string_view proposal_id) const {
    if (!is_valid_proposal_id(proposal_id)) {
        return http::json_error_response(
            400, "Bad Request", "INVALID_PROPOSAL_ID", "Malformed proposal_id");
    }

    std::lock_guard lock(mu_);
    const auto prop_dir = ingest_dir_ / std::string(proposal_id);
    auto raw_meta = read_file_bytes(prop_dir / "meta.json");
    auto raw_orig = read_file_bytes(prop_dir / "original.json");
    if (!raw_meta || !raw_orig) {
        return http::json_error_response(
            404, "Not Found", "PROPOSAL_NOT_FOUND", "Proposal not found");
    }

    auto parsed_meta = json::parse(*raw_meta);
    if (!parsed_meta || !parsed_meta->is_object()) {
        return http::json_error_response(
            500, "Internal Server Error", "INGEST_IO_ERROR", "Corrupted proposal metadata");
    }

    const auto analysis = analyze_proposal(*raw_orig);

    json::Object out;
    out.emplace("ok", true);
    out.emplace("proposal", std::move(*parsed_meta));
    out.emplace("analysis", analysis);
    out.emplace("original_json", *raw_orig);
    return json_ok_response(json::Value{std::move(out)});
}

http::HttpResponse ProposalStore::incorporate_proposal(
    std::string_view proposal_id,
    std::string_view authorized_by,
    std::string_view authorization_note,
    bool confirm,
    const identity::ActorContext& actor,
    const std::filesystem::path& rrsk_bin,
    upstream::UpstreamClient& upstream_client,
    const http::ParsedUrl& upstream) {
    if (!is_valid_proposal_id(proposal_id)) {
        return http::json_error_response(
            400, "Bad Request", "INVALID_PROPOSAL_ID", "Malformed proposal_id");
    }
    if (!confirm) {
        return http::json_error_response(
            400,
            "Bad Request",
            "INVALID_PARAMETER",
            "Incorporation requires explicit 'confirm': true");
    }
    const auto resolved_auth = actor.resolve_actor(authorized_by, "authorized_by");
    if (!resolved_auth) {
        return http::json_error_response(
            403, "Forbidden", "IDENTITY_MISMATCH", resolved_auth.error());
    }
    const auto auth_trimmed = trim_ws(*resolved_auth);
    if (auth_trimmed.empty()) {
        return http::json_error_response(
            400,
            "Bad Request",
            "INVALID_PARAMETER",
            "Incorporation requires non-empty 'authorized_by' and explicit 'confirm': true");
    }
    if (rrsk_bin.empty() || ::access(rrsk_bin.c_str(), X_OK) != 0) {
        return http::json_error_response(
            503,
            "Service Unavailable",
            "RRSK_BINARY_UNAVAILABLE",
            "Executable 'rrsk' binary is not configured or unavailable for atomic batch staging (--rrsk-bin)");
    }

    std::string raw_orig;
    json::Object meta_obj;
    std::filesystem::path prop_dir;

    {
        std::lock_guard lock(mu_);
        prop_dir = ingest_dir_ / std::string(proposal_id);
        auto rm = read_file_bytes(prop_dir / "meta.json");
        auto ro = read_file_bytes(prop_dir / "original.json");
        if (!rm || !ro) {
            return http::json_error_response(
                404, "Not Found", "PROPOSAL_NOT_FOUND", "Proposal not found");
        }
        auto pm = json::parse(*rm);
        if (!pm || !pm->as_object()) {
            return http::json_error_response(
                500, "Internal Server Error", "INGEST_IO_ERROR", "Corrupted proposal metadata");
        }
        meta_obj = *pm->as_object();
        raw_orig = std::move(*ro);

        const auto st_it = meta_obj.find("status");
        if (st_it != meta_obj.end() && st_it->second.as_string() == "incorporated") {
            return http::json_error_response(
                409, "Conflict", "ALREADY_INCORPORATED",
                "This proposal has already been incorporated into RRS-K");
        }
    }

    const json::Value analysis = analyze_proposal(raw_orig);
    if (!analysis.get_bool("conforming").value_or(false)) {
        return http::json_error_response(
            422, "Unprocessable Entity", "INVALID_PROPOSAL",
            "Proposal failed structural conformity checks and cannot be incorporated");
    }

    const std::string root_space_id = std::string(analysis.get_string("root_space_id").value_or(""));
    if (root_space_id.empty()) {
        return http::json_error_response(
            422, "Unprocessable Entity", "INVALID_PROPOSAL",
            "Proposal does not resolve to a single atomic root_space_id");
    }

    auto parsed_ops = json::parse(raw_orig);
    if (!parsed_ops || !parsed_ops->as_array_mut()) {
        return http::json_error_response(
            422, "Unprocessable Entity", "INVALID_PROPOSAL", "Corrupted proposal JSON array");
    }

    const std::string original_sha = crypto::sha256_hex(raw_orig);
    const std::string authorized_at = current_utc_iso8601();
    const std::string auth_by_str(auth_trimmed);
    const std::string note_str(trim_ws(authorization_note));

    // Build authorized operation sequence preserving original elaboration provenance untouched
    for (auto& op_val : *parsed_ops->as_array_mut()) {
        auto* op_obj = op_val.as_object_mut();
        if (!op_obj) continue;
        auto* params = op_obj->at("params").as_object_mut();
        auto* prov = params->at("provenance").as_object_mut();

        const auto existing_auth = prov->find("authorized_by");
        if (existing_auth != prov->end() && existing_auth->second.is_string()) {
            const auto existing_sv = trim_ws(*existing_auth->second.as_string());
            if (!existing_sv.empty() && existing_sv != auth_by_str) {
                return http::json_error_response(
                    422,
                    "Unprocessable Entity",
                    "AUTHORIZATION_CONFLICT",
                    std::format("Operation already carries different authorized_by '{}'", existing_sv));
            }
        }
        prov->insert_or_assign("authorized_by", json::Value{auth_by_str});

        auto md_it = prov->find("metadata");
        if (md_it == prov->end() || !md_it->second.is_object()) {
            prov->insert_or_assign("metadata", json::Value{json::Object{}});
            md_it = prov->find("metadata");
        }
        auto* pmeta = md_it->second.as_object_mut();
        pmeta->insert_or_assign("authorization_status", json::Value{"authorized"});
        pmeta->insert_or_assign("authorized_at", json::Value{authorized_at});
        pmeta->insert_or_assign("original_proposal_sha256", json::Value{original_sha});
        actor.identity.stamp_string_metadata(*pmeta, actor.mode, actor.session_token_enabled);
        if (!note_str.empty()) {
            pmeta->insert_or_assign("authorization_note", json::Value{note_str});
        }
    }

    const std::string authorized_json = json::dump(*parsed_ops, true) + "\n";
    {
        std::lock_guard lock(mu_);
        if (auto w = write_file_bytes(prop_dir / "authorized.json", authorized_json); !w) {
            return http::json_error_response(500, "Internal Server Error", "INGEST_IO_ERROR", w.error());
        }
    }

    auto save_failure_meta = [&](std::string_view err_msg) {
        std::lock_guard lock(mu_);
        meta_obj.insert_or_assign("status", json::Value{"failed"});
        meta_obj.insert_or_assign("last_error", json::Value{std::string(err_msg)});
        (void)write_file_bytes(prop_dir / "meta.json", json::dump(json::Value{meta_obj}, true) + "\n");
    };

    // Query live RRS-K spaces to avoid conflicting creation and seed any existing spaces referenced
    const auto live_spaces_resp = upstream_client.forward(upstream, "GET", "/v0.1/spaces", "", "");
    if (live_spaces_resp.status != 200) {
        save_failure_meta("RRS-K upstream unavailable when checking existing spaces");
        return http::json_error_response(
            502, "Bad Gateway", "UPSTREAM_UNAVAILABLE",
            std::format("Failed to query live RRS-K spaces (HTTP {})", live_spaces_resp.status));
    }
    const auto live_spaces_json = json::parse(live_spaces_resp.body);
    std::set<std::string> live_space_ids;
    if (live_spaces_json) {
        if (const auto* res = live_spaces_json->find("result")) {
            if (const auto* sps = res->find("spaces"); sps && sps->as_array()) {
                for (const auto& sp : *sps->as_array()) {
                    if (const auto sid = sp.get_string("space_id"); sid && !sid->empty()) {
                        live_space_ids.emplace(*sid);
                    }
                }
            }
        }
    }

    std::set<std::string> created_spaces;
    if (const auto* cs = analysis.find("created_spaces"); cs && cs->as_array()) {
        for (const auto& v : *cs->as_array()) {
            if (const auto s = v.as_string()) created_spaces.emplace(*s);
        }
    }
    for (const auto& sp : created_spaces) {
        if (live_space_ids.contains(sp)) {
            const std::string msg = std::format("Target space '{}' already exists in live RRS-K store", sp);
            save_failure_meta(msg);
            return http::json_error_response(409, "Conflict", "SPACE_ALREADY_EXISTS", msg);
        }
    }

    std::set<std::string> seed_spaces;
    if (const auto* ts = analysis.find("target_spaces"); ts && ts->as_array()) {
        for (const auto& v : *ts->as_array()) {
            if (const auto s = v.as_string(); s && !created_spaces.contains(std::string(*s)) &&
                live_space_ids.contains(std::string(*s))) {
                seed_spaces.emplace(*s);
            }
        }
    }
    for (const auto& op_val : *parsed_ops->as_array()) {
        if (op_val.get_string("op") == "compose_spaces") {
            if (const auto* params = op_val.find("params")) {
                const auto* cons = params->find("constituent_state_ids");
                if (!cons) cons = params->find("constituents");
                if (cons && cons->as_array()) {
                    for (const auto& cv : *cons->as_array()) {
                        if (const auto csv = cv.as_string()) {
                            const auto at = csv->find('@');
                            const std::string origin = std::string(at == std::string_view::npos ? *csv : csv->substr(0, at));
                            if (!created_spaces.contains(origin) && live_space_ids.contains(origin)) {
                                seed_spaces.insert(origin);
                            }
                        }
                    }
                }
            }
        }
    }

    // Create isolated temporary staging directory and run `rrsk exec` + `export-bundle`
    auto tmp_dir = make_temp_dir();
    if (!tmp_dir) {
        save_failure_meta(tmp_dir.error());
        return http::json_error_response(500, "Internal Server Error", "STAGING_ERROR", tmp_dir.error());
    }

    const auto stage_store = tmp_dir->path / "stage_store.json";
    const auto auth_input_path = tmp_dir->path / "authorized.json";
    const auto stage_bundle_path = tmp_dir->path / "bundle.json";
    if (auto w = write_file_bytes(auth_input_path, authorized_json); !w) {
        save_failure_meta(w.error());
        return http::json_error_response(500, "Internal Server Error", "STAGING_ERROR", w.error());
    }

    const auto init_res = process::run_process(rrsk_bin, {"init", "--store", stage_store.string()});
    if (!init_res || init_res->exit_code != 0 || init_res->timed_out) {
        const std::string msg = init_res ? (init_res->stderr_text + init_res->stdout_text) : init_res.error();
        save_failure_meta(msg);
        return http::json_error_response(500, "Internal Server Error", "STAGING_INIT_FAILED", msg);
    }

    int dep_idx = 0;
    for (const auto& dep_space : seed_spaces) {
        const auto dep_resp = upstream_client.forward(
            upstream, "GET", std::format("/v0.1/spaces/{}/bundle", dep_space), "", "");
        if (dep_resp.status != 200) {
            const std::string msg = std::format(
                "Failed to fetch dependency SpaceBundle for '{}' (HTTP {})", dep_space, dep_resp.status);
            save_failure_meta(msg);
            return http::json_error_response(502, "Bad Gateway", "DEPENDENCY_FETCH_FAILED", msg);
        }
        const auto dep_parsed = json::parse(dep_resp.body);
        const json::Value* bundle_ptr = dep_parsed ? dep_parsed->find("result") : nullptr;
        if (!bundle_ptr || !bundle_ptr->is_object()) {
            const std::string msg = std::format("Invalid dependency SpaceBundle response for '{}'", dep_space);
            save_failure_meta(msg);
            return http::json_error_response(502, "Bad Gateway", "DEPENDENCY_FETCH_FAILED", msg);
        }
        const auto dep_file = tmp_dir->path / std::format("dep_{}.json", dep_idx++);
        if (auto w = write_file_bytes(dep_file, json::dump(*bundle_ptr, false) + "\n"); !w) {
            save_failure_meta(w.error());
            return http::json_error_response(500, "Internal Server Error", "STAGING_ERROR", w.error());
        }
        const auto imp_dep = process::run_process(
            rrsk_bin, {"import-bundle", "--store", stage_store.string(), "--input", dep_file.string()});
        if (!imp_dep || imp_dep->exit_code != 0 || imp_dep->timed_out) {
            const std::string msg = imp_dep ? (imp_dep->stderr_text + imp_dep->stdout_text) : imp_dep.error();
            save_failure_meta(msg);
            return http::json_error_response(422, "Unprocessable Entity", "DEPENDENCY_IMPORT_FAILED", msg);
        }
    }

    // Execute entire authorized batch atomically in isolated staging store via `rrsk exec`
    const auto exec_res = process::run_process(
        rrsk_bin, {"exec", "--store", stage_store.string(), "--input", auth_input_path.string()});
    if (!exec_res) {
        save_failure_meta(exec_res.error());
        return http::json_error_response(500, "Internal Server Error", "EXECUTION_ERROR", exec_res.error());
    }
    if (exec_res->timed_out) {
        save_failure_meta("rrsk exec timed out during staging");
        return http::json_error_response(504, "Gateway Timeout", "EXECUTION_TIMEOUT", "rrsk exec exceeded deadline");
    }
    if (exec_res->exit_code != 0) {
        const auto parsed_exec = json::parse(exec_res->stdout_text);
        std::int64_t failed_op_index = -1;
        std::string detail_msg = trim_ws(exec_res->stderr_text).empty()
                                     ? std::string(trim_ws(exec_res->stdout_text))
                                     : std::string(trim_ws(exec_res->stderr_text));
        if (parsed_exec) {
            if (const auto* results = parsed_exec->find("results"); results && results->as_array() &&
                !results->as_array()->empty()) {
                failed_op_index = static_cast<std::int64_t>(results->as_array()->size() - 1);
                const auto& last = results->as_array()->back();
                if (const auto* err = last.find("error")) {
                    const auto code = err->get_string("code").value_or("ERROR");
                    const auto msg = err->get_string("message").value_or("");
                    detail_msg = std::format("Operação #{} falhou ({}): {}", failed_op_index, code, msg);
                }
            }
        }
        save_failure_meta(detail_msg);

        json::Object err_obj;
        err_obj.emplace("code", "EXECUTION_FAILED");
        err_obj.emplace("message", detail_msg);

        json::Object fail_out;
        fail_out.emplace("ok", false);
        fail_out.emplace("error", json::Value{std::move(err_obj)});
        fail_out.emplace("failed_op_index", failed_op_index);
        fail_out.emplace("partial_live_mutation", false);
        if (parsed_exec) {
            fail_out.emplace("rrsk_response", *parsed_exec);
        }
        return json_ok_response(json::Value{std::move(fail_out)}, 422, "Unprocessable Entity");
    }

    // Export atomic SpaceBundle from staging store
    const auto exp_res = process::run_process(
        rrsk_bin,
        {"export-bundle", "--store", stage_store.string(), "--space", root_space_id, "--output", stage_bundle_path.string()});
    if (!exp_res || exp_res->exit_code != 0) {
        const std::string msg = exp_res ? (exp_res->stderr_text + exp_res->stdout_text) : exp_res.error();
        save_failure_meta(msg);
        return http::json_error_response(500, "Internal Server Error", "BUNDLE_EXPORT_FAILED", msg);
    }

    const auto bundle_raw = read_file_bytes(stage_bundle_path);
    if (!bundle_raw) {
        save_failure_meta(bundle_raw.error());
        return http::json_error_response(500, "Internal Server Error", "BUNDLE_EXPORT_FAILED", bundle_raw.error());
    }
    const auto bundle_json = json::parse(*bundle_raw);
    if (!bundle_json || !bundle_json->is_object()) {
        save_failure_meta("Exported SpaceBundle is invalid JSON");
        return http::json_error_response(
            500, "Internal Server Error", "BUNDLE_EXPORT_FAILED", "Exported SpaceBundle is invalid JSON");
    }

    // Verify all target spaces are enclosed in exported bundle payload
    const auto* payload = bundle_json->find("payload");
    const auto* payload_spaces = payload ? payload->find("spaces") : nullptr;
    if (const auto* ts = analysis.find("target_spaces"); ts && ts->as_array()) {
        for (const auto& spv : *ts->as_array()) {
            const auto sp = spv.as_string();
            if (sp && (!payload_spaces || !payload_spaces->find(*sp))) {
                const std::string msg = std::format(
                    "Exported SpaceBundle for '{}' does not enclose target space '{}'", root_space_id, *sp);
                save_failure_meta(msg);
                return http::json_error_response(422, "Unprocessable Entity", "DISJOINT_MULTI_SPACE_BATCH", msg);
            }
        }
    }

    // Atomically commit to live RRS-K via POST /v0.1/bundles/import
    json::Object import_req;
    import_req.emplace("bundle", *bundle_json);
    const auto import_resp = upstream_client.forward(
        upstream, "POST", "/v0.1/bundles/import", "application/json", json::dump(json::Value{std::move(import_req)}, false));
    if (import_resp.status != 200 && import_resp.status != 201) {
        save_failure_meta(std::format("RRS-K rejected atomic bundle import (HTTP {})", import_resp.status));
        http::HttpResponse propagated = import_resp;
        propagated.headers.insert_or_assign("Cache-Control", "no-store");
        propagated.headers.insert_or_assign("Connection", "close");
        propagated.headers.erase("transfer-encoding");
        propagated.headers.erase("content-length");
        return propagated;
    }

    const auto import_parsed = json::parse(import_resp.body);
    const auto* res_obj = import_parsed ? import_parsed->find("result") : nullptr;
    const std::string head_state_id =
        res_obj ? std::string(res_obj->get_string("head_state_id").value_or("")) : std::string{};
    const std::string state_digest =
        res_obj ? std::string(res_obj->get_string("state_digest").value_or("")) : std::string{};
    const std::int64_t applied_transitions =
        res_obj ? res_obj->get_int("applied_transitions").value_or(0) : 0;

    {
        std::lock_guard lock(mu_);
        meta_obj.insert_or_assign("status", json::Value{"incorporated"});
        meta_obj.insert_or_assign("authorized_by", json::Value{auth_by_str});
        meta_obj.insert_or_assign("authorized_at", json::Value{authorized_at});
        meta_obj.insert_or_assign("authorized_os_identity", actor.identity.to_json());
        meta_obj.insert_or_assign("authorization_note", json::Value{note_str});
        meta_obj.insert_or_assign("head_state_id", json::Value{head_state_id});
        meta_obj.insert_or_assign("state_digest", json::Value{state_digest});
        meta_obj.insert_or_assign("applied_transitions", json::Value{applied_transitions});
        meta_obj.insert_or_assign("last_error", json::Value{""});
        (void)write_file_bytes(prop_dir / "meta.json", json::dump(json::Value{meta_obj}, true) + "\n");
    }

    json::Object out;
    out.emplace("ok", true);
    out.emplace("proposal_id", std::string(proposal_id));
    out.emplace("root_space_id", root_space_id);
    out.emplace("head_state_id", head_state_id);
    out.emplace("state_digest", state_digest);
    out.emplace("applied_transitions", applied_transitions);
    out.emplace("authorized_by", auth_by_str);
    out.emplace("authorized_at", authorized_at);
    out.emplace("os_identity", actor.identity.to_json());
    out.emplace("original_sha256", original_sha);
    return json_ok_response(json::Value{std::move(out)});
}

}  // namespace rrsw::ingest
