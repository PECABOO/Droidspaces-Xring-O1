# `container/desktop-config/` — 容器桌面系统配置与会话服务（T20 / T26 / T27 / T28）

覆盖 Ubuntu 26.04 容器的 Wayland 桌面会话、GPU 栈环境变量分发、PipeWire 低延迟音频、外设 udev 直通与隐私隐藏、双向音量同步、`fstrim` 空间回收与电源键屏蔽等系统级配置文件。

## 文件清单

| 仓库路径 | 容器部署路径 | 说明 |
|---|---|---|
| [`etc/ubuntu2604-desktop.conf`](etc/ubuntu2604-desktop.conf) | `/etc/ubuntu2604-desktop.conf` | 默认桌面会话（`gnome` / `niri`）与 GPU 栈（`panvk` / `panfrost` / `bridge`）配置 |
| [`usr/local/bin/ubuntu2604-desktop-session`](usr/local/bin/ubuntu2604-desktop-session) | `/usr/local/bin/ubuntu2604-desktop-session` | 桌面会话启动入口（按 `GPU_STACK` 注入 `LD_LIBRARY_PATH`/Vulkan ICD/Anland 环境变量，同步到 `systemd --user` 并启用扩展） |
| [`usr/local/sbin/xring-card0.sh`](usr/local/sbin/xring-card0.sh) | `/usr/local/sbin/xring-card0.sh` | GPU 设备节点助手：创建 `/dev/dri/card0`（`226:0`）并在 `devtmpfs=0` 时补建 `/dev/mali0`（`10:295`）；`mknod` 不可用时软失败（退出 0） |
| [`usr/local/bin/u2604-electron-run`](usr/local/bin/u2604-electron-run) | `/usr/local/bin/u2604-electron-run` | Electron 纯 ANGLE → Vulkan → PanVK 启动包装；`U2604_ELECTRON_SAFE=1` 保守开关；含 `--print-command` 与安全的 `.desktop` `Exec=` 包装/回滚（`--refresh-backup` 刷新升级后的备份） |
| [`usr/local/bin/u2604-electron-autowrap`](usr/local/bin/u2604-electron-autowrap) | `/usr/local/bin/u2604-electron-autowrap` | 自动检测并包装新安装/升级的 Electron `.desktop`（严格排除浏览器、OBS、Qt/GTK、Wine、Tauri 等；已包装零写入；支持忽略表、哨兵、回滚全部） |
| [`etc/apt/apt.conf.d/99-u2604-electron-autowrap`](etc/apt/apt.conf.d/99-u2604-electron-autowrap) | `/etc/apt/apt.conf.d/99-u2604-electron-autowrap` | APT `DPkg::Post-Invoke` 钩子：每次安装/升级后运行系统级自动包装 |
| [`etc/systemd/system/u2604-electron-autowrap.path`](etc/systemd/system/u2604-electron-autowrap.path) | `/etc/systemd/system/u2604-electron-autowrap.path` | 系统级 `systemd.path` 监视 `/usr/share/applications` 与 `/usr/local/share/applications` |
| [`etc/systemd/system/u2604-electron-autowrap.service`](etc/systemd/system/u2604-electron-autowrap.service) | `/etc/systemd/system/u2604-electron-autowrap.service` | 系统级 `oneshot` 服务：调用 `u2604-electron-autowrap --system --quiet` |
| [`systemd/user/u2604-electron-autowrap.path`](systemd/user/u2604-electron-autowrap.path) | `~/.config/systemd/user/u2604-electron-autowrap.path` | 用户级 `systemd.path` 监视 `~/.local/share/applications` |
| [`systemd/user/u2604-electron-autowrap.service`](systemd/user/u2604-electron-autowrap.service) | `~/.config/systemd/user/u2604-electron-autowrap.service` | 用户级 `oneshot` 服务：调用 `u2604-electron-autowrap --user --quiet` |
| [`usr/local/bin/u2604-gpu-diag`](usr/local/bin/u2604-gpu-diag) | `/usr/local/bin/u2604-gpu-diag` | 只读、自动脱敏的 GPU/Electron/Wayland/Xwayland 诊断包采集器（输出 `0600` tar.gz） |
| [`etc/pam.d/u2604-autologin`](etc/pam.d/u2604-autologin) | `/etc/pam.d/u2604-autologin` | 原生 `seat0` 图形会话 PAM 登录配置（配合 Polkit 原生放行外接 USB 挂载） |
| [`etc/pipewire/pipewire.conf.d/60-u2604-48k-lowlatency.conf`](etc/pipewire/pipewire.conf.d/60-u2604-48k-lowlatency.conf) | `/etc/pipewire/pipewire.conf.d/60-u2604-48k-lowlatency.conf` | T20 锁定 48 kHz 与 `512` quantum 低延迟音频管线（10.7 ms） |
| [`usr/local/bin/u2604-volume-sync`](usr/local/bin/u2604-volume-sync) | `/usr/local/bin/u2604-volume-sync` | HyperOS `STREAM_MUSIC` 与 GNOME PipeWire 双向音量同步守护进程 |
| [`systemd/user/u2604-volume-sync.service`](systemd/user/u2604-volume-sync.service) | `~/.config/systemd/user/u2604-volume-sync.service` | 用户级 systemd 单元（挂在 `default.target`，依赖 PipeWire） |
| [`etc/chromium.d/u2604-wayland`](etc/chromium.d/u2604-wayland) | `/etc/chromium.d/u2604-wayland` | Chromium 原生 Wayland + ANGLE Vulkan（PanVK 直连，禁用 WebGPU GL 互操作冲突路径） |
| [`etc/udev/rules.d/99-u2604-usb-dev.rules`](etc/udev/rules.d/99-u2604-usb-dev.rules) | `/etc/udev/rules.d/99-u2604-usb-dev.rules` | T26 放行外部 `ttyACM`/`ttyUSB`（`dialout`）、原始 USB（`plugdev`）与常见单片机调试器 `hidraw` |
| [`etc/udev/rules.d/99-u2604-hide-system-volumes.rules`](etc/udev/rules.d/99-u2604-hide-system-volumes.rules) | `/etc/udev/rules.d/99-u2604-hide-system-volumes.rules` | 对非 USB 块设备设置 `UDISKS_IGNORE=1`，隐藏宿主内部 UFS 分区与 loop 卷 |
| [`etc/systemd/logind.conf.d/99-power-key.conf`](etc/systemd/logind.conf.d/99-power-key.conf) | `/etc/systemd/logind.conf.d/99-power-key.conf` | 忽略容器内电源键/挂起/合盖事件（交由 Android 宿主处理） |
| [`etc/systemd/sleep.conf.d/99-container.conf`](etc/systemd/sleep.conf.d/99-container.conf) | `/etc/systemd/sleep.conf.d/99-container.conf` | 禁止容器内部执行休眠/挂起 |
| [`etc/systemd/system/fstrim.timer.d/99-container.conf`](etc/systemd/system/fstrim.timer.d/99-container.conf) | `/etc/systemd/system/fstrim.timer.d/99-container.conf` | T25 清空 `ConditionVirtualization=`，启用每周容器空间自动回收 |
| [`etc/systemd/system/fstrim.service.d/99-container.conf`](etc/systemd/system/fstrim.service.d/99-container.conf) | `/etc/systemd/system/fstrim.service.d/99-container.conf` | 仅对 `/` 执行 `/sbin/fstrim -v /`（不触碰绑定挂载或外接 U 盘） |
