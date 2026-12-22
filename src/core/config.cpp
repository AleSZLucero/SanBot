#include "core/config.hpp"

#include <cstdlib>
#include <fstream>
#include <string_view>
#include <sys/utsname.h>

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

std::string detect_host_arch() noexcept {
    struct utsname uts{};
    if (::uname(&uts) == 0 && uts.machine[0] != '\0') {
        return std::string(uts.machine);
    }
#if defined(__aarch64__)
    return "aarch64";
#elif defined(__x86_64__)
    return "x86_64";
#else
    return "unknown";
#endif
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

std::optional<SubsystemsConfig> load_subsystems(const std::string& path) noexcept {
    std::ifstream file(path);
    if (!file.is_open()) return std::nullopt;

    enum class Section {
        None,
        Defaults,
        Subsystem
    };

    SubsystemsConfig cfg;
    Section current = Section::None;
    std::string line;

    while (std::getline(file, line)) {
        auto sv = trim(line);
        if (sv.empty() || sv.front() == '#') continue;

        if (sv == "[defaults]") {
            current = Section::Defaults;
            continue;
        }
        if (sv == "[[subsystem]]") {
            current = Section::Subsystem;
            cfg.rules.emplace_back();
            continue;
        }
        if (current == Section::None) continue;

        auto eq = sv.find('=');
        if (eq == std::string_view::npos) continue;
        auto key = trim(sv.substr(0, eq));
        auto val = trim(sv.substr(eq + 1));

        if (current == Section::Defaults) {
            if (key == "targets")      cfg.default_targets = parse_string_array(val);
            else if (key == "tests")   cfg.default_tests = parse_string_array(val);
        } else if (current == Section::Subsystem && !cfg.rules.empty()) {
            if (key == "name")         cfg.rules.back().name = unquote(val);
            else if (key == "paths")   cfg.rules.back().paths = parse_string_array(val);
            else if (key == "targets") cfg.rules.back().targets = parse_string_array(val);
            else if (key == "tests")   cfg.rules.back().tests = parse_string_array(val);
        }
    }
    return cfg;
}

}
