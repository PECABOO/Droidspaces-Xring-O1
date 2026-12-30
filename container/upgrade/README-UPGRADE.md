<!-- SPDX-License-Identifier: LicenseRef-MITNC-1.0 -->
# ubuntu2604 无损原地升级指南（v1.1.0 / v1.2.0 / v1.2.1 / v1.2.2 / v1.2.3 / v1.2.4 / v1.2.5 / v1.2.8 → v1.2.8）

> **🌐 [English Version](README-UPGRADE.en.md)**

本升级包用于把已安装的 Ubuntu 26.04 XRING O1 `ubuntu2604` 容器**原地、无损**升级到 `v1.2.8`，同时兼容 `v1.1.0`、`v1.2.0`、`v1.2.1`、`v1.2.2`、`v1.2.3`、`v1.2.4`、`v1.2.5` 与 `v1.2.6` 八种旧版本。**无需重装 rootfs、无需 ADB、不会触碰 `/home/ubuntu` 用户数据、账户密码、主机名、machine-id 或用户自行安装的 APT/Flatpak/Snap 应用。**

`v1.2.8` 新增更新（兼容并保留全部 `v1.2.6` 特性）：

- **宿主模块 `v1.2.8`（`versionCode=1280`）**：`u2604-touchpad-grabd` 冷启 60 s → 2 s 速抓（64-PID 尾部窗口未命中时即时回落全量扫描）；`u2604-vpn-sync.sh` T79-VPN 加固（add-before-delete 插新删旧、策略规则抢占告警、默认关闭的可选 `U2604_VPN_KILLSWITCH=1` 断线保护）。
- **X11 Electron 冷启自动 HiDPI 缩放**：`/usr/local/bin/u2604-electron-run` 在 `--gpu-compositing` 且未显式指定 `--ozone-platform` / `--force-device-scale-factor` 时自动注入 `--force-device-scale-factor=<scale>`（支持 `U2604_ELECTRON_NO_SCALE=1` 与 `U2604_ELECTRON_SCALE_FACTOR`）。
- **触控板桥接优先级**：`u2604-touchpad-bridge.service` 从 `Nice=-5` 提升至 `Nice=-10`。
- **Mutter-Anland 9 补丁 & PanVK `main@cf5d55b6f4`（6 补丁）**：受保护替换 `libmutter-18.so.0.0.0`（含补丁 #8 X11 CSD HiDPI 拖拽缩放回退、补丁 #9 Anland 重连指数退避）；`/opt/u2604-panvk/` 原子切换升级至 `Alhkxsj/mesa main@cf5d55b6f4` + 6 个重基 MIT 补丁（原 `0007`/`0008` 已合入上游退休；合并 `dimensity-9300-fullstack`，同包内置 PanVK+Zink GL 4.6 与 Native Panfrost GL 4.6）；同步更新 `ubuntu2604-desktop-session`、`panvk-run`、`panfrost-run`，通过 `MESA_LOADER_DRIVER_OVERRIDE=zink` + `PANFROST_KBASE_GL_DEFAULT=zink` 默认保持 PanVK+Zink。

保留的 `v1.2.6` 核心更新：**T64 PanVK 库、T59 `mutter-anland` 第 7 补丁双库、T74 Phase 1/2 硬解链路、`gpufreq-boostd v3.4`、`u2604-frametime` 与 Electron 自动包装**（宿主 `u2604-host-oneclick-1.2.8.zip` 与容器 payload 同步，完整保留 `v1.2.5` 的 T57–T62 优化、`v1.2.4` 显示卡死加固/`30-self-heal.conf`/跨 netns `refresh-display.sh`、`v1.2.3` 安全加固与双层 `ftun.ko` 防护）：

- **宿主模块（自 `v1.2.6` 起内置，随 `v1.2.8` 同步保留）**：新增 `u2604-vdecd`（T74 Phase 1 零拷贝 DMA-BUF 硬件解码桥，由 `u2604-host-gate.sh` 随容器启停）、`u2604-frametime`（T63 只读 Android 17 eBPF 帧时间观测器）、`u2604-sched-tune.sh`（XRING O1 前台 CPU 调度档）与 `u2604-vpn-sync.sh`（零空转事件驱动 VPN 路由同步）；`u2604-gpufreq-boostd` 升级至 v3.4（T67 XRING O1 120 Hz DVFS 增益）；`u2604-powersave-watch.sh` 增加 T57 自动提升容器用户应用（auto user-app promotion）；`customize.sh` / `service.sh` 将上述新增脚本与二进制同步至 `/data/adb/u2604-mali-host/` 并设置 `0755`。
- **T64 PanVK 库**：使用 `u2604-mesa-t64-exp.tar.zst` 的 `lib/`（resolve-only fragment、MSRTSS 门控与 WLS guard 补丁）替换 `/opt/u2604-panvk/lib/`，通过 `/opt/u2604-panvk` 同分区原子目录切换完成，并保留现有的 `libXxf86vm.so*` / `libxcb-glx.so*` 符号链接；旧 `lib` 目录完整备份到 `/opt/u2604-panvk/backup/lib-pre-v128/`。
- **T59 `mutter-anland` 第 7 补丁（同时安装两枚库）**：替换 `/usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0`（11/11 标记 + `/usr/libexec/mutter-x11-frames`）与 `/usr/lib/aarch64-linux-gnu/mutter-18/libmutter-clutter-18.so.0.0.0`（`clutter_stage_view_set_anland_partial_redraw_func` / `clutter_stage_view_adjust_anland_redraw_clip`）；两枚旧库都备份在 `/opt/u2604-panvk/backup/` 下（**绝不在 `/usr/lib/aarch64-linux-gnu/` 留下 `.bak` `.so` 文件**，避免 `ldconfig` 把 `libmutter-18.so.0` 指向备份），安装完成后运行 `ldconfig`。
- **T74 Phase 2 VA-API 1.23 驱动**：安装 `u2604_drv_video.so` 到 `/usr/lib/aarch64-linux-gnu/dri/`、`libu2604_dri_render.so` 到 `/usr/local/lib/`，并安装 `/etc/profile.d/u2604-vaapi.sh`（驱动就绪时导出 `LIBVA_DRIVER_NAME=u2604`）。
- **Electron 包装与自动包装**：更新 `/usr/local/bin/u2604-electron-run`（VA-API 特性与 `--render-node-override=/dev/dri/card0` 自动注入、`U2604_ELECTRON_NO_VAAPI=1` 回退）、新增 `/usr/local/bin/u2604-electron-autowrap`、APT `DPkg::Post-Invoke` 钩子 `/etc/apt/apt.conf.d/99-u2604-electron-autowrap` 以及系统级/用户级 `systemd.path` 监视单元（`.path` + `.service`）。
- **废弃挂载清理**：若 `/home/ubuntu/sdcard` 已是符号链接，升级器会干净移除旧的 `/etc/systemd/system/home-ubuntu-sdcard.mount` 及其 wants 链接，并保留备份供回滚。
- **完整继承 `v1.2.5` / `v1.2.4` / `v1.2.3`**：T57–T62 120 Hz 调度/内存优化、`u2604-kbd-grabd` `uid 1000` `SO_PEERCRED` 热修、6 补丁 `libmutter` 的 `30-self-heal.conf` 自愈、跨 netns `refresh-display.sh`、宿主门控/守护加固、输入桥接与双层 `ftun.ko` 防护。

升级流程共 3 步：

1. **宿主侧**：在 KernelSU 中覆盖安装 `u2604-host-oneclick-1.2.8.zip`（若不使用 `u2604_mali_host` 或用于其他 XRING O1 发行版，也可单独安装通用模块 `xring-o1-ftun-fix-ksu-v1.0.zip`；可选：同时升级 Droidspaces 到 `v7.6.0` 时运行 `u2604-v760-compat-migrate.sh`）。
2. **容器侧**：把本归档 `u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.8.tar.xz` 传入 `ubuntu2604` 容器内解压，先 `--dry-run` 再 `--apply`。
3. **验证 / 回滚**：运行 `--status` 确认版本；如需还原可执行 `--rollback`。

---

`v1.2.8` 新增重点（保留全部 `v1.2.7` / `v1.2.6` 能力）：

- **T81 Mutter/Clutter 部分重绘优化**：`libmutter-18.so.0.0.0` 与 `mutter-18/libmutter-clutter-18.so.0.0.0` 新增 `clutter_stage_view_queue_anland_empty_clip`（SDR `idle_keepalive_cb` 不再全屏失效 `buffer_damage_valid[]`），默认开启 `ANLAND_PARTIAL_REDRAW=1`，并保留 `3f02cc2` 防闪黑 keepalive 守卫。
- **T82 Wine/Box64**：`wine64-box` 导出 `BOX64`，`wineserver-box` 动态解析 `BOX64` / `U2604_BOX64_BIN` / `/opt/u2604-box64-exp/bin/box64`。
- **T83 Loop 队列优化**：新增 `u2604-loop-tune.sh`（`read_ahead_kb=512` + `lazytime`），已接入 `u2604-host-gate.sh`、`customize.sh`、`service.sh`。
- **T84 无头 GPU ABBA 基准工具**：新增 `/usr/local/bin/u2604-gpu-bench-ab.sh`（`MESA_LOADER_DRIVER_OVERRIDE` 严格隔离）。
- **T85 帧时间驱动 DVFS（`gpufreq-boostd v3.5` + `u2604-frametime`）**：40B LE `AF_UNIX SOCK_DGRAM` 遥测协议、Fast-Up / Smooth-Down、stale 窗口防抖与 `--daemon --package` 自动重连。
- **T86/T86-B VA-API 视频解码优化**：NEON NV12 平面复制、memfd 跳过无效 `dma_buf_sync`、AV1 Annex A.3 修正（默认关闭）；HEVC 10-bit `P010` 实机 `PSNR=inf` 但默认关闭（`U2604_VAAPI_ENABLE_P010=0`、`U2604_VAAPI_ENABLE_AV1=0`）。
- **T87 零 fork 10 核集群隔离调度器（`u2604-schedd`）**：动态读取 XRING O1 `cpu_capacity` / `related_cpus`（`eff=0-1`、`prime=8-9`、`rt=2-9`、`build=0-7`），4 级分类隔离编译任务并保留 `3f02cc2` `oom_score_adj<=200` 自由窗口语义。
- **T89–T94 宿主与容器精简**：`powersave-watch` 与 `u2604-schedd` 协作并修复 Android `mksh` `st_size==0` procfs `read` 截断；`gpufreq-boost-watchdog.sh` 零 fork FIFO `wd_sleep`；T90 `mm_tune` 扩展 `page-cluster=0` / `stat_interval=10`；T91 `systemd-coredump` 禁用与 PSI/`/dev/shm`/zRAM 画像；T92 `fps-lock.cache`；T93 `u2604-shader-cache-ctl.sh`；T94 Chromium `/dev/shm` 动态门控。
- **完整基线根文件系统镜像**：新安装用户继续沿用 `v1.2.6` 发布的基线 rootfs 镜像，再覆盖升级到 `v1.2.8`。

## 第 1 步：宿主侧（Host / KernelSU）

1. 在平板的 KernelSU 管理器中选择 **模块 → 安装**，选中并覆盖安装：
   - `u2604-host-oneclick-1.2.8.zip`（Release 包内 `version=v1.2.8`、`versionCode=1280`；仓库 `module.prop` 同步为 `version=v1.2.8`、`versionCode=1280`，`versionCode` 必须单调递增）
   - 该模块已包含全部宿主守护进程（`u2604-gpufreq-boostd` v3.4 [T58+T67]、新编译的 `u2604-vdecd` [T74 Phase 1]、`u2604-frametime` [T63]、T57 自动用户应用提升的 `u2604-powersave-watch.sh`、`u2604-sched-tune.sh`、`u2604-vpn-sync.sh`、`u2604-kbd-grabd` uid 1000 热修、`u2604-touchpad-grabd`、`u2604-brightnessd`、T61 `u2604-host-gate.sh`），加固后的 `persist/refresh-display.sh`、`post-fs-data.sh`、`service.sh`（顶部同步运行 `u2604-ftun-guard.sh --unload`）、`persist/u2604-ftun-guard.sh`、`sepolicy.rule`、`system.prop`、`persist/u2604-v760-host-preflight.sh`、`persist/u2604-v760-compat-migrate.sh` 以及相关 supervisor 脚本，覆盖安装不会清除现有容器镜像或数据。
   - **适用模式（真机已验）**：
     - **永久 KSU**：重启后 `post-fs-data.sh` 在 Android 启动前自动安全卸载 `ftun.ko`，`service.sh` 看到 `ALREADY_ABSENT` 自动跳过。
     - **锁 BL 临时 Root（完整支持）**：请在启动任何容器或动态 `netns` **之前**激活临时 Root（让 `service.sh` 同步完成卸载）；若此前已产生动态 `netns`，6 道安全门会安全拒卸（`REFUSED`）并自动交由容器内 Layer 2（`u2604-ftun-netns-guard`）接管。
2. **仅当计划把 Droidspaces 升级到 `v7.6.0` 时**，在宿主 root shell（例如 KernelSU 的 `su`）中运行随本包提供的兼容迁移脚本（本归档顶层也包含该脚本）：

```sh
# 先预览，不写文件
su -c 'sh /path/to/u2604-v760-compat-migrate.sh --dry-run'

# 确认无误后应用（写入 unprivileged=0、修复 uuid/static_nat_ip 占位符、
# 规范化 bind_mounts 并清理重复项；原文件会生成带时间戳的备份）
su -c 'sh /path/to/u2604-v760-compat-migrate.sh --apply'

# 如需撤销迁移
su -c 'sh /path/to/u2604-v760-compat-migrate.sh --rollback'
```

- 默认配置文件路径为 `/data/local/Droidspaces/Containers/ubuntu2604/container.config`，可用 `--config <路径>` 指定。
- `v1.2.x` 图形/USB/Android 存储栈必须保持 `unprivileged=0` 与 `enable_pulseaudio=0`；不要把容器转换为 unprivileged 容器。

---

## 第 2 步：容器侧（Container / 原地升级）

将 `u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.8.tar.xz` 传入 `ubuntu2604` 容器内（例如通过共享目录复制到 `/tmp`），在容器终端执行：

```sh
mkdir -p /tmp/u2604-upgrade
tar -xJf /path/to/u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.8.tar.xz -C /tmp/u2604-upgrade
cd /tmp/u2604-upgrade/u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.8

# 1) 自动识别 v1.1.0 / v1.2.0 / v1.2.1 / v1.2.2 / v1.2.3 / v1.2.4 / v1.2.5 / v1.2.6，完整打印计划；不写任何文件
sudo bash u2604-upgrade-to-v128.sh --dry-run

# 2) 执行升级（幂等；第二次执行会安全跳过且不会覆盖已有备份）
sudo bash u2604-upgrade-to-v128.sh --apply
```

可选参数：

- `--skip-perf-trim`：不执行 `u2604-perf-trim.sh --apply`（默认执行，动画保持开启）。
- `--skip-ux-polish`：不执行 `u2604-tablet-ux-polish.sh --apply`（默认执行，`settle-ms=300`）。
- `--root <目录>`：对离线挂载的 rootfs 目录进行预演/演练（默认 `/` 为当前容器）。

升级器会执行以下操作：

- 通过 systemd 干净停止桌面会话与 `u2604-*` 服务（含 `u2604-electron-autowrap.path`），并通过 `/proc/[0-9]*/maps` 断言没有进程仍映射 `/opt/u2604-*` 或 `libmutter-18.so`（绝不使用 `pkill -f`/`killall`，绝不覆盖正在映射的 `.so`）；异常退出时由 EXIT trap 自动拉起桌面会话，避免黑屏。
- 对 `/opt/u2604-panvk`、`/opt/u2604-panfrost-exp`、`/opt/u2604-xwayland-kbase`、`/opt/u2604-box64-exp` 执行**同分区 `rename(2)` 原子目录切换**：先把新目录暂存在同级 `<目录>.new.<pid>`，再把旧目录整体移入 `/var/backups/u2604-upgrade-pre-v128/opt/`，最后原子换入新目录；切换失败或中断可自动恢复原目录。其中 `/opt/u2604-panvk` 换入 T64 新 `lib/`，保留原 `libXxf86vm.so*` / `libxcb-glx.so*` 符号链接，并把旧 `lib/` 备份到 `/opt/u2604-panvk/backup/lib-pre-v128/`。
- 安装 `/etc/systemd/system/desktop-session.service.d/30-self-heal.conf`（`0644 root:root`）：设置 `Restart=always`、`RestartSec=3`、`StartLimitIntervalSec=60`、`StartLimitBurst=5`，已有同名 drop-in 时自动备份并支持回滚还原。
- 安装 `/usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard`（`0755`，Layer 2 条件生成器）。
- **T59 双库受保护升级**：仅当 `dpkg-query` 显示 `mutter` 为 `50.x` 且现有文件/载荷 SONAME 匹配（`libmutter-18.so.0`、`libmutter-clutter-18.so.0`）时，替换 `/usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0` 与 `/usr/lib/aarch64-linux-gnu/mutter-18/libmutter-clutter-18.so.0.0.0`；旧文件备份到 `/opt/u2604-panvk/backup/libmutter-18.so.0.0.0.pre-v128` 与 `/opt/u2604-panvk/backup/libmutter-clutter-18.so.0.0.0.pre-v128`，绝不在 `/usr/lib/aarch64-linux-gnu/` 写 `.bak` `.so` 文件；若发现历史遗留的 `.bak` 库备份，会移入 `/opt/u2604-panvk/backup/legacy/`。替换后运行 `ldconfig` 刷新库缓存。条件不满足时只告警、不替换。
- **T74 Phase 2 VA-API 1.23**：安装 `/usr/lib/aarch64-linux-gnu/dri/u2604_drv_video.so`、`/usr/local/lib/libu2604_dri_render.so` 与 `/etc/profile.d/u2604-vaapi.sh`（`0644`）。
- **Electron 包装更新**：安装更新后的 `/usr/local/bin/u2604-electron-run`、新增 `/usr/local/bin/u2604-electron-autowrap`、APT 钩子 `/etc/apt/apt.conf.d/99-u2604-electron-autowrap`、系统级 `/etc/systemd/system/u2604-electron-autowrap.path`/`.service` 与用户级 `/home/ubuntu/.config/systemd/user/u2604-electron-autowrap.path`/`.service`（并启用对应 `.path` wants 链接）。
- **废弃挂载清理**：当 `/home/ubuntu/sdcard` 已是符号链接时，移除过时的 `/etc/systemd/system/home-ubuntu-sdcard.mount` 及其 wants 引用（备份到备份根）；若 `/home/ubuntu/sdcard` 仍是普通目录则保持原样。
- 安装 `v1.2.8` 的 `/usr/local/bin/*`、`/usr/local/sbin/xring-card0.sh`、systemd 单元与 drop-in（含 `u2604-touchpad-bridge.service` `Nice=-10`）、PipeWire 48 kHz 配置、字体/Chromium/触控板/键盘/dconf/udev/polkit 配置，以及更新后的 `u2604-perf-trim.sh`（T60 1 MiB / 2G）。
- **T60 自动刷新已有 `99-perf-trim.conf`**：保留原有 `ANLAND_IDLE_KEEPALIVE_MS` 数值并改写为 `MALLOC_TRIM_THRESHOLD_=1048576`、`MESA_SHADER_CACHE_MAX_SIZE=2G`（移除 `131072` 与 `MALLOC_ARENA_MAX=2`），旧文件进入备份并支持 `--rollback` 精确还原；不存在时不创建。
- 把发布包 payload 内的 u2604 GNOME Shell 扩展（`clock-left@u2604`、`snappy-swipe@u2604` 与 `capslock-led@u2604`）安装到 `/usr/share/gnome-shell/extensions/`，执行 `glib-compile-schemas` 与 `dconf update`；若 `/home/ubuntu/.local/share/gnome-shell/extensions/` 中存在这些 UUID 的旧副本，会将其备份为 `.bak-pre-v128` 并让系统级新版本生效，**其他所有用户扩展原样保留**。
- 清理 `v1.1.0` 遗留的 `/opt/mali-stack` 与 `u2604-mali-bridge` 服务（移动到备份目录）；旧版 systemd `USER_NS` 执行目录 drop-in **仅在内核 `PIDFD_GET_USER_NAMESPACE` 探测成功时**才移除，否则原样保留以兼容旧 LKM。
- 写入 `/etc/u2604-release`（`VERSION=1.2.8`、`UPGRADED_FROM=...` 与时间戳）。
- 重新加载 systemd（同时触发 `u2604-ftun-netns-guard`）、`dconf update`、`fc-cache -f`，启用并重启 `desktop-session.service`、`u2604-electron-autowrap.path` 及相关 `u2604-*` 服务。

### 数据安全承诺

- 不删除、不截断、不重置 `/home/ubuntu` 下的文档、图片、下载、浏览器配置、`.ssh`、代码工程、无关 `.config` 文件；不修改 `/etc/passwd`、`/etc/shadow`、`/etc/group`、`/etc/hostname`、`/etc/machine-id`；不卸载或改动用户自行安装的 APT/Flatpak/Snap 包。
- 全部被替换的系统文件、旧 `/opt` 目录、旧扩展、旧 `30-self-heal.conf`、旧 `99-perf-trim.conf`（若原存在）、旧 `home-ubuntu-sdcard.mount`（若被移除）与旧 `libmutter`/clutter/旧 PanVK `lib` 都保存在 `/var/backups/u2604-upgrade-pre-v128/` 与 `/opt/u2604-panvk/backup/` 中。
- 升级为可逆操作；反复执行 `--apply` 或 `--rollback` 均安全。

---

## 第 3 步：验证与可选回滚

```sh
# 查看当前识别版本、/etc/u2604-release 戳记与备份状态（只读）
sudo bash u2604-upgrade-to-v128.sh --status
# 正常输出应包含：Detected : v1.2.8；备份 state=applied

# 可选：回滚到升级前的精确状态（保留备份，可重复执行）
sudo bash u2604-upgrade-to-v128.sh --rollback

# 回滚后可再次检查
sudo bash u2604-upgrade-to-v128.sh --status
```

回滚会再次干净停止桌面与服务、校验无活动映射 `.so`，按逆序把备份目录中的旧 `/opt` 栈、旧文件、旧用户扩展、旧 `libmutter`/clutter、旧 `30-self-heal.conf`、旧 `99-perf-trim.conf`（或移除新增文件）、旧 `home-ubuntu-sdcard.mount` 与旧 `/etc/u2604-release` 恢复原位，并移除升级时新增的文件/目录（含 `u2604-ftun-netns-guard`、VA-API 驱动、`u2604-electron-autowrap` 与 `systemd.path` 单元）；备份目录 `/var/backups/u2604-upgrade-pre-v128/` 仍然保留（状态标记为 `rolled_back`），并再次运行 `ldconfig`。

> 说明：发布归档内的 `tests/test-upgrader.sh`（A 仓副本：`container/upgrade/test-upgrader.sh`）可在 PC 上离线构造 `v1.1.0` / `v1.2.0` / `v1.2.1` / `v1.2.2` / `v1.2.3` / `v1.2.4` / `v1.2.5` / `v1.2.6` 模拟 rootfs，自动验证 `--status`、`--dry-run` 零写入、`--apply` 全量安装（含 T64 PanVK 库与 symlink 保留、T59 `libmutter`/clutter 双库、T74 VA-API 驱动与 profile.d、`u2604-electron-autowrap`/APT 钩子/systemd.path 单元、`home-ubuntu-sdcard.mount` 条件清理、`/usr/lib/aarch64-linux-gnu/` 无残留 `.bak` `.so`）、幂等二次 `--apply` 备份不被覆盖、`--rollback` 精确还原以及用户数据/凭据逐字节不变。在 A 仓直接运行时，请先把归档内的 `payload/` 解压到 `container/upgrade/payload/`，或通过 `U2604_UPGRADE_PAYLOAD=/path/to/payload` 指定（`payload/` 含二进制载荷，不纳入仓库跟踪）。
