# 许可对照表 / Per-path license map

本仓库整体以 **GPL-3.0** 发布（见 [`LICENSE`](LICENSE)），但其中包含**第三方补丁文件**，
这些文件**不适用** GPL-3.0，而是继续遵循其上游许可。逐目录对照如下。

| 路径 | 许可 | 上游来源 | 说明 |
|---|---|---|---|
| `container/panvk/patches/*.patch` | **MIT** | [mesa3d/mesa](https://gitlab.freedesktop.org/mesa/mesa) / [Alhkxsj/mesa](https://github.com/Alhkxsj/mesa) | 对 Mesa 源码的补丁，随 Mesa 以 MIT 分发；补丁文件已带 SPDX 头 |
| `container/panvk/patches-kbase-20261208/*.patch` | **MIT** | [mesa3d/mesa](https://gitlab.freedesktop.org/mesa/mesa) / [Alhkxsj/mesa](https://github.com/Alhkxsj/mesa) | 对 `kbase-20261208` 基线 Mesa 源码的 12 个 PanVK / Native Panfrost 补丁，随 Mesa 以 MIT 分发；补丁文件已带 SPDX 头 |
| `container/panvk/`（`u2604-gpu-stack`、`panvk-run`、`panfrost-run`、`README.md`） | **GPL-3.0-or-later** | 本仓库原创 | 容器内 GPU 栈切换与隔离运行包装 |
| `container/mutter-anland/*.patch` | **GPL-2.0-or-later** | [GNOME/mutter](https://gitlab.gnome.org/GNOME/mutter) | 对 mutter 的补丁，沿用 mutter 许可 |
| `container/niri-anland/*`（`config.kdl`、`ubuntu2604-desktop-session`、`build-*.sh`） | **GPL-3.0** | 本仓库原创（受 [niri](https://github.com/YaLTeR/niri) 配置格式影响） | 本仓库代码 |
| `container/input-bridges/*` | **GPL-3.0** | 本仓库原创（部分文件带 `GPL-3.0-or-later` SPDX 头） | 容器侧触控板与磁吸键盘桥接守护、CLI、协议/状态机头、systemd unit 与单测（无二进制） |
| `container/powersave/*` | **GPL-3.0** | 本仓库原创 | T22 容器侧亮熄屏省电闭环守护、CLI、`devfreq` 钩子与离线单测 |
| `container/kbuild-tools/*` | **GPL-3.0** | 本仓库原创 | 容器内 ARM64 模块编译与 `kCFI` / `BTI` / `MODVERSIONS` 静态审计工具（目标 GKI 内核源码为 GPL-2.0，不随仓库分发） |
| `container/desktop-config/*` | **GPL-3.0** | 本仓库原创 | 容器桌面会话入口、PipeWire / PAM / udev / Chromium / systemd drop-in 与 `u2604-volume-sync` 配置 |
| `container/gnome-extensions/*`（`android-brightness@u2604`、`clock-left@u2604`、`snappy-swipe@u2604`） | **GPL-3.0** | 本仓库原创 | 自研 GNOME Shell 50 `@u2604` 扩展源码（不收录第三方扩展） |
| `container/wine/t14-polish/*` | **GPL-3.0** | 本仓库原创 | Hangover / Wine CJK、HiDPI、PulseAudio 注册表模板、环境隔离启动器、`u2604-probe.c` 与 `test-t14.sh`（无 `.exe`） |
| `container/xwayland/`（`Xwayland`、`Xwayland-kbase`、`xwayland-glamor-verify.sh`） | **GPL-3.0** | 本仓库原创 | 启动包装与验证脚本；上游 [`eMoonT/xwayland-kbase`](https://github.com/eMoonT/xwayland-kbase) 为 **MIT**（单独构建，不随仓分发） |
| `kernel/patches/001.GKI-6.12-or-above-fix_sysvipc_kabi.patch` | **GPL-3.0-only** | [ravindu644/Droidspaces-OSS](https://github.com/ravindu644/Droidspaces-OSS) 发布的 GKI kABI 补丁 | 用于把新字段搬进 `task_struct` 空洞，保持 CRC 零漂移；已带 SPDX 头 |
| `container/steam/*`（`u2604-install-steam`、`steam-panvk`、`deploy-steam-installer.sh`、`compat-hangover/*`） | **GPL-3.0-or-later** | 本仓库原创（零 Valve 闭源二进制分发） | 运行时从 Valve 官方 CDN 拉取并按官方 manifest 校验，图标从官方解压包本地提取 |
| `host/ksu-module/u2604_mali_host/*` | **GPL-3.0** | 本仓库原创（脚本带 `GPL-3.0-or-later` SPDX 头） | KernelSU 宿主模块 `v1.2.0` 脚本与 4 个自研守护 C 源码 + 单测（无 ELF / `.ko`，不含第三方 `u2604-mali-bridge`） |
| `docs/guides/*` | **GPL-3.0** | 本仓库原创 | 平板本地编译与外设直通、容器空间在线回收实操指南 |
| 其余 `kernel/`、`host/`、`docs/`、根目录脚本 | **GPL-3.0** | 本仓库原创 | 仅**参考**第三方流程，未复制其代码 |
| xwayland-satellite 相关构建脚本引用的上游源码 | **MPL-2.0** | [Supreeeme/xwayland-satellite](https://github.com/Supreeeme/xwayland-satellite) | 仅在构建时下载，不随本仓库分发 |

## 关于「未声明许可」的第三方仓库

[shu0011/dijun-kernel-ci](https://github.com/shu0011/dijun-kernel-ci) 与
[collegeming/xring-o3-droidspaces-package](https://github.com/collegeming/xring-o3-droidspaces-package)
**未提供任何开源许可**。因此本仓库：

- **不再分发**对其文件的逐行 diff（原 `kernel/patches/dijun-kernel-ci-noksu-ds.patch` 已移除）；
- 改为在 [`kernel/dijun-ci-config.md`](kernel/dijun-ci-config.md) 中用**我们自己的语言**描述所需的配置变更（属于功能性事实，非表达性代码）；
- 仅以链接与校验值的形式引用对方发布的产物，不随仓库分发。

## SPDX

仓库内脚本与补丁文件尽量在首行标注 `SPDX-License-Identifier`。若发现遗漏或标注错误，
欢迎提 Issue 指出，我们会修正。
