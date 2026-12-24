#include "runner/git_workspace.hpp"
#include "core/logger.hpp"
#include "core/process.hpp"

#include <chrono>
#include <system_error>

namespace sanbot::runner {

namespace fs = std::filesystem;

namespace {

std::string trim_line_endings(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) {
        s.pop_back();
    }
    return s;
}

} 

WorkspacePrepResult prepare_qemu_workspace(
    const std::string& qemu_url,
    const WorkspacePaths& paths) noexcept {
    WorkspacePrepResult out;
    core::ProcessOptions opts;
    opts.timeout = std::chrono::seconds(600);
    std::error_code ec;

    bool mirror_ok = false;
    if (fs::exists(paths.mirror_dir)) {
        auto chk = core::run_process(
            {"git", "--git-dir=" + paths.mirror_dir.string(), "rev-parse", "--is-bare-repository"},
            opts);
        mirror_ok = (!chk.spawn_failed && chk.exit_code == 0);
        if (!mirror_ok) {
            sanbot::log::warn("Corrupted QEMU mirror detected, removing...");
            fs::remove_all(paths.mirror_dir, ec);
        }
    }

    if (!mirror_ok) {
        sanbot::log::info("Cloning shallow QEMU mirror (depth=2500 for 3-way merge blobs)...");
        auto res = core::run_process(
            {"git", "clone", "--bare", "--depth=2500", qemu_url, paths.mirror_dir.string()},
            opts);
        if (res.spawn_failed || res.timed_out || res.exit_code != 0) {
            out.error_summary = "Failed to prepare QEMU git worktree";
            out.raw_detail = "Failed to clone QEMU mirror:\n" + res.stderr_data;
            sanbot::log::error(out.raw_detail);
            return out;
        }
    }

    auto fetch = core::run_process(
        {"git", "--git-dir=" + paths.mirror_dir.string(), "fetch", "--depth=2500", "origin", "+refs/heads/master:refs/heads/master"},
        opts);
    if (fetch.spawn_failed || fetch.timed_out || fetch.exit_code != 0) {
        sanbot::log::warn("QEMU mirror fetch warning: " + fetch.stderr_data);
    }

    (void)core::run_process(
        {"git", "--git-dir=" + paths.mirror_dir.string(), "symbolic-ref", "HEAD", "refs/heads/master"},
        opts);

    if (!fs::exists(paths.worktree_dir)) {
        fs::remove_all(paths.mirror_dir / "worktrees", ec);
        sanbot::log::info("Creating clean QEMU worktree...");
        auto wt = core::run_process(
            {"git", "--git-dir=" + paths.mirror_dir.string(), "worktree", "add", "--force", "--detach", paths.worktree_dir.string(), "refs/heads/master"},
            opts);
        if (wt.spawn_failed || wt.timed_out || wt.exit_code != 0) {
            out.error_summary = "Failed to prepare QEMU git worktree";
            out.raw_detail = "Failed to create QEMU worktree:\n" + wt.stderr_data;
            sanbot::log::error(out.raw_detail);
            return out;
        }
        out.ok = true;
        return out;
    }

    core::ProcessOptions wt_opts;
    wt_opts.working_dir = paths.worktree_dir.string();
    wt_opts.timeout = std::chrono::seconds(60);
    (void)core::run_process({"git", "am", "--abort"}, wt_opts);
    auto reset_res = core::run_process({"git", "reset", "--hard", "refs/heads/master"}, wt_opts);
    auto clean_res = core::run_process({"git", "clean", "-fdx"}, wt_opts);

    if (reset_res.spawn_failed || reset_res.exit_code != 0 || clean_res.spawn_failed) {
        sanbot::log::warn("Existing worktree corrupted, recreating...");
        fs::remove_all(paths.worktree_dir, ec);
        fs::remove_all(paths.mirror_dir / "worktrees", ec);
        auto wt = core::run_process(
            {"git", "--git-dir=" + paths.mirror_dir.string(), "worktree", "add", "--force", "--detach", paths.worktree_dir.string(), "refs/heads/master"},
            opts);
        if (wt.spawn_failed || wt.timed_out || wt.exit_code != 0) {
            out.error_summary = "Failed to prepare QEMU git worktree";
            out.raw_detail = "Failed to recreate QEMU worktree:\n" + wt.stderr_data;
            sanbot::log::error(out.raw_detail);
            return out;
        }
    }

    out.ok = true;
    return out;
}

PatchApplyResult apply_mbox_patch(
    const fs::path& worktree_dir,
    const fs::path& abs_mbox) noexcept {
    PatchApplyResult out;
    core::ProcessOptions wt_opts;
    wt_opts.working_dir = worktree_dir.string();
    wt_opts.timeout = std::chrono::seconds(60);

    auto base_rev = core::run_process({"git", "rev-parse", "--short", "HEAD"}, wt_opts);
    out.base_hash = trim_line_endings(base_rev.stdout_data);

    auto am_res = core::run_process(
        {"git", "-c", "user.name=SanBot", "-c", "user.email=sanbot@localhost", "am", "--3way", "--", abs_mbox.string()},
        wt_opts);

    if (am_res.spawn_failed || am_res.timed_out || am_res.exit_code != 0) {
        (void)core::run_process({"git", "am", "--abort"}, wt_opts);
        auto retry_res = core::run_process(
            {"git", "-c", "user.name=SanBot", "-c", "user.email=sanbot@localhost", "am", "--3way", "--ignore-space-change", "--", abs_mbox.string()},
            wt_opts);
        if (!retry_res.spawn_failed && !retry_res.timed_out && retry_res.exit_code == 0) {
            out.ok = true;
            return out;
        }
        (void)core::run_process({"git", "am", "--abort"}, wt_opts);
        out.error_summary = "git am conflict against QEMU master";
        out.raw_detail = am_res.stdout_data + "\n" + am_res.stderr_data;
        if (!retry_res.stderr_data.empty()) {
            out.raw_detail += "\n--- retry (--ignore-space-change) ---\n" + retry_res.stderr_data;
        }
        return out;
    }

    out.ok = true;
    return out;
}

}
