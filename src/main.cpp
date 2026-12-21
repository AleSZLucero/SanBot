#include "core/config.hpp"
#include "core/logger.hpp"
#include "core/process.hpp"

#include <cstdio>
#include <string>
#include <string_view>

namespace {

constexpr std::string_view kVersion = "0.1.0";

void print_usage(const char* prog) noexcept {
    std::fprintf(stdout,
        "Usage: %s [OPTIONS]\n\n"
        "Options:\n"
        "  --config-dir <dir>   Path to configuration directory (default: config)\n"
        "  --self-test          Verify configuration files and POSIX process runner\n"
        "  --version            Print version information and exit\n"
        "  --help               Show this help message and exit\n",
        prog);
}

} // namespace

int main(int argc, char** argv) {
    std::string config_dir = "config";
    bool self_test = false;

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
        if (arg == "--config-dir" && i + 1 < argc) {
            config_dir = argv[++i];
            continue;
        }
        sanbot::log::error("Unknown or incomplete command-line argument");
        print_usage(argv[0]);
        return 1;
    }

    const std::string inboxes_path = config_dir + "/inboxes.toml";
    const std::string subsystems_path = config_dir + "/subsystems.toml";

    auto inboxes = sanbot::core::load_inboxes(inboxes_path);
    if (!inboxes) {
        sanbot::log::error("Failed to load inboxes configuration");
        return 1;
    }

    auto subsystems = sanbot::core::load_subsystems(subsystems_path);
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

    sanbot::log::info("Configuration loaded successfully. Nothing to run yet.");
    return 0;
}

