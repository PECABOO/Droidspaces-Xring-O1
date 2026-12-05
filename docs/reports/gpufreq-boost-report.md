# Task 3 Engineering Report: XRING O1 `gpufreq` Frequency-Weighted Lazy Boost Daemon (`u2604-gpufreq-boostd` v2.1)

**Date:** 2026-12-05 (+08:00)  
**Device:** Xiaomi Pad 7 Ultra (`<PRODUCT-MODEL>`, `jinghu`, ADB `<ADB-SERIAL>`) · XRING O1 (`Mali-G925-Immortalis MC16`, `/sys/class/devfreq/gpufreq`, `/sys/devices/platform/soc/e9f80000.gpu`)  
**Container:** Droidspaces v7.2.0 `ubuntu2604` · Side-by-side PanVK `/opt/u2604-panvk/`

---

## 1. Problem Analysis & Sysfs Baseline

### Hardware & Kernel Interface
- `/sys/class/devfreq/gpufreq/available_frequencies`: 13 steps (`52.225 MHz` – `1200 MHz`), stock `max_freq=960 MHz`, `governor=dynamic`, `polling_interval=8`.
- `/sys/devices/platform/soc/e9f80000.gpu/dvfs_period`: stock `100` (slow DVFS sampling under container workloads compared to HyperOS PowerHAL).
- `/sys/class/devfreq/gpufreq/dynamic/user_freq` + `user_valid`: kernel-supported explicit floor/target override (clamped by thermal/max_freq).
- Thermal sensors: `gpu-ss-max` (`thermal_zone28`) and `shell-thermal` (`thermal_zone25`).
- Display power state: `/sys/class/backlight/panel0-backlight/brightness` (`0` when screen is off).

### Why v1 Ping-Ponged (Root Cause Found During Live Audit)
The initial v1 daemon triggered boost solely on raw `/sys/class/devfreq/gpufreq/dynamic/util >= 65`. Live telemetry revealed that at idle `208.9 MHz`, XRING O1's `dynamic/util` already reads **`67–69`** (equivalent to only `139–143 MHz` of actual GPU compute demand), with occasional `>100` counter spikes. Consequently, v1 repeatedly locked `806.4 MHz` every ~1.6 s (`boost_entries = 14,604` in 6h45m, keeping the GPU at `806.4 MHz` for ~80% of idle uptime).

---

## 2. v2.1 Design & Implementation

Rewrote `~/build/xring-o1/gpufreq-boost/u2604-gpufreq-boostd.c` (statically cross-compiled `aarch64` binary with `-O2 -static -Wall -Wextra -Werror`, zero warnings):

- **Frequency-weighted demand metric**:
  $$\text{demand\_mhz} = \frac{(\text{cur\_freq} / 10^6) \times \text{clamp}(\text{util}, 0, 100)}{100}$$
  Eliminates false triggers at low frequencies (`208.9 MHz × 69% = 143 MHz`, far below entry threshold) and clamps kernel `>100` spikes.
- **Wide-hysteresis state machine + 1.0 s re-entry cooldown**:
  - `IDLE` (`dvfs_period=100, user_valid=0`): enters `ACTIVE_DVFS` at `demand_mhz >= 250` (2 consecutive samples).
  - `ACTIVE_DVFS` (`dvfs_period=20, user_valid=0`, fast scaling without clock lock): exits to `IDLE` after `demand_mhz < 170` for `1.8 s`; promotes to `BOOST_MED` at `demand_mhz >= 400` (3 consecutive samples, subject to 1.0 s cooldown).
  - `BOOST_MED` (`806.4 MHz`, clamped to `max_freq`): drops to `ACTIVE_DVFS` after `demand_mhz < 315` for `1.2 s`; promotes to `BOOST_HIGH` at `demand_mhz >= 640` (3 consecutive samples).
  - `BOOST_HIGH` (`960 MHz`, clamped to `max_freq`): drops to `BOOST_MED` after `demand_mhz < 500` for `1.0 s`, or straight to `ACTIVE_DVFS` after `< 300` for `1.0 s`.
- **Screen-off awareness & low overhead**:
  - Reads `panel0-backlight/brightness`; when `0`, immediately restores stock DVFS and sleeps `1000 ms`.
  - Adaptive polling: `250 ms` in `IDLE` (status file written every `5 s`), `120 ms` under active/boosted load.
- **Thermal guardrails & clean restore**:
  - `gpu-ss-max`: `68°C` (cap HIGH→MED) / `72°C` (block MED) / `75°C` (cutoff to `THERMAL_COOLDOWN`, recover `< 64°C`).
  - `shell-thermal`: `42°C` / `44°C` / `45°C` (recover `< 40°C`).
  - `SIGTERM`/`SIGINT`/`SIGHUP` or `disable` flag always restores `dvfs_period=100`, `user_valid=0`, `user_freq=0`.

---

## 3. Artifacts & Persistence

| Item | Path | Notes |
|---|---|---|
| Source & static binary | `~/build/xring-o1/gpufreq-boost/u2604-gpufreq-boostd.c` → `/data/adb/u2604-mali-host/u2604-gpufreq-boostd` | v1 backed up to `.v1-bak` (host) and `.v1-pingpong-bak` (PC) |
| Host supervisor & boot | `/data/adb/u2604-mali-host/gpufreq-boost-supervisor.sh` + `/data/adb/modules/u2604_mali_host/service.sh` | Root cgroup, `oom_score_adj=0`, exact PID signaling |
| Container CLI control | `/usr/local/bin/u2604-gpufreq-boost <status\|enable\|disable>` | Toggles `/opt/mb-sock/gpufreq-boost.disabled`; live status in `/opt/mb-sock/gpufreq-boost.status` |

---

## 4. Live Verification & Paired Benchmark Results

### 4.1 Anti-Ping-Pong Idle Soak
- Idle desktop (`cur_freq=208.9 MHz`, raw `util=67–69`, `demand_mhz=139–143`): stayed solidly in **`state=IDLE`**, `user_valid=0`, `dvfs_period=100`, **`boost_entries=0`** across the entire soak.
- Daemon CPU utilization: **`0.0–0.3%`** (`00:00:00` cumulative time).

### 4.2 Paired Heavy GPU Benchmarks (1920×1080, PanVK + Zink/kopper)

| Benchmark (1920×1080) | Stock DVFS (`BOOST_OFF`) | Lazy Boost v2.1 (`BOOST_ON`) | Delta |
|---|---|---|---|
| `vkmark --winsys headless` (`shading:phong`) | 5,077 FPS (0.197 ms) | **6,040 FPS** (0.166 ms) | **+19.0%** |
| `vkmark --winsys headless` (`shading + effect2d:blur`) | Score **3,851** | Score **4,275** | **+11.0%** |
| `glmark2-es2-wayland --off-screen` (`shadow`, boost active) | 404 FPS (stuck at 441.6 MHz) | **973 FPS** (960 MHz) | **+140.8% (2.41×)** |
| `glmark2-es2-wayland --off-screen` (3-scene total, boost active) | Score **607** | Score **739** | **+21.7%** |

### 4.3 Post-Load Decay & Health Check
- Within **`T+2 s`** after benchmark completion, daemon cleanly released `user_valid=0` (`state=ACTIVE_DVFS`), and by **`T+4 s`** GPU frequency dropped back to **`208.9 MHz`** (`boost_entries=1`, zero secondary re-triggers, `thermal_throttles=0`).
- All host daemons (`u2604-mali-bridge`, `u2604-touchpad-grabd`, `u2604-brightnessd`, `anland-sock-watch.sh`, `u2604-gpufreq-boostd`) healthy; `dmesg` zero GPU fault / hang / `Unknown ioctl`.

---

## 5. Rollback / Disable

- Instant disable (restores stock DVFS within 0.5 s): `u2604-gpufreq-boost disable` (container) or `touch /data/adb/u2604-mali-host/gpufreq-boost.disabled` (host).
- Re-enable: `u2604-gpufreq-boost enable`.
