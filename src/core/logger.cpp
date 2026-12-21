#include "core/logger.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>

namespace sanbot::log {

void write(Level level, std::string_view msg) noexcept {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm utc_tm{};
    gmtime_r(&t, &utc_tm);

    char time_buf[32]{};
    std::strftime(time_buf, sizeof(time_buf), "%Y-%m-%dT%H:%M:%SZ", &utc_tm);

    const char* tag = "INFO";
    if (level == Level::Warn)  tag = "WARN";
    if (level == Level::Error) tag = "ERR ";

    std::fprintf(stderr, "[%s] [%s] %.*s\n",
                 time_buf, tag, static_cast<int>(msg.size()), msg.data());
}

} // namespace sanbot::log
