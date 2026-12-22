#include "runner/executor.hpp"
#include "core/logger.hpp"
#include "core/process.hpp"
#include "runner/diff_router.hpp"
#include "runner/sanitizer.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace sanbot::runner {

namespace fs = std::filesystem;

namespace {

std::string join_strings(const std::vector<std::string>& items, std::string_view sep) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out.append(sep);
        out.append(items[i]);
    }
    return out;
}

std::string read_file_str(const fs::path& p) {
    std::ifstream ifs(p);
    if (!ifs.is_open()) return {};
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

void write_file_str(const fs::path& p, std::string_view content) {
    std::ofstream ofs(p);
    if (ofs.is_open()) {
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    }
}

std::string tail_lines(std::string_view text, std::size_t max_lines) {
    std::size_t pos = text.size();
    std::size_t count = 0;
    while (pos > 0 && count < max_lines) {
        pos = text.rfind('\n', pos - 1);
        if (pos == std::string_view::npos) {
            pos = 0;
            break;
        }
        ++count;
    }
    if (pos > 0 && text[pos] == '\n') ++pos;
    return std::string(text.substr(pos));
}

bool tool_available(const std::string& bin) noexcept {
    auto res = core::run_process({bin, "--version"});
    return !res.spawn_failed && res.exit_code == 0;
}

bool ensure_qemu_worktree(const RunConfig& cfg,
                          const fs::path& mirror_dir,
                          const fs::path& worktree_dir,
                          std::string& err_detail) noexcept {
    core::ProcessOptions opts;
    opts.timeout = std::chrono::seconds(600);
    std::error_code ec;

    bool mirror_ok = false;
    if (fs::exists(mirror_dir)) {
        auto chk = core::run_process(
            {"git", "--git-dir=" + mirror_dir.string(), "rev-parse", "--is-bare-repository"},
            opts);
        mirror_ok = (!chk.spawn_failed && chk.exit_code == 0);
        if (!mirror_ok) {
            sanbot::log::warn("Corrupted QEMU mirror detected, removing...");
            fs::remove_all(mirror_dir, ec);
        }
    }

    if (!mirror_ok) {
        sanbot::log::info("Cloning shallow QEMU mirror (initial setup)...");
        auto res = core::run_process(
            {"git", "clone", "--bare", "--depth=1", cfg.qemu_url, mirror_dir.string()},
            opts);
        if (res.spawn_failed || res.timed_out || res.exit_code != 0) {
            err_detail = "Failed to clone QEMU mirror:\n" + res.stderr_data;
            sanbot::log::error(err_detail);
            return false;
        }
    }

    auto fetch = core::run_process(
        {"git", "--git-dir=" + mirror_dir.string(), "fetch", "--depth=1", "origin", "+refs/heads/master:refs/heads/master"},
        opts);
    if (fetch.spawn_failed || fetch.timed_out || fetch.exit_code != 0) {
        sanbot::log::warn("QEMU mirror fetch warning: " + fetch.stderr_data);
    }

    (void)core::run_process(
        {"git", "--git-dir=" + mirror_dir.string(), "symbolic-ref", "HEAD", "refs/heads/master"},
        opts);

    if (!fs::exists(worktree_dir)) {
        fs::remove_all(mirror_dir / "worktrees", ec);
        sanbot::log::info("Creating clean QEMU worktree...");
        auto wt = core::run_process(
            {"git", "--git-dir=" + mirror_dir.string(), "worktree", "add", "--force", "--detach", worktree_dir.string(), "refs/heads/master"},
            opts);
        if (wt.spawn_failed || wt.timed_out || wt.exit_code != 0) {
            err_detail = "Failed to create QEMU worktree:\n" + wt.stderr_data;
            sanbot::log::error(err_detail);
            return false;
        }
        return true;
    }

    core::ProcessOptions wt_opts;
    wt_opts.working_dir = worktree_dir.string();
    wt_opts.timeout = std::chrono::seconds(60);
    (void)core::run_process({"git", "am", "--abort"}, wt_opts);
    auto reset_res = core::run_process({"git", "reset", "--hard", "refs/heads/master"}, wt_opts);
    auto clean_res = core::run_process({"git", "clean", "-fdx"}, wt_opts);

    if (reset_res.spawn_failed || reset_res.exit_code != 0 || clean_res.spawn_failed) {
        sanbot::log::warn("Existing worktree corrupted, recreating...");
        fs::remove_all(worktree_dir, ec);
        fs::remove_all(mirror_dir / "worktrees", ec);
        auto wt = core::run_process(
            {"git", "--git-dir=" + mirror_dir.string(), "worktree", "add", "--force", "--detach", worktree_dir.string(), "refs/heads/master"},
            opts);
        if (wt.spawn_failed || wt.timed_out || wt.exit_code != 0) {
            err_detail = "Failed to recreate QEMU worktree:\n" + wt.stderr_data;
            sanbot::log::error(err_detail);
            return false;
        }
    }

    return true;
}

}

SeriesRunOutcome run_mbox_series(
    const std::string& mbox_path,
    const std::string& series_title,
    const std::string& message_id,
    const core::SubsystemsConfig& subsys_cfg,
    const RunConfig& cfg) noexcept {
    SeriesRunOutcome out;
    const fs::path abs_mbox = fs::absolute(mbox_path);
    if (!fs::exists(abs_mbox)) {
        out.status = "APPLY_FAILED";
        out.error_summary = "Mbox file not found";
        return out;
    }

    const std::string arch = cfg.host_arch.empty() ? core::detect_host_arch() : cfg.host_arch;
    const std::string mbox_content = read_file_str(abs_mbox);
    const auto changed = extract_changed_files(mbox_content);
    const auto plan = build_execution_plan(changed, subsys_cfg, arch);
    out.targets = plan.targets;

    if (plan.skip) {
        out.status = "SKIPPED";
        out.error_summary = "Only non-buildable files modified";
        return out;
    }

    const fs::path root = fs::absolute(cfg.data_dir);
    std::error_code ec;
    fs::create_directories(root, ec);

    const fs::path mirror_dir = root / "qemu-mirror.git";
    const fs::path worktree_dir = root / "worktree-run";
    const fs::path build_dir = root / "builds" / "asan-ubsan";
    fs::create_directories(build_dir, ec);

    std::string wt_err;
    if (!ensure_qemu_worktree(cfg, mirror_dir, worktree_dir, wt_err)) {
        out.status = "APPLY_FAILED";
        out.error_summary = "Failed to prepare QEMU git worktree";
        out.raw_log_text = "Series: " + series_title + "\nStatus: APPLY_FAILED\n\n" + wt_err;
        return out;
    }

    core::ProcessOptions wt_opts;
    wt_opts.working_dir = worktree_dir.string();
    wt_opts.timeout = std::chrono::seconds(60);

    auto base_rev = core::run_process({"git", "rev-parse", "--short", "HEAD"}, wt_opts);
    std::string base_hash = base_rev.stdout_data;
    while (!base_hash.empty() && (base_hash.back() == '\n' || base_hash.back() == '\r')) {
        base_hash.pop_back();
    }

    auto am_res = core::run_process(
        {"git", "-c", "user.name=SanBot", "-c", "user.email=sanbot@localhost", "am", "--3way", abs_mbox.string()},
        wt_opts);
    if (am_res.spawn_failed || am_res.timed_out || am_res.exit_code != 0) {
        auto abort_res = core::run_process({"git", "am", "--abort"}, wt_opts);
        (void)abort_res;
        out.status = "APPLY_FAILED";
        out.error_summary = "git am conflict against QEMU master";
        out.raw_log_text = "Series: " + series_title + "\nBase: " + base_hash +
                           "\nStatus: APPLY_FAILED\n\n" + am_res.stdout_data + "\n" + am_res.stderr_data;
        return out;
    }

    const std::string target_list = join_strings(plan.targets, ",");
    const fs::path target_stamp = build_dir / ".sanbot-targets";
    const std::string prev_targets = read_file_str(target_stamp);
    const bool use_lld = tool_available("ld.lld");
    const bool use_clang = tool_available("clang") && tool_available("clang++");
    const bool use_ccache = tool_available("ccache");

    std::vector<std::string> cfg_argv = {
        (worktree_dir / "configure").string(),
        "--enable-asan",
        "--enable-ubsan",
        "--enable-debug",
        "--enable-werror",
        "--disable-docs",
        "--target-list=" + target_list
    };
    if (use_clang) {
        cfg_argv.emplace_back("--cc=" + std::string(use_ccache ? "ccache clang" : "clang"));
        cfg_argv.emplace_back("--cxx=" + std::string(use_ccache ? "ccache clang++" : "clang++"));
        cfg_argv.emplace_back("--enable-fuzzing");
    } else if (use_ccache) {
        cfg_argv.emplace_back("--cc=ccache cc");
        cfg_argv.emplace_back("--cxx=ccache c++");
    }
    if (use_lld) {
        cfg_argv.emplace_back("--extra-ldflags=-fuse-ld=lld");
    }

    std::string configure_cmd_str = "../worktree-run/configure";
    for (std::size_t i = 1; i < cfg_argv.size(); ++i) {
        configure_cmd_str += " " + cfg_argv[i];
    }

    if (prev_targets != target_list || !fs::exists(build_dir / "build.ninja")) {
        if (!prev_targets.empty() && prev_targets != target_list) {
            sanbot::log::info("Target list changed (" + prev_targets + " -> " + target_list + "), resetting build dir...");
            fs::remove_all(build_dir, ec);
            fs::create_directories(build_dir, ec);
        }

        sanbot::log::info("Configuring QEMU sanitizers build (" + target_list + ")...");
        core::ProcessOptions cfg_opts;
        cfg_opts.working_dir = build_dir.string();
        cfg_opts.timeout = std::chrono::seconds(300);

        auto cfg_res = core::run_process(cfg_argv, cfg_opts);
        if (cfg_res.spawn_failed || cfg_res.timed_out || cfg_res.exit_code != 0) {
            out.status = cfg_res.timed_out ? "TIMEOUT" : "BUILD_FAILED";
            out.error_summary = "QEMU configure failed";
            out.raw_log_text = "Series: " + series_title + "\nHost: " + arch +
                               "\nConfig: " + configure_cmd_str +
                               "\n\n" + tail_lines(cfg_res.stdout_data + "\n" + cfg_res.stderr_data, 150);
            return out;
        }
        write_file_str(target_stamp, target_list);
    }

    sanbot::log::info("Building QEMU with ASan+UBSan (-j" + std::to_string(cfg.jobs) + ")...");
    core::ProcessOptions build_opts;
    build_opts.working_dir = build_dir.string();
    build_opts.timeout = std::chrono::seconds(cfg.build_timeout_sec);
    build_opts.extra_env = {"ASAN_OPTIONS=detect_leaks=0"};

    auto build_res = core::run_process(
        {"ninja", "-j" + std::to_string(cfg.jobs)},
        build_opts);

    if (build_res.spawn_failed || build_res.timed_out || build_res.exit_code != 0) {
        out.status = build_res.timed_out ? "TIMEOUT" : "BUILD_FAILED";
        out.error_summary = build_res.timed_out ? "Build timed out" : "Compilation failed under sanitizers";
        out.raw_log_text = "Series: " + series_title + "\nHost: " + arch +
                           "\nBase: " + base_hash +
                           "\nConfig: " + configure_cmd_str +
                           "\nStatus: " + out.status + "\n\n" +
                           tail_lines(build_res.stdout_data + "\n" + build_res.stderr_data, 180);
        return out;
    }

    sanbot::log::info("Running targeted meson tests under ASan/LSan/UBSan...");
    std::string merged_supp = read_file_str(worktree_dir / "scripts" / "lsan_suppressions.txt");
    const std::string local_supp = read_file_str(fs::path(cfg.config_dir) / "lsan_suppressions.txt");
    if (!local_supp.empty()) {
        merged_supp += "\n" + local_supp + "\n";
    }
    const fs::path combined_supp = root / "combined_lsan_suppressions.txt";
    write_file_str(combined_supp, merged_supp);

    std::string lsan_env = "LSAN_OPTIONS=print_suppressions=0";
    if (!merged_supp.empty()) {
        lsan_env += ":suppressions=" + combined_supp.string();
    }

    const fs::path qemu_meson = build_dir / "pyvenv" / "bin" / "meson";
    const std::string meson_bin = fs::exists(qemu_meson) ? qemu_meson.string() : "meson";

    ExecutionPlan active_plan = plan;
    std::vector<std::string> pruned_tests;
    {
        std::vector<std::string> list_argv = {meson_bin, "test", "--list"};
        if (!cfg.include_slow) {
            list_argv.emplace_back("--no-suite");
            list_argv.emplace_back("slow");
        }
        core::ProcessOptions list_opts;
        list_opts.working_dir = build_dir.string();
        list_opts.timeout = std::chrono::seconds(30);
        auto list_res = core::run_process(list_argv, list_opts);
        if (!list_res.spawn_failed && !list_res.timed_out && list_res.exit_code == 0) {
            augment_plan_with_meson_tests(active_plan, changed, list_res.stdout_data);
            pruned_tests = filter_unavailable_meson_tests(active_plan, list_res.stdout_data);
        }
    }

    const bool is_arm64 = (arch == "aarch64" || arch == "arm64");
    const int test_procs = std::max(1, std::min(cfg.jobs, 8));
    std::vector<std::string> test_argv = {
        meson_bin, "test", "--print-errorlogs"
    };
    if (!cfg.include_slow) {
        test_argv.emplace_back("--no-suite");
        test_argv.emplace_back("slow");
    }
    test_argv.emplace_back("--timeout-multiplier");
    test_argv.emplace_back(is_arm64 ? "6" : "4");
    test_argv.emplace_back("--num-processes");
    test_argv.push_back(std::to_string(test_procs));

    for (const auto& item : active_plan.tests) {
        if (item == "unit/*") {
            test_argv.emplace_back("--suite");
            test_argv.emplace_back("unit");
        } else if (std::string_view(item).starts_with("suite:")) {
            test_argv.emplace_back("--suite");
            test_argv.emplace_back(item.substr(6));
        } else {
            test_argv.push_back(item);
        }
    }

    core::ProcessOptions test_opts;
    test_opts.working_dir = build_dir.string();
    test_opts.timeout = std::chrono::seconds(cfg.test_timeout_sec);
    test_opts.extra_env = {
        "ASAN_OPTIONS=detect_leaks=1:abort_on_error=0:exitcode=42:print_stacktrace=1:symbolize=1",
        lsan_env,
        "UBSAN_OPTIONS=halt_on_error=0:exitcode=42:print_stacktrace=1",
        "MALLOC_PERTURB_=1",
        cfg.include_slow ? "SPEED=thorough" : "SPEED=quick"
    };

    auto test_res = core::run_process(test_argv, test_opts);
    std::string combined = test_res.stdout_data + "\n" + test_res.stderr_data;
    int final_exit_code = test_res.exit_code;
    bool any_timeout = test_res.timed_out;
    std::vector<std::string> executed_labels = active_plan.tests;

    const fs::path qos_bin = build_dir / "tests" / "qtest" / "qos-test";
    if (!cfg.include_slow && final_exit_code == 0 && !any_timeout && fs::exists(qos_bin)) {
        auto remaining_budget = std::chrono::seconds(cfg.test_timeout_sec) -
                                std::chrono::duration_cast<std::chrono::seconds>(test_res.duration);

        for (const auto& pruned : pruned_tests) {
            if (remaining_budget.count() < 15) break;

            constexpr std::string_view qos_suffix = "/qos-test";
            if (!std::string_view(pruned).starts_with("qtest-") ||
                !std::string_view(pruned).ends_with(qos_suffix)) {
                continue;
            }
            const std::string target_arch = pruned.substr(6, pruned.size() - 6 - qos_suffix.size());
            const fs::path qemu_bin = build_dir / ("qemu-system-" + target_arch);
            if (!fs::exists(qemu_bin)) continue;

            core::ProcessOptions qlist_opts;
            qlist_opts.working_dir = build_dir.string();
            qlist_opts.timeout = std::chrono::seconds(20);
            qlist_opts.extra_env = {"QTEST_QEMU_BINARY=" + qemu_bin.string()};
            auto qlist_res = core::run_process({qos_bin.string(), "-l"}, qlist_opts);
            if (qlist_res.spawn_failed || qlist_res.timed_out || qlist_res.exit_code != 0) {
                continue;
            }

            const auto subpaths = resolve_qgraph_subpaths(changed, qlist_res.stdout_data);
            if (subpaths.empty()) continue;

            std::string g_args;
            for (std::size_t i = 0; i < subpaths.size(); ++i) {
                if (i > 0) g_args.push_back(' ');
                g_args += "-p " + subpaths[i];
            }

            std::vector<std::string> qos_argv = {
                meson_bin, "test", "--print-errorlogs",
                "--timeout-multiplier", is_arm64 ? "6" : "4",
                "--test-args=" + g_args,
                pruned
            };

            core::ProcessOptions qos_opts = test_opts;
            qos_opts.timeout = remaining_budget;

            auto qos_res = core::run_process(qos_argv, qos_opts);
            combined += "\n" + qos_res.stdout_data + "\n" + qos_res.stderr_data;
            executed_labels.push_back(pruned + "[" + g_args + "]");

            remaining_budget -= std::chrono::duration_cast<std::chrono::seconds>(qos_res.duration);
            if (qos_res.timed_out) any_timeout = true;
            if (qos_res.exit_code != 0) final_exit_code = qos_res.exit_code;
            if (any_timeout || final_exit_code != 0) break;
        }
    }

    const auto finding = parse_sanitizer_output(combined);

    const std::string header =
        "SanBot v0.3.0 — Dynamic Sanitizer Report\n"
        "Host:    " + arch + "\n" +
        "Series:  " + series_title + "\n" +
        "Msg-ID:  <" + message_id + ">\n" +
        "Base:    qemu.git master (" + base_hash + ")\n" +
        "Config:  " + configure_cmd_str + "\n" +
        "Tests:   " + join_strings(executed_labels, " ") + "\n" +
        "=================================================================\n\n";

    if (finding.detected) {
        out.status = "SANITIZER_ERROR";
        out.error_summary = finding.summary;
        out.raw_log_text = header + finding.clean_report;
        return out;
    }

    if (any_timeout) {
        out.status = "TIMEOUT";
        out.error_summary = "Test suite timed out";
        out.raw_log_text = header + tail_lines(combined, 120);
        return out;
    }

    if (final_exit_code != 0) {
        out.status = "TEST_FAILED";
        out.error_summary = "Test assertion/exit failure (no sanitizer trigger)";
        out.raw_log_text = header + tail_lines(combined, 120);
        return out;
    }

    out.status = "PASS";
    out.raw_log_text = header + "All targeted tests passed cleanly under ASan/LSan/UBSan.\n\n" +
                       tail_lines(combined, 40);
    return out;
}

}
