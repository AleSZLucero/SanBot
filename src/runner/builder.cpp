#include "runner/builder.hpp"
#include "core/logger.hpp"
#include "core/process.hpp"

#include <chrono>
#include <fstream>
#include <sstream>
#include <string_view>
#include <system_error>

namespace sanbot::runner {

namespace fs = std::filesystem;

namespace {

std::string join_csv(const std::vector<std::string>& items) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out.push_back(',');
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

bool tool_available(const std::string& bin) noexcept {
    auto res = core::run_process({bin, "--version"});
    return !res.spawn_failed && res.exit_code == 0;
}

} 

BuildOutcome configure_and_build_qemu(
    const fs::path& worktree_dir,
    const fs::path& build_dir,
    const std::vector<std::string>& targets,
    int jobs,
    int build_timeout_sec) noexcept {
    BuildOutcome out;
    std::error_code ec;

    const std::string target_list = join_csv(targets);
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
    } else if (use_ccache) {
        cfg_argv.emplace_back("--cc=ccache cc");
        cfg_argv.emplace_back("--cxx=ccache c++");
    }
    if (use_lld) {
        cfg_argv.emplace_back("--extra-ldflags=-fuse-ld=lld");
    }

    out.configure_cmd = "../worktree-run/configure";
    for (std::size_t i = 1; i < cfg_argv.size(); ++i) {
        out.configure_cmd += " " + cfg_argv[i];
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
            out.timed_out = cfg_res.timed_out;
            out.error_summary = "QEMU configure failed";
            out.raw_detail = cfg_res.stdout_data + "\n" + cfg_res.stderr_data;
            return out;
        }
        write_file_str(target_stamp, target_list);
    }

    sanbot::log::info("Building QEMU with ASan+UBSan (-j" + std::to_string(jobs) + ")...");
    core::ProcessOptions build_opts;
    build_opts.working_dir = build_dir.string();
    build_opts.timeout = std::chrono::seconds(build_timeout_sec);
    build_opts.extra_env = {"ASAN_OPTIONS=detect_leaks=0"};

    auto build_res = core::run_process(
        {"ninja", "-j" + std::to_string(jobs)},
        build_opts);

    if (build_res.spawn_failed || build_res.timed_out || build_res.exit_code != 0) {
        out.timed_out = build_res.timed_out;
        out.error_summary = build_res.timed_out ? "Build timed out" : "Compilation failed under sanitizers";
        out.raw_detail = build_res.stdout_data + "\n" + build_res.stderr_data;
        return out;
    }

    out.ok = true;
    return out;
}

} 
