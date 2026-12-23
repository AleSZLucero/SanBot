#pragma once

#include <filesystem>
#include <string>

namespace sanbot::runner {

struct WorkspacePaths {
    std::filesystem::path mirror_dir;
    std::filesystem::path worktree_dir;
};

struct WorkspacePrepResult {
    bool ok{false};
    std::string error_summary;
    std::string raw_detail;
};

struct PatchApplyResult {
    bool ok{false};
    std::string base_hash;
    std::string error_summary;
    std::string raw_detail;
};

[[nodiscard]] WorkspacePrepResult prepare_qemu_workspace(
    const std::string& qemu_url,
    const WorkspacePaths& paths) noexcept;

[[nodiscard]] PatchApplyResult apply_mbox_patch(
    const std::filesystem::path& worktree_dir,
    const std::filesystem::path& abs_mbox) noexcept;

}
