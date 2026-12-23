#pragma once

#include "core/config.hpp"
#include "core/db.hpp"
#include "runner/executor.hpp"

#include <atomic>
#include <string>

namespace sanbot::core {

void process_queued_series(Database& db,
                           const SubsystemsConfig& subsys_cfg,
                           const runner::RunConfig& rcfg,
                           const std::string& docs_dir,
                           int max_series,
                           const std::atomic<bool>& stop_requested) noexcept;

} 
