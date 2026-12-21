#pragma once

#include <string_view>

namespace sanbot::log {

enum class Level {
    Info,
    Warn,
    Error
};

void write(Level level, std::string_view msg) noexcept;

inline void info(std::string_view msg) noexcept  { write(Level::Info, msg); }
inline void warn(std::string_view msg) noexcept  { write(Level::Warn, msg); }
inline void error(std::string_view msg) noexcept { write(Level::Error, msg); }

} // namespace sanbot::log
