# Task 5 Engineering Report: XWayland `glamor` Hardware Acceleration Regression on the PanVK Desktop (Auto-Enable + `DRI3` Idle-Fence Fix)

**Date:** 2026-12-05 (+08:00)  
**Device:** Xiaomi Pad 7 Ultra (`<PRODUCT-MODEL>`, `jinghu`, ADB `<ADB-SERIAL>`) · XRING O1 (`Mali-G925-Immortalis MC16`)  
**Container:** Droidspaces v7.2.0 `ubuntu2604` (GNOME Shell 50.1 / `mutter-anland`, PanVK direct-drive stack `/opt/u2604-panvk/`)  
**Scope:** Xwayland 24.1.10 (`/usr/bin/Xwayland`) on the real rootless `DISPLAY=:0`; `gnome-shell` container PID `24833` unchanged throughout the whole verification run (final pass `12:10` +08:00)

---

## 1. Background & Problem

### 1.1 Original Workaround (MaliBridge Desktop)
Under the previous `u2604-mali-bridge` desktop, Xwayland's default `glamor` (Vulkan/EGL) path segfaulted at `0x0` right after `vkbridge` dropped the `pNext` structure type 47 (`pNext: structure type 47 is not bridged; dropped`). To keep WPS Office and the other X11 apps usable, `/usr/bin/Xwayland` was wrapped to **unconditionally inject `-shm`** (software SHM, no glamor) — item #15 of the handoff document.

### 1.2 Re-test on the PanVK Direct-Drive Desktop — Two Key Mechanisms
After the primary desktop was switched to PanVK direct-drive (#16), Xwayland 24.1.10 glamor hardware acceleration was re-tested. Two mechanisms had to be addressed before it actually worked:

1. **No render node inside the container → `XWAYLAND_GBM_DEVICE=/dev/dri/card0`.** The container has no `/dev/dri/renderD128`, and Xwayland's glamor init silently degrades to software rendering:
   ```text
   No usable linux-dmabuf main device, falling back to /dev/dri/renderD128
   wayland-egl: could not open /dev/dri/renderD128 (No such file or directory)
   EGL setup failed, disabling glamor
   Failed to initialize glamor, falling back to sw
   ```
   With `XWAYLAND_GBM_DEVICE=/dev/dri/card0` (already exported by the desktop session, `/usr/local/bin/ubuntu2604-desktop-session`), Xwayland initializes `/opt/u2604-panvk/lib/gbm/dri_gbm.so` + PanVK EGL/Zink and enables `glamor`, `DRI3`, `GLX` and `Present` (`(II) GLX: Initialized glamor GL provider for screen 0`).
2. **`Alhkxsj/mesa` disables the X11 Present idle fence by default → `PANVK_KBASE_DRI3_IDLE_FENCE=1`.** `panvk_wsi.c` sets `x11_no_present_idle_fence = true` by default for Termux:X11 / Winlator compatibility. On a real Xwayland 24.1.10 rootless `:0`, this makes X11 3D clients (`glxgears`, `vkcube --wsi xcb`) hang forever: the client sits in `futex_do_wait`, with the main thread blocked in `x11_acquire_next_image` (`wsi_common_x11.c:2202`) and the event thread in `xcb_wait_for_special_event`. Setting `PANVK_KBASE_DRI3_IDLE_FENCE=1` (standard DRI3 idle fence) resolves it completely, and only affects the X11/DRI3 path — the Wayland WSI path is untouched.

---

## 2. Changes & Artifacts

Host mirrors are stored under `~/build/xring-o1/xwayland-glamor/` and `~/build/xring-o1/panvk-rollout/`.

| Component | Container Path | Host Mirror | Purpose & Rollback |
|---|---|---|---|
| Smart Xwayland wrapper | `/usr/bin/Xwayland` | `~/build/xring-o1/xwayland-glamor/Xwayland` | Replaces the unconditional `-shm` wrapper with smart switching. When `U2604_XWAYLAND_SHM` is unset or `auto`: if `U2604_ACTIVE_GPU_STACK=panvk` **and** `/opt/u2604-panvk/lib/libvulkan_panfrost.so` is readable → glamor is enabled automatically (no `-shm`); if the stack is `bridge` (MaliBridge fallback) → `-shm` is injected automatically to prevent the `vkbridge` crash. `U2604_XWAYLAND_SHM=1` / `0` force software SHM / glamor. The wrapper also does `unset DISPLAY` + `NODEVICE_SELECT=1` + `exec -a Xwayland` so the Vulkan device-select layer never connects back to Xwayland's own uninitialized listening socket (anti-deadlock). Original `-shm` wrapper backed up at `/usr/bin/Xwayland.bak-shm`. |
| `panvk-run` | `/opt/u2604-panvk/panvk-run` (symlinked as `/usr/local/bin/panvk-run`) | `~/build/xring-o1/panvk-rollout/panvk-run` | Exports `PANVK_KBASE_DRI3_IDLE_FENCE="${PANVK_KBASE_DRI3_IDLE_FENCE:-1}"` by default (an explicitly pre-set value is preserved), on top of the existing `VK_DRIVER_FILES` / `VK_ICD_FILENAMES` precedence override. |
| Desktop session | `/usr/local/bin/ubuntu2604-desktop-session` | `~/build/xring-o1/panvk-rollout/ubuntu2604-desktop-session` | The PanVK branch exports `PANVK_KBASE_DRI3_IDLE_FENCE="${PANVK_KBASE_DRI3_IDLE_FENCE:-1}"` and imports it into the `systemd --user` / D-Bus activation environment together with `XWAYLAND_GBM_DEVICE=/dev/dri/card0`; the `bridge` branch `unset`s it and removes it via `systemctl --user unset-environment`. |

---

## 3. Live Verification Results

All tests ran on the **real rootless `DISPLAY=:0`** (mutter's on-demand Xwayland, not a test X server). `gnome-shell` (container PID `24833`) environment confirmed `U2604_ACTIVE_GPU_STACK=panvk`, `PANVK_KBASE_DRI3_IDLE_FENCE=1`, `XWAYLAND_GBM_DEVICE=/dev/dri/card0`; its PID was identical before and after the run.

### 3.1 Rootless Xwayland `:0` + Extensions
- `Xwayland :0 -rootless` (container PID `25963`) came up on demand and loaded `/opt/u2604-panvk/lib/{libvulkan_panfrost.so, libEGL_mesa.so.0.0.0, libgallium-26.3.0-devel.so, libgbm.so.1.0.0, gbm/dri_gbm.so}`.
- `xdpyinfo` on `:0`: `3200×2136`, extensions `DRI3`, `GLX`, `Present`, `MIT-SHM`, `XWAYLAND` all present.

### 3.2 GLX / OpenGL (`panvk-run glxinfo -B`)
- `direct rendering: Yes`, `Accelerated: yes`
- `OpenGL renderer string: zink Vulkan 1.4(Mali-G925-Immortalis MC16 (MESA_PANVK))`
- OpenGL `4.6 (Core Profile)` / `4.6 (Compatibility Profile)` & OpenGL ES `3.2` — `Mesa 26.3.0-devel`

### 3.3 X11 3D Clients (these hung before the idle-fence fix)

| Client | Result | Screenshot (visually verified) |
|---|---|---|
| `panvk-run glxgears` | **585 frames in 5.0 seconds = 116.846 FPS** (synchronized to the 120 Hz refresh) | `~/build/xring-o1/xwayland-glamor/t5-final-glxgears.png` — red / green / blue gears rendered crisply, no corruption |
| `panvk-run vkcube --wsi xcb --c 300` | **`rc=0`, `2.610 s`, `114.92 FPS`** (`Selected GPU 0: Mali-G925-Immortalis MC16, type: IntegratedGpu`) | `~/build/xring-o1/xwayland-glamor/t5-final-vkcube.png` — 3D LunarG cube rotating cleanly, no corruption |

### 3.4 WPS Office (`/usr/bin/wps`)
- Started normally on `:0` (main window `"WPS Office"` `3086×2072+114+64`) and was closed cleanly afterwards.
- Screenshot `~/build/xring-o1/xwayland-glamor/t5-final-wps.png` visually verified: Chinese home page and all UI elements rendered clearly and correctly.

### 3.5 Bridge Safe-Fallback Test
- `U2604_ACTIVE_GPU_STACK=bridge /usr/bin/Xwayland :99` → the wrapper automatically appended `-shm` (`Xwayland :99 -ac -noreset -geometry 640x480 -shm`), so switching back to MaliBridge cannot re-trigger the `vkbridge` `pNext` type 47 crash.

### 3.6 System Health
- 4 custom GNOME extensions (`clock-left@u2604`, `android-brightness@u2604`, `snappy-swipe@u2604`, `dsh-focus@local`) + `ubuntu-dock@ubuntu.com`: all `Enabled: Yes / State: ACTIVE`.
- 5 host daemons all alive (`u2604-mali-bridge`, `u2604-touchpad-grabd`, `u2604-brightnessd`, `anland-sock-watch.sh`, `u2604-gpufreq-boostd`).
- `dmesg`: zero GPU fault / `Unknown ioctl` / segfault.

---

## 4. Rollback

- Temporary (per-launch) software SHM: `U2604_XWAYLAND_SHM=1` (Xwayland runs without glamor/Vulkan).
- Permanent restore of the original `-shm` wrapper: `cp /usr/bin/Xwayland.bak-shm /usr/bin/Xwayland`
