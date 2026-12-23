#pragma once

#include "runner/diff_router.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace sanbot::runner {

struct TestRunConfig {
    std::filesystem::path config_dir;
    std::filesystem::path data_root;
    std::filesystem::path worktree_dir;
    std::filesystem::path build_dir;
    std::string host_arch;
    int jobs{2};
    int test_timeout_sec{900};
    bool include_slow{false};
};

struct TestRunResult {
    int exit_code{-1};
    bool timed_out{false};
    std::vector<std::string> executed_labels;
    std::string combined_log;
};

[[nodiscard]] TestRunResult run_sanitized_tests(
    const TestRunConfig& cfg,
    const ExecutionPlan& base_plan,
    const std::vector<std::string>& changed_files) noexcept;

} 
