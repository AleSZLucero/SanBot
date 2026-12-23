#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace sanbot::runner {

struct BuildOutcome {
    bool ok{false};
    bool timed_out{false};
    std::string error_summary;
    std::string configure_cmd;
    std::string raw_detail;
};

[[nodiscard]] BuildOutcome configure_and_build_qemu(
    const std::filesystem::path& worktree_dir,
    const std::filesystem::path& build_dir,
    const std::vector<std::string>& targets,
    int jobs,
    int build_timeout_sec) noexcept;

} 
