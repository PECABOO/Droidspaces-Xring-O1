# PanVK (`Alhkxsj/mesa` kbase) on XRING O1 (`Mali-G925-Immortalis MC16`) — Engineering Report

**Date:** 2026-12-04  
**Device:** Xiaomi Pad 7 Ultra (`<PRODUCT-MODEL>`, serial `<ADB-SERIAL>`)  
**SoC / GPU:** XRING O1 — `Mali-G925-Immortalis 16 cores r0p1 0x0D080300`  
**Kernel / OS:** Android 17 / GKI `6.18.21-android17-5-g284297031c53-abogki553682993-4k`, Droidspaces `ubuntu2604` (Ubuntu 26.04.1 LTS arm64 on Anland Wayland)  
**Upstream Source:** `https://github.com/Alhkxsj/mesa` (`main` @ `ccb8bdf`)

---

## 1. Executive Summary

`Alhkxsj/mesa` (PanVK with `pan_kmod` kbase CSF backend) was probed, minimally patched (1 line for XRING O1's 16-core `shader_present`), natively compiled on-device (`-O3`), installed strictly side-by-side into `/opt/u2604-panvk/`, and verified live as user `ubuntu` on the Xiaomi Pad 7 Ultra without touching system Mesa, `/usr/share/vulkan/icd.d/`, `nosnap.pref`, `u2604-mali-bridge`, or `gnome-shell`.

- **Hardware & UAPI compatibility:** XRING O1 exposes CSF kbase UAPI **1.30** (`RAW_GPU_ID = 0xd8300015`, 16 shader cores `0x5770677`, 48-bit VA, `COHERENCY_NONE`, `/dev/dma_heap/system` accessible). Only `kbase_kmod_supports_panvk()`'s hardcoded `== 12` core count check blocked XRING O1.
- **Vulkan 1.4 & Features:** `Mali-G925-Immortalis MC16` enumerates with Vulkan **1.4.0**, **188 device extensions** (`VK_EXT_descriptor_buffer`, `VK_EXT_shader_viewport_index_layer`, `VK_KHR_swapchain`, `VK_KHR_timeline_semaphore`, etc.), `textureCompressionBC = true` (BC1–BC7 GPU compute decode), `tessellationShader = true`, `geometryShader = true`, and `multiViewport = true`.
- **Performance vs `u2604-mali-bridge`:**
  - `vkmark --winsys headless` (800×600, 4 scenes): **9,572** vs **505** (**19.0×** faster).
  - `vkmark --winsys wayland -p mailbox` (800×600, 4 scenes): **1,064** vs **382** (**2.79×** faster).
  - `glmark2-es2-wayland --off-screen` via Zink (800×600, 3 scenes): **733** vs **476** (**1.54×** faster).
  - `glmark2-es2-wayland` windowed (800×600, 3 scenes) via system Mesa 26.2.4 Zink: **211** vs **194** (both capped ~200 FPS by system Mesa 26.2.4 `dri2_wl_kopper`).
- **Stability:** 0 kernel GPU hangs, MMU faults, or job faults; 0 crashes in `u2604-mali-bridge` or `gnome-shell`; default Vulkan/GL unchanged when `VK_ICD_FILENAMES` is unset.

---

## 2. XRING O1 `/dev/mali0` kbase ABI Probe

### Device Node & Permissions
- **Android host:** `crw-rw-rw- 1 system graphics 10, 295 /dev/mali0`
- **Container (`ubuntu2604`):** `crw-rw----+ 1 root droidspaces-gpu 10, 295 /dev/mali0`
- **User `ubuntu` (`uid=1000`):** member of `droidspaces-gpu(786)`, `video(44)`, `render(990)`. Both `/dev/mali0` (`O_RDWR`) and `/dev/dma_heap/system` (`O_RDONLY`) open cleanly as `ubuntu`.

### Probed ioctl & GPU Properties (`mali_probe2.c`)

| Probe Item | XRING O1 Result | `Alhkxsj/mesa` Expectation / Behavior |
|---|---|---|
| `KBASE_IOCTL_VERSION_CHECK_CSF({0,0})` | `major=1, minor=30` | Matches `dev->driver.version == 1.30` |
| `KBASE_IOCTL_VERSION_CHECK` (JM) | `EPERM` (CSF-only driver) | Expected |
| `KBASE_IOCTL_SET_FLAGS(0)` & `BASE_MEM_MAP_TRACKING_HANDLE` | `OK` | Matches |
| `KBASE_GPUPROP_RAW_GPU_ID` (55) | `0xd8300015` (`arch=13, prod_major=8, prod_minor=3, status=5`) | `pan_prod_id() == PAN_PROD_ID(13, 8, 0)` |
| `PRODUCT_ID` / `MAJOR` / `MINOR` / `STATUS` | `0xd830`, `r0p1`, status `0` | Matches |
| `KBASE_GPUPROP_RAW_CORE_FEATURES` (30) | `0x50000004` (`gpu_variant = 4`) | Matches `gpu_variant == 4` |
| `KBASE_GPUPROP_RAW_GPU_FEATURES` (85) | `0xf` (`bit 2 = 1`, ray intersection) | Matches `(gpu_features & (1ull << 2))` |
| `KBASE_GPUPROP_RAW_SHADER_PRESENT` (25) | `0x5770677` (`popcount = 16`, `last_bit = 27`) | **Blocked** by `== 12` in `kbase_kmod.c:865` |
| `KBASE_GPUPROP_RAW_MMU_FEATURES` (32) | `0x2830` (`va_bits = 48`) | Matches `va_bits == 48` |
| `KBASE_GPUPROP_RAW_MEM_FEATURES` (31) | `0x301` | Expected |
| `KBASE_GPUPROP_RAW_COHERENCY_MODE` (60) | `31` (`COHERENCY_NONE`) | `has_ace_lite = false`; uses userspace `dc cvac/civac` or `MEM_SYNC` |
| `KBASE_IOCTL_CS_GET_GLB_IFACE` | `version=0x30a0000`, `group_num=8`, `total_stream_num=64`, `cs_slots=16`, `work_regs=127`, `suspend_size=27712` | Matches `cs_slots > 3 && cs_slots <= 16` |
| `/sys/devices/platform/mgm` | Absent (`0`) | `kbase_kmod.c:356-362` cleanly sets `gpu_mem_group = 0` |
| `kbase_kmod.c` L320 (`MEM_EXEC_INIT`) | Skipped (`is_csf && driver >= 1.9`) | No patch needed |

---

## 3. Patch Applied

Only one minimal change was required in `src/panfrost/lib/kmod/kbase_kmod.c` (mirrored at `~/build/xring-o1/panvk-kbase/xring-o1-16core.patch`), relaxing the 12-core MT6991 guard to `>= 10` (matching `G925-Immortalis` `min_core_count = 10` in `src/panfrost/model/pan_model.c` and preserving the 9-core `0x1ff` negative check in `kbase_kmod_test.c`):

```diff
diff --git a/src/panfrost/lib/kmod/kbase_kmod.c b/src/panfrost/lib/kmod/kbase_kmod.c
index 8bcc565..37fd4aa 100644
--- a/src/panfrost/lib/kmod/kbase_kmod.c
+++ b/src/panfrost/lib/kmod/kbase_kmod.c
@@ -862,7 +862,7 @@ kbase_kmod_supports_panvk(const struct pan_kmod_dev *dev)
           dev->driver.version.major == 1 && dev->driver.version.minor == 30 &&
           pan_prod_id(dev->props.gpu_id) == PAN_PROD_ID(13, 8, 0) &&
           dev->props.gpu_variant == 4 &&
-          util_bitcount64(dev->props.shader_present) == 12 &&
+          util_bitcount64(dev->props.shader_present) >= 10 &&
           (dev->props.gpu_features & (1ull << 2)) &&
           MMU_FEATURES_VA_BITS(dev->props.mmu_features) == 48;
 }
```

---

## 4. Side-by-Side Build & Artifacts

### Meson Configuration (inside `ubuntu2604`, `/opt/u2604-panvk/build`)
```sh
meson setup /opt/u2604-panvk/build /opt/u2604-panvk/src/mesa \
  -Dprefix=/opt/u2604-panvk -Dlibdir=lib \
  -Dplatforms=wayland,x11 -Dvulkan-drivers=panfrost -Dgallium-drivers= \
  -Dpanfrost-kmds=kbase,panthor -Dllvm=enabled -Dpanfrost-disassemble=true \
  -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Degl=disabled -Dglx=disabled \
  -Dvalgrind=disabled -Dbuild-tests=true \
  -Dbuildtype=debugoptimized -Doptimization=3 -Db_ndebug=true
```
- Build dependencies detected: GCC `15.2.0`, LLVM `21.1.8`, `glslangValidator` `16.2.0` (`PANVK_HAS_BC_EMU=1` enabled), `libdrm` `2.4.134`, `wayland-client` `1.24.0`, `wayland-protocols` `1.47`.
- **Ninja build:** `1417/1417` targets succeeded.
- **Host unit tests (`pan-kmod-host`):** **87/87 OK, 0 Fail**.

### Installed Artifacts (`/opt/u2604-panvk/`)
- `/opt/u2604-panvk/lib/libvulkan_panfrost.so` (170,989,952 bytes, SHA256 `afb9c1edd7d01d36cfca361c4e4163f7d1494a64e2ead54152fb1e8a1efa8999`)
- `/opt/u2604-panvk/libvulkan_panfrost.so` (symlink to `lib/libvulkan_panfrost.so`)
- `/opt/u2604-panvk/panfrost_icd.aarch64.json` (`api_version: 1.4.352`, `library_arch: 64`, `library_path: /opt/u2604-panvk/libvulkan_panfrost.so`)
- Host staging/scripts/patch: `~/build/xring-o1/panvk-kbase/`

---

## 5. Live Verification & Benchmarks (as user `ubuntu`)

All PanVK runs used:
```sh
VK_ICD_FILENAMES=/opt/u2604-panvk/panfrost_icd.aarch64.json \
PANVK_KBASE_DEVICE=/dev/mali0 \
PAN_KMOD_RESTRICT_TO_BACKENDS=kbase \
PANVK_KBASE_WSI_NATIVE=1
```

### `vulkaninfo` Summary & Capabilities
- **Device:** `Mali-G925-Immortalis MC16` (`vendorID = 0x13b5`, `deviceID = 0xd8300015`, `INTEGRATED_GPU`)
- **Driver:** `panvk` (`DRIVER_ID_MESA_PANVK`), `apiVersion = 1.4.0`, `driverVersion = 26.2.99`, `driverInfo = Mesa 26.3.0-devel`, `conformanceVersion = 0.0.0.0`
- **Extensions (188 total):** `VK_EXT_descriptor_buffer`, `VK_EXT_shader_viewport_index_layer`, `VK_KHR_swapchain`, `VK_KHR_swapchain_maintenance1`, `VK_KHR_swapchain_mutable_format`, `VK_KHR_timeline_semaphore`, etc.
- **Features & Limits:** `textureCompressionBC = true`, `tessellationShader = true`, `geometryShader = true`, `multiViewport = true`, `maxViewports = 16`, `maxUniformBufferRange = 2147483648`.

### Functional & Render Checks
- `vkcube --wsi wayland --c 60`: rendered 60 frames cleanly on `Mali-G925-Immortalis MC16`, exit `0`.
- `es2gears_wayland` (Zink + PanVK kbase): ran 4s cleanly without errors.
- `eglinfo -B` (Zink + PanVK kbase, Wayland & Surfaceless): `OpenGL 4.6 (Core & Compatibility, GLSL 4.60)` and `OpenGL ES 3.2 (GLSL ES 3.20)` on `zink Vulkan 1.4(Mali-G925-Immortalis MC16 (MESA_PANVK))`, exposing `GL_EXT_texture_compression_s3tc`, `GL_EXT_texture_compression_s3tc_srgb`, `GL_ARB_texture_compression_rgtc`, `GL_ARB_texture_compression_bptc`.

### Benchmark Comparison: PanVK kbase vs `u2604-mali-bridge`

| Benchmark (800×600) | Scene / Metric | PanVK kbase (`MC16`) | `u2604-mali-bridge` (`r49p1`) | Ratio |
|---|---|---:|---:|---:|
| `vkmark --winsys headless` | `clear` (1.5s) | 8,633 FPS | 476 FPS | 18.1× |
| `vkmark --winsys headless` | `cube` (1.5s) | 14,937 FPS | 627 FPS | 23.8× |
| `vkmark --winsys headless` | `texture` (1.5s) | 9,133 FPS | 463 FPS | 19.7× |
| `vkmark --winsys headless` | `shading:phong` (1.5s) | 5,588 FPS | 455 FPS | 12.3× |
| **`vkmark --winsys headless`** | **Total Score** | **9,572** | **505** | **19.0×** |
| `vkmark --winsys wayland -p mailbox` | `clear` (2.0s) | 963 FPS | 339 FPS | 2.84× |
| `vkmark --winsys wayland -p mailbox` | `cube` (2.0s) | 1,110 FPS | 434 FPS | 2.56× |
| `vkmark --winsys wayland -p mailbox` | `texture` (2.0s) | 1,028 FPS | 391 FPS | 2.63× |
| `vkmark --winsys wayland -p mailbox` | `shading:phong` (2.0s) | 1,155 FPS | 367 FPS | 3.15× |
| **`vkmark --winsys wayland -p mailbox`** | **Total Score** | **1,064** | **382** | **2.79×** |
| `glmark2-es2-wayland --off-screen` (Zink) | `build` (1.5s) | 813 FPS | 471 FPS | 1.73× |
| `glmark2-es2-wayland --off-screen` (Zink) | `texture` (1.5s) | 708 FPS | 543 FPS | 1.30× |
| `glmark2-es2-wayland --off-screen` (Zink) | `shading:phong` (1.5s) | 682 FPS | 419 FPS | 1.63× |
| **`glmark2-es2-wayland --off-screen`** | **Total Score** | **733** | **476** | **1.54×** |
| `glmark2-es2-wayland` windowed (Zink) | `build` / `texture` / `phong` (2.0s) | 193 / 246 / 197 | 205 / 197 / 185 | — |
| **`glmark2-es2-wayland` windowed** | **Total Score** | **211** | **194** | **1.09×** |

---

## 6. System Isolation & Kernel Health

- **Kernel `dmesg`:** 0 GPU hangs, 0 MMU/translation faults, 0 job faults. Observed `mali e9f80000.gpu: Unknown ioctl 0xc070803a nr:58` when `kbase_csf.c` probes the 112-byte `KBASE_IOCTL_CS_QUEUE_GROUP_CREATE` before falling back to `KBASE_IOCTL_CS_QUEUE_GROUP_CREATE_1_18`.
- **Services & System Mesa:** `u2604-mali-bridge`, `u2604-touchpad-grabd`, `u2604-brightnessd`, `anland-sock-watch.sh`, and `gnome-shell` remained running without crashes. `/usr/share/vulkan/icd.d/90-droidbridge.json`, `/usr/share/vulkan/icd.d/panfrost_icd.json`, and `/etc/apt/preferences.d/nosnap.pref` are untouched.
- **Unset `VK_ICD_FILENAMES` check:** `vulkaninfo --summary` and `eglinfo -B` continue to resolve `Mali-G925-Immortalis` (`DRIVER_ID_ARM_PROPRIETARY`, `v1.r49p1-04eac0`).

---

## 7. Gaps & Adoption Assessment

### Gaps Found
1. **`PANVK_KBASE_WSI_NATIVE=1` required under Wayland:** When both `PANVK_KBASE_WSI_NATIVE` and `PANVK_KBASE_WSI_SW` are unset while `WAYLAND_DISPLAY=wayland-0` is present, `vulkaninfo --summary` segfaults because `panvk_physical_device.c:497-500` omits physical-device WSI entrypoints.
2. **Kernel ioctl `nr:58` fallback noise:** XRING O1 kbase 1.30 rejects the 112-byte `CS_QUEUE_GROUP_CREATE` (`0xc070803a`), emitting `Unknown ioctl` into `dmesg` on each context/queue group creation before falling back to `_1_18`.
3. **Windowed Zink bottlenecked by system Mesa `26.2.4`:** Container Mesa `26.2.4` lacks `Alhkxsj/mesa`'s `dri2_wl_kopper` `.swap_interval` / non-throttled swapbuffer fixes, keeping windowed `glmark2-es2-wayland` around ~200 FPS despite huge Vulkan offscreen gains.
4. **Unverified surfaces:** X11 (`DISPLAY=:0`) failed to connect from `su - ubuntu` for both drivers, so Xwayland DRI3 WSI was not tested live; Khronos Vulkan CTS and Wine/DXVK game workloads have not yet been run on XRING O1 16-core.

### Verdict
**Ready for side-by-side / opt-in adoption for Vulkan and headless compute/render workloads** (`19.0×` headless Vulkan and `2.79×` Wayland Vulkan speedup, full Vulkan 1.4 + BC1–BC7 + `descriptor_buffer`, 0 GPU faults). **Not yet recommended to replace `u2604-mali-bridge` as the sole system driver** until `Alhkxsj/mesa`'s EGL/Zink/kopper stack is also built side-by-side (or packaged), `CS_QUEUE_GROUP_CREATE` probe fallback is guarded cleanly, the missing-WSI-env segfault is prevented, and Xwayland DRI3 + CTS/DXVK workloads are validated on XRING O1.
