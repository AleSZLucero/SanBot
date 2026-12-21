#pragma once

#include "core/config.hpp"

#include <string>
#include <vector>

namespace sanbot::runner {

struct RunConfig {
    std::string data_dir{".sanbot-data"};
    std::string qemu_url{"https://gitlab.com/qemu-project/qemu"};
    int jobs{2};
    int build_timeout_sec{1200};
    int test_timeout_sec{300};
};

struct SeriesRunOutcome {
    std::string status;
    std::string error_summary;
    std::vector<std::string> targets;
    std::string raw_log_text;
};

[[nodiscard]] SeriesRunOutcome run_mbox_series(
    const std::string& mbox_path,
    const std::string& series_title,
    const std::string& message_id,
    const std::vector<core::SubsystemRule>& rules,
    const RunConfig& cfg) noexcept;

} 
