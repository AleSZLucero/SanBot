#pragma once

#include "runner/builder.hpp"
#include "runner/executor.hpp"
#include "runner/git_workspace.hpp"
#include "runner/sanitizer.hpp"
#include "runner/test_runner.hpp"

#include <string>
#include <vector>

namespace sanbot::runner {

[[nodiscard]] SeriesRunOutcome format_apply_error(
    const std::string& series_title,
    const std::vector<std::string>& targets,
    const WorkspacePrepResult& ws_res);

[[nodiscard]] SeriesRunOutcome format_apply_error(
    const std::string& series_title,
    const std::vector<std::string>& targets,
    const PatchApplyResult& apply_res);

[[nodiscard]] SeriesRunOutcome format_build_error(
    const std::string& series_title,
    const std::string& host_arch,
    const std::string& base_hash,
    const std::vector<std::string>& targets,
    const BuildOutcome& build_res);

[[nodiscard]] SeriesRunOutcome format_test_report(
    const std::string& series_title,
    const std::string& message_id,
    const std::string& host_arch,
    const std::string& base_hash,
    const std::string& configure_cmd,
    const std::vector<std::string>& targets,
    const TestRunResult& test_res,
    const SanitizerFinding& finding);

} 
