# ubuntu2604 Non-Destructive In-Place Upgrade Guide (v1.1.0 / v1.2.0 / v1.2.1 / v1.2.2 / v1.2.3 → v1.2.4)

> **🌐 [中文版](README-UPGRADE.md)**

This package upgrades an existing Ubuntu 26.04 XRING O1 `ubuntu2604` container **in place and non-destructively** to `v1.2.4`, supporting `v1.1.0`, `v1.2.0`, `v1.2.1`, `v1.2.2`, and `v1.2.3` as the starting version. **No rootfs reinstall, no ADB, and no changes or deletion of `/home/ubuntu` user data, account passwords, hostname, machine-id, or user-installed APT/Flatpak/Snap packages.**

Key updates in `v1.2.4`: **display-freeze root-cause hardening + desktop-session self-healing + cross-netns display reconnect fixes** (host `u2604-host-oneclick-1.2.4.zip` and container payload synchronized; preserves all `v1.2.3` security hardening, input-bridge fixes, and two-layer `ftun.ko` guard):

- **`mutter-anland` 6th patch (`u2604-anland-freeze-hardening.patch`)**: (1) post-startup reconnects use `defer_connector` + `display_producer_set_connect_timeout_ms()` (prevents main-thread `poll(-1)` compositor freezes); (2) `on_input_display_refresh()` schedules reconnect on failure; (3) on-demand present keepalive re-arms on frame completion/discard/early-return; (4) `frame_pending` watchdog `ANLAND_FRAME_WATCHDOG_MS` (default 4000 ms, `0` disables, clamped 1000–60000) + sustained-reject guard; (5) `anland_scene_legacy_present()` drops pending commit and closes fence on handoff rejection.
- **Desktop-session self-healing drop-in**: installs `/etc/systemd/system/desktop-session.service.d/30-self-heal.conf` (`0644 root:root`) with `Restart=always`, `RestartSec=3`, `StartLimitIntervalSec=60`, `StartLimitBurst=5` so exit-0 compositor shutdowns restart automatically; backed up and reversible on rollback.
- **Hardened host `refresh-display.sh`**: cross-netns `attached()` check, atomic symlink swap, automatic `am force-stop` when the consumer is alive but unattached (plus explicit `--force-stop`).
- **Retains all `v1.2.3` fixes**: host gate/daemon hardening, keyboard/touchpad bridges (`SO_PEERCRED`, reconnect), two-layer `ftun.ko` guard, EXIT desktop-restore fallback, `/opt` atomic-swap recovery, and strict numeric validation.

The upgrade takes 3 steps:

1. **Host:** cover-install `u2604-host-oneclick-1.2.4.zip` in KernelSU (or install the standalone universal `xring-o1-ftun-fix-ksu-v1.0.zip` if you do not use `u2604_mali_host` or run another container distro; optional: run `u2604-v760-compat-migrate.sh` when also upgrading to Droidspaces `v7.6.0`).
2. **Container:** copy `u2604-upgrade-v1.1.0-v1.2.3-to-v1.2.4.tar.xz` into the container, extract it, run `--dry-run`, then `--apply`.
3. **Verify / roll back:** run `--status`; if needed, run `--rollback`.

---

## Step 1 — Host side (KernelSU)

1. In KernelSU Manager, open **Modules → Install** and cover-install:
   - `u2604-host-oneclick-1.2.4.zip` (`version=v1.2.4`, `versionCode=1240` inside the Release bundle; the repo `module.prop` is also `version=v1.2.4`, `versionCode=1240` — `versionCode` must increase monotonically)
   - The module contains all host daemons, the hardened `persist/refresh-display.sh`, `post-fs-data.sh`, `service.sh` (running `u2604-ftun-guard.sh --unload` synchronously at the top), `persist/u2604-ftun-guard.sh` (fixed for BusyBox `ASH_STANDALONE=1` single-arg `readlink`), `sepolicy.rule`, `system.prop`, `persist/u2604-v760-host-preflight.sh`, `persist/u2604-v760-compat-migrate.sh`, and supervisor scripts. Cover-installing keeps your existing container image and data intact.
   - **Supported root modes (verified on device)**:
     - **Permanent KSU**: `post-fs-data.sh` cleanly unloads `ftun.ko` before Android starts; `service.sh` sees `ALREADY_ABSENT` and no-ops.
     - **Locked-BL temporary root (fully supported)**: verified on-device after HyperOS reached the desktop (`uptime 148.64s`) with `unique_netns=1`, `net_namespace` slab `0/0`, and `ftun_stat=all0`. Activate temp-root (so `service.sh` runs `--unload` synchronously) **before** starting any container or dynamic `netns`; if a dynamic `netns` already existed, the 6-gate guard safely refuses hot-unload (`REFUSED`) and Layer 2 (`u2604-ftun-netns-guard`) takes over automatically.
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

Copy `u2604-upgrade-v1.1.0-v1.2.3-to-v1.2.4.tar.xz` into `ubuntu2604` (for example, via a shared directory to `/tmp`) and run inside the container:

```sh
mkdir -p /tmp/u2604-upgrade
tar -xJf /path/to/u2604-upgrade-v1.1.0-v1.2.3-to-v1.2.4.tar.xz -C /tmp/u2604-upgrade
cd /tmp/u2604-upgrade/u2604-upgrade-v1.1.0-v1.2.3-to-v1.2.4

# 1) Auto-detect v1.1.0 / v1.2.0 / v1.2.1 / v1.2.2 / v1.2.3 and print the complete plan; writes nothing
sudo bash u2604-upgrade-to-v124.sh --dry-run

# 2) Apply (idempotent; a second run is a safe no-op and never clobbers backups)
sudo bash u2604-upgrade-to-v124.sh --apply
```

Optional flags:

- `--skip-perf-trim`: do not run `u2604-perf-trim.sh --apply` (applied by default, animations stay ON).
- `--skip-ux-polish`: do not run `u2604-tablet-ux-polish.sh --apply` (applied by default, `settle-ms=300`).
- `--root <dir>`: run against an offline rootfs directory (default `/` is the live container).

What the upgrader does:

- Cleanly stops the desktop session and `u2604-*` services via systemd, then asserts through `/proc/[0-9]*/maps` that **no process still maps** `/opt/u2604-*` or `libmutter-18.so` (never uses `pkill -f`/`killall`, never copies over a live mapped `.so`); an EXIT trap restores the desktop session if the run aborts unexpectedly.
- Performs **same-filesystem `rename(2)` atomic directory swaps** for `/opt/u2604-panvk`, `/opt/u2604-panfrost-exp`, `/opt/u2604-xwayland-kbase`, and `/opt/u2604-box64-exp`: stages `<dir>.new.<pid>`, moves the old directory intact into `/var/backups/u2604-upgrade-pre-v124/opt/`, then renames the staged directory into place; failed or interrupted swaps are recovered automatically.
- Installs `/etc/systemd/system/desktop-session.service.d/30-self-heal.conf` (`0644 root:root`) with `Restart=always`, `RestartSec=3`, `StartLimitIntervalSec=60`, `StartLimitBurst=5`; any pre-existing drop-in is backed up and restored on rollback.
- Installs `/usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard` (`0755`, Layer 2 conditional generator: writes zero files and keeps native sandboxing once `ftun.ko` is unloaded and `/proc/net/ftun_stat` is absent; otherwise emits 9 volatile `PrivateNetwork=no` drop-ins).
- Installs the v1.2.4 `/usr/local/bin/*`, `/usr/local/sbin/xring-card0.sh`, systemd units and drop-ins, PipeWire 48 kHz config, font/Chromium/touchpad/keyboard/dconf/udev/polkit configs, preserving all `v1.2.3` keyboard/touchpad bridges (`SO_PEERCRED` verification and reconnect handling), UX scripts, desktop-session fallback order, `wine-mali`/`panvk-run` PanVK ICD handling, `u2604-perf-trim.sh` strict numeric validation, `u2604-powersave-agent.sh` active-hook cleanup restore, and `u2604-volume-sync.service` journal logging.
- Installs the u2604 GNOME Shell extensions found in the payload (the upgrader iterates the payload dynamically: `clock-left@u2604`, `snappy-swipe@u2604`, and `capslock-led@u2604` with its 2-second `SocketClient` timeout fix) under `/usr/share/gnome-shell/extensions/` and runs `glib-compile-schemas` + `dconf update`. If old copies of only those UUIDs exist in `/home/ubuntu/.local/share/gnome-shell/extensions/`, they are backed up as `.bak-pre-v124` and the system-wide copies take over; **every other user extension is preserved untouched**.
- **Guarded `libmutter-18.so.0.0.0` upgrade (all prior releases `v1.1.0`–`v1.2.3`):** replaces the library only when `dpkg-query` reports `mutter` `50.x` and the existing file's SONAME is `libmutter-18.so.0`; installs the 6-patch freeze-hardened build (SHA-256 `d7e7008e...`) and preserves the old file as `<path>.bak-pre-v124` and in the backup root. If either guard does not match, the upgrader warns and leaves the file untouched.
- Migrates legacy v1.1.0 `/opt/mali-stack` and `u2604-mali-bridge` units into the backup root. Obsolete systemd `USER_NS` exec-directory drop-ins are removed **only when a safe runtime `PIDFD_GET_USER_NAMESPACE` probe succeeds**; otherwise they are kept for older LKMs.
- Writes `/etc/u2604-release` (`VERSION=1.2.4`, `UPGRADED_FROM=...`, timestamp).
- Runs `systemctl daemon-reload` (which invokes `u2604-ftun-netns-guard`), `dconf update`, `fc-cache -f`, enables updated units, and restarts `desktop-session.service` plus the `u2604-*` services.

### Data-preservation guarantees

- Never deletes, truncates or resets `/home/ubuntu` user files (Desktop, Documents, Downloads, Pictures, browser profiles, `.ssh`, code projects, unrelated `.config` files).
- Never touches `/etc/passwd`, `/etc/shadow`, `/etc/group`, `/etc/hostname` or `/etc/machine-id`, and never removes or alters user-installed APT/Flatpak/Snap packages.
- Every replaced system file, old `/opt` stack, old user extension, pre-existing `30-self-heal.conf`, and old `libmutter` is kept under `/var/backups/u2604-upgrade-pre-v124/`.
- Both `--apply` and `--rollback` are safe to repeat.

---

## Step 3 — Verify and optional rollback

```sh
# Read-only status: detected version, /etc/u2604-release stamp, backup state
sudo bash u2604-upgrade-to-v124.sh --status
# Expected: Detected : v1.2.4; backup state=applied

# Optional: restore the exact pre-upgrade state (backup retained; repeatable)
sudo bash u2604-upgrade-to-v124.sh --rollback

# Re-check status after rollback
sudo bash u2604-upgrade-to-v124.sh --status
```

Rollback again stops services cleanly, verifies no live mapped `.so`, restores the old `/opt` stacks, files, user extensions, `libmutter`, pre-existing `30-self-heal.conf` (or removes the added file), and previous `/etc/u2604-release` in reverse order, and removes files/directories newly added by the upgrade (including `u2604-ftun-netns-guard` when it did not exist before). The backup directory `/var/backups/u2604-upgrade-pre-v124/` is retained with state `rolled_back`.

> `tests/test-upgrader.sh` in this release archive (A-repo copy: `container/upgrade/test-upgrader.sh`) builds realistic v1.1.0, v1.2.0, v1.2.1, v1.2.2, and v1.2.3 mock rootfs trees on a PC and verifies zero-write `--status`/`--dry-run`, full `--apply` (including `libmutter-18.so.0.0.0`, `30-self-heal.conf` `0644`, and `u2604-ftun-netns-guard` `0755`), idempotent second `--apply` without clobbering the backup, exact `--rollback`, and byte-identical sentinel user files/credentials. When running it directly from the A repo, extract the archive's `payload/` to `container/upgrade/payload/` first or point `U2604_UPGRADE_PAYLOAD=/path/to/payload` at it (`payload/` contains binary payloads and is not tracked in git).
