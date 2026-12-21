#include "core/config.hpp"
#include "core/db.hpp"
#include "core/logger.hpp"
#include "core/process.hpp"
#include "ingest/mirror.hpp"

#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>

namespace {

constexpr std::string_view kVersion = "0.1.0";

void print_usage(const char* prog) noexcept {
    std::fprintf(stdout,
        "Usage: %s [OPTIONS]\n\n"
        "Options:\n"
        "  --config-dir <dir>   Path to configuration directory (default: config)\n"
        "  --data-dir <dir>     Path to state/mirrors directory (default: .sanbot-data)\n"
        "  --sync               Fetch public-inbox mirrors and enqueue new patch series\n"
        "  --self-test          Verify configuration files and POSIX process runner\n"
        "  --version            Print version information and exit\n"
        "  --help               Show this help message and exit\n",
        prog);
}

} // namespace

int main(int argc, char** argv) {
    std::string config_dir = "config";
    std::string data_dir = ".sanbot-data";
    bool self_test = false;
    bool do_sync = false;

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
        if (arg == "--self-test") {
            self_test = true;
            continue;
        }
        if (arg == "--sync") {
            do_sync = true;
            continue;
        }
        if (arg == "--config-dir" && i + 1 < argc) {
            config_dir = argv[++i];
            continue;
        }
        if (arg == "--data-dir" && i + 1 < argc) {
            data_dir = argv[++i];
            continue;
        }
        sanbot::log::error("Unknown or incomplete command-line argument");
        print_usage(argv[0]);
        return 1;
    }

    auto inboxes = sanbot::core::load_inboxes(config_dir + "/inboxes.toml");
    if (!inboxes) {
        sanbot::log::error("Failed to load inboxes configuration");
        return 1;
    }

    auto subsystems = sanbot::core::load_subsystems(config_dir + "/subsystems.toml");
    if (!subsystems) {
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
                     "OK: loaded %zu inboxes, %zu subsystems (%lld ms): %s",
                     inboxes->size(),
                     subsystems->size(),
                     static_cast<long long>(res.duration.count()),
                     res.stdout_data.c_str());
        return 0;
    }

    if (do_sync) {
        std::error_code ec;
        std::filesystem::create_directories(data_dir, ec);

        sanbot::core::Database db;
        if (!db.open(data_dir + "/sanbot.db")) {
            sanbot::log::error("Failed to initialize SQLite database");
            return 1;
        }

        if (!sanbot::ingest::sync_all_inboxes(data_dir, *inboxes, db)) {
            sanbot::log::error("Inbox synchronization encountered errors");
            return 1;
        }

        const int queued = db.count_series_by_status("QUEUED");
        const int collecting = db.count_series_by_status("COLLECTING");
        std::fprintf(stdout, "Sync complete. QUEUED=%d COLLECTING=%d\n", queued, collecting);
        return 0;
    }

    print_usage(argv[0]);
    return 0;
}

