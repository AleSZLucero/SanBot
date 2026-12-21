#include "core/config.hpp"

#include <cstdlib>
#include <fstream>
#include <string_view>

namespace sanbot::core {

namespace {

std::string_view trim(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r')) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::string unquote(std::string_view sv) {
    sv = trim(sv);
    if (sv.size() >= 2 && sv.front() == '"' && sv.back() == '"') {
        sv.remove_prefix(1);
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

std::vector<std::string> parse_string_array(std::string_view sv) {
    std::vector<std::string> result;
    sv = trim(sv);
    if (sv.size() < 2 || sv.front() != '[' || sv.back() != ']') {
        return result;
    }
    sv.remove_prefix(1);
    sv.remove_suffix(1);

    std::size_t pos = 0;
    while (pos < sv.size()) {
        auto q1 = sv.find('"', pos);
        if (q1 == std::string_view::npos) break;
        auto q2 = sv.find('"', q1 + 1);
        if (q2 == std::string_view::npos) break;
        result.emplace_back(sv.substr(q1 + 1, q2 - q1 - 1));
        pos = q2 + 1;
    }
    return result;
}

}

std::optional<std::vector<InboxConfig>> load_inboxes(const std::string& path) noexcept {
    std::ifstream file(path);
    if (!file.is_open()) return std::nullopt;

    std::vector<InboxConfig> list;
    std::string line;
    while (std::getline(file, line)) {
        auto sv = trim(line);
        if (sv.empty() || sv.front() == '#') continue;
        if (sv == "[[inbox]]") {
            list.emplace_back();
            continue;
        }
        if (list.empty()) continue;

        auto eq = sv.find('=');
        if (eq == std::string_view::npos) continue;
        auto key = trim(sv.substr(0, eq));
        auto val = trim(sv.substr(eq + 1));

        if (key == "name")       list.back().name = unquote(val);
        else if (key == "url")   list.back().url = unquote(val);
        else if (key == "epoch") list.back().epoch = std::atoi(std::string(val).c_str());
    }
    return list;
}

std::optional<std::vector<SubsystemRule>> load_subsystems(const std::string& path) noexcept {
    std::ifstream file(path);
    if (!file.is_open()) return std::nullopt;

    std::vector<SubsystemRule> rules;
    std::string line;
    while (std::getline(file, line)) {
        auto sv = trim(line);
        if (sv.empty() || sv.front() == '#') continue;
        if (sv == "[[subsystem]]") {
            rules.emplace_back();
            continue;
        }
        if (rules.empty()) continue;

        auto eq = sv.find('=');
        if (eq == std::string_view::npos) continue;
        auto key = trim(sv.substr(0, eq));
        auto val = trim(sv.substr(eq + 1));

        if (key == "name")         rules.back().name = unquote(val);
        else if (key == "paths")   rules.back().paths = parse_string_array(val);
        else if (key == "targets") rules.back().targets = parse_string_array(val);
        else if (key == "tests")   rules.back().tests = parse_string_array(val);
    }
    return rules;
}

} 
