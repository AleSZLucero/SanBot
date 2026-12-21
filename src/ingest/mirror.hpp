#pragma once

#include "core/config.hpp"
#include "core/db.hpp"

#include <string>
#include <vector>

namespace sanbot::ingest {

bool sync_all_inboxes(const std::string& data_dir,
                      const std::vector<core::InboxConfig>& inboxes,
                      core::Database& db) noexcept;

}
