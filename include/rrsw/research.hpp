#pragma once

#include "rrsw/http.hpp"
#include "rrsw/identity.hpp"
#include "rrsw/json.hpp"
#include "rrsw/upstream.hpp"

#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <string_view>

namespace rrsw::research {

struct ValidationLimits {
    std::size_t max_response_bytes{4u * 1024u * 1024u};
    std::size_t max_assertions{300};
    std::size_t max_findings{100};
    std::size_t max_relations{600};
    std::size_t max_open_questions{150};
    std::size_t max_evidences_per_item{32};
};

/// Validates an external `rrsw-analysis/0.1` JSON payload against a frozen request manifest
/// and the exact UTF-8 bytes of its source transcripts. Resolves UTF-8 byte offsets deterministically.
[[nodiscard]] json::Value validate_analysis_response(
    std::string_view raw_json,
    const json::Value& request_meta,
    const std::map<std::string, std::string>& transcript_texts_by_record_id,
    ValidationLimits limits = {});

/// Deterministically compiles a validated `rrsw-analysis/0.1` payload (plus resolved offsets)
/// into a native `rrsk/0.1` operation sequence ready for human review and authorization.
[[nodiscard]] json::Value compile_analysis_to_rrsk_ops(
    const json::Value& validated_analysis,
    const json::Value& request_meta,
    std::string_view raw_response_json);

/// Manages the primary transcript archive (backed by RRS-K), frozen investigation requests,
/// ZIP exports, `rrsw-analysis/0.1` validation/incorporation, and deterministic exploration.
class ResearchStore {
public:
    explicit ResearchStore(std::filesystem::path base_dir);

    // Stage A — Transcript Archive (reconstructed from RRS-K)
    [[nodiscard]] http::HttpResponse list_transcripts(
        upstream::UpstreamClient& upstream_client, const http::ParsedUrl& upstream) const;
    [[nodiscard]] http::HttpResponse get_transcript(
        std::string_view record_id,
        upstream::UpstreamClient& upstream_client,
        const http::ParsedUrl& upstream) const;
    [[nodiscard]] http::HttpResponse register_transcript(
        std::string_view body_json,
        const identity::ActorContext& actor,
        const std::filesystem::path& rrsk_bin,
        upstream::UpstreamClient& upstream_client,
        const http::ParsedUrl& upstream);

    // Stage B — Investigation Requests & ZIP Export
    [[nodiscard]] http::HttpResponse list_requests() const;
    [[nodiscard]] http::HttpResponse get_request(std::string_view request_id) const;
    [[nodiscard]] http::HttpResponse create_request(
        std::string_view body_json,
        const identity::ActorContext& actor,
        upstream::UpstreamClient& upstream_client,
        const http::ParsedUrl& upstream);
    [[nodiscard]] http::HttpResponse export_request_zip(
        std::string_view request_id, const identity::ActorContext& actor = {});
    [[nodiscard]] http::HttpResponse cancel_request(
        std::string_view request_id,
        std::string_view reason,
        const identity::ActorContext& actor = {});

    // Stage C & D — External Response Reception, Validation, Rejection & Atomic Incorporation
    [[nodiscard]] http::HttpResponse receive_response(
        std::string_view request_id,
        std::string_view body_json,
        const identity::ActorContext& actor,
        upstream::UpstreamClient& upstream_client,
        const http::ParsedUrl& upstream);
    [[nodiscard]] http::HttpResponse reject_response(
        std::string_view request_id,
        std::string_view response_id,
        std::string_view reason,
        const identity::ActorContext& actor = {});
    [[nodiscard]] http::HttpResponse incorporate_response(
        std::string_view request_id,
        std::string_view response_id,
        std::string_view authorized_by,
        std::string_view authorization_note,
        bool confirm,
        const identity::ActorContext& actor,
        const std::filesystem::path& rrsk_bin,
        upstream::UpstreamClient& upstream_client,
        const http::ParsedUrl& upstream);

    // Stage E — Deterministic Investigative Retrieval from RRS-K
    [[nodiscard]] http::HttpResponse investigate_space(
        std::string_view space_id,
        upstream::UpstreamClient& upstream_client,
        const http::ParsedUrl& upstream) const;

private:
    std::filesystem::path requests_dir_;
    mutable std::mutex mu_;
};

}  // namespace rrsw::research
