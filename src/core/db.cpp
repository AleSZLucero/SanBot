#include "core/db.hpp"
#include "core/logger.hpp"

#include <chrono>
#include <sstream>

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
        st.name = col_text(raw, 0);
        st.active_epoch = sqlite3_column_int(raw, 1);
        st.last_commit = col_text(raw, 2);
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

    std::string effective_series_id = msg.series_id;

    if (msg.total_parts > 1 && std::string_view(effective_series_id).starts_with("unthreaded:")) {
        const char* find_sql = R"SQL(
            SELECT series_id FROM series
            WHERE author = ?1 AND version = ?2 AND expected_parts = ?3
              AND status IN ('COLLECTING', 'QUEUED')
              AND series_id NOT LIKE 'unthreaded:%'
            ORDER BY updated_at DESC
            LIMIT 1;
        )SQL";
        sqlite3_stmt* raw = nullptr;
        if (sqlite3_prepare_v2(db_, find_sql, -1, &raw, nullptr) == SQLITE_OK) {
            StmtGuard guard(raw);
            bind_sv(raw, 1, msg.author);
            sqlite3_bind_int(raw, 2, msg.version);
            sqlite3_bind_int(raw, 3, msg.total_parts);
            if (sqlite3_step(raw) == SQLITE_ROW) {
                std::string existing_id = col_text(raw, 0);
                if (!existing_id.empty()) {
                    effective_series_id = std::move(existing_id);
                }
            }
        }
    }

    if (msg.total_parts > 1 && msg.part_index <= 1 &&
        !std::string_view(effective_series_id).starts_with("unthreaded:")) {
        const std::string synth_key = make_unthreaded_key(msg.author, msg.version, msg.total_parts);
        bool has_synth = false;
        {
            const char* chk_sql = "SELECT 1 FROM series WHERE series_id = ?1 AND status IN ('COLLECTING', 'QUEUED');";
            sqlite3_stmt* raw = nullptr;
            if (sqlite3_prepare_v2(db_, chk_sql, -1, &raw, nullptr) == SQLITE_OK) {
                StmtGuard guard(raw);
                bind_sv(raw, 1, synth_key);
                has_synth = (sqlite3_step(raw) == SQLITE_ROW);
            }
        }
        if (has_synth) {
            {
                const char* ins_sql = R"SQL(
                    INSERT OR IGNORE INTO series (
                        series_id, subject, author, date_utc, version,
                        expected_parts, received_parts, status, created_at, updated_at
                    ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, 0, 'COLLECTING', ?7, ?7);
                )SQL";
                sqlite3_stmt* raw = nullptr;
                if (sqlite3_prepare_v2(db_, ins_sql, -1, &raw, nullptr) != SQLITE_OK) {
                    exec_sql("ROLLBACK;");
                    return false;
                }
                StmtGuard guard(raw);
                bind_sv(raw, 1, effective_series_id);
                bind_sv(raw, 2, msg.subject);
                bind_sv(raw, 3, msg.author);
                bind_sv(raw, 4, msg.date_utc);
                sqlite3_bind_int(raw, 5, msg.version);
                sqlite3_bind_int(raw, 6, msg.total_parts);
                sqlite3_bind_int64(raw, 7, now);
                if (sqlite3_step(raw) != SQLITE_DONE) {
                    exec_sql("ROLLBACK;");
                    return false;
                }
            }
            {
                const char* mov_ib = R"SQL(
                    INSERT OR IGNORE INTO series_inboxes (series_id, inbox_name)
                    SELECT ?1, inbox_name FROM series_inboxes WHERE series_id = ?2;
                )SQL";
                sqlite3_stmt* raw = nullptr;
                if (sqlite3_prepare_v2(db_, mov_ib, -1, &raw, nullptr) == SQLITE_OK) {
                    StmtGuard guard(raw);
                    bind_sv(raw, 1, effective_series_id);
                    bind_sv(raw, 2, synth_key);
                    (void)sqlite3_step(raw);
                }
            }
            {
                const char* mov_msg = "UPDATE series_messages SET series_id = ?1 WHERE series_id = ?2;";
                sqlite3_stmt* raw = nullptr;
                if (sqlite3_prepare_v2(db_, mov_msg, -1, &raw, nullptr) == SQLITE_OK) {
                    StmtGuard guard(raw);
                    bind_sv(raw, 1, effective_series_id);
                    bind_sv(raw, 2, synth_key);
                    (void)sqlite3_step(raw);
                }
            }
            {
                const char* del_syn = "DELETE FROM series WHERE series_id = ?1;";
                sqlite3_stmt* raw = nullptr;
                if (sqlite3_prepare_v2(db_, del_syn, -1, &raw, nullptr) == SQLITE_OK) {
                    StmtGuard guard(raw);
                    bind_sv(raw, 1, synth_key);
                    (void)sqlite3_step(raw);
                }
            }
        }
    }

    {
        const char* sql = R"SQL(
            INSERT INTO series (
                series_id, subject, author, date_utc, version,
                expected_parts, received_parts, status, created_at, updated_at
            ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, 0, 'COLLECTING', ?7, ?7)
            ON CONFLICT(series_id) DO UPDATE SET
                subject = CASE WHEN ?8 <= 1 THEN excluded.subject ELSE series.subject END,
                expected_parts = MAX(series.expected_parts, excluded.expected_parts),
                updated_at = excluded.updated_at;
        )SQL";
        sqlite3_stmt* raw = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
            exec_sql("ROLLBACK;");
            return false;
        }
        StmtGuard guard(raw);
        bind_sv(raw, 1, effective_series_id);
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
        bind_sv(raw, 1, effective_series_id);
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
        bind_sv(raw, 2, effective_series_id);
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
        bind_sv(raw, 1, effective_series_id);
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

std::optional<QueuedSeries> Database::pop_next_queued_series() noexcept {
    if (!exec_sql("BEGIN IMMEDIATE;")) return std::nullopt;

    QueuedSeries item;
    {
        const char* sql = R"SQL(
            SELECT series_id, subject, author, date_utc, version
            FROM series
            WHERE status = 'QUEUED'
            ORDER BY updated_at DESC
            LIMIT 1;
        )SQL";
        sqlite3_stmt* raw = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
            exec_sql("ROLLBACK;");
            return std::nullopt;
        }
        StmtGuard guard(raw);
        if (sqlite3_step(raw) != SQLITE_ROW) {
            exec_sql("ROLLBACK;");
            return std::nullopt;
        }
        item.series_id = col_text(raw, 0);
        item.subject = col_text(raw, 1);
        item.author = col_text(raw, 2);
        item.date_utc = col_text(raw, 3);
        item.version = sqlite3_column_int(raw, 4);
    }

    {
        const char* sql = "UPDATE series SET status = 'RUNNING', updated_at = ?1 WHERE series_id = ?2;";
        sqlite3_stmt* raw = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
            exec_sql("ROLLBACK;");
            return std::nullopt;
        }
        StmtGuard guard(raw);
        sqlite3_bind_int64(raw, 1, unix_now());
        bind_sv(raw, 2, item.series_id);
        if (sqlite3_step(raw) != SQLITE_DONE) {
            exec_sql("ROLLBACK;");
            return std::nullopt;
        }
    }

    if (!exec_sql("COMMIT;")) return std::nullopt;
    return item;
}

std::string Database::resolve_fetch_message_id(std::string_view series_id) noexcept {
    const char* sql = R"SQL(
        SELECT message_id
        FROM series_messages
        WHERE series_id = ?1
        ORDER BY CASE WHEN part_index >= 1 THEN 0 ELSE 1 END ASC,
                 part_index ASC
        LIMIT 1;
    )SQL";
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) == SQLITE_OK) {
        StmtGuard guard(raw);
        bind_sv(raw, 1, series_id);
        if (sqlite3_step(raw) == SQLITE_ROW) {
            std::string mid = col_text(raw, 0);
            if (!mid.empty()) {
                return mid;
            }
        }
    }
    return std::string(series_id);
}

int Database::recover_stale_running_series(std::int64_t max_age_sec) noexcept {
    const auto cutoff = unix_now() - max_age_sec;
    const char* sql = R"SQL(
        UPDATE series
        SET status = 'QUEUED', updated_at = ?1
        WHERE status = 'RUNNING' AND updated_at <= ?2;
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

bool Database::finish_series_run(std::string_view series_id,
                                 std::string_view status,
                                 std::string_view error_summary,
                                 std::string_view targets_csv,
                                 std::string_view log_rel_path) noexcept {
    const char* sql = R"SQL(
        UPDATE series
        SET status = ?1,
            error_summary = ?2,
            targets_used = ?3,
            log_rel_path = ?4,
            updated_at = ?5
        WHERE series_id = ?6;
    )SQL";
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
        return false;
    }
    StmtGuard guard(raw);
    bind_sv(raw, 1, status);
    bind_sv(raw, 2, error_summary);
    bind_sv(raw, 3, targets_csv);
    bind_sv(raw, 4, log_rel_path);
    sqlite3_bind_int64(raw, 5, unix_now());
    bind_sv(raw, 6, series_id);
    return sqlite3_step(raw) == SQLITE_DONE;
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
        ORDER BY s.updated_at DESC
        LIMIT ?1;
    )SQL";
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
        return results;
    }
    StmtGuard guard(raw);
    sqlite3_bind_int(raw, 1, limit);

    while (sqlite3_step(raw) == SQLITE_ROW) {
        CompletedSeriesRecord rec;
        rec.series_id = col_text(raw, 0);
        rec.subject = col_text(raw, 1);
        rec.author = col_text(raw, 2);
        rec.date_utc = col_text(raw, 3);
        rec.status = col_text(raw, 4);
        rec.error_summary = col_text(raw, 5);
        rec.targets = split_csv(col_text(raw, 6));
        rec.log_rel_path = col_text(raw, 7);
        rec.inboxes = split_csv(col_text(raw, 8));
        results.push_back(std::move(rec));
    }
    return results;
}

}
