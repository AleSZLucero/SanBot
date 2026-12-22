#include "runner/diff_router.hpp"

#include <algorithm>
#include <filesystem>

namespace sanbot::runner {

namespace fs = std::filesystem;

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

std::string_view trim_ws(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r')) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::string normalize_meson_test_entry(std::string_view line) {
    line = trim_ws(line);
    if (line.starts_with("qemu:")) {
        line.remove_prefix(5);
    }
    std::string out;
    out.reserve(line.size());
    for (char c : line) {
        if (c != ' ') out.push_back(c);
    }
    return out;
}

std::vector<std::string> parse_registered_tests(std::string_view meson_test_list_output) {
    std::vector<std::string> registered;
    std::size_t pos = 0;
    while (pos < meson_test_list_output.size()) {
        std::size_t eol = meson_test_list_output.find('\n', pos);
        std::string_view line = (eol == std::string_view::npos)
                                    ? meson_test_list_output.substr(pos)
                                    : meson_test_list_output.substr(pos, eol - pos);
        std::string norm = normalize_meson_test_entry(line);
        if (!norm.empty()) {
            registered.push_back(std::move(norm));
        }
        if (eol == std::string_view::npos) break;
        pos = eol + 1;
    }
    return registered;
}

std::vector<std::string> extract_device_tokens(const std::vector<std::string>& changed_files) {
    std::vector<std::string> tokens;
    for (const auto& f : changed_files) {
        if (is_ignorable_file(f)) continue;
        const fs::path p(f);
        std::string stem = p.stem().string();
        if (stem.size() < 3 || stem == "core" || stem == "common" || stem == "util") {
            continue;
        }
        push_unique(tokens, stem);

        std::string norm = stem;
        for (char& c : norm) {
            if (c == '_') c = '-';
        }
        push_unique(tokens, norm);

        for (std::string_view suf : {"-core", "-common", "-pci", "-mmio", "-sysbus"}) {
            if (norm.size() > suf.size() + 2 && std::string_view(norm).ends_with(suf)) {
                push_unique(tokens, norm.substr(0, norm.size() - suf.size()));
            }
        }
        for (std::string_view pre : {"i2c-mux-", "pci-", "virtio-"}) {
            if (norm.size() > pre.size() + 2 && std::string_view(norm).starts_with(pre)) {
                push_unique(tokens, norm.substr(pre.size()));
            }
        }
    }
    return tokens;
}

}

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

void augment_plan_with_meson_tests(
    ExecutionPlan& plan,
    const std::vector<std::string>& changed_files,
    std::string_view meson_test_list_output) {
    if (meson_test_list_output.empty()) return;

    const auto registered = parse_registered_tests(meson_test_list_output);
    if (registered.empty()) return;

    const auto stems = extract_device_tokens(changed_files);
    if (stems.empty()) return;

    for (const auto& target : plan.targets) {
        constexpr std::string_view softmmu_suffix = "-softmmu";
        constexpr std::string_view linux_user_suffix = "-linux-user";

        if (target.ends_with(softmmu_suffix)) {
            const std::string arch = target.substr(0, target.size() - softmmu_suffix.size());
            const std::string qtest_prefix = "qtest-" + arch;
            const std::string tcg_prefix = "tcg-" + arch + "-softmmu";

            const bool has_qtest_suite =
                std::find(plan.tests.begin(), plan.tests.end(), "suite:" + qtest_prefix) != plan.tests.end();

            for (const auto& stem : stems) {
                if (!has_qtest_suite) {
                    const std::string c1 = qtest_prefix + "/" + stem + "-test";
                    const std::string c2 = qtest_prefix + "/" + stem;
                    for (const auto& cand : {c1, c2}) {
                        if (std::find(registered.begin(), registered.end(), cand) != registered.end()) {
                            push_unique(plan.tests, cand);
                        }
                    }
                }
                const std::string tcg_cand = tcg_prefix + "/" + stem;
                if (std::find(registered.begin(), registered.end(), tcg_cand) != registered.end()) {
                    push_unique(plan.tests, tcg_cand);
                }
            }
        } else if (target.ends_with(linux_user_suffix)) {
            const std::string arch = target.substr(0, target.size() - linux_user_suffix.size());
            const std::string tcg_prefix = "tcg-" + arch + "-linux-user";
            const std::string user_prefix = "linux-user-" + arch;

            for (const auto& stem : stems) {
                const std::string c1 = tcg_prefix + "/" + stem;
                const std::string c2 = user_prefix + "/" + stem;
                for (const auto& cand : {c1, c2}) {
                    if (std::find(registered.begin(), registered.end(), cand) != registered.end()) {
                        push_unique(plan.tests, cand);
                    }
                }
            }
        }
    }
}

std::vector<std::string> filter_unavailable_meson_tests(
    ExecutionPlan& plan,
    std::string_view active_meson_test_list_output) {
    std::vector<std::string> pruned;
    if (active_meson_test_list_output.empty()) {
        return pruned;
    }

    const auto registered = parse_registered_tests(active_meson_test_list_output);
    if (registered.empty()) {
        return pruned;
    }

    std::vector<std::string> kept;
    kept.reserve(plan.tests.size());

    for (const auto& item : plan.tests) {
        if (item == "unit/*" || std::string_view(item).starts_with("suite:")) {
            kept.push_back(item);
            continue;
        }
        if (std::find(registered.begin(), registered.end(), item) != registered.end()) {
            kept.push_back(item);
        } else {
            pruned.push_back(item);
        }
    }

    plan.tests = std::move(kept);
    return pruned;
}

std::vector<std::string> resolve_qgraph_subpaths(
    const std::vector<std::string>& changed_files,
    std::string_view qos_list_output) {
    std::vector<std::string> matched_paths;
    if (qos_list_output.empty()) return matched_paths;

    const auto tokens = extract_device_tokens(changed_files);
    if (tokens.empty()) return matched_paths;

    std::size_t pos = 0;
    while (pos < qos_list_output.size()) {
        std::size_t eol = qos_list_output.find('\n', pos);
        std::string_view line = (eol == std::string_view::npos)
                                    ? qos_list_output.substr(pos)
                                    : qos_list_output.substr(pos, eol - pos);
        line = trim_ws(line);

        if (line.starts_with('/')) {
            for (const auto& tok : tokens) {
                const std::string needle = "/" + tok;
                const auto hit = line.find(needle);
                if (hit != std::string_view::npos) {
                    const auto next_slash = line.find('/', hit + 1);
                    std::string_view subpath = (next_slash == std::string_view::npos)
                                                   ? line
                                                   : line.substr(0, next_slash);
                    push_unique(matched_paths, std::string(subpath));
                    break;
                }
            }
        }

        if (eol == std::string_view::npos) break;
        pos = eol + 1;
    }

    if (matched_paths.size() > 8) {
        matched_paths.resize(8);
    }
    return matched_paths;
}

}
