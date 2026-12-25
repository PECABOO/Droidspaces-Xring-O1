# ubuntu2604 Non-Destructive In-Place Upgrade Guide (v1.1.0 / v1.2.0 / v1.2.1 / v1.2.2 / v1.2.3 / v1.2.4 → v1.2.5)

> **🌐 [中文版](README-UPGRADE.md)**

This package upgrades an existing Ubuntu 26.04 XRING O1 `ubuntu2604` container **in place and non-destructively** to `v1.2.5`, supporting `v1.1.0`, `v1.2.0`, `v1.2.1`, `v1.2.2`, `v1.2.3`, and `v1.2.4` as the starting version. **No rootfs reinstall, no ADB, and no changes or deletion of `/home/ubuntu` user data, account passwords, hostname, machine-id, or user-installed APT/Flatpak/Snap packages.**

Key updates in `v1.2.5`: **T57–T62 120 Hz frame-pacing & scheduling optimizations + critical keyboard `SO_PEERCRED` uid 1000 hotfix** (host `u2604-host-oneclick-1.2.5.zip` and container payload synchronized; preserves all `v1.2.4` display-freeze hardening, `30-self-heal.conf` self-healing, cross-netns `refresh-display.sh`, and `v1.2.3` security hardening + two-layer `ftun.ko` guard):

- **T57 foreground `top-app` scheduling + Mali priority**: `u2604-powersave-watch.sh` moves container `gnome-shell` / `Xwayland` / input bridges into Android `top-app` cpuset/cpuctl only while the screen is on and Anland is foreground, reniced `gnome-shell` to `-5` and registers it with Mali `add_prioritized_process`; everything is precisely restored on background/screen-off/exit. `u2604-touchpad-bridge.service` gains `Nice=-5`.
- **T58 `u2604-gpufreq-boostd` v3.3**: 70 ms foreground IDLE poll, low-frequency fast-path, staged DDR/L3 boost, soft shell thermal step-down.
- **T59 `mutter-anland` 7th patch (`u2604-anland-partial-redraw-pacing.patch`)**: source-only / A-B opt-in for now (`ANLAND_TRAILING_TICKS` / `ANLAND_KEEPALIVE_MODE` / `ANLAND_PARTIAL_REDRAW`); this release still ships the on-device-verified 6-patch `libmutter-18.so.0.0.0` (SHA-256 `d7e7008e...`) without recompiling Mutter.
- **T60 `u2604-perf-trim.sh` allocator/cache relaxation**: GNOME Shell drop-in now sets `MALLOC_TRIM_THRESHOLD_=1048576` (1 MiB) and `MESA_SHADER_CACHE_MAX_SIZE=2G`, dropping `131072` mmap and `MALLOC_ARENA_MAX=2`; the upgrader automatically refreshes an existing `/etc/systemd/user/org.gnome.Shell@ubuntu.service.d/99-perf-trim.conf` (and the `/home/ubuntu/.config/...` user drop-in when present) with backup & rollback, so existing users get T60 without re-running `perf-trim` manually.
- **T61 container-scoped memory tuning**: `u2604-host-gate.sh` applies `THP=madvise`, `vm.swappiness=60`, `vm.compaction_proactiveness=0` while the container runs, saves the exact originals and restores them on container stop (including the Android mksh `cat` procfs read fix).
- **T62 relaxed focus polling + shared `focus.cache`**: `u2604_focus.h` defaults to 800 ms polling / 1200 ms busy cap and both grab daemons reuse focus verdicts through an atomic shared `focus.cache`.
- **Critical hotfix**: `u2604-kbd-grabd` allows container `uid 1000` through `SO_PEERCRED` (with `cred.pid > 0` check, 5 s reject-log rate-limit and 50 ms backoff); `u2604-brightnessd` hardened likewise; `u2604-powersave-watch.sh` computes the exact nice delta from `/proc/<pid>/stat` to fix Android toybox relative-renice idempotency.
- **Retains all `v1.2.4` / `v1.2.3` fixes**: 6-patch `libmutter-18.so.0.0.0`, `30-self-heal.conf` self-healing, cross-netns `refresh-display.sh`, host gate/daemon hardening, keyboard/touchpad bridges (`SO_PEERCRED`, reconnect), two-layer `ftun.ko` guard, EXIT desktop-restore fallback, `/opt` atomic-swap recovery, and strict numeric validation.

The upgrade takes 3 steps:

1. **Host:** cover-install `u2604-host-oneclick-1.2.5.zip` in KernelSU (or install the standalone universal `xring-o1-ftun-fix-ksu-v1.0.zip` if you do not use `u2604_mali_host` or run another container distro; optional: run `u2604-v760-compat-migrate.sh` when also upgrading to Droidspaces `v7.6.0`).
2. **Container:** copy `u2604-upgrade-v1.1.0-v1.2.4-to-v1.2.5.tar.xz` into the container, extract it, run `--dry-run`, then `--apply`.
3. **Verify / roll back:** run `--status`; if needed, run `--rollback`.

---

## Step 1 — Host side (KernelSU)

1. In KernelSU Manager, open **Modules → Install** and cover-install:
   - `u2604-host-oneclick-1.2.5.zip` (`version=v1.2.5`, `versionCode=1250` inside the Release bundle; the repo `module.prop` is also `version=v1.2.5`, `versionCode=1250` — `versionCode` must increase monotonically)
   - The module contains all host daemons (freshly built `u2604-gpufreq-boostd` v3.3, T57/T62 `u2604-powersave-watch.sh`, `u2604-kbd-grabd` uid 1000 hotfix, `u2604-touchpad-grabd`, `u2604-brightnessd`, T61 `u2604-host-gate.sh`), the hardened `persist/refresh-display.sh`, `post-fs-data.sh`, `service.sh` (running `u2604-ftun-guard.sh --unload` synchronously at the top), `persist/u2604-ftun-guard.sh`, `sepolicy.rule`, `system.prop`, `persist/u2604-v760-host-preflight.sh`, `persist/u2604-v760-compat-migrate.sh`, and supervisor scripts. Cover-installing keeps your existing container image and data intact.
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

Copy `u2604-upgrade-v1.1.0-v1.2.4-to-v1.2.5.tar.xz` into `ubuntu2604` (for example, via a shared directory to `/tmp`) and run inside the container:

```sh
mkdir -p /tmp/u2604-upgrade
tar -xJf /path/to/u2604-upgrade-v1.1.0-v1.2.4-to-v1.2.5.tar.xz -C /tmp/u2604-upgrade
cd /tmp/u2604-upgrade/u2604-upgrade-v1.1.0-v1.2.4-to-v1.2.5

# 1) Auto-detect v1.1.0 / v1.2.0 / v1.2.1 / v1.2.2 / v1.2.3 / v1.2.4 and print the complete plan; writes nothing
sudo bash u2604-upgrade-to-v125.sh --dry-run

# 2) Apply (idempotent; a second run is a safe no-op and never clobbers backups)
sudo bash u2604-upgrade-to-v125.sh --apply
```

Optional flags:

- `--skip-perf-trim`: do not run `u2604-perf-trim.sh --apply` (applied by default, animations stay ON).
- `--skip-ux-polish`: do not run `u2604-tablet-ux-polish.sh --apply` (applied by default, `settle-ms=300`).
- `--root <dir>`: run against an offline rootfs directory (default `/` is the live container).

What the upgrader does:

- Cleanly stops the desktop session and `u2604-*` services via systemd, then asserts through `/proc/[0-9]*/maps` that **no process still maps** `/opt/u2604-*` or `libmutter-18.so` (never uses `pkill -f`/`killall`, never copies over a live mapped `.so`); an EXIT trap restores the desktop session if the run aborts unexpectedly.
- Performs **same-filesystem `rename(2)` atomic directory swaps** for `/opt/u2604-panvk`, `/opt/u2604-panfrost-exp`, `/opt/u2604-xwayland-kbase`, and `/opt/u2604-box64-exp`: stages `<dir>.new.<pid>`, moves the old directory intact into `/var/backups/u2604-upgrade-pre-v125/opt/`, then renames the staged directory into place; failed or interrupted swaps are recovered automatically.
- Installs `/etc/systemd/system/desktop-session.service.d/30-self-heal.conf` (`0644 root:root`) with `Restart=always`, `RestartSec=3`, `StartLimitIntervalSec=60`, `StartLimitBurst=5`; any pre-existing drop-in is backed up and restored on rollback.
- Installs `/usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard` (`0755`, Layer 2 conditional generator: writes zero files and keeps native sandboxing once `ftun.ko` is unloaded and `/proc/net/ftun_stat` is absent; otherwise emits 9 volatile `PrivateNetwork=no` drop-ins).
- Installs the v1.2.5 `/usr/local/bin/*`, `/usr/local/sbin/xring-card0.sh`, systemd units and drop-ins (including `u2604-touchpad-bridge.service` `Nice=-5`), PipeWire 48 kHz config, font/Chromium/touchpad/keyboard/dconf/udev/polkit configs, plus the updated `u2604-perf-trim.sh` (T60 1 MiB / 2G).
- **T60 auto-refresh of an existing `99-perf-trim.conf`**: if `/etc/systemd/user/org.gnome.Shell@ubuntu.service.d/99-perf-trim.conf` or `/home/ubuntu/.config/systemd/user/org.gnome.Shell@ubuntu.service.d/99-perf-trim.conf` already exists, the upgrader preserves the existing `ANLAND_IDLE_KEEPALIVE_MS` value and rewrites the file to `MALLOC_TRIM_THRESHOLD_=1048576` and `MESA_SHADER_CACHE_MAX_SIZE=2G` (removing `131072` and `MALLOC_ARENA_MAX=2`), keeps the old file in the backup and restores it exactly on `--rollback`; when neither exists it creates nothing.
- Installs the u2604 GNOME Shell extensions found in the payload (`clock-left@u2604`, `snappy-swipe@u2604`, and `capslock-led@u2604`) under `/usr/share/gnome-shell/extensions/` and runs `glib-compile-schemas` + `dconf update`. If old copies of only those UUIDs exist in `/home/ubuntu/.local/share/gnome-shell/extensions/`, they are backed up as `.bak-pre-v125` and the system-wide copies take over; **every other user extension is preserved untouched**.
- **Guarded `libmutter-18.so.0.0.0` upgrade (all prior releases `v1.1.0`–`v1.2.3`; `v1.2.4` already matches byte-for-byte and is skipped):** replaces the library only when `dpkg-query` reports `mutter` `50.x` and the existing file's SONAME is `libmutter-18.so.0`; installs the 6-patch freeze-hardened build (SHA-256 `d7e7008e...`) and preserves the old file as `<path>.bak-pre-v125` and in the backup root. If either guard does not match, the upgrader warns and leaves the file untouched.
- Migrates legacy v1.1.0 `/opt/mali-stack` and `u2604-mali-bridge` units into the backup root. Obsolete systemd `USER_NS` exec-directory drop-ins are removed **only when a safe runtime `PIDFD_GET_USER_NAMESPACE` probe succeeds**; otherwise they are kept for older LKMs.
- Writes `/etc/u2604-release` (`VERSION=1.2.5`, `UPGRADED_FROM=...`, timestamp).
- Runs `systemctl daemon-reload` (which invokes `u2604-ftun-netns-guard`), `dconf update`, `fc-cache -f`, enables updated units, and restarts `desktop-session.service` plus the `u2604-*` services.

### Data-preservation guarantees

- Never deletes, truncates or resets `/home/ubuntu` user files (Desktop, Documents, Downloads, Pictures, browser profiles, `.ssh`, code projects, unrelated `.config` files).
- Never touches `/etc/passwd`, `/etc/shadow`, `/etc/group`, `/etc/hostname` or `/etc/machine-id`, and never removes or alters user-installed APT/Flatpak/Snap packages.
- Every replaced system file, old `/opt` stack, old user extension, pre-existing `30-self-heal.conf`, pre-existing `99-perf-trim.conf`, and old `libmutter` is kept under `/var/backups/u2604-upgrade-pre-v125/`.
- Both `--apply` and `--rollback` are safe to repeat.

---

## Step 3 — Verify and optional rollback

```sh
# Read-only status: detected version, /etc/u2604-release stamp, backup state
sudo bash u2604-upgrade-to-v125.sh --status
# Expected: Detected : v1.2.5; backup state=applied

# Optional: restore the exact pre-upgrade state (backup retained; repeatable)
sudo bash u2604-upgrade-to-v125.sh --rollback

# Re-check status after rollback
sudo bash u2604-upgrade-to-v125.sh --status
```

Rollback again stops services cleanly, verifies no live mapped `.so`, restores the old `/opt` stacks, files, user extensions, `libmutter`, pre-existing `30-self-heal.conf`, pre-existing `99-perf-trim.conf` (or removes added files), and previous `/etc/u2604-release` in reverse order, and removes files/directories newly added by the upgrade (including `u2604-ftun-netns-guard` when it did not exist before). The backup directory `/var/backups/u2604-upgrade-pre-v125/` is retained with state `rolled_back`.

> `tests/test-upgrader.sh` in this release archive (A-repo copy: `container/upgrade/test-upgrader.sh`) builds realistic v1.1.0, v1.2.0, v1.2.1, v1.2.2, v1.2.3, and v1.2.4 mock rootfs trees on a PC and verifies zero-write `--status`/`--dry-run`, full `--apply` (including `libmutter-18.so.0.0.0`, `30-self-heal.conf` `0644`, `u2604-touchpad-bridge.service` `Nice=-5`, `u2604-ftun-netns-guard` `0755`, and T60 `99-perf-trim.conf` auto-refresh), idempotent second `--apply` without clobbering the backup, exact `--rollback`, and byte-identical sentinel user files/credentials. When running it directly from the A repo, extract the archive's `payload/` to `container/upgrade/payload/` first or point `U2604_UPGRADE_PAYLOAD=/path/to/payload` at it (`payload/` contains binary payloads and is not tracked in git).
