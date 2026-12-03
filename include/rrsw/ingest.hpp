#pragma once

#include "rrsw/http.hpp"
#include "rrsw/identity.hpp"
#include "rrsw/json.hpp"
#include "rrsw/upstream.hpp"

#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>

namespace rrsw::ingest {

/// Validates that a proposal ID contains only [A-Za-z0-9_-] (1..96 chars).
[[nodiscard]] bool is_valid_proposal_id(std::string_view id) noexcept;

/// Strictly validates UTF-8 bytes without NUL bytes, surrogates, or overlong encodings.
[[nodiscard]] bool is_valid_utf8(std::string_view bytes) noexcept;

/// Validates structural conformity of an external rrsk/0.1 operation batch without mutating anything.
[[nodiscard]] json::Value analyze_proposal(std::string_view raw_json);

/// Manages preserved external proposals and atomic two-stage incorporation via `rrsk exec` + `bundles/import`.
class ProposalStore {
public:
    explicit ProposalStore(std::filesystem::path ingest_dir);

    [[nodiscard]] http::HttpResponse list_proposals() const;
    [[nodiscard]] http::HttpResponse stage_proposal(
        std::string_view filename,
        std::string_view raw_json,
        const identity::ActorContext& actor = {});
    [[nodiscard]] http::HttpResponse get_proposal(std::string_view proposal_id) const;
    [[nodiscard]] http::HttpResponse incorporate_proposal(
        std::string_view proposal_id,
        std::string_view authorized_by,
        std::string_view authorization_note,
        bool confirm,
        const identity::ActorContext& actor,
        const std::filesystem::path& rrsk_bin,
        upstream::UpstreamClient& upstream_client,
        const http::ParsedUrl& upstream);

    [[nodiscard]] const std::filesystem::path& ingest_dir() const noexcept { return ingest_dir_; }

private:
    std::filesystem::path ingest_dir_;
    mutable std::mutex mu_;
};

}  // namespace rrsw::ingest
