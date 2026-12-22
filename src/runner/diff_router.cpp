#include "runner/diff_router.hpp"

#include <algorithm>

namespace sanbot::runner {

namespace {

bool is_ignorable_file(std::string_view path) noexcept {
    return path.starts_with("docs/") ||
           path.starts_with(".gitlab-ci.d/") ||
           path.starts_with(".github/") ||
           path.starts_with("po/") ||
           path.starts_with("scripts/ci/") ||
           path.starts_with("contrib/") ||
           path == "MAINTAINERS" ||
           path == "VERSION" ||
           path == "LICENSE" ||
           path == "COPYING" ||
           path == "scripts/checkpatch.pl" ||
           path == "scripts/nsis.py" ||
           path.ends_with(".md") ||
           path.ends_with(".rst");
}

void push_unique(std::vector<std::string>& vec, const std::string& val) {
    if (std::find(vec.begin(), vec.end(), val) == vec.end()) {
        vec.push_back(val);
    }
}

} // namespace

std::vector<std::string> extract_changed_files(std::string_view diff_text) {
    std::vector<std::string> files;
    std::size_t pos = 0;

    while (pos < diff_text.size()) {
        std::size_t eol = diff_text.find('\n', pos);
        std::string_view line = (eol == std::string_view::npos)
                                    ? diff_text.substr(pos)
                                    : diff_text.substr(pos, eol - pos);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }

        constexpr std::string_view prefix = "diff --git a/";
        if (line.starts_with(prefix)) {
            std::string_view rest = line.substr(prefix.size());
            auto space_b = rest.find(" b/");
            if (space_b != std::string_view::npos) {
                std::string_view file_path = rest.substr(space_b + 3);
                push_unique(files, std::string(file_path));
            }
        }

        if (eol == std::string_view::npos) break;
        pos = eol + 1;
    }
    return files;
}

ExecutionPlan build_execution_plan(
    const std::vector<std::string>& changed_files,
    const core::SubsystemsConfig& config,
    std::string_view host_arch) {
    ExecutionPlan plan;

    std::vector<std::string> relevant_files;
    for (const auto& f : changed_files) {
        if (!is_ignorable_file(f)) {
            relevant_files.push_back(f);
        }
    }

    if (relevant_files.empty()) {
        plan.skip = true;
        return plan;
    }

    for (const auto& file : relevant_files) {
        for (const auto& rule : config.rules) {
            bool matched = false;
            for (const auto& pattern : rule.paths) {
                if (pattern.empty() || std::string_view(file).starts_with(pattern)) {
                    matched = true;
                    break;
                }
            }
            if (matched) {
                push_unique(plan.matched_subsystems, rule.name);
                for (const auto& t : rule.targets) push_unique(plan.targets, t);
                for (const auto& ts : rule.tests)  push_unique(plan.tests, ts);
            }
        }
    }

    const bool is_arm64 = (host_arch == "aarch64" || host_arch == "arm64");

    if (plan.targets.empty()) {
        if (!config.default_targets.empty()) {
            plan.targets = config.default_targets;
        } else if (is_arm64) {
            plan.targets.emplace_back("aarch64-softmmu");
        } else {
            plan.targets.emplace_back("x86_64-softmmu");
        }
    }

    if (plan.tests.empty()) {
        if (!config.default_tests.empty()) {
            plan.tests = config.default_tests;
        } else {
            plan.tests.emplace_back("suite:unit");
            if (is_arm64) {
                plan.tests.emplace_back("suite:qtest-aarch64");
            }
        }
    }

    return plan;
}

}
