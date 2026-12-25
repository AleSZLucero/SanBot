#include "ingest/mirror.hpp"
#include "core/logger.hpp"
#include "core/process.hpp"
#include "ingest/mail_parser.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <sstream>
#include <string_view>
#include <system_error>

namespace sanbot::ingest {

namespace fs = std::filesystem;

namespace {

std::string trim_nl(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
        s.pop_back();
    }
    return s;
}

std::string strip_trailing_slashes(std::string s) {
    while (!s.empty() && s.back() == '/') {
        s.pop_back();
    }
    return s;
}

int discover_latest_epoch(const std::string& clean_base, int start_epoch) noexcept {
    int current = start_epoch;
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

bool sync_single_epoch(const fs::path& mirrors_root,
                       const core::InboxConfig& inbox,
                       const std::string& clean_base,
                       int epoch,
                       const std::string& last_commit,
                       core::Database& db) noexcept {
    const std::string remote_url = clean_base + "/git/" + std::to_string(epoch) + ".git";
    const fs::path repo_dir = mirrors_root / (inbox.name + "-" + std::to_string(epoch) + ".git");

    core::ProcessOptions git_opts;
    git_opts.timeout = std::chrono::seconds(180);

    const bool has_cursor = !last_commit.empty();
    const std::string depth_flag = has_cursor ? "--depth=250" : "--depth=25";

    if (!fs::exists(repo_dir)) {
        sanbot::log::info("Cloning epoch " + std::to_string(epoch) + " mirror for " + inbox.name);
        auto clone_res = core::run_process(
            {"git", "clone", "--bare", depth_flag, remote_url, repo_dir.string()},
            git_opts);
        if (clone_res.spawn_failed || clone_res.timed_out || clone_res.exit_code != 0) {
            sanbot::log::error("Failed to clone mirror for " + inbox.name + ": " + clone_res.stderr_data);
            return false;
        }
    } else {
        auto fetch_res = core::run_process(
            {"git", "--git-dir=" + repo_dir.string(), "fetch", depth_flag, "origin", "+master:master"},
            git_opts);
        if (fetch_res.spawn_failed || fetch_res.timed_out || fetch_res.exit_code != 0) {
            sanbot::log::warn("Fetch failed for " + inbox.name + " (epoch " + std::to_string(epoch) + "): " + fetch_res.stderr_data);
            return false;
        }
    }

    auto head_res = core::run_process(
        {"git", "--git-dir=" + repo_dir.string(), "rev-parse", "HEAD"},
        git_opts);
    if (head_res.spawn_failed || head_res.timed_out || head_res.exit_code != 0) {
        return false;
    }
    const std::string new_head = trim_nl(head_res.stdout_data);

    if (new_head == last_commit) {
        sanbot::log::info(inbox.name + " (epoch " + std::to_string(epoch) + "): already up to date");
        return true;
    }

    std::vector<std::string> rev_cmd = {"git", "--git-dir=" + repo_dir.string(), "rev-list", "--reverse"};
    if (!has_cursor) {
        rev_cmd.emplace_back("-n");
        rev_cmd.emplace_back("15");
        rev_cmd.emplace_back(new_head);
    } else {
        rev_cmd.push_back(last_commit + ".." + new_head);
    }

    auto revs_res = core::run_process(rev_cmd, git_opts);
    if (revs_res.exit_code != 0) {
        sanbot::log::warn(inbox.name + ": cursor commit fell outside shallow window, falling back to last 100 commits");
        revs_res = core::run_process(
            {"git", "--git-dir=" + repo_dir.string(), "rev-list", "--reverse", "-n", "100", new_head},
            git_opts);
        if (revs_res.exit_code != 0) {
            return false;
        }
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
    sanbot::log::info(inbox.name + " (epoch " + std::to_string(epoch) + "): ingested " +
                      std::to_string(ingested_count) + " patch messages");
    return true;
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
        const int start_epoch = state ? state->active_epoch : inbox.epoch;
        std::string cursor = state ? state->last_commit : "";

        const std::string clean_base = strip_trailing_slashes(inbox.url);
        const int latest_epoch = discover_latest_epoch(clean_base, start_epoch);

        for (int ep = start_epoch; ep <= latest_epoch; ++ep) {
            if (!sync_single_epoch(mirrors_root, inbox, clean_base, ep, cursor, db)) {
                break;
            }
            if (ep < latest_epoch) {
                const fs::path old_repo = mirrors_root / (inbox.name + "-" + std::to_string(ep) + ".git");
                fs::remove_all(old_repo, ec);
                cursor.clear();
                (void)db.save_inbox_state(inbox.name, inbox.url, ep + 1, "");
            }
        }
    }

    const int promoted = db.promote_ready_series(1200);
    if (promoted > 0) {
        sanbot::log::info("Promoted " + std::to_string(promoted) + " series to QUEUED");
    }
    return true;
}

} 
