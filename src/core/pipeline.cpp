#include "core/pipeline.hpp"
#include "core/logger.hpp"
#include "core/process.hpp"
#include "export/web_exporter.hpp"

#include <chrono>
#include <filesystem>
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

bool fetch_series_with_b4(const std::filesystem::path& tmp_dir,
                          const std::string& target_msg_id,
                          ProcessResult& out_res) noexcept {
    namespace fs = std::filesystem;
    const fs::path mbox_out = tmp_dir / "current.mbx";
    std::error_code ec;
    fs::remove(mbox_out, ec);

    ProcessOptions b4_opts;
    b4_opts.timeout = std::chrono::seconds(90);
    out_res = run_process(
        {"b4", "am", "--no-cover", "-o", tmp_dir.string(), "-n", "current.mbx", target_msg_id},
        b4_opts);

    return !out_res.spawn_failed && !out_res.timed_out &&
           out_res.exit_code == 0 && fs::exists(mbox_out);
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

        if (!fetched) {
            sanbot::log::warn("b4 am failed for " + next->series_id + ": " + b4_res.stderr_data);
            (void)db.finish_series_run(next->series_id, "APPLY_FAILED", "b4 am retrieval failed", "", "");
            continue;
        }

        const std::string report_msg_id =
            std::string_view(next->series_id).starts_with("unthreaded:") ? fetch_id : next->series_id;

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
