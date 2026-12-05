# PanVK kbase WSI segfault fix + full Alhkxsj/mesa EGL/Zink/kopper side-by-side stack on XRING O1 — Engineering Report

**Date:** 2026-12-04
**Device:** Xiaomi Pad 7 Ultra (`<PRODUCT-MODEL>`, serial `<ADB-SERIAL>`)
**SoC / GPU:** XRING O1 — `Mali-G925-Immortalis 16 cores r0p1 0x0D080300` (`/dev/mali0`, kbase CSF UAPI 1.30)
**Kernel / OS:** Android 17 / GKI `6.18.21-android17-5-g284297031c53-abogki553682993-4k`, Droidspaces `ubuntu2604` (Ubuntu 26.04.1 LTS arm64, Anland Wayland)
**Upstream source:** `https://github.com/Alhkxsj/mesa` (`main` @ `ccb8bdf`, Mesa `26.3.0-devel`)
**Side-by-side install root:** `/opt/u2604-panvk/` (container) · host mirror: `~/build/xring-o1/panvk-kbase/`
**Previous report:** `~/build/xring-o1/panvk-kbase-xringo1-report.md` (gaps 1 and 3 are closed here)

---

## 0. Executive summary

| Goal | Result |
|---|---|
| **1. `PANVK_KBASE_WSI_NATIVE` segfault** | **Fixed at the root.** `vulkaninfo --summary` under Wayland with *both* `PANVK_KBASE_WSI_NATIVE` and `PANVK_KBASE_WSI_SW` **unset** now exits **0** and enumerates `Mali-G925-Immortalis MC16` / Vulkan 1.4.0 (crash detector `LD_PRELOAD` reports 0 signals). Explicit `PANVK_KBASE_WSI_NATIVE=0` (WSI fully off) and `PANVK_KBASE_WSI_SW=1` (software present path) are honoured and also exit 0. Patch: `panvk-kbase/fix-kbase-wsi-segfault.patch` (8 files, +209/−31). |
| **2. Full EGL / GLES / GL / GLX / Zink / kopper + PanVK stack in `/opt/u2604-panvk`** | **Built, unit-tested (87/87), installed.** `eglinfo -B` via `panvk-run` reports **Mesa 26.3.0-devel** (not the system 26.2.4) on `zink Vulkan 1.4(Mali-G925-Immortalis MC16 (MESA_PANVK))`, OpenGL 4.6 / GLES 3.2. Wrapper: `/opt/u2604-panvk/panvk-run <cmd>`. |
| **3. Windowed Zink bottleneck** | **Closed.** `glmark2-es2-wayland` windowed 800×600 (build/texture/phong, 2 s each): **786** (new stack) vs **230** (live re-measurement, system Mesa 26.2.4 Zink + same PanVK) vs **206** (`u2604-mali-bridge`) → **3.4× / 3.8×**. Off-screen: **718** vs 667 vs 474 (1.08× / 1.51×). |
| **Isolation** | System Mesa 26.2.4, `/usr/share/vulkan/icd.d/*`, glvnd JSONs, `nosnap.pref`, services untouched; unset-env `vulkaninfo`/`eglinfo` still resolve the stock `DRIVER_ID_ARM_PROPRIETARY` driver / system llvmpipe. 0 GPU hangs / MMU faults / job faults / panics during the verification workload. |
| **⚠ Incident (honest disclosure)** | During the investigation the tablet **kernel-panicked and rebooted twice** (17:58:54 and 18:10:20 CST). I never issued a reboot. Forensics (§7): a **stock-kernel memcg rstat NULL-deref race** (`css_rstat_flush` / `css_rstat_updated`) triggered by **cgroup churn from short-lived `droidspaces run` invocations** — unrelated to Mali/PanVK. All services auto-recovered (new PIDs); no project artefacts were lost (the patch, scripts and the previous-library backup written before the panics were intact afterwards — unsaved state in unrelated desktop apps is outside what I can verify). Afterwards all work was done in **8 batched `run` sessions** with 0 further panics. **Test C's "original PIDs" requirement therefore cannot be met for the pre-reboot PIDs** — the post-reboot PIDs (18:10:22) stayed alive and unchanged through the end. |

---

## 1. WSI segfault — exact root cause

### 1.1 Reproduction (before the fix, old library `afb9c1ed…`)

```
$ export XDG_RUNTIME_DIR=/run/user/1000 WAYLAND_DISPLAY=wayland-0; unset DISPLAY PANVK_KBASE_WSI_NATIVE PANVK_KBASE_WSI_SW
$ VK_ICD_FILENAMES=/opt/u2604-panvk/panfrost_icd.aarch64.json PANVK_KBASE_DEVICE=/dev/mali0 PAN_KMOD_RESTRICT_TO_BACKENDS=kbase vulkaninfo --summary
Segmentation fault (exit 139)
'DISPLAY' environment variable not set... skipping surface info
WARNING: panvk is not a conformant Vulkan implementation, testing use only.
```

Backtrace captured with a tiny `LD_PRELOAD` SIGSEGV reporter (`panvk-kbase/segvbt.c` → `/opt/u2604-panvk/tools/segvbt.so`, no gdb in the container):

```
===== segvbt: signal 11 (Segmentation fault) pid 40368  si_addr=(nil) =====
  pc=(nil)  lr=0x648c86bf48  sp=0x7fc6a56930  x29(fp)=0x7fc6a56970      <-- PC = 0: call through a NULL function pointer
  #00 vulkaninfo  +0x00bbf48  (caller = vulkaninfo itself, not the loader, not PanVK)
```

Disassembly of the call site (`objdump -d /usr/bin/vulkaninfo`, aarch64):

```
   bbf14: ldr  x0, [x21, #8]
   bbf24: ldr  x2, [x19, #56]          ; arg2 = VkSurfaceKHR
   bbf28: mov  w1, w23                 ; arg1 = queueFamilyIndex (uint32)
   bbf2c: ldr  x4, [x25, #152]         ; arg4 = function pointer stored by vulkaninfo  == NULL
   bbf30: mov  x0, x27                 ; arg0 = VkPhysicalDevice
   bbf34: ldr  x3, [x28, #56]          ; arg3 = &VkBool32  (present_support.back().second)
   bbf40: sub  x3, x3, #0x8
   bbf44: blr  x4                      ; <-- SIGSEGV, return address bbf48
   bbf48: mov  w20, w0                 ; VkResult
   bbf4c: cbnz w0, bc030               ; THROW_VK_ERR on failure
```

Signature `(VkPhysicalDevice, uint32_t, VkSurfaceKHR, VkBool32*) → VkResult` = **`vkGetPhysicalDeviceSurfaceSupportKHR`**, called per queue family from `AppQueueFamilyProperties` in `vulkaninfo/vulkaninfo.h` (Vulkan-Tools) for every surface whose creation succeeded:

```cpp
for (const auto& surface_ext : surface_extensions) {
    if (surface_ext.surface == VK_NULL_HANDLE) continue;
    present_support.push_back({surface_ext.name, VK_FALSE});
    VkResult err = vkGetPhysicalDeviceSurfaceSupportKHR(physical_device, queue_index, surface_ext.surface,
                                                        &present_support.back().second);
```

### 1.2 Why the pointer is NULL — an inconsistency inside PanVK-kbase

The kbase instance advertised the whole `VK_KHR_surface` family at **instance** level and let surfaces be created, but withdrew the **physical-device** side of that same extension when the two env vars were unset:

| Layer | Before the fix (env vars unset) | Source |
|---|---|---|
| Instance extensions | `KHR_surface`, `KHR_wayland_surface`, `KHR_xcb_surface`, `KHR_xlib_surface`, `KHR_get_surface_capabilities2`, `KHR_surface_maintenance1`, `EXT_surface_maintenance1`, `EXT_swapchain_colorspace`, `EXT_headless_surface` **always advertised** | `panvk_kbase_instance_extensions`, `panvk_instance.c:213-241` |
| Instance entry points | `vkCreateWaylandSurfaceKHR` etc. (`wsi_instance_entrypoints`) **always registered** → `vulkaninfo` creates a real `wl_surface` surface | `panvk_CreateInstance`, `panvk_instance.c:356-359` |
| Physical-device entry points | `wsi_physical_device_entrypoints` (`vkGetPhysicalDeviceSurfaceSupportKHR`, `…SurfaceCapabilitiesKHR`, `…SurfaceFormatsKHR`, `…SurfacePresentModesKHR`, `…SurfaceCapabilities2KHR`, `…SurfaceFormats2KHR`) **omitted** | `panvk_physical_device.c:495-501` |
| `wsi_device` | not created | `panvk_physical_device.c:519-528` |
| Device extensions / entry points | `KHR_swapchain` + `wsi_device_entrypoints` omitted | `panvk_kbase_device.c:193`, `panvk_vX_device.c:550-556` |

With the dispatch slot NULL, the ICD does not provide `vkGetPhysicalDeviceSurfaceSupportKHR`; the loader therefore hands the application a NULL pointer for it (observed: the pointer `vulkaninfo` stored for this entry is NULL — `x4 = [x25,#152] == 0`), and `vulkaninfo` calls it unconditionally → `pc=0`. (Mesa's `vkGetInstanceProcAddr` resolves physical-device names from the driver's tables; the kbase physical device left every `wsi_physical_device_entrypoints` slot NULL.) Per the Vulkan spec, the `vkGetPhysicalDeviceSurface*KHR` commands belong to the **`VK_KHR_surface` instance extension** and must be present for every physical device of an instance that enables it — so the spec-violating state is the half-enabled one, not the "WSI on" state.

### 1.3 The fix — one source of truth, WSI on by default

`fix-kbase-wsi-segfault.patch` introduces `enum panvk_kbase_wsi_mode` + `panvk_kbase_wsi_mode()` and derives **every** kbase WSI decision from it (capabilities, physical-device entry points, `panvk_wsi_init`, device entry points, SW-vs-native selection, and the instance extension table):

| `PANVK_KBASE_WSI_NATIVE` | `PANVK_KBASE_WSI_SW` | Mode | Physical device |
|---|---|---|---|
| unset | unset | **`NATIVE` (new default)** | surface + swapchain entry points registered, `wsi_device` created (dma-heap export path) |
| `1` (any value ≠ `0`) | anything | `NATIVE` | same (native keeps precedence over SW, as before) |
| unset / `0` | `1` | `SW` | same, software presentation path (`wsi_device_options.sw_device`) |
| **`0`** | unset / `0` | **`DISABLED`** | no WSI entry points, no `KHR_swapchain`, **and the instance stops advertising the surface family** (`panvk_kbase_no_wsi_instance_extensions`) — so applications never reach a NULL slot |

Before the patch `PANVK_KBASE_WSI_NATIVE=0` actually *enabled* the native path (only `!= NULL` was checked); `=0` now means off, matching the `PANVK_KBASE_WSI_KCPU_FENCES` convention. Non-kbase (panthor) devices are untouched (WSI always on).

Files touched: `panvk_kbase_device.h/.c`, `panvk_instance.c`, `panvk_physical_device.c`, `panvk_wsi.c`, `panvk_vX_device.c`, and the two unit tests (`panvk_kbase_device_test.c`: new `test_wsi_mode()`; `panvk_kbase_physical_device_test.c`: functional `panvk_wsi_init` stub + default/override matrix). `meson test --suite pan-kmod-host`: **87/87 OK** (`panvk_kbase_device`, `panvk_kbase_physical_device` included).

### 1.4 Patch diff (verbatim, `panvk-kbase/fix-kbase-wsi-segfault.patch`)

```diff
--- a/src/panfrost/vulkan/panvk_kbase_device.h
+++ b/src/panfrost/vulkan/panvk_kbase_device.h
@@ -25,6 +25,36 @@
    PANVK_KBASE_SELECTION_INVALID,
 };
 
+/* WSI mode of a kbase physical device.
+ *
+ * The instance always routes surface creation through wsi_instance_entrypoints
+ * and, for an explicit kbase selection, advertises the VK_KHR_surface family of
+ * instance extensions (see panvk_kbase_instance_extensions).  The kbase
+ * physical device therefore has to register the matching physical-device WSI
+ * entry points and VK_KHR_swapchain in lock-step, otherwise any
+ * vkGetPhysicalDeviceSurface*KHR query goes through a NULL dispatch slot and
+ * crashes the application (e.g. "vulkaninfo --summary" under Wayland).
+ *
+ * WSI is consequently enabled by default.  Only an explicit
+ * PANVK_KBASE_WSI_NATIVE=0 (without PANVK_KBASE_WSI_SW=1) withdraws it; the
+ * instance extension table is adjusted accordingly in that case. */
+enum panvk_kbase_wsi_mode {
+   PANVK_KBASE_WSI_DISABLED, /* PANVK_KBASE_WSI_NATIVE=0, no PANVK_KBASE_WSI_SW=1 */
+   PANVK_KBASE_WSI_SW,       /* PANVK_KBASE_WSI_SW=1: software presentation */
+   PANVK_KBASE_WSI_NATIVE,   /* default / PANVK_KBASE_WSI_NATIVE=1: dma-heap export */
+};
+
+#ifdef HAVE_PAN_KMOD_KBASE
+enum panvk_kbase_wsi_mode panvk_kbase_wsi_mode(void);
+#else
+static inline enum panvk_kbase_wsi_mode
+panvk_kbase_wsi_mode(void)
+{
+   /* Without the kbase backend the question is moot; keep WSI on. */
+   return PANVK_KBASE_WSI_NATIVE;
+}
+#endif
+
 enum panvk_kbase_selection panvk_kbase_select_device(
    const char *path, const char *restriction, char selected[PANVK_KBASE_PATH_SIZE]);
 VkResult panvk_kbase_open_device(const char *path,
--- a/src/panfrost/vulkan/panvk_kbase_device.c
+++ b/src/panfrost/vulkan/panvk_kbase_device.c
@@ -102,6 +102,33 @@
 }
 
 static bool
+kbase_env_flag(const char *name)
+{
+   /* Same convention as PANVK_KBASE_WSI_KCPU_FENCES: unset or "0" means off,
+    * anything else means on. */
+   const char *option = getenv(name);
+   return option && strcmp(option, "0") != 0;
+}
+
+enum panvk_kbase_wsi_mode
+panvk_kbase_wsi_mode(void)
+{
+   /* PANVK_KBASE_WSI_NATIVE selects the native dma-heap export path and keeps
+    * precedence over PANVK_KBASE_WSI_SW when both switches are set. */
+   if (kbase_env_flag("PANVK_KBASE_WSI_NATIVE"))
+      return PANVK_KBASE_WSI_NATIVE;
+   if (kbase_env_flag("PANVK_KBASE_WSI_SW"))
+      return PANVK_KBASE_WSI_SW;
+   /* Switching the native path explicitly off without opting into the
+    * software path leaves the kbase device without WSI. */
+   if (getenv("PANVK_KBASE_WSI_NATIVE"))
+      return PANVK_KBASE_WSI_DISABLED;
+   /* Default: WSI stays on so the kbase physical device always matches the
+    * VK_KHR_surface family advertised at instance level. */
+   return PANVK_KBASE_WSI_NATIVE;
+}
+
+static bool
 valid_device_path(const char *path)
 {
    static const char prefix[] = "/dev/mali";
@@ -190,8 +217,7 @@
    const bool api12 = !rollback_1_0 && !rollback_1_1;
    const bool api13 = api12 && !rollback_1_2;
    const bool api14 = api13 && !rollback_1_3;
-   const bool wsi_enabled = getenv("PANVK_KBASE_WSI_SW") != NULL ||
-                            getenv("PANVK_KBASE_WSI_NATIVE") != NULL;
+   const bool wsi_enabled = panvk_kbase_wsi_mode() != PANVK_KBASE_WSI_DISABLED;
 
    if (extensions) {
       *extensions = (struct vk_device_extension_table){0};
--- a/src/panfrost/vulkan/panvk_instance.c
+++ b/src/panfrost/vulkan/panvk_instance.c
@@ -239,6 +239,30 @@
    .KHR_wayland_surface = true,
 #endif
 };
+
+/* The same table with the surface family withdrawn.  It is used when kbase
+ * WSI is explicitly disabled (PANVK_KBASE_WSI_NATIVE=0): the physical device
+ * then registers neither the surface query entry points nor VK_KHR_swapchain,
+ * so the instance must not advertise surface creation either, otherwise
+ * applications end up calling vkGetPhysicalDeviceSurface*KHR through a NULL
+ * dispatch slot.  WSI is on by default (see panvk_kbase_wsi_mode()). */
+static const struct vk_instance_extension_table panvk_kbase_no_wsi_instance_extensions = {
+   .KHR_device_group_creation = true,
+   .KHR_get_physical_device_properties2 = true,
+   .KHR_external_memory_capabilities = true,
+   .KHR_external_semaphore_capabilities = true,
+   .KHR_external_fence_capabilities = true,
+   .EXT_debug_report = true,
+   .EXT_debug_utils = true,
+};
+
+static const struct vk_instance_extension_table *
+panvk_kbase_instance_extension_table(void)
+{
+   return panvk_kbase_wsi_mode() == PANVK_KBASE_WSI_DISABLED
+             ? &panvk_kbase_no_wsi_instance_extensions
+             : &panvk_kbase_instance_extensions;
+}
 #endif
 
 static VkResult
@@ -367,7 +391,7 @@
       return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (instance->kbase.selection == PANVK_KBASE_SELECTION_EXPLICIT)
-      extensions = &panvk_kbase_instance_extensions;
+      extensions = panvk_kbase_instance_extension_table();
 #endif
    result = vk_instance_init(&instance->vk, extensions,
                              &dispatch_table, pCreateInfo, pAllocator);
@@ -442,7 +466,7 @@
 #ifdef HAVE_PAN_KMOD_KBASE
    if (os_get_option("PANVK_KBASE_DEVICE")) {
       return vk_enumerate_instance_extension_properties(
-         &panvk_kbase_instance_extensions, pPropertyCount, pProperties);
+         panvk_kbase_instance_extension_table(), pPropertyCount, pProperties);
    }
 #endif
    return vk_enumerate_instance_extension_properties(
--- a/src/panfrost/vulkan/panvk_physical_device.c
+++ b/src/panfrost/vulkan/panvk_physical_device.c
@@ -37,13 +37,16 @@
 #include "panvk_physical_device.h"
 #include "panvk_wsi.h"
 
+/* Self-contained (enum + inline fallback) so the WSI mode can be consulted
+ * even when the kbase backend is not built. */
+#include "panvk_kbase_device.h"
+
 #include "pan_afbc.h"
 #include "pan_compiler.h"
 #include "pan_props.h"
 
 #if defined(HAVE_PAN_KMOD_KBASE)
 #include "kmod/kbase_kmod.h"
-#include "panvk_kbase_device.h"
 #include "panvk_kbase_dvfs.h"
 #include "panvk_kbase_timeline.h"
 #endif
@@ -493,10 +496,17 @@
    vk_physical_device_dispatch_table_from_entrypoints(
       &dispatch_table, &panvk_physical_device_entrypoints, true);
    /* The physical-device WSI entry points are needed whenever a surface can
-    * exist at all, which for kbase means the software presentation path. */
-   if (!panvk_physical_device_uses_kbase(device) ||
-       getenv("PANVK_KBASE_WSI_SW") != NULL ||
-       getenv("PANVK_KBASE_WSI_NATIVE") != NULL)
+    * exist at all.  Surface creation is an instance-level entry point which is
+    * always registered, and the kbase instance advertises the VK_KHR_surface
+    * family of instance extensions, so the surface query entry points have to
+    * be registered in lock-step: leaving their dispatch slots NULL turns any
+    * vkGetPhysicalDeviceSurface*KHR call (e.g. the per-queue-family query
+    * issued by vulkaninfo) into a call through a NULL function pointer.
+    * WSI is therefore enabled by default for kbase and only withdrawn by an
+    * explicit PANVK_KBASE_WSI_NATIVE=0 (see panvk_kbase_wsi_mode()). */
+   const bool wsi_enabled = !panvk_physical_device_uses_kbase(device) ||
+                            panvk_kbase_wsi_mode() != PANVK_KBASE_WSI_DISABLED;
+   if (wsi_enabled)
       vk_physical_device_dispatch_table_from_entrypoints(
          &dispatch_table, &wsi_physical_device_entrypoints, false);
 
@@ -516,12 +526,12 @@
 
    device->vk.supported_sync_types = device->sync_types;
 
-   /* WSI is normally skipped for kbase because it has no dma-buf exporter.
-    * With the software presentation path enabled it can still work, so allow
-    * opting in while the path is being verified. */
-   if (!panvk_physical_device_uses_kbase(device) ||
-       getenv("PANVK_KBASE_WSI_SW") != NULL ||
-       getenv("PANVK_KBASE_WSI_NATIVE") != NULL) {
+   /* WSI used to be skipped for kbase because it has no dma-buf exporter.
+    * The native path (dma-heap export) and the software presentation path are
+    * selected through panvk_kbase_wsi_mode(); only with the mode explicitly
+    * disabled is no wsi_device created, in which case the instance extension
+    * table has been withdrawn accordingly as well. */
+   if (wsi_enabled) {
       result = panvk_wsi_init(device);
       if (result != VK_SUCCESS)
          goto fail;
--- a/src/panfrost/vulkan/panvk_wsi.c
+++ b/src/panfrost/vulkan/panvk_wsi.c
@@ -18,6 +18,7 @@
 #include "panvk_wsi.h"
 #include "panvk_instance.h"
 #include "panvk_physical_device.h"
+#include "panvk_kbase_device.h"
 
 #include "vk_util.h"
 #include "wsi_common.h"
@@ -237,12 +238,13 @@
       to_panvk_instance(physical_device->vk.instance);
    VkResult result;
 
-   /* Software presentation is opt-in via PANVK_KBASE_WSI_SW.
-    * PANVK_KBASE_WSI_NATIVE selects the native X11/DRI3 path instead, which
-    * relies on the dma-heap export path. */
+   /* Software presentation is opt-in via PANVK_KBASE_WSI_SW=1.
+    * PANVK_KBASE_WSI_NATIVE (the default) selects the native X11/DRI3 path
+    * instead, which relies on the dma-heap export path.  The mode is
+    * evaluated once for all kbase WSI decisions in panvk_kbase_wsi_mode(). */
    const bool sw_device =
-      getenv("PANVK_KBASE_WSI_SW") != NULL &&
-      getenv("PANVK_KBASE_WSI_NATIVE") == NULL;
+      panvk_physical_device_uses_kbase(physical_device) &&
+      panvk_kbase_wsi_mode() == PANVK_KBASE_WSI_SW;
 
    /* Termux:X11 and Winlator present raw dma-buf FDs through the DRI3
     * PixmapFromBuffers request with a private modifier (1274) and do not
--- a/src/panfrost/vulkan/panvk_vX_device.c
+++ b/src/panfrost/vulkan/panvk_vX_device.c
@@ -547,11 +547,12 @@
       &dispatch_table, &panvk_per_arch(device_entrypoints), PAN_ARCH > 9);
    vk_device_dispatch_table_from_entrypoints(&dispatch_table,
                                              &panvk_device_entrypoints, false);
-   /* Swapchain entry points are only registered when WSI is actually set up;
-    * for kbase that means the software presentation path. */
+   /* Swapchain entry points are registered whenever the physical device set
+    * up WSI; for kbase that is the default (native path) or the explicit
+    * software presentation path, see panvk_kbase_wsi_mode().  They must stay
+    * in sync with the physical-device side in panvk_physical_device.c. */
    if (!panvk_physical_device_uses_kbase(physical_device) ||
-       getenv("PANVK_KBASE_WSI_SW") != NULL ||
-       getenv("PANVK_KBASE_WSI_NATIVE") != NULL)
+       panvk_kbase_wsi_mode() != PANVK_KBASE_WSI_DISABLED)
       vk_device_dispatch_table_from_entrypoints(&dispatch_table,
                                                 &wsi_device_entrypoints, false);
 #ifdef HAVE_PAN_KMOD_KBASE
--- a/src/panfrost/vulkan/tests/panvk_kbase_device_test.c
+++ b/src/panfrost/vulkan/tests/panvk_kbase_device_test.c
@@ -190,6 +190,55 @@
 }
 
 static void
+test_wsi_mode(void)
+{
+   struct vk_device_extension_table ext;
+
+   /* Default: the native WSI path is on so that the kbase physical device
+    * always registers the surface query entry points matching the
+    * VK_KHR_surface family advertised at instance level. */
+   unsetenv("PANVK_KBASE_WSI_NATIVE");
+   unsetenv("PANVK_KBASE_WSI_SW");
+   assert(panvk_kbase_wsi_mode() == PANVK_KBASE_WSI_NATIVE);
+   memset(&ext, 0, sizeof(ext));
+   panvk_kbase_physical_device_capabilities(&ext, NULL);
+   assert(ext.KHR_external_memory_fd && ext.KHR_swapchain &&
+          ext.KHR_swapchain_mutable_format && ext.KHR_swapchain_maintenance1 &&
+          ext.KHR_incremental_present && ext.KHR_present_id &&
+          ext.KHR_present_wait && ext.EXT_hdr_metadata);
+
+   /* Explicit override: PANVK_KBASE_WSI_NATIVE=0 withdraws the swapchain
+    * family together with the WSI entry points. */
+   setenv("PANVK_KBASE_WSI_NATIVE", "0", 1);
+   assert(panvk_kbase_wsi_mode() == PANVK_KBASE_WSI_DISABLED);
+   memset(&ext, 0, sizeof(ext));
+   panvk_kbase_physical_device_capabilities(&ext, NULL);
+   assert(ext.KHR_external_memory_fd && !ext.KHR_swapchain &&
+          !ext.KHR_swapchain_mutable_format &&
+          !ext.KHR_swapchain_maintenance1 && !ext.KHR_present_id &&
+          !ext.KHR_present_wait && !ext.EXT_hdr_metadata);
+
+   /* PANVK_KBASE_WSI_SW=1 opts into the software presentation path and is
+    * honoured even with the native switch off, PANVK_KBASE_WSI_NATIVE=1 keeps
+    * precedence when both are set and PANVK_KBASE_WSI_SW=0 alone falls back
+    * to the native default. */
+   setenv("PANVK_KBASE_WSI_SW", "1", 1);
+   assert(panvk_kbase_wsi_mode() == PANVK_KBASE_WSI_SW);
+   memset(&ext, 0, sizeof(ext));
+   panvk_kbase_physical_device_capabilities(&ext, NULL);
+   assert(ext.KHR_swapchain && ext.KHR_present_wait);
+   setenv("PANVK_KBASE_WSI_NATIVE", "1", 1);
+   assert(panvk_kbase_wsi_mode() == PANVK_KBASE_WSI_NATIVE);
+   setenv("PANVK_KBASE_WSI_SW", "0", 1);
+   unsetenv("PANVK_KBASE_WSI_NATIVE");
+   assert(panvk_kbase_wsi_mode() == PANVK_KBASE_WSI_NATIVE);
+
+   /* Restore the explicit "off" state expected by test_policy(). */
+   setenv("PANVK_KBASE_WSI_NATIVE", "0", 1);
+   unsetenv("PANVK_KBASE_WSI_SW");
+}
+
+static void
 test_policy(void)
 {
    struct panvk_physical_device device = {0};
@@ -780,12 +829,17 @@
 int
 main(void)
 {
-   unsetenv("PANVK_KBASE_WSI_NATIVE");
+   /* WSI is on by default for kbase (panvk_kbase_wsi_mode()).  test_policy()
+    * encodes the capability surface without the swapchain family, so switch
+    * WSI explicitly off for it; the default and the override matrix are
+    * covered by test_wsi_mode(). */
+   setenv("PANVK_KBASE_WSI_NATIVE", "0", 1);
    unsetenv("PANVK_KBASE_WSI_SW");
    unsetenv("PANVK_KBASE_EXPERIMENT");
    test_selection();
    test_open();
    test_enumerate();
+   test_wsi_mode();
    test_policy();
    return 0;
 }
--- a/src/panfrost/vulkan/tests/panvk_kbase_physical_device_test.c
+++ b/src/panfrost/vulkan/tests/panvk_kbase_physical_device_test.c
@@ -103,16 +103,23 @@
    destroyed++;
 }
 
+static struct wsi_device fake_wsi_device;
+
+/* Minimal stand-in for the real WSI: physical_device_init() must call it
+ * whenever the kbase device advertises VK_KHR_swapchain. */
 VkResult
 panvk_wsi_init(struct panvk_physical_device *device)
 {
-   abort();
+   assert(!device->vk.wsi_device);
+   device->vk.wsi_device = &fake_wsi_device;
+   return VK_SUCCESS;
 }
 
 void
 panvk_wsi_finish(struct panvk_physical_device *device)
 {
-   abort();
+   assert(device->vk.wsi_device == &fake_wsi_device);
+   device->vk.wsi_device = NULL;
 }
 
 struct vk_sync_type
@@ -172,7 +179,8 @@
    fixture_init(&instance);
    struct panvk_physical_device device = {0};
    assert(panvk_physical_device_init_kbase(&device, &instance, "/dev/mali0") == VK_SUCCESS);
-   assert(device.vk.instance == &instance.vk && device.model && !device.vk.wsi_device);
+   assert(device.vk.instance == &instance.vk && device.model &&
+          device.vk.wsi_device == &fake_wsi_device);
    assert(device.vk.properties.apiVersion == VK_API_VERSION_1_4);
    const uint64_t frequency = device.kmod.dev->props.timestamp_frequency;
    const double period = frequency ? 1e9 / frequency : 0;
@@ -184,9 +192,11 @@
    assert(device.vk.supported_sync_types[1] == &panvk_kbase_timeline_sync_type &&
           !device.vk.supported_sync_types[2]);
    assert(device.vk.supported_features.timelineSemaphore && !device.vk.supported_features.sparseBinding);
-   /* dma-buf import is implemented; the swapchain only appears with WSI. */
+   /* dma-buf import is implemented; WSI (and hence the swapchain) is on by
+    * default so the surface query entry points match the VK_KHR_surface
+    * family advertised by the kbase instance extension table. */
    assert(device.vk.supported_extensions.KHR_external_memory_fd &&
-          !device.vk.supported_extensions.KHR_swapchain);
+          device.vk.supported_extensions.KHR_swapchain);
    assert(device.csf.tiler.chunk_size == 2 * 1024 * 1024);
    uint32_t count = 1;
    VkQueueFamilyProperties2 family = {.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2};
@@ -276,10 +286,45 @@
    assert(destroyed == 5);
    unsetenv("PANVK_KBASE_EXPERIMENT");
 
+   /* WSI mode switches.  Default: the kbase device stays consistent with the
+    * VK_KHR_surface family advertised at instance level. */
+   assert(panvk_kbase_wsi_mode() == PANVK_KBASE_WSI_NATIVE);
+   /* An explicit PANVK_KBASE_WSI_NATIVE=0 withdraws WSI from the device (and
+    * the instance table, see panvk_kbase_instance_extension_table()). */
+   setenv("PANVK_KBASE_WSI_NATIVE", "0", 1);
+   assert(panvk_kbase_wsi_mode() == PANVK_KBASE_WSI_DISABLED);
+   memset(&device, 0, sizeof(device));
+   assert(panvk_physical_device_init_kbase(&device, &instance, "/dev/mali0") == VK_SUCCESS);
+   assert(device.vk.instance == &instance.vk && !device.vk.wsi_device);
+   assert(!device.vk.supported_extensions.KHR_swapchain &&
+          !device.vk.supported_extensions.KHR_swapchain_maintenance1 &&
+          !device.vk.supported_extensions.KHR_present_id);
+   panvk_physical_device_finish(&device);
+   assert(destroyed == 6);
+   /* PANVK_KBASE_WSI_SW=1 is still honoured with the native switch off. */
+   setenv("PANVK_KBASE_WSI_SW", "1", 1);
+   assert(panvk_kbase_wsi_mode() == PANVK_KBASE_WSI_SW);
+   memset(&device, 0, sizeof(device));
+   assert(panvk_physical_device_init_kbase(&device, &instance, "/dev/mali0") == VK_SUCCESS);
+   assert(device.vk.wsi_device == &fake_wsi_device &&
+          device.vk.supported_extensions.KHR_swapchain);
+   panvk_physical_device_finish(&device);
+   assert(destroyed == 7);
+   /* PANVK_KBASE_WSI_SW=0 alone falls back to the native default and the
+    * native switch keeps precedence when both are set. */
+   setenv("PANVK_KBASE_WSI_SW", "0", 1);
+   unsetenv("PANVK_KBASE_WSI_NATIVE");
+   assert(panvk_kbase_wsi_mode() == PANVK_KBASE_WSI_NATIVE);
+   setenv("PANVK_KBASE_WSI_SW", "1", 1);
+   setenv("PANVK_KBASE_WSI_NATIVE", "1", 1);
+   assert(panvk_kbase_wsi_mode() == PANVK_KBASE_WSI_NATIVE);
+   unsetenv("PANVK_KBASE_WSI_SW");
+   unsetenv("PANVK_KBASE_WSI_NATIVE");
+
    incompatible = true;
    memset(&device, 0, sizeof(device));
    assert(panvk_physical_device_init_kbase(&device, &instance, "/dev/mali0") == VK_ERROR_INCOMPATIBLE_DRIVER);
-   assert(!device.vk.instance && destroyed == 5);
+   assert(!device.vk.instance && destroyed == 7);
    vk_instance_finish(&instance.vk);
    return 0;
 }
```

Pristine copies of the 8 files as they were before this patch: `panvk-kbase/orig-before-wsi-fix/`. Reverse with `cd /opt/u2604-panvk/src/mesa && patch -R -p1 < fix-kbase-wsi-segfault.patch`.

---

## 2. Side-by-side build of the full stack

### 2.1 Meson configuration (container, as user `ubuntu`, build dir `/opt/u2604-panvk/build` reconfigured in place)

```sh
meson configure /opt/u2604-panvk/build \
  -Dprefix=/opt/u2604-panvk -Dlibdir=lib -Dpkg_config_path=/opt/u2604-panvk/pkgconfig \
  -Dplatforms=wayland,x11 -Dvulkan-drivers=panfrost -Dgallium-drivers=zink \
  -Dpanfrost-kmds=kbase,panthor \
  -Dopengl=true -Dgles1=enabled -Dgles2=enabled -Degl=enabled -Dglx=dri -Dglvnd=enabled \
  -Dglvnd-vendor-name=mesa -Dllvm=enabled -Dgbm=enabled -Dxmlconfig=enabled \
  -Dvalgrind=disabled -Dbuild-tests=true \
  -Dbuildtype=debugoptimized -Doptimization=3 -Db_ndebug=true
```

Effective options (from `meson configure`, `session-20261204-logs/03_meson_configure.log`): `platforms=[wayland,x11]`, `vulkan-drivers=[panfrost]`, `gallium-drivers=[zink]`, `panfrost-kmds=[kbase,panthor]`, `opengl=true`, `gles1/gles2/egl/gbm/xmlconfig=enabled`, `glx=dri`, `glvnd=enabled` (`glvnd-vendor-name=mesa`), `llvm=enabled`, `buildtype=debugoptimized`, `optimization=3`, `b_ndebug=true`, `build-tests=true`, `valgrind=disabled`.

Toolchain/deps: GCC 15.2.0 (ccache), Meson 1.10.1, Ninja 1.13.2, LLVM 21.1.8 (`llvm-config-21`), `glslangValidator` 16.2.0, **libglvnd 1.7.0 (`libglvnd-dev` is installed → `-Dglvnd=enabled` chosen)**, libdrm 2.4.134, wayland-client 1.24.0, wayland-protocols 1.47, xcb 1.17.0, x11 1.8.13, libdisplay-info 0.3.0, libzstd 1.5.7, zlib 1.3.1, expat 2.7.4.

**Decisions along the way (each verified by a regen attempt, see `logs/attempt1..4`):**

1. `-Dllvm=disabled` is **not possible**: `with_driver_using_cl` includes `with_panfrost_vk` → "CLC requires LLVM" (`meson.build:1059`). PanVK needs LLVM/CLC even though Zink does not → `-Dllvm=enabled` (as in the previous build).
2. `glvnd=enabled` is the clean path: Mesa installs only vendor libraries (`libEGL_mesa.so.0`, `libGLX_mesa.so.0`, `libgbm`, `libgallium-…`, `dri/*.so`), glvnd's own `libEGL.so.1`/`libGLdispatch` stay the system ones and select our vendor through `__EGL_VENDOR_LIBRARY_FILENAMES` / `__GLX_VENDOR_LIBRARY_NAME=mesa` + `LD_LIBRARY_PATH`. No non-glvnd (legacy `libEGL.so.1`) shadowing is needed.
3. Ubuntu 26.04's `libwayland-dev 1.24.0-2` does **not** ship `wayland-egl-backend.pc` / `wayland-egl-backend.h` (Debian split them into `libwayland-egl-backend-dev`), and Mesa 26.3's EGL Wayland platform requires `wayland-egl-backend >= 3` and includes `<wayland-egl-backend.h>`. Likewise `glx=dri` requires `xcb-glx` (`libxcb-glx0-dev`) and `xxf86vm` (`libxxf86vm-dev`), neither installed. Instead of `apt install`ing three `-dev` packages (which would modify the system), the exact upstream/distro files are **vendored under `/opt/u2604-panvk`** and found through Meson's persisted built-in option `-Dpkg_config_path=/opt/u2604-panvk/pkgconfig`:

| Vendored file | Origin | Role |
|---|---|---|
| `include/wayland-egl-backend.h` | upstream wayland **1.24.0** `egl/wayland-egl-backend.h` (`WL_EGL_WINDOW_VERSION 3`) — identical to the distro package 1.24.0-2 | EGL Wayland platform header |
| `pkgconfig/wayland-egl-backend.pc` | reproduces upstream `egl/meson.build` (`Version: 3`), `Cflags: -I/opt/u2604-panvk/include` | `dependency('wayland-egl-backend', version: '>= 3')` |
| `include/xcb/glx.h` (+ `xcb.h`, `xproto.h` symlinks to `/usr/include/xcb/`) | Ubuntu `libxcb-glx0-dev 1.17.0-2ubuntu1` `.deb` (downloaded on the host, extracted, never installed) | GLX over XCB |
| `pkgconfig/xcb-glx.pc`, `lib/libxcb-glx.so → /usr/lib/aarch64-linux-gnu/libxcb-glx.so.0` | same package | `dependency('xcb-glx')`, link-time dev symlink |
| `include/X11/extensions/xf86vmode.h`, `pkgconfig/xxf86vm.pc`, `lib/libXxf86vm.so → …/libXxf86vm.so.1` | Ubuntu `libxxf86vm-dev 1.1.4-2` `.deb` | `dependency('xxf86vm')` (required by `glx-direct=true`) |

   Host copies: `panvk-kbase/vendor-wayland-egl-backend/`. If you prefer system packages, `apt install libwayland-egl-backend-dev libxcb-glx0-dev libxxf86vm-dev` makes the vendored files and the next patch unnecessary.
4. **Second patch `glx-libglx-dep-xcb-glx.patch`** (1 line): upstream `src/glx/meson.build` compiles `indirect.c`/`glxcmds.c` which `#include <xcb/glx.h>`, but the `libglx` target does not list `dep_xcb_glx` (it relies on the header living in `/usr/include`). Adding `dep_xcb_glx` makes the dependency explicit (upstreamable).

```diff
--- a/src/glx/meson.build
+++ b/src/glx/meson.build
@@ -121,6 +121,7 @@
   dependencies : [
     idep_mesautil, idep_xmlconfig,
     dep_libdrm, dep_glproto, dep_x11, dep_xext, dep_glvnd, dep_xxf86vm, dep_xshmfence,
+    dep_xcb_glx,
   ],
 )
```

### 2.2 Build, tests, install

- Final incremental build: **315/315 targets, 23 s** (`ninja -C /opt/u2604-panvk/build -j 8`, ccache hot). The first full pass compiled 1642 new targets (EGL, gallium, Zink, GLX, glapi, GBM, NIR tools, tests) in 197 s before hitting the vendoring issue; wall time for the whole new stack was ≈4–5 min on the 10-core XRING O1.
- `meson test --suite pan-kmod-host`: **Ok: 87, Fail: 0** (`session-20261204-logs/05_unit_tests.log`).
- `meson install` → `/opt/u2604-panvk`.

### 2.3 Installed layout (`/opt/u2604-panvk/`)

```
/opt/u2604-panvk/
├── panvk-run                      # side-by-side launcher (bash), see §2.4
├── panfrost_icd.aarch64.json      # top-level ICD manifest, api_version 1.4.363, absolute library_path
├── libvulkan_panfrost.so -> lib/libvulkan_panfrost.so
├── lib/
│   ├── libvulkan_panfrost.so                 170,991,568 B  sha256 e927cfd1e2661c10d70f71dbe55be56825fe81babb7162801f4d02dfaade00ff
│   ├── libEGL_mesa.so.0.0.0                      6,288,384 B  sha256 584fd5393f730eff149ed1ee98cbeb3e7666211ba845dcdd9f12bad99ef41cb3
│   ├── libGLX_mesa.so.0.0.0                      3,363,336 B
│   ├── libgbm.so.1.0.0 / libgallium-26.3.0-devel.so (118,674,116 B, sha256 88d8968d05128e6ac0bab2f4135d555c3458d65259644ec9b38670176b7b3c9a)
│   ├── dri/libdril_dri.so + zink_dri.so (→ libdril_dri.so)   (+ 38 other driver-name symlinks from the megadriver)
│   ├── gbm/dri_gbm.so, pkgconfig/{dri,gbm}.pc
│   └── libxcb-glx.so, libXxf86vm.so          # build-time dev symlinks (vendored deps)
├── share/glvnd/egl_vendor.d/50_mesa.json       {"library_path": "libEGL_mesa.so.0"}   ← resolved to /opt via LD_LIBRARY_PATH
├── share/vulkan/icd.d/panfrost_icd.aarch64.json (meson-generated, api_version 1.4.363)
├── share/drirc.d/{00-mesa-defaults,00-panvk-defaults,00-zink-defaults}.conf
├── include/  (EGL/*.h, GL/internal/dri_interface.h, gbm.h + the vendored wayland-egl-backend.h, xcb/glx.h, X11/extensions/xf86vmode.h)
├── pkgconfig/ (vendored wayland-egl-backend.pc, xcb-glx.pc, xxf86vm.pc)
├── backup/libvulkan_panfrost.so.pre-wsi-fix       # previous ICD (170,989,952 B, sha256 afb9c1edd7d01d36cfca361c4e4163f7d1494a64e2ead54152fb1e8a1efa8999 = previous report)
├── src/mesa/ (Alhkxsj/mesa @ ccb8bdf + xring-o1-16core.patch + fix-kbase-wsi-segfault.patch + glx-libglx-dep-xcb-glx.patch)
├── build/   (3.0 GB, Meson build dir, now configured for the full stack)
├── scripts/ (session.sh, final_verify.sh, test_*_inner.sh, patches, repro_*.sh, segvbt.c)
├── tools/segvbt.so (+.c)   # LD_PRELOAD SIGSEGV reporter used for the root-cause capture
└── logs/ (per-step logs of the batched session; attempt1-4 = the dependency chase)
```

`ldd` of the installed stack **under the `panvk-run` environment** (final_verify.log F1): `libEGL_mesa.so.0` → `libgallium-26.3.0-devel.so`, `libgbm.so.1` from `/opt/u2604-panvk/lib`; `libGLX_mesa.so.0` → `/opt` libgallium + system `libxcb-glx.so.0`, `libXxf86vm.so.1`; `zink_dri.so` → `/opt` libgbm; `libvulkan_panfrost.so` → system libdrm/wayland-client. Nothing `not found`. (A plain `ldd` *without* the env shows `libgallium => not found` — the stack is deliberately `LD_LIBRARY_PATH`-based and side-by-side; `panvk-run` sets it.)

### 2.4 `/opt/u2604-panvk/panvk-run` — usage

```sh
/opt/u2604-panvk/panvk-run <cmd> [args...]     # e.g. /opt/u2604-panvk/panvk-run glmark2-es2-wayland
/opt/u2604-panvk/panvk-run                     # interactive bash with the environment
```

Exports (all overridable by prefixing `VAR=… panvk-run …`): `VK_ICD_FILENAMES=/opt/u2604-panvk/panfrost_icd.aarch64.json`, `PANVK_KBASE_DEVICE=/dev/mali0`, `PAN_KMOD_RESTRICT_TO_BACKENDS=kbase`, `LD_LIBRARY_PATH=/opt/u2604-panvk/lib:…`, `LIBGL_DRIVERS_PATH=/opt/u2604-panvk/lib/dri`, `GBM_BACKENDS_PATH=/opt/u2604-panvk/lib/gbm`, `__EGL_VENDOR_LIBRARY_FILENAMES=/opt/u2604-panvk/share/glvnd/egl_vendor.d/50_mesa.json`, `__GLX_VENDOR_LIBRARY_NAME=mesa`, `GALLIUM_DRIVER=zink`, `MESA_LOADER_DRIVER_OVERRIDE=zink`. It intentionally does **not** set `PANVK_KBASE_WSI_NATIVE` (WSI is on by default now); `PANVK_KBASE_WSI_NATIVE=0 panvk-run …` turns kbase WSI off, `PANVK_KBASE_WSI_SW=1 panvk-run …` selects the software presentation path.

Reproducible rebuild: `panvk-kbase/build_full_stack.sh` (run inside the container as root).

---

## 3. Live verification (as user `ubuntu`, `WAYLAND_DISPLAY=wayland-0`)

All steps ran inside one batched container session (`panvk-kbase/session.sh`, 18:47:27–18:48:45) plus one short final session (18:53). Logs: `panvk-kbase/session-20261204-logs/`.

### 3.1 Test A — WSI segfault fix, `PANVK_KBASE_WSI_NATIVE` **unset** (`08_test_a.log`, verbatim essentials)

```
env: WAYLAND_DISPLAY=wayland-0 PANVK_KBASE_WSI_NATIVE=<unset> PANVK_KBASE_WSI_SW=<unset>
===== A1: vulkaninfo --summary (plain) =====
exit=0
--- stderr ---
'DISPLAY' environment variable not set... skipping surface info
WARNING: panvk is not a conformant Vulkan implementation, testing use only.
--- stdout ---
Vulkan Instance Version: 1.4.341
Instance Extensions: count = 19
VK_EXT_headless_surface : 1   VK_KHR_get_surface_capabilities2 : 1   VK_KHR_surface : 25
VK_KHR_surface_maintenance1 : 1   VK_KHR_wayland_surface : 6   VK_KHR_xcb_surface : 6   VK_KHR_xlib_surface : 6 ...
GPU0:
	apiVersion         = 1.4.0
	driverVersion      = 26.2.99
	vendorID           = 0x13b5
	deviceID           = 0xd8300015
	deviceType         = PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU
	deviceName         = Mali-G925-Immortalis MC16
	driverID           = DRIVER_ID_MESA_PANVK
	driverName         = panvk
	driverInfo         = Mesa 26.3.0-devel
===== A2: vulkaninfo --summary under LD_PRELOAD=segvbt.so (crash detector) =====
exit=0  segvbt-fires=0
===== A3: vulkaninfo (full) surface-related lines =====
66:GPU id : 0 (Mali-G925-Immortalis MC16) [VK_KHR_wayland_surface]:
67:	Surface type = VK_KHR_wayland_surface
343:				presentModeCount = 2
1110:	VK_KHR_swapchain                              : extension revision 70
1111:	VK_KHR_swapchain_maintenance1                 : extension revision 1
1112:	VK_KHR_swapchain_mutable_format               : extension revision 1
===== A4: PANVK_KBASE_WSI_NATIVE=0 (explicit override) must also not crash =====
exit=0
swapchain mentions in summary output: 0
===== A5: PANVK_KBASE_WSI_SW=1 override =====
exit=0
===== TEST_A SUMMARY: A1=0 A2=0 A4=0 A5=0 =====
```

Before: exit 139 (`pc=0`). After: **exit 0, zero segfaults, `Mali-G925-Immortalis MC16` Vulkan 1.4.0 enumerated**, Wayland surface support/formats/present modes queried, `VK_KHR_swapchain` (+maintenance1, mutable_format) advertised.

### 3.2 Test B — full Alhkxsj/mesa EGL + Zink + kopper stack via `panvk-run` (`09_test_b.log`)

```
===== B1: eglinfo -B via panvk-run =====
Wayland platform:
EGL vendor string: Mesa Project
OpenGL core profile renderer: zink Vulkan 1.4(Mali-G925-Immortalis MC16 (MESA_PANVK))
OpenGL core profile version: 4.6 (Core Profile) Mesa 26.3.0-devel
OpenGL core profile shading language version: 4.60
OpenGL compatibility profile version: 4.6 (Compatibility Profile) Mesa 26.3.0-devel
OpenGL ES profile renderer: zink Vulkan 1.4(Mali-G925-Immortalis MC16 (MESA_PANVK))
OpenGL ES profile version: OpenGL ES 3.2 Mesa 26.3.0-devel
OpenGL ES profile shading language version: OpenGL ES GLSL ES 3.20
(Surfaceless platform: identical)
--- libraries actually loaded (LD_DEBUG=libs) ---
/opt/u2604-panvk/lib/libEGL_mesa.so.0
/opt/u2604-panvk/lib/libgallium-26.3.0-devel.so
/opt/u2604-panvk/lib/libgbm.so.1
/opt/u2604-panvk/lib/libvulkan_panfrost.so          (Zink → loader → PanVK)
/usr/lib/aarch64-linux-gnu/libvulkan.so.1
```

`eglinfo` exits 2 under both the new and the stock setup because its GBM/X11/Device platforms cannot initialise here (the GPU is exposed through kbase `/dev/mali0`, not a DRM render node, and `su - ubuntu` has no X display) — the Wayland and Surfaceless platforms, the ones that matter, succeed. **Mesa `26.3.0-devel`**, not the system `26.2.4`.

```
===== B2: vkcube --wsi wayland --c 60 =====
Selected GPU 0: Mali-G925-Immortalis MC16, type: IntegratedGpu
vkcube exit=0
===== B3: es2gears_wayland for 4s =====
es2gears exit=124 (124 = stopped by timeout as intended)      # no EGL/GL errors
===== B4: glmark2-es2-wayland WINDOWED 800x600 via panvk-run =====
GL_RENDERER: zink Vulkan 1.4(Mali-G925-Immortalis MC16 (MESA_PANVK))   GL_VERSION: OpenGL ES 3.2 Mesa 26.3.0-devel
[build] FPS: 767   [texture] FPS: 827   [shading:phong] FPS: 767        glmark2 Score: 786
===== B5: glmark2-es2-wayland --off-screen 800x600 via panvk-run =====
[build] FPS: 763   [texture] FPS: 762   [shading:phong] FPS: 633        glmark2 Score: 718
===== B6/B7: system Mesa 26.2.4 Zink + PanVK kbase (GL stack = system) =====
windowed: 225 / 237 / 232 → 230            off-screen: 637 / 782 / 586 → 667
===== B8/B9: system Mesa 26.2.4 Zink + u2604-mali-bridge (ARM_PROPRIETARY, Vulkan 1.3) =====
windowed: 207 / 209 / 206 → 206            off-screen: 478 / 518 / 429 → 474
```

#### Before / after benchmark table (800×600, `build` / `texture` / `shading:phong`, 2 s per scene, same session)

| Run | GL / EGL stack | Vulkan | build | texture | phong | **Score** | vs sys-Zink | vs bridge |
|---|---|---|---:|---:|---:|---:|---:|---:|
| **Windowed — new** | **Alhkxsj/mesa 26.3.0-devel (panvk-run)** | PanVK kbase | 767 | 827 | 767 | **786** | **3.42×** | **3.82×** |
| Windowed — baseline | system Mesa 26.2.4 | PanVK kbase (new) | 225 | 237 | 232 | 230 | 1.00× | 1.12× |
| Windowed — baseline | system Mesa 26.2.4 | `u2604-mali-bridge` r49p1 | 207 | 209 | 206 | 206 | 0.90× | 1.00× |
| Windowed — previous report | system Mesa 26.2.4 | PanVK kbase (`WSI_NATIVE=1`) | 193 | 246 | 197 | 211 | — | 1.09× |
| Windowed — previous report | system Mesa 26.2.4 | `u2604-mali-bridge` | 205 | 197 | 185 | 194 | — | — |
| **Off-screen — new** | **Alhkxsj/mesa 26.3.0-devel (panvk-run)** | PanVK kbase | 763 | 762 | 633 | **718** | 1.08× | 1.51× |
| Off-screen — baseline | system Mesa 26.2.4 | PanVK kbase (new) | 637 | 782 | 586 | 667 | 1.00× | 1.41× |
| Off-screen — baseline | system Mesa 26.2.4 | `u2604-mali-bridge` | 478 | 518 | 429 | 474 | 0.71× | 1.00× |
| Off-screen — previous report | system Mesa 26.2.4 | PanVK kbase (`WSI_NATIVE=1`) | 813 | 708 | 682 | 733 | — | 1.54× |

The windowed gap from the previous report (≈200–230 FPS, capped by Ubuntu 26.2.4's `dri2_wl_kopper` swap throttling) is gone: the Alhkxsj/mesa Wayland/kopper path now sustains **≈790 FPS** windowed — i.e. the same throughput as off-screen (non-throttled present, so this measures frame *submission* to the compositor, not display refresh). Off-screen is GPU-bound and moves from 667 → 718 (+8 %) vs the system Zink; vs `u2604-mali-bridge` the totals are **3.82× windowed / 1.51× off-screen**. (Short re-run at 18:53 through `panvk-run`: build 907 / phong 685 → score 795, 1 s scenes.)

### 3.3 Test C — isolation & kernel health

**Stock paths untouched** (`10_test_c.log`):

```
===== C1: vulkaninfo --summary with everything unset (stock u2604-mali-bridge) =====
GPU0:  apiVersion = 1.3.278   driverVersion = 49.1.0   deviceID = 0xd8300010
       deviceName = Mali-G925-Immortalis   driverID = DRIVER_ID_ARM_PROPRIETARY
===== C2: eglinfo -B with everything unset =====
Wayland platform:  OpenGL ES profile renderer: llvmpipe (LLVM 22.1.2, 128 bits)
                   OpenGL ES profile version: OpenGL ES 3.2 Mesa 26.2.4-1ubuntu1~26.04.1
===== C3/C4 =====
gnome-shell alive;  /usr/share/vulkan/icd.d/{90-droidbridge,panfrost_icd}.json, /usr/share/glvnd/egl_vendor.d/50_mesa.json,
/etc/apt/preferences.d/nosnap.pref unchanged (12:34 / Nov 9 / Dec 3 mtimes);  libegl-mesa0/libgbm1/libgl1-mesa-dri/mesa-vulkan-drivers = 26.2.4-1ubuntu1~26.04.1;
md5 /usr/lib/aarch64-linux-gnu/libEGL_mesa.so.0 = cfef0c16532065bb5ab1f10f239d0dde ; libgbm.so.1 = 9e908dfd3e382c1ce1285fbf0581994b ;  snapd installed packages: 0
```

**Kernel health** — the device's `dmesg` ring buffer only retains ≈90 s (≈6 200 lines of MIUI log spam), so the 18:48 test window can no longer be read. For an honest reading, the final session (18:53) ran a real PanVK/Zink workload through `panvk-run` (`vulkaninfo --summary`, `vkcube --c 60`, glmark2 off-screen, es2gears) and `dmesg` was captured **immediately** afterwards in the same adb invocation (`run_final_android.txt`):

```
window: [2550.9] .. [2641.4]  (workload at ~2633–2640 s)
mali/kbase lines        : 9
GPU hang/reset          : 0
MMU/translation fault   : 0
job fault/timeout       : 0
Unknown ioctl nr:58     : 6      ← known-benign CS_QUEUE_GROUP_CREATE 112-byte probe → _1_18 fallback
kernel panic/oops       : 0
[2635.079352] mali e9f80000.gpu: Invalid activity state transition. (prev_act = 0, cur_act = 0)   ← benign power-state note
```

**Services / gnome-shell** (Android view, 18:52):

```
root  2308  sh /data/adb/u2604-mali-host/anland-sock-watch.sh        (started 18:10:22)
root  2375  u2604-brightnessd ...                                      (18:10:22)
root  2398  u2604-touchpad-grabd ...                                   (18:10:22)
root  2428  u2604-mali-bridge ...                                      (18:10:22, 20 % CPU = normal desktop load)
system 11091  gnome-shell --mode=ubuntu                                (18:10:47)
```

Honest caveat: the **pre-incident PIDs** (brightnessd 2390, mali-bridge 2399, touchpad-grabd 2401, anland-sock-watch 9486, gnome-shell 4284 — captured at 17:46) did **not** survive the session, because the device rebooted twice at 17:58:54 and 18:10:20 (§7). Since the second boot every service has run continuously with the PIDs above (0 crashes through the end of the session, including the build and all GPU tests); nothing was restarted or modified by me.

---

## 4. Gaps / caveats that remain

1. **Xwayland (X11) EGL/GLX is built and installed but not validated live**: `/tmp/.X11-unix/X0`/`X1` exist, but `eglinfo` with `DISPLAY=:0` from `su - ubuntu` fails `eglInitialize` (same limitation as the previous report). GLX (`libGLX_mesa.so.0`, `glx=dri`) therefore has no live numbers yet.
2. `eglinfo -B` returns exit code 2 (GBM/Device platforms need a DRM render node that this kbase-only setup does not have; X11 has no display) — Wayland/Surfaceless succeed; this is identical with the stock Mesa.
3. The GL stack is `LD_LIBRARY_PATH`-based on purpose (no RPATH), so it must be launched through `panvk-run` (or the equivalent env). The glvnd EGL vendor JSON uses the soname `libEGL_mesa.so.0`; Mesa 26.3 installs no GLX vendor JSON (glvnd resolves `libGLX_mesa.so.0` via `__GLX_VENDOR_LIBRARY_NAME=mesa`).
4. Three build-time headers/pkg-config files are vendored under `/opt/u2604-panvk` instead of installing `libwayland-egl-backend-dev`, `libxcb-glx0-dev`, `libxxf86vm-dev`; the `-Dpkg_config_path=/opt/u2604-panvk/pkgconfig` Meson option is persisted in the build dir. The 1-line `glx-libglx-dep-xcb-glx.patch` is needed only in this vendored layout (it is nevertheless an upstream-correct fix).
5. Kernel: the `Unknown ioctl 0xc070803a nr:58` probe noise (6 lines per workload) and the memcg rstat panic race (§7) are stock-kernel issues; neither is caused by Mesa. The dmesg ring buffer is too small to audit a window older than ~90 s on this firmware.
6. Khronos Vulkan CTS / DXVK workloads remain untested (unchanged from the previous report).

---

## 5. Rollback

Everything lives under `/opt/u2604-panvk/`; nothing in `/usr`, `/etc`, the system icd.d/glvnd directories, apt state (no packages were installed or removed), or any service was changed.

* **Remove the whole side-by-side stack:** `sudo rm -rf /opt/u2604-panvk` (frees ≈3.9 GB: build 3.0 GB, lib 292 MB, backup 171 MB, src 418 MB). Stock `u2604-mali-bridge` / system Mesa 26.2.4 keep working as before (they never depended on it).
* **Restore only the previous ICD** (PanVK without the WSI fix, SHA256 `afb9c1ed…`):
  `cp -a /opt/u2604-panvk/backup/libvulkan_panfrost.so.pre-wsi-fix /opt/u2604-panvk/lib/libvulkan_panfrost.so` — then `vulkaninfo` needs `PANVK_KBASE_WSI_NATIVE=1` again.
* **Revert the source patches** (keep `xring-o1-16core.patch`): `cd /opt/u2604-panvk/src/mesa && patch -R -p1 < /opt/u2604-panvk/scripts/glx-libglx-dep-xcb-glx.patch && patch -R -p1 < /opt/u2604-panvk/scripts/fix-kbase-wsi-segfault.patch` (pristine copies also in `panvk-kbase/orig-before-wsi-fix/`).
* **Rebuild the old PanVK-only configuration** if desired: `meson configure /opt/u2604-panvk/build -Dgallium-drivers= -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Degl=disabled -Dglx=disabled -Dllvm=enabled && ninja -C /opt/u2604-panvk/build && meson install -C /opt/u2604-panvk/build` (the previous flags, see `panvk-kbase/build_panvk.sh`).
* Host mirror of everything used here: `~/build/xring-o1/panvk-kbase/` (patches, `session.sh`, `final_verify.sh`, `build_full_stack.sh`, `dsrun.sh`, `segvbt.c`, `repro_segv.sh`, `vendor-wayland-egl-backend/`, `session-20261204-logs/`).

---

## 6. Host-side tooling notes (for the next session)

* `panvk-kbase/dsrun.sh` runs scripts inside the container; the Droidspaces daemon rejects requests larger than a few KB ("daemon: bad request"), so the `-c`/`-f` modes stream base64 in 3 KB chunks — **but every chunk is a separate `droidspaces run` = one cgroup create/destroy** (see §7). Prefer the zero-exec path used for the final build: push to `/data/local/tmp/ds-mali-stage/` and `cp` into `/mnt/Droidspaces/ubuntu2604/opt/u2604-panvk/...` as Android root, then execute once.
* Read container results through the same mount (`/mnt/Droidspaces/ubuntu2604/opt/u2604-panvk/logs/`) instead of extra `run` calls.

---

## 7. ⚠ Incident report: two kernel panics / reboots (17:58:54 and 18:10:20 CST)

**I never issued a reboot, and no step in this task reboots or flashes anything.** The device nonetheless rebooted twice while I was probing the container. Timeline (device time, from `last_kmsg`, `dropbox`, `persist.sys.boot.reason.history`):

| Time | Event |
|---|---|
| 14:35 | boot; services up (brightnessd 2390, mali-bridge 2399, touchpad-grabd 2401, anland-sock-watch 9486, gnome-shell 4284) — baseline captured 17:46 |
| 17:52–17:56 | `vulkaninfo --summary` segfault reproduction (user-space SIGSEGV only, kernel untouched) |
| 17:58:39.2 | `python3` (my `probe_opts.sh`) runs inside a `droidspaces run`; 17:58:39.6 → **kernel panic #1**; reboot at ≈17:58:54 (`sys.boot.reason=reboot,ap_s_coldboot,na`, MIUI archive `-1_ke_16bb80b2…_1796378359….zip`) |
| 18:06–18:08 | two `droidspaces` requests with a 25 KB payload rejected ("daemon: bad request") — no crash |
| 18:09–18:10 | chunked copy of the patch = 9 short `droidspaces run` calls + md5 check (OK) |
| 18:10:05.7 | **kernel panic #2** (archive `-1_ke_b13222dd…_1796379045….zip`); 18:10:20 daemon restarts, 18:10:21 services start (2308/2375/2398/2428), 18:10:41 Droidspaces app, 18:10:44 container start, 18:10:47 gnome-shell 11091 |
| 18:11–18:17 | I detected `Container 'ubuntu2604' is not running`, stopped issuing container execs (the two `run` probes at 18:11 were rejected by the daemon before any exec), pulled both `last_kmsg` archives read-only and established the cause; asked for a go/no-go |
| 18:20–18:55 | continued with **8 batched `run` sessions** (18:24, 18:27, 18:32, 18:35, 18:39, 18:44, 18:47, 18:53); uptime/clock continuous, 0 further panics |

Both panics are the **same stock-kernel bug** in the cgroup-v2 memcg rstat code (Android GKI 6.18.21 + Xiaomi memory modules; kernel tainted `G S W OE`, `[W]=WARN` already set at boot), unrelated to the GPU:

```
# panic 1 — 17:58:39.6, kworker/1:0 on cgroup_release
Unable to handle kernel NULL pointer dereference at virtual address 0000000000000020
 pc : css_rstat_flush+0x154/0x4d0
 Call trace:  css_rstat_flush → css_release_work_fn → process_scheduled_works → worker_thread → kthread
 Workqueue: cgroup_release css_release_work_fn
Kernel panic - not syncing: Oops: Fatal exception

# panic 2 — 18:10:05.7, task "nge.hyperceiler" (UID 10298, HyperCeiler daemon) doing openat(O_TRUNC) on f2fs
Unable to handle kernel paging request at virtual address ffffff9f0efb2010   (level 1 translation fault)
 pc : css_rstat_updated+0x3c/0x108
 Call trace:  css_rstat_updated → mod_memcg_lruvec_state → __lruvec_stat_mod_folio → folio_account_cleaned
              → __folio_cancel_dirty → f2fs_invalidate_folio → truncate_inode_pages_range → f2fs_setattr
              → notify_change → do_truncate → path_openat → do_sys_openat2
```

Trigger: **cgroup churn**. Droidspaces creates a cgroup for each `run` exec and releases it when the command exits; the release path (`css_release_work_fn → css_rstat_flush`) is exactly where panic #1 fired — 0.3 s after one of my `run` calls ended. Panic #2 is the "update" side of the same race (rstat update on a memcg being torn down), with the unrelated HyperCeiler daemon as the victim, right after my burst of 9 `run` calls. During the first 25 minutes I issued ≈60 short-lived `run` calls (probes, repro runs, chunked copies); the previous session's ≈50 calls spread over 1.5 h never hit it. Both `ke` archives are from today; the only older ones (Nov 23) are `ne`/`killer` types. Mitigation applied: single long-lived session per batch, file transfer via the rootfs mount, result polling without `run`. The panic traces are in `panvk-kbase/session-20261204-logs/last_kmsg-{1759,1810}-memcg-rstat-panic.txt` for the kernel/Droidspaces maintainers.

---

## 8. Files delivered (host mirror `~/build/xring-o1/panvk-kbase/`)

| File | Purpose |
|---|---|
| `fix-kbase-wsi-segfault.patch` | the WSI root-cause fix (8 files) |
| `glx-libglx-dep-xcb-glx.patch` | 1-line `libglx` dependency fix (needed for the vendored `xcb-glx` layout, upstreamable) |
| `orig-before-wsi-fix/` | pristine copies of the 8 patched files |
| `session.sh` | the batched container session (patch → configure → build → tests → install → wrapper → Test A/B/C) |
| `final_verify.sh`, `run_final.sh`, `test_c_android*.sh` | final ldd/workload/dmesg captures |
| `build_full_stack.sh` | reproducible from-scratch build |
| `dsrun.sh`, `launch_session.sh` | container execution helpers (cgroup-churn caveats documented) |
| `segvbt.c`, `repro_segv.sh`, `apply_and_reconfigure.sh` | root-cause capture tooling (the latter superseded by `session.sh`) |
| `vendor-wayland-egl-backend/` | vendored `wayland-egl-backend.{h,pc}`, `xcb-glx.{h,pc}`, `xf86vmode.h`, `xxf86vm.pc` |
| `session-20261204-logs/` | verbatim logs: per-step `0N_*.log`, `session.log`, `status/`, `final_verify.log`, `test_c_android*.txt`, `run_final_android.txt`, both `last_kmsg` panic logs |
