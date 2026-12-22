#pragma once

#include <optional>
#include <string>
#include <vector>

namespace sanbot::core {

struct InboxConfig {
    std::string name;
    std::string url;
    int epoch{0};
};

struct SubsystemRule {
    std::string name;
    std::vector<std::string> paths;
    std::vector<std::string> targets;
    std::vector<std::string> tests;
};

struct SubsystemsConfig {
    std::vector<std::string> default_targets;
    std::vector<std::string> default_tests;
    std::vector<SubsystemRule> rules;
};

[[nodiscard]] std::string detect_host_arch() noexcept;

[[nodiscard]] std::optional<std::vector<InboxConfig>>
load_inboxes(const std::string& path) noexcept;

[[nodiscard]] std::optional<SubsystemsConfig>
load_subsystems(const std::string& path) noexcept;

}
