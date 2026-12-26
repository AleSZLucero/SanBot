#pragma once

#include <cstdint>
#include <optional>
#include <sqlite3.h>
#include <string>
#include <string_view>
#include <vector>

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

struct QueuedSeries {
    std::string series_id;
    std::string subject;
    std::string author;
    std::string date_utc;
    int version{1};
    bool has_patch_parts{true};
};

struct CompletedSeriesRecord {
    std::string series_id;
    std::string subject;
    std::string author;
    std::string date_utc;
    std::string status;
    std::string error_summary;
    std::vector<std::string> targets;
    std::vector<std::string> inboxes;
    std::string log_rel_path;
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

    [[nodiscard]] std::optional<QueuedSeries> pop_next_queued_series() noexcept;
    [[nodiscard]] std::string resolve_fetch_message_id(std::string_view series_id) noexcept;
    [[nodiscard]] int recover_stale_running_series(std::int64_t max_age_sec = 3600) noexcept;

    [[nodiscard]] bool finish_series_run(std::string_view series_id,
                                         std::string_view status,
                                         std::string_view error_summary,
                                         std::string_view targets_csv,
                                         std::string_view log_rel_path) noexcept;

    [[nodiscard]] std::vector<CompletedSeriesRecord> fetch_recent_series(int limit) noexcept;

private:
    sqlite3* db_{nullptr};

    bool exec_sql(const char* sql) noexcept;
    [[nodiscard]] bool init_schema() noexcept;
};

}
