<!-- SPDX-License-Identifier: LicenseRef-MITNC-1.0 -->
# ubuntu2604 无损原地升级指南（v1.1.0 / v1.2.0 / v1.2.1 / v1.2.2 / v1.2.3 / v1.2.4 / v1.2.5 / v1.2.6 / v1.2.7 / v1.2.8 → v1.2.9）

> **🌐 [English Version](README-UPGRADE.en.md)**

本升级包用于把已安装的 Ubuntu 26.04 XRING O1 `ubuntu2604` 容器**原地、无损**升级到 `v1.2.9`，同时兼容 `v1.1.0`、`v1.2.0`、`v1.2.1`、`v1.2.2`、`v1.2.3`、`v1.2.4`、`v1.2.5`、`v1.2.6`、`v1.2.7` 与 `v1.2.8` 十种旧版本。**无需重装 rootfs、无需 ADB、不会触碰 `/home/ubuntu` 用户数据、账户密码、主机名、machine-id 或用户自行安装的 APT/Flatpak/Snap 应用。**

`v1.2.9` 新增更新（完整保留 `v1.2.8` 及更早版本特性）：

- **宿主模块 `v1.2.9`（`versionCode=1290`）**：新增 `u2604-vencd`（T86 Part 4 VA-API 硬件视频编码桥，含 Android 17 CQ/CQP `quality` 修复）并接入 `u2604-host-gate.sh`（`venc.sock` 清理与随容器启停）；`u2604-host-gate.sh` 增加 **T17 容器内存软护栏**（`memory.high=6442450944`，6 GiB，非致命，可用 `no-memcg-high` 哨兵或 `U2604_MEMCG_HIGH=0` 关闭）；`customize.sh` / `service.sh` 同步校验 `u2604-vencd`。
- **Native Panfrost GL 4.6 默认桌面与 OpenGL 路由**：更新 `ubuntu2604-desktop-session`、`u2604-gpu-stack`、`panfrost-run`、`panvk-run`、`u2604-gpu-diag`、`/usr/bin/Xwayland`、`wine-mali`、`wine64-box`、`wine-u2604`、`steam-panvk` 与 `u2604-install-steam`；桌面默认 `GPU_STACK=panfrost`，优先统一前缀 `/opt/u2604-panvk`（旧 `/opt/u2604-panfrost-exp` 自动回退），导出 `GALLIUM_DRIVER=panfrost` + `MESA_LOADER_DRIVER_OVERRIDE=panfrost` + `GSK_RENDERER=gl`；`/usr/bin/Xwayland` 对 `panvk`/`panfrost` 均自动 glamor；Wine/Box64/Steam 的 OpenGL 走 Native Panfrost GL 4.6，DXVK/Vulkan、Chromium、Electron 保持 PanVK Vulkan 1.4；`u2604-gpu-stack panvk` / `panvk-run` 保留即时回退。实机 `glxinfo`/OBS 为 OpenGL 4.6 (Core Profile) Mesa 26.3.0-devel，0 `llvmpipe`/`swrast`。
- **T86 Part 4 VA-API 硬件编码 + OBS 包装**：更新 `/usr/lib/aarch64-linux-gnu/dri/u2604_drv_video.so`（`VAEntrypointEncSlice` + HEVC surface 尺寸，SHA-256 `100ec5eda7ee0a94a8e6538e065f4f55341a6a2261ed8889b1cce925b8234026`）；`libu2604_dri_render.so`（SHA-256 `cd23da3987700aa12472b61b238668287255b240c1be87a3aa9e70222f7a8a3f`）同时安装到 `/usr/lib/aarch64-linux-gnu/` 与 `/usr/local/lib/`；新增 `/usr/local/bin/u2604-obs` 与 `/usr/local/bin/obs` 包装（自动注入 `renderD128→card0` 垫片与 `LIBVA_DRIVER_NAME=u2604`）。实机 `ffmpeg` 编码：`h264_vaapi -qp 24/40` 回读 PSNR **49.79/36.68 dB**，`hevc_vaapi -qp 24/40` PSNR **49.36/36.99 dB**；OBS 32.1.0 录出 H.264 239 帧（313 kbps）/ HEVC 120 帧（325 kbps）。
- **安全的 `/etc/ubuntu2604-desktop.conf` 迁移**：仅当现有配置为默认 `GPU_STACK=panvk`（或缺省未写）时，才把该行改写为 `GPU_STACK=panfrost`；**完整保留用户 `DESKTOP_SESSION` 与其余所有行**；若用户显式选择了 `GPU_STACK=bridge` 或其他值则保持不动；迁移前备份原配置，`--rollback` 逐字节还原原 `GPU_STACK`。
- **T17 容器内存软护栏与模板**：`/usr/local/share/u2604/container.config.template` 更新为纯字节 `memory_limit=8589934592`（Droidspaces v7.6.0 配置解析器不接受 `8G` 后缀），宿主门控写入 `memory.high=6442450944`。
- **Mesa `0007` 防御性加固补丁**：A 仓 `container/panvk/patches-kbase-20261218/0007-panfrost-defensive-tile-range-fault-hardening.patch`（release/NDEBUG 下防止空/反向 batch 边界或损坏区域触发 `TILE_RANGE_FAULT`/`CS_FAULT 0x59`）；发布载荷沿用现有 6 补丁 Mesa 二进制。
- **基线 rootfs 与内核搭配**：完整基线 rootfs 镜像继续沿用 `v1.2.6` Release；推荐搭配姊妹仓库内核模块 `v1.3.2-antibrick`。

升级流程共 3 步：

1. **宿主侧**：在 KernelSU 中覆盖安装 `u2604-host-oneclick-1.2.9.zip`（若不使用 `u2604_mali_host` 或用于其他 XRING O1 发行版，也可单独安装通用模块 `xring-o1-ftun-fix-ksu-v1.0.zip`；可选：同时升级 Droidspaces 到 `v7.6.0` 时运行 `u2604-v760-compat-migrate.sh`）。
2. **容器侧**：把本归档 `u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.9.tar.xz` 传入 `ubuntu2604` 容器内解压，先 `--dry-run` 再 `--apply`。
3. **验证 / 回滚**：运行 `--status` 确认版本；如需还原可执行 `--rollback`。

> **竖屏提示**：Native Panfrost 需要 64 B 对齐的行距，横屏 `3200×2136`（`stride=12800`）正常；竖屏 `2136×3200` 因 Android 侧 `com.anland.consumer` 分配 `stride=8544`（非 64 B 对齐）会黑屏重连，可保持横屏，或在容器内执行 `sudo u2604-gpu-stack panvk` 切回 PanVK+Zink 后重启桌面会话。详见 [`../../docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.md`](../../docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.md)。

## 第 1 步：宿主侧（Host / KernelSU）

1. 在平板的 KernelSU 管理器中选择 **模块 → 安装**，选中并覆盖安装：
   - `u2604-host-oneclick-1.2.9.zip`（Release 包内 `version=v1.2.9`、`versionCode=1290`；仓库 `module.prop` 同步为 `version=v1.2.9`、`versionCode=1290`，`versionCode` 必须单调递增）
   - 该模块包含全部宿主守护进程（新增 `u2604-vencd` [T86 Part 4 VA-API 硬件编码 + Android 17 CQP `quality` 修复]、T17 `memcg_high_apply()` 门控与 `venc.sock` 生命周期管理、`u2604-vdecd`、`u2604-gpufreq-boostd` v3.5、`u2604-frametime`、`u2604-schedd`、`u2604-powersave-watch.sh`、`u2604-sched-tune.sh`、`u2604-loop-tune.sh`、`u2604-vpn-sync.sh`、`u2604-kbd-grabd`、`u2604-touchpad-grabd`、`u2604-brightnessd`），以及 `post-fs-data.sh`、`service.sh`（顶部同步运行 `u2604-ftun-guard.sh --unload`）、`customize.sh`、`sepolicy.rule`、`system.prop`、`persist/refresh-display.sh`、`persist/u2604-v760-host-preflight.sh`、`persist/u2604-v760-compat-migrate.sh` 与相关 supervisor 脚本；覆盖安装不会清除现有容器镜像或数据。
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
- T17 内存护栏：建议在 `container.config` 中写入 `memory_limit=8589934592`（8 GiB 硬上限，纯字节，`8G` 会被 v7.6.0 解析器忽略）；容器启动后 `u2604-host-gate.sh` 会自动写入 `memory.high=6442450944`（6 GiB 软上限），可用 `/data/adb/u2604-mali-host/no-memcg-high` 或 `U2604_MEMCG_HIGH=0` 关闭。

---

## 第 2 步：容器侧（Container / 原地升级）

将 `u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.9.tar.xz` 传入 `ubuntu2604` 容器内（例如通过共享目录复制到 `/tmp`），在容器终端执行：

```sh
mkdir -p /tmp/u2604-upgrade
tar -xJf /path/to/u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.9.tar.xz -C /tmp/u2604-upgrade
cd /tmp/u2604-upgrade/u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.9

# 1) 自动识别 v1.1.0 / v1.2.0 / v1.2.1 / v1.2.2 / v1.2.3 / v1.2.4 / v1.2.5 / v1.2.6 / v1.2.7 / v1.2.8，完整打印计划；不写任何文件
sudo bash u2604-upgrade-to-v129.sh --dry-run

# 2) 执行升级（幂等；第二次执行会安全跳过且不会覆盖已有备份）
sudo bash u2604-upgrade-to-v129.sh --apply
```

可选参数：

- `--skip-perf-trim`：不执行 `u2604-perf-trim.sh --apply`（默认执行，动画保持开启）。
- `--skip-ux-polish`：不执行 `u2604-tablet-ux-polish.sh --apply`（默认执行，`settle-ms=300`）。
- `--root <目录>`：对离线挂载的 rootfs 目录进行预演/演练（默认 `/` 为当前容器）。

升级器会执行以下操作：

- 通过 systemd 干净停止桌面会话与 `u2604-*` 服务（含 `u2604-electron-autowrap.path`），并通过 `/proc/[0-9]*/maps` 断言没有进程仍映射 `/opt/u2604-*` 或 `libmutter-18.so`（绝不使用 `pkill -f`/`killall`，绝不覆盖正在映射的 `.so`）；异常退出时由 EXIT trap 自动拉起桌面会话，避免黑屏。
- 对 `/opt/u2604-panvk`、`/opt/u2604-panfrost-exp`、`/opt/u2604-xwayland-kbase`、`/opt/u2604-box64-exp` 执行**同分区 `rename(2)` 原子目录切换**：先把新目录暂存在同级 `<目录>.new.<pid>`，再把旧目录整体移入 `/var/backups/u2604-upgrade-pre-v129/opt/`，最后原子换入新目录；切换失败或中断可自动恢复原目录。其中 `/opt/u2604-panvk` 保留原 `libXxf86vm.so*` / `libxcb-glx.so*` 符号链接，并把旧 `lib/` 备份到 `/opt/u2604-panvk/backup/lib-pre-v129/`；`/opt/u2604-panvk/panvk-run` 与 `/opt/u2604-panfrost-exp/panfrost-run` 随栈更新为 Native Panfrost GL 4.6 / PanVK Vulkan 1.4 版本。
- **安全迁移 `/etc/ubuntu2604-desktop.conf`**：仅将现有 `GPU_STACK=panvk`（或缺省）改写为 `GPU_STACK=panfrost`，保留 `DESKTOP_SESSION` 及所有其他行；显式 `GPU_STACK=bridge`/自定义值不覆盖；原文件进入备份，`--rollback` 逐字节还原原配置（含原 `GPU_STACK`）。
- 安装 `/etc/systemd/system/desktop-session.service.d/30-self-heal.conf`（`0644 root:root`）：已有同名 drop-in 时自动备份并支持回滚还原。
- 安装 `/usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard`（`0755`，Layer 2 条件生成器）。
- **T59 双库受保护升级**：仅当 `dpkg-query` 显示 `mutter` 为 `50.x` 且现有文件/载荷 SONAME 匹配（`libmutter-18.so.0`、`libmutter-clutter-18.so.0`）时，替换 `/usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0` 与 `/usr/lib/aarch64-linux-gnu/mutter-18/libmutter-clutter-18.so.0.0.0`；旧文件备份到 `/opt/u2604-panvk/backup/libmutter-18.so.0.0.0.pre-v129` 与 `/opt/u2604-panvk/backup/libmutter-clutter-18.so.0.0.0.pre-v129`，绝不在 `/usr/lib/aarch64-linux-gnu/` 写 `.bak` `.so` 文件；若发现历史遗留的 `.bak` 库备份，会移入 `/opt/u2604-panvk/backup/legacy/`。替换后运行 `ldconfig` 刷新库缓存。条件不满足时只告警、不替换。
- **T74/T86 VA-API 驱动与编码更新**：安装更新后的 `/usr/lib/aarch64-linux-gnu/dri/u2604_drv_video.so`（原子临时文件 + rename，兼容运行中映射对象）、`/usr/lib/aarch64-linux-gnu/libu2604_dri_render.so` 与 `/usr/local/lib/libu2604_dri_render.so` 以及 `/etc/profile.d/u2604-vaapi.sh`（`0644`）。
- **OBS VA-API 包装与 GPU 脚本更新**：安装 `/usr/local/bin/u2604-obs`、`/usr/local/bin/obs`、更新后的 `/usr/local/bin/ubuntu2604-desktop-session`、`u2604-gpu-stack`、`panfrost-run`、`panvk-run`、`u2604-gpu-diag`、`/usr/bin/Xwayland`、`wine-mali`、`wine64-box`、`wine-u2604`、`steam-panvk`、`u2604-install-steam` 与 `/usr/local/share/u2604/container.config.template`。
- **Electron 包装更新**：安装更新后的 `/usr/local/bin/u2604-electron-run`、`/usr/local/bin/u2604-electron-autowrap`、APT 钩子 `/etc/apt/apt.conf.d/99-u2604-electron-autowrap`、系统级/用户级 `systemd.path` 单元。
- **废弃挂载清理**：当 `/home/ubuntu/sdcard` 已是符号链接时，移除过时的 `/etc/systemd/system/home-ubuntu-sdcard.mount` 及其 wants 引用（备份到备份根）；若 `/home/ubuntu/sdcard` 仍是普通目录则保持原样。
- 安装 `v1.2.9` 的 `/usr/local/bin/*`、`/usr/local/sbin/xring-card0.sh`、systemd 单元与 drop-in（含 `u2604-touchpad-bridge.service` `Nice=-10`）、PipeWire 48 kHz 配置、字体/Chromium/触控板/键盘/dconf/udev/polkit 配置，以及更新后的 `u2604-perf-trim.sh`（T60 1 MiB / 2G）。
- **T60 自动刷新已有 `99-perf-trim.conf`**：保留原有 `ANLAND_IDLE_KEEPALIVE_MS` 数值并改写为 `MALLOC_TRIM_THRESHOLD_=1048576`、`MESA_SHADER_CACHE_MAX_SIZE=2G`（移除 `131072` 与 `MALLOC_ARENA_MAX=2`），旧文件进入备份并支持 `--rollback` 精确还原；不存在时不创建。
- 把发布包 payload 内的 u2604 GNOME Shell 扩展安装到 `/usr/share/gnome-shell/extensions/`，执行 `glib-compile-schemas` 与 `dconf update`；若 `/home/ubuntu/.local/share/gnome-shell/extensions/` 中存在这些 UUID 的旧副本，会将其备份为 `.bak-pre-v129` 并让系统级新版本生效，**其他所有用户扩展原样保留**。
- 清理 `v1.1.0` 遗留的 `/opt/mali-stack` 与 `u2604-mali-bridge` 服务（移动到备份目录）；旧版 systemd `USER_NS` 执行目录 drop-in **仅在内核 `PIDFD_GET_USER_NAMESPACE` 探测成功时**才移除，否则原样保留以兼容旧 LKM。
- 写入 `/etc/u2604-release`（`VERSION=1.2.9`、`UPGRADED_FROM=...` 与时间戳）。
- 重新加载 systemd（同时触发 `u2604-ftun-netns-guard`）、`dconf update`、`fc-cache -f`，启用并重启 `desktop-session.service`、`u2604-electron-autowrap.path` 及相关 `u2604-*` 服务。

### 数据安全承诺

- 不删除、不截断、不重置 `/home/ubuntu` 下的文档、图片、下载、浏览器配置、`.ssh`、代码工程、无关 `.config` 文件；不修改 `/etc/passwd`、`/etc/shadow`、`/etc/group`、`/etc/hostname`、`/etc/machine-id`；不卸载或改动用户自行安装的 APT/Flatpak/Snap 包。
- 全部被替换的系统文件、旧 `/opt` 目录、旧扩展、旧桌面配置、旧 `30-self-heal.conf`、旧 `99-perf-trim.conf`（若原存在）、旧 `home-ubuntu-sdcard.mount`（若被移除）与旧 `libmutter`/clutter/旧 PanVK `lib` 都保存在 `/var/backups/u2604-upgrade-pre-v129/` 与 `/opt/u2604-panvk/backup/` 中。
- 升级为可逆操作；反复执行 `--apply` 或 `--rollback` 均安全。

---

## 第 3 步：验证与可选回滚

```sh
# 查看当前识别版本、/etc/u2604-release 戳记与备份状态（只读）
sudo bash u2604-upgrade-to-v129.sh --status
# 正常输出应包含：Detected : v1.2.9；备份 state=applied

# 可选：回滚到升级前的精确状态（保留备份，可重复执行）
sudo bash u2604-upgrade-to-v129.sh --rollback

# 回滚后可再次检查
sudo bash u2604-upgrade-to-v129.sh --status
```

回滚会再次干净停止桌面与服务、校验无活动映射 `.so`，按逆序把备份目录中的旧 `/opt` 栈、旧文件、旧用户扩展、旧桌面配置（含原 `GPU_STACK` 与 `DESKTOP_SESSION`）、旧 `libmutter`/clutter、旧 `30-self-heal.conf`、旧 `99-perf-trim.conf`（或移除新增文件）、旧 `home-ubuntu-sdcard.mount` 与旧 `/etc/u2604-release` 恢复原位，并移除升级时新增的文件/目录（含 `/usr/bin/Xwayland`（若无旧文件）、`u2604-obs`/`obs`、双路径 `libu2604_dri_render.so`、`u2604-ftun-netns-guard`、VA-API 驱动、`u2604-electron-autowrap` 与 `systemd.path` 单元）；备份目录 `/var/backups/u2604-upgrade-pre-v129/` 仍然保留（状态标记为 `rolled_back`），并再次运行 `ldconfig`。

> 说明：发布归档内的 `tests/test-upgrader.sh`（A 仓副本：`container/upgrade/test-upgrader.sh`）可在 PC 上离线构造 `v1.1.0` / `v1.2.0` / `v1.2.1` / `v1.2.2` / `v1.2.3` / `v1.2.4` / `v1.2.5` / `v1.2.6` / `v1.2.7` / `v1.2.8` 模拟 rootfs，自动验证 `--status`、`--dry-run` 零写入、`--apply` 全量安装（含 Native Panfrost GL 4.6 脚本、`/usr/bin/Xwayland`、`u2604-obs`/`obs`、双路径 `libu2604_dri_render.so`、新版 `u2604_drv_video.so`、`/etc/ubuntu2604-desktop.conf` 安全迁移与 `DESKTOP_SESSION` 保留、T64 PanVK 库与 symlink 保留、T59 `libmutter`/clutter 双库、T74 VA-API 驱动与 profile.d、`u2604-electron-autowrap`/APT 钩子/systemd.path 单元、`home-ubuntu-sdcard.mount` 条件清理、`/usr/lib/aarch64-linux-gnu/` 无残留 `.bak` `.so`）、幂等二次 `--apply` 备份不被覆盖、`--rollback` 精确还原（含原 `GPU_STACK` 逐字节恢复）以及用户数据/凭据逐字节不变。在 A 仓直接运行时，请先把归档内的 `payload/` 解压到 `container/upgrade/payload/`，或通过 `U2604_UPGRADE_PAYLOAD=/path/to/payload` 指定（`payload/` 含二进制载荷，不纳入仓库跟踪）。
