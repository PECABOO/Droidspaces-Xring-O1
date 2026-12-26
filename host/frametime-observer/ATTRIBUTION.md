# Attribution and license

`u2604-frametime` is a read-only Android 17 eBPF frametime observer derived from
[`frame-analyzer-ebpf`](https://github.com/shadow3aaa/frame-analyzer-ebpf),
commit `741f922afbdc9f1aa919e95ae759977af9d89cce`
("fix: support Android 17 Surface queue hook"), Copyright (c) 2024
shadow3aaa@gitbub.com, licensed under GPL-3.0-or-later.

The following upstream files are vendored verbatim (or with clearly marked
modifications) in this workspace:

- `LICENSE` and `NOTICES` — preserved byte-for-byte from the upstream commit.
- `frame-analyzer/` — upstream crate; `build.rs` patched to verify a
  pre-installed `bpf-linker` instead of running `cargo install bpf-linker`, and
  `src/analyze_target.rs` / `src/lib.rs` extended with a raw `FrameEvent` /
  `recv_raw*` API while keeping the original `recv` / `recv_timeout` API
  compatible.
- `frame-analyzer-ebpf/` and `frame-analyzer-ebpf-common/` — upstream eBPF
  program and shared symbol table, including the Android 17
  `Surface::hook_queueBuffer` uprobe entry point
  (`_ZN7android7Surface16hook_queueBufferEP13ANativeWindowP19ANativeWindowBufferi`).
- `README.md` — upstream project README.

New code added for T63 (u2604):

- `u2604-frametime/` — CLI observer, pure-logic statistics and `/proc` lookup.
- `build-android.sh` — reproducible Android arm64 cross-build script.

All original upstream copyright notices and GPL-3.0-or-later licensing are
retained. Modified and new source files carry
`SPDX-License-Identifier: GPL-3.0-or-later`.

`u2604-frametime` is strictly read-only telemetry: it performs no sysfs,
procfs, cpufreq, devfreq or thermal writes, never uses `resetprop`, and never
spawns `killall`, `pidof`, `dumpsys` or any other helper process.
