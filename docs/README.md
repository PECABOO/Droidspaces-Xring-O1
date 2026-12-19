# docs/ — 技术文档索引

本目录是项目的**论证、实测与运维文档**。所有文件已脱敏：无 token、设备序列号、本地路径或用户名；原始素材中的绝对路径统一替换为 `<research-cache>/`、`<workdir>/`、`03-device/` 等中性占位。

## 一、可行性、架构与 GPU

| 文件 | 内容 | 读它解决什么 |
|---|---|---|
| [`01-可行性报告.md`](01-可行性报告.md) | Droidspaces 内核能力逐项对照、SELinux 影响、GPU 加速可行性 | 「这条路到底通不通」 |
| [`02-适配要点.md`](02-适配要点.md) | 设备硬事实、`droidspaces check` 实测、LKM 约束、GPU 上屏与运维要点 | 「上手前必须知道的 20 件事」 |
| [`03-DMABUF导入实验.md`](03-DMABUF导入实验.md) | dma-buf → 容器 `VkImage` 端到端判定与像素级证据 | 「能否零拷贝用 GPU 缓冲」 |
| [`04-PanVK报告.md`](04-PanVK报告.md) | PanVK kbase ioctl 根因链、修复、光栅化验证、caps 与基准 | 「PanVK 为什么起不来 / 怎么修」 |
| [`05-VKBRIDGE-SINK分析.md`](05-VKBRIDGE-SINK分析.md) | *(历史档案 · 2026-11-22)* MaliBridge 三个运行时问题根因 | 「桥的行为为什么是这样」 |
| [`06-DroidDeck架构与三路线.md`](06-DroidDeck架构与三路线.md) | *(历史档案 · 2026-11-23)* 三条 GPU 路线与选型依据 | 「为什么选了现在这条」 |
| [`07-五条硬墙与运维坑.md`](07-五条硬墙与运维坑.md) | *(历史档案 · 2026-11-23，含 12 月勘误)* 五条硬墙与踩坑清单 | 「哪些约束别再试了」 |
| [`08-桌面窗口方案定稿.md`](08-桌面窗口方案定稿.md) | *(历史档案 · 2026-11-25)* 早期桌面窗口方案与三个坑 | 「早期架构演化记录」 |

## 二、深度调研与恢复

| 文件 | 内容 |
|---|---|
| [`kernel-6.18-kabi-report.md`](kernel-6.18-kabi-report.md) | GKI 6.18.21 namespace kABI 分析：官方补丁适配性、5 个 CONFIG 的 ABI 影响、`KBUILD_GENDWARFKSYMS_STABLE`、KernelSU LKM 的 kallsyms 预绑定与推荐构建方案 |
| [`userspace-architecture-report.md`](userspace-architecture-report.md) | 用户态全栈：Droidspaces 安装/配置键/Anland 集成、niri producer 与 Ubuntu 26.04 打包、Mali 栈 glibc 核对 |
| [`container-recovery.md`](container-recovery.md) | `ubuntu2604` 从零重建：误删止损、64 GB 稀疏镜像、`nosnap` + PackageKit polkit、`zh_CN.UTF-8`/`Asia/Shanghai`、复核项与容器红线 |
| [`README-IMPORT.md`](README-IMPORT.md) | **公开容器 rootfs 导入指南**（中英双语）：宿主机要求、App/CLI 导入、`container.config.template`、内置软件、脱敏与许可 |
| [`no-flash-boot-lkm-guide.md`](no-flash-boot-lkm-guide.md) | **免刷 `boot` LKM 双档指南**（中英双语）：`v1.2.6-antibrick` vs `stable-nouserns-v1.2.6`、SHA-256、安装与熔断运维 |
| [`MAINTAINER-GUIDE.md`](MAINTAINER-GUIDE.md) | **维护者接手指南**（公开通用版 · 未解锁 BL 约束）：双仓地图、分区红线、v1.2.1 新组件（`u2604-host-gate`、`perf-trim`、Mesa `main@1d45bee2`、v7.6.0 兼容、`u2604-electron-run`）、构建验证与路线图 |
| [`KNOWN-ISSUES-AND-TROUBLESHOOTING.md`](KNOWN-ISSUES-AND-TROUBLESHOOTING.md) · [`EN`](KNOWN-ISSUES-AND-TROUBLESHOOTING.en.md) | **已知问题与排障**（中文默认 / [English](KNOWN-ISSUES-AND-TROUBLESHOOTING.en.md)）：Electron GPU 路径与 `u2604-electron-run`/`u2604-gpu-diag`、Droidspaces v7.6.0 兼容（`unprivileged=0`、Issue #438、`refuse_mounted_image`、`idmapped_binds`）、KernelSU `kg5` vs `kg6` 防变砖、`u2604_mali_host` v1.2.1 门控/`always-on`/`post-fs-data.sh` 规则顺序修复、Caps Lock 物理 LED 双向同步、触控板 Stop→Start 与 300 ms 动画 |
| [`assets-manifest.md`](assets-manifest.md) | 13 个上游资产的**文件名 / 字节数 / SHA256 / 上游 URL**，APK 内嵌结构、KSU 模块布局、Mali 栈 bundle 与 rootfs 来源校验 |

## 三、实操指南（`guides/`）与实测报告（`reports/`）

| 文件 | 内容 |
|---|---|
| [`guides/平板本地编译与外设直通指南.md`](guides/平板本地编译与外设直通指南.md) | T26 平板本地编译 AOSP `6.18.21` 树外模块、kCFI/BTI/MODVERSIONS 审计、USB/串口 udev 放行与内部 UFS 隐藏、`seat0` Polkit 授权 |
| [`guides/容器空间在线回收指南.md`](guides/容器空间在线回收指南.md) | T25 稀疏 `rootfs.img` 在线 `fstrim -v /` 与每周自动回收定时任务 |
| [`guides/EXTERNAL-DP-DISPLAY-GUIDE.md`](guides/EXTERNAL-DP-DISPLAY-GUIDE.md) | XRING O1 外接 DP 高刷带宽/时序表、内置屏连接外接屏时 60Hz 硬锁的 `system.prop` + SELinux 放行、`u2604-fps-lock.sh` 可逆刷新率锁定 |
| [`reports/ubuntu2604-rebuild-mutter-xwayland-report.md`](reports/ubuntu2604-rebuild-mutter-xwayland-report.md) | 64 GB 重建、PanVK `502c65c` 全栈、10 款 ARM64 应用、`mutter-anland` 四补丁与 `--prefix=/usr` 修复、`xwayland` glamor 复测 |
| [`reports/panvk-kbase-xringo1-report.md`](reports/panvk-kbase-xringo1-report.md) · [`reports/panvk-zink-kopper-report.md`](reports/panvk-zink-kopper-report.md) | PanVK 16 核直驱、kbase ioctl 根因链、EGL/Zink/kopper 全栈深度报告 |
| [`reports/panvk-rollout-report.md`](reports/panvk-rollout-report.md) · [`reports/panvk-polish-report.md`](reports/panvk-polish-report.md) · [`reports/panvk-502c65c-mutter-ondemand-report.md`](reports/panvk-502c65c-mutter-ondemand-report.md) | PanVK 桌面主力化与回退、`0xc070803a` 消除/2G 缓存、`502c65c` 与按需渲染 v2 |
| [`reports/xwayland-glamor-report.md`](reports/xwayland-glamor-report.md) · [`reports/anland-120hz-report.md`](reports/anland-120hz-report.md) | XWayland glamor 回归、Anland 120 Hz 零拷贝与 `sync_file` SELinux 修复 |
| [`reports/gpufreq-boost-report.md`](reports/gpufreq-boost-report.md) · [`reports/boot-hardening-report.md`](reports/boot-hardening-report.md) | GPU 按需升频守护 v2.1、开机启动脚本加固（Anland socket + 音量同步） |
| [`reports/snap-software-fix-report.md`](reports/snap-software-fix-report.md) · [`reports/chinese-ime-report.md`](reports/chinese-ime-report.md) · [`reports/hscroll-fix-report.md`](reports/hscroll-fix-report.md) | 清除 Snap 与原生 deb、中文拼音输入法、双指水平滚动反向修复 |

**v1.2.1 相关组件文档**：[`perf-trim`](../container/perf-trim/README.md) · [`panvk`](../container/panvk/README.md) · [`xwayland`](../container/xwayland/README.md) · [`desktop-config`](../container/desktop-config/README.md) · [`tablet-ux`](../container/tablet-ux/README.md) · [`host`](../host/README.md) · [`container`](../container/README.md)

## 阅读顺序建议

- **快速上手** → 根 [`README.md`](../README.md) 的矩阵与三步快速上手 → [`02-适配要点.md`](02-适配要点.md)。
- **接手维护 / 二次开发（默认锁 BL、不动系统分区）** → [`MAINTAINER-GUIDE.md`](MAINTAINER-GUIDE.md)。
- **不想刷 `boot` / 锁 BL 临时 Root** → [`no-flash-boot-lkm-guide.md`](no-flash-boot-lkm-guide.md)。
- **理解内核 kABI 修改** → [`kernel-6.18-kabi-report.md`](kernel-6.18-kabi-report.md) 第 2、3 节 + [`kernel/README.md`](../kernel/README.md)。
- **复现 GPU 栈** → `04-PanVK报告.md` → `03-DMABUF导入实验.md` → [`container/README.md`](../container/README.md)。
- **踩坑 / 容器重建 / 外设与空间回收** → [`KNOWN-ISSUES-AND-TROUBLESHOOTING.md`](KNOWN-ISSUES-AND-TROUBLESHOOTING.md)、[`container-recovery.md`](container-recovery.md)、[`guides/平板本地编译与外设直通指南.md`](guides/平板本地编译与外设直通指南.md)（配合 [`container/kbuild-tools/README.md`](../container/kbuild-tools/README.md)）与 [`guides/容器空间在线回收指南.md`](guides/容器空间在线回收指南.md)。

## 文档里的坐标约定

报告中的 `文件:行号` 引用指向**上游仓库**对应版本（非本仓库文件），核对时请 checkout 下列 commit：

| 报告 | 上游 | commit / tag |
|---|---|---|
| `kernel-6.18-kabi-report.md` | `torvalds/linux` | `v6.18` |
| `kernel-6.18-kabi-report.md` | AOSP common kernel | `android17-6.18-2026-06`（`20722089a2`） |
| `kernel-6.18-kabi-report.md` | `shu0011/dijun-kernel-ci` | `298abc34` |
| `userspace-architecture-report.md` | `ravindu644/Droidspaces-OSS` | `v7.2.0`（`77e6332`） |
| `userspace-architecture-report.md` | `SuperTurtleDev/anland` | `legacy`（`3e7eb52`） |
| `userspace-architecture-report.md` | `niri-wm/niri` | `8ed0da44...`（v26.4.0） |
| `userspace-architecture-report.md` | `Smithay/Smithay` | `ff5fa7df...`（0.7.0） |
| `04-PanVK报告.md` | `JimVulkan/mali-panvk` | `58f2c55`（2026-11-04） |
| `panvk` v1.2.1 新基线 | `Alhkxsj/mesa` | `main@1d45bee2` |
| `xwayland` 加固基线 | `eMoonT/xwayland-kbase` | `v1.2.0`（`5be94cc4`） |

> 文档写于 2026-11 至 2026-12，记录当时实测事实；上游变化后行号会漂移，但结构性结论（哪些 config 动 ABI、Mali 只能 import 不能 export、相对路径 ICD 不工作、Box64 0.3.8 在 39 位 VA 上崩）不变。冲突时以实测为准，欢迎提 Issue 更正。
