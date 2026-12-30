<!-- SPDX-License-Identifier: LicenseRef-MITNC-1.0 -->
# u2604-schedd (T87)

Zero-fork pure-C host scheduler daemon for **XRING O1 (10-core)** that keeps
`gnome-shell`, input bridges, audio, and `u2604-vdecd` responsive at 120 Hz while
isolating background compilers, linkers, compressors, and indexers away from the
prime CPU cores and `top-app` cgroups.

## XRING O1 Hardware Topology (Read-Only Verified)

Verified on device via `/sys/devices/system/cpu/cpu{0..9}`:

| Cluster | CPUs | `cpu_capacity` | `cpuinfo_max_freq` | Role |
|---------|------|----------------|--------------------|------|
| Cluster 0 | `cpu0-1` | `322` | `1795200` kHz (1.80 GHz) | Efficiency / Little |
| Cluster 1 | `cpu2-3` | `499` | `1891200` kHz (1.89 GHz) | Mid-A |
| Cluster 2 | `cpu4-7` | `803` | `3043200` kHz (3.04 GHz) | Mid-B / Performance |
| Cluster 3 | `cpu8-9` | `1024` | `3696000` kHz (3.70 GHz) | Prime / Big |

Default derived masks (discovered dynamically from `cpu_capacity` and `cpufreq/related_cpus`):
- `rt_cpus = 2-9` (excludes efficiency cores `0-1`, matching `/dev/cpuset/top-app`)
- `build_cpus = 0-7` (excludes prime cores `8-9`, keeping them free for the compositor and input/media path)

Mali CSF prioritized-process nodes:
- `/sys/class/misc/mali0/device/add_prioritized_process` -> `/sys/devices/platform/soc/e9f80000.gpu/add_prioritized_process`
- `/sys/class/misc/mali0/device/remove_prioritized_process` -> `/sys/devices/platform/soc/e9f80000.gpu/remove_prioritized_process`

## 4-Tier Classification

1. **Tier 0 (`RT_DESKTOP`)**: `gnome-shell` (`nice -5` + Mali CSF priority), `Xwayland`, `u2604-vdecd`, `pipewire`, `wireplumber`, `pipewire-pulse`, `com.anland.consumer` (`nice -5`), `u2604-kbd-bridge`, `u2604-touchpad-bridge` (`nice -10`). Placed in `top-app` cpuset/cpuctl with `rt_cpus` affinity (`2-9`).
2. **Tier 1 (`INTERACTIVE`)**: `chromium*`, `chrome*`, `electron*`, `bilibili*`, `code`, `wine*`, `box64*`, `steam*`, `mpv`, `obs*`, `niri`, `firefox*`, `vlc`, `obsidian`, `blender`, `gimp`, `kdenlive`, `qq`, `wechat`, `antigravity`, `codex`. Normal `nice 0`; placed in `top-app` (or `foreground` while a heavy Tier 2 build is active).
3. **Tier 2 (`BUILD_ISOLATE`)**: `ninja`, `make`, `cc1`, `cc1plus`, `clang`, `clang++`, `rustc`, `ld`, `lld`, `mold`, `cargo`, `gcc`, `g++`, `xz`, `zstd`, `tar`, `dpkg`, `apt-get`, `localsearch-3`, `tracker-miner*`. Kept **OUT of `top-app`** (`foreground` cpuset, `background` cpuctl), `nice +10`, `build_cpus` affinity (`0-7`).
4. **Tier 3 (`REVERT`)**: Screen off, Anland true background (`oom_score_adj > 200` after grace period; freeform overlays `<= 200` stay active matching `3f02cc2`), opt-out sentinel, or `SIGTERM`/`SIGINT` cleanly restores original cgroup, `nice`, affinity, and removes Mali CSF priority.

## Build & Test

```sh
make -C host/sched-daemon host asan
make -C host/sched-daemon android
./tests/test-t87-schedd.sh
```
