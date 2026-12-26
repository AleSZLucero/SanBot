#include "runner/builder.hpp"
#include "core/logger.hpp"
#include "core/process.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string_view>
#include <system_error>

namespace sanbot::runner {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kMaxCachedBuildProfiles = 3;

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

std::string resolve_qemu_base_commit(const fs::path& worktree_dir) noexcept {
    core::ProcessOptions opts;
    opts.working_dir = worktree_dir.string();
    opts.timeout = std::chrono::seconds(15);

    auto res = core::run_process({"git", "log", "-n", "64", "--format=%H %ce"}, opts);
    if (!res.spawn_failed && res.exit_code == 0) {
        std::istringstream iss(res.stdout_data);
        std::string line;
        while (std::getline(iss, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
                line.pop_back();
            }
            const auto sp = line.find(' ');
            if (sp != std::string::npos) {
                const std::string_view email = std::string_view(line).substr(sp + 1);
                if (email != "sanbot@localhost") {
                    return line.substr(0, sp);
                }
            }
        }
    }

    auto head = core::run_process({"git", "rev-parse", "HEAD"}, opts);
    std::string oid = head.stdout_data;
    while (!oid.empty() && (oid.back() == '\r' || oid.back() == '\n')) {
        oid.pop_back();
    }
    return oid;
}

std::string make_profile_dir_name(const std::vector<std::string>& targets, bool rust_enabled) {
    std::vector<std::string> sorted = targets;
    std::sort(sorted.begin(), sorted.end());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());

    std::string key = join_csv(sorted);
    if (rust_enabled) {
        key += "+rust";
    }

    std::uint64_t hash = 14695981039346656037ULL;
    for (char ch : key) {
        hash ^= static_cast<std::uint64_t>(static_cast<unsigned char>(ch));
        hash *= 1099511628211ULL;
    }

    char hex[20]{};
    std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(hash));
    return std::string("asan-ubsan-") + hex;
}

void touch_profile_stamp(const fs::path& build_dir) noexcept {
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    write_file_str(build_dir / ".sanbot-last-used", std::to_string(now));
}

void prune_stale_build_dirs(const fs::path& builds_root, const fs::path& active_dir) noexcept {
    std::error_code ec;
    if (!fs::exists(builds_root, ec)) return;

    struct ProfileEntry {
        fs::path path;
        std::int64_t last_used{0};
    };

    std::vector<ProfileEntry> entries;
    for (const auto& entry : fs::directory_iterator(builds_root, ec)) {
        if (!entry.is_directory(ec)) continue;
        const fs::path p = entry.path();
        if (p == active_dir) continue;

        const std::string name = p.filename().string();
        if (!std::string_view(name).starts_with("asan-ubsan")) continue;

        std::int64_t ts = 0;
        const std::string stamp = read_file_str(p / ".sanbot-last-used");
        if (!stamp.empty()) {
            ts = std::strtoll(stamp.c_str(), nullptr, 10);
        } else {
            const auto ftime = fs::last_write_time(p, ec);
            if (!ec) {
                ts = ftime.time_since_epoch().count();
            }
        }
        entries.push_back({p, ts});
    }

    const std::size_t max_others = (kMaxCachedBuildProfiles > 1) ? (kMaxCachedBuildProfiles - 1) : 0;
    if (entries.size() <= max_others) return;

    std::sort(entries.begin(), entries.end(), [](const ProfileEntry& a, const ProfileEntry& b) {
        return a.last_used > b.last_used;
    });

    for (std::size_t i = max_others; i < entries.size(); ++i) {
        sanbot::log::info("Pruning old build profile directory (LRU): " + entries[i].path.filename().string());
        fs::remove_all(entries[i].path, ec);
    }
}

} 

BuildOutcome configure_and_build_qemu(
    const fs::path& worktree_dir,
    const fs::path& builds_root,
    const std::vector<std::string>& targets,
    bool enable_rust,
    int jobs,
    int build_timeout_sec) noexcept {
    BuildOutcome out;
    std::error_code ec;

    const bool use_lld = tool_available("ld.lld");
    const bool use_clang = tool_available("clang") && tool_available("clang++");
    const bool use_ccache = tool_available("ccache");

    bool rust_enabled = false;
    if (enable_rust) {
        if (tool_available("rustc") && tool_available("bindgen")) {
            rust_enabled = true;
        } else {
            sanbot::log::warn("Patch touches rust/ but rustc or bindgen is unavailable; building without --enable-rust");
        }
    }

    const fs::path build_dir = builds_root / make_profile_dir_name(targets, rust_enabled);
    out.resolved_build_dir = build_dir;
    fs::create_directories(build_dir, ec);
    touch_profile_stamp(build_dir);
    prune_stale_build_dirs(builds_root, build_dir);

    const std::string target_list = join_csv(targets);
    const std::string base_commit = resolve_qemu_base_commit(worktree_dir);
    const std::string profile_sig = target_list + (rust_enabled ? "+rust" : "") + "@" + base_commit;
    const fs::path target_stamp = build_dir / ".sanbot-targets";
    const std::string prev_sig = read_file_str(target_stamp);

    std::vector<std::string> cfg_argv = {
        (worktree_dir / "configure").string(),
        "--enable-asan",
        "--enable-ubsan",
        "--enable-debug",
        "--enable-werror",
        "--disable-docs",
        "--target-list=" + target_list
    };
    if (rust_enabled) {
        cfg_argv.emplace_back("--enable-rust");
    }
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

    out.configure_cmd = "../../worktree-run/configure";
    for (std::size_t i = 1; i < cfg_argv.size(); ++i) {
        out.configure_cmd += " " + cfg_argv[i];
    }

    if (prev_sig != profile_sig || !fs::exists(build_dir / "build.ninja")) {
        if (!prev_sig.empty() && prev_sig != profile_sig) {
            sanbot::log::info("Build profile or base commit changed (" + prev_sig + " -> " + profile_sig + "), resetting build dir...");
            fs::remove_all(build_dir, ec);
            fs::create_directories(build_dir, ec);
            touch_profile_stamp(build_dir);
        }

        sanbot::log::info("Configuring QEMU sanitizers build (" + profile_sig + ")...");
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
        write_file_str(target_stamp, profile_sig);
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

    touch_profile_stamp(build_dir);
    out.ok = true;
    return out;
}

}
