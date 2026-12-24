#include "runner/sanitizer.hpp"

#include <algorithm>
#include <cctype>

namespace sanbot::runner {

namespace {

std::string_view first_line(std::string_view sv) noexcept {
    auto nl = sv.find('\n');
    std::string_view line = (nl == std::string_view::npos) ? sv : sv.substr(0, nl);
    if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
    }
    return line;
}

std::string extract_block(std::string_view text, std::size_t start_pos) {
    std::size_t block_start = start_pos;
    auto prev_eq = text.rfind("====", start_pos);
    if (prev_eq != std::string_view::npos && (start_pos - prev_eq) < 120) {
        auto line_start = text.rfind('\n', prev_eq);
        block_start = (line_start == std::string_view::npos) ? 0 : line_start + 1;
    }

    constexpr std::size_t kMaxExcerpt = 16 * 1024;
    std::size_t len = std::min(kMaxExcerpt, text.size() - block_start);
    return std::string(text.substr(block_start, len));
}

bool is_all_digits(std::string_view sv) noexcept {
    if (sv.empty()) return false;
    for (char c : sv) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

bool has_ubsan_location_prefix(std::string_view prefix) noexcept {
    while (!prefix.empty() && std::isspace(static_cast<unsigned char>(prefix.front()))) {
        prefix.remove_prefix(1);
    }
    if (prefix.empty()) return false;

    const auto last_colon = prefix.rfind(':');
    if (last_colon == std::string_view::npos || last_colon == 0) return false;
    if (!is_all_digits(prefix.substr(last_colon + 1))) return false;

    std::string_view file_part = prefix.substr(0, last_colon);
    const auto prev_colon = file_part.rfind(':');
    if (prev_colon != std::string_view::npos && prev_colon > 0 &&
        is_all_digits(file_part.substr(prev_colon + 1))) {
        file_part = file_part.substr(0, prev_colon);
    }

    if (file_part.empty()) return false;
    for (char c : file_part) {
        if (std::isspace(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

}

SanitizerFinding parse_sanitizer_output(std::string_view combined_output) {
    SanitizerFinding res;

    constexpr std::string_view lsan_marker = "ERROR: LeakSanitizer:";
    if (auto pos = combined_output.find(lsan_marker); pos != std::string_view::npos) {
        res.detected = true;
        auto rest = combined_output.substr(pos + lsan_marker.size());
        std::string detail(first_line(rest));

        auto direct_pos = rest.find("Direct leak of ");
        if (direct_pos != std::string_view::npos && direct_pos < 512) {
            detail = std::string(first_line(rest.substr(direct_pos)));
        }
        res.summary = "LSan:" + (detail.empty() ? " detected memory leaks" : " " + detail);
        res.clean_report = extract_block(combined_output, pos);
        return res;
    }

    constexpr std::string_view asan_marker = "ERROR: AddressSanitizer:";
    if (auto pos = combined_output.find(asan_marker); pos != std::string_view::npos) {
        res.detected = true;
        auto rest = combined_output.substr(pos + asan_marker.size());
        std::string detail(first_line(rest));
        res.summary = "ASan:" + (detail.empty() ? " memory error" : detail);
        res.clean_report = extract_block(combined_output, pos);
        return res;
    }

    constexpr std::string_view ubsan_marker = ": runtime error:";
    std::size_t search_pos = 0;
    while (search_pos < combined_output.size()) {
        const auto pos = combined_output.find(ubsan_marker, search_pos);
        if (pos == std::string_view::npos) break;

        const auto line_start = combined_output.rfind('\n', pos);
        const std::size_t start = (line_start == std::string_view::npos) ? 0 : line_start + 1;
        const std::string_view prefix = combined_output.substr(start, pos - start);

        if (has_ubsan_location_prefix(prefix)) {
            res.detected = true;
            auto rest = combined_output.substr(pos + ubsan_marker.size());
            std::string detail(first_line(rest));
            res.summary = "UBSan:" + (detail.empty() ? " undefined behavior" : detail);
            res.clean_report = extract_block(combined_output, start);
            return res;
        }
        search_pos = pos + ubsan_marker.size();
    }

    return res;
}

}
