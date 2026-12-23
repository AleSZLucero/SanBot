#include "export/git_publisher.hpp"
#include "core/logger.hpp"
#include "core/process.hpp"

#include <chrono>

namespace sanbot::export_web {

bool git_push_docs(const std::string& docs_dir) noexcept {
    core::ProcessOptions opts;
    opts.timeout = std::chrono::seconds(60);

    auto add_res = core::run_process(
        {"git", "add", docs_dir + "/data.json", docs_dir + "/lore.html", docs_dir + "/logs"},
        opts);
    if (add_res.exit_code != 0) {
        sanbot::log::warn("git add docs failed: " + add_res.stderr_data);
        return false;
    }

    auto diff_res = core::run_process({"git", "diff", "--cached", "--quiet"}, opts);
    if (diff_res.exit_code == 0) {
        sanbot::log::info("No changes in docs/ to commit.");
        return true;
    }

    auto commit_res = core::run_process(
        {"git", "commit", "-m", "chore(pages): update sanitizer reports"},
        opts);
    if (commit_res.exit_code != 0) {
        sanbot::log::warn("git commit docs failed: " + commit_res.stderr_data);
        return false;
    }

    auto pull_res = core::run_process(
        {"git", "pull", "--rebase", "--autostash", "origin", "main"},
        opts);
    if (pull_res.exit_code != 0) {
        sanbot::log::warn("git pull --rebase failed, aborting rebase: " + pull_res.stderr_data);
        (void)core::run_process({"git", "rebase", "--abort"}, opts);
        return false;
    }

    auto push_res = core::run_process({"git", "push", "origin", "main"}, opts);
    if (push_res.exit_code != 0) {
        sanbot::log::warn("git push docs failed: " + push_res.stderr_data);
        return false;
    }

    sanbot::log::info("Published updated reports to GitHub Pages.");
    return true;
}

} 
