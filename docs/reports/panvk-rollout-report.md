# Task 1 Engineering Report: PanVK kbase + Zink/kopper Full Rollout (Apps, Chromium & GNOME Desktop)

**Date:** 2026-12-05 (+08:00)  
**Device:** Xiaomi Pad 7 Ultra (`<PRODUCT-MODEL>`, `jinghu`, ADB `<ADB-SERIAL>`) · XRING O1 (`Mali-G925-Immortalis MC16`)  
**Container:** Droidspaces v7.2.0 `ubuntu2604` (Ubuntu 26.04.1 LTS arm64, GNOME Shell 50.1 / `mutter-anland`)  
**Side-by-side GPU Stack:** `/opt/u2604-panvk/` (`Alhkxsj/mesa` 26.3.0-devel PanVK 1.4 + Zink/kopper + EGL/GLES/GL)

---

## 1. Summary

Completed the staged rollout of the isolated `/opt/u2604-panvk/` direct-drive GPU stack to CLI wrappers, Chromium, Wine/Box64 launchers, and the primary GNOME 50 desktop session, with clean one-command rollback and zero modifications to system Mesa 26.2.4, `nosnap.pref`, or `u2604-mali-bridge`.

Two real integration bugs surfaced during live verification and were fixed at the root:

1. **Vulkan loader precedence hijack under bridge desktop**: `ubuntu2604-desktop-session` exported `VK_DRIVER_FILES=/usr/share/vulkan/icd.d/90-droidbridge.json`, which overrides `VK_ICD_FILENAMES`. The original `panvk-run` only set `VK_ICD_FILENAMES`, so invoking `panvk-run` inside a bridge desktop silently fell back to `u2604-mali-bridge`. Fixed by explicitly overriding both `VK_DRIVER_FILES` and `VK_ICD_FILENAMES` and stripping `/opt/mali-stack/*` from `LD_LIBRARY_PATH`.
2. **Chromium ANGLE `EGL_NOT_INITIALIZED` (error 12289) on PanVK**: On XRING O1 (no `/dev/dri/renderD*`), Chromium Ozone Wayland relies on `eglQueryDevicesEXT()` (`EGL_PLATFORM_DEVICE_EXT`). Because `/opt/u2604-panvk` builds `-Dgallium-drivers=zink` without `softpipe`/`llvmpipe`, `src/egl/main/egldevice.c:502` gated the software/zink device behind `#ifdef HAVE_SWRAST`, returning 0 EGL devices despite `platform_device.c:305` natively supporting `zink`. Fixed with a 1-line patch (`#if defined(HAVE_SWRAST) || defined(HAVE_ZINK)`), atomic `.so` replacement, and cleanup of stray `/etc/chromium.d/` backup files.

---

## 2. Changes & Artifacts

All host mirrors are stored under `~/build/xring-o1/panvk-rollout/` and `~/build/xring-o1/panvk-kbase/`.

| Component | Container Path | Purpose & Opt-out / Rollback |
|---|---|---|
| `panvk-run` + symlink | `/opt/u2604-panvk/panvk-run` → `/usr/local/bin/panvk-run` | Overrides `VK_DRIVER_FILES` + `VK_ICD_FILENAMES`, cleans `/opt/mali-stack/*` from `LD_LIBRARY_PATH`, sets `MESA_SHADER_CACHE_MAX_SIZE=2G`. Backup: `panvk-run.bak-pre-rollout`. |
| Chromium env config | `/etc/chromium.d/u2604-wayland` | Enables PanVK + Zink/kopper by default for `/usr/bin/chromium`. Single-launch opt-out: `U2604_CHROMIUM_PANVK=0 chromium`. Backup moved outside dir to `/etc/u2604-chromium-wayland.bak-pre-panvk`. |
| Wine/Box64 wrappers | `/usr/local/bin/wine-mali`, `/usr/local/bin/wine64-box` | Routes through `/opt/u2604-panvk/panvk-run` by default. Opt-out: `U2604_WINE_PANVK=0`. Backups: `*.bak-pre-panvk`. |
| Desktop GPU stack switch | `/usr/local/bin/u2604-gpu-stack`, `/usr/local/bin/ubuntu2604-desktop-session`, `/usr/local/bin/switch-desktop`, `/etc/ubuntu2604-desktop.conf` | Adds `GPU_STACK=panvk\|bridge` switch (`sudo u2604-gpu-stack <status\|panvk\|bridge>`) with automatic fallback to `bridge` if `/opt/u2604-panvk` is absent. Cleanly stops `gnome-session.target` before restarting `desktop-session.service` (eliminating `TransactionIsDestructive`). Backups: `*.bak-pre-panvk`. |
| Mesa shader cache default | `/etc/profile.d/u2604-mesa-cache.sh` | Sets `MESA_SHADER_CACHE_MAX_SIZE=2G` for interactive login shells as well as desktop sessions. |
| EGL Device patch | `~/build/xring-o1/panvk-kbase/egl-device-expose-zink.patch` → `/opt/u2604-panvk/lib/libEGL_mesa.so.0.0.0` | Exposes EGL Device #0 when `HAVE_ZINK` is built (`src/egl/main/egldevice.c:502`). Atomic install SHA256: `15a72f6a0e1b2ed18be67aa709e97bf6de83120556bfec6232b8240d8270ab6e`. Backup: `/opt/u2604-panvk/backup/libEGL_mesa.so.0.0.0.pre-egldevice-fix`. |

---

## 3. Live Verification Results

### 3.1 `panvk-run` Precedence & EGL Device Platform
- Under inherited `VK_DRIVER_FILES=/usr/share/vulkan/icd.d/90-droidbridge.json` + `LD_LIBRARY_PATH=/opt/mali-stack/...`:
  - `panvk-run vulkaninfo --summary` resolves `Mali-G925-Immortalis MC16`, `driverName = panvk`, `apiVersion = 1.4.0`, `Mesa 26.3.0-devel`.
  - `panvk-run eglinfo -B` exposes `Device platform: Device #0` with `OpenGL core profile renderer: zink Vulkan 1.4(Mali-G925-Immortalis MC16 (MESA_PANVK))`, OpenGL 4.6 / `Mesa 26.3.0-devel`.

### 3.2 Chromium Hardware Acceleration (PanVK ON vs Opt-out OFF)
- **PanVK ON (`U2604_CHROMIUM_PANVK=1`, default, even under bridge env)**:
  - GPU process (`PID 18718`) stays alive with **0 ANGLE/EGL errors**, mapping:
    - `/opt/u2604-panvk/lib/libEGL_mesa.so.0.0.0`
    - `/opt/u2604-panvk/lib/libgallium-26.3.0-devel.so`
    - `/opt/u2604-panvk/lib/libvulkan_panfrost.so`
- **PanVK OFF (`U2604_CHROMIUM_PANVK=0`)**:
  - GPU process (`PID 19116`) cleanly falls back to `/opt/mali-stack/2026.11.12-v1/...` + `libvulkan_droidbridge.so`.

### 3.3 GNOME 50 Desktop Primary Switch & Benchmarks
- Clean round-trip `u2604-gpu-stack bridge` → `u2604-gpu-stack panvk`:
  - Zero `TransactionIsDestructive` errors in `journalctl -u desktop-session.service`.
  - Active `gnome-shell` (`PID 19746`) maps `/opt/u2604-panvk/lib/{libEGL_mesa.so.0.0.0, libgallium-26.3.0-devel.so, libvulkan_panfrost.so}` with zero `libvulkan_droidbridge.so`.
  - `u2604-mali-bridge` remains alive for fallback while idle (CPU time stayed flat at `00:34:09` during PanVK desktop idle window).
  - Windowed `glmark2-es2-wayland` (800×600) under PanVK desktop: `GL_RENDERER = zink Vulkan 1.4(Mali-G925-Immortalis MC16 (MESA_PANVK))`, `[build] 1,776 FPS`, `[texture] 2,384 FPS`, **Score: 2,079**.
- **Visual & Isolation Verification**:
  - Screenshot `~/build/xring-o1/panvk-rollout/task1-final-desktop.png` visually inspected: 2× crisp rendering, top-left notch-avoiding clock (`clock-left@u2604`), Ubuntu Dock, and DSH desktop shortcut intact with no artifacts.
  - All 4 custom GNOME extensions (`clock-left@u2604`, `android-brightness@u2604`, `snappy-swipe@u2604`, `dsh-focus@local`) + `ubuntu-dock@ubuntu.com`: `Enabled: Yes / State: ACTIVE`.
  - All host daemons running (`u2604-mali-bridge`, `u2604-touchpad-grabd`, `u2604-brightnessd`, `anland-sock-watch.sh`).
  - `snapd` installed count: `0`; `/etc/apt/preferences.d/nosnap.pref` intact; system `/usr/lib/aarch64-linux-gnu/libEGL_mesa.so.0` MD5 unchanged (`cfef0c16532065bb5ab1f10f239d0dde`).

---

## 4. Rollback Commands

- Desktop back to MaliBridge: `sudo u2604-gpu-stack bridge`
- Single Chromium run on MaliBridge: `U2604_CHROMIUM_PANVK=0 chromium`
- Single Wine run on MaliBridge: `U2604_WINE_PANVK=0 wine-mali ...`
- Revert `libEGL_mesa.so.0.0.0` patch: atomically install `/opt/u2604-panvk/backup/libEGL_mesa.so.0.0.0.pre-egldevice-fix` over `/opt/u2604-panvk/lib/libEGL_mesa.so.0.0.0`.
