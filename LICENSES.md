# 许可对照表 / Per-path license map

本仓库整体以 **GPL-3.0** 发布（见 [`LICENSE`](LICENSE)），但其中包含**第三方补丁文件**，
这些文件**不适用** GPL-3.0，而是继续遵循其上游许可。逐目录对照如下。

| 路径 | 许可 | 上游来源 | 说明 |
|---|---|---|---|
| `container/panvk/patches/*.patch` | **MIT** | [mesa3d/mesa](https://gitlab.freedesktop.org/mesa/mesa) / [Alhkxsj/mesa](https://github.com/Alhkxsj/mesa) | 对 Mesa 源码的补丁，随 Mesa 以 MIT 分发；补丁文件已带 SPDX 头 |
| `container/mutter-anland/*.patch` | **GPL-2.0-or-later** | [GNOME/mutter](https://gitlab.gnome.org/GNOME/mutter) | 对 mutter 的补丁，沿用 mutter 许可 |
| `container/niri-anland/*`（`config.kdl`、`ubuntu2604-desktop-session`、`build-*.sh`） | **GPL-3.0** | 本仓库原创（受 [niri](https://github.com/YaLTeR/niri) 配置格式影响） | 本仓库代码 |
| `kernel/patches/001.GKI-6.12-or-above-fix_sysvipc_kabi.patch` | **GPL-3.0-only** | [ravindu644/Droidspaces-OSS](https://github.com/ravindu644/Droidspaces-OSS) 发布的 GKI kABI 补丁 | 用于把新字段搬进 `task_struct` 空洞，保持 CRC 零漂移；已带 SPDX 头 |
| `container/steam/*`（`u2604-install-steam`、`steam-panvk`、`deploy-steam-installer.sh`、`compat-hangover/*`） | **GPL-3.0-or-later** | 本仓库原创（零 Valve 闭源二进制分发） | 运行时从 Valve 官方 CDN 拉取并按官方 manifest 校验，图标从官方解压包本地提取 |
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
