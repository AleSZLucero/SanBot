#include "runner/sanitizer.hpp"

#include <algorithm>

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

    constexpr std::string_view ubsan_marker = "runtime error:";
    if (auto pos = combined_output.find(ubsan_marker); pos != std::string_view::npos) {
        res.detected = true;
        auto line_start = combined_output.rfind('\n', pos);
        std::size_t start = (line_start == std::string_view::npos) ? 0 : line_start + 1;
        auto rest = combined_output.substr(pos + ubsan_marker.size());
        std::string detail(first_line(rest));
        res.summary = "UBSan:" + (detail.empty() ? " undefined behavior" : detail);
        res.clean_report = extract_block(combined_output, start);
        return res;
    }

    return res;
}

}
