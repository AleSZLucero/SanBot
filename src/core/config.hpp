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

[[nodiscard]] std::optional<std::vector<InboxConfig>>
load_inboxes(const std::string& path) noexcept;

[[nodiscard]] std::optional<std::vector<SubsystemRule>>
load_subsystems(const std::string& path) noexcept;

} 
