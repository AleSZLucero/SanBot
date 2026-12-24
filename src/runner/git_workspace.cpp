#include "runner/git_workspace.hpp"
#include "core/logger.hpp"
#include "core/process.hpp"

#include <cctype>
#include <chrono>
#include <fstream>
#include <sstream>
#include <string_view>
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

bool is_hex_hash(std::string_view sv) noexcept {
    if (sv.size() < 7 || sv.size() > 40) return false;
    for (char ch : sv) {
        if (!std::isxdigit(static_cast<unsigned char>(ch))) return false;
    }
    return true;
}

std::string extract_base_commit_from_mbox(const fs::path& abs_mbox) {
    std::ifstream ifs(abs_mbox);
    if (!ifs.is_open()) return {};

    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        constexpr std::string_view prefix = "base-commit:";
        if (std::string_view(line).starts_with(prefix)) {
            std::string_view rest = std::string_view(line).substr(prefix.size());
            while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) {
                rest.remove_prefix(1);
            }
            std::size_t len = 0;
            while (len < rest.size() && std::isxdigit(static_cast<unsigned char>(rest[len]))) {
                ++len;
            }
            const std::string_view candidate = rest.substr(0, len);
            if (is_hex_hash(candidate)) {
                return std::string(candidate);
            }
        }
    }
    return {};
}

std::string extract_first_index_blob(const fs::path& abs_mbox) {
    std::ifstream ifs(abs_mbox);
    if (!ifs.is_open()) return {};

    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        constexpr std::string_view prefix = "index ";
        if (std::string_view(line).starts_with(prefix)) {
            std::string_view rest = std::string_view(line).substr(prefix.size());
            const auto dots = rest.find("..");
            if (dots != std::string_view::npos) {
                const std::string_view old_blob = rest.substr(0, dots);
                if (is_hex_hash(old_blob) && old_blob != "0000000" && old_blob != "0000000000") {
                    return std::string(old_blob);
                }
            }
        }
    }
    return {};
}

bool try_git_am(const fs::path& abs_mbox,
                const core::ProcessOptions& wt_opts,
                core::ProcessResult& primary_res,
                core::ProcessResult& retry_res) noexcept {
    primary_res = core::run_process(
        {"git", "-c", "user.name=SanBot", "-c", "user.email=sanbot@localhost", "am", "--3way", "--", abs_mbox.string()},
        wt_opts);

    if (!primary_res.spawn_failed && !primary_res.timed_out && primary_res.exit_code == 0) {
        return true;
    }

    (void)core::run_process({"git", "am", "--abort"}, wt_opts);
    retry_res = core::run_process(
        {"git", "-c", "user.name=SanBot", "-c", "user.email=sanbot@localhost", "am", "--3way", "--ignore-space-change", "--", abs_mbox.string()},
        wt_opts);

    if (!retry_res.spawn_failed && !retry_res.timed_out && retry_res.exit_code == 0) {
        return true;
    }

    (void)core::run_process({"git", "am", "--abort"}, wt_opts);
    return false;
}

} // namespace

WorkspacePrepResult prepare_qemu_workspace(
    const std::string& qemu_url,
    const WorkspacePaths& paths) noexcept {
    WorkspacePrepResult out;
    core::ProcessOptions opts;
    opts.timeout = std::chrono::seconds(900);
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
        sanbot::log::info("Cloning 2-year QEMU mirror for 3-way merge and base-commit fallbacks...");
        auto res = core::run_process(
            {"git", "clone", "--bare", "--shallow-since=2 years ago", qemu_url, paths.mirror_dir.string()},
            opts);
        if (res.spawn_failed || res.timed_out || res.exit_code != 0) {
            out.error_summary = "Failed to prepare QEMU git worktree";
            out.raw_detail = "Failed to clone QEMU mirror:\n" + res.stderr_data;
            sanbot::log::error(out.raw_detail);
            return out;
        }
    }

    auto fetch = core::run_process(
        {"git", "--git-dir=" + paths.mirror_dir.string(), "fetch", "--shallow-since=2 years ago", "origin", "+refs/heads/master:refs/heads/master"},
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
    const std::string master_short = trim_line_endings(base_rev.stdout_data);
    out.base_hash = master_short;

    core::ProcessResult am_res;
    core::ProcessResult retry_res;
    if (try_git_am(abs_mbox, wt_opts, am_res, retry_res)) {
        out.ok = true;
        return out;
    }

    std::string fallback_commit = extract_base_commit_from_mbox(abs_mbox);
    std::string fallback_reason = "base-commit";

    if (fallback_commit.empty()) {
        const std::string old_blob = extract_first_index_blob(abs_mbox);
        if (!old_blob.empty()) {
            core::ProcessOptions find_opts = wt_opts;
            find_opts.timeout = std::chrono::seconds(30);
            auto find_res = core::run_process(
                {"git", "log", "--all", "--find-object=" + old_blob, "-n", "1", "--format=%H"},
                find_opts);
            if (!find_res.spawn_failed && !find_res.timed_out && find_res.exit_code == 0) {
                fallback_commit = trim_line_endings(find_res.stdout_data);
                fallback_reason = "blob-ancestor";
            }
        }
    }

    if (!fallback_commit.empty()) {
        auto co_res = core::run_process({"git", "checkout", "--detach", fallback_commit}, wt_opts);
        if (!co_res.spawn_failed && !co_res.timed_out && co_res.exit_code == 0) {
            core::ProcessResult fb_am;
            core::ProcessResult fb_retry;
            if (try_git_am(abs_mbox, wt_opts, fb_am, fb_retry)) {
                auto fb_rev = core::run_process({"git", "rev-parse", "--short", fallback_commit}, wt_opts);
                const std::string fb_short = trim_line_endings(fb_rev.stdout_data);
                sanbot::log::info("Applied patch series via " + fallback_reason + " fallback at " + fb_short);
                out.base_hash = fb_short + " (" + fallback_reason + " fallback)";
                out.ok = true;
                return out;
            }
            (void)core::run_process({"git", "checkout", "--detach", "refs/heads/master"}, wt_opts);
        }
    }

    out.error_summary = "git am conflict against QEMU master";
    out.raw_detail = am_res.stdout_data + "\n" + am_res.stderr_data;
    if (!retry_res.stderr_data.empty()) {
        out.raw_detail += "\n--- retry (--ignore-space-change) ---\n" + retry_res.stderr_data;
    }
    return out;
}

}
