#pragma once

#include <chrono>
#include <string>
#include <vector>

namespace sanbot::core {

struct ProcessResult {
    int exit_code{-1};
    bool timed_out{false};
    bool spawn_failed{false};
    std::string stdout_data;
    std::string stderr_data;
    std::chrono::milliseconds duration{0};
};

struct ProcessOptions {
    std::string working_dir;
    std::vector<std::string> extra_env;
    std::chrono::seconds timeout{300};
    std::size_t max_output_bytes{4 * 1024 * 1024};
};

ProcessResult run_process(const std::vector<std::string>& argv,
                          const ProcessOptions& opts = {}) noexcept;

} 
