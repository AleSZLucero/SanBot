#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace sanbot::runner {

struct BuildOutcome {
    bool ok{false};
    bool timed_out{false};
    std::filesystem::path resolved_build_dir;
    std::string error_summary;
    std::string configure_cmd;
    std::string raw_detail;
};

[[nodiscard]] BuildOutcome configure_and_build_qemu(
    const std::filesystem::path& worktree_dir,
    const std::filesystem::path& builds_root,
    const std::vector<std::string>& targets,
    bool enable_rust,
    int jobs,
    int build_timeout_sec) noexcept;

}
