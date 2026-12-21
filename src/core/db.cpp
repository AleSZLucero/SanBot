#include "core/db.hpp"
#include "core/logger.hpp"

#include <chrono>

namespace sanbot::core {

namespace {

class StmtGuard {
public:
    explicit StmtGuard(sqlite3_stmt* stmt) noexcept : stmt_(stmt) {}
    ~StmtGuard() noexcept {
        if (stmt_ != nullptr) {
            sqlite3_finalize(stmt_);
        }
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

void bind_sv(sqlite3_stmt* stmt, int idx, std::string_view sv) noexcept {
    sqlite3_bind_text(stmt, idx, sv.data(), static_cast<int>(sv.size()), SQLITE_TRANSIENT);
}

} 

Database::~Database() noexcept {
    close();
}

void Database::close() noexcept {
    if (db_ != nullptr) {
        sqlite3_close_v2(db_);
        db_ = nullptr;
    }
}

bool Database::exec_sql(const char* sql) noexcept {
    char* err = nullptr;
    int rc = sqlite3_exec(db_, sql, nullptr, nullptr, &err);
    if (rc != SQLITE_OK) {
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
    const char* ddl = R"SQL(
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
    )SQL";
    return exec_sql(ddl);
}

std::optional<InboxState> Database::get_inbox_state(std::string_view name) noexcept {
    const char* sql = "SELECT name, active_epoch, last_commit FROM inboxes WHERE name = ?1;";
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
        return std::nullopt;
    }
    StmtGuard guard(raw);
    bind_sv(raw, 1, name);

    if (sqlite3_step(raw) == SQLITE_ROW) {
        InboxState st;
        const auto* n = reinterpret_cast<const char*>(sqlite3_column_text(raw, 0));
        const auto* c = reinterpret_cast<const char*>(sqlite3_column_text(raw, 2));
        st.name = n ? n : "";
        st.active_epoch = sqlite3_column_int(raw, 1);
        st.last_commit = c ? c : "";
        return st;
    }
    return std::nullopt;
}

bool Database::save_inbox_state(std::string_view name,
                                std::string_view url,
                                int active_epoch,
                                std::string_view last_commit) noexcept {
    const char* sql = R"SQL(
        INSERT INTO inboxes (name, url, active_epoch, last_commit, updated_at)
        VALUES (?1, ?2, ?3, ?4, ?5)
        ON CONFLICT(name) DO UPDATE SET
            url = excluded.url,
            active_epoch = excluded.active_epoch,
            last_commit = excluded.last_commit,
            updated_at = excluded.updated_at;
    )SQL";
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
        return false;
    }
    StmtGuard guard(raw);
    bind_sv(raw, 1, name);
    bind_sv(raw, 2, url);
    sqlite3_bind_int(raw, 3, active_epoch);
    bind_sv(raw, 4, last_commit);
    sqlite3_bind_int64(raw, 5, unix_now());
    return sqlite3_step(raw) == SQLITE_DONE;
}

bool Database::ingest_patch_message(const SeriesUpsert& msg) noexcept {
    if (!exec_sql("BEGIN IMMEDIATE;")) return false;

    const auto now = unix_now();

    {
        const char* sql = R"SQL(
            INSERT INTO series (
                series_id, subject, author, date_utc, version,
                expected_parts, received_parts, status, created_at, updated_at
            ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, 0, 'COLLECTING', ?7, ?7)
            ON CONFLICT(series_id) DO UPDATE SET
                subject = CASE WHEN ?8 = 0 THEN excluded.subject ELSE series.subject END,
                expected_parts = MAX(series.expected_parts, excluded.expected_parts),
                updated_at = excluded.updated_at;
        )SQL";
        sqlite3_stmt* raw = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
            exec_sql("ROLLBACK;");
            return false;
        }
        StmtGuard guard(raw);
        bind_sv(raw, 1, msg.series_id);
        bind_sv(raw, 2, msg.subject);
        bind_sv(raw, 3, msg.author);
        bind_sv(raw, 4, msg.date_utc);
        sqlite3_bind_int(raw, 5, msg.version);
        sqlite3_bind_int(raw, 6, msg.total_parts);
        sqlite3_bind_int64(raw, 7, now);
        sqlite3_bind_int(raw, 8, msg.part_index);
        if (sqlite3_step(raw) != SQLITE_DONE) {
            exec_sql("ROLLBACK;");
            return false;
        }
    }

    {
        const char* sql = R"SQL(
            INSERT OR IGNORE INTO series_inboxes (series_id, inbox_name)
            VALUES (?1, ?2);
        )SQL";
        sqlite3_stmt* raw = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
            exec_sql("ROLLBACK;");
            return false;
        }
        StmtGuard guard(raw);
        bind_sv(raw, 1, msg.series_id);
        bind_sv(raw, 2, msg.inbox_name);
        if (sqlite3_step(raw) != SQLITE_DONE) {
            exec_sql("ROLLBACK;");
            return false;
        }
    }

    {
        const char* sql = R"SQL(
            INSERT OR IGNORE INTO series_messages (message_id, series_id, part_index, raw_subject)
            VALUES (?1, ?2, ?3, ?4);
        )SQL";
        sqlite3_stmt* raw = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
            exec_sql("ROLLBACK;");
            return false;
        }
        StmtGuard guard(raw);
        bind_sv(raw, 1, msg.message_id);
        bind_sv(raw, 2, msg.series_id);
        sqlite3_bind_int(raw, 3, msg.part_index);
        bind_sv(raw, 4, msg.raw_subject);
        if (sqlite3_step(raw) != SQLITE_DONE) {
            exec_sql("ROLLBACK;");
            return false;
        }
    }

    {
        const char* sql = R"SQL(
            UPDATE series
            SET received_parts = (
                SELECT COUNT(*) FROM series_messages
                WHERE series_id = ?1 AND part_index >= 1
            )
            WHERE series_id = ?1;
        )SQL";
        sqlite3_stmt* raw = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
            exec_sql("ROLLBACK;");
            return false;
        }
        StmtGuard guard(raw);
        bind_sv(raw, 1, msg.series_id);
        if (sqlite3_step(raw) != SQLITE_DONE) {
            exec_sql("ROLLBACK;");
            return false;
        }
    }

    return exec_sql("COMMIT;");
}

int Database::promote_ready_series(std::int64_t debounce_sec) noexcept {
    const auto cutoff = unix_now() - debounce_sec;
    const char* sql = R"SQL(
        UPDATE series
        SET status = 'QUEUED', updated_at = ?1
        WHERE status = 'COLLECTING'
          AND (received_parts >= expected_parts OR updated_at <= ?2);
    )SQL";
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
        return -1;
    }
    StmtGuard guard(raw);
    sqlite3_bind_int64(raw, 1, unix_now());
    sqlite3_bind_int64(raw, 2, cutoff);
    if (sqlite3_step(raw) != SQLITE_DONE) {
        return -1;
    }
    return sqlite3_changes(db_);
}

int Database::count_series_by_status(std::string_view status) noexcept {
    const char* sql = "SELECT COUNT(*) FROM series WHERE status = ?1;";
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
        return -1;
    }
    StmtGuard guard(raw);
    bind_sv(raw, 1, status);
    if (sqlite3_step(raw) == SQLITE_ROW) {
        return sqlite3_column_int(raw, 0);
    }
    return 0;
}

} 
