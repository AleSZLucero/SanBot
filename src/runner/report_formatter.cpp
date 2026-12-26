#include "runner/report_formatter.hpp"

#include <algorithm>
#include <initializer_list>
#include <string_view>

#ifndef SANBOT_VERSION
#define SANBOT_VERSION "0.0.0-dev"
#endif

namespace sanbot::runner {

namespace {

std::string join_strings(const std::vector<std::string>& items, std::string_view sep) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out.append(sep);
        out.append(items[i]);
    }
    return out;
}

std::string tail_lines(std::string_view text, std::size_t max_lines) {
    std::size_t pos = text.size();
    std::size_t count = 0;
    while (pos > 0 && count < max_lines) {
        pos = text.rfind('\n', pos - 1);
        if (pos == std::string_view::npos) {
            pos = 0;
            break;
        }
        ++count;
    }
    if (pos > 0 && text[pos] == '\n') ++pos;
    return std::string(text.substr(pos));
}

std::string slice_around(std::string_view text, std::size_t hit_pos,
                         std::size_t lines_before, std::size_t lines_after) {
    std::size_t start = hit_pos;
    for (std::size_t i = 0; i <= lines_before && start > 0; ++i) {
        const auto prev = text.rfind('\n', start - 1);
        if (prev == std::string_view::npos) {
            start = 0;
            break;
        }
        start = prev;
    }
    if (start > 0 && text[start] == '\n') ++start;

    std::size_t end = hit_pos;
    for (std::size_t i = 0; i <= lines_after && end < text.size(); ++i) {
        const auto next = text.find('\n', end + 1);
        if (next == std::string_view::npos) {
            end = text.size();
            break;
        }
        end = next;
    }

    return std::string(text.substr(start, end - start));
}

std::string extract_failure_excerpt(std::string_view text,
                                    std::initializer_list<std::string_view> markers,
                                    std::size_t tail_max_lines) {
    const std::string tail = tail_lines(text, tail_max_lines);
    const std::size_t tail_start = text.size() - tail.size();

    std::size_t earliest = std::string_view::npos;
    for (std::string_view marker : markers) {
        const auto pos = text.find(marker);
        if (pos != std::string_view::npos && (earliest == std::string_view::npos || pos < earliest)) {
            earliest = pos;
        }
    }

    if (earliest == std::string_view::npos || earliest >= tail_start) {
        return tail;
    }

    const std::string head_err = slice_around(text, earliest, 12, 80);
    return head_err + "\n\n... [truncated intermediate parallel output] ...\n\n" + tail;
}

} 

SeriesRunOutcome format_apply_error(
    const std::string& series_title,
    const std::vector<std::string>& targets,
    const WorkspacePrepResult& ws_res) {
    SeriesRunOutcome out;
    out.targets = targets;
    out.status = "APPLY_FAILED";
    out.error_summary = ws_res.error_summary;
    out.raw_log_text = "Series: " + series_title + "\nStatus: APPLY_FAILED\n\n" + ws_res.raw_detail;
    return out;
}

SeriesRunOutcome format_apply_error(
    const std::string& series_title,
    const std::vector<std::string>& targets,
    const PatchApplyResult& apply_res) {
    SeriesRunOutcome out;
    out.targets = targets;
    out.status = "APPLY_FAILED";
    out.error_summary = apply_res.error_summary;
    out.raw_log_text = "Series: " + series_title + "\nBase: " + apply_res.base_hash +
                       "\nStatus: APPLY_FAILED\n\n" + apply_res.raw_detail;
    return out;
}

SeriesRunOutcome format_build_error(
    const std::string& series_title,
    const std::string& host_arch,
    const std::string& base_hash,
    const std::vector<std::string>& targets,
    const BuildOutcome& build_res) {
    SeriesRunOutcome out;
    out.targets = targets;
    out.status = build_res.timed_out ? "TIMEOUT" : "BUILD_FAILED";
    out.error_summary = build_res.error_summary;
    out.raw_log_text = "Series: " + series_title + "\nHost: " + host_arch +
                       "\nBase: " + base_hash +
                       "\nConfig: " + build_res.configure_cmd +
                       "\nStatus: " + out.status + "\n\n" +
                       extract_failure_excerpt(
                           build_res.raw_detail,
                           {"FAILED: ", ": error: ", "ld.lld: error:"},
                           180);
    return out;
}

SeriesRunOutcome format_test_report(
    const std::string& series_title,
    const std::string& message_id,
    const std::string& host_arch,
    const std::string& base_hash,
    const std::string& configure_cmd,
    const std::vector<std::string>& targets,
    const TestRunResult& test_res,
    const SanitizerFinding& finding) {
    SeriesRunOutcome out;
    out.targets = targets;

    const std::string header =
        std::string("SanBot v") + SANBOT_VERSION + " — Dynamic Sanitizer Report\n"
        "Host:    " + host_arch + "\n" +
        "Series:  " + series_title + "\n" +
        "Msg-ID:  <" + message_id + ">\n" +
        "Base:    qemu.git master (" + base_hash + ")\n" +
        "Config:  " + configure_cmd + "\n" +
        "Tests:   " + join_strings(test_res.executed_labels, " ") + "\n" +
        "=================================================================\n\n";

    if (finding.detected) {
        out.status = "SANITIZER_ERROR";
        out.error_summary = finding.summary;
        out.raw_log_text = header + finding.clean_report;
        return out;
    }

    if (test_res.timed_out) {
        out.status = "TIMEOUT";
        out.error_summary = "Test suite timed out";
        out.raw_log_text = header + extract_failure_excerpt(
            test_res.combined_log,
            {"TIMEOUT        ", "time out (After"},
            120);
        return out;
    }

    if (test_res.exit_code != 0) {
        out.status = "TEST_FAILED";
        out.error_summary = "Test assertion/exit failure (no sanitizer trigger)";
        out.raw_log_text = header + extract_failure_excerpt(
            test_res.combined_log,
            {"FAIL          ", "ERROR           ", "――――――――――"},
            120);
        return out;
    }

    out.status = "PASS";
    out.raw_log_text = header + "All targeted tests passed cleanly under ASan/LSan/UBSan.\n\n" +
                       tail_lines(test_res.combined_log, 40);
    return out;
}

}
