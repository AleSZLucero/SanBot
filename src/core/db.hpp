#pragma once

#include <cstdint>
#include <optional>
#include <sqlite3.h>
#include <string>
#include <string_view>

namespace sanbot::core {

struct InboxState {
    std::string name;
    int active_epoch{0};
    std::string last_commit;
};

struct SeriesUpsert {
    std::string series_id;
    std::string subject;
    std::string author;
    std::string date_utc;
    std::string inbox_name;
    int version{1};
    int part_index{1};
    int total_parts{1};
    std::string message_id;
    std::string raw_subject;
};

class Database {
public:
    Database() noexcept = default;
    ~Database() noexcept;

    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    [[nodiscard]] bool open(const std::string& db_path) noexcept;
    void close() noexcept;

    [[nodiscard]] std::optional<InboxState> get_inbox_state(std::string_view name) noexcept;
    [[nodiscard]] bool save_inbox_state(std::string_view name,
                                        std::string_view url,
                                        int active_epoch,
                                        std::string_view last_commit) noexcept;

    [[nodiscard]] bool ingest_patch_message(const SeriesUpsert& msg) noexcept;
    [[nodiscard]] int promote_ready_series(std::int64_t debounce_sec) noexcept;
    [[nodiscard]] int count_series_by_status(std::string_view status) noexcept;

private:
    sqlite3* db_{nullptr};

    [[nodiscard]] bool exec_sql(const char* sql) noexcept;
    [[nodiscard]] bool init_schema() noexcept;
};

} 
