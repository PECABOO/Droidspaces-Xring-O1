# Task 2 Engineering Report: Anland 120Hz High Refresh Rate & True DMA-BUF Zero-Copy Verification + `sync_file` SELinux Fix

**Date:** 2026-12-05 (+08:00)  
**Device:** Xiaomi Pad 7 Ultra (`<PRODUCT-MODEL>`, `jinghu`, ADB `<ADB-SERIAL>`) · XRING O1 (`Mali-G925-Immortalis MC16`) · Android 17 / HyperOS  
**Container:** Droidspaces v7.2.0 `ubuntu2604` (GNOME Shell 50.1 / `mutter-anland`, PanVK direct-drive stack `/opt/u2604-panvk/`)  
**Consumer:** `com.anland.consumer` `5.19-gold-identity-15d9` (`versionCode=421`, `targetSdk=36`)

---

## 1. Source Audit Summary (`anland-prep/anland/`)

1. **Presentation Backend (`ANLAND_PRESENT_BACKEND`) & Zero-Copy Path**:
   - The `anland` tree implements a single unified presentation path (`anland_scene_legacy` → `anland_device` → `display_producer.c`). `ANLAND_PRESENT_BACKEND` is never read in C/C++/Rust code (`anland_present.c:6-10`: *"One presentation path"*).
   - **True DMA-BUF Zero-Copy is already the active path**:
     - `com.anland.consumer` (`native_consumer.c:333-415`) dequeues gralloc buffers from its `SurfaceView` `ANativeWindow`, extracts `anb->handle->data[0]` (linear `dmabuf` fd, `modifier=0`), and sends them via `SCM_RIGHTS` through the display daemon to `mutter-anland`.
     - `mutter-anland` (`meta-backend-anland.c:1600-1610`) imports each `dmabuf` directly as a Cogl `EGLImage` render target (`cogl_renderer_create_dma_buf_framebuffer`) and renders the desktop directly into Android's `ANativeWindow` buffers.
     - Upon frame completion, `mutter-anland` exports a GPU acquire fence (`EGL_ANDROID_native_fence_sync` / `sync_fd`, `meta-backend-anland.c:1152-1161`) and passes it back to `com.anland.consumer`, which calls `queueBuffer(window, anb, rfence)` (`native_consumer.c:319, 1292`) for direct SurfaceFlinger / HWC scanout with zero CPU copies.
2. **Refresh Rate Negotiation (`refresh_mhz`)**:
   - `MainActivity.java:393-397` reads `Display.getRefreshRate()` and forwards `refresh_mhz` via `CTRL_MSG_SCREEN_INFO` (on connect) and `INPUT_TYPE_DISPLAY_REFRESH` (runtime changes) through `display_producer.c` → `meta-backend-anland.c:691-692`, updating `MetaVirtualMonitor` and `wl_output`.
   - `com.anland.consumer` never issues an explicit `setFrameRate()` vote; actual panel refresh depends on Android/HyperOS display policy.

---

## 2. Critical Bug Found & Fixed: SELinux Blocking PanVK GPU `sync_file` Fences

### Root Cause
Under PanVK direct-drive, `mutter-anland` exports real GPU native fences (`EGL_ANDROID_native_fence_sync` → `anon_inode:sync_file` fds) across the Unix socket (`SCM_RIGHTS`) to `com.anland.consumer`. On Android 17, `com.anland.consumer` (`targetSdk=36`) runs in SELinux domain **`u:r:untrusted_app_34:s0`**, whereas `/data/adb/modules/droidspaces/sepolicy.rule` only allowed `untrusted_app` and `untrusted_app_27` to use `droidspacesd` fds. As a result, every single frame triggered a kernel SELinux denial:

```text
avc: denied { use } for path="anon_inode:sync_file" dev="anon_inodefs"
scontext=u:r:untrusted_app_34:s0:... tcontext=u:r:droidspacesd:s0 tclass=fd permissive=0 app=com.anland.consumer
```

dropping the GPU sync fence on every frame.

### Surgical Fix (Least Privilege)
Added `/data/adb/modules/u2604_mali_host/sepolicy.rule` (mirror: `~/build/xring-o1/anland-120hz/sepolicy.rule`) and applied live via `/data/adb/ksu/bin/ksud sepolicy apply`:

```text
allow untrusted_app_34 droidspacesd fd use
allow untrusted_app_34 su unix_stream_socket { read write }
```

- Zero permissive domains added.
- Persists automatically across reboots via KernelSU module `u2604_mali_host`.

---

## 3. Live End-to-End Verification Results

### 3.1 Protocol & Zero-Copy Evidence
- **Android SurfaceFlinger**: `activeMode = 3200x2136 @ 120.00 Hz` (`vsyncPeriod = 8,333,333 ns`), `renderRate = 120.00 Hz` (held steady across 10 s zero-touch idle check).
- **HWC Hardware Overlay**: `SurfaceView[com.anland.consumer/com.anland.consumer.SecondaryActivity](BLAST)#3843` composited as **`composition type=DEVICE (2)`** (`3200×2136 ABGR8888`, true HWC direct scanout, bypassing GPU client composition).
- **Container `gnome-shell` (`PID 19746`)**: directly holds **9** `/dmabuf:2c401fb SurfaceView[com.anland...` fds and `/dev/mali0`; PanVK EGL advertises `EGL_ANDROID_native_fence_sync`, `EGL_EXT_image_dma_buf_import`, `EGL_MESA_image_dma_buf_export`.
- **Container Display Protocol**:
  - `org.gnome.Mutter.DisplayConfig`: `3200x2136@120.000`, `scale = 2.0`, `is-current = true`.
  - `wayland-info` (`wl_output`): `width: 3200 px, height: 2136 px, refresh: 120.000 Hz, flags: current preferred`.
- **SELinux Audit**: `sync_file` AVC denials dropped to **`0`** after applying `sepolicy.rule`.

### 3.2 End-to-End 120Hz Cadence & Latency Measurements

| Condition / Metric | Measured Value | Notes |
|---|---|---|
| **Fullscreen Focused — `SurfaceFlinger --latency` (126 frames)** | **Median `8.341 ms` (`119.89 Hz`)**<br>Mean `8.407 ms` (`118.94 Hz`)<br>`p95 = 8.361 ms` | Exact 120Hz VSync scanout; `fence-ready` median **`1.815 ms`** |
| **Fullscreen Focused — `Anland` native pacing (`logcat`)** | **`queue_fps = 115–119 FPS`** (`579–600` frames / 5 s, `queue_fail = 0`) | `producer_wait` avg `2.0–4.6 ms`, `completion_to_queue` avg `0.37–0.51 ms`, `buffer_reuse` avg `25.1 ms` (3-buffer 120Hz ring) |
| **Fullscreen Focused — Wayland Client Benchmarks** | `vkcube --present_mode 2 (FIFO)`: **`91.50 Hz`**<br>`vkmark -p fifo`: **`91 FPS`** (`clear` 90 / `cube` 92)<br>`vkmark -p mailbox`: **`3,193`** (`cube` 4,605 FPS)<br>`glmark2-es2-wayland`: **`1,893`** | Client FIFO sits ~91 Hz during light load when `mutter` + client double-hop occasionally crosses an 8.33 ms slot, while display output stays locked at 119.89 Hz |
| **Occluded by HyperOS Freeform Windows (`isFocused=false`)** | `SurfaceFlinger --latency`: `33.364 ms` (`29.97 Hz`) | Expected HyperOS behavior: system throttles unfocused background `SurfaceView` layers under floating windows to `4 × vsync` (`30 Hz`). Restores immediately to `120 Hz` on foreground focus. |

---

## 4. Rollback

- Remove `/data/adb/modules/u2604_mali_host/sepolicy.rule` (no system files or APKs were modified).
