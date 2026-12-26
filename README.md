[![SanBot Automated Sanitizer](https://github.com/AleSZLucero/SanBot/actions/workflows/sanbot-cron.yml/badge.svg)](https://github.com/AleSZLucero/SanBot/actions/workflows/sanbot-cron.yml)

# SanBot

Hi :), SanBot is a lightweight C++20 service that tracks lore.kernel.org mailing lists (currently QEMU) and runs dynamic sanitizers on incoming patches and patch series.

**Page:** [Modern dashboard](https://aleszlucero.github.io/SanBot/index.html) · [Plain-text log index](https://aleszlucero.github.io/SanBot/lore.html)

## How it works

SanBot follows a simple, isolated pipeline:

1. **Sync** public-inbox archives from lore.kernel.org into a local SQLite WAL queue.

2. **Fetch & Apply** patch series using b4 am and git am --3way (with base-commit and blob-ancestor fallbacks).

3. **Isolate** each run in a clean QEMU Git worktree and route diffs to targeted subsystems and QGraph nodes.

4. **Build & Test** the patched targets with Clang/LLD/ccache under ASan, LSan, and UBSan.

5. **Publish** static results (index.html, lore.html, data.json) and reproducible plain-text logs.

## Why SanBot?

Many patch series posted to qemu-devel and subsystem lists (qemu-arm, qemu-riscv, qemu-trivial, qemu-rust) pass functional boot checks locally without ever being exercised under dynamic memory sanitizers (--enable-asan --enable-ubsan). As a result, out-of-bounds MMIO accesses, buffer overflows, undefined shifts, and memory leaks often reach public review undetected.

SanBot automates dynamic sanitizer verification continuously against qemu.git master and publishes permanent, reproducible plain-text logs for maintainers and contributors.

## Bugs caught in the wild

* **pca954x DeviceState::id memory leak & tree-wide audit:** While running ARM qtests under ASan/LSan on an incoming patch series, SanBot flagged a [13-byte leak in qdev_device_add_from_qdict](https://aleszlucero.github.io/SanBot/logs/20261221093009.906084-1-shubhamachary56821_gmail.com.txt). Tracing that stacktrace uncovered that pca954x_realize() unconditionally overwrote DeviceState::id ("pca954x[...]"), leading to a [fix and a broader qemu-devel discussion](https://lore.kernel.org/all/CAHDi9to23FmjgpFRoRztBEiZE7UTEmOERz0pbAjBOxytqBNGtg@mail.gmail.com/T/#u) on suspicious DeviceState::id assignments across the tree.

## Current infrastructure limits :(

SanBot currently runs on free GitHub Actions ARM runners (ubuntu-24.04-arm, 3-hour job timeout, 2.5 GB ccache persisted via actions/cache). Thanks to ccache, LRU build profile caching, and smart diff/QGraph routing, it handles up to 4 series per cycle, though free-tier time and cache limits still prevent continuous --include-slow runs. Multi-distro systemd provisioning scripts (deploy/) are ready for self-hosted deployment.

## Architecture reading guide

Follow the data through these six directories:

1. **config/** — TOML definitions for tracked mailing lists (inboxes.toml), subsystem path routing (subsystems.toml), and LSan suppressions (lsan_suppressions.txt).

2. **src/core/** — configuration loading (config), POSIX subprocess runner (process), structured logging (logger), SQLite WAL state (db), and series pipeline orchestration (pipeline).

3. **src/ingest/** — public-inbox epoch mirroring (mirror) and RFC 2822 / RFC 2047 patch email parsing (mail_parser).

4. **src/runner/** — diff-to-subsystem & QGraph routing (diff_router), isolated QEMU worktree & git am management (git_workspace), Clang/LLD/ccache builds (builder), sanitizer test execution (test_runner), sanitizer log extraction (sanitizer), report formatting (report_formatter), and stage coordination (executor).

5. **src/export/** — static HTML/JSON dashboard generation (web_exporter) and automated GitHub Pages publishing (git_publisher).

6. **tests/** — unit tests (unit_tests.cpp) and libFuzzer harnesses (fuzz_parsers.cpp) verified under ASan and UBSan.
