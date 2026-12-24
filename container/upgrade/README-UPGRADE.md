# ubuntu2604 无损原地升级指南（v1.1.0 / v1.2.0 / v1.2.1 / v1.2.2 / v1.2.3 → v1.2.4）

> **🌐 [English Version](README-UPGRADE.en.md)**

本升级包用于把已安装的 Ubuntu 26.04 XRING O1 `ubuntu2604` 容器**原地、无损**升级到 `v1.2.4`，同时兼容 `v1.1.0`、`v1.2.0`、`v1.2.1`、`v1.2.2` 与 `v1.2.3` 五种旧版本。**无需重装 rootfs、无需 ADB、不会触碰 `/home/ubuntu` 用户数据、账户密码、主机名、machine-id 或用户自行安装的 APT/Flatpak/Snap 应用。**

`v1.2.4` 核心更新：**显示卡死根因加固 + 桌面会话自愈 + 跨 netns 显示重连修复**（宿主 `u2604-host-oneclick-1.2.4.zip` 与容器 payload 同步，完整保留 `v1.2.3` 全部安全加固、输入桥接修复与双层 `ftun.ko` 防护）：

- **`mutter-anland` 第 6 补丁（`u2604-anland-freeze-hardening.patch`）**：①启动后重连改用 `defer_connector` + `display_producer_set_connect_timeout_ms()`（消除主线程 `poll(-1)` 冻死合成器）；②`on_input_display_refresh()` 失败后补 `schedule_reconnect()`；③按需呈帧 keepalive 在帧完成/丢弃/早退时重新装填；④`frame_pending` 看门狗 `ANLAND_FRAME_WATCHDOG_MS`（默认 4000ms，`0` 关闭，1000–60000）+ 持续拒绝提交保护；⑤`anland_scene_legacy_present()` 拒绝交接时丢弃挂起 commit 并关闭 fence。
- **桌面会话自愈 drop-in**：安装 `/etc/systemd/system/desktop-session.service.d/30-self-heal.conf`（`0644 root:root`），设置 `Restart=always`、`RestartSec=3`、`StartLimitIntervalSec=60`、`StartLimitBurst=5`，防止合成器退出码为 0 时桌面永久停摆；支持备份与回滚。
- **宿主 `refresh-display.sh` 加固**：跨 netns `attached()` 检测、原子 symlink 替换、消费端异常时自动 `am force-stop`（及显式 `--force-stop`），确保重连绑定到新 socket。
- **完整继承 `v1.2.3`**：宿主门控/守护进程加固、键盘/触控板桥接（`SO_PEERCRED`、断线重连）、`u2604-ftun-netns-guard` 双层防护、EXIT 兜底恢复桌面、`/opt` 原子切换失败回滚与中断恢复、严格数值校验等。

升级流程共 3 步：

1. **宿主侧**：在 KernelSU 中覆盖安装 `u2604-host-oneclick-1.2.4.zip`（若不使用 `u2604_mali_host` 或用于其他 XRING O1 发行版，也可单独安装通用模块 `xring-o1-ftun-fix-ksu-v1.0.zip`；可选：同时升级 Droidspaces 到 `v7.6.0` 时运行 `u2604-v760-compat-migrate.sh`）。
2. **容器侧**：把本归档 `u2604-upgrade-v1.1.0-v1.2.3-to-v1.2.4.tar.xz` 传入 `ubuntu2604` 容器内解压，先 `--dry-run` 再 `--apply`。
3. **验证 / 回滚**：运行 `--status` 确认版本；如需还原可执行 `--rollback`。

---

## 第 1 步：宿主侧（Host / KernelSU）

1. 在平板的 KernelSU 管理器中选择 **模块 → 安装**，选中并覆盖安装：
   - `u2604-host-oneclick-1.2.4.zip`（Release 包内 `version=v1.2.4`、`versionCode=1240`；仓库 `module.prop` 同步为 `version=v1.2.4`、`versionCode=1240`，`versionCode` 必须单调递增）
   - 该模块已包含全部宿主守护进程、加固后的 `persist/refresh-display.sh`、`post-fs-data.sh`、`service.sh`（顶部同步运行 `u2604-ftun-guard.sh --unload`）、`persist/u2604-ftun-guard.sh`（已修复 BusyBox `ASH_STANDALONE=1` 单参数 `readlink` 兼容）、`sepolicy.rule`、`system.prop`、`persist/u2604-v760-host-preflight.sh`、`persist/u2604-v760-compat-migrate.sh` 以及相关 supervisor 脚本，覆盖安装不会清除现有容器镜像或数据。
   - **适用模式（真机已验）**：
     - **永久 KSU**：重启后 `post-fs-data.sh` 在 Android 启动前自动安全卸载 `ftun.ko`，`service.sh` 看到 `ALREADY_ABSENT` 自动跳过。
     - **锁 BL 临时 Root（完整支持）**：真机在 HyperOS 桌面就绪后（`uptime 148.64s`）仍满足 `unique_netns=1`、`net_namespace` slab `0/0`、`ftun_stat=all0`。请在启动任何容器或动态 `netns` **之前**激活临时 Root（让 `service.sh` 同步完成卸载）；若此前已产生动态 `netns`，6 道安全门会安全拒卸（`REFUSED`）并自动交由容器内 Layer 2（`u2604-ftun-netns-guard`）接管。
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

将 `u2604-upgrade-v1.1.0-v1.2.3-to-v1.2.4.tar.xz` 传入 `ubuntu2604` 容器内（例如通过共享目录复制到 `/tmp`），在容器终端执行：

```sh
mkdir -p /tmp/u2604-upgrade
tar -xJf /path/to/u2604-upgrade-v1.1.0-v1.2.3-to-v1.2.4.tar.xz -C /tmp/u2604-upgrade
cd /tmp/u2604-upgrade/u2604-upgrade-v1.1.0-v1.2.3-to-v1.2.4

# 1) 自动识别 v1.1.0 / v1.2.0 / v1.2.1 / v1.2.2 / v1.2.3，完整打印计划；不写任何文件
sudo bash u2604-upgrade-to-v124.sh --dry-run

# 2) 执行升级（幂等；第二次执行会安全跳过且不会覆盖已有备份）
sudo bash u2604-upgrade-to-v124.sh --apply
```

可选参数：

- `--skip-perf-trim`：不执行 `u2604-perf-trim.sh --apply`（默认执行，动画保持开启）。
- `--skip-ux-polish`：不执行 `u2604-tablet-ux-polish.sh --apply`（默认执行，`settle-ms=300`）。
- `--root <目录>`：对离线挂载的 rootfs 目录进行预演/演练（默认 `/` 为当前容器）。

升级器会执行以下操作：

- 通过 systemd 干净停止桌面会话与 `u2604-*` 服务，并通过 `/proc/[0-9]*/maps` 断言没有进程仍映射 `/opt/u2604-*` 或 `libmutter-18.so`（绝不使用 `pkill -f`/`killall`，绝不覆盖正在映射的 `.so`）；异常退出时由 EXIT trap 自动拉起桌面会话，避免黑屏。
- 对 `/opt/u2604-panvk`、`/opt/u2604-panfrost-exp`、`/opt/u2604-xwayland-kbase`、`/opt/u2604-box64-exp` 执行**同分区 `rename(2)` 原子目录切换**：先把新目录暂存在同级 `<目录>.new.<pid>`，再把旧目录整体移入 `/var/backups/u2604-upgrade-pre-v124/opt/`，最后原子换入新目录；切换失败或中断可自动恢复原目录。
- 安装 `/etc/systemd/system/desktop-session.service.d/30-self-heal.conf`（`0644 root:root`）：设置 `Restart=always`、`RestartSec=3`、`StartLimitIntervalSec=60`、`StartLimitBurst=5`，已有同名 drop-in 时自动备份并支持回滚还原。
- 安装 `/usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard`（`0755`，Layer 2 条件生成器：当宿主已安全卸载 `ftun.ko` 且 `/proc/net/ftun_stat` 不存在时零写入、保留原生沙箱；若仍存在则临时生成 9 个 `PrivateNetwork=no` 易失 drop-in）。
- 安装 `v1.2.4` 的 `/usr/local/bin/*`、`/usr/local/sbin/xring-card0.sh`、systemd 单元与 drop-in、PipeWire 48 kHz 配置、字体/Chromium/触控板/键盘/dconf/udev/polkit 配置，完整保留 `v1.2.3` 的键盘/触控板桥接（`SO_PEERCRED` 校验、断线重连）、UX 脚本、桌面会话回退顺序、`wine-mali`/`panvk-run` PanVK ICD、`u2604-perf-trim.sh` 严格数值校验、`u2604-powersave-agent.sh` active hooks 清理恢复与 `u2604-volume-sync.service` journal 日志配置。
- 把发布包 payload 内的 u2604 GNOME Shell 扩展（升级脚本动态遍历 payload；核心为 `clock-left@u2604`、`snappy-swipe@u2604` 与 `capslock-led@u2604`，后者 `SocketClient` 超时修复为 2 秒）安装到 `/usr/share/gnome-shell/extensions/`，执行 `glib-compile-schemas` 与 `dconf update`；若 `/home/ubuntu/.local/share/gnome-shell/extensions/` 中存在这些 UUID 的旧副本，会将其备份为 `.bak-pre-v124` 并让系统级新版本生效，**其他所有用户扩展原样保留**。
- **`libmutter-18.so.0.0.0` 受保护升级（覆盖 `v1.1.0`–`v1.2.3` 全部旧版本）**：仅当 `dpkg-query` 显示 `mutter` 为 `50.x` 且现有文件 SONAME 为 `libmutter-18.so.0` 时，才替换为包含 6 个补丁的显示卡死加固版（SHA-256 `d7e7008e...`），并把旧文件保留为 `<路径>.bak-pre-v124` 与备份副本。条件不满足时只告警、不替换。
- 清理 `v1.1.0` 遗留的 `/opt/mali-stack` 与 `u2604-mali-bridge` 服务（移动到备份目录）；旧版 systemd `USER_NS` 执行目录 drop-in **仅在内核 `PIDFD_GET_USER_NAMESPACE` 探测成功时**才移除，否则原样保留以兼容旧 LKM。
- 写入 `/etc/u2604-release`（`VERSION=1.2.4`、`UPGRADED_FROM=...` 与时间戳）。
- 重新加载 systemd（同时触发 `u2604-ftun-netns-guard`）、`dconf update`、`fc-cache -f`，启用并重启 `desktop-session.service` 及相关 `u2604-*` 服务。

### 数据安全承诺

- 不删除、不截断、不重置 `/home/ubuntu` 下的文档、图片、下载、浏览器配置、`.ssh`、代码工程、无关 `.config` 文件；不修改 `/etc/passwd`、`/etc/shadow`、`/etc/group`、`/etc/hostname`、`/etc/machine-id`；不卸载或改动用户自行安装的 APT/Flatpak/Snap 包。
- 全部被替换的系统文件、旧 `/opt` 目录、旧扩展、旧 `30-self-heal.conf`（若原存在）与旧 `libmutter` 都保存在 `/var/backups/u2604-upgrade-pre-v124/` 中。
- 升级为可逆操作；反复执行 `--apply` 或 `--rollback` 均安全。

---

## 第 3 步：验证与可选回滚

```sh
# 查看当前识别版本、/etc/u2604-release 戳记与备份状态（只读）
sudo bash u2604-upgrade-to-v124.sh --status
# 正常输出应包含：Detected : v1.2.4；备份 state=applied

# 可选：回滚到升级前的精确状态（保留备份，可重复执行）
sudo bash u2604-upgrade-to-v124.sh --rollback

# 回滚后可再次检查
sudo bash u2604-upgrade-to-v124.sh --status
```

回滚会再次干净停止桌面与服务、校验无活动映射 `.so`，按逆序把备份目录中的旧 `/opt` 栈、旧文件、旧用户扩展、旧 `libmutter`、旧 `30-self-heal.conf`（或移除新增文件）与旧 `/etc/u2604-release` 恢复原位，并移除升级时新增的文件/目录（含 `u2604-ftun-netns-guard`）；备份目录 `/var/backups/u2604-upgrade-pre-v124/` 仍然保留（状态标记为 `rolled_back`）。

> 说明：发布归档内的 `tests/test-upgrader.sh`（A 仓副本：`container/upgrade/test-upgrader.sh`）可在 PC 上离线构造 `v1.1.0` / `v1.2.0` / `v1.2.1` / `v1.2.2` / `v1.2.3` 模拟 rootfs，自动验证 `--status`、`--dry-run` 零写入、`--apply` 全量安装（含 `libmutter-18.so.0.0.0`、`30-self-heal.conf` `0644` 与 `u2604-ftun-netns-guard` `0755`）、幂等二次 `--apply` 备份不被覆盖、`--rollback` 精确还原以及用户数据/凭据逐字节不变。在 A 仓直接运行时，请先把归档内的 `payload/` 解压到 `container/upgrade/payload/`，或通过 `U2604_UPGRADE_PAYLOAD=/path/to/payload` 指定（`payload/` 含二进制载荷，不纳入仓库跟踪）。
