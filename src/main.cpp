#include "core/config.hpp"
#include "core/db.hpp"
#include "core/logger.hpp"
#include "core/process.hpp"
#include "export/web_exporter.hpp"
#include "ingest/mirror.hpp"
#include "runner/executor.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>

namespace {

constexpr std::string_view kVersion = "0.2.0";
std::atomic<bool> g_stop_requested{false};

extern "C" void handle_shutdown_signal(int) noexcept {
    g_stop_requested.store(true, std::memory_order_relaxed);
}

void print_usage(const char* prog) noexcept {
    std::fprintf(stdout,
        "Usage: %s [OPTIONS]\n\n"
        "Options:\n"
        "  --config-dir <dir>   Path to configuration directory (default: config)\n"
        "  --data-dir <dir>     Path to state/mirrors directory (default: .sanbot-data)\n"
        "  --docs-dir <dir>     Path to GitHub Pages docs directory (default: docs)\n"
        "  --sync               Fetch public-inbox mirrors and enqueue new patch series\n"
        "  --run-once           Sync inboxes, run up to --max-series queued series, export docs\n"
        "  --daemon             Run continuously in polling loop (SIGINT/SIGTERM safe)\n"
        "  --max-series <N>     Max series to execute per cycle (default: 2)\n"
        "  --poll-sec <N>       Daemon sleep interval in seconds (default: 300)\n"
        "  --push               Automatically git commit and push docs/ updates\n"
        "  --include-slow       Include Meson 'slow' test suite (recommended on dedicated VPS)\n"
        "  --mbox <file>        Run sanitizers on a local .mbx patch series\n"
        "  --jobs <N>           Parallel build jobs for ninja (default: 2)\n"
        "  --self-test          Verify configuration files and POSIX process runner\n"
        "  --version            Print version information and exit\n"
        "  --help               Show this help message and exit\n",
        prog);
}

std::string join_csv(const std::vector<std::string>& items) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out.push_back(',');
        out.append(items[i]);
    }
    return out;
}

void process_queued_series(sanbot::core::Database& db,
                           const sanbot::core::SubsystemsConfig& subsys_cfg,
                           const sanbot::runner::RunConfig& rcfg,
                           const std::string& docs_dir,
                           int max_series) noexcept {
    namespace fs = std::filesystem;
    const fs::path tmp_dir = fs::path(rcfg.data_dir) / "tmp-mbox";
    std::error_code ec;
    fs::create_directories(tmp_dir, ec);

    for (int i = 0; i < max_series; ++i) {
        if (g_stop_requested.load(std::memory_order_relaxed)) break;

        auto next = db.pop_next_queued_series();
        if (!next) {
            sanbot::log::info("No more QUEUED series waiting.");
            break;
        }

        sanbot::log::info("Processing queued series: " + next->subject);
        const fs::path mbox_out = tmp_dir / "current.mbx";
        fs::remove(mbox_out, ec);

        sanbot::core::ProcessOptions b4_opts;
        b4_opts.timeout = std::chrono::seconds(90);
        auto b4_res = sanbot::core::run_process(
            {"b4", "am", "--no-cover", "-o", tmp_dir.string(), "-n", "current.mbx", next->series_id},
            b4_opts);

        if (b4_res.spawn_failed || b4_res.timed_out || b4_res.exit_code != 0 || !fs::exists(mbox_out)) {
            sanbot::log::warn("b4 am failed for " + next->series_id + ": " + b4_res.stderr_data);
            (void)db.finish_series_run(next->series_id, "APPLY_FAILED", "b4 am retrieval failed", "", "");
            continue;
        }

        auto outcome = sanbot::runner::run_mbox_series(
            mbox_out.string(), next->subject, next->series_id, subsys_cfg, rcfg);

        std::string rel_log;
        if (!outcome.raw_log_text.empty()) {
            rel_log = sanbot::export_web::make_safe_log_filename(next->series_id);
            if (!sanbot::export_web::write_raw_log_file(docs_dir, rel_log, outcome.raw_log_text)) {
                sanbot::log::warn("Failed to write raw log file for " + next->series_id);
                rel_log.clear();
            }
        }

        const std::string targets_csv = join_csv(outcome.targets);
        if (!db.finish_series_run(next->series_id, outcome.status, outcome.error_summary, targets_csv, rel_log)) {
            sanbot::log::error("Failed to record series completion in SQLite");
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    std::signal(SIGINT, handle_shutdown_signal);
    std::signal(SIGTERM, handle_shutdown_signal);

    std::string config_dir = "config";
    std::string data_dir = ".sanbot-data";
    std::string docs_dir = "docs";
    std::string mbox_file;
    int jobs = 2;
    int max_series = 2;
    int poll_sec = 300;
    bool self_test = false;
    bool do_sync = false;
    bool run_once = false;
    bool daemon_mode = false;
    bool auto_push = false;
    bool include_slow = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return 0;
        }
        if (arg == "--version" || arg == "-v") {
            std::fprintf(stdout, "sanbot %.*s\n",
                         static_cast<int>(kVersion.size()), kVersion.data());
            return 0;
        }
        if (arg == "--self-test")    { self_test = true; continue; }
        if (arg == "--sync")         { do_sync = true; continue; }
        if (arg == "--run-once")     { run_once = true; continue; }
        if (arg == "--daemon")       { daemon_mode = true; continue; }
        if (arg == "--push")         { auto_push = true; continue; }
        if (arg == "--include-slow") { include_slow = true; continue; }
        if (arg == "--config-dir" && i + 1 < argc) { config_dir = argv[++i]; continue; }
        if (arg == "--data-dir" && i + 1 < argc)   { data_dir = argv[++i]; continue; }
        if (arg == "--docs-dir" && i + 1 < argc)   { docs_dir = argv[++i]; continue; }
        if (arg == "--mbox" && i + 1 < argc)       { mbox_file = argv[++i]; continue; }
        if (arg == "--jobs" && i + 1 < argc)       { jobs = std::max(1, std::atoi(argv[++i])); continue; }
        if (arg == "--max-series" && i + 1 < argc) { max_series = std::max(1, std::atoi(argv[++i])); continue; }
        if (arg == "--poll-sec" && i + 1 < argc)   { poll_sec = std::max(10, std::atoi(argv[++i])); continue; }

        sanbot::log::error("Unknown or incomplete command-line argument");
        print_usage(argv[0]);
        return 1;
    }

    const std::string host_arch = sanbot::core::detect_host_arch();

    auto inboxes = sanbot::core::load_inboxes(config_dir + "/inboxes.toml");
    if (!inboxes) {
        sanbot::log::error("Failed to load inboxes configuration");
        return 1;
    }

    auto subsys_cfg = sanbot::core::load_subsystems(config_dir + "/subsystems.toml");
    if (!subsys_cfg) {
        sanbot::log::error("Failed to load subsystems configuration");
        return 1;
    }

    if (self_test) {
        sanbot::log::info("Running POSIX subprocess self-test...");
        auto res = sanbot::core::run_process({"git", "--version"});
        if (res.spawn_failed || res.timed_out || res.exit_code != 0) {
            sanbot::log::error("Subprocess self-test failed");
            return 1;
        }
        std::fprintf(stdout,
                     "OK [host=%s]: loaded %zu inboxes, %zu subsystems (%lld ms): %s",
                     host_arch.c_str(),
                     inboxes->size(),
                     subsys_cfg->rules.size(),
                     static_cast<long long>(res.duration.count()),
                     res.stdout_data.c_str());
        return 0;
    }

    if (!mbox_file.empty()) {
        sanbot::runner::RunConfig rcfg;
        rcfg.config_dir = config_dir;
        rcfg.data_dir = data_dir;
        rcfg.host_arch = host_arch;
        rcfg.jobs = jobs;
        rcfg.include_slow = include_slow;

        auto outcome = sanbot::runner::run_mbox_series(
            mbox_file, mbox_file, "local-mbox", *subsys_cfg, rcfg);

        std::fprintf(stdout, "Result: %s", outcome.status.c_str());
        if (!outcome.error_summary.empty()) {
            std::fprintf(stdout, " (%s)", outcome.error_summary.c_str());
        }
        std::fprintf(stdout, "\n");

        const std::string out_log = data_dir + "/last-mbox-report.txt";
        std::ofstream ofs(out_log);
        if (ofs.is_open()) {
            ofs << outcome.raw_log_text;
            std::fprintf(stdout, "Full report saved to: %s\n", out_log.c_str());
        }
        return (outcome.status == "PASS" || outcome.status == "SKIPPED") ? 0 : 1;
    }

    if (do_sync || run_once || daemon_mode) {
        std::error_code ec;
        std::filesystem::create_directories(data_dir, ec);

        sanbot::core::Database db;
        if (!db.open(data_dir + "/sanbot.db")) {
            sanbot::log::error("Failed to initialize SQLite database");
            return 1;
        }

        const int recovered = db.recover_stale_running_series(3600);
        if (recovered > 0) {
            sanbot::log::warn("Recovered " + std::to_string(recovered) + " stale RUNNING series back to QUEUED");
        }

        if (do_sync && !run_once && !daemon_mode) {
            if (!sanbot::ingest::sync_all_inboxes(data_dir, *inboxes, db)) {
                sanbot::log::error("Inbox synchronization encountered errors");
                return 1;
            }
            const int queued = db.count_series_by_status("QUEUED");
            const int collecting = db.count_series_by_status("COLLECTING");
            std::fprintf(stdout, "Sync complete. QUEUED=%d COLLECTING=%d\n", queued, collecting);
            return 0;
        }

        sanbot::runner::RunConfig rcfg;
        rcfg.config_dir = config_dir;
        rcfg.data_dir = data_dir;
        rcfg.host_arch = host_arch;
        rcfg.jobs = jobs;
        rcfg.include_slow = include_slow;

        do {
            sanbot::log::info("Starting SanBot cycle on host=" + host_arch + "...");
            (void)sanbot::ingest::sync_all_inboxes(data_dir, *inboxes, db);
            process_queued_series(db, *subsys_cfg, rcfg, docs_dir, max_series);

            if (!sanbot::export_web::export_static_site(docs_dir, kVersion, *inboxes, db)) {
                sanbot::log::warn("Failed to export static web files");
            } else if (auto_push) {
                (void)sanbot::export_web::git_push_docs(docs_dir);
            }

            if (!daemon_mode) break;

            for (int s = 0; s < poll_sec && !g_stop_requested.load(std::memory_order_relaxed); ++s) {
                std::this_thread::sleep_for(std::chrono::seconds(1));
            }
        } while (!g_stop_requested.load(std::memory_order_relaxed));

        sanbot::log::info("SanBot shut down cleanly.");
        return 0;
    }

    print_usage(argv[0]);
    return 0;
}
