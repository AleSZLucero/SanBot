#include "ingest/mirror.hpp"
#include "core/logger.hpp"
#include "core/process.hpp"
#include "ingest/mail_parser.hpp"

#include <cstdio>
#include <filesystem>
#include <sstream>

namespace sanbot::ingest {

namespace fs = std::filesystem;

namespace {

std::string trim_nl(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
        s.pop_back();
    }
    return s;
}

int discover_latest_epoch(const std::string& base_url, int start_epoch) noexcept {
    int current = start_epoch;
    std::string clean_base = base_url;
    while (!clean_base.empty() && clean_base.back() == '/') {
        clean_base.pop_back();
    }

    while (true) {
        const std::string next_url = clean_base + "/git/" + std::to_string(current + 1) + ".git";
        core::ProcessOptions opts;
        opts.timeout = std::chrono::seconds(20);
        auto res = core::run_process({"git", "ls-remote", "--exit-code", next_url, "HEAD"}, opts);
        if (!res.spawn_failed && !res.timed_out && res.exit_code == 0) {
            ++current;
        } else {
            break;
        }
    }
    return current;
}

} // namespace

bool sync_all_inboxes(const std::string& data_dir,
                      const std::vector<core::InboxConfig>& inboxes,
                      core::Database& db) noexcept {
    const fs::path mirrors_root = fs::path(data_dir) / "mirrors";
    std::error_code ec;
    fs::create_directories(mirrors_root, ec);

    for (const auto& inbox : inboxes) {
        auto state = db.get_inbox_state(inbox.name);
        int epoch = state ? state->active_epoch : inbox.epoch;
        std::string last_commit = state ? state->last_commit : "";

        const int latest = discover_latest_epoch(inbox.url, epoch);
        if (latest != epoch) {
            epoch = latest;
            last_commit.clear();
        }

        std::string clean_base = inbox.url;
        while (!clean_base.empty() && clean_base.back() == '/') {
            clean_base.pop_back();
        }
        const std::string remote_url = clean_base + "/git/" + std::to_string(epoch) + ".git";
        const fs::path repo_dir = mirrors_root / (inbox.name + "-" + std::to_string(epoch) + ".git");

        core::ProcessOptions git_opts;
        git_opts.timeout = std::chrono::seconds(120);

        if (!fs::exists(repo_dir)) {
            sanbot::log::info("Cloning shallow epoch mirror for " + inbox.name);
            auto clone_res = core::run_process(
                {"git", "clone", "--bare", "--depth=25", remote_url, repo_dir.string()},
                git_opts);
            if (clone_res.spawn_failed || clone_res.timed_out || clone_res.exit_code != 0) {
                sanbot::log::error("Failed to clone mirror for " + inbox.name + ": " + clone_res.stderr_data);
                continue;
            }
        } else {
            auto fetch_res = core::run_process(
                {"git", "--git-dir=" + repo_dir.string(), "fetch", "--depth=25", "origin", "+master:master"},
                git_opts);
            if (fetch_res.spawn_failed || fetch_res.timed_out || fetch_res.exit_code != 0) {
                sanbot::log::warn("Fetch failed for " + inbox.name + ": " + fetch_res.stderr_data);
                continue;
            }
        }

        auto head_res = core::run_process(
            {"git", "--git-dir=" + repo_dir.string(), "rev-parse", "HEAD"},
            git_opts);
        if (head_res.exit_code != 0) continue;
        const std::string new_head = trim_nl(head_res.stdout_data);

        if (new_head == last_commit) {
            sanbot::log::info(inbox.name + ": already up to date");
            continue;
        }

        std::vector<std::string> rev_cmd = {"git", "--git-dir=" + repo_dir.string(), "rev-list", "--reverse"};
        if (last_commit.empty()) {
            rev_cmd.emplace_back("-n");
            rev_cmd.emplace_back("15");
            rev_cmd.emplace_back(new_head);
        } else {
            rev_cmd.push_back(last_commit + ".." + new_head);
        }

        auto revs_res = core::run_process(rev_cmd, git_opts);
        if (revs_res.exit_code != 0) {
            revs_res = core::run_process(
                {"git", "--git-dir=" + repo_dir.string(), "rev-list", "--reverse", "-n", "15", new_head},
                git_opts);
        }

        std::istringstream iss(revs_res.stdout_data);
        std::string commit_hash;
        int ingested_count = 0;

        while (std::getline(iss, commit_hash)) {
            commit_hash = trim_nl(commit_hash);
            if (commit_hash.empty()) continue;

            auto blob_res = core::run_process(
                {"git", "--git-dir=" + repo_dir.string(), "show", commit_hash + ":m"},
                git_opts);
            if (blob_res.exit_code != 0) continue;

            auto parsed = parse_patch_email(blob_res.stdout_data);
            if (!parsed) continue;

            core::SeriesUpsert row;
            row.series_id = parsed->series_id;
            row.subject = parsed->subject;
            row.author = parsed->author;
            row.date_utc = parsed->date_utc;
            row.inbox_name = inbox.name;
            row.version = parsed->version;
            row.part_index = parsed->part_index;
            row.total_parts = parsed->total_parts;
            row.message_id = parsed->message_id;
            row.raw_subject = parsed->subject;

            if (db.ingest_patch_message(row)) {
                ++ingested_count;
            }
        }

        if (!db.save_inbox_state(inbox.name, inbox.url, epoch, new_head)) {
            sanbot::log::warn("Failed to persist inbox state for " + inbox.name);
        }
        sanbot::log::info(inbox.name + ": ingested " + std::to_string(ingested_count) + " patch messages");
    }

    const int promoted = db.promote_ready_series(1200);
    if (promoted > 0) {
        sanbot::log::info("Promoted " + std::to_string(promoted) + " series to QUEUED");
    }
    return true;
}

}

