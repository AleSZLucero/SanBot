#include "core/config.hpp"
#include "core/logger.hpp"
#include "core/process.hpp"

#include <cstdio>
#include <string_view>

int main(int argc, char** argv) {
    sanbot::log::info("Starting SanBot v0.1.0 (Hito 1 self-check)");

    auto inboxes = sanbot::core::load_inboxes("config/inboxes.toml");
    if (!inboxes) {
        sanbot::log::error("Could not load config/inboxes.toml");
        return 1;
    }

    auto subsystems = sanbot::core::load_subsystems("config/subsystems.toml");
    if (!subsystems) {
        sanbot::log::error("Could not load config/subsystems.toml");
        return 1;
    }

    std::printf("Loaded %zu inboxes and %zu subsystem rules.\n",
                inboxes->size(), subsystems->size());

    if (argc > 1 && std::string_view(argv[1]) == "--test-proc") {
        sanbot::log::info("Testing POSIX process runner...");
        auto res = sanbot::core::run_process({"git", "--version"});
        std::printf("exit=%d timeout=%d duration=%lldms out=%s",
                    res.exit_code,
                    res.timed_out ? 1 : 0,
                    static_cast<long long>(res.duration.count()),
                    res.stdout_data.c_str());
    }

    return 0;
}
