<a id="top"></a>

# Droidspaces on XRING O1 — GKI 6.18 kABI-Safe Kernel + Ubuntu 26.04 GPU Desktop + 3-Arch Wine

**[简体中文 (README.md)](README.md)** · [Quick Start](#quick-start) · [Known Issues](docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.en.md) · [Maintainer Guide](docs/MAINTAINER-GUIDE.md) · [Credits](#credits) · [License](#license)

> [!CAUTION]
> **RED LINE: NEVER flash `boot.img` on a device with a locked Bootloader (BL)!**
>
> - The prebuilt `boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img` in Releases is **STRICTLY for unlocked-BL devices running exact GKI `6.18.21-android17-5-g284297031c53-abogki553682993-4k`**.
> - **On locked-BL (including temporary-root) devices or if you do not want to touch `boot`, DO NOT flash `boot.img`** (flashing it breaks AVB verification and can cause boot failure or bricking). Keep the stock `boot` untouched and use the no-flash-`boot` LKM route from [`PECABOO/XringO1-Droidspaces-LKM`](https://github.com/PECABOO/XringO1-Droidspaces-LKM) instead.

> **A complete, reproducible recipe for a GPU-accelerated Linux desktop container on Xiaomi Pad 7 Ultra (`jinghu`, XRING O1)**: GKI 6.18.21 kernel with zero CRC drift across 2,786 exported symbols (or the no-flash-`boot` `v1.3.2-antibrick` LKM route) + Ubuntu 26.04.1 ARM64 + GNOME 50/`mutter-anland` at 120 Hz + Native Panfrost GL 4.6 default desktop (instant PanVK/Zink fallback) + 3-arch Wine/DXVK + native ARM64 Steam.

> [!IMPORTANT]
> **⚠️ Read Before You Start (the only warning in this document)**
>
> - **Default container account**: `ubuntu` / `ubuntu` (`root` is locked; use `sudo`, and run `passwd` immediately after first login).
> - **Preferred locked-BL / zero-partition-flash route**: keep the stock `boot` partition untouched and load the runtime LKM from [`PECABOO/XringO1-Droidspaces-LKM`](https://github.com/PECABOO/XringO1-Droidspaces-LKM) `v1.3.2-antibrick`; all changes stay in `/data`, the container `rootfs.img`, and the existing `init_boot` KernelSU. The optional `boot.img` (`v1.2.1` Release) is **for unlocked-BL devices only**; pick exactly one kernel route, never mix them or mix LKM tiers/CI artifacts.
> - **Never mix KernelSU `android17-6.18` `kg5` and `kg6`**: XRING O1 `6.18.21` is **`kg5`**; `kg6` targets `6.18.65`. A mismatched build can panic the kernel at boot, prevent booting, or hard-brick the device. Always verify a `main`/CI artifact is `kg5` before installing.
> - **Anland must be `anland-consumer-compat-5.19.apk`** (from [`collegeming/xring-o3-droidspaces-package` Releases](https://github.com/collegeming/xring-o3-droidspaces-package/releases)); stock 5.23/5.24/6.x cannot be launched directly by Droidspaces and hit `stride=0` on `xring_gralloc`.
> - **Use at your own risk**: this is an unofficial community research project, unaffiliated with Xiaomi, XRING, Google, or any upstream. Flashing, LKMs, temporary root, SELinux and GPU-stack changes can brick the device, lose data, void warranty, break OTA/DRM/anti-cheat, or weaken security; never use it on a primary device. Using any material means you accept [`DISCLAIMER.md`](DISCLAIMER.md). If a locked-BL temporary-root setup prints `exit code: 0` and bounces back to Start, fails after reboot, or only starts with `noseccomp`, check the privilege-escalation method first; see this [community post](https://www.coolapk.com/feed/75269099) (third-party, evaluate independently).

## Hardware and Version Support Matrix

| Item | Spec / Version (verified on device ✅) |
|---|---|
| Device | Xiaomi Pad 7 Ultra `jinghu` / `25032RP42C`, 3200×2136 @ 120 Hz, density 360 |
| SoC / GPU | XRING O1 / Mali-G925-Immortalis MC16 r0p1, Vulkan 1.3.278, kbase r49p1 (CSF) |
| OS / Kernel | Android 17 (SDK 37, 4K pages); GKI `6.18.21-android17-5-g284297031c53-abogki553682993-4k` (also `6.18.21-android17-5-g1d099fcb35e0-abogki538445360-4k`), **VA_BITS=39**; 2,786/2,786 zero CRC drift, all 286 stock modules load |
| DRM / Root | Only `/dev/dri/card0` (226:0, no `renderD*`); KernelSU `ksud 3.3.1` LKM in `init_boot`; host module `u2604_mali_host` v1.2.9 (`versionCode=1290`) |
| Container / Desktop | Ubuntu 26.04.1 ARM64 (sparse ext4, systemd PID 1); GNOME 50 + `mutter-anland` 50.1 (built-in GNOME Shell Xwayland); legacy `niri-anland` 26.4.0 optional |
| Runtime / Display | Droidspaces v7.4.0 (compatible with v7.2.0+ and v7.6.0); Anland `5.19 compat` 120 Hz zero-copy presentation |
| Graphics stack | Mesa `main@cf5d55b6f4` + 7 XRING O1 MIT patches (`patches-kbase-20261218/`, including the v1.2.9 `0007` defensive tile-range-fault hardening; former `0007`/`0008` merged upstream and retired; includes `dimensity-9300-fullstack`, bundling Native Panfrost GL 4.6 and PanVK Vulkan 1.4); desktop defaults to `GPU_STACK=panfrost` (unified `/opt/u2604-panvk`, `MESA_LOADER_DRIVER_OVERRIDE=panfrost` + `GALLIUM_DRIVER=panfrost` + `GSK_RENDERER=gl`), with `u2604-gpu-stack panvk` / `panvk-run` as instant PanVK+Zink fallback; `xwayland-kbase` v1.2.0 + 2 audit-hardening patches |
| VA-API video | Pure userspace VA-API 1.23 driver: T74/T86 hardware decode (H.264/HEVC/VP9 zero-copy) + T86 Part 4 hardware encode (host `u2604-vencd`, Android 17 CQP `quality` fix, H.264/HEVC); OBS goes through `u2604-obs`/`obs` wrappers that inject the `renderD128→card0` shim and `LIBVA_DRIVER_NAME=u2604` |
| Wine / Steam | Hangover 11.16, Box64 v0.4.5, Wine 11.23, DXVK 2.7.1 (`arm64ec` / `x32` / `x64`); native ARM64 Steam online installer |
| RAM / Panel | 15.9 GB RAM + 8 GB swapfile + 16 GB zram (lzo-rle); T17 container memory guardrails: `memory_limit=8589934592` (8 GiB hard cap) + host `memory.high=6442450944` (6 GiB soft cap); 3200×2136 @ 120 Hz |

## Key Highlights (v1.2.9)

- **v1.2.9 · Native Panfrost GL 4.6 default desktop and OpenGL routing**: `etc/ubuntu2604-desktop.conf` now defaults to `GPU_STACK=panfrost`; `ubuntu2604-desktop-session` prefers the unified `/opt/u2604-panvk` prefix (automatic `/opt/u2604-panfrost-exp` fallback) and exports `GALLIUM_DRIVER=panfrost` + `MESA_LOADER_DRIVER_OVERRIDE=panfrost` + `GSK_RENDERER=gl` (so GTK 4.22 uses Native Panfrost GL 4.6 instead of PanVK Vulkan); `/usr/bin/Xwayland` auto-enables glamor for both `panvk` and `panfrost`; Wine/Box64/Steam (`wine-mali`, `wine64-box`, `wine-u2604`, `steam-panvk`, `u2604-install-steam`) route OpenGL to Native Panfrost GL 4.6 while DXVK/Vulkan, Chromium, and Electron stay on PanVK Vulkan 1.4. On-device `glxinfo`/OBS report `OpenGL 4.6 (Core Profile) Mesa 26.3.0-devel` (Panfrost adapter) with 0 `llvmpipe`/`swrast`; `u2604-gpu-stack panvk` / `panvk-run` remain an instant fallback. Portrait `2136×3200` still hits a black screen because Android `com.anland.consumer` allocates `stride=8544` (not 64 B aligned); see [`docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.en.md`](docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.en.md) (landscape `3200×2136` is fine, or switch back to `panvk`).
- **v1.2.9 · T86 Part 4 VA-API hardware encode + OBS VA-API wrapper**: the host adds `u2604-vencd` (lifecycle-managed by `u2604-host-gate.sh`, `u2604-venc` protocol + `AMediaCodec` `c2.xring.{avc,hevc}.encoder`) and fixes Android 17 Codec2 CQ/CQP rejecting `bitrate-mode=0` without `quality` while `video-qp-average` is only an output key (`quality=clamp(2*(51-QP),0,100)`); the container updates `u2604_drv_video.so` (`VAEntrypointEncSlice` + HEVC surface dimensions) and adds `/usr/local/bin/u2604-obs` + `/usr/local/bin/obs` wrappers (auto `LD_PRELOAD=/usr/lib/aarch64-linux-gnu/libu2604_dri_render.so` redirecting `renderD128` to `card0`, exporting `LIBVA_DRIVER_NAME=u2604`). On-device `ffmpeg` CQP: `h264_vaapi -qp 24/40` produced exact QP 24/40 with decode-back PSNR **49.79/36.68 dB**; `hevc_vaapi -qp 24/40` PSNR **49.36/36.99 dB**; OBS Studio 32.1.0 through `u2604-obs` on Native Panfrost GL 4.6 recorded H.264 1280×720@30 **239 frames / 313 kbps** and HEVC **120 frames / 325 kbps**, with live `u2604-vencd` handling the encode session and 0 `TILE_RANGE_FAULT`/`CS_FAULT` in `dmesg`.
- **v1.2.9 · T17 container memory soft guardrail**: `container.config.template` and `create-ubuntu2604.sh` write raw-byte `memory_limit=8589934592` (the Droidspaces v7.6.0 config parser only accepts raw bytes; `memory_limit=8G` is ignored with a warning), and `u2604-host-gate.sh` writes `6442450944` (6 GiB) to `/sys/fs/cgroup/droidspaces/ubuntu2604/memory.high` when the container starts, triggering reclaim before the hard cap; opt out with the `no-memcg-high` sentinel or `U2604_MEMCG_HIGH=0`. On device: `memory.max=8589934592`, `memory.high=6442450944`, 0 OOM events.
- **v1.2.9 · Mesa `0007` defensive hardening patch**: `container/panvk/patches-kbase-20261218/0007-panfrost-defensive-tile-range-fault-hardening.patch` hardens `panfrost_batch_union_scissor()`, `panfrost_batch_to_fb_info()`, `emit_fragment_job()`, and `panfrost_draw_fullscreen()` for release/NDEBUG builds so empty/inverted batch bounds or `KHR_partial_update` damage areas cannot program `BBOX_MIN > BBOX_MAX` and raise `TILE_RANGE_FAULT` (`CS_FAULT 0x59`); the v1.2.9 payload keeps the existing 6-patch Mesa binaries and mirrors the patch for future rebuilds.
- **v1.2.9 · Host one-click module and non-destructive in-place upgrade**: `u2604-host-oneclick-1.2.9.zip` (`u2604_mali_host` `version=v1.2.9` / `versionCode=1290`, adds `persist/u2604-vencd`, refreshes `u2604-host-gate.sh`/`customize.sh`/`service.sh`); the container bundle `u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.9.tar.xz` + `u2604-upgrade-to-v129.sh` upgrades `v1.1.0`–`v1.2.8` in place (atomic replacement of `u2604_drv_video.so`, both `libu2604_dri_render.so` paths, `/usr/bin/Xwayland`, `u2604-obs`/`obs`, and all GPU wrapper scripts; safely migrates `/etc/ubuntu2604-desktop.conf` to `GPU_STACK=panfrost` while preserving the user's `DESKTOP_SESSION`, and `--rollback` restores everything byte-for-byte).

- **Zero-idle host lifecycle gate `u2604-host-gate.sh`**: when the container is stopped only the gate stays resident (zero-fork builtin probe every 3 s on the pidfile + `/proc/<pid>`), leaving zero uinput remnants; on container start it brings all daemons up in order within ~3 s, and on stop it retires them after two confirmed down polls via exact pidfile + cmdline checks; an `always-on` sentinel restores legacy always-on mode.
- **Performance trim `u2604-perf-trim.sh`**: reversible, snapshot-backed RAM/CPU/GPU trim; 10 s idle on-device sampling shows PSS **816.16 → 451.88 MiB (-44.6%)**, idle CPU **89.49% → 2.50% (-97.2%)**, wakeups **-93.0%**, while keeping Polkit/sudo, PipeWire 48 kHz, input bridges and USB passthrough; paired with the read-only profiler `u2604-perf-profile.sh`.
- **120 Hz foreground auto-lock + v3.3 low-latency boost + T57–T62 scheduling/memory tuning**: `u2604-fps-lock.sh` locks the internal panel to 120 Hz via reversible SurfaceFlinger transaction `1035`, and `u2604-powersave-watch.sh` locks only while the screen is on and Anland is foreground, unlocking immediately on background/screen-off/stop to restore LTPO; this eliminates the `MI-SF` 60↔120 Hz periodic flicker on device with **0.200%** screen-off idle CPU. `u2604-gpufreq-boostd` v3.3 uses a 70 ms foreground IDLE poll, low-frequency fast-path, staged DDR/L3 boost and soft shell thermal step-down while keeping the fail-closed SoC ≥75 °C / battery ≥41 °C hysteresis guards and `--root` PC tests; T57 foreground `top-app` cpuset/cpuctl + Mali priority, T60 `perf-trim` 1 MiB malloc threshold + 2G shader cache, T61 container-scoped THP/swappiness/compaction, and T62 800 ms focus polling + shared `focus.cache`; the container session and `panvk-run` / `panfrost-run` disable MTK-only PanVK powerd probing by default.
- **3-finger touchpad overhaul + tablet UX polish**: the host grabber and container bridge use private probe fds with raw MT slot centroids and geometry-derived gesture units (removing the libinput finger-switch timeout and old 5.24× over-sensitivity), fixing shared-fd `EVIOCGKEY` key drops that killed 1/2-finger motion/click/scroll; Stop→Start adds bounded ≤300 ms neutral-state gates, pre-handoff drain, ordered absinfo resolution restore, and stale-socket/`gpufreq-boost.stopping` cleanup. `snappy-swipe@u2604` extension/schema defaults are now `settle-ms=300`, `enable-animations=true` (≈300 ms ease-out-cubic matching the x86 GNOME 50 pace); `u2604-perf-trim.sh` keeps animations by default (opt out with `--disable-animations`); `u2604-tablet-ux-polish.sh` aggregates Xiaomi Pad 5/6/6S Pro/7/8 Pro community Ubuntu experience (grayscale fonts, Chromium `--disable-lcd-text`, touchpad/animation config reconciliation, dconf/bookmarks), fully reversible.
- **Physical Caps Lock LED bidirectional sync (`/dev/nanodev0`)**: `u2604-kbd-grabd` sends the HyperOS-verified 66-byte Nanosic I2C frame (OFF `FC 62` / ON `FD 63`) for the Xiaomi Keyboard (strict HID `0006:15d9:00a3` guard), and inherits Caps Lock bidirectionally between HyperOS and Ubuntu on focus transitions (one on-demand `KEY_CAPSLOCK` writeback on exit while preserving Ubuntu-state LED; `dumpsys input` MetaState `0x00100000` read on entry with `SYNC_CAPSLOCK` to the container); the new `capslock-led@u2604` GNOME extension relays GNOME's true Caps Lock state through `u2604-kbd-bridge`.
- **KSU SELinux rule-ordering fix**: `u2604_mali_host/post-fs-data.sh` (0755) re-applies the module's `sepolicy.rule` after all KernelSU module policies load, guaranteeing `allow untrusted_app_34 droidspacesd fd use` and eliminating the Codex-input dock/top-bar black flicker caused by dropped Anland `sync_file` fences.
- **Zero-flash mitigation for Xiaomi `ftun.ko` (`XR_AP_PANIC`, device-verified for permanent KSU & locked-BL temp-root)**: `u2604-ftun-guard.sh` (fixed for BusyBox `ASH_STANDALONE=1` single-arg `readlink`) runs from `post-fs-data.sh` (permanent KSU pre-boot) and **synchronously** at the top of `service.sh` (locked-BL temporary root) behind a strict 6-point fail-closed gate: it unloads `ftun.ko` only when `unique_netns=1`, `net_namespace` slab is `0/0`, all 7 `/proc/net/ftun_stat` counters are `0`, `refcnt=0`, `holders/` is empty, and zero containers are running. On locked-BL temp-root, simply activate temp-root (running `service.sh`) **before** starting any container/dynamic `netns` (verified on-device at `uptime 148.64s` with `slab=0/0`, `unique_netns=1`, `ftun_stat=all0`); if a dynamic `netns` already existed, the guard safely refuses hot-unload (`REFUSED`) and Layer 2 (`u2604-ftun-netns-guard`) suppresses all 9 `PrivateNetwork=yes/true` churns in `ubuntu2604` (zero writes when `ftun.ko` is already unloaded). A standalone universal KSU module `xring-o1-ftun-fix-ksu-v1.0.zip` is also provided for any XRING O1 device and container distro.
- **New Mesa baseline `main@1d45bee2`**: 9 of the 12 `kbase-20261208` patches are now upstream, so the new baseline needs only 3 MIT patches; offscreen Zink `glmark2-es2-wayland` **3,082 → 10,685 (+246.7%, 3.47×)**, `vkmark` +3.2%; PanVK and Native Panfrost install into isolated prefixes `/opt/u2604-panvk` and `/opt/u2604-panfrost-exp`.
- **Droidspaces v7.6.0 compatibility**: read-only preflights `u2604-v760-host-preflight.sh` / `u2604-v760-preflight.sh`, idempotent migration `u2604-v760-compat-migrate.sh` (keeps `unprivileged=0`, fixes `bind_mounts`/placeholders, warns about the PulseAudio module lock); if upstream Issue #438 breaks `rootfs_jail.sh` imports, use `create-ubuntu2604.sh` or the manual CLI path; `idmapped_binds` is an optional 36th probe (showing 0 on the LKM route is normal).
- **Electron / Xwayland hardening**: `u2604-electron-run` injects the verified pure ANGLE → Vulkan → PanVK path (`U2604_ELECTRON_SAFE=1`, `--print-command`, safe `.desktop` wrap/rollback); `u2604-gpu-diag` produces a redacted diagnostic bundle with new `--tips` cheat sheet plus file-capabilities / `LD_LIBRARY_PATH` risk checks; `xwayland-kbase` hardening fixes `CloseScreen` teardown and AFBC pitch bounds and defaults to the copy path (`XWL_KBASE_NO_FLIP=1`; set `XWL_KBASE_ALLOW_FLIP=1` to test flip).
- **Full desktop and peripheral stack**: 120 Hz GNOME 50 + `mutter-anland`, magnetic keyboard Fn/Fx and F4 screenshot, T19-FS fullscreen-only touchpad grab with 3-finger gestures, T20 PipeWire 48 kHz low latency, T22 screen-off downclock within 1 s (GPU capped at 441.6 MHz), external DP high-refresh and built-in panel unlock guide, T26 on-tablet `.ko` builds and peripheral passthrough, T28 China mirrors/Public DNS presets.

## Quick Start

**Step 1 · Pick the kernel route and install client apps**

- **Route A (recommended, locked BL / zero partition flashing)**: install [`v1.3.2-antibrick`](https://github.com/PECABOO/XringO1-Droidspaces-LKM/releases/tag/v1.3.2-antibrick) (enhanced tier, real `USER_NS`/`bwrap`, `droidspaces check` 36/36) from [`PECABOO/XringO1-Droidspaces-LKM`](https://github.com/PECABOO/XringO1-Droidspaces-LKM) in KernelSU; see [`docs/no-flash-boot-lkm-guide.md`](docs/no-flash-boot-lkm-guide.md).
- **Route B (unlocked BL)**: download `boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img` from the [`v1.2.1` Release](https://github.com/PECABOO/Droidspaces-Xring-O1/releases/tag/v1.2.1); back up stock `boot_b`, verify SHA256, then flash `boot`; keep the `init_boot` KernelSU LKM untouched.
- Install **Droidspaces App v7.4.0+** (v7.6.0 compatible) and the **Anland 5.19 compat** package `anland-consumer-compat-5.19.apk`, and whitelist `com.droidspaces.app` / `com.anland.consumer` from HyperOS battery optimization.

```bash
# Route B: back up stock boot_b first (your rollback lifeline)
adb shell su -c 'dd if=/dev/block/by-name/boot_b of=/sdcard/boot_b.stock.img' && adb pull /sdcard/boot_b.stock.img
# Verify image SHA256 (expected b816785a...9157e), then flash boot / boot_b for your slot
sha256sum boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img
fastboot flash boot boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img && fastboot reboot
uname -r   # expected: 6.18.21-android17-5-g284297031c53-abogki553682993-4k
```

**Step 2 · Install the host module and import the container**

- **Fresh install**: the full baseline rootfs image remains the **`v1.2.6`** Release (no rootfs repack): download the baseline rootfs image, `container.config.template`, and `SHA256SUMS` from that Release and verify them; then from the [`v1.2.9` Release](https://github.com/PECABOO/Droidspaces-Xring-O1/releases/tag/v1.2.9) take the latest host module `u2604-host-oneclick-1.2.9.zip` (with `u2604-vencd` hardware encode bridge, T17 memcg soft guard, and updated `u2604-host-gate.sh`/`customize.sh`/`service.sh`) and the container bundle `u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.9.tar.xz`; install the host module in KernelSU and reboot (the repo `module.prop` is `v1.2.9` / `versionCode=1290`), then run `u2604-upgrade-to-v129.sh --apply` inside the container per the existing-user step below.
- **Existing `v1.1.0` / `v1.2.0` / `v1.2.1` / `v1.2.2` / `v1.2.3` / `v1.2.4` / `v1.2.5` / `v1.2.6` / `v1.2.7` / `v1.2.8` users**: extract `u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.9.tar.xz` and run `sudo bash u2604-upgrade-to-v129.sh --dry-run` / `--apply` for a non-destructive in-place upgrade (no rootfs re-download, no partition flashing; atomically updates `u2604_drv_video.so`, both `libu2604_dri_render.so` paths, `/usr/bin/Xwayland`, `u2604-obs`/`obs`, and all Native Panfrost default-routing scripts; safely migrates `etc/ubuntu2604-desktop.conf` from `GPU_STACK=panvk` to `panfrost` while preserving the user's `DESKTOP_SESSION`, with byte-exact `--rollback`; full guide: [`container/upgrade/README-UPGRADE.en.md`](container/upgrade/README-UPGRADE.en.md)). If you only want the random-reboot fix, the universal `xring-o1-ftun-fix-ksu-v1.0.zip` KernelSU module can be installed on its own.
- Import the full baseline rootfs image from the `v1.2.6` Release via Droidspaces App **Import rootfs** (**manually increase the Sparse Image size from the default `8 GB` to ≥ 16 GB — `64 GB` recommended**; the extracted rootfs is ~9.7 GiB so the default 8 GB fails with `tar: write error: No space left on device`, while sparse images only consume actually written blocks), then apply `container.config.template` (keep `unprivileged=0` and set `memory_limit=8589934592`); manual CLI import and de-identification details are in [`docs/README-IMPORT.md`](docs/README-IMPORT.md).

```bash
sha256sum -c SHA256SUMS
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-host-preflight.sh'
```

**Step 3 · Boot the desktop and run preflight/optimization**

Start `ubuntu2604` in Droidspaces App and open Anland App to enter the **120 Hz GNOME 50 + Native Panfrost GL 4.6** default desktop (`GPU_STACK=panfrost`; if you hit portrait or app compatibility issues inside the container, run `sudo u2604-gpu-stack panvk` to switch back to PanVK+Zink and restart the desktop session).

```bash
droidspaces --name=ubuntu2604 run -- u2604-gpu-stack status
droidspaces --name=ubuntu2604 run -- sh /usr/local/bin/u2604-v760-preflight.sh
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-compat-migrate.sh --dry-run'   # when upgrading to v7.6.0
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-compat-migrate.sh --apply'
droidspaces --name=ubuntu2604 run -- sudo /usr/local/bin/u2604-perf-profile.sh --label before --sample-sec 10
droidspaces --name=ubuntu2604 run -- sudo /usr/local/bin/u2604-perf-trim.sh --dry-run
droidspaces --name=ubuntu2604 run -- sudo /usr/local/bin/u2604-perf-trim.sh --apply --restart-desktop
droidspaces --name=ubuntu2604 run -- runuser -u ubuntu -- u2604-electron-run --print-command /path/to/app
droidspaces --name=ubuntu2604 run -- u2604-gpu-diag -o /tmp/u2604-gpu-diag.tar.gz
droidspaces --name=ubuntu2604 run -- u2604-gpu-diag --tips
su -c 'sh /data/adb/u2604-mali-host/u2604-fps-lock.sh status'
```

## Reproduce and Roll Back

Full steps live in [`kernel/README.md`](kernel/README.md), [`host/README.md`](host/README.md), [`container/README.md`](container/README.md), and [`repro/README.md`](repro/README.md); key commands:

```bash
# Kernel (unlocked-BL route; apply the kABI patch, run CI, pass the CRC/BTF/config gate)
git clone https://github.com/shu0011/dijun-kernel-ci && cd dijun-kernel-ci && git checkout 298abc34
git apply /path/to/repo/kernel/patches/001.GKI-6.12-or-above-fix_sysvipc_kabi.patch
python3 /path/to/repo/kernel/verify-kernel-artifact.py ci-out/noksu-ds/out --variant noksu-ds --stock-dir stock
/path/to/repo/kernel/repack-boot.sh --stock boot_b.stock.img --kernel ci-out/noksu-ds/out/Image --out new-boot.img \
  --expect-sha256 721e206940f962c3cb9c04dacd06100943801462251be8da62618ee315f8bb39
# Install host and container from source (stage dirs: host/README.md and docs/README-IMPORT.md)
sh host/install-droidspaces.sh --stage /data/local/tmp/ds-install --anland-apk /data/local/tmp/ds-install/anland-consumer-compat-5.19.apk
sh host/create-ubuntu2604.sh --stage /data/local/tmp/ds-u2604-stage --name ubuntu2604 --size-gb 64
droidspaces -n ubuntu2604 run -- bash /opt/mb-sock/setup-mali-stack.sh --stage /opt/mb-sock
droidspaces -n ubuntu2604 run -- bash /opt/mb-sock/setup-wine-dxvk.sh --stage /opt/mb-sock
HODLL=wowbox64.dll wine-mali 'Z:\tmp\dxvk_probe_x86.exe'   # 32-bit D3D11 hardware probe
wine64-box 'Z:\tmp\dxvk_probe_x64.exe'                      # 64-bit D3D11 hardware probe
sudo bash container/steam/deploy-steam-installer.sh && u2604-install-steam
bash repro/dmabuf-test/run.sh && python3 repro/panvk/kbase-ioctl-fix.py <so> --check
# Kernel rollback (Route B): fastboot flash boot_b boot_b.stock.img && fastboot reboot
```

## Repository Layout Index

```text
.
├── README.md / README.en.md        # Chinese primary doc / English mirror
├── LICENSES.md / ACKNOWLEDGEMENTS.md / DISCLAIMER.md / LICENSE
├── kernel/                         # Unlocked-BL kernel route: kABI patch, CRC gate, repack
├── host/                           # Host install, container builder, snapshots, KSU module v1.2.9, v7.6 compat
├── container/                      # GPU/Mesa, mutter-anland, xwayland, input, powersave, perf-trim, Wine, Steam
├── docs/                           # Reports, import/LKM guides, known issues, maintainer guide, guides/
├── repro/                          # dma-buf and PanVK reproduction experiments
└── scripts/verify-repo.sh          # PC-side 5-check offline gate (shellcheck/links/whitespace/privacy/patch)
```

| Document | Purpose |
|---|---|
| [`docs/README-IMPORT.md`](docs/README-IMPORT.md) | One-click/CLI rootfs import, default credentials, de-identification and licenses |
| [`docs/no-flash-boot-lkm-guide.md`](docs/no-flash-boot-lkm-guide.md) | No-flash-`boot` LKM dual-tier comparison, SHA-256 and maintenance |
| [`docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.en.md`](docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.en.md) | Electron / v7.6.0 / kg5-kg6 / host-gate troubleshooting ([中文](docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.md)) |
| [`docs/MAINTAINER-GUIDE.md`](docs/MAINTAINER-GUIDE.md) | Maintainer onboarding: dual-repo map, redlines, builds and roadmap |
| [`docs/README.md`](docs/README.md) | Technical docs index and upstream commit map |
| [`container/perf-trim/README.md`](container/perf-trim/README.md) · [`container/panvk/README.md`](container/panvk/README.md) · [`container/xwayland/README.md`](container/xwayland/README.md) | Perf trim / Mesa new baseline / Xwayland hardening |
| [`docs/guides/EXTERNAL-DP-DISPLAY-GUIDE.md`](docs/guides/EXTERNAL-DP-DISPLAY-GUIDE.md) · [`container/tablet-ux/README.md`](container/tablet-ux/README.md) | External DP high-refresh timings, built-in panel unlock prop and `u2604-fps-lock.sh`; tablet UX polish script and rollback |

## Credits

This project stands on the public work below. Undeclared-license repositories are referenced for ideas or interfaces only, with no code copied. Full list and per-path license map: [`ACKNOWLEDGEMENTS.md`](ACKNOWLEDGEMENTS.md) and [`LICENSES.md`](LICENSES.md).

| Area | Project (license) | Role here |
|---|---|---|
| Container / Kernel | [ravindu644/Droidspaces-OSS](https://github.com/ravindu644/Droidspaces-OSS) (GPL-3.0) · [tiann/KernelSU](https://github.com/tiann/KernelSU) (GPL-2.0/3.0) · [PECABOO/XringO1-Droidspaces-LKM](https://github.com/PECABOO/XringO1-Droidspaces-LKM) (GPL-2.0, co-maintained with `@ayyy7128`) · [Shikochin/Droidspaces-LKM](https://github.com/Shikochin/Droidspaces-LKM) (GPL-2.0) · [misaka5202/droidspaces-lkm](https://github.com/misaka5202/droidspaces-lkm) (GPL-2.0 files/ideas reference only) · [shu0011/dijun-kernel-ci](https://github.com/shu0011/dijun-kernel-ci) (undeclared, reference only) · [torvalds/linux](https://github.com/torvalds/linux) (GPL-2.0-only) | Container runtime, GKI kABI patch, `init_boot` KernelSU, no-flash-`boot` dual-tier LKM, 6.18 LKM blueprint and kernel upstream |
| Graphics / Desktop | [Alhkxsj/mesa](https://github.com/Alhkxsj/mesa) (MIT) · [mesa3d/mesa](https://gitlab.freedesktop.org/mesa/mesa) (MIT) · [PECABOO/mesa-panvk-xring-o1](https://github.com/PECABOO/mesa-panvk-xring-o1) (MIT) · [eMoonT/xwayland-kbase](https://github.com/eMoonT/xwayland-kbase) (MIT) · [xorg/xserver](https://gitlab.freedesktop.org/xorg/xserver) (MIT) · [SuperTurtleDev/anland](https://github.com/SuperTurtleDev/anland) (GPL-3.0) · [GNOME/mutter](https://gitlab.gnome.org/GNOME/mutter) (GPL-2.0-or-later) · [Ubuntu](https://ubuntu.com) · [GNOME](https://www.gnome.org) · [PipeWire](https://pipewire.org) / [WirePlumber](https://pipewire.pages.freedesktop.org/wireplumber/) · [collegeming/xring-o3-droidspaces-package](https://github.com/collegeming/xring-o3-droidspaces-package) (undeclared, 5.19 compat APK/layout referenced only) | Mesa `kbase`/PanVK/Zink, Xwayland DRI3 passthrough and hardening, Anland presentation, GNOME 50 desktop and 48 kHz audio |
| Compatibility / Gaming | [ptitSeb/box64](https://github.com/ptitSeb/box64) (MIT) · [doitsujin/dxvk](https://github.com/doitsujin/dxvk) (Zlib) · [AndreRH/hangover](https://github.com/AndreRH/hangover) (LGPL-2.1) · [WineHQ](https://www.winehq.org) (LGPL-2.1+) · [FEX-Emu/FEX](https://github.com/FEX-Emu/FEX) (MIT) · [osm0sis/AnyKernel3](https://github.com/osm0sis/AnyKernel3) (see upstream) · MaliBridge (O3 package, historical optional) | 3-arch Wine/D3D11, Box64 v0.4.5, Steam compatibility layer and legacy packaging template |
| XRING O1 ecosystem research / insights | [zhentouzz/Xring-144Hz-Unlock](https://github.com/zhentouzz/Xring-144Hz-Unlock) (MIT) · [liang1228/Midex](https://github.com/liang1228/Midex) (MIT) · [liang1228/UniXNU-xring-o1-common](https://github.com/liang1228/UniXNU-xring-o1-common) (BSD-2-Clause-Patent) · [UniOHOS/gki-sdk](https://github.com/UniOHOS/gki-sdk) (MIT, Apache-2.0 scripts included) · [Hi-Jiajun/xiaomi-dijun-devicetree](https://github.com/Hi-Jiajun/xiaomi-dijun-devicetree) (GPL-2.0-only, MIT scripts) · [nasister/MaliShim](https://github.com/nasister/MaliShim) (no license, ideas only) · [MrClone22/PanVK-Mali](https://github.com/MrClone22/PanVK-Mali) (no license, troubleshooting reference only) · [JimVulkan/mali-panvk](https://github.com/JimVulkan/mali-panvk) (MIT) · [LyraVoid/FinaSU](https://github.com/LyraVoid/FinaSU) (GPL-3.0) · [YaLTeR/niri](https://github.com/YaLTeR/niri) / [Supreeeme/xwayland-satellite](https://github.com/Supreeeme/xwayland-satellite) / [Smithay/Smithay](https://github.com/Smithay/Smithay) (GPL-3.0 / MPL-2.0 / MIT) | High-refresh/EDID/HWC watchdog, external desktop/touchpad, XRING O1 GPU/thermal/OPP/DPU device tree, GKI 6.18 ELF/kCFI/CRC gate, Mali-G925 geometry/troubleshooting insights and legacy `niri-anland` |
| Xiaomi tablet Linux community | [Huabin1010/dagu-mainline-linux](https://github.com/Huabin1010/dagu-mainline-linux) (GPL-2.0) · [yzddmr6/xiaomipad-6pro-mainline](https://github.com/yzddmr6/xiaomipad-6pro-mainline) (MIT) · [yzddmr6/xiaomipad-8pro-mainline](https://github.com/yzddmr6/xiaomipad-8pro-mainline) (MIT) · [yzddmr6/linux-sm8750](https://github.com/yzddmr6/linux-sm8750) (GPL-2.0) · [map220v/sm8550-mainline](https://github.com/map220v/sm8550-mainline) / [map220v/sm8150-mainline](https://github.com/map220v/sm8150-mainline) (GPL-2.0) | Pad 5/6/6S Pro/7/8 Pro grayscale fonts, Chromium, touchpad udev/OSK and Nanosic keyboard/touchpad facts; full list in [`ACKNOWLEDGEMENTS.md`](ACKNOWLEDGEMENTS.md) |

> Note: [`lfdevs/termux-va`](https://github.com/lfdevs/termux-va) (GPL-3.0) was evaluated on device during Wave B and **not adopted**; it is neither shipped nor enabled.

## License

- Original repository code, scripts, and docs: **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** — a source-available MIT-style license excluding Anthropic / Claude and its affiliates (see [`LICENSE`](LICENSE)).
- Third-party patches and copyleft-derived components retain their upstream licenses: kernel patch (sysvipc kABI) `GPL-3.0-only`, mutter patches `GPL-2.0-or-later`, Mesa/Xwayland patches `MIT`, `host/frametime-observer/**` and `container/gnome-extensions/**` `GPL-3.0` (GNOME Shell JS extensions importing GNOME Shell internal GPL-2.0+ modules/APIs retain GPL compatibility), xwayland-satellite-related `MPL-2.0`; see [`LICENSES.md`](LICENSES.md) for the per-path map.
- Full disclaimer: [`DISCLAIMER.md`](DISCLAIMER.md). Issues and PRs welcome; please include `uname -r`, `droidspaces version`, and `kernel/verify-kernel-artifact.py` output.
