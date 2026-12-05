# Task 4 Engineering Report: PanVK Kernel Log Hygiene (`0xc070803a nr:58`) & Shader Cache Tuning

**Date:** 2026-12-05 (+08:00)  
**Device:** Xiaomi Pad 7 Ultra (`<PRODUCT-MODEL>`, `jinghu`, ADB `<ADB-SERIAL>`) · XRING O1 (`Mali-G925-Immortalis MC16`, `RAW_GPU_ID=0xd8300015`, `shader_present=0x5770677`, `/dev/mali0` CSF uAPI 1.30)  
**Container:** Droidspaces v7.2.0 `ubuntu2604` · Side-by-side Mesa `/opt/u2604-panvk/` (`Alhkxsj/mesa` 26.3.0-devel)

---

## 1. Root Cause

On every Vulkan / Zink context creation on XRING O1, `kbase_csf_group_create()` in `src/panfrost/lib/kmod/kbase_csf.c` checked `pan_kmod_driver_version_at_least(&ctx->dev->driver, 1, 25)` and attempted the newer 112-byte `KBASE_IOCTL_CS_QUEUE_GROUP_CREATE` (`0xc070803a`) before falling back to the 40-byte `KBASE_IOCTL_CS_QUEUE_GROUP_CREATE_1_18` (`0xc028803a`).

Although XRING O1's vendor kernel advertises kbase uAPI **1.30**, it only implements the 40-byte `_1_18` ioctl layout. Each probe returned `ENOTTY` and spammed kernel `dmesg` with:

```text
Unknown ioctl 0xc070803a nr:58
```

Both ioctl layouts pass identical active fields in PanVK (`tiler_mask`, `fragment_mask`, `compute_mask`, `cs_min`, `priority`, `tiler_max`, `fragment_max`, `compute_max`, `csi_handlers` including `BASE_CSF_TILER_OOM_EXCEPTION_FLAG`, and `dvs_buf`).

---

## 2. Changes & Artifacts

1. **Skip 112-byte CSG create probe on XRING O1 + per-context `ENOTTY` caching**:
   - Patch file: `~/build/xring-o1/panvk-kbase/skip-csg-create-112-probe.patch` (also mirrored in container at `/opt/u2604-panvk/scripts/skip-csg-create-112-probe.patch`).
   - `src/panfrost/lib/kmod/kbase_csf.c`:
     - Added `kbase_csf_should_try_group_create_112(ctx)` helper:
       - Skips the 112-byte ioctl on XRING O1 (`pan_prod_id(gpu_id) == PAN_PROD_ID(13, 8, 0)` and `util_bitcount64(shader_present) == 16`), invoking `KBASE_IOCTL_CS_QUEUE_GROUP_CREATE_1_18` directly.
       - On any other GPU where the 112-byte ioctl returns `ENOTTY`, sets `ctx->csg_create_112_unsupported` atomically so subsequent group creations in the same context do not re-probe.
       - Supports explicit diagnostic override via `PANVK_KBASE_CSG_CREATE_1_18=1` (skip) or `PANVK_KBASE_CSG_CREATE_1_18=0` (force probe).
   - `src/panfrost/lib/kmod/tests/kbase_csf_test.c`:
     - Added `test_group_create_112_skip_and_fallback()` covering XRING O1 16-core direct `_1_18` path (verifying `csi_handlers` and `dvs_buf` preservation), non-16-core `ENOTTY` caching, and `PANVK_KBASE_CSG_CREATE_1_18=0/1` overrides.
2. **Shader Cache Limit (`MESA_SHADER_CACHE_MAX_SIZE=2G`)**:
   - Persisted across all entry points: `/opt/u2604-panvk/panvk-run`, `/etc/chromium.d/u2604-wayland`, `/usr/local/bin/ubuntu2604-desktop-session`, and `/etc/profile.d/u2604-mesa-cache.sh`.

---

## 3. Build, Unit Tests & Live Device Verification

- **Incremental build & install**:
  - Rebuilt and installed `/opt/u2604-panvk/lib/libvulkan_panfrost.so` (`SHA256: a5aac53386ff8057bd4a0faa86c7ee0b79ef80d09f75a62eac4f3b9d412917d3`).
  - Pre-patch backup retained at `/opt/u2604-panvk/backup/libvulkan_panfrost.so.pre-csg112-fix`.
- **Unit test suite**:
  - `meson test` (`pan-kmod-host`): **`87/87` OK, `0` Fail** (including `mesa:pan_kmod_kbase_csf` with the new skip/fallback/override cases).
- **Live soak & `dmesg` audit (6+ hours under live PanVK GNOME desktop, Chromium, `vkmark`, `glmark2`, `vkcube`)**:
  - `dmesg | grep -c "Unknown ioctl 0xc070803a"` → **`0`** (zero kernel ioctl errors).
  - GPU fault / MMU fault / hang / reset / panic count → **`0`**.
  - Interactive shell & `gnome-shell` environment verified: `MESA_SHADER_CACHE_MAX_SIZE=2G`.

---

## 4. Rollback

- Restore pre-patch Vulkan ICD atomically:
  `install -m 755 /opt/u2604-panvk/backup/libvulkan_panfrost.so.pre-csg112-fix /opt/u2604-panvk/lib/libvulkan_panfrost.so.new && mv -f /opt/u2604-panvk/lib/libvulkan_panfrost.so.new /opt/u2604-panvk/lib/libvulkan_panfrost.so`
- Or force the 112-byte probe at runtime without replacing binaries: `PANVK_KBASE_CSG_CREATE_1_18=0 panvk-run <cmd>`.
