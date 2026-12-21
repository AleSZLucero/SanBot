[![SanBot Automated Sanitizer](https://github.com/AleSZLucero/SanBot/actions/workflows/sanbot-cron.yml/badge.svg)](https://github.com/AleSZLucero/SanBot/actions/workflows/sanbot-cron.yml)

# SanBot

A lightweight C++20 service that tracks lore.kernel.org mailing lists (currently QEMU) and runs dynamic sanitizers on incoming patches and patch series.

**Page:** [Modern dashboard](https://aleszlucero.github.io/SanBot/index.html) · [Plain-text log index](https://aleszlucero.github.io/SanBot/lore.html)

## How it works

SanBot follows a simple pipeline:

1. **Sync** public-inbox archives from lore.kernel.org.
2. **Apply** patch series with `b4`.
3. **Isolate** each run in a clean Git worktree.
4. **Build and test** the patched tree with ASan, LSan, and UBSan.
5. **Publish** results as a static dashboard and reproducible logs.

## Why SanBot?

Many patch series posted to `qemu-devel` and subsystem lists (`qemu-arm`, `qemu-riscv`, `qemu-trivial`, `qemu-rust`) pass functional boot checks locally without ever being exercised under dynamic memory sanitizers (`--enable-asan --enable-ubsan`). As a result, out-of-bounds MMIO accesses, buffer overflows, undefined shifts, and memory leaks often reach public review undetected.

`SanBot` automates dynamic sanitizer verification continuously against `qemu.git` `master` and publishes permanent, reproducible plain-text logs for maintainers and contributors.

## Architecture reading guide

Follow the data through these six directories:

1. **`config/`** — inbox and subsystem definitions that control which mailing lists SanBot tracks.
2. **`src/core/`** — shared configuration, process execution, logging, and database utilities.
3. **`src/ingest/`** — public-inbox mirroring and parsing of incoming mail and patch series.
4. **`src/runner/`** — patch execution, isolated worktree setup, and sanitizer builds and tests.
5. **`src/export/`** — static dashboard and report generation.
6. **`tests/`** — unit tests for core pipeline behavior, sanitizer parsing, and export helpers.

## Contributing

Pull requests that modify files under `src/` or `config/` must pass CI and include a corresponding documentation update.
