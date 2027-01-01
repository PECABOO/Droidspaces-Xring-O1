<a id="top"></a>

# Known Issues and Troubleshooting (v1.2.x)

**[简体中文 (KNOWN-ISSUES-AND-TROUBLESHOOTING.md)](KNOWN-ISSUES-AND-TROUBLESHOOTING.md)** · [Back to README](../README.md) · [Maintainer Guide](MAINTAINER-GUIDE.md) · [Import Guide](README-IMPORT.md)

> Applies to `Droidspaces-Xring-O1` v1.2.0 + the v1.2.1 host module / incremental hotfix pack on Xiaomi Pad 7 Ultra (`jinghu`, XRING O1, Mali-G925-Immortalis MC16).

> [!CAUTION]
> **⛔ KernelSU `android17-6.18`: never mix `kg5` and `kg6` (anti-brick)**
>
> XRING O1 `6.18.21-android17-5-...` belongs to KMI generation 5 (**`kg5`**). After `v3.3.2` (PR #4079), upstream `tiann/KernelSU` split the `android17-6.18` LKM into `kg5` and `kg6`: `kg6` targets `6.18.65` with a changed `task_struct` / `selinux_state` layout, and unknown generations fall back to `kg6`. **Never flash or load a `kg6` LKM on `6.18.21`, and never mix artifacts from both generations** — a mismatch panics the kernel at boot, prevents booting, or hard-bricks the device. Also, when using the `v1.2.6-antibrick` LKM route, do not flash `boot-xring-o1-...img`; use exactly one kernel route.
>
> ```bash
> uname -r   # XRING O1 stock: 6.18.21-android17-5-g284297031c53-abogki553682993-4k -> kg5
> ```
>
> **Safe baseline**: KernelSU official `v3.3.2` is unaffected; when building `main` yourself, confirm the output is `KMI_GENERATION 5` / `kg5` and never flash an unknown-generation artifact.

## 1. Electron / Codex Desktop corruption and scroll ghosting

### Symptom

Electron apps such as Codex Desktop show a regular micro-block grid (about 16 or 32 device px squares) and ghosting from the previous scroll position in a scrolling chat layer; system Chromium, the GNOME desktop, cursor, and window decorations on the same device are clean.

### Root cause

| App | GPU path | Notes |
|---|---|---|
| System Chromium | `/etc/chromium.d/u2604-wayland` → **pure ANGLE → Vulkan → PanVK** | `--ozone-platform=wayland --use-gl=angle --use-angle=vulkan --ignore-gpu-blocklist --use-webgpu-adapter=opengles` |
| Electron | Does not read `/etc/chromium.d/*`; inherits only session env (`ELECTRON_OZONE_PLATFORM_HINT=wayland`) → **ANGLE → GL → Zink → PanVK** | Not stress-tested for heavy partial-swap scrolling in v1.2.0; swap/AFBC timing mismatches produce grid noise and ghosting |

Related: experimental `GPU_STACK=panfrost` requires landscape `3200×2136` (`stride=12800`, `12800 mod 64 = 0`) for 64 B stride alignment. Live re-check 2027-01-02: portrait `2136×3200` Anland buffers have `stride=8544` (`8544 mod 64 = 32`); Valhall linear plane descriptors express row stride in 64 B clumps, so import fails with `MESA: error: WSI pitch not properly aligned` and `Failed to import Anland buffer 0 (2136x3200, stride 8544, offset 0, modifier 0): EGL failed to allocate resources for the requested operation.`, leaving a black screen in a reconnect loop. Root cause is Android-side `com.anland.consumer` allocating by logical width (`2136×4=8544`); container-side `mutter-anland` only imports buffers and cannot reallocate them. The correct fix is to align the Anland consumer allocation width to 16 px (`2136 → 2144`, `pitch=8576`) and rebuild the APK; do not relax the Panfrost driver check (that would silently mis-render). Confirm the default `panvk` stack before investigating (it works around portrait via Zink tiling fallback).

### Workarounds and fixes

| Option | Flags / command |
|---|---|
| Match system Chromium (try first) | `--use-angle=vulkan --use-webgpu-adapter=opengles --ignore-gpu-blocklist` (optionally keep `--ozone-platform=wayland`) |
| Conservative escape hatches | `--disable-gpu-rasterization --disable-partial-raster`; if still broken try `--disable-gpu-compositing`, then `--disable-gpu` as a control |
| v1.2.1 wrapper | `u2604-electron-run /path/to/app`; `U2604_ELECTRON_SAFE=1` adds the conservative flags |
| v1.2.1 desktop entry wrap/rollback | `sudo u2604-electron-run --wrap-desktop /usr/share/applications/<app>.desktop` / `--rollback-desktop ...` (creates `.u2604-bak`) |
| Redacted diagnostic bundle | `u2604-gpu-diag -o /tmp/u2604-gpu-diag.tar.gz` (archive mode `0600`, strips home paths, hostname, email, MAC/IP and serial-like values) |

```bash
u2604-gpu-stack status
u2604-electron-run --print-command /path/to/app --user-arg   # preview injected flags without launching
U2604_ELECTRON_SAFE=1 u2604-electron-run /path/to/app        # conservative flags if corruption persists
ps -eo pid,comm,args | grep -i electron | grep -v grep
tr '\0' '\n' < /proc/<electron-gpu-pid>/environ \
  | grep -E 'ELECTRON_OZONE|GALLIUM|MESA_LOADER|VK_DRIVER|PANVK_KBASE_WAIT_WFE'
```

**Xwayland check**: if `DISPLAY` is set or `xlsclients` prints output, the app fell back to Xwayland and you should inspect the `xwayland-kbase` path; force Wayland with `ELECTRON_OZONE_PLATFORM_HINT=wayland`. The v1.2.1 hardened `xwayland-kbase` defaults to the copy path (`XWL_KBASE_NO_FLIP=1`); set `XWL_KBASE_ALLOW_FLIP=1` explicitly to test flip.

### Codex-input dock / top-bar black flicker (KSU SELinux rule ordering)

If only the dock/top-bar area flashes black or drops frames under input while static windows stay intact, the root cause is KernelSU loading module `sepolicy.rule` files in readdir order: when `u2604_mali_host`'s `allow untrusted_app_34 droidspacesd fd use` is processed before the Droidspaces module declares `type droidspacesd domain`, the rule fails, the Anland consumer cannot receive `droidspacesd`-exported `sync_file` render fences via SCM_RIGHTS, and SurfaceFlinger scans out unfinished frames. The v1.2.1 module adds root-level `post-fs-data.sh` (0755) that re-applies the module's `sepolicy.rule` after all module policies load; the module zip must include it and `customize.sh` explicitly sets 0755. Manual check:

```sh
ls -l /data/adb/modules/u2604_mali_host/post-fs-data.sh   # expect 0755
su -c '/data/adb/ksu/bin/ksud sepolicy apply /data/adb/modules/u2604_mali_host/sepolicy.rule'
```

### Brief black flash in HyperOS freeform windows / physical keyboard typing (`3200×2136 ↔ 3200×2135`)

- **Symptom**: While a HyperOS freeform window (e.g., WeChat) is open over fullscreen Anland, switching pages inside the small window or typing on the physical keyboard occasionally causes the underlying desktop to flash black for 1–2 seconds.
- **Root cause**: HyperOS delivers a 1 px `IME bottom inset` when `VRI-InputMethod` attaches/detaches; Anland's default setting (`keyboard_floating=false`) shrinks `SurfaceView` between `3200×2136` and `3200×2135`, causing Anland to tear down and reconnect its render thread and DMA-BUF pool.
- **Fix**: Open **Anland Settings → Keyboard & Keys → Virtual Keyboard** and turn **OFF** **`Raise desktop when soft keyboard opens`** (`<boolean name="keyboard_floating" value="true" />` in `anland_settings.xml`).

### Bug report template

Copy this template when opening an issue. A **native screenshot** (GNOME Print-Screen or `gnome-screenshot`) is mandatory; phone-camera photos cannot measure the 16/32 px period.

```text
### Environment
- Device / ROM / HyperOS:
- Kernel (uname -r):
- Droidspaces App version:
- Host module u2604_mali_host version/versionCode:
- Hotfix pack: yes/no, apply mode:
- Anland APK: anland-consumer-compat-5.19
- Display: landscape 3200x2136 / portrait / scaling-factor
- GPU stack (`u2604-gpu-stack status` output):

### App
- App name + version + Electron version:
- GPU process argv / environ (filtered lines):
- chrome://gpu: GL_RENDERER / Compositing / Rasterization / Partial Swap / Ozone platform:
- Wayland or Xwayland (`xlsclients`, DISPLAY, WAYLAND_DISPLAY):

### Reproduction and flag matrix
- Steps / expected vs actual:
- Native screenshot (PNG): yes/no; measured grid period (device px): 16 / 32 / unknown
- default / --use-angle=vulkan --use-webgpu-adapter=opengles --ignore-gpu-blocklist /
  --disable-gpu-rasterization / --disable-partial-raster / --disable-gpu-compositing / --disable-gpu:
- Extra env: ANLAND_SKIP_IMPLICIT_SYNC_WAIT / PANVK_KBASE_WAIT_WFE:
```

## 2. Droidspaces v7.6.0 compatibility

| Topic | Handling |
|---|---|
| Keep privileged mode | The v1.2.0 rootfs **must stay `unprivileged=0`**: `xring-card0.service` needs `mknod` for `/dev/dri/card0` (226:0), host input bridges need `/dev/input` `EVIOCGRAB`, and unprivileged mode drops `enable_hw_access` / `enable_android_storage` fallbacks. Do **not** run the App's Convert to unprivileged (`idshift` image migration). |
| Upstream Issue #438: Import rootfs fails | v7.6.0 `rootfs_jail.sh` (`unshare -m -p -f` + bind remount) cannot see the loop mount on some ROMs/kernels and logs `mount: can't find .../rootfs in /proc/mounts`. Existing v1.2.0 containers need no re-import; use the CLI workaround below for new/restored containers. |
| Image still loop-mounted before start | v7.6.0 `refuse_mounted_image()` refuses to start. Stop the container first, then confirm `losetup -j .../rootfs.img` and `grep -F .../rootfs.img /proc/mounts` **both print nothing**; if anything remains, unmount and `losetup -d /dev/block/loopN`. |
| `idmapped_binds` shows 0 | It is the 36th **optional** probe added in v7.6.0. Showing 0 on the `v1.2.6-antibrick` route is expected and does not affect the privileged desktop, PanVK, Anland, USB, or Android storage; report it as "35 required/recommended + 1 optional" and the host preflight marks it `INFO`, not `FAIL`. |
| `bind_mounts=` and audio | `bind_mounts=` accepts only option-free `SRC:DEST` (or known `:ro`/`:rw`/`:owner`); unknown options are rejected. Keep `enable_pulseaudio=0`: v7.6.0 starts host PulseAudio with `--disallow-module-loading`, and container audio uses PipeWire. |
| `xring-card0.sh` | In v1.2.1 it fails soft (exit 0 with a reason if `mknod` is refused) and recreates `/dev/mali0` (10:295) plus `/dev/dri/card0` (226:0) when `devtmpfs=0`; the desktop session retries once before degrading the GPU stack. |

**Config migration commands** (hotfix pack installs into `/data/adb/u2604-mali-host/tools/`):

```sh
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-compat-migrate.sh --dry-run'
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-compat-migrate.sh --apply'
```

**Recommended order after upgrade** (host preflight → migrate → in-container preflight):

```sh
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-host-preflight.sh'
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-compat-migrate.sh --dry-run'
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-compat-migrate.sh --apply'
droidspaces --name=ubuntu2604 run -- sh /usr/local/bin/u2604-v760-preflight.sh
```

**Issue #438 CLI workaround** (bypasses the App's `rootfs_jail.sh`):

```sh
# first push host/create-ubuntu2604.sh from this repo to /data/local/tmp/u2604-host/
su -c 'sh /data/local/tmp/u2604-host/create-ubuntu2604.sh \
  --stage /data/local/tmp/ds-u2604-stage --name ubuntu2604 --no-start'
# --stage needs rootfs.tar.xz and post_extract_fixes.sh from the APK (v7.4.0/v7.6.0 both accepted)
# Or import manually via docs/README-IMPORT.md §3.3 (losetup + tar); v7.6.0-style needs machine-id:
MACHINE_ID=$(tr -d '-\n' < /proc/sys/kernel/random/uuid)
BUSYBOX_PATH=/data/local/Droidspaces/bin/busybox \
  sh /path/to/post_extract_fixes.sh /data/local/tmp/<mountpoint> "$MACHINE_ID"
```

**Pre-start loop-mount check**:

```sh
droidspaces --name=ubuntu2604 stop
losetup -j /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img
grep -F '/data/local/Droidspaces/Containers/ubuntu2604/rootfs.img' /proc/mounts
```

## 3. `u2604_mali_host` v1.2.1: lifecycle gate and `always-on` fallback

Default behavior (`version=v1.2.1`, `versionCode=1210`):

- **Container stopped**: only the gate `u2604-host-gate.sh` stays resident; input, brightness, powersave, GPU boost, and Anland socket daemons are all stopped with zero uinput remnants. The gate polls `/data/local/Droidspaces/Pids/ubuntu2604.pid` and `/proc/<pid>` every 3 s with pure shell builtins — near-zero CPU and read traffic at steady state.
- **Container starts**: within ~3 s the gate starts `anland-sock-watch.sh`, `brightness-supervisor.sh`, `touchpad-grab-supervisor.sh`, `kbd-grab-supervisor.sh`, `u2604-powersave-watch.sh`, and the three-layer gpufreq chain (watchdog → supervisor → boostd) in order.
- **Container stops**: after two confirmed down polls (~6–10 s debounce), it stops all host daemons gracefully using exact pidfile + `/proc/<pid>/cmdline` checks; no broad process-name kills are used.
- The four aarch64 static daemons (`u2604-brightnessd`, `u2604-gpufreq-boostd`, `u2604-kbd-grabd`, `u2604-touchpad-grabd`) plus `u2604-powersave-watch.sh` and `anland-sock-watch.sh` include the idle fixes; the module also ships the read-only helper `u2604-v760-host-preflight.sh`.
- The module root includes `post-fs-data.sh` (0755), which replays the module's `sepolicy.rule` after KernelSU has loaded every module policy; `sepolicy.rule` remains the minimal three `allow` rules.

**Upgrading existing `v1.1.0` / `v1.2.0` / `v1.2.1` / `v1.2.2` / `v1.2.3` / `v1.2.4`**: run `u2604-upgrade-to-v125.sh` for a non-destructive in-place upgrade to `v1.2.5` (no rootfs re-download, no partition flashing, existing configuration kept, upgrades the 6-patch freeze-hardened `libmutter-18.so.0.0.0`, installs `30-self-heal.conf` and `u2604-ftun-netns-guard`, refreshes the T60 `99-perf-trim.conf` and `u2604-touchpad-bridge.service` `Nice=-5`); the `u2604-upgrade-v1.1.0-v1.2.4-to-v1.2.5.tar.xz` bundle is attached to the `v1.2.5` Release. After upgrading, confirm the module contains root-level `post-fs-data.sh` (0755), and confirm `capslock-led@u2604` is enabled (`gnome-extensions enable capslock-led@u2604`).

**Physical Caps Lock LED and bidirectional inheritance**: for the Xiaomi Keyboard only (`name="Xiaomi Keyboard"` and sysfs HID `0006:15d9:00a3`), `u2604-kbd-grabd` writes the HyperOS-verified 66-byte Nanosic frame to `/dev/nanodev0` (OFF `2E 01 FC 62` / ON `2E 01 FD 63`) while keeping standard `EV_LED/LED_CAPSL`; on focus transitions Caps Lock is inherited bidirectionally between HyperOS and Ubuntu (at most one `dumpsys input` MetaState `0x00100000` read per transition, zero idle polling; one on-demand `KEY_CAPSLOCK` write or synthetic key on exit/entry), closing the loop via the `capslock-led@u2604` extension → `u2604-kbd-bridge` → host daemon.

**Touchpad Stop→Start and animations**: dead 1/2-finger input and a 1-finger tap acting as right click after Stop→Start are fixed: host and bridge both use private probe fds (never `EVIOCGKEY` on a shared fd), wait a bounded ≤300 ms for a neutral state and drain before grab/attach, and the bridge restores absinfo resolution before removing the libinput device (no 54/60 leak); the gate clears stale sockets and the `gpufreq-boost.stopping` sentinel on stop/start. Workspace-switch animation defaults to `enable-animations=true`, `settle-ms=300` (ease-out-cubic); `u2604-perf-trim.sh --apply` keeps animations by default and only an explicit `--disable-animations` turns them off.

**`always-on` fallback / switch back to gate** (idempotent, no system restart):

```sh
touch /data/adb/u2604-mali-host/always-on && sh /data/adb/modules/u2604_mali_host/service.sh
rm -f /data/adb/u2604-mali-host/always-on && sh /data/adb/modules/u2604_mali_host/service.sh
```

**Troubleshooting commands**:

```sh
ls -l /data/adb/u2604-mali-host/u2604-host-gate.pid
tail -n 30 /data/local/tmp/mb-sock-ubuntu2604/host-gate.log
ls -l /data/adb/u2604-mali-host/*.pid
su -c 'sh /data/adb/u2604-mali-host/u2604-v760-host-preflight.sh'
```

| Symptom | Check | Action |
|---|---|---|
| Input/brightness daemons survive container stop | `cat /data/local/tmp/mb-sock-ubuntu2604/host-gate.log` | Confirm no old manually started daemons; rerun the v1.2.1 installer or `service.sh` |
| Daemons not started after container start | Exact `ubuntu2604.pid` file and `/proc/<pid>` | Confirm Droidspaces writes the exact pidfile; wait ≤3 s and recheck pidfiles |
| Want legacy always-on mode | Whether the `always-on` sentinel exists | Create/remove the sentinel as above and rerun `service.sh` |
| Old daemons linger after boot | Kernel log or `host-gate.log` | Gate cold start cleans once; `customize.sh` retires old daemons by exact PID on upgrade |
| Dock/top-bar black flicker under Codex input | Whether logcat shows `untrusted_app_34 ... droidspacesd fd use` denials; `/data/adb/modules/u2604_mali_host/post-fs-data.sh` mode | Use the v1.2.1 module containing `post-fs-data.sh` (0755); if needed run `su -c '/data/adb/ksu/bin/ksud sepolicy apply /data/adb/modules/u2604_mali_host/sepolicy.rule'` |
| Physical Caps Lock LED dark or state out of sync | `gnome-extensions info capslock-led@u2604`, `systemctl --user status u2604-kbd-bridge`, host `kbdd.log` | Install and enable the `capslock-led@u2604` extension; confirm the bridge service and host `u2604-kbd-grabd` are running; only Xiaomi Keyboard uses `/dev/nanodev0` |
| 1-finger tap becomes right click / 1-2 finger input dead after Stop→Start | Host `touchpadd.log` (`grab deferred` / `GRABBED ... drained`), container log (`grab attach gate` / `size override`) | Use v1.2.1 components with private probe fds, ≤300 ms neutral gates, ordered absinfo restore and stale-socket cleanup; reinstall the module and restart the container |
| 3-finger workspace animation too fast or absent | `gsettings get org.gnome.desktop.interface enable-animations`, `gsettings get org.gnome.shell.extensions.snappy-swipe-u2604 settle-ms` | Keep `enable-animations=true` and `settle-ms=300`; `u2604-perf-trim.sh` keeps animations by default and only explicit `--disable-animations` turns them off; rerun `u2604-tablet-ux-polish.sh --apply` to reconcile |

> License note: the v1.2.1 host module bundles **no** undeclared-license third-party GPU bridge binary; payloads are the four self-built static daemons and GPL-2.0 `ko/{ch341,cp210x,pl2303}.ko`.

## 4. Zero-flash mitigation for Xiaomi `ftun.ko` `pernet_operations` UAF / double-free

### Symptom and root cause

Under long-running `ubuntu2604` container workloads, both stock GKI and custom kernels can hit random `XR_AP_PANIC` crashes (commonly in `css_rstat_flush`, `destroy_workqueue`, or `put_css_set_locked`). Disassembly confirmed the root cause in Xiaomi's vendor module `ftun.ko` (`tcp-ulp-ftun`): its `pernet_operations` callbacks (`ftun_proc_init` / `ftun_proc_fini`) overwrite a single global `__percpu` pointer `ftun_statistics` on every `net_namespace` creation and unconditionally call `free_percpu(ftun_statistics)` without clearing it to `NULL` on every destruction. This causes repeated double-frees in `mm/percpu.c` and slot aliasing with `css->rstat_cpu`, `wq->cpu_pwq`, and similar dynamic percpu objects (affected live systems may report `4294967296` for all 7 counters in `/proc/net/ftun_stat`).

> [!CAUTION]
> **NEVER run `rmmod ftun` on a live session with multiple `net_namespace`s!** `cleanup_module()` → `unregister_pernet_subsys()` invokes `ftun_proc_fini()` → `free_percpu(ftun_statistics)` for every live `net_namespace`, immediately triggering a deterministic multi-double-free panic.

### Two-layer zero-flash mitigation

1. **Host fail-closed unload (`u2604-ftun-guard.sh`, BusyBox-verified for permanent KSU & locked-BL temp-root)**: invoked from `post-fs-data.sh`, **synchronously** at the top of `service.sh` (before backgrounding `u2604-host-gate.sh` or starting any container), and on gate cold start. Fixed for KernelSU `ASH_STANDALONE=1` where BusyBox `readlink` only accepts a single FILE argument (switched to `ls -ld` + `awk` + `sort -u` to prevent false `unique_netns=0` refusals). It executes `rmmod ftun` only when ALL 6 safety gates pass; otherwise it refuses and logs exact reasons to `/data/adb/u2604-mali-host/ftun-guard.log`:
   - **Permanent KSU**: auto-unloaded cleanly in `post-fs-data.sh` (`UNLOADED`); subsequent `service.sh` sees `ALREADY_ABSENT` (no-op);
   - **Locked-BL temporary root (fully supported)**: verified on-device after HyperOS reached the desktop (`uptime 148.64s`, 1,604 processes, Wi-Fi connected) with `unique_netns=1`, `slab=0/0`, `ftun_stat=all0`, `refcnt=0`, `holders=empty`. Activate temp-root (so `service.sh` runs `--unload` synchronously) **before** starting any container or dynamic `netns`; if a dynamic `netns` already existed, the guard safely refuses hot-unload (`REFUSED`) and Layer 2 takes over automatically;
   - **The 6 safety gates**:
     - `ftun` is present in `/proc/modules` (if absent, logs `ALREADY_ABSENT` and exits `0`);
     - `refcnt == 0`, no dependencies, state is strictly `Live` (not `[permanent]`), and `/sys/module/ftun/holders/` is empty;
     - unique `/proc/[0-9]*/ns/net` targets count is strictly `== 1` (`init_net` only);
     - `/proc/slabinfo` dedicated unmerged `net_namespace` cache shows `active_objs == 0` and `num_objs == 0` (proving no dynamic `netns` has been created since boot);
     - `/proc/net/ftun_stat` exists and all 7 numeric fields are strictly `== 0`;
     - zero active Droidspaces container PIDs or mount directories.
2. **Conditional container systemd generator (`u2604-ftun-netns-guard`)**: installed at `/usr/local/lib/systemd/system-generators/`. When `/proc/net/ftun_stat` does **not** exist (host unloaded `ftun.ko` cleanly), it exits immediately with zero files written, preserving full native `PrivateNetwork=` sandboxing. While `/proc/net/ftun_stat` still exists (before reboot or under temporary root where early unload was refused), it emits volatile runtime drop-ins setting `PrivateNetwork=no` for all 9 units declaring `PrivateNetwork=yes/true` (`accounts-daemon`, `polkit`, `power-profiles-daemon`, `systemd-hostnamed`, `systemd-localed`, `polkit-agent-helper@`, `apport-coredump-hook@`, `fstrim`, `e2scrub@`) without editing `/etc/systemd/system/`.
3. **Standalone universal KSU module**: the release bundle also provides `xring-o1-ftun-fix-ksu-v1.0.zip` (separate log `/data/adb/xring-o1-ftun-fix/ftun-guard.log`) for any XRING O1 device and any container distro, compatible with both permanent KSU and locked-BL temp-root and idempotent alongside `u2604_mali_host`.

```sh
# Read-only safety check (never calls rmmod)
su -c 'sh /data/adb/u2604-mali-host/u2604-ftun-guard.sh --check'
# Verify after reboot (expect no ftun row and no /proc/net/ftun_stat)
su -c 'grep "^ftun " /proc/modules; ls /proc/net/ftun_stat 2>&1; tail -n 10 /data/adb/u2604-mali-host/ftun-guard.log'
```

## 5. Related documents

- [Repository README](../README.md) · [Maintainer Guide](MAINTAINER-GUIDE.md) · [Import Guide](README-IMPORT.md)
- [Perf-trim kit](../container/perf-trim/README.md) · [Mesa `main@1d45bee2` patches](../container/panvk/README.md) · [Xwayland hardening](../container/xwayland/README.md)
- Upstream issue #438: <https://github.com/ravindu644/Droidspaces-OSS/issues/438>
- Droidspaces v7.6.0 advisory GHSA-824j-738g-pfpx: <https://github.com/ravindu644/Droidspaces-OSS/security/advisories/GHSA-824j-738g-pfpx>
