<!-- SPDX-License-Identifier: LicenseRef-MITNC-1.0 -->
# 许可对照表 / Per-path license map

本仓库**原创代码、工具、脚本与文档**以 **MIT + NO CLAUDE License（MITNC-1.0，`LicenseRef-MITNC-1.0`，基于 MIT 的 source-available 许可，排除 Anthropic / Claude 及其关联方）** 发布，全文见 [`LICENSE`](LICENSE)。但以下路径**不适用** MITNC-1.0，而是继续遵循其各自上游或兼容许可：**第三方补丁文件**（Mesa/Xwayland `MIT`、mutter `GPL-2.0-or-later`、GKI kABI `GPL-3.0-only`）、**上游 GPL-3.0 衍生目录**（`host/frametime-observer/`），以及因导入 GNOME Shell 内部 GPL-2.0+ 模块/API 而保留 GPL 兼容性的 `container/gnome-extensions/`（`GPL-3.0`）。逐目录对照如下。

## 一、仓库内路径 → 上游 → 许可 → 范围

| 组件 / 路径 | 上游来源 | 许可 | 范围 / 说明 |
|---|---|---|---|
| `container/panvk/patches-kbase-20261218/*.patch` | [Alhkxsj/mesa](https://github.com/Alhkxsj/mesa) `main@cf5d55b6f4` / [mesa3d/mesa](https://gitlab.freedesktop.org/mesa/mesa) | **MIT** | v1.2.7+ 基线的 6 个重基 PanVK/Native Panfrost 补丁（0001–0003 重基补丁 + 0004–0006 T64 clean-room 补丁；原 `0007`/`0008` 已合入上游并退休）；随 Mesa 以 MIT 分发，已带 SPDX 头 |
| `container/panvk/patches-kbase-20261208/*.patch`、`container/panvk/patches/*.patch` | [Alhkxsj/mesa](https://github.com/Alhkxsj/mesa) / [mesa3d/mesa](https://gitlab.freedesktop.org/mesa/mesa) | **MIT** | v1.2.0 历史基线 12 补丁与 v1.1.0 早期 5 补丁（保留作历史对照）；已带 SPDX 头 |
| `container/xwayland/patches-hardening/*.patch` | [eMoonT/xwayland-kbase](https://github.com/eMoonT/xwayland-kbase) `v1.2.0`（`5be94cc4`）/ [xorg/xserver](https://gitlab.freedesktop.org/xorg/xserver) | **MIT** | v1.2.1 的 2 个审计加固补丁（`CloseScreen` 清理、AFBC pitch 越界等）；已带 SPDX 头 |
| `container/xwayland/`（`Xwayland`、`Xwayland-kbase`、`xwayland-glamor-verify.sh`） | 本仓库原创；上游 `eMoonT/xwayland-kbase`（MIT）与 `SuperTurtleDev/anland`（GPL-3.0）单独构建，不随仓分发 | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | 启动包装与验证脚本 |
| `container/panvk/`（`u2604-gpu-stack`、`panvk-run`、`panfrost-run`、`README.md`） | 本仓库原创 | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | 容器内 GPU 栈切换与隔离运行包装（默认关闭 MTK-only PanVK powerd/sysfs 探测） |
| `container/mutter-anland/*.patch` | [GNOME/mutter](https://gitlab.gnome.org/GNOME/mutter)（基于 Ubuntu 26.04 `50.1-0ubuntu2.5`） | **GPL-2.0-or-later** | 对 mutter 的 9 个 `u2604-*` 补丁，沿用 mutter 许可 |
| `container/niri-anland/*`（`config.kdl`、`ubuntu2604-desktop-session`、`build-*.sh`） | 本仓库原创（受 [YaLTeR/niri](https://github.com/YaLTeR/niri) 配置格式影响） | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | legacy 对比路线脚本 |
| `container/mutter-anland/`（`mutter-anland-rebuild.sh`、`prepare-source.sh`、`README.md`） | 本仓库原创 | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | mutter 构建/准备脚本与说明（同目录 `*.patch` 另行保留 `GPL-2.0-or-later`） |
| `container/input-bridges/*` | 本仓库原创（部分文件带 `LicenseRef-MITNC-1.0` SPDX 头） | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | 容器侧触控板/键盘桥接守护、CLI、协议/状态机头（含 3-finger 原始 MT 协议头 `u2604_tp_{proto,raw,mt,3fg}.h`）、systemd unit 与单测（无二进制） |
| `container/powersave/*` | 本仓库原创 | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | T22 亮熄屏省电闭环守护、CLI、`devfreq` 钩子与离线单测 |
| `container/perf-trim/*`（`u2604-perf-profile.sh`、`u2604-perf-trim.sh`、`README.md`） | 本仓库原创 | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | T35 只读采样器与可回滚 RAM/CPU/GPU 裁剪套件（快照目录 `/var/lib/u2604-perf-trim/`） |
| `container/kbuild-tools/*` | 本仓库原创；目标 GKI 6.18 内核源码为 GPL-2.0（不随仓库分发） | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | 容器内 ARM64 模块编译与 `kCFI`/`BTI`/`MODVERSIONS` 静态审计工具 |
| `container/desktop-config/*` | 本仓库原创 | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | 会话入口（含 MTK profile 关闭）、PipeWire 48 kHz、PAM、udev、Chromium、`fstrim`、音量同步、`u2604-electron-run`、`u2604-gpu-diag`（`--tips` 与 caps 审计）、`xring-card0.sh` |
| `container/vaapi-vdec/*` | 本仓库原创 | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | T74 Phase 2 纯用户态 VA-API 1.23 后端驱动（`u2604_drv_video.so` + H.264/HEVC/AV1 比特流合成）、DRM render-node `LD_PRELOAD` 垫片、构建脚本与 87/87 + 8/8 测试脚本（所有源文件带 `LicenseRef-MITNC-1.0` SPDX 头；不提交 ELF） |
| `container/gnome-extensions/*`（`android-brightness@u2604`、`clock-left@u2604`、`snappy-swipe@u2604`、`capslock-led@u2604`） | 本仓库原创 | **GPL-3.0** | 自研 GNOME Shell 50 `@u2604` 扩展源码（不收录第三方扩展）；这些 JS 扩展导入 GNOME Shell 内部 GPL-2.0+ 模块/API，保留 GPL-3.0 分类与 GPL-2.0-or-later 兼容性，不转为 MITNC-1.0 |
| `container/tablet-ux/*`（`u2604-tablet-ux-polish.sh`、`README.md`） | 本仓库原创（受 [Huabin1010/dagu-mainline-linux](https://github.com/Huabin1010/dagu-mainline-linux)、[yzddmr6/xiaomipad-6pro-mainline](https://github.com/yzddmr6/xiaomipad-6pro-mainline)、[yzddmr6/xiaomipad-8pro-mainline](https://github.com/yzddmr6/xiaomipad-8pro-mainline) 等社区思路启发，未复制其代码） | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)**（带 SPDX 头） | 小米平板 5/6/6S Pro/7/8 Pro 可回滚 UX 润色脚本（字体、Chromium、触控板对账、dconf/书签） |
| `container/wine/t14-polish/*`、`container/wine/*`、`container/wine/box64/*` | 本仓库原创（Wine/Hangover/DXVK/Box64 为独立上游） | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | Hangover/Wine CJK、HiDPI、音频注册表模板、启动包装、`dxvk_probe.c`、`box64-next` 文档/验证脚本与 72 项离线测试（无 `.exe`/`.so`） |
| `container/steam/*`（`u2604-install-steam`、`steam-panvk`、`deploy-steam-installer.sh`、`compat-hangover/*`） | 本仓库原创（零 Valve 闭源二进制分发） | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | 运行时从 Valve 官方 CDN 拉取并按官方 manifest 校验，图标从官方解压包本地提取 |
| `container/u2604-v760-preflight.sh`、`container/setup-mali-stack.sh`、`container/u2604-*.sh`、`container/upgrade/*` | 本仓库原创 | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | 容器预检、GPU 栈安装、本地化、升级与应用安装脚本 |
| `host/u2604-v760-*.sh`、`host/ksu-module/u2604_mali_host/persist/u2604-host-gate.sh`、`host/ksu-module/u2604_mali_host/persist/u2604-fps-lock.sh` | 本仓库原创（带 `LicenseRef-MITNC-1.0` SPDX 头） | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | Droidspaces v7.6.0 宿主预检/迁移、容器生命周期门控与可逆刷新率锁定 |
| `host/gpufreq-boost/*` | 本仓库原创 | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | XRING O1 GPU/DDR/L3 按需升频守护 v3.4（T58/T67 + SoC/电池滞回 fail-closed 热保护、`--root` 离线测试）与容器 CLI |
| `host/frametime-observer/*` | 基于 [shadow3aaa/frame-analyzer-ebpf](https://github.com/shadow3aaa/frame-analyzer-ebpf) (`741f922`, GPL-3.0) + 本仓库原创只读 CLI | **GPL-3.0** | T63 Android 17 `Surface::hook_queueBuffer` 只读 eBPF 帧时间 p50/p95/p99 观测器源码与构建脚本（保留上游 `LICENSE`/`NOTICES`） |
| `host/vdec-bridge/*` | 本仓库原创 | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | T74 Phase 1 XRING O1 跨容器零拷贝 DMA-BUF 硬解桥源码、协议头、构建与 152 项测试脚本（所有源文件带 `LicenseRef-MITNC-1.0` SPDX 头；不提交 ELF） |
| `host/ksu-module/u2604_mali_host/*` | 本仓库原创（脚本带 `LicenseRef-MITNC-1.0` SPDX 头；Release 内可选 USB 串口 `.ko` 来自 Linux GPL-2.0） | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | KernelSU 宿主模块 v1.2.1（`versionCode=1210`）源码、4 个自研守护 C 源码、3-finger 触控板协议头、`system.prop`/`sepolicy.rule`（3 条最小 allow）与单测（无 ELF / `.ko`；**不含**第三方 `u2604-mali-bridge` / `vkbridge-server` / 旧 `supervisor.sh`） |
| `host/ksu-module/xring_o1_ftun_fix/*` | 本仓库原创（复用 `u2604_mali_host/persist/u2604-ftun-guard.sh`） | **GPL-3.0-or-later**（发布包脚本原头）/ **MITNC-1.0**（`README.md`） | 独立零刷机 `ftun.ko` 防崩 KernelSU 模块 v1.0 打包源码（`module.prop`、`customize.sh`、`post-fs-data.sh`、`service.sh`、`README.md`） |
| `host/install-droidspaces.sh`、`host/create-ubuntu2604.sh`、`host/u2604-rootfs-snapshot.sh`、`host/container.config.template` | 本仓库原创 | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | 宿主安装、容器创建、快照回滚与脱敏配置模板 |
| `kernel/patches/001.GKI-6.12-or-above-fix_sysvipc_kabi.patch` | [ravindu644/Droidspaces-OSS](https://github.com/ravindu644/Droidspaces-OSS) 发布的 GKI kABI 补丁 | **GPL-3.0-only** | 把新字段搬进 `task_struct` 空洞以保持 CRC 零漂移；已带 SPDX 头 |
| `scripts/verify-repo.sh`、`repro/*`、`tests/*`、`docs/*`、`docs/guides/*`、`README*.md`、`LICENSES.md`、`ACKNOWLEDGEMENTS.md`、`DISCLAIMER.md` | 本仓库原创 | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | 离线门禁、复现实验、测试夹具与文档（含 sanitized 副本） |
| `kernel/` 其余文件、`host/` 其余文件、`container/` 其余原创目录 | 本仓库原创；仅参考第三方流程，未复制其代码 | **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`)** | 历史直刷内核工具、宿主脚本与其余原创内容 |

### 保留上游 / copyleft 许可的路径（不转换为 MITNC-1.0）

- `host/frametime-observer/**` — **GPL-3.0**（源自 `shadow3aaa/frame-analyzer-ebpf`，保留上游 `LICENSE` / `NOTICES` 原样不动）
- `container/mutter-anland/*.patch` — **GPL-2.0-or-later**（GNOME/mutter 补丁）
- `kernel/patches/001.GKI-6.12-or-above-fix_sysvipc_kabi.patch` — **GPL-3.0-only**（`ravindu644/Droidspaces-OSS` 发布的 kABI 补丁）
- `container/panvk/patches*/*.patch`、`container/xwayland/patches-hardening/*.patch` — **MIT**（Mesa / Xwayland 上游补丁）
- `container/gnome-extensions/**` — **GPL-3.0**（GNOME Shell 50 JS 扩展导入 GNOME Shell 内部 GPL-2.0+ 模块/API，保留 GPL 兼容性；不转为 MITNC-1.0）

## 二、上游依赖、Release 载荷与调研参考（不随源码仓分发）

| 组件 / 项目 | 上游 | 许可 | 范围 / 说明 |
|---|---|---|---|
| Droidspaces 运行时 | [ravindu644/Droidspaces-OSS](https://github.com/ravindu644/Droidspaces-OSS) | **GPL-3.0** | 容器运行时本体、GKI kABI 补丁、`post_extract_fixes.sh`；v1.2.0 兼容 v7.4.0/v7.6.0 |
| XRING O1 免刷 `boot` LKM | [PECABOO/XringO1-Droidspaces-LKM](https://github.com/PECABOO/XringO1-Droidspaces-LKM)（与 `@ayyy7128` 联合维护） | **GPL-2.0**（`webui/` 为 MIT） | 锁 BL 主路线 `v1.2.6-antibrick` / `stable-nouserns-v1.2.6`；内核模块 GPL-2.0 |
| KernelSU | [tiann/KernelSU](https://github.com/tiann/KernelSU) | **GPL-2.0 / GPL-3.0**（按目录） | `init_boot` LKM root 方案；`android17-6.18` 必须用 `kg5` |
| 6.18 namespace LKM 蓝本 | [Shikochin/Droidspaces-LKM](https://github.com/Shikochin/Droidspaces-LKM) | **GPL-2.0** | 上游 `Droidspaces-LKM@8c14b35c`（android17-6.18 载荷与 QEMU 回归思路） |
| LKM 模块研究 | [misaka5202/droidspaces-lkm](https://github.com/misaka5202/droidspaces-lkm) | **无顶层 LICENSE**（`extra/mali_nsfix/mali_nsfix.c` 等文件 SPDX **GPL-2.0**；其余待逐文件核对） | 仅作为模块划分/vkms/mali_nsfix 思路参考；未覆盖 6.18，未复制未授权代码 |
| Linux 内核 | [torvalds/linux](https://github.com/torvalds/linux) / GKI `android17-6.18` | **GPL-2.0-only** | 内核补丁与 Release 内 `ko/{ch341,cp210x,pl2303}.ko` 的最终上游 |
| Anland 显示协议 | [SuperTurtleDev/anland](https://github.com/SuperTurtleDev/anland) | **GPL-3.0** | Anland broker/producer 与 `mutter-anland` 补丁基础 |
| Mesa / PanVK kbase | [mesa3d/mesa](https://gitlab.freedesktop.org/mesa/mesa)、[Alhkxsj/mesa](https://github.com/Alhkxsj/mesa) | **MIT** | PanVK/Native Panfrost `mali_kbase` CSF 后端（`main@cf5d55b6f4`）与上游 Mesa |
| 项目 Mesa Fork | [PECABOO/mesa-panvk-xring-o1](https://github.com/PECABOO/mesa-panvk-xring-o1) | **MIT** | 本项目维护的 `Alhkxsj/mesa` Fork，承载 XRING O1 补丁 |
| Xwayland 上游 | [xorg/xserver](https://gitlab.freedesktop.org/xorg/xserver) | **MIT** | Xwayland 源码基础；`eMoonT/xwayland-kbase` 亦为 MIT（不随仓分发二进制） |
| 桌面 / 发行版 | Ubuntu 26.04、GNOME / [GNOME/mutter](https://gitlab.gnome.org/GNOME/mutter)、[PipeWire](https://pipewire.org) / [WirePlumber](https://pipewire.pages.freedesktop.org/wireplumber/) | 各自上游许可（mutter GPL-2.0-or-later，PipeWire/WirePlumber MIT 等） | 容器发行版、GNOME 50 合成器与 48 kHz 音频栈 |
| 兼容层 / 游戏 | [AndreRH/hangover](https://github.com/AndreRH/hangover)（LGPL-2.1）、[ptitSeb/box64](https://github.com/ptitSeb/box64)（MIT）、[doitsujin/dxvk](https://github.com/doitsujin/dxvk)（Zlib）、[WineHQ](https://www.winehq.org)（LGPL-2.1+）、[FEX-Emu/FEX](https://github.com/FEX-Emu/FEX)（MIT） | 各自上游许可 | 三架构 Wine/DXVK 与 Box64；不随仓分发二进制 |
| 旧内核打包模板 | [osm0sis/AnyKernel3](https://github.com/osm0sis/AnyKernel3) | 见上游 | 仅 `v1.0.0` 使用 |
| legacy 桌面 | [YaLTeR/niri](https://github.com/YaLTeR/niri)（GPL-3.0）、[Supreeeme/xwayland-satellite](https://github.com/Supreeeme/xwayland-satellite)（MPL-2.0）、[Smithay/Smithay](https://github.com/Smithay/Smithay)（MIT） | 各自上游许可 | 仅 legacy `niri-anland` 路线/构建时下载 |
| O3 兼容包 / 5.19 APK | [collegeming/xring-o3-droidspaces-package](https://github.com/collegeming/xring-o3-droidspaces-package) | **未声明** | 引用其 `anland-consumer-compat-5.19.apk` 发布链接与目录布局；不复制代码、不随仓分发 |
| 内核 CI 参考 | [shu0011/dijun-kernel-ci](https://github.com/shu0011/dijun-kernel-ci) | **未声明** | 仅以自有文字描述配置变更，见 [`kernel/dijun-ci-config.md`](kernel/dijun-ci-config.md)；不分发逐行 diff |
| MaliBridge | 随 O3 兼容包 | **未声明** | 历史可选 GPU 桥；v1.2.1 宿主模块不再捆绑或安装 |
| 早期调研 | [JimVulkan/mali-panvk](https://github.com/JimVulkan/mali-panvk)（MIT）、[LyraVoid/FinaSU](https://github.com/LyraVoid/FinaSU)（GPL-3.0） | 各自上游许可 | 仅交叉验证/早期流程参考，未合入代码或上机使用 |
| 显示高刷 / HWC 调研 | [zhentouzz/Xring-144Hz-Unlock](https://github.com/zhentouzz/Xring-144Hz-Unlock) | **MIT** | HyperOS 4 内置/外接 DP 高刷、EDID 时序、帧率同步与 HWC watchdog 结论参考；二进制偏移补丁不随仓分发 |
| 外接桌面 / 显示诊断 | [liang1228/Midex](https://github.com/liang1228/Midex) | **MIT** | USB-C 外接独立桌面、触摸板与 2K 高刷显示诊断参考 |
| XRING O1 公共驱动常量 | [liang1228/UniXNU-xring-o1-common](https://github.com/liang1228/UniXNU-xring-o1-common) | **BSD-2-Clause-Patent** | XRING O1 GPU/热阈值/DSI/DPU/OPP 等硬件与策略调研参考（仅事实/常量） |
| GKI 6.18 离线门禁 | [UniOHOS/gki-sdk](https://github.com/UniOHOS/gki-sdk) | **MIT**（`scripts/check_hygiene.py` 为 **Apache-2.0**） | 纯 Python ELF64/modversions/kCFI/CRC/BTF 校验思路参考（未直接复制进本仓） |
| XRING O1 设备树参考 | [Hi-Jiajun/xiaomi-dijun-devicetree](https://github.com/Hi-Jiajun/xiaomi-dijun-devicetree) | **GPL-2.0-only**（脚本 **MIT**） | OPP/thermal/DPU/DP 设备树事实与寄存器时序参考；未复制 DT 源码 |
| Mali-G925 几何/渲染诊断 | [nasister/MaliShim](https://github.com/nasister/MaliShim) | **无 LICENSE** | 仅参考“拆分 Primary Command Buffer 规避 CS `0x58 DATA_INVALID_FAULT`”结论，未复制代码 |
| PanVK-Mali 排障经验 | [MrClone22/PanVK-Mali](https://github.com/MrClone22/PanVK-Mali) | **无 LICENSE**（驱动源码/补丁未公开） | 仅排障环境变量/RAM 泄漏判定等文档事实参考，未复制工具或代码 |
| 小米平板 Linux 社区参考 | [Huabin1010/dagu-mainline-linux](https://github.com/Huabin1010/dagu-mainline-linux)（GPL-2.0）、[yzddmr6/xiaomipad-6pro-mainline](https://github.com/yzddmr6/xiaomipad-6pro-mainline)（MIT）、[yzddmr6/xiaomipad-8pro-mainline](https://github.com/yzddmr6/xiaomipad-8pro-mainline)（MIT）、[yzddmr6/linux-sm8750](https://github.com/yzddmr6/linux-sm8750) / [linux-sm8450-liuqin](https://github.com/yzddmr6/linux-sm8450-liuqin)（GPL-2.0）、[map220v/sm8550-mainline](https://github.com/map220v/sm8550-mainline) / [sm8150-mainline](https://github.com/map220v/sm8150-mainline)（GPL-2.0）等 | 各自上游许可 | Pad 5/6/6S Pro/7/8 Pro 桌面/触控板/字体/内核事实与思路参考；未复制代码，完整清单与无许可仓库见 [`ACKNOWLEDGEMENTS.md`](ACKNOWLEDGEMENTS.md) |

## 关于「未声明许可」的第三方仓库

[shu0011/dijun-kernel-ci](https://github.com/shu0011/dijun-kernel-ci)、[collegeming/xring-o3-droidspaces-package](https://github.com/collegeming/xring-o3-droidspaces-package)、[misaka5202/droidspaces-lkm](https://github.com/misaka5202/droidspaces-lkm)、[nasister/MaliShim](https://github.com/nasister/MaliShim)、[MrClone22/PanVK-Mali](https://github.com/MrClone22/PanVK-Mali) 等**未提供完整开源许可**。因此本仓库：

- **不分发**其文件的逐行 diff/源码/二进制（如原 `kernel/patches/dijun-kernel-ci-noksu-ds.patch` 已移除、`u2604-mali-bridge` 不随模块分发）；
- 仅在文档中用我们自己的语言描述功能性事实、配置变更与排障结论；
- 仅以链接与校验值形式引用对方发布的产物，不随仓库分发。

## SPDX

仓库内脚本与补丁文件尽量在首行标注 `SPDX-License-Identifier`；若发现遗漏或标注错误，欢迎提 Issue 指出，我们会修正。引入新第三方代码前请同步更新本文件与 [`ACKNOWLEDGEMENTS.md`](ACKNOWLEDGEMENTS.md)。
