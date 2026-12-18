# XRING O1（玄戒 O1）外接 DP 高刷与内置屏高刷解锁指南

> 适用平台：小米平板 7 Ultra（`jinghu`）/ 7S Pro（`violin`）/ 15S Pro（`dijun`），HyperOS 4（Android 17）上的 `vendor.display` / SurfaceFlinger 显示链路。
> 本文事实参考 MIT 许可的 `zhentouzz/Xring-144Hz-Unlock` 与 `liang1228/Midex`（思路与实测数据，兼容自有脚本；不附带第三方二进制或 OEM 库补丁）。
> **配套脚本随仓库发布但不会自动写入线上**：部署前请自行审阅；不修改 `/data/adb/modules/u2604_mali_host/` 以外的系统分区，不重启 `system_server`，不重启 `vendor.hwcomposer-3`，不闪写分区/改 BL/碰 `init_boot`。

---

## 1. 内置屏高刷解锁（连接外接屏时不再被硬锁 60Hz）

HyperOS 4 默认（属性未设置或为 `0`）：

```properties
vendor.display.support_builtin_high_fps_when_pluggable_connected=0
```

连接外接显示器（DP/HDMI）时，`DisplayModeDirector` 会向内置屏（Display 0）投出高优先级 `PRIORITY_MIUI_REFRESH_RATE -> 60.0` 限制票，覆盖 `Settings.System` 的 `miui_refresh_rate` 等用户设置，内置屏被硬锁 60Hz。

### 正确注入方式（开机前，非运行期强改）

1. 把 [`system.prop`](../../host/ksu-module/u2604_mali_host/system.prop) 放到 KSU 模块根目录（与 `module.prop` 同级），内容：
   ```properties
   vendor.display.support_builtin_high_fps_when_pluggable_connected=1
   ```
2. 把最小放行规则合并进模块 [`sepolicy.rule`](../../host/ksu-module/u2604_mali_host/sepolicy.rule)（本仓库已包含一次）：
   ```sepolicy
   allow system_server vendor_default_prop file { read getattr map open }
   ```
   已在本机用 `ksud sepolicy check` 校验通过（只读检查，返回 0）。
3. 该属性由 `system_server` **只在启动初始化时读取一次**；开机后 `setprop` 不会重新生效。应经由模块 `system.prop` 在下次正常开机时注入，由用户自行选择重启时机。**不要**通过 `kill system_server`、`ctl.restart vendor.hwcomposer-3` 或重启显示服务来强行生效。
4. SELinux 为 Enforcing 时，缺少上面的最小规则会导致 `system_server` 读取 `vendor_default_prop` 失败，属性即使为 `1` 仍会锁 60Hz。

### 内置屏与 `miui_refresh_rate` 的档位事实

- 面板模式（以 `violin` 文档为例）：`144.00002 / 120.00001 / 90 / 60.000004 / 50 / 48.000004 / 30.000002 Hz`；`jinghu` 实测暴露 `120.00001 / 90 / 60.000004 Hz`（SF modeId `0/1/2`）。
- HyperOS 对 `miui_refresh_rate` 采用 `max(60, floor(f/60)*60)`：`144 -> 120Hz`，`180 -> 144Hz`。
- SurfaceFlinger `Scheduler::isLockstepFollowerLocked` 要求主/副屏刷新率差 `< 0.1Hz`。跨频（如内屏 120Hz + 外屏 144Hz）会触发 `force_slower_follower_gpu_composition_combined`，强制 GPU 合成导致多任务/桌面严重掉帧；1:1 对齐（120↔120 或 144↔144）才稳定。
- 外接屏为 90/88/75/60/100/165Hz 等其他帧率时，内屏应回落到 60Hz，避免跨频合成与背压；拔线后恢复用户原设置。

---

## 2. XRING O1 Type-C DP 带宽与 CVT-RB 时序

Type-C 只有 4 对高速差分通道：

- **4-lane 直连线（无 USB 3.0 抢占）**：无 DSC 实测像素时钟天花板 **594 MHz**（24bpp 约 14.25 Gbps）；`593.81 MHz` 通过，`594.43 MHz` 失败。
- **2-lane 扩展坞（USB 3.0 占 2 lane，DP HBR2）**：有效带宽 `5.4 Gbps × 2 × 0.8 = 8.64 Gbps`，24bpp 上限 **360 MHz**。
- 像素时钟估算：
  ```
  pixel_clock_MHz ≈ (W + Hblank) × (H + Vblank) × FPS / 1e6
  ```
  - **CVT-RB v1**：`Hblank = 160`（兼容性优先，标准 4K@60 必须用 v1）
  - **CVT-RB v2**：`Hblank = 80`（窄消隐，节省约 3% 带宽，冲高刷上限用 v2）

### 4-lane 直连实测/推荐（红线 ≤ 594 MHz）

| 目标 | 消隐 | 总时序 | 像素时钟 | 结果 / 建议 |
|---|---|---|---|---|
| `2560×1440@144` | v2 | `2640×1543` | `586.59 MHz` | ✅ 推荐（2K 高刷） |
| `2560×1600@132` | v2 | `2640×1704` | `593.81 MHz` | ✅ 4-lane 最高稳定 |
| `1920×1080@240` | v2 | `2000×1215` | `583.20 MHz` | ✅ 推荐（1080p 极限高刷） |
| `3840×2160@60` | **v1** | `4000×2222` | `533.28 MHz` | ✅ 推荐；v2 易掉 `640×480` |
| `3840×2160@67` | v2 | `3920×2229` | `585.42 MHz` | ✅ 4K 微超频上限 |

### 2-lane 扩展坞实测/推荐（红线 ≤ 360 MHz）

| 目标 | 消隐 | 总时序 | 像素时钟 | 结果 / 建议 |
|---|---|---|---|---|
| `2560×1440@90` | v2 | `2640×1503` | `357.11 MHz` | ✅ 最高稳定；`91Hz` = `361.08 MHz` 失败 |
| `2560×1440@88` | v1 | `2720×1501` | `359.28 MHz` | ✅ 老显示器兼容档 |
| `1920×1080@144` | v2 | `2000×1157` | `333.22 MHz` | ✅ 扩展坞高刷 |
| `3840×2160@30` | v1/v2 | `4000×2191` | `262.92 MHz` | ✅ 仅 30Hz |

实现路径参考（不盲用第三方脚本/二进制）：EDID 单模式注入只写 DP 连接器的调试节点，例如内核 `DP-1/edid_override`，绝不碰 DSI / Writeback；写入后若掉 `640×480`，优先切换 CVT-RB v1 或拔插 Type-C 线重新训练链路。第三方 `libxdmcore.so` 偏移补丁仅对特定固件/库哈希成立，OTA 后必须按原字节校验，本交付不包含任何二进制补丁或第三方可执行文件。

---

## 3. 红线与故障安全

- **严禁重启 `vendor.hwcomposer-3`，尤其是在 DP 已连接时**：XRING O1 存在 HWC 看门狗死锁红线；上游 `liang1228/Midex` 的 `builtin-high-refresh.sh` 诊断脚本会在试错后 `setprop ctl.restart vendor.hwcomposer-3`，本项目的脚本与指南**明确不采用**该行为。
- 严禁重启/杀死 `system_server`、严禁重启平板、严禁 `pkill -f` / `killall`、严禁播放音频测试。
- 严禁闪写任何分区、改 BL、碰 `init_boot`。
- `u2604-fps-lock.sh` 只使用可逆的 SurfaceFlinger 事务 `1035` 与临时非持久化的 `cmd display` 请求；不涉及任何显示服务重启。

---

## 4. 另见：内置屏 60↔120Hz 锁定脚本

连接外接屏或运行 Anland 前台时，可用 [`u2604-fps-lock.sh`](../../host/ksu-module/u2604_mali_host/persist/u2604-fps-lock.sh) 将内置屏临时锁定到目标刷新率（默认 120Hz），退出/黑屏时 `unlock` 恢复自动 LTPO/刷新率投票。与功耗守护的自动联动已集成在 [`u2604-powersave-watch.sh`](../../host/ksu-module/u2604_mali_host/persist/u2604-powersave-watch.sh) 中（Anland 前台且亮屏时自动锁定，切后台/熄屏/停止时立即解锁）。
