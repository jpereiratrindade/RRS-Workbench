#pragma once

#include <cstddef>
#include <expected>
#include <filesystem>
#include <string>
#include <vector>

namespace rrsw::process {

struct ProcessResult {
    int exit_code{-1};
    bool timed_out{false};
    bool output_truncated{false};
    std::string stdout_text;
    std::string stderr_text;
};

/// Executes `bin` directly via fork/execv with concurrent non-blocking stdout/stderr draining,
/// an effective wall-clock deadline, and an output byte cap to prevent pipe deadlocks and hangs.
[[nodiscard]] std::expected<ProcessResult, std::string> run_process(
    const std::filesystem::path& bin,
    const std::vector<std::string>& args,
    int timeout_ms = 30000,
    std::size_t max_output_bytes = 32u * 1024u * 1024u);

}  // namespace rrsw::process
