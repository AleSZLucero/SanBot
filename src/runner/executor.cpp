#include "runner/executor.hpp"
#include "runner/builder.hpp"
#include "runner/diff_router.hpp"
#include "runner/git_workspace.hpp"
#include "runner/report_formatter.hpp"
#include "runner/sanitizer.hpp"
#include "runner/test_runner.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string_view>
#include <system_error>

namespace sanbot::runner {

namespace fs = std::filesystem;

namespace {

std::string read_file_str(const fs::path& p) {
    std::ifstream ifs(p);
    if (!ifs.is_open()) return {};
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

}

SeriesRunOutcome run_mbox_series(
    const std::string& mbox_path,
    const std::string& series_title,
    const std::string& message_id,
    const core::SubsystemsConfig& subsys_cfg,
    const RunConfig& cfg) noexcept {
    const fs::path abs_mbox = fs::absolute(mbox_path);
    if (!fs::exists(abs_mbox)) {
        return {"APPLY_FAILED", "Mbox file not found", {}, ""};
    }

    const std::string arch = cfg.host_arch.empty() ? core::detect_host_arch() : cfg.host_arch;
    const auto changed = extract_changed_files(read_file_str(abs_mbox));
    const auto plan = build_execution_plan(changed, subsys_cfg, arch);

    if (plan.skip) {
        return {"SKIPPED", "Only non-buildable files modified", plan.targets, ""};
    }

    const fs::path root = fs::absolute(cfg.data_dir);
    std::error_code ec;
    fs::create_directories(root, ec);

    const WorkspacePaths ws_paths{root / "qemu-mirror.git", root / "worktree-run"};
    const fs::path builds_root = root / "builds";
    fs::create_directories(builds_root, ec);

    const auto ws_res = prepare_qemu_workspace(cfg.qemu_url, ws_paths);
    if (!ws_res.ok) {
        return format_apply_error(series_title, plan.targets, ws_res);
    }

    const auto apply_res = apply_mbox_patch(ws_paths.worktree_dir, abs_mbox);
    if (!apply_res.ok) {
        return format_apply_error(series_title, plan.targets, apply_res);
    }

    const bool touches_rust = std::any_of(changed.begin(), changed.end(), [](const std::string& f) {
        return std::string_view(f).starts_with("rust/");
    });

    const auto build_res = configure_and_build_qemu(
        ws_paths.worktree_dir, builds_root, plan.targets, touches_rust, cfg.jobs, cfg.build_timeout_sec);
    if (!build_res.ok) {
        return format_build_error(series_title, arch, apply_res.base_hash, plan.targets, build_res);
    }

    const TestRunConfig test_cfg{
        cfg.config_dir,
        root,
        ws_paths.worktree_dir,
        build_res.resolved_build_dir,
        arch,
        cfg.jobs,
        cfg.test_timeout_sec,
        cfg.include_slow
    };
    const auto test_res = run_sanitized_tests(test_cfg, plan, changed);
    const auto finding = parse_sanitizer_output(test_res.combined_log);

    return format_test_report(
        series_title, message_id, arch, apply_res.base_hash,
        build_res.configure_cmd, plan.targets, test_res, finding);
}

} 
