<!-- SPDX-License-Identifier: LicenseRef-MITNC-1.0 -->
# ubuntu2604 Non-Destructive In-Place Upgrade Guide (v1.1.0 / v1.2.0 / v1.2.1 / v1.2.2 / v1.2.3 / v1.2.4 / v1.2.5 / v1.2.8 → v1.2.8)

> **🌐 [中文版](README-UPGRADE.md)**

This package upgrades an existing Ubuntu 26.04 XRING O1 `ubuntu2604` container **in place and non-destructively** to `v1.2.8`, supporting `v1.1.0`, `v1.2.0`, `v1.2.1`, `v1.2.2`, `v1.2.3`, `v1.2.4`, `v1.2.5`, and `v1.2.6` as the starting version. **No rootfs reinstall, no ADB, and no changes or deletion of `/home/ubuntu` user data, account passwords, hostname, machine-id, or user-installed APT/Flatpak/Snap packages.**

New in `v1.2.8` (all `v1.2.6` features preserved):

- **Host module `v1.2.8` (`versionCode=1280`)**: `u2604-touchpad-grabd` cold-start 60 s → 2 s fast grab (immediate fallback to cached full scan on 64-PID tail miss); `u2604-vpn-sync.sh` T79-VPN hardening (add-before-delete rule updates, preemption warnings, optional `U2604_VPN_KILLSWITCH=1` kill-switch disabled by default).
- **X11 Electron cold-start auto HiDPI scaling**: `/usr/local/bin/u2604-electron-run` injects `--force-device-scale-factor=<scale>` when `--gpu-compositing` is used without an explicit `--ozone-platform` / `--force-device-scale-factor` (`U2604_ELECTRON_NO_SCALE=1` and `U2604_ELECTRON_SCALE_FACTOR` supported).
- **Touchpad bridge priority**: `u2604-touchpad-bridge.service` raised from `Nice=-5` to `Nice=-10`.
- **Mutter-Anland 9 patches & PanVK `main@cf5d55b6f4` (6 patches)**: guarded replacement of `libmutter-18.so.0.0.0` (patch #8 X11 CSD HiDPI moveresize fallback, patch #9 Anland reconnect exponential backoff); atomic `/opt/u2604-panvk/` swap upgraded to `Alhkxsj/mesa main@cf5d55b6f4` + 6 rebased MIT patches (former `0007`/`0008` merged upstream and retired; includes `dimensity-9300-fullstack`, bundling PanVK+Zink GL 4.6 and Native Panfrost GL 4.6); updates `ubuntu2604-desktop-session`, `panvk-run`, and `panfrost-run` to keep PanVK+Zink default via `MESA_LOADER_DRIVER_OVERRIDE=zink` + `PANFROST_KBASE_GL_DEFAULT=zink`.

Key updates in `v1.2.6`: **T64 PanVK libraries, T59 dual mutter/clutter libraries, the T74 Phase 1/2 hardware-decode path, `gpufreq-boostd v3.4`, `u2604-frametime`, and Electron autowrap** (host `u2604-host-oneclick-1.2.8.zip` and container payload synchronized; preserves all `v1.2.5` T57–T62 optimizations, `v1.2.4` display-freeze hardening / `30-self-heal.conf` / cross-netns `refresh-display.sh`, `v1.2.3` security hardening, and the two-layer `ftun.ko` guard):

- **Host module (introduced in `v1.2.6`, preserved in `v1.2.8`)**: adds `u2604-vdecd` (T74 Phase 1 zero-copy DMA-BUF hardware-decode bridge, lifecycle-managed by `u2604-host-gate.sh`), `u2604-frametime` (T63 read-only Android 17 eBPF frametime observer), `u2604-sched-tune.sh` (XRING O1 foreground CPU scheduling tiers), and `u2604-vpn-sync.sh` (zero-idle event-driven VPN route sync); upgrades `u2604-gpufreq-boostd` to v3.4 (T67 XRING O1 120 Hz DVFS gains); adds T57 automatic user-app promotion to `u2604-powersave-watch.sh`; `customize.sh` / `service.sh` sync all new scripts and binaries to `/data/adb/u2604-mali-host/` with `0755` permissions.
- **T64 PanVK libraries**: replaces `/opt/u2604-panvk/lib/` with the `lib/` payload from `u2604-mesa-t64-exp.tar.zst` (resolve-only fragment, MSRTSS gate, and WLS guard patches) via the same-filesystem atomic `/opt/u2604-panvk` directory swap, preserving existing `libXxf86vm.so*` / `libxcb-glx.so*` symlinks; the old `lib` tree is copied to `/opt/u2604-panvk/backup/lib-pre-v128/`.
- **T59 `mutter-anland` 7th patch (both libraries installed)**: replaces `/usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0` (11/11 markers + `/usr/libexec/mutter-x11-frames`) and `/usr/lib/aarch64-linux-gnu/mutter-18/libmutter-clutter-18.so.0.0.0` (`clutter_stage_view_set_anland_partial_redraw_func` / `clutter_stage_view_adjust_anland_redraw_clip`); both old libraries are backed up under `/opt/u2604-panvk/backup/` (**never as `.bak` `.so` files in `/usr/lib/aarch64-linux-gnu/`**, so `ldconfig` cannot repoint `libmutter-18.so.0` to a backup), and `ldconfig` runs after installation.
- **T74 Phase 2 VA-API 1.23 driver**: installs `u2604_drv_video.so` into `/usr/lib/aarch64-linux-gnu/dri/` and `libu2604_dri_render.so` into `/usr/local/lib/`, plus `/etc/profile.d/u2604-vaapi.sh` (exports `LIBVA_DRIVER_NAME=u2604` when the driver is readable).
- **Electron wrapper & autowrap**: updates `/usr/local/bin/u2604-electron-run` (auto-injects the VA-API flags and `--render-node-override=/dev/dri/card0`; `U2604_ELECTRON_NO_VAAPI=1` falls back), adds `/usr/local/bin/u2604-electron-autowrap`, the APT `DPkg::Post-Invoke` hook `/etc/apt/apt.conf.d/99-u2604-electron-autowrap`, and system/user `systemd.path` watcher units (`.path` + `.service`).
- **Obsolete mount cleanup**: when `/home/ubuntu/sdcard` is already a symlink, the upgrader cleanly removes the obsolete `/etc/systemd/system/home-ubuntu-sdcard.mount` and its wants links, keeping backups for rollback.
- **Retains all `v1.2.5` / `v1.2.4` / `v1.2.3` fixes**: T57–T62 120 Hz scheduling/memory tuning, `u2604-kbd-grabd` `uid 1000` `SO_PEERCRED` hotfix, 6-patch `libmutter` plus `30-self-heal.conf` self-healing, cross-netns `refresh-display.sh`, host gate/daemon hardening, input bridges, and two-layer `ftun.ko` guard.

The upgrade takes 3 steps:

1. **Host:** cover-install `u2604-host-oneclick-1.2.8.zip` in KernelSU (or install the standalone universal `xring-o1-ftun-fix-ksu-v1.0.zip` if you do not use `u2604_mali_host` or run another container distro; optional: run `u2604-v760-compat-migrate.sh` when also upgrading to Droidspaces `v7.6.0`).
2. **Container:** copy `u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.8.tar.xz` into the container, extract it, run `--dry-run`, then `--apply`.
3. **Verify / roll back:** run `--status`; if needed, run `--rollback`.

---

New in `v1.2.8` (all `v1.2.7` / `v1.2.6` features preserved):

- **T81 Mutter/Clutter partial-redraw pacing**: `libmutter-18.so.0.0.0` and `mutter-18/libmutter-clutter-18.so.0.0.0` export `clutter_stage_view_queue_anland_empty_clip` so SDR `idle_keepalive_cb` stops invalidating `buffer_damage_valid[]` across slots; `ANLAND_PARTIAL_REDRAW=1` default preserved alongside the `3f02cc2` anti-flash keepalive guard.
- **T82 Wine/Box64**: `wine64-box` exports `BOX64`; `wineserver-box` resolves `BOX64` / `U2604_BOX64_BIN` / `/opt/u2604-box64-exp/bin/box64`.
- **T83 Loop queue tuning**: `u2604-loop-tune.sh` (`read_ahead_kb=512` + `lazytime`), wired into `u2604-host-gate.sh`, `customize.sh`, and `service.sh`.
- **T84 Headless GPU ABBA benchmark**: `/usr/local/bin/u2604-gpu-bench-ab.sh` with strict `MESA_LOADER_DRIVER_OVERRIDE` isolation.
- **T85 Frame-time-driven DVFS (`gpufreq-boostd v3.5` + `u2604-frametime`)**: 40-byte LE `AF_UNIX SOCK_DGRAM` telemetry, Fast-Up / Smooth-Down, stale-window bounce guard, and `--daemon --package` boot wait/reattach.
- **T86/T86-B VA-API decode**: NEON NV12 plane copy, skip `ENOTTY` `dma_buf_sync` on memfd, AV1 Annex A.3 fixes (off by default); HEVC 10-bit `P010` verified `PSNR=inf` on hardware but kept off by default (`U2604_VAAPI_ENABLE_P010=0`, `U2604_VAAPI_ENABLE_AV1=0`).
- **T87 Zero-fork 10-core cluster-isolation scheduler (`u2604-schedd`)**: dynamic XRING O1 `cpu_capacity` / `related_cpus` discovery (`eff=0-1`, `prime=8-9`, `rt=2-9`, `build=0-7`), 4-tier classification isolating builds off prime cores while preserving `3f02cc2` `oom_score_adj<=200` freeform visibility.
- **T89–T94 Host & container optimizations**: `powersave-watch` yields to live `u2604-schedd` and fixes Android `mksh` `st_size==0` procfs `read` truncation; zero-fork FIFO `wd_sleep` in `gpufreq-boost-watchdog.sh`; T90 `mm_tune` adds `page-cluster=0` / `stat_interval=10`; T91 `systemd-coredump` suppression & PSI/`/dev/shm`/zRAM telemetry; T92 `fps-lock.cache`; T93 `u2604-shader-cache-ctl.sh`; T94 dynamic Chromium `/dev/shm` guard.
- **Full baseline rootfs image**: fresh installs continue using the `v1.2.6` baseline rootfs image, then upgrade in place to `v1.2.8`.

## Step 1 — Host side (KernelSU)

1. In KernelSU Manager, open **Modules → Install** and cover-install:
   - `u2604-host-oneclick-1.2.8.zip` (`version=v1.2.8`, `versionCode=1280` inside the Release bundle; the repo `module.prop` is also `version=v1.2.8`, `versionCode=1280` — `versionCode` must increase monotonically)
   - The module contains all host daemons (`u2604-gpufreq-boostd` v3.4 [T58+T67], freshly built `u2604-vdecd` [T74 Phase 1], `u2604-frametime` [T63], `u2604-powersave-watch.sh` with T57 auto user-app promotion, `u2604-sched-tune.sh`, `u2604-vpn-sync.sh`, `u2604-kbd-grabd` uid 1000 hotfix, `u2604-touchpad-grabd`, `u2604-brightnessd`, T61 `u2604-host-gate.sh`), the hardened `persist/refresh-display.sh`, `post-fs-data.sh`, `service.sh` (running `u2604-ftun-guard.sh --unload` synchronously at the top), `persist/u2604-ftun-guard.sh`, `sepolicy.rule`, `system.prop`, `persist/u2604-v760-host-preflight.sh`, `persist/u2604-v760-compat-migrate.sh`, and supervisor scripts. Cover-installing keeps your existing container image and data intact.
   - **Supported root modes (verified on device)**:
     - **Permanent KSU**: `post-fs-data.sh` cleanly unloads `ftun.ko` before Android starts; `service.sh` sees `ALREADY_ABSENT` and no-ops.
     - **Locked-BL temporary root (fully supported)**: activate temp-root (so `service.sh` runs `--unload` synchronously) **before** starting any container or dynamic `netns`; if a dynamic `netns` already existed, the 6-gate guard safely refuses hot-unload (`REFUSED`) and Layer 2 (`u2604-ftun-netns-guard`) takes over automatically.
2. **Only if you plan to upgrade Droidspaces to `v7.6.0`**, run the bundled compatibility migration from a host root shell (for example KernelSU `su`). The script is also included at the top level of this archive:

```sh
# Preview every change; writes nothing
su -c 'sh /path/to/u2604-v760-compat-migrate.sh --dry-run'

# Apply (adds explicit unprivileged=0, repairs uuid/static_nat_ip placeholders,
# normalises bind_mounts and collapses duplicates; creates a timestamped backup)
su -c 'sh /path/to/u2604-v760-compat-migrate.sh --apply'

# Optional rollback
su -c 'sh /path/to/u2604-v760-compat-migrate.sh --rollback'
```

- The default config path is `/data/local/Droidspaces/Containers/ubuntu2604/container.config`; override with `--config <path>`.
- Keep `unprivileged=0` and `enable_pulseaudio=0` for the v1.2.x GPU/USB/Android-storage stack; do not convert the container to unprivileged mode.

---

## Step 2 — Container side (in-place upgrade)

Copy `u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.8.tar.xz` into `ubuntu2604` (for example, via a shared directory to `/tmp`) and run inside the container:

```sh
mkdir -p /tmp/u2604-upgrade
tar -xJf /path/to/u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.8.tar.xz -C /tmp/u2604-upgrade
cd /tmp/u2604-upgrade/u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.8

# 1) Auto-detect v1.1.0 / v1.2.0 / v1.2.1 / v1.2.2 / v1.2.3 / v1.2.4 / v1.2.5 / v1.2.6 and print the complete plan; writes nothing
sudo bash u2604-upgrade-to-v128.sh --dry-run

# 2) Apply (idempotent; a second run is a safe no-op and never clobbers backups)
sudo bash u2604-upgrade-to-v128.sh --apply
```

Optional flags:

- `--skip-perf-trim`: do not run `u2604-perf-trim.sh --apply` (applied by default, animations stay ON).
- `--skip-ux-polish`: do not run `u2604-tablet-ux-polish.sh --apply` (applied by default, `settle-ms=300`).
- `--root <dir>`: run against an offline rootfs directory (default `/` is the live container).

What the upgrader does:

- Cleanly stops the desktop session and `u2604-*` services via systemd (including `u2604-electron-autowrap.path`), then asserts through `/proc/[0-9]*/maps` that **no process still maps** `/opt/u2604-*` or `libmutter-18.so` (never uses `pkill -f`/`killall`, never copies over a live mapped `.so`); an EXIT trap restores the desktop session if the run aborts unexpectedly.
- Performs **same-filesystem `rename(2)` atomic directory swaps** for `/opt/u2604-panvk`, `/opt/u2604-panfrost-exp`, `/opt/u2604-xwayland-kbase`, and `/opt/u2604-box64-exp`: stages `<dir>.new.<pid>`, moves the old directory intact into `/var/backups/u2604-upgrade-pre-v128/opt/`, then renames the staged directory into place; failed or interrupted swaps are recovered automatically. The `/opt/u2604-panvk` swap brings in the T64 `lib/`, preserves existing `libXxf86vm.so*` / `libxcb-glx.so*` symlinks, and copies the old `lib/` tree to `/opt/u2604-panvk/backup/lib-pre-v128/`.
- Installs `/etc/systemd/system/desktop-session.service.d/30-self-heal.conf` (`0644 root:root`) with `Restart=always`, `RestartSec=3`, `StartLimitIntervalSec=60`, `StartLimitBurst=5`; any pre-existing drop-in is backed up and restored on rollback.
- Installs `/usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard` (`0755`, Layer 2 conditional generator).
- **Guarded T59 dual-library upgrade**: only when `dpkg-query` reports `mutter` `50.x` and the existing/payload SONAMEs match (`libmutter-18.so.0`, `libmutter-clutter-18.so.0`) does it replace `/usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0` and `/usr/lib/aarch64-linux-gnu/mutter-18/libmutter-clutter-18.so.0.0.0`; old libraries are backed up under `/opt/u2604-panvk/backup/libmutter-18.so.0.0.0.pre-v128` and `/opt/u2604-panvk/backup/libmutter-clutter-18.so.0.0.0.pre-v128`, never as `.bak` `.so` files in `/usr/lib/aarch64-linux-gnu/`; any legacy stray `.bak` library backup is moved under `/opt/u2604-panvk/backup/legacy/`. `ldconfig` runs after replacement. If a guard fails, it warns and leaves the target untouched.
- **T74 Phase 2 VA-API 1.23**: installs `/usr/lib/aarch64-linux-gnu/dri/u2604_drv_video.so`, `/usr/local/lib/libu2604_dri_render.so`, and `/etc/profile.d/u2604-vaapi.sh` (`0644`).
- **Electron wrapper updates**: installs the updated `/usr/local/bin/u2604-electron-run`, new `/usr/local/bin/u2604-electron-autowrap`, APT hook `/etc/apt/apt.conf.d/99-u2604-electron-autowrap`, system `/etc/systemd/system/u2604-electron-autowrap.path`/`.service`, and user `/home/ubuntu/.config/systemd/user/u2604-electron-autowrap.path`/`.service` (with the corresponding `.path` wants symlinks).
- **Obsolete mount cleanup**: when `/home/ubuntu/sdcard` is already a symlink, removes `/etc/systemd/system/home-ubuntu-sdcard.mount` and its wants references (backed up under the backup root); if `/home/ubuntu/sdcard` is still a regular directory, the unit is left untouched.
- Installs the v1.2.8 `/usr/local/bin/*`, `/usr/local/sbin/xring-card0.sh`, systemd units and drop-ins (including `u2604-touchpad-bridge.service` `Nice=-10`), PipeWire 48 kHz config, font/Chromium/touchpad/keyboard/dconf/udev/polkit configs, plus the updated `u2604-perf-trim.sh` (T60 1 MiB / 2G).
- **T60 auto-refresh of an existing `99-perf-trim.conf`**: preserves the existing `ANLAND_IDLE_KEEPALIVE_MS` value and rewrites the file to `MALLOC_TRIM_THRESHOLD_=1048576` and `MESA_SHADER_CACHE_MAX_SIZE=2G` (removing `131072` and `MALLOC_ARENA_MAX=2`), keeps the old file in the backup and restores it exactly on `--rollback`; when neither exists it creates nothing.
- Installs the u2604 GNOME Shell extensions found in the payload (`clock-left@u2604`, `snappy-swipe@u2604`, and `capslock-led@u2604`) under `/usr/share/gnome-shell/extensions/` and runs `glib-compile-schemas` + `dconf update`. If old copies of only those UUIDs exist in `/home/ubuntu/.local/share/gnome-shell/extensions/`, they are backed up as `.bak-pre-v128` and the system-wide copies take over; **every other user extension is preserved untouched**.
- Migrates legacy v1.1.0 `/opt/mali-stack` and `u2604-mali-bridge` units into the backup root. Obsolete systemd `USER_NS` exec-directory drop-ins are removed **only when a safe runtime `PIDFD_GET_USER_NAMESPACE` probe succeeds**; otherwise they are kept for older LKMs.
- Writes `/etc/u2604-release` (`VERSION=1.2.8`, `UPGRADED_FROM=...`, timestamp).
- Runs `systemctl daemon-reload` (which invokes `u2604-ftun-netns-guard`), `dconf update`, `fc-cache -f`, enables updated units (including `u2604-electron-autowrap.path`), and restarts `desktop-session.service` plus the `u2604-*` services.

### Data-preservation guarantees

- Never deletes, truncates or resets `/home/ubuntu` user files (Desktop, Documents, Downloads, Pictures, browser profiles, `.ssh`, code projects, unrelated `.config` files).
- Never touches `/etc/passwd`, `/etc/shadow`, `/etc/group`, `/etc/hostname` or `/etc/machine-id`, and never removes or alters user-installed APT/Flatpak/Snap packages.
- Every replaced system file, old `/opt` stack, old user extension, pre-existing `30-self-heal.conf`, pre-existing `99-perf-trim.conf`, removed `home-ubuntu-sdcard.mount` (when applicable), and old `libmutter`/clutter/old PanVK `lib` is kept under `/var/backups/u2604-upgrade-pre-v128/` and `/opt/u2604-panvk/backup/`.
- Both `--apply` and `--rollback` are safe to repeat.

---

## Step 3 — Verify and optional rollback

```sh
# Read-only status: detected version, /etc/u2604-release stamp, backup state
sudo bash u2604-upgrade-to-v128.sh --status
# Expected: Detected : v1.2.8; backup state=applied

# Optional: restore the exact pre-upgrade state (backup retained; repeatable)
sudo bash u2604-upgrade-to-v128.sh --rollback

# Re-check status after rollback
sudo bash u2604-upgrade-to-v128.sh --status
```

Rollback again stops services cleanly, verifies no live mapped `.so`, restores the old `/opt` stacks, files, user extensions, old `libmutter`/clutter, pre-existing `30-self-heal.conf`, pre-existing `99-perf-trim.conf`, removed `home-ubuntu-sdcard.mount`, and previous `/etc/u2604-release` in reverse order, and removes files/directories newly added by the upgrade (including `u2604-ftun-netns-guard`, the VA-API driver, `u2604-electron-autowrap`, and `systemd.path` units). The backup directory `/var/backups/u2604-upgrade-pre-v128/` is retained with state `rolled_back`, and `ldconfig` runs again.

> `tests/test-upgrader.sh` in this release archive (A-repo copy: `container/upgrade/test-upgrader.sh`) builds realistic v1.1.0, v1.2.0, v1.2.1, v1.2.2, v1.2.3, v1.2.4, v1.2.5, and v1.2.6 mock rootfs trees on a PC and verifies zero-write `--status`/`--dry-run`, full `--apply` (including T64 PanVK libs with symlink preservation, T59 `libmutter`/clutter dual libraries, T74 VA-API driver and profile.d, `u2604-electron-autowrap`/APT hook/systemd.path units, conditional `home-ubuntu-sdcard.mount` cleanup, and zero stray `.bak` `.so` files under `/usr/lib/aarch64-linux-gnu/`), idempotent second `--apply` without clobbering the backup, exact `--rollback`, and byte-identical sentinel user files/credentials. When running it directly from the A repo, extract the archive's `payload/` to `container/upgrade/payload/` first or point `U2604_UPGRADE_PAYLOAD=/path/to/payload` at it (`payload/` contains binary payloads and is not tracked in git).
