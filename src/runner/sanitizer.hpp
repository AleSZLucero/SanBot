#pragma once

#include <string>
#include <string_view>

namespace sanbot::runner {

struct SanitizerFinding {
    bool detected{false};
    std::string summary;
    std::string clean_report;
};

[[nodiscard]] SanitizerFinding parse_sanitizer_output(std::string_view combined_output);

} 
