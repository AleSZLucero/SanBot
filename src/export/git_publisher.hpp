#pragma once

#include <string>

namespace sanbot::export_web {

[[nodiscard]] bool git_push_docs(const std::string& docs_dir) noexcept;

} 
