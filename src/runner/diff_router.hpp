#pragma once

#include "core/config.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace sanbot::runner {

struct ExecutionPlan {
    bool skip{false};
    std::vector<std::string> matched_subsystems;
    std::vector<std::string> targets;
    std::vector<std::string> tests;
};

[[nodiscard]] std::vector<std::string> extract_changed_files(std::string_view diff_text);

[[nodiscard]] ExecutionPlan build_execution_plan(
    const std::vector<std::string>& changed_files,
    const core::SubsystemsConfig& config,
    std::string_view host_arch = "");

void augment_plan_with_meson_tests(
    ExecutionPlan& plan,
    const std::vector<std::string>& changed_files,
    std::string_view meson_test_list_output);

[[nodiscard]] std::vector<std::string> filter_unavailable_meson_tests(
    ExecutionPlan& plan,
    std::string_view active_meson_test_list_output);

[[nodiscard]] std::vector<std::string> resolve_qgraph_subpaths(
    const std::vector<std::string>& changed_files,
    std::string_view qos_list_output);

}
