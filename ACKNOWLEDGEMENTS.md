# 参考项目与致谢

本项目能够跑通，绝大部分功劳属于下列公开工作。本文件是完整清单；许可对照见 [`LICENSES.md`](LICENSES.md)，排障与新组件说明见 [`docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.md`](docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.md) 与 [`docs/MAINTAINER-GUIDE.md`](docs/MAINTAINER-GUIDE.md)。

本仓库原创代码、工具、脚本与文档采用 **MIT + NO CLAUDE License（MITNC-1.0，`LicenseRef-MITNC-1.0`，基于 MIT 的 source-available 许可，排除 Anthropic / Claude 及其关联方）**（见 [`LICENSE`](LICENSE) 与 [`LICENSES.md`](LICENSES.md)）；下表列出的第三方项目及其上游/copyleft 许可保持不变。

> 说明：标注「未声明 / 无许可」的仓库仅作思路、事实或接口参考，**未复制其代码**；仅引用其发布产物链接时也不随本仓库分发二进制。

## 一、容器、内核与 Root 生态

| 项目 / 作者 | 许可 | 在本项目中的作用 |
|---|---|---|
| [ravindu644/Droidspaces-OSS](https://github.com/ravindu644/Droidspaces-OSS) | GPL-3.0 | 容器运行时本体、GKI 6.12+ kABI 补丁、`post_extract_fixes.sh`；v1.2.0 现役兼容 v7.4.0 / v7.6.0，本项目是其机型适配而非分支 |
| [tiann/KernelSU](https://github.com/tiann/KernelSU) | GPL-2.0 / GPL-3.0（按目录） | LKM 形态 root 方案，保持 `init_boot` 不动；`android17-6.18` 必须使用 `kg5` |
| [PECABOO/XringO1-Droidspaces-LKM](https://github.com/PECABOO/XringO1-Droidspaces-LKM)（与 `@ayyy7128` 联合维护） | GPL-2.0（`webui/` 为 MIT） | 免刷 `boot` 双档防砖 LKM 姊妹仓库（`v1.2.6-antibrick` 增强档 / `stable-nouserns-v1.2.6` 稳定档，支持锁 BL 临时 Root）；详见 [`docs/no-flash-boot-lkm-guide.md`](docs/no-flash-boot-lkm-guide.md) |
| [Shikochin/Droidspaces-LKM](https://github.com/Shikochin/Droidspaces-LKM) | GPL-2.0 | `android17-6.18` 独立源码载荷与 QEMU 回归蓝本（`Droidspaces-LKM@8c14b35c`） |
| [misaka5202/droidspaces-lkm](https://github.com/misaka5202/droidspaces-lkm) | 无顶层 LICENSE（部分文件 SPDX GPL-2.0） | LKM 模块划分（`vkms`/cgroup/`mali_nsfix`）与兼容思路参考；未覆盖 6.18，未复制未授权代码 |
| [shu0011/dijun-kernel-ci](https://github.com/shu0011/dijun-kernel-ci) | 未声明 | GKI 6.18 CRC 忠实内核 CI 构建流程参考，见 [`kernel/dijun-ci-config.md`](kernel/dijun-ci-config.md)；未分发逐行 diff |
| [torvalds/linux](https://github.com/torvalds/linux) / GKI `android17-6.18` | GPL-2.0-only | 内核补丁与 Release 内 `ko/{ch341,cp210x,pl2303}.ko` 的最终上游 |
| [LyraVoid/FinaSU](https://github.com/LyraVoid/FinaSU) | GPL-3.0 | 早期 KernelSU 分支调研参考，未在当前系统或发布包使用 |
| [osm0sis/AnyKernel3](https://github.com/osm0sis/AnyKernel3) | 见上游 | `v1.0.0` 内核 zip 打包模板（`v1.1.0` 起改为直刷 `boot.img`） |
| [collegeming/xring-o3-droidspaces-package](https://github.com/collegeming/xring-o3-droidspaces-package) | 未声明 | 提供必需的 `anland-consumer-compat-5.19.apk` 发布链接，并参考其 Mali 栈布局与资产校验方式；未复制代码 |

## 二、图形、显示与桌面

| 项目 / 作者 | 许可 | 在本项目中的作用 |
|---|---|---|
| [mesa3d/mesa](https://gitlab.freedesktop.org/mesa/mesa) | MIT | 上游 Mesa；PanVK 与 Native Panfrost 的最终上游 |
| [Alhkxsj/mesa](https://github.com/Alhkxsj/mesa) | MIT（同上游） | Mali `mali_kbase` CSF 后端上游（`main@1d45bee2` PanVK 与 `panfrost-9300` Native Panfrost）；本项目贡献过 PR #2 / #3 |
| [PECABOO/mesa-panvk-xring-o1](https://github.com/PECABOO/mesa-panvk-xring-o1) | MIT | 本项目维护的 `Alhkxsj/mesa` Fork，承载 XRING O1 MC16 PanVK 与 Native Panfrost 补丁 |
| [eMoonT/xwayland-kbase](https://github.com/eMoonT/xwayland-kbase) | MIT | Mali `/dev/mali0` kbase 下的 Xwayland DRI3 dma-buf 直通（`v1.2.0`）与 v1.2.1 审计加固基础；本项目贡献过 PR #1 / #2 / #3 |
| [xorg/xserver](https://gitlab.freedesktop.org/xorg/xserver) | MIT | Xwayland 上游源码基础 |
| [SuperTurtleDev/anland](https://github.com/SuperTurtleDev/anland) | GPL-3.0 | Anland 显示协议（Wayland on Android）与 `mutter-anland` / `niri-anland` 补丁基础 |
| [GNOME/mutter](https://gitlab.gnome.org/GNOME/mutter) | GPL-2.0-or-later | 现役 GNOME 50 主力桌面 `mutter-anland 50.1` 的直接上游（按需渲染 v2、水平滚动反向、触控板桥接） |
| [Ubuntu](https://ubuntu.com) | 各组件上游许可 | 容器发行版（Ubuntu 26.04.1 LTS ARM64）；apt/nosnap/PackageKit 等系统组件 |
| [GNOME](https://www.gnome.org) | 各组件上游许可 | GNOME Shell 50 桌面与自研 `@u2604` 扩展宿主 |
| [PipeWire](https://pipewire.org) / [WirePlumber](https://pipewire.pages.freedesktop.org/wireplumber/) | MIT | 容器音频（T20 锁定 48 kHz / `quantum=512`） |
| [JimVulkan/mali-panvk](https://github.com/JimVulkan/mali-panvk) | MIT | 另一条 PanVK for Mali 移植线，仅用于交叉验证 |
| [YaLTeR/niri](https://github.com/YaLTeR/niri) | GPL-3.0 | legacy `niri-anland` 合成器本体 |
| [Supreeeme/xwayland-satellite](https://github.com/Supreeeme/xwayland-satellite) | MPL-2.0 | legacy `niri-anland` 下的 X11 支持 |
| [Smithay/Smithay](https://github.com/Smithay/Smithay) | MIT | anland/niri 依赖的 Wayland 合成器框架 |
| MaliBridge（O3 兼容包） | 未声明 | 历史可选 Vulkan 桥（`libvulkan_droidbridge.so`）；v1.2.1 起宿主模块不再捆绑或安装，不随仓库分发 |

## 三、兼容层与游戏

| 项目 / 作者 | 许可 | 在本项目中的作用 |
|---|---|---|
| [AndreRH/hangover](https://github.com/AndreRH/hangover) | LGPL-2.1 | ARM64 原生 Wine 11.16 与 WoW64 thunk（`libarm64ecfex` / `libwow64fex` / `wowbox64`） |
| [WineHQ](https://www.winehq.org) / Wine | LGPL-2.1+ | Wine 11.x 上游（Hangover 与便携版 x86_64 Wine 的基础） |
| [ptitSeb/box64](https://github.com/ptitSeb/box64) | MIT | x86 / x86_64 dynarec；v0.4.5 是首个 VA-39 安全版本 |
| [doitsujin/dxvk](https://github.com/doitsujin/dxvk) | Zlib | D3D8/9/10/11 → Vulkan 翻译（`v2.7.1` arm64ec / x32 / x64 实测通过） |
| [FEX-Emu/FEX](https://github.com/FEX-Emu/FEX) | MIT | x86 / x86_64 用户态翻译引擎（经 Hangover `libarm64ecfex` / `libwow64fex` 使用） |

## 四、XRING O1 生态调研与借鉴

| 项目 / 作者 | 许可 | 参考内容 |
|---|---|---|
| [zhentouzz/Xring-144Hz-Unlock](https://github.com/zhentouzz/Xring-144Hz-Unlock) | MIT | HyperOS 4 内置/外接 DP 高刷解锁、EDID 时序、60↔120 Hz 同步与 HWC watchdog 红线调研（不随仓分发二进制偏移补丁） |
| [liang1228/Midex](https://github.com/liang1228/Midex) | MIT | USB-C 外接独立桌面、触摸板与 2K 高刷显示诊断参考 |
| [liang1228/UniXNU-xring-o1-common](https://github.com/liang1228/UniXNU-xring-o1-common) | BSD-2-Clause-Patent | XRING O1 公共驱动（GPU/CSF、热阈值、DSI/DPU/DP、OPP 等）硬件与策略常量调研 |
| [UniOHOS/gki-sdk](https://github.com/UniOHOS/gki-sdk) | MIT（`scripts/check_hygiene.py` 为 Apache-2.0） | GKI 6.18 ELF64/modversions/kCFI/CRC/BTF 离线门禁工具参考 |
| [Hi-Jiajun/xiaomi-dijun-devicetree](https://github.com/Hi-Jiajun/xiaomi-dijun-devicetree) | GPL-2.0-only（脚本 MIT） | XRING O1 GPU OPP/thermal/DPU/DP 设备树事实与寄存器时序参考 |
| [Hi-Jiajun/xiaomi-xring-o1-kernel-modules](https://github.com/Hi-Jiajun/xiaomi-xring-o1-kernel-modules) | GPL-2.0-only | XRING O1 `xres`/WALT/`gpufreq`/`ddr_devfreq`/`l3_devfreq`/thermal sysfs ABI 与约束对照参考（T67） |
| [shadow3aaa/frame-analyzer-ebpf](https://github.com/shadow3aaa/frame-analyzer-ebpf) | GPL-3.0 | T63 Android 17 `Surface::hook_queueBuffer` 只读 eBPF 帧时间观测器底座（[`host/frametime-observer/`](host/frametime-observer/)，保留完整 GPL-3.0 `LICENSE` 与 `NOTICES`） |
| [nasister/MaliShim](https://github.com/nasister/MaliShim) | 无 LICENSE | Mali-G925 单 Primary Command Buffer 重 Geometry Shader 触发 CS `0x58 DATA_INVALID_FAULT` 的拆分规避思路（未复制代码） |
| [MrClone22/PanVK-Mali](https://github.com/MrClone22/PanVK-Mali) | 无 LICENSE（驱动源码/补丁未公开） | G925 MC12 PanVK 排障环境变量、内存泄漏判定与诊断经验参考 |
| [lfdevs/termux-va](https://github.com/lfdevs/termux-va) | GPL-3.0 | Wave B 已实测评估但**未采用**（Android MediaCodec → VA-API 硬解/硬编桥）；当前不随仓分发或启用 |

## 五、小米平板 Linux 社区（Pad 5 / 6 / 6S Pro / 7 / 8 Pro）

以下项目为 [`container/tablet-ux/u2604-tablet-ux-polish.sh`](container/tablet-ux/u2604-tablet-ux-polish.sh) 与三指触控板重构提供了公开思路、桌面配置约定与硬件/驱动事实（未复制其源码；无许可仓库仅链接与描述）。

### 社区项目与上游源码参考

| 项目 / 作者 | 许可 | 参考内容 |
|---|---|---|
| [Huabin1010/dagu-mainline-linux](https://github.com/Huabin1010/dagu-mainline-linux) | GPL-2.0 | Pad 5 Pro 12.4（`dagu`）Ubuntu 26.04 GNOME 灰阶 fontconfig 与 Chromium `--disable-lcd-text` 思路；`elish` 同族 bring-up 参考 |
| [yzddmr6/xiaomipad-6pro-mainline](https://github.com/yzddmr6/xiaomipad-6pro-mainline) | MIT（集成原创；`liuqin-osk-guard` 扩展为 GPL-2.0-or-later） | Ubuntu 26.04 GNOME 50 平板集成参考：pogo 触控板 `ID_INPUT_TOUCHPAD_INTEGRATION=external` udev 规则、GNOME Shell 50 OSK guard 与 dconf/键盘约定 |
| [yzddmr6/xiaomipad-8pro-mainline](https://github.com/yzddmr6/xiaomipad-8pro-mainline) | MIT（集成原创；第三方文件按各自许可） | Pad 8 Pro（`piano`）Ubuntu 26.04 集成参考：Nanosic WN8030 键盘/触控板事实、GNOME Shell 50 OSK null-actor 补丁、IBus/Fcitx 输入说明 |
| [yzddmr6/linux-sm8750](https://github.com/yzddmr6/linux-sm8750) | GPL-2.0（内核） | Nanosic WN8030 触控板 HID 描述符/压力 quirk 与 piano/sheng 变体（只读参考） |
| [yzddmr6/linux-sm8450-liuqin](https://github.com/yzddmr6/linux-sm8450-liuqin) | GPL-2.0（内核） | Pad 6 Pro / Pad 6 Max（`yudi`）DTS 与 Nanosic 绑定参考 |
| [map220v/sm8550-mainline](https://github.com/map220v/sm8550-mainline) · [map220v/sm8150-mainline](https://github.com/map220v/sm8150-mainline) | GPL-2.0（内核） | Pad 6S Pro（`sheng`）/ Pad 5（`nabu`）DTS 与 Nanosic 驱动参考 |
| [blu-sharky/debian-piano](https://github.com/blu-sharky/debian-piano) | MIT | Pad 8 Pro Debian GNOME rootfs 参考；Nanosic 键盘/触控板/背光集成与 scale-2 GNOME 默认值 |
| [blu-sharky/linux-piano](https://github.com/blu-sharky/linux-piano) | GPL-2.0（内核） | Pad 8 Pro 内核/触控板上下文参考 |
| [yym108/xiaomi-pad-7-pro-mainline-linux](https://github.com/yym108/xiaomi-pad-7-pro-mainline-linux) | GPL-2.0 | Pad 7 Pro（`muyu`）Nanosic 键盘/触控板与 keyd 参考 |
| [Seeker0472/liuqin-nixos](https://github.com/Seeker0472/liuqin-nixos) | MIT | Pad 6 Pro GNOME seeded monitor/电源/盒盖策略与 dmabuf 策略参考 |
| [psych2090707/liuqin-fedora](https://github.com/psych2090707/liuqin-fedora) | MIT | Pad 6 Pro GNOME Wayland IBus 约定（`GTK_IM_MODULE` 不设置、`QT_IM_MODULES=wayland;ibus`）与 OSK 参考 |
| [dianqk/nixos-android-devices](https://github.com/dianqk/nixos-android-devices) | MIT | Pad 6S Pro（`sheng`）Nanosic 键盘/触控板补丁参考 |
| [wangtong10086/xiaomi-pad-6s-pro-linux-workstation](https://github.com/wangtong10086/xiaomi-pad-6s-pro-linux-workstation) | Apache-2.0 | Pad 6S Pro 键盘 input-mux/keylayout 参考（架构未采用） |
| [Mooling0602/nabu-nixos-wm](https://github.com/Mooling0602/nabu-nixos-wm) | MIT | Pad 5（`nabu`）CJK 字体、触控板模拟与 niri 桌面参考 |
| [pipa-project/postmarketos-builds](https://github.com/pipa-project/postmarketos-builds) · [pipa-project/pmaports-pipa](https://github.com/pipa-project/pmaports-pipa) | GPL-3.0 | Pad 6（`pipa`）设备参考 |
| [GNOME/gnome-shell](https://github.com/GNOME/gnome-shell) | GPL-2.0-or-later | GNOME Shell 50.1 `SwipeTracker` / `WorkspaceAnimationController` / `KeyboardManager` 源码审阅（三指手势与 OSK 结论）；[GNOME/mutter](https://gitlab.gnome.org/GNOME/mutter) 见上表 |
| [libinput](https://gitlab.freedesktop.org/libinput/libinput)（经 GitHub 镜像 [wayland-tablet/libinput](https://github.com/wayland-tablet/libinput) 查阅） | MIT | 触控板手势 delta 归一化、手指数切换超时、手掌/拇指/跳点阈值参考 |

### 无许可证文件仓库（仅链接/描述，未复制代码）

| 项目 / 作者 | 说明 |
|---|---|
| [tx0xyz/Guide-Linux-Nabu](https://github.com/tx0xyz/Guide-Linux-Nabu) | 仅重定向 README；Pad 5 指南入口 |
| [nabu-alarm/installation-guide](https://github.com/nabu-alarm/installation-guide) | Pad 5 Arch 安装/状态指南；Xiaomi Keyboard/Pen 状态参考 |
| [GUF296/xiaomi-pad-8-pro-linux](https://github.com/GUF296/xiaomi-pad-8-pro-linux) | Pad 8 Pro Ubuntu 24.04 rootfs/内核构建器；README 说明未在真机验证，无桌面 UX 配置 |
| [map220v/ubuntu-xiaomi-nabu](https://github.com/map220v/ubuntu-xiaomi-nabu) · [map220v/postmarket_xiaomi_nabu](https://github.com/map220v/postmarket_xiaomi_nabu) · [map220v/sheng_devauth](https://github.com/map220v/sheng_devauth) | Pad 5 / 6S Pro 设备构建器与键盘认证服务；仅参考 |

## 说明

- 若你是表中项目的作者，希望调整署名方式、补充链接或要求移除引用，请提 Issue。
- 表格顺序与重要性无关；新引入第三方代码或资产前，请同步更新 [`LICENSES.md`](LICENSES.md) 与本文件。

## AI 工具使用声明

本仓库代码、脚本与文档在编写过程中使用了以下 AI 工具辅助：

- **Gemini 4 Neon / Hydrogen**
- **GLM-5.4**
- **DeepSeek V4.1-Flash** / **DeepSeek V4.0-Pro**
- **MiniMax M4**

所有 AI 辅助产出均经**人工审阅**并在真机上**实测验证**后才提交；AI 不参与最终判断，仓库内容的正确性与安全性由维护者负责。
