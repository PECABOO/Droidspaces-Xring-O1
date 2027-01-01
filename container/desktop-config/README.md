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
| [`usr/local/bin/u2604-obs`](usr/local/bin/u2604-obs) | `/usr/local/bin/u2604-obs` | OBS Studio 启动包装：XRING O1 仅有 `/dev/dri/card0`，自动注入 `libu2604_dri_render.so` 的 `renderD128→card0` 重定向与 `LIBVA_DRIVER_NAME=u2604`，使 OBS 的 `obs-ffmpeg` 正常探测 `ffmpeg_vaapi_tex` / `hevc_ffmpeg_vaapi_tex` |
| [`usr/local/bin/obs`](usr/local/bin/obs) | `/usr/local/bin/obs` | 同名入口包装（优先于 `/usr/bin/obs`），让 GNOME 桌面图标（`Exec=obs`）与命令行都走 `u2604-obs` 的 Panfrost + VA-API 环境 |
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
| [`usr/local/bin/switch-desktop`](usr/local/bin/switch-desktop) | `/usr/local/bin/switch-desktop` | 在 `gnome` 与 `niri` 桌面会话间切换并重启 `desktop-session.service` |
| [`usr/local/bin/android-volume`](usr/local/bin/android-volume) | `/usr/local/bin/android-volume` | 通过 `/opt/mb-sock/brightness.sock` 查询/调节 Android `STREAM_MUSIC` 音量 |
| [`usr/local/bin/brightness`](usr/local/bin/brightness) | `/usr/local/bin/brightness` | 通过 `/opt/mb-sock/brightness.sock` 查询/调节 Android 屏幕亮度与自动亮度开关 |
| [`etc/wireplumber/wireplumber.conf.d/50-u2604-no-snapd.conf`](etc/wireplumber/wireplumber.conf.d/50-u2604-no-snapd.conf) | `/etc/wireplumber/wireplumber.conf.d/50-u2604-no-snapd.conf` | 在无 snapd 的容器内禁用 WirePlumber `support.portal-permissionstore` |
| [`etc/wireplumber/wireplumber.conf.d/60-u2604-anland-mic-default.conf`](etc/wireplumber/wireplumber.conf.d/60-u2604-anland-mic-default.conf) | `/etc/wireplumber/wireplumber.conf.d/60-u2604-anland-mic-default.conf` | Anland 音频默认输入音量 100% 与 DSP 配置 |
| [`etc/libinput/local-overrides.quirks`](etc/libinput/local-overrides.quirks) | `/etc/libinput/local-overrides.quirks` | 小米磁吸键盘触控板 `libinput` quirks（移除压力/距离轴并禁用掌压阈值） |
| [`etc/ubuntu2604-kbd.conf`](etc/ubuntu2604-kbd.conf) | `/etc/ubuntu2604-kbd.conf` | `u2604` 键盘桥默认配置（`DEBUG=0`） |
| [`etc/systemd/system/xring-card0.service`](etc/systemd/system/xring-card0.service) | `/etc/systemd/system/xring-card0.service` | 开机调用 `/usr/local/sbin/xring-card0.sh` 创建 GPU 设备节点 |
| [`etc/systemd/system/desktop-session.service.d/10-logind-session.conf`](etc/systemd/system/desktop-session.service.d/10-logind-session.conf) | `/etc/systemd/system/desktop-session.service.d/10-logind-session.conf` | 为 `desktop-session.service` 绑定 `u2604-autologin` PAM 与 `seat0` 会话环境 |
| [`etc/systemd/system/desktop-session.service.d/20-flatpak-xdg.conf`](etc/systemd/system/desktop-session.service.d/20-flatpak-xdg.conf) | `/etc/systemd/system/desktop-session.service.d/20-flatpak-xdg.conf` | 向 `desktop-session.service` 注入 Flatpak `XDG_DATA_DIRS` |
| [`etc/systemd/system/desktop-session.service.d/30-self-heal.conf`](etc/systemd/system/desktop-session.service.d/30-self-heal.conf) | `/etc/systemd/system/desktop-session.service.d/30-self-heal.conf` | 会话自愈 drop-in（`Restart=always`，与 [`../gnome-session/desktop-session.service.d-restart.conf`](../gnome-session/desktop-session.service.d-restart.conf) 逐字节一致） |
| [`etc/systemd/system/user@1000.service.d/20-u2604-media-rw.conf`](etc/systemd/system/user@1000.service.d/20-u2604-media-rw.conf) | `/etc/systemd/system/user@1000.service.d/20-u2604-media-rw.conf` | 为 `user@1000` 补充 `aid_media_rw` 附属组 |
| [`systemd/user/u2604-ibus-x11.service`](systemd/user/u2604-ibus-x11.service) | `~/.config/systemd/user/u2604-ibus-x11.service` | 按需 Xwayland 的 IBus X11 (XIM) 桥接用户单元 |
