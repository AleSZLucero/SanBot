#pragma once

#include "core/config.hpp"

#include <string>
#include <vector>

namespace sanbot::runner {

struct RunConfig {
    std::string config_dir{"config"};
    std::string data_dir{".sanbot-data"};
    std::string qemu_url{"https://gitlab.com"};
    std::string host_arch;
    int jobs{2};
    int build_timeout_sec{1200};
    int test_timeout_sec{900};
    bool include_slow{false};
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
    const core::SubsystemsConfig& subsys_cfg,
    const RunConfig& cfg) noexcept;

} // namespace sanbot::runner
