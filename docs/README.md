# docs/ — 技术文档

本目录是项目的**论证与实测记录**。所有文件已清洗：无 token、无设备序列号、
无本地路径、无用户名。原始素材里的绝对路径已替换为 `<research-cache>/`、
`<workdir>/`、`03-device/` 等中性占位。

## 索引

### 一、可行性论证

| 文件 | 内容 | 读它来解决什么 |
|---|---|---|
| [`01-可行性报告.md`](01-可行性报告.md) | Droidspaces 是什么、需要哪些内核能力、逐条对照本机 config、SELinux 影响、GPU 加速可行性 | 「这条路到底通不通」 |
| [`02-适配要点.md`](02-适配要点.md) | 可复用结论与已知坑：设备硬事实、`droidspaces check` 逐项实测、LKM 路线约束、GPU 上屏、运维要点 | 「上手前必须知道的 20 件事」 |
| [`06-DroidDeck架构与三路线.md`](06-DroidDeck架构与三路线.md) | *(历史档案 · 2026-11-23)* DroidDeck 的三条 GPU 路线（原生直连 / 嵌套合成器 / KWin 托管）及其真实含义 | 「为什么选了现在这条」 |
| [`07-五条硬墙与运维坑.md`](07-五条硬墙与运维坑.md) | *(历史档案 · 2026-11-23，含 2026-12 勘误)* 五条底层硬墙 + 运维踩坑清单（已标注 GNOME 50 / DXVK 2.7.1 / 原生 ARM64 Steam 突破现状） | 「哪些硬件约束别再试了」 |

### 二、GPU 与上屏

| 文件 | 内容 | 读它来解决什么 |
|---|---|---|
| [`03-DMABUF导入实验.md`](03-DMABUF导入实验.md) | dma-buf → 容器 `VkImage` 导入的端到端判定实验，含每一步的精确返回值和像素级内容证据 | 「合成器能不能零拷贝用 GPU 缓冲」 |
| [`04-PanVK报告.md`](04-PanVK报告.md) | PanVK 初始化失败的根因链（kbase ioctl 编号）、修复、真实光栅化验证、caps 全量、基准 | 「PanVK 为什么起不来 / 怎么修」 |
| [`05-VKBRIDGE-SINK分析.md`](05-VKBRIDGE-SINK分析.md) | *(历史档案 · 2026-11-22)* MaliBridge 三个运行时问题的根因：pNext sType 47、memory type 0x4、vksink 挂死 | 「桥的行为为什么是这样」 |
| [`08-桌面窗口方案定稿.md`](08-桌面窗口方案定稿.md) | *(历史档案 · 2026-11-25)* 早期 DroidDeck 桌面窗口方案选型与三个坑的定位 | 「早期架构演化记录」 |

### 三、深度调研报告

| 文件 | 内容 |
|---|---|
| [`kernel-6.18-kabi-report.md`](kernel-6.18-kabi-report.md) | GKI 6.18.21 开启 Droidspaces 所需 namespace 的完整 kABI 分析：官方补丁在 6.18 上的适配性（含 hunk offset）、5 个 CONFIG 逐个的 ABI 影响评估、`KBUILD_GENDWARFKSYMS_STABLE` 机制、KernelSU LKM 的 kallsyms 预绑定原理、推荐构建方案 |
| [`userspace-architecture-report.md`](userspace-architecture-report.md) | 用户态全栈调研：Droidspaces v7.2.0 的 release / 安装 / 配置键 / Anland 集成、Anland 的 niri producer 与 Ubuntu 26.04 打包、Mali 栈 bundle 的 glibc 版本核对、niri/Xwayland 的构建细节 |
| [`container-recovery.md`](container-recovery.md) | `ubuntu2604` 从零重建恢复：误删止损（路径级）、64 GB 稀疏镜像、`nosnap.pref` + PackageKit polkit 授权、`zh_CN.UTF-8` + `Asia/Shanghai`、三个「装完就可能被换掉」的复核项、容器操作红线 |
| [`README-IMPORT.md`](README-IMPORT.md) | **公开容器 rootfs 导入指南**（中英双语）：宿主机要求、App 一键导入（`.tar.xz`）与命令行路径、`u2604-host-oneclick-1.2.0.zip` 模块与宿主守护、内置软件表、脱敏清单、许可归属 |
| [`no-flash-boot-lkm-guide.md`](no-flash-boot-lkm-guide.md) | **免刷 `boot` LKM 双档指南**（中英双语）：直刷 `noksu-ds` 内核 vs 姊妹仓库 [`PECABOO/XringO1-Droidspaces-LKM`](https://github.com/PECABOO/XringO1-Droidspaces-LKM) `v1.2.6-antibrick`（USER_NS 增强档）与 `stable-nouserns-v1.2.6`（无 USER_NS 稳定档）对比、资产 SHA-256、配合安装流程与熔断运维命令 |
| [`MAINTAINER-GUIDE.md`](MAINTAINER-GUIDE.md) | **维护者接手指南（公开通用版 · 未解锁 BL 约束）**：双仓库基线地图、不动系统/启动分区红线、5 大已攻克工程陷阱、构建与验证命令及开放路线图 |
| [`KNOWN-ISSUES-AND-TROUBLESHOOTING.md`](KNOWN-ISSUES-AND-TROUBLESHOOTING.md) | **已知问题与排障（中英双语）**：Electron/Codex Desktop GPU 路径与 `u2604-electron-run`/`u2604-gpu-diag`、Droidspaces v7.6.0 兼容（`unprivileged=0`、Issue #438、`refuse_mounted_image`、`idmapped_binds`）、KernelSU `android17-6.18` `kg5` vs `kg6` 防变砖警告、`u2604_mali_host` v1.2.1 门控与 `always-on` 回退 |

### 四、实操指南（`docs/guides/`）

| 文件 | 内容 |
|---|---|
| [`guides/平板本地编译与外设直通指南.md`](guides/平板本地编译与外设直通指南.md) | T26 容器内本地编译 AOSP `6.18.21` 树外模块（`ch341`/`cp210x`/`pl2303`、`kCFI`/`BTI`/`MODVERSIONS` 静态审计）、外接 USB/串口 udev 放行与内部 UFS 分区隐藏、原生 `seat0` Polkit 授权 |
| [`guides/容器空间在线回收指南.md`](guides/容器空间在线回收指南.md) | T25 稀疏 `rootfs.img`（`ext4 → loop → f2fs`）在线 `fstrim -v /` 与每周自动回收定时任务配置 |

### 五、实测报告（`docs/reports/`）

| 文件 | 内容 |
|---|---|
| [`panvk-502c65c-mutter-ondemand-report.md`](reports/panvk-502c65c-mutter-ondemand-report.md) | PanVK `502c65c` 上游合入与重编、`mutter-anland` 按需渲染 v2、外设收尾 |
| [`ubuntu2604-rebuild-mutter-xwayland-report.md`](reports/ubuntu2604-rebuild-mutter-xwayland-report.md) | **本次**：误删止损 + 64 GB 重建、PanVK `502c65c` 全栈、10 款 ARM64 非 Snap 应用 + 本地化、`mutter-anland` 四补丁重建与 `--prefix=/usr` 根治 `mutter-x11-frames` `signal 11`、补丁版 `xwayland` 恢复 `glamor` 全套复测 |
| [`xwayland-glamor-report.md`](reports/xwayland-glamor-report.md) | XWayland `glamor` 硬件加速回归（智能包装 + `DRI3` idle fence） |
| [`anland-120hz-report.md`](reports/anland-120hz-report.md) | Anland 120Hz 零拷贝实测 + `sync_file` SELinux 修复 |
| [`panvk-kbase-xringo1-report.md`](reports/panvk-kbase-xringo1-report.md) | PanVK 16 核直驱、kbase ioctl 根因链、EGL/Zink/kopper 栈 |
| [`panvk-zink-kopper-report.md`](reports/panvk-zink-kopper-report.md) | PanVK + Zink/kopper 全栈深度报告 |
| [`panvk-rollout-report.md`](reports/panvk-rollout-report.md) | PanVK 推广到桌面主力与一键回退 |
| [`panvk-polish-report.md`](reports/panvk-polish-report.md) | `0xc070803a` 报错消除 + 2G 着色器缓存 |
| [`gpufreq-boost-report.md`](reports/gpufreq-boost-report.md) | `gpufreq` 按需动态升频守护 v2.1 |
| [`boot-hardening-report.md`](reports/boot-hardening-report.md) | 开机启动脚本加固（Anland socket + 音量同步） |
| [`snap-software-fix-report.md`](reports/snap-software-fix-report.md) | 彻底清除 Snap + 原生 `.deb` 替代 + Software 授权 |
| [`chinese-ime-report.md`](reports/chinese-ime-report.md) | 原生中文拼音输入法（IBus + libpinyin） |
| [`hscroll-fix-report.md`](reports/hscroll-fix-report.md) | 双指水平滚动反向修复 |

### 六、资产清单

| 文件 | 内容 |
|---|---|
| [`assets-manifest.md`](assets-manifest.md) | 13 个上游资产的**文件名 / 字节数 / SHA256 / 上游 URL**，全部本地重算比对通过；另含 APK 内嵌结构、KSU 模块布局、Mali 栈 bundle 结构、rootfs 来源与校验 |

## 阅读顺序建议

**想快速上手** → 根 [`README.md`](../README.md) 的状态矩阵 + 复现步骤，然后
`02-适配要点.md`。

**准备接手维护 / 二次开发（默认未解锁 BL、不动系统分区）** → [`MAINTAINER-GUIDE.md`](MAINTAINER-GUIDE.md)（双仓库地图、工程陷阱、构建测试命令与开放路线图）。

**不想刷 `boot`（含锁 BL 临时 Root 设备）** → [`no-flash-boot-lkm-guide.md`](no-flash-boot-lkm-guide.md)（`v1.2.6-antibrick` 增强档与 `stable-nouserns-v1.2.6` 稳定档双档选型与配合步骤）。

**想理解内核为什么这么改** → `kernel-6.18-kabi-report.md` 第 2、3 节（补丁适配性 +
逐 CONFIG ABI 影响），配合 [`kernel/README.md`](../kernel/README.md) 的构建开关说明。

**想复现 GPU 栈** → `04-PanVK报告.md`（理解 Mali 的能力边界）→
`03-DMABUF导入实验.md`（理解零拷贝路径）→ `05-VKBRIDGE-SINK分析.md`（理解桥的行为），
然后 [`container/README.md`](../container/README.md)。

**踩坑了** → `07-五条硬墙与运维坑.md` 的硬墙清单，以及各 README 末尾的排错表。

**容器被清空 / 要从零重建** → [`container-recovery.md`](container-recovery.md)，
配合 [`container/mutter-anland/README.md`](../container/mutter-anland/README.md)
与 [`container/xwayland/README.md`](../container/xwayland/README.md) 里的
「必读」小节。

**外设直通 / 本地编 `.ko` / 回收容器空间** → [`guides/平板本地编译与外设直通指南.md`](guides/平板本地编译与外设直通指南.md)（配合 [`container/kbuild-tools/README.md`](../container/kbuild-tools/README.md)）与 [`guides/容器空间在线回收指南.md`](guides/容器空间在线回收指南.md)。

## 文档里的坐标约定

这些报告保留了源码级的 `文件:行号` 引用（例如 `include/linux/sched.h:1210-1213`、
`src/hw/gpu.c:34-41`）。它们指向**上游仓库**的对应版本，不是本仓库的文件。要核对时
请 checkout 报告里标注的 commit：

| 报告 | 上游 | commit / tag |
|---|---|---|
| `kernel-6.18-kabi-report.md` | `torvalds/linux` | `v6.18` |
| `kernel-6.18-kabi-report.md` | AOSP common kernel | `android17-6.18-2026-06`（`20722089a2`） |
| `kernel-6.18-kabi-report.md` | `shu0011/dijun-kernel-ci` | `298abc34` |
| `userspace-architecture-report.md` | `ravindu644/Droidspaces-OSS` | `v7.2.0`（`77e6332`） |
| `userspace-architecture-report.md` | `SuperTurtleDev/anland` | `legacy`（`3e7eb52`） |
| `userspace-architecture-report.md` | `niri-wm/niri` | `8ed0da44d974c32c6877d2f4630c314da0717ecb`（v26.4.0） |
| `userspace-architecture-report.md` | `Smithay/Smithay` | `ff5fa7df392cecfba049ffed55cdaa4e98a8e7ef`（0.7.0） |
| `05-VKBRIDGE-SINK分析.md` | `third_party/MaliBridge` | 2026-11-22 工作树（`client/wsi.c`） |
| `04-PanVK报告.md` | `JimVulkan/mali-panvk` | `58f2c55`（2026-11-04） |

## 关于「结论会过时」

这些文档写于 2026-11 至 2026-12，记录的是**当时实测到的事实**。上游一旦改动，
具体行号会漂，但结构性的判断（哪些 config 会动 ABI、Mali 只能 import 不能 export、
相对路径 ICD 不工作、Box64 0.3.8 在 39 位 VA 上崩）不会。遇到冲突时以实测为准，
并欢迎提 issue 更正。
