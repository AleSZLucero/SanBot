bool ensure_qemu_worktree(const RunConfig& cfg,
                          const fs::path& mirror_dir,
                          const fs::path& worktree_dir,
                          std::string& err_detail) noexcept {
    core::ProcessOptions opts;
    opts.timeout = std::chrono::seconds(600);
    std::error_code ec;

    bool mirror_ok = false;
    if (fs::exists(mirror_dir)) {
        auto chk = core::run_process(
            {"git", "--git-dir=" + mirror_dir.string(), "rev-parse", "--is-bare-repository"},
            opts);
        mirror_ok = (!chk.spawn_failed && chk.exit_code == 0);
        if (!mirror_ok) {
            sanbot::log::warn("Corrupted QEMU mirror detected, removing...");
            fs::remove_all(mirror_dir, ec);
        }
    }

    if (!mirror_ok) {
        sanbot::log::info("Cloning shallow QEMU mirror (initial setup)...");
        auto res = core::run_process(
            {"git", "clone", "--bare", "--depth=1", cfg.qemu_url, mirror_dir.string()},
            opts);
        if (res.spawn_failed || res.timed_out || res.exit_code != 0) {
            err_detail = "Failed to clone QEMU mirror:\n" + res.stderr_data;
            sanbot::log::error(err_detail);
            return false;
        }
    }

    auto fetch = core::run_process(
        {"git", "--git-dir=" + mirror_dir.string(), "fetch", "--depth=1", "origin", "+refs/heads/master:refs/heads/master"},
        opts);
    if (fetch.spawn_failed || fetch.timed_out || fetch.exit_code != 0) {
        sanbot::log::warn("QEMU mirror fetch warning: " + fetch.stderr_data);
    }

    (void)core::run_process(
        {"git", "--git-dir=" + mirror_dir.string(), "symbolic-ref", "HEAD", "refs/heads/master"},
        opts);

    if (!fs::exists(worktree_dir)) {
        fs::remove_all(mirror_dir / "worktrees", ec);
        sanbot::log::info("Creating clean QEMU worktree...");
        auto wt = core::run_process(
            {"git", "--git-dir=" + mirror_dir.string(), "worktree", "add", "--force", "--detach", worktree_dir.string(), "refs/heads/master"},
            opts);
        if (wt.spawn_failed || wt.timed_out || wt.exit_code != 0) {
            err_detail = "Failed to create QEMU worktree:\n" + wt.stderr_data;
            sanbot::log::error(err_detail);
            return false;
        }
        return true;
    }

    core::ProcessOptions wt_opts;
    wt_opts.working_dir = worktree_dir.string();
    wt_opts.timeout = std::chrono::seconds(60);
    (void)core::run_process({"git", "am", "--abort"}, wt_opts);
    auto reset_res = core::run_process({"git", "reset", "--hard", "refs/heads/master"}, wt_opts);
    auto clean_res = core::run_process({"git", "clean", "-fdx"}, wt_opts);

    if (reset_res.spawn_failed || reset_res.exit_code != 0 || clean_res.spawn_failed) {
        sanbot::log::warn("Existing worktree corrupted, recreating...");
        fs::remove_all(worktree_dir, ec);
        fs::remove_all(mirror_dir / "worktrees", ec);
        auto wt = core::run_process(
            {"git", "--git-dir=" + mirror_dir.string(), "worktree", "add", "--force", "--detach", worktree_dir.string(), "refs/heads/master"},
            opts);
        if (wt.spawn_failed || wt.timed_out || wt.exit_code != 0) {
            err_detail = "Failed to recreate QEMU worktree:\n" + wt.stderr_data;
            sanbot::log::error(err_detail);
            return false;
        }
    }

    return true;
}

