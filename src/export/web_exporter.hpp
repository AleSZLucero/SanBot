#pragma once

#include "core/config.hpp"
#include "core/db.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace sanbot::export_web {

[[nodiscard]] std::string make_safe_log_filename(std::string_view series_id);

[[nodiscard]] bool write_raw_log_file(const std::string& docs_dir,
                                      const std::string& rel_log_path,
                                      std::string_view log_text) noexcept;

[[nodiscard]] bool export_static_site(const std::string& docs_dir,
                                      std::string_view daemon_version,
                                      const std::vector<core::InboxConfig>& inboxes,
                                      core::Database& db) noexcept;

[[nodiscard]] bool git_push_docs(const std::string& docs_dir) noexcept;

} 
