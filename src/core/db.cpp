#include "core/db.hpp"
#include "core/logger.hpp"

#include <chrono>
#include <sstream>
#include <utility>

namespace sanbot::core {

namespace {

class StmtGuard {
public:
    explicit StmtGuard(sqlite3_stmt* stmt) noexcept : stmt_(stmt) {}
    ~StmtGuard() noexcept {
        if (stmt_ != nullptr) sqlite3_finalize(stmt_);
    }
    StmtGuard(const StmtGuard&) = delete;
    StmtGuard& operator=(const StmtGuard&) = delete;
    [[nodiscard]] sqlite3_stmt* get() const noexcept { return stmt_; }

private:
    sqlite3_stmt* stmt_{nullptr};
};

std::int64_t unix_now() noexcept {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

void bind_arg(sqlite3_stmt* stmt, int idx, std::string_view sv) noexcept {
    sqlite3_bind_text(stmt, idx, sv.data(), static_cast<int>(sv.size()), SQLITE_TRANSIENT);
}

void bind_arg(sqlite3_stmt* stmt, int idx, const std::string& s) noexcept {
    bind_arg(stmt, idx, std::string_view(s));
}

void bind_arg(sqlite3_stmt* stmt, int idx, int val) noexcept {
    sqlite3_bind_int(stmt, idx, val);
}

void bind_arg(sqlite3_stmt* stmt, int idx, std::int64_t val) noexcept {
    sqlite3_bind_int64(stmt, idx, val);
}

template <typename... Args>
sqlite3_stmt* prepare_bound(sqlite3* db, const char* sql, const Args&... args) noexcept {
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &raw, nullptr) != SQLITE_OK) {
        return nullptr;
    }
    int idx = 1;
    (bind_arg(raw, idx++, args), ...);
    return raw;
}

template <typename... Args>
bool exec_bound(sqlite3* db, const char* sql, const Args&... args) noexcept {
    StmtGuard guard(prepare_bound(db, sql, args...));
    return guard.get() != nullptr && sqlite3_step(guard.get()) == SQLITE_DONE;
}

std::string col_text(sqlite3_stmt* stmt, int col) {
    const auto* ptr = reinterpret_cast<const char*>(sqlite3_column_text(stmt, col));
    return ptr ? std::string(ptr) : std::string();
}

std::vector<std::string> split_csv(const std::string& csv) {
    std::vector<std::string> out;
    if (csv.empty()) return out;
    std::istringstream iss(csv);
    std::string item;
    while (std::getline(iss, item, ',')) {
        if (!item.empty()) out.push_back(item);
    }
    return out;
}

std::string make_unthreaded_key(std::string_view author, int version, int total_parts) {
    std::string_view email = author;
    const auto lt = author.find('<');
    const auto gt = (lt != std::string_view::npos) ? author.find('>', lt + 1) : std::string_view::npos;
    if (lt != std::string_view::npos && gt != std::string_view::npos && gt > lt + 1) {
        email = author.substr(lt + 1, gt - lt - 1);
    }
    return "unthreaded:" + std::string(email) +
           ":v" + std::to_string(version) +
           ":n" + std::to_string(total_parts);
}

std::string resolve_effective_id(sqlite3* db, const SeriesUpsert& msg, std::int64_t now) {
    if (msg.total_parts <= 1 || !std::string_view(msg.series_id).starts_with("unthreaded:")) {
        return msg.series_id;
    }
    const char* sql = R"SQL(
        SELECT series_id FROM series
        WHERE author = ?1 AND version = ?2 AND expected_parts = ?3
          AND series_id NOT LIKE 'unthreaded:%'
          AND (status IN ('COLLECTING', 'QUEUED', 'RUNNING') OR updated_at >= ?4)
        ORDER BY updated_at DESC LIMIT 1;
    )SQL";
    StmtGuard guard(prepare_bound(db, sql, msg.author, msg.version, msg.total_parts, now - 86400));
    if (guard.get() && sqlite3_step(guard.get()) == SQLITE_ROW) {
        std::string existing = col_text(guard.get(), 0);
        if (!existing.empty()) return existing;
    }
    return msg.series_id;
}

bool merge_synthetic_series(sqlite3* db, const SeriesUpsert& msg,
                            std::string_view real_id, std::int64_t now) noexcept {
    if (msg.total_parts <= 1 || msg.part_index > 1 ||
        real_id.starts_with("unthreaded:")) {
        return true;
    }
    const std::string synth_key = make_unthreaded_key(msg.author, msg.version, msg.total_parts);
    StmtGuard chk(prepare_bound(db,
        "SELECT 1 FROM series WHERE series_id = ?1 AND status IN ('COLLECTING', 'QUEUED');",
        synth_key));
    if (!chk.get() || sqlite3_step(chk.get()) != SQLITE_ROW) {
        return true;
    }

    const char* ins_sql = R"SQL(
        INSERT OR IGNORE INTO series (
            series_id, subject, author, date_utc, version,
            expected_parts, received_parts, status, created_at, updated_at
        ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, 0, 'COLLECTING', ?7, ?7);
    )SQL";
    if (!exec_bound(db, ins_sql, real_id, msg.subject, msg.author, msg.date_utc,
                    msg.version, msg.total_parts, now)) {
        return false;
    }

    (void)exec_bound(db,
        "INSERT OR IGNORE INTO series_inboxes (series_id, inbox_name) "
        "SELECT ?1, inbox_name FROM series_inboxes WHERE series_id = ?2;",
        real_id, synth_key);
    (void)exec_bound(db,
        "UPDATE series_messages SET series_id = ?1 WHERE series_id = ?2;",
        real_id, synth_key);
    (void)exec_bound(db,
        "DELETE FROM series WHERE series_id = ?1;",
        synth_key);
    return true;
}

} 

Database::~Database() noexcept { close(); }

void Database::close() noexcept {
    if (db_ != nullptr) {
        sqlite3_close_v2(db_);
        db_ = nullptr;
    }
}

bool Database::exec_sql(const char* sql) noexcept {
    char* err = nullptr;
    if (sqlite3_exec(db_, sql, nullptr, nullptr, &err) != SQLITE_OK) {
        if (err != nullptr) {
            log::error(err);
            sqlite3_free(err);
        }
        return false;
    }
    return true;
}

bool Database::open(const std::string& db_path) noexcept {
    close();
    if (sqlite3_open(db_path.c_str(), &db_) != SQLITE_OK) {
        log::error("Failed to open SQLite database");
        close();
        return false;
    }
    if (!exec_sql("PRAGMA journal_mode = WAL;") ||
        !exec_sql("PRAGMA synchronous = NORMAL;") ||
        !exec_sql("PRAGMA foreign_keys = ON;") ||
        !exec_sql("PRAGMA busy_timeout = 5000;")) {
        close();
        return false;
    }
    return init_schema();
}

bool Database::init_schema() noexcept {
    return exec_sql(R"SQL(
        CREATE TABLE IF NOT EXISTS inboxes (
            name TEXT PRIMARY KEY,
            url TEXT NOT NULL,
            active_epoch INTEGER NOT NULL DEFAULT 0,
            last_commit TEXT NOT NULL DEFAULT '',
            updated_at INTEGER NOT NULL
        );
        CREATE TABLE IF NOT EXISTS series (
            series_id TEXT PRIMARY KEY,
            subject TEXT NOT NULL,
            author TEXT NOT NULL,
            date_utc TEXT NOT NULL,
            version INTEGER NOT NULL DEFAULT 1,
            expected_parts INTEGER NOT NULL DEFAULT 1,
            received_parts INTEGER NOT NULL DEFAULT 0,
            status TEXT NOT NULL,
            error_summary TEXT,
            targets_used TEXT,
            log_rel_path TEXT,
            created_at INTEGER NOT NULL,
            updated_at INTEGER NOT NULL
        );
        CREATE TABLE IF NOT EXISTS series_inboxes (
            series_id TEXT NOT NULL REFERENCES series(series_id) ON DELETE CASCADE,
            inbox_name TEXT NOT NULL,
            PRIMARY KEY (series_id, inbox_name)
        );
        CREATE TABLE IF NOT EXISTS series_messages (
            message_id TEXT PRIMARY KEY,
            series_id TEXT NOT NULL REFERENCES series(series_id) ON DELETE CASCADE,
            part_index INTEGER NOT NULL,
            raw_subject TEXT NOT NULL
        );
        CREATE INDEX IF NOT EXISTS idx_series_status ON series(status, updated_at);
    )SQL");
}

std::optional<InboxState> Database::get_inbox_state(std::string_view name) noexcept {
    StmtGuard guard(prepare_bound(db_,
        "SELECT name, active_epoch, last_commit FROM inboxes WHERE name = ?1;", name));
    if (guard.get() && sqlite3_step(guard.get()) == SQLITE_ROW) {
        return InboxState{col_text(guard.get(), 0), sqlite3_column_int(guard.get(), 1), col_text(guard.get(), 2)};
    }
    return std::nullopt;
}

bool Database::save_inbox_state(std::string_view name, std::string_view url,
                                int active_epoch, std::string_view last_commit) noexcept {
    const char* sql = R"SQL(
        INSERT INTO inboxes (name, url, active_epoch, last_commit, updated_at)
        VALUES (?1, ?2, ?3, ?4, ?5)
        ON CONFLICT(name) DO UPDATE SET
            url = excluded.url, active_epoch = excluded.active_epoch,
            last_commit = excluded.last_commit, updated_at = excluded.updated_at;
    )SQL";
    return exec_bound(db_, sql, name, url, active_epoch, last_commit, unix_now());
}

bool Database::ingest_patch_message(const SeriesUpsert& msg) noexcept {
    if (!exec_sql("BEGIN IMMEDIATE;")) return false;
    const auto now = unix_now();
    const std::string effective_id = resolve_effective_id(db_, msg, now);

    if (!merge_synthetic_series(db_, msg, effective_id, now)) {
        exec_sql("ROLLBACK;");
        return false;
    }

    const char* upsert_sql = R"SQL(
        INSERT INTO series (
            series_id, subject, author, date_utc, version,
            expected_parts, received_parts, status, created_at, updated_at
        ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, 0, 'COLLECTING', ?7, ?7)
        ON CONFLICT(series_id) DO UPDATE SET
            subject = CASE WHEN ?8 <= 1 THEN excluded.subject ELSE series.subject END,
            expected_parts = MAX(series.expected_parts, excluded.expected_parts),
            updated_at = excluded.updated_at;
    )SQL";

    const bool ok =
        exec_bound(db_, upsert_sql, effective_id, msg.subject, msg.author, msg.date_utc,
                   msg.version, msg.total_parts, now, msg.part_index) &&
        exec_bound(db_, "INSERT OR IGNORE INTO series_inboxes (series_id, inbox_name) VALUES (?1, ?2);",
                   effective_id, msg.inbox_name) &&
        exec_bound(db_, "INSERT OR IGNORE INTO series_messages (message_id, series_id, part_index, raw_subject) VALUES (?1, ?2, ?3, ?4);",
                   msg.message_id, effective_id, msg.part_index, msg.raw_subject) &&
        exec_bound(db_, "UPDATE series SET received_parts = (SELECT COUNT(*) FROM series_messages WHERE series_id = ?1 AND part_index >= 1) WHERE series_id = ?1;",
                   effective_id);

    if (!ok) {
        exec_sql("ROLLBACK;");
        return false;
    }
    return exec_sql("COMMIT;");
}

int Database::promote_ready_series(std::int64_t debounce_sec) noexcept {
    const auto now = unix_now();
    const char* sql = R"SQL(
        UPDATE series SET status = 'QUEUED', updated_at = ?1
        WHERE status = 'COLLECTING' AND (received_parts >= expected_parts OR updated_at <= ?2);
    )SQL";
    return exec_bound(db_, sql, now, now - debounce_sec) ? sqlite3_changes(db_) : -1;
}

int Database::count_series_by_status(std::string_view status) noexcept {
    StmtGuard guard(prepare_bound(db_, "SELECT COUNT(*) FROM series WHERE status = ?1;", status));
    return (guard.get() && sqlite3_step(guard.get()) == SQLITE_ROW) ? sqlite3_column_int(guard.get(), 0) : -1;
}

std::optional<QueuedSeries> Database::pop_next_queued_series() noexcept {
    if (!exec_sql("BEGIN IMMEDIATE;")) return std::nullopt;

    QueuedSeries item;
    {
        StmtGuard guard(prepare_bound(db_,
            "SELECT series_id, subject, author, date_utc, version, received_parts FROM series "
            "WHERE status = 'QUEUED' ORDER BY updated_at DESC LIMIT 1;"));
        if (!guard.get() || sqlite3_step(guard.get()) != SQLITE_ROW) {
            exec_sql("ROLLBACK;");
            return std::nullopt;
        }
        item.series_id = col_text(guard.get(), 0);
        item.subject = col_text(guard.get(), 1);
        item.author = col_text(guard.get(), 2);
        item.date_utc = col_text(guard.get(), 3);
        item.version = sqlite3_column_int(guard.get(), 4);
        item.has_patch_parts = (sqlite3_column_int(guard.get(), 5) > 0);
    }

    if (!exec_bound(db_, "UPDATE series SET status = 'RUNNING', updated_at = ?1 WHERE series_id = ?2;",
                    unix_now(), item.series_id) ||
        !exec_sql("COMMIT;")) {
        exec_sql("ROLLBACK;");
        return std::nullopt;
    }
    return item;
}

std::string Database::resolve_fetch_message_id(std::string_view series_id) noexcept {
    const char* sql = R"SQL(
        SELECT message_id FROM series_messages WHERE series_id = ?1
        ORDER BY CASE WHEN part_index >= 1 THEN 0 ELSE 1 END ASC, part_index ASC LIMIT 1;
    )SQL";
    StmtGuard guard(prepare_bound(db_, sql, series_id));
    if (guard.get() && sqlite3_step(guard.get()) == SQLITE_ROW) {
        std::string mid = col_text(guard.get(), 0);
        if (!mid.empty()) return mid;
    }
    return std::string(series_id);
}

int Database::recover_stale_running_series(std::int64_t max_age_sec) noexcept {
    const auto now = unix_now();
    const char* sql = "UPDATE series SET status = 'QUEUED', updated_at = ?1 WHERE status = 'RUNNING' AND updated_at <= ?2;";
    return exec_bound(db_, sql, now, now - max_age_sec) ? sqlite3_changes(db_) : -1;
}

bool Database::finish_series_run(std::string_view series_id, std::string_view status,
                                 std::string_view error_summary, std::string_view targets_csv,
                                 std::string_view log_rel_path) noexcept {
    const char* sql = R"SQL(
        UPDATE series SET status = ?1, error_summary = ?2, targets_used = ?3,
                          log_rel_path = ?4, updated_at = ?5
        WHERE series_id = ?6;
    )SQL";
    return exec_bound(db_, sql, status, error_summary, targets_csv, log_rel_path, unix_now(), series_id);
}

std::vector<CompletedSeriesRecord> Database::fetch_recent_series(int limit) noexcept {
    std::vector<CompletedSeriesRecord> results;
    const char* sql = R"SQL(
        SELECT s.series_id, s.subject, s.author, s.date_utc, s.status,
               COALESCE(s.error_summary, ''), COALESCE(s.targets_used, ''),
               COALESCE(s.log_rel_path, ''),
               COALESCE((SELECT GROUP_CONCAT(inbox_name, ',')
                         FROM series_inboxes si WHERE si.series_id = s.series_id), '')
        FROM series s
        WHERE s.status NOT IN ('COLLECTING', 'QUEUED', 'RUNNING', 'SUPERSEDED')
        ORDER BY s.updated_at DESC LIMIT ?1;
    )SQL";
    StmtGuard guard(prepare_bound(db_, sql, limit));
    if (!guard.get()) return results;

    while (sqlite3_step(guard.get()) == SQLITE_ROW) {
        CompletedSeriesRecord rec;
        rec.series_id = col_text(guard.get(), 0);
        rec.subject = col_text(guard.get(), 1);
        rec.author = col_text(guard.get(), 2);
        rec.date_utc = col_text(guard.get(), 3);
        rec.status = col_text(guard.get(), 4);
        rec.error_summary = col_text(guard.get(), 5);
        rec.targets = split_csv(col_text(guard.get(), 6));
        rec.log_rel_path = col_text(guard.get(), 7);
        rec.inboxes = split_csv(col_text(guard.get(), 8));
        results.push_back(std::move(rec));
    }
    return results;
}

}
