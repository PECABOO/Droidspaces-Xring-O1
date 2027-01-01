# container/steam/ — 原生 ARM64 Steam 一键安装与 PanVK 兼容层配置

本目录提供面向 **Xiaomi Pad 7 Ultra（XRING O1 / Mali-G925 MC16）** Ubuntu 26.04 容器的原生 ARM64 Steam 完整部署脚本。

- **零闭源二进制分发**：本目录不包含任何 Valve 闭源客户端文件或商标图标；所有 Steam 客户端文件均在用户点击安装时从 Valve 官方 CDN 实时下载，并按官方 manifest 的 `size` + `sha256` 强制校验。
- **零个人隐私**：不包含任何账号、登录态、`userdata/` 或 `config/`。
- **单脚本一键复现**：用户点击桌面上的「一键安装 Steam」图标（或运行 `u2604-install-steam`），即可复现当前完整的 Steam + `steam-panvk` + 官方图标 + Hangover 11.16 / DXVK 2.7.1 (arm64ec) 兼容层状态。

## 目录结构

```text
container/steam/
├── u2604-install-steam           # 一键在线安装与环境复现主脚本（v1.1.0，可独立运行）
├── u2604-install-steam.desktop   # 桌面/菜单一键安装入口（标准脚本图标 Icon=text-x-script）
├── steam-panvk                   # Steam 桌面启动器（X11/CEF + -nobigpicture + 剔除 UI PanVK 冲突）
├── steam-panvk.desktop           # 安装后生成的 Steam 启动入口（Icon=steam-panvk）
├── deploy-steam-installer.sh     # 容器/镜像打包辅助：把一键安装脚本部署到系统与桌面
└── compat-hangover/              # Steam Play 兼容工具注册模板（u2604-hangover-11.16）
    ├── compatibilitytool.vdf
    ├── toolmanifest.vdf
    ├── proton                    # Proton 兼容入口（自动注入 DXVK arm64ec + 精确 PID 清理 wineboot）
    └── version
```

## 快速使用（容器内）

### 方式 A：直接运行一键安装器

```bash
# 安装到系统（或直接运行 ./u2604-install-steam）
sudo bash container/steam/deploy-steam-installer.sh

# 普通桌面用户执行（或直接双击桌面上的「一键安装 Steam」脚本图标）
u2604-install-steam
```

安装完成后会自动完成以下全部配置：
1. 从 Valve 官方 CDN 下载 `steamdeck_publicbeta_linuxarm64` 全部组件并完成 `size` + `SHA256` 校验后解压到 `~/.local/share/Steam`；
2. 建立 `~/.steam/*` 与 `steamrtarm32` 共 8 条必需软链，并生成统一 `~/.local/share/u2604-steamrt-shim`；
3. 部署 `steam-panvk` 启动器（`/usr/local/bin/steam-panvk`，无 root 时回落 `~/.local/bin/steam-panvk`）；
4. 从官方解包产物 `$STEAM_ROOT/public/steam_tray_posix.png` 提取 128×128 官方 Steam 图标至 `~/.local/share/icons/hicolor/128x128/apps/steam-panvk.png`，并生成应用菜单与桌面的 `Steam` 图标（支持已有 `steam-panvk.svg`）；
5. 注册 `~/.local/share/Steam/compatibilitytools.d/u2604-hangover-11.16/`；
6. 自动检查 Hangover 11.16 + DXVK 2.7.1（`arm64ec`）+ PanVK 版 `/usr/local/bin/wine-mali`：已就位则跳过，缺失时按官方 SHA-256 校验下载并安装（可用 `--skip-hangover` 跳过或 `--hangover-tar <file>` 离线提供）。

### 方式 B：常用选项

```bash
u2604-install-steam --check              # 仅检查依赖、软链、启动器、图标与兼容层状态（只读）
u2604-install-steam --dry-run            # 仅拉取并解析官方 manifest，不写盘
u2604-install-steam --force              # 强制重装/更新客户端（保留 steamapps/userdata/config）
u2604-install-steam --skip-hangover      # 仅装 Steam 客户端、启动器、图标与 VDF 注册
u2604-install-steam --hangover-tar FILE  # 离线指定已下载的 hangover_11.16_ubuntu2604_resolute_arm64.tar
```

## 为什么 Steam 客户端 UI 需要 `steam-panvk`

1. **`SDL_VIDEODRIVER=x11`**：桌面会话导出 `wayland`，Steam 自带 SDL 无原生 Wayland 后端，`steamwebhelper` 会断言失败并每 10 s 重启循环。
2. **剔除 PanVK / Panfrost / Mali-bridge 环境变量**：桌面会话导出的 `LD_LIBRARY_PATH=/opt/u2604-panvk/lib` 等会导致 Steam 自身的 CEF UI 崩溃；剔除仅作用于客户端 UI 进程，启动 Windows 游戏时由 `u2604-hangover-11.16/proton` → `/usr/local/bin/wine-mali` → `panfrost-run` 自动启用 Native Panfrost GL 4.6（OpenGL）与 PanVK Vulkan 1.4（DXVK 2.7.1 arm64ec 硬件渲染）。
3. **`-nobigpicture`**：Big Picture（`-gamepadui`）在当前 Xwayland GLX 路径下会报 `GLXBadPixmap` 导致无画面，默认使用桌面模式登录窗口。

## 打包下一版公开 rootfs 时的桌面预置清单

若希望在后续公开 rootfs 镜像中实现「桌面上放一个正常脚本图标，用户点完即复现完整 Steam 状态且不含个人隐私」：

1. **清理任何本机 Steam 账号与闭源客户端文件**（严禁打包进公开镜像）：
   ```bash
   rm -rf /home/ubuntu/.local/share/Steam /home/ubuntu/.steam \
          /home/ubuntu/.local/share/applications/steam-panvk.desktop \
          /home/ubuntu/桌面/steam-panvk.desktop /home/ubuntu/Desktop/steam-panvk.desktop \
          /home/ubuntu/.local/share/icons/hicolor/*/apps/steam-panvk.*
   ```
2. **预置桌面一键安装脚本入口**（使用标准脚本图标 `Icon=text-x-script`）：
   ```bash
   sudo bash container/steam/deploy-steam-installer.sh
   ```
3. **可选预装开源兼容层**：若镜像中已按开源合规方式装好 Hangover 11.16（LGPL-2.1）与 DXVK 2.7.1（zlib），用户在桌面点击「一键安装 Steam」时脚本会自动识别 `[ok]` 并跳过 292 MiB 下载，仅需下载官方 Steam 客户端即可完成全部配置。
