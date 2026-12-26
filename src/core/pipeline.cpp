#include "core/pipeline.hpp"
#include "core/logger.hpp"
#include "core/process.hpp"
#include "export/web_exporter.hpp"

#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace sanbot::core {

namespace {

std::string join_csv(const std::vector<std::string>& items) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out.push_back(',');
        out.append(items[i]);
    }
    return out;
}

bool run_b4_attempt(const std::filesystem::path& tmp_dir,
                    const std::string& target_msg_id,
                    bool use_no_parent,
                    ProcessResult& out_res) noexcept {
    namespace fs = std::filesystem;
    const fs::path mbox_out = tmp_dir / "current.mbx";
    std::error_code ec;
    fs::remove(mbox_out, ec);

    std::vector<std::string> argv = {"b4", "am", "-C", "--no-cover"};
    if (use_no_parent) {
        argv.emplace_back("--no-parent");
    }
    argv.emplace_back("-o");
    argv.push_back(tmp_dir.string());
    argv.emplace_back("-n");
    argv.emplace_back("current.mbx");
    argv.push_back(target_msg_id);

    ProcessOptions b4_opts;
    b4_opts.timeout = std::chrono::seconds(90);

    out_res = run_process(argv, b4_opts);

    return !out_res.spawn_failed && !out_res.timed_out &&
           out_res.exit_code == 0 && fs::exists(mbox_out);
}

bool fetch_series_with_b4(const std::filesystem::path& tmp_dir,
                          const std::string& target_msg_id,
                          ProcessResult& out_res) noexcept {
    if (run_b4_attempt(tmp_dir, target_msg_id, true, out_res)) {
        return true;
    }
    return run_b4_attempt(tmp_dir, target_msg_id, false, out_res);
}

bool is_orphan_cover_without_patches(const QueuedSeries& series,
                                     const ProcessResult& b4_res) noexcept {
    return !series.has_patch_parts &&
           !b4_res.spawn_failed &&
           !b4_res.timed_out &&
           b4_res.exit_code == 0 &&
           b4_res.stderr_data.find("No patches found.") != std::string::npos;
}

std::string format_b4_failure_log(std::string_view series_title,
                                  std::string_view msg_id,
                                  const ProcessResult& b4_res) {
    std::string log_text =
        "Series: " + std::string(series_title) + "\n" +
        "Msg-ID: <" + std::string(msg_id) + ">\n" +
        "Status: APPLY_FAILED (b4 am retrieval failed)\n\n";

    if (b4_res.spawn_failed) {
        log_text += "Process error: failed to spawn 'b4'\n";
    } else if (b4_res.timed_out) {
        log_text += "Process error: 'b4 am' timed out after 90s\n";
    } else {
        log_text += "Exit code: " + std::to_string(b4_res.exit_code) + "\n";
    }

    if (!b4_res.stdout_data.empty()) {
        log_text += "\n--- b4 stdout ---\n" + b4_res.stdout_data + "\n";
    }
    if (!b4_res.stderr_data.empty()) {
        log_text += "\n--- b4 stderr ---\n" + b4_res.stderr_data + "\n";
    }
    return log_text;
}

} 

void process_queued_series(Database& db,
                           const SubsystemsConfig& subsys_cfg,
                           const runner::RunConfig& rcfg,
                           const std::string& docs_dir,
                           int max_series,
                           const std::atomic<bool>& stop_requested) noexcept {
    namespace fs = std::filesystem;
    const fs::path tmp_dir = fs::path(rcfg.data_dir) / "tmp-mbox";
    std::error_code ec;
    fs::create_directories(tmp_dir, ec);

    for (int i = 0; i < max_series; ++i) {
        if (stop_requested.load(std::memory_order_relaxed)) break;

        auto next = db.pop_next_queued_series();
        if (!next) {
            sanbot::log::info("No more QUEUED series waiting.");
            break;
        }

        sanbot::log::info("Processing queued series: " + next->subject);
        const fs::path mbox_out = tmp_dir / "current.mbx";

        const std::string fetch_id = db.resolve_fetch_message_id(next->series_id);
        ProcessResult b4_res;
        bool fetched = fetch_series_with_b4(tmp_dir, fetch_id, b4_res);

        if (!fetched && fetch_id != next->series_id &&
            !std::string_view(next->series_id).starts_with("unthreaded:")) {
            sanbot::log::info("Retrying b4 am with root series_id: " + next->series_id);
            fetched = fetch_series_with_b4(tmp_dir, next->series_id, b4_res);
        }

        const std::string report_msg_id =
            std::string_view(next->series_id).starts_with("unthreaded:") ? fetch_id : next->series_id;

        if (!fetched) {
            if (is_orphan_cover_without_patches(*next, b4_res)) {
                sanbot::log::info("Skipping orphan cover letter without patches: " + next->series_id);
                (void)db.finish_series_run(
                    next->series_id, "SKIPPED", "Orphan cover letter (no patches in thread)", "", "");
                --i;
                continue;
            }

            sanbot::log::warn("b4 am failed for " + next->series_id + ": " + b4_res.stderr_data);

            std::string rel_log = export_web::make_safe_log_filename(next->series_id);
            const std::string err_log = format_b4_failure_log(next->subject, report_msg_id, b4_res);
            if (!export_web::write_raw_log_file(docs_dir, rel_log, err_log)) {
                sanbot::log::warn("Failed to write b4 failure log file for " + next->series_id);
                rel_log.clear();
            }

            (void)db.finish_series_run(next->series_id, "APPLY_FAILED", "b4 am retrieval failed", "", rel_log);
            continue;
        }

        auto outcome = runner::run_mbox_series(
            mbox_out.string(), next->subject, report_msg_id, subsys_cfg, rcfg);

        std::string rel_log;
        if (!outcome.raw_log_text.empty()) {
            rel_log = export_web::make_safe_log_filename(next->series_id);
            if (!export_web::write_raw_log_file(docs_dir, rel_log, outcome.raw_log_text)) {
                sanbot::log::warn("Failed to write raw log file for " + next->series_id);
                rel_log.clear();
            }
        }

        const std::string targets_csv = join_csv(outcome.targets);
        if (!db.finish_series_run(next->series_id, outcome.status, outcome.error_summary, targets_csv, rel_log)) {
            sanbot::log::error("Failed to record series completion in SQLite");
        }
    }
}

}
