# PanVK `502c65c` 上游合入、`mutter-anland` 按需渲染与外设/仓库收尾报告

**日期**：2026-12-05  
**设备**：Xiaomi Pad 7 Ultra（`jinghu` / XRING O1，Mali-G925-Immortalis MC16 `0x0D080300`），Android 17 / GKI `6.18.21`  
**容器**：Droidspaces v7.2.0 `ubuntu2604`（Ubuntu 26.04.1 LTS `arm64`，GNOME 50.1 / `mutter-anland`，Anland 120Hz Wayland）

---

## 一、`mutter-anland` 按需渲染 v2（待机降耗 + Wayland FIFO 修复）

### 1. 改动摘要
- 补丁文件：`opt-batch2/mutter-ondemand.patch`（同步至 `Droidspaces-Xring-O1` `container/mutter-anland/mutter-ondemand.patch`），原版库备份于容器 `/opt/u2604-panvk/backup/libmutter-18.so.0.0.0.pre-ondemand`。
- **`meta-stage-impl.c`**：在 Anland SDR 旋转三缓冲（`COGL_IS_OFFSCREEN` + `"anland-rotating-target"`）上，将任意非空局部重绘自动升级为全屏重绘，避免旋转 gralloc 缓冲区局部残影。
- **`meta-backend-anland.c`**：
  - 引入按需呈帧 `ANLAND_ON_DEMAND_PRESENT`（默认开启，设 `0` 可一键回退原厂行为）与空闲保活定时器 `ANLAND_IDLE_KEEPALIVE_MS`（默认 `2000 ms`，范围 `100–3500 ms`，低于 `display_consumer.c` 5 秒断连超时）。
  - **v2 关键修复**：实测发现 v1 补丁在 Wayland FIFO 模式下偶发等待 `wl_buffer.release()` 撞上 2000ms 保活定时器导致帧率跌至 ~4 FPS；v2 引入 2 帧 `8 ms` 尾随释放（`trailing_release_ticks = 2`），确保客户端提交后迅速完成缓冲释放，随后立即回落至 0.5 FPS 空闲保活。

### 2. 实机对比结果

| 指标 | 优化前（原厂） | v1 补丁 | **v2 补丁（当前线上）** | 变化 |
|---|---:|---:|---:|---|
| 静置 5s `gnome-shell` CPU | `54.0%` | `2.7%` | **`2.60%`**（压测后回落 `2.00%`） | **-95% 待机开销** |
| 静置 `com.anland.consumer` CPU | `25.7%` | `1.1%` | **`1.1%`**（10s 零断连，GPU `52.2 MHz`） | **-95.7%** |
| Wayland FIFO (`vkcube`) | `~91 Hz` | `3.92 Hz` | **`101.56 Hz`** | **修复且 +11.6%** |
| Wayland FIFO (`vkmark`) | `~91 FPS` | `5 FPS` | **`101 FPS`**（`clear 102 / cube 100`） | 满速稳定 |
| Wayland Mailbox (`vkmark`) | `1,064` | `4,729` | **`4,970`**（升级 `502c65c` 后 **`6,110`**） | **5.74×** |
| `glmark2-es2-wayland`（2 场景） | `2,079` | `2,146` | **`2,196`** | 稳中有升 |

---

## 二、外设与兼容层收尾修复

1. **PipeWire / WirePlumber 默认音频输入源**：
   - 修复默认源指向 `anland-speaker.monitor` 的问题，新增 `/etc/wireplumber/wireplumber.conf.d/60-u2604-anland-mic-default.conf` 并切换默认输入源为 **`anland-mic`**（全程零音频播放，`pactl info` 复验通过）。
2. **XWayland 中文输入（`ibus-x11`）**：
   - 定位原因为继承 `GDK_BACKEND=wayland` 导致 `ibus-x11` 启动即退出；新增用户服务 `~/.config/systemd/user/u2604-ibus-x11.service`（显式指定 `GDK_BACKEND=x11` 与动态 `XAUTHORITY`）。
   - 复验：`u2604-ibus-x11.service` 为 **`active`**，`xprop -root XIM_SERVERS` 返回 `XIM_SERVERS(ATOM) = @server=ibus`。
3. **Wine / Box64 + DXVK 2.7.1 核验**：
   - `wine-mali`（Hangover 11.16）与 `wine64-box`（Wine 11.23）均已就位 DXVK 2.7.1（`d3d11.dll` / `d3d9.dll` / `dxgi.dll`），PanVK + XWayland `glamor` 下冒烟运行返回 `WINE_MALI_PANVK_OK`。

---

## 三、`Alhkxsj/mesa@502c65c` 上游合入与实机重编

### 1. 合入内容（`ccb8bdf..502c65c`，5 个上游提交）
- `9438107`：修复 `IO_COHERENT` 自旋等待（跳过 `dc civac + dsb sy`、收紧写屏障）、**FAU push-UBO**（最高 44 qwords / 384B / 4 UBO）、`printf` 空检查快速跳过、合并 `dimensity-9300` DVFS/r44。
- `6252158`：`kbase_csf_wait` 自旋改用 `cntvct_el0` + 4×`ISB` 退避，大幅降低 vDSO `clock_gettime` 开销。
- `459ad2a`：X11 WSI 异步围栏 `IMMEDIATE` 呈帧合并与加深管线。
- `f31b8d4`：Valhall `va_lower_split_64bit.c` 块内重复 64 位源去重。
- `502c65c`：DVFS 析构退出恢复 + Debian 13 arm64 KRAID CI。

### 2. XRING O1 顶部 5 个干净补丁（`xring-o1` 分支 @ `cdeb623`）
1. `e45237e`：`panfrost/kbase: allow >=10 shader cores for XRING O1 Mali-G925-Immortalis MC16`
2. `cebe92e`：`panvk/wsi: fix kbase native WSI segfault and keep surface extensions consistent`
3. `df99cce`：`glx: add missing xcb-glx dependency for libglx build`
4. `920658a`：`panfrost/kbase: skip 112-byte CSG_CREATE probe on 16-core G925 and cache ENOTTY`
5. `cdeb623`：`egl: expose EGL device when HAVE_ZINK is enabled (fixes Chromium ANGLE)`

### 3. 编译部署验证
- 29 个增量文件在容器内增量编译 `[279/280]` 一次通过，`kbase_csf_test` 与 `kbase_kmod_test` 全过。
- 原子部署至 `/opt/u2604-panvk/lib/libvulkan_panfrost.so`（`strip` 后 `22 MB`，SHA-256 `902724942690abe5697ac880d16b2f6a2538a128d406d708839d43e80db8453d`，旧版备份于 `/opt/u2604-panvk/backup/pre-502c65c/`），桌面重启正常，`dmesg` 零报错。

---

## 四、PanVK `502c65c`（`xring-o1`）vs 闭源驱动实测对照

| 基准项 | 旧版 PanVK (`ccb8bdf`) | **新版 PanVK (`502c65c` + `xring-o1`)** | 闭源 Mali（容器 `u2604-mali-bridge`） | 对比结论 |
|---|---:|---:|---:|---|
| **`vkmark --winsys headless`**（800×600） | `9,572` | **`16,400`**（`cube 27,845 / clear 22,050 / vertex 19,046 FPS`） | `740` | 较旧版 **`+71.3%`**；容器内是闭源桥接的 **`22.2×`** |
| **`vkmark --winsys xcb`**（XWayland `glamor` + DRI3） | — | **`10,262`**（`edge 14,754 / texture 11,558 FPS`，零挂起） | — | X11/XWayland 硬件直通全通 |
| **`vkmark --winsys wayland -p mailbox`** | `4,970`（原厂 `1,064`） | **`6,110`**（`cube 6,883 / edge 6,715 FPS`） | — | 较旧版 **`+22.9%`**，较优化前 **`5.74×`** |
| **`glmark2-es2-wayland`**（7 场景） | — | **`1,878`**（`build 1,896 / texture 2,293 / shading 2,240 / bump 2,041 / effect2d 2,307 / shadow 1,843 / refract 533`） | `311` | 容器内是闭源桥接的 **`6.0×`** |
| **`glxgears`**（XWayland `glamor`） | `119 FPS` | **`116.89 FPS`**（VSync 120Hz） | — | 满帧稳定 |

> **说明**：容器内通过 IPC 桥接调用的闭源驱动（`u2604-mali-bridge`）受跨进程序列化开销拖累；如需与「原厂安卓原生闭源」做零桥接 1:1 算力对比，可用同版本 **Geekbench 6 Linux ARM64（PanVK）** 对标 **Android 侧 Geekbench 6 APK**。

---

## 五、Private GitHub 仓库归档

| 仓库 | 地址 | 可见性 | 分支与说明 |
|---|---|---|---|
| **Droidspaces 总仓库** | `https://github.com/PECABOO/Droidspaces-Xring-O1` | **PRIVATE** | `main`：含宿主 `gpufreq-boostd v2.1`、`sepolicy.rule`、容器 `panvk-run` + 5 补丁、`Xwayland` 智能包装、`mutter-ondemand.patch` 及完整工程报告 |
| **Mesa PanVK Fork** | `https://github.com/PECABOO/mesa-panvk-xring-o1` | **PRIVATE** | `main`（上游 `Alhkxsj/mesa@502c65c`）+ `xring-o1`（默认分支，顶部 5 个 XRING O1 干净提交） |
