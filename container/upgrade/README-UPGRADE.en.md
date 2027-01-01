<!-- SPDX-License-Identifier: LicenseRef-MITNC-1.0 -->
# ubuntu2604 Non-Destructive In-Place Upgrade Guide (v1.1.0 / v1.2.0 / v1.2.1 / v1.2.2 / v1.2.3 / v1.2.4 / v1.2.5 / v1.2.6 / v1.2.7 / v1.2.8 → v1.2.9)

> **🌐 [中文版](README-UPGRADE.md)**

This package upgrades an existing Ubuntu 26.04 XRING O1 `ubuntu2604` container **in place and non-destructively** to `v1.2.9`, supporting `v1.1.0`, `v1.2.0`, `v1.2.1`, `v1.2.2`, `v1.2.3`, `v1.2.4`, `v1.2.5`, `v1.2.6`, `v1.2.7`, and `v1.2.8` as the starting version. **No rootfs reinstall, no ADB, and no changes or deletion of `/home/ubuntu` user data, account passwords, hostname, machine-id, or user-installed APT/Flatpak/Snap packages.**

New in `v1.2.9` (all `v1.2.8` and earlier features preserved):

- **Host module `v1.2.9` (`versionCode=1290`)**: adds `u2604-vencd` (T86 Part 4 VA-API hardware video encode bridge with the Android 17 CQ/CQP `quality` fix) wired into `u2604-host-gate.sh` (`venc.sock` cleanup and lifecycle management); `u2604-host-gate.sh` adds the **T17 container memory soft guardrail** (`memory.high=6442450944`, 6 GiB, non-fatal, opt out with `no-memcg-high` or `U2604_MEMCG_HIGH=0`); `customize.sh` / `service.sh` sync and verify `u2604-vencd`.
- **Native Panfrost GL 4.6 default desktop and OpenGL routing**: updates `ubuntu2604-desktop-session`, `u2604-gpu-stack`, `panfrost-run`, `panvk-run`, `u2604-gpu-diag`, `/usr/bin/Xwayland`, `wine-mali`, `wine64-box`, `wine-u2604`, `steam-panvk`, and `u2604-install-steam`; the desktop defaults to `GPU_STACK=panfrost`, prefers the unified `/opt/u2604-panvk` prefix (automatic `/opt/u2604-panfrost-exp` fallback), and exports `GALLIUM_DRIVER=panfrost` + `MESA_LOADER_DRIVER_OVERRIDE=panfrost` + `GSK_RENDERER=gl`; `/usr/bin/Xwayland` auto-enables glamor for both `panvk` and `panfrost`; Wine/Box64/Steam OpenGL uses Native Panfrost GL 4.6 while DXVK/Vulkan, Chromium, and Electron stay on PanVK Vulkan 1.4; `u2604-gpu-stack panvk` / `panvk-run` remain an instant fallback. On device, `glxinfo`/OBS report OpenGL 4.6 (Core Profile) Mesa 26.3.0-devel with 0 `llvmpipe`/`swrast`.
- **T86 Part 4 VA-API hardware encode + OBS wrapper**: updates `/usr/lib/aarch64-linux-gnu/dri/u2604_drv_video.so` (`VAEntrypointEncSlice` + HEVC surface dimensions, SHA-256 `100ec5eda7ee0a94a8e6538e065f4f55341a6a2261ed8889b1cce925b8234026`); `libu2604_dri_render.so` (SHA-256 `cd23da3987700aa12472b61b238668287255b240c1be87a3aa9e70222f7a8a3f`) is installed to both `/usr/lib/aarch64-linux-gnu/` and `/usr/local/lib/`; adds `/usr/local/bin/u2604-obs` and `/usr/local/bin/obs` wrappers (auto-inject the `renderD128→card0` shim and `LIBVA_DRIVER_NAME=u2604`). On-device `ffmpeg` encode: `h264_vaapi -qp 24/40` decode-back PSNR **49.79/36.68 dB**, `hevc_vaapi -qp 24/40` PSNR **49.36/36.99 dB**; OBS 32.1.0 recorded H.264 239 frames (313 kbps) / HEVC 120 frames (325 kbps).
- **Safe `/etc/ubuntu2604-desktop.conf` migration**: only when the existing config uses the default `GPU_STACK=panvk` (or has no active `GPU_STACK`) is that line rewritten to `GPU_STACK=panfrost`; the user's **`DESKTOP_SESSION` and every other line are preserved**; an explicit `GPU_STACK=bridge` or custom value is left untouched; the prior file is backed up and `--rollback` restores the original `GPU_STACK` byte-for-byte.
- **T17 container memory soft guardrail and template**: `/usr/local/share/u2604/container.config.template` now uses raw-byte `memory_limit=8589934592` (the Droidspaces v7.6.0 config parser rejects the `8G` suffix), and the host gate writes `memory.high=6442450944`.
- **Mesa `0007` defensive hardening patch**: A-repo `container/panvk/patches-kbase-20261218/0007-panfrost-defensive-tile-range-fault-hardening.patch` (release/NDEBUG hardening against empty/inverted batch bounds and damage extents raising `TILE_RANGE_FAULT`/`CS_FAULT 0x59`); the release payload keeps the existing 6-patch Mesa binaries.
- **Baseline rootfs and kernel pairing**: the full baseline rootfs image remains the `v1.2.6` Release; recommended pairing with the sister-repo kernel module `v1.3.2-antibrick`.

The upgrade takes 3 steps:

1. **Host:** cover-install `u2604-host-oneclick-1.2.9.zip` in KernelSU (or install the standalone universal `xring-o1-ftun-fix-ksu-v1.0.zip` if you do not use `u2604_mali_host` or run another container distro; optional: run `u2604-v760-compat-migrate.sh` when also upgrading to Droidspaces `v7.6.0`).
2. **Container:** copy `u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.9.tar.xz` into the container, extract it, run `--dry-run`, then `--apply`.
3. **Verify / roll back:** run `--status`; if needed, run `--rollback`.

> **Portrait note**: Native Panfrost requires 64 B aligned strides. Landscape `3200×2136` (`stride=12800`) works; portrait `2136×3200` gets `stride=8544` from Android `com.anland.consumer` (not 64 B aligned) and loops on a black screen. Keep landscape, or run `sudo u2604-gpu-stack panvk` inside the container and restart the desktop session to switch back to PanVK+Zink. See [`../../docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.en.md`](../../docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.en.md).

## Step 1 — Host side (KernelSU)

1. In KernelSU Manager, open **Modules → Install** and cover-install:
   - `u2604-host-oneclick-1.2.9.zip` (`version=v1.2.9`, `versionCode=1290` inside the Release bundle; the repo `module.prop` is also `version=v1.2.9`, `versionCode=1290` — `versionCode` must increase monotonically)
   - The module contains all host daemons (new `u2604-vencd` [T86 Part 4 VA-API hardware encode + Android 17 CQP `quality` fix], T17 `memcg_high_apply()` gate and `venc.sock` lifecycle management, `u2604-vdecd`, `u2604-gpufreq-boostd` v3.5, `u2604-frametime`, `u2604-schedd`, `u2604-powersave-watch.sh`, `u2604-sched-tune.sh`, `u2604-loop-tune.sh`, `u2604-vpn-sync.sh`, `u2604-kbd-grabd`, `u2604-touchpad-grabd`, `u2604-brightnessd`), plus `post-fs-data.sh`, `service.sh` (running `u2604-ftun-guard.sh --unload` synchronously at the top), `customize.sh`, `sepolicy.rule`, `system.prop`, `persist/refresh-display.sh`, `persist/u2604-v760-host-preflight.sh`, `persist/u2604-v760-compat-migrate.sh`, and supervisor scripts. Cover-installing keeps your existing container image and data intact.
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
- T17 memory guardrail: set `memory_limit=8589934592` (8 GiB hard cap, raw bytes; `8G` is ignored by the v7.6.0 parser) in `container.config`; `u2604-host-gate.sh` automatically writes `memory.high=6442450944` (6 GiB soft cap) on container start. Opt out with `/data/adb/u2604-mali-host/no-memcg-high` or `U2604_MEMCG_HIGH=0`.

---

## Step 2 — Container side (in-place upgrade)

Copy `u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.9.tar.xz` into `ubuntu2604` (for example, via a shared directory to `/tmp`) and run inside the container:

```sh
mkdir -p /tmp/u2604-upgrade
tar -xJf /path/to/u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.9.tar.xz -C /tmp/u2604-upgrade
cd /tmp/u2604-upgrade/u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.9

# 1) Auto-detect v1.1.0 / v1.2.0 / v1.2.1 / v1.2.2 / v1.2.3 / v1.2.4 / v1.2.5 / v1.2.6 / v1.2.7 / v1.2.8 and print the complete plan; writes nothing
sudo bash u2604-upgrade-to-v129.sh --dry-run

# 2) Apply (idempotent; a second run is a safe no-op and never clobbers backups)
sudo bash u2604-upgrade-to-v129.sh --apply
```

Optional flags:

- `--skip-perf-trim`: do not run `u2604-perf-trim.sh --apply` (applied by default, animations stay ON).
- `--skip-ux-polish`: do not run `u2604-tablet-ux-polish.sh --apply` (applied by default, `settle-ms=300`).
- `--root <dir>`: run against an offline rootfs directory (default `/` is the live container).

What the upgrader does:

- Cleanly stops the desktop session and `u2604-*` services via systemd (including `u2604-electron-autowrap.path`), then asserts through `/proc/[0-9]*/maps` that **no process still maps** `/opt/u2604-*` or `libmutter-18.so` (never uses `pkill -f`/`killall`, never copies over a live mapped `.so`); an EXIT trap restores the desktop session if the run aborts unexpectedly.
- Performs **same-filesystem `rename(2)` atomic directory swaps** for `/opt/u2604-panvk`, `/opt/u2604-panfrost-exp`, `/opt/u2604-xwayland-kbase`, and `/opt/u2604-box64-exp`: stages `<dir>.new.<pid>`, moves the old directory intact into `/var/backups/u2604-upgrade-pre-v129/opt/`, then renames the staged directory into place; failed or interrupted swaps are recovered automatically. The `/opt/u2604-panvk` swap preserves existing `libXxf86vm.so*` / `libxcb-glx.so*` symlinks and copies the old `lib/` tree to `/opt/u2604-panvk/backup/lib-pre-v129/`; `/opt/u2604-panvk/panvk-run` and `/opt/u2604-panfrost-exp/panfrost-run` are refreshed with the Native Panfrost GL 4.6 / PanVK Vulkan 1.4 versions.
- **Safe `/etc/ubuntu2604-desktop.conf` migration**: rewrites only the existing `GPU_STACK=panvk` (or missing) line to `GPU_STACK=panfrost`, preserving `DESKTOP_SESSION` and every other line; explicit `GPU_STACK=bridge`/custom values are left untouched; the prior file is backed up and `--rollback` restores it byte-for-byte (including the original `GPU_STACK`).
- Installs `/etc/systemd/system/desktop-session.service.d/30-self-heal.conf` (`0644 root:root`); any pre-existing drop-in is backed up and restored on rollback.
- Installs `/usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard` (`0755`, Layer 2 conditional generator).
- **Guarded T59 dual-library upgrade**: only when `dpkg-query` reports `mutter` `50.x` and the existing/payload SONAMEs match (`libmutter-18.so.0`, `libmutter-clutter-18.so.0`) does it replace `/usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0` and `/usr/lib/aarch64-linux-gnu/mutter-18/libmutter-clutter-18.so.0.0.0`; old libraries are backed up under `/opt/u2604-panvk/backup/libmutter-18.so.0.0.0.pre-v129` and `/opt/u2604-panvk/backup/libmutter-clutter-18.so.0.0.0.pre-v129`, never as `.bak` `.so` files in `/usr/lib/aarch64-linux-gnu/`; any legacy stray `.bak` library backup is moved under `/opt/u2604-panvk/backup/legacy/`. `ldconfig` runs after replacement. If a guard fails, it warns and leaves the target untouched.
- **T74/T86 VA-API driver and encode updates**: installs the updated `/usr/lib/aarch64-linux-gnu/dri/u2604_drv_video.so` via atomic temp-file + rename (safe for live mapped objects), both `/usr/lib/aarch64-linux-gnu/libu2604_dri_render.so` and `/usr/local/lib/libu2604_dri_render.so`, and `/etc/profile.d/u2604-vaapi.sh` (`0644`).
- **OBS VA-API wrappers and GPU script updates**: installs `/usr/local/bin/u2604-obs`, `/usr/local/bin/obs`, and the updated `/usr/local/bin/ubuntu2604-desktop-session`, `u2604-gpu-stack`, `panfrost-run`, `panvk-run`, `u2604-gpu-diag`, `/usr/bin/Xwayland`, `wine-mali`, `wine64-box`, `wine-u2604`, `steam-panvk`, `u2604-install-steam`, and `/usr/local/share/u2604/container.config.template`.
- **Electron wrapper updates**: installs the updated `/usr/local/bin/u2604-electron-run`, `/usr/local/bin/u2604-electron-autowrap`, APT hook `/etc/apt/apt.conf.d/99-u2604-electron-autowrap`, and system/user `systemd.path` units.
- **Obsolete mount cleanup**: when `/home/ubuntu/sdcard` is already a symlink, removes `/etc/systemd/system/home-ubuntu-sdcard.mount` and its wants references (backed up under the backup root); if `/home/ubuntu/sdcard` is still a regular directory, the unit is left untouched.
- Installs the v1.2.9 `/usr/local/bin/*`, `/usr/local/sbin/xring-card0.sh`, systemd units and drop-ins (including `u2604-touchpad-bridge.service` `Nice=-10`), PipeWire 48 kHz config, font/Chromium/touchpad/keyboard/dconf/udev/polkit configs, plus the updated `u2604-perf-trim.sh` (T60 1 MiB / 2G).
- **T60 auto-refresh of an existing `99-perf-trim.conf`**: preserves the existing `ANLAND_IDLE_KEEPALIVE_MS` value and rewrites the file to `MALLOC_TRIM_THRESHOLD_=1048576` and `MESA_SHADER_CACHE_MAX_SIZE=2G` (removing `131072` and `MALLOC_ARENA_MAX=2`), keeps the old file in the backup and restores it exactly on `--rollback`; when neither exists it creates nothing.
- Installs the u2604 GNOME Shell extensions found in the payload under `/usr/share/gnome-shell/extensions/` and runs `glib-compile-schemas` + `dconf update`. If old copies of only those UUIDs exist in `/home/ubuntu/.local/share/gnome-shell/extensions/`, they are backed up as `.bak-pre-v129` and the system-wide copies take over; **every other user extension is preserved untouched**.
- Migrates legacy v1.1.0 `/opt/mali-stack` and `u2604-mali-bridge` units into the backup root. Obsolete systemd `USER_NS` exec-directory drop-ins are removed **only when a safe runtime `PIDFD_GET_USER_NAMESPACE` probe succeeds**; otherwise they are kept for older LKMs.
- Writes `/etc/u2604-release` (`VERSION=1.2.9`, `UPGRADED_FROM=...`, timestamp).
- Runs `systemctl daemon-reload` (which invokes `u2604-ftun-netns-guard`), `dconf update`, `fc-cache -f`, enables updated units (including `u2604-electron-autowrap.path`), and restarts `desktop-session.service` plus the `u2604-*` services.

### Data-preservation guarantees

- Never deletes, truncates or resets `/home/ubuntu` user files (Desktop, Documents, Downloads, Pictures, browser profiles, `.ssh`, code projects, unrelated `.config` files).
- Never touches `/etc/passwd`, `/etc/shadow`, `/etc/group`, `/etc/hostname` or `/etc/machine-id`, and never removes or alters user-installed APT/Flatpak/Snap packages.
- Every replaced system file, old `/opt` stack, old user extension, old desktop config, pre-existing `30-self-heal.conf`, pre-existing `99-perf-trim.conf`, removed `home-ubuntu-sdcard.mount` (when applicable), and old `libmutter`/clutter/old PanVK `lib` is kept under `/var/backups/u2604-upgrade-pre-v129/` and `/opt/u2604-panvk/backup/`.
- Both `--apply` and `--rollback` are safe to repeat.

---

## Step 3 — Verify and optional rollback

```sh
# Read-only status: detected version, /etc/u2604-release stamp, backup state
sudo bash u2604-upgrade-to-v129.sh --status
# Expected: Detected : v1.2.9; backup state=applied

# Optional: restore the exact pre-upgrade state (backup retained; repeatable)
sudo bash u2604-upgrade-to-v129.sh --rollback

# Re-check status after rollback
sudo bash u2604-upgrade-to-v129.sh --status
```

Rollback again stops services cleanly, verifies no live mapped `.so`, restores the old `/opt` stacks, files, user extensions, old desktop config (including the original `GPU_STACK` and `DESKTOP_SESSION`), old `libmutter`/clutter, pre-existing `30-self-heal.conf`, pre-existing `99-perf-trim.conf`, removed `home-ubuntu-sdcard.mount`, and previous `/etc/u2604-release` in reverse order, and removes files/directories newly added by the upgrade (including `/usr/bin/Xwayland` when no previous file existed, `u2604-obs`/`obs`, both `libu2604_dri_render.so` paths, `u2604-ftun-netns-guard`, the VA-API driver, `u2604-electron-autowrap`, and `systemd.path` units). The backup directory `/var/backups/u2604-upgrade-pre-v129/` is retained with state `rolled_back`, and `ldconfig` runs again.

> `tests/test-upgrader.sh` in this release archive (A-repo copy: `container/upgrade/test-upgrader.sh`) builds realistic v1.1.0, v1.2.0, v1.2.1, v1.2.2, v1.2.3, v1.2.4, v1.2.5, v1.2.6, v1.2.7, and v1.2.8 mock rootfs trees on a PC and verifies zero-write `--status`/`--dry-run`, full `--apply` (including Native Panfrost GL 4.6 scripts, `/usr/bin/Xwayland`, `u2604-obs`/`obs`, both `libu2604_dri_render.so` paths, updated `u2604_drv_video.so`, safe `/etc/ubuntu2604-desktop.conf` migration preserving `DESKTOP_SESSION`, T64 PanVK libs with symlink preservation, T59 `libmutter`/clutter dual libraries, T74 VA-API driver and profile.d, `u2604-electron-autowrap`/APT hook/systemd.path units, conditional `home-ubuntu-sdcard.mount` cleanup, and zero stray `.bak` `.so` files under `/usr/lib/aarch64-linux-gnu/`), idempotent second `--apply` without clobbering the backup, exact `--rollback` (including byte-identical original `GPU_STACK`), and byte-identical sentinel user files/credentials. When running it directly from the A repo, extract the archive's `payload/` to `container/upgrade/payload/` first or point `U2604_UPGRADE_PAYLOAD=/path/to/payload` at it (`payload/` contains binary payloads and is not tracked in git).
