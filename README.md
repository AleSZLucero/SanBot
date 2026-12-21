[![SanBot Automated Sanitizer](https://github.com/AleSZLucero/SanBot/actions/workflows/sanbot-cron.yml/badge.svg)](https://github.com/AleSZLucero/SanBot/actions/workflows/sanbot-cron.yml)

## SanBot
A lightweight C++20 daemon that tracks lore.kernel.org mailing lists (only QEMU for now) and runs dynamic sanitizers (ASan/LSan/UBSan) on incoming patch/series.
---
[SanBot Automated Sanitizer (Modern UI)](https://aleszlucero.github.io/SanBot/index.html)

[SanBot Automated Sanitizer (Plain Text)](https://aleszlucero.github.io/SanBot/lore.html)

---
## Why SanBot?

Many patch series posted to `qemu-devel` and subsystem lists (`qemu-arm`, `qemu-riscv`, `qemu-trivial`, `qemu-rust`) pass functional boot checks locally without ever being exercised under dynamic memory sanitizers (`--enable-asan --enable-ubsan`). As a result, out-of-bounds MMIO accesses, buffer overflows, undefined shifts, and memory leaks often reach public review undetected.

`SanBot` automates dynamic sanitizer verification continuously against `qemu.git` `master` and publishes permanent, reproducible plain-text logs for maintainers and contributors.
