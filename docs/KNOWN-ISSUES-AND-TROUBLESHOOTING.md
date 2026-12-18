<a id="top"></a>

# Known Issues & Troubleshooting / 已知问题与排障（v1.2.x）

> **Applies to / 适用范围**: `Droidspaces-Xring-O1` v1.2.0 + the v1.2.1 host
> module / incremental hotfix pack on Xiaomi Pad 7 Ultra (`jinghu`, XRING O1,
> Mali-G925-Immortalis MC16).
>
> 适用于 `Droidspaces-Xring-O1` v1.2.0 以及 v1.2.1 宿主模块 / 增量热修复包，
> 设备为小米平板 7 Ultra（`jinghu`，玄戒 O1，Mali-G925-Immortalis MC16）。

This page collects the issues that generate the most community reports and the
exact checks that distinguish them. It is a draft for the public docs tree and
follows the same bilingual style as `docs/README.md`.

本页汇总社区反馈最多的已知问题与判别方法，按公开文档树的中英双语风格编写。

---

## 1. Electron / Codex Desktop 花屏与滚动残影（已知问题）

### 症状 / Symptom

Codex Desktop 等 Electron 应用在聊天滚动区域出现规则的微块点阵（约 16 或
32 device px 方格）以及上一滚动位置的残影/叠影；同一台设备上的系统
Chromium 页面正常，GNOME 桌面、光标、窗口边框也正常。

Electron apps such as Codex Desktop can show a regular micro-block grid
(16 or 32 device px squares) and ghosting from the previous scroll position in
a scrolling chat layer. System Chromium on the same device is clean, and so are
the GNOME desktop, cursor, and window decorations.

### 为什么会这样 / Why it happens

v1.2.0 的系统 Chromium 会读取 `/etc/chromium.d/u2604-wayland`，走已验证的
**纯 ANGLE → Vulkan → PanVK** 路径：

```text
--ozone-platform=wayland --use-gl=angle --use-angle=vulkan
--ignore-gpu-blocklist --use-webgpu-adapter=opengles
```

Electron 应用**不会读取** `/etc/chromium.d/*`，只继承桌面会话环境
（`ELECTRON_OZONE_PLATFORM_HINT=wayland`），因此默认走
**ANGLE → GL → Zink → PanVK**。这条路径在 v1.2.0 上未经重度滚动/局部重绘
压测，局部 swap 与 AFBC 布局/时序不一致时就会产生方格噪声与旧内容残影。

System Chromium reads `/etc/chromium.d/u2604-wayland` and uses the verified
pure ANGLE → Vulkan → PanVK path. Electron ignores `/etc/chromium.d/*` and only
inherits the session environment, so it defaults to ANGLE → GL → Zink → PanVK,
which was not stress-tested for heavy partial-swap scrolling in v1.2.0.

> 相关现象：实验性 `GPU_STACK=panfrost` 要求横屏 `3200×2136` 满足 64 B stride
> 对齐；竖屏下可能静默花屏，排查前请先确认显卡栈为默认 `panvk`。
>
> Related: the experimental `GPU_STACK=panfrost` requires landscape
> `3200×2136` for 64 B stride alignment; portrait modes can corrupt silently.
> Confirm the default `panvk` stack before investigating.

### 临时规避 / Workarounds

1. **复刻系统 Chromium 路径（推荐先试）**：给 Electron 应用传入
   `--use-angle=vulkan --use-webgpu-adapter=opengles --ignore-gpu-blocklist`
   （可按应用需要保留 `--ozone-platform=wayland`）。
   Match the verified Chromium path with
   `--use-angle=vulkan --use-webgpu-adapter=opengles --ignore-gpu-blocklist`.
2. **保守逃生开关**：若仍花屏，加
   `--disable-gpu-rasterization --disable-partial-raster`（保留 GPU 合成；
   仍异常时再试 `--disable-gpu-compositing`，最后用 `--disable-gpu` 作
   软件对照）。
   Add `--disable-gpu-rasterization --disable-partial-raster` to keep
   compositing while turning off GPU raster / partial raster; use
   `--disable-gpu-compositing` or `--disable-gpu` only as diagnostic controls.
3. **确认实际后端**：

```bash
u2604-gpu-stack status
ps -eo pid,comm,args | grep -i electron | grep -v grep
tr '\0' '\n' < /proc/<electron-gpu-pid>/environ \
  | grep -E 'ELECTRON_OZONE|GALLIUM|MESA_LOADER|VK_DRIVER|PANVK_KBASE_WAIT_WFE'
```

4. **Xwayland 判别**：若应用实际回退到 Xwayland（`DISPLAY` 非空或
   `xlsclients` 有输出），再检查 `GPU_STACK=panvk` 下的
   `xwayland-kbase` 路径；强制 Wayland 可用
   `ELECTRON_OZONE_PLATFORM_HINT=wayland`。
   If the app fell back to Xwayland (`DISPLAY` set or `xlsclients` non-empty),
   also inspect the `xwayland-kbase` path.

### v1.2.1 已随包提供 / Shipped with v1.2.1

`u2604-hotfix-v1.2.0-to-v1.2.1.tar.gz` 会安装两个容器内工具：

- `u2604-electron-run`（`/usr/local/bin/u2604-electron-run`）：给任意 Electron
  可执行文件注入与系统 Chromium 一致的纯 ANGLE → Vulkan → PanVK 参数；
  `U2604_ELECTRON_SAFE=1` 追加 `--disable-partial-raster --disable-gpu-rasterization`；
  支持 `--print-command` 预览，以及 `--wrap-desktop` / `--rollback-desktop`
  对选定 `.desktop` 的 `Exec=` 行做带备份的幂等包装（拒绝符号链接与 `env -S`）。
- `u2604-gpu-diag`（`/usr/local/bin/u2604-gpu-diag`）：生成只读、已脱敏的
  GPU/Electron/Wayland/Xwayland 诊断包（`u2604-gpu-stack status`、白名单环境变量、
  Vulkan ICD / EGL / GL / Vulkan / Wayland 信息、Xwayland 进程与客户端、GPU 过滤
  `dmesg`、Anland 同步开关）。归档默认 `0600`，自动抹除 home 路径、主机名、
  邮箱、MAC/IP 与序列号样式值。

```bash
# 预览注入参数（不启动应用）
u2604-electron-run --print-command /path/to/app --user-arg

# 直接以纯 ANGLE-Vulkan 路径启动
u2604-electron-run /path/to/app

# 仍有花屏时启用保守开关
U2604_ELECTRON_SAFE=1 u2604-electron-run /path/to/app

# 包装/回滚桌面入口（先确认路径；自动生成 .u2604-bak）
sudo u2604-electron-run --wrap-desktop /usr/share/applications/<app>.desktop
sudo u2604-electron-run --rollback-desktop /usr/share/applications/<app>.desktop

# 采集脱敏诊断包（配合原生截图提交 issue）
u2604-gpu-diag -o /tmp/u2604-gpu-diag.tar.gz
```

The v1.2.1 hotfix pack installs `u2604-electron-run` (pure ANGLE → Vulkan → PanVK
wrapper with `U2604_ELECTRON_SAFE=1`, `--print-command`, and safe
`--wrap-desktop` / `--rollback-desktop` helpers) and `u2604-gpu-diag` (read-only,
redacted GPU/Electron/Wayland/Xwayland diagnostic bundle collector, archive mode
`0600`).

### 社区报障模板 / Bug report template

提交 issue 时请复制以下模板，**必须附原生截图**（GNOME Print-Screen 或
`gnome-screenshot`），不要只发手机拍屏，拍屏无法量出 16/32 px 周期。

Copy this template when opening an issue. A **native screenshot** (GNOME
Print-Screen or `gnome-screenshot`) is mandatory; a phone-camera recording
cannot measure the 16/32 px grid period.

```text
### Environment / 环境
- Device / ROM / HyperOS:
- Kernel: uname -r
- Droidspaces App version:
- Host module: u2604_mali_host version/code
- Hotfix pack: yes/no, apply mode
- Anland APK: anland-consumer-compat-5.19
- Display: landscape 3200x2136 / portrait / scaling-factor
- GPU stack: output of `u2604-gpu-stack status`

### App / 应用
- App name + version + Electron version (if shown):
- GPU process argv / environ (filtered lines):
- chrome://gpu lines:
  - GL_RENDERER:
  - Compositing:
  - Rasterization:
  - Partial Swap:
  - Ozone platform:
- Wayland vs Xwayland: `xlsclients` output / DISPLAY / WAYLAND_DISPLAY

### Reproduction / 复现
- Steps:
- Expected vs actual:
- Native screenshot attached (PNG): yes/no
- Screenshot measured grid period (device px): 16 / 32 / unknown

### Flag matrix / 参数对照
- default (no flags):
- --use-angle=vulkan --use-webgpu-adapter=opengles --ignore-gpu-blocklist:
- --disable-gpu-rasterization:
- --disable-partial-raster:
- --disable-gpu-compositing:
- --disable-gpu:

### Extra env / 额外环境变量
- ANLAND_SKIP_IMPLICIT_SYNC_WAIT:
- PANVK_KBASE_WAIT_WFE:
- Other overrides:
```

---

## 2. Droidspaces v7.6.0 兼容性 / v7.6.0 compatibility

### 2.1 必须保持 `unprivileged=0` / Keep `unprivileged=0`

v7.6.0 新增 `unprivileged=1` 用户命名空间容器模式。**v1.2.0 rootfs 必须保持
特权模式**（`unprivileged=0`）：

- 容器内 `xring-card0.service` 需要用 `mknod` 创建 `/dev/dri/card0`（226:0）；
  非特权模式无法创建该节点，PanVK/Panfrost/GBM 全部无法初始化。
- 宿主侧键鼠/触控板桥依赖 `/dev/input` 下的 `EVIOCGRAB`；非特权模式还会
  丢弃 `enable_hw_access` / `enable_android_storage` 等回退能力。
- v7.6.0 的 **Container Type → Convert to unprivileged** 会执行 `idshift`
  迁移镜像；请勿对 `ubuntu2604` 执行该转换。

The v1.2.0 rootfs must stay privileged (`unprivileged=0`): `mknod` for
`/dev/dri/card0`, `EVIOCGRAB` input bridges, and Android storage fallbacks do
not work in the v7.6.0 unprivileged user-namespace mode. Do not run the app's
Conversion-to-unprivileged page on `ubuntu2604`.

处理方式 / Fix:

```sh
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-compat-migrate.sh --dry-run'
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-compat-migrate.sh --apply'
```

迁移脚本会显式保留/写入 `unprivileged=0`；若配置里出现 `unprivileged=1`，
脚本会拒绝迁移并提示原因。`xring-card0.sh` 在 v1.2.1 热修复中改为软失败
（`mknod` 被拒绝时退出 0 并打印原因），并在内核 `devtmpfs=0`（Droidspaces
`check` 报告 `devtmpfs = 0`，容器 `/dev` 回退 tmpfs）时自动补建
`/dev/mali0`（字符设备 `10:295`）与 `/dev/dri/card0`（`226:0`）；桌面会话入口
会在 GPU 栈降级前重试该脚本一次。避免把启动单元标记为 failed。

The migration script re-asserts `unprivileged=0` and refuses a config with
`unprivileged=1`. The v1.2.1 `xring-card0.sh` fails soft (exit 0 with a clear
reason) instead of marking the boot unit failed, and recreates `/dev/mali0`
(char `10:295`) alongside `/dev/dri/card0` (char `226:0`) as the `devtmpfs=0`
fallback; the desktop session retries the helper before degrading the GPU stack.

### 2.2 上游 Issue #438：`rootfs_jail.sh` 导入失败的 CLI 绕行 / CLI workaround

**症状**：v7.6.0 App 的“Import rootfs”在解包阶段失败，日志出现：

```text
mount: can't find /data/local/Droidspaces/Containers/<name>/rootfs in /proc/mounts
```

**原因**：v7.6.0 为修复 GHSA-824j-738g-pfpx，在 `rootfs_jail.sh` 里使用
`unshare -m -p -f` + `mount --bind` + `mount -o remount,bind,nodev,nosuid`，
再由 BusyBox 查 `/proc/mounts` 完成 remount。在某些 ROM/内核（挂载隐藏、
SuSFS、`su --mount-master` 差异）下，命名空间内看不到该 loop 挂载点，
remount 失败并中止导入。这是上游开放问题 #438，当前没有非 jail 回退。

**绕行（CLI / 手动导入路径，不经过 App 的 `rootfs_jail.sh`）**：

1. 对**已有 v1.2.0 容器**升级无需重新导入 rootfs；只在新建容器或恢复时
   遇到 #438 才使用下面路径。
2. 使用热修复包中的双版本构建器（同时接受 v7.4.0 与 v7.6.0 的
   `post_extract_fixes.sh` 调用约定）：

```sh
tar -xzf u2604-hotfix-v1.2.0-to-v1.2.1.tar.gz -C /data/local/tmp
su -c 'sh /data/local/tmp/u2604-hotfix-v1.2.0-to-v1.2.1/host/create-ubuntu2604.sh \
  --stage /data/local/tmp/ds-u2604-stage --name ubuntu2604 --no-start'
```

   `--stage` 目录需包含 `rootfs.tar.xz` 与从 APK 提取的
   `post_extract_fixes.sh`（v7.4.0 或 v7.6.0 均可）。
3. 或按仓库 [`docs/README-IMPORT.md` §3.3](https://github.com/PECABOO/Droidspaces-Xring-O1/blob/main/docs/README-IMPORT.md)
   的手动 `losetup` + `tar` 流程导入；v7.6.0 风格的
   `post_extract_fixes.sh` 需要传入 machine-id：

```sh
MACHINE_ID=$(tr -d '-\n' < /proc/sys/kernel/random/uuid)
BUSYBOX_PATH=/data/local/Droidspaces/bin/busybox \
  sh /path/to/post_extract_fixes.sh /data/local/tmp/<mountpoint> "$MACHINE_ID"
```

The v7.6.0 app import uses `rootfs_jail.sh` (`unshare -m -p -f` + bind
remount); on some ROMs/kernels the loop mount is hidden from that namespace
and BusyBox cannot find it in `/proc/mounts` (upstream issue #438). Use the
CLI builder `host/create-ubuntu2604.sh` or the manual `losetup` + `tar` flow
in `README-IMPORT.md` §3.3; the builder accepts both v7.4.0 and v7.6.0
`post_extract_fixes.sh` calling conventions.

### 2.3 启动前检查镜像未被挂载：`refuse_mounted_image` / loop check

v7.6.0 在 `mount_rootfs_img()` 中新增 `refuse_mounted_image()`：只要
`rootfs.img` 仍被 loop 关联或出现在 `/proc/mounts`，容器**直接拒绝启动**。
常见于中断的 stop、快照/迁移工具或 App 在容器运行时升级。

v7.6.0 refuses to start a container whose `rootfs.img` is still loop-attached
or mounted (`refuse_mounted_image()`). Always verify after stopping:

```sh
droidspaces --name=ubuntu2604 stop
losetup -j /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img
grep -F '/data/local/Droidspaces/Containers/ubuntu2604/rootfs.img' /proc/mounts
```

两条命令都应**无输出**。若仍有残留，先卸载挂载点，再对列出的
`/dev/block/loopN` 执行 `losetup -d`，然后再启动。宿主预检脚本
`u2604-v760-host-preflight.sh` 会在镜像仍挂载时返回 `FAIL`。

Both commands must print nothing. If a mount or loop device remains, unmount
the mountpoint and detach the listed loop device before starting. The host
preflight reports `FAIL` when the image is still attached.

### 2.4 `idmapped_binds` 是可选探测 / optional probe

v7.6.0 的 `droidspaces check` 在原有 35 项必需/推荐探测之外新增第 36 项
**可选**探测 `idmapped_binds`（`src/cli/check.c`）。在
`v1.2.6-antibrick` LKM 路线上该探测可能显示 `0`：

- 这是**预期现象**，不影响特权 `ubuntu2604` 桌面、PanVK、Anland、USB 或
  Android 存储；
- 仅当容器被转换为非特权模式并使用 `:owner` 绑定时才会受影响；
- 文档中请表述为“35 项必需/推荐 + 1 项可选”，宿主预检会将
  `idmapped_binds=0` 标为 `INFO` 而不是 `FAIL`。

v7.6.0 adds a 36th **optional** probe `idmapped_binds`. A value of `0` on the
LKM route is expected; it only disables `:owner` binds for unprivileged
containers and does not affect the privileged v1.2.0 desktop. Report it as
“35 required/recommended + 1 optional”.

### 2.5 其他 v7.6.0 注意事项 / Other v7.6.0 notes

- `bind_mounts=` 只使用无选项形式 `SRC:DEST`（或 v7.6.0 已知的 `:ro`/`:rw`/
  `:owner`）；未知选项会导致启动被拒；`u2604-v760-compat-migrate.sh` 会
  归一化并折叠重复条目。
- `enable_pulseaudio=0` 保持不变：v7.6.0 宿主 PulseAudio 以
  `--disallow-module-loading` 启动，容器内 `pactl load-module` 会被拒绝；
  本栈音频走容器内 PipeWire（T20）。
- 升级后按顺序运行宿主预检、迁移和容器内预检：

```sh
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-host-preflight.sh'
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-compat-migrate.sh --dry-run'
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-compat-migrate.sh --apply'
droidspaces --name=ubuntu2604 run -- sh /usr/local/bin/u2604-v760-preflight.sh
```

---

## 3. KernelSU `android17-6.18`：`kg5` vs `kg6` 严禁混用（防变砖）

> [!CAUTION]
> **⛔ 防变砖硬性警告 / Strict anti-brick warning**
>
> XRING O1 当前固件内核 `6.18.21-android17-5-...` 属于
> **`android17-6.18` 的 KMI generation 5（`kg5`）**。
> 上游 `tiann/KernelSU` 在 `v3.3.2` 之后（PR #4079）把
> `android17-6.18` 的 LKM 拆成 **`kg5`** 与 **`kg6`** 两个构建：
> - **`kg5`** 匹配 XRING O1 `6.18.21`（KMI generation 5）；
> - **`kg6`** 面向 `6.18.65`（KMI generation 6），`task_struct` 与
>   `selinux_state` 布局已变化。
>
> **严禁把 `kg6` LKM 刷入/加载到 XRING O1 `6.18.21` 设备，也严禁把两代
> 模块或 CI 构件混装。** 不匹配会导致内核 panic、无法开机甚至变砖。
> 上游在未知 generation 时默认回退到 `kg6`，因此从 `main` 分支或 CI
> 自行取构件时**必须手动确认是 `kg5`**。
>
> **Never load or flash a `kg6` LKM on XRING O1 `6.18.21`, and never mix
> artifacts from both generations.** A mismatched `kg6` build can panic the
> kernel at boot (changed `task_struct` / `selinux_state` layout) and brick
> the device. Main-branch or CI builds fall back to `kg6` when the generation
> is unknown, so always verify the artifact is `kg5`.

核对命令 / Checks:

```bash
uname -r
# XRING O1 stock: 6.18.21-android17-5-g284297031c53-abogki553682993-4k -> kg5
```

- **安全基线 / Safe baseline**: KernelSU 官方发布 `v3.3.2` 本身不受该拆分影响；
  现有 `PECABOO/XringO1-Droidspaces-LKM` `v1.2.6-antibrick` 路线也按
  `6.18.21` 构建。
- **自行编译 / Building from source**: 拉取 KernelSU `main` 时确认
  `KMI_GENERATION 5` / `kg5` 产物；不要直接把 `kg6` 或未知代构件刷入
  `init_boot`。
- **不要混用内核路线 / Do not mix kernel routes**: 使用
  `v1.2.6-antibrick` LKM 时不要再刷 `boot-xring-o1-6.18-noksu-...img`；
  两条路线只能二选一。

---

## 4. `u2604_mali_host` v1.2.1：按需门控与 `always-on` 回退

### 4.1 默认行为：容器生命周期门控 / Default: container-lifecycle gate

v1.2.1 宿主模块 `u2604_mali_host`（`version=v1.2.1`,
`versionCode=1210`）默认只常驻 `u2604-host-gate.sh`：

- **容器未运行**：宿主侧只有门控本身（`u2604-host-gate.pid`），其余键鼠、
  亮度、功耗、GPU 升频、Anland socket 守护全部停止，uinput 残留为 0；
  门控每 3 s 用纯 shell builtin 检查
  `/data/local/Droidspaces/Pids/ubuntu2604.pid` 与 `/proc/<pid>`，稳态
  几乎 0 CPU / 0 读流量。
- **容器启动**：门控在约 3 s 内按顺序拉起 `anland-sock-watch.sh`、
  `brightness-supervisor.sh`、`touchpad-grab-supervisor.sh`、
  `kbd-grab-supervisor.sh`、`u2604-powersave-watch.sh`、gpufreq 三层守护链。
- **容器停止**：连续 2 次确认（约 6–10 s 防抖）后，按精确 pidfile +
  `/proc/<pid>/cmdline` 校验后优雅停止全部宿主守护；不使用按进程名批量
  查杀。
- 4 枚 aarch64 静态守护（`u2604-brightnessd`、`u2604-gpufreq-boostd`、
  `u2604-kbd-grabd`、`u2604-touchpad-grabd`）与
  `u2604-powersave-watch.sh`、`anland-sock-watch.sh` 均同步为空转修复版本。
- 模块同时附带可选只读诊断脚本
  `/data/adb/u2604-mali-host/u2604-v760-host-preflight.sh`。

The v1.2.1 host module keeps only the lightweight gate resident when the
container is stopped, starts all host daemons within ~3 s after the container
starts, and stops them after two confirmed down polls (~6–10 s) using exact
pidfile + cmdline checks. No broad process-name kills are used.

### 4.2 `always-on` 回退哨兵 / Fallback sentinel

如需旧版“开机即全量常驻”（不经过门控），创建哨兵文件：

```sh
touch /data/adb/u2604-mali-host/always-on
sh /data/adb/modules/u2604_mali_host/service.sh
```

`service.sh` 检测到该哨兵后会先按精确 PID 停止门控，再直接启动全部宿主
守护。删除哨兵并重新执行 `service.sh` 即可切回默认门控模式（幂等，无需
系统重启）：

```sh
rm -f /data/adb/u2604-mali-host/always-on
sh /data/adb/modules/u2604_mali_host/service.sh
```

Creating `/data/adb/u2604-mali-host/always-on` makes `service.sh` retire the
gate and run the legacy always-on set. Remove the sentinel and re-run
`service.sh` to return to gate mode; both directions are idempotent and do
not require a system restart.

### 4.3 排障 / Troubleshooting

```sh
# Is the gate alive?
ls -l /data/adb/u2604-mali-host/u2604-host-gate.pid
tail -n 30 /data/local/tmp/mb-sock-ubuntu2604/host-gate.log

# Which host daemon pidfiles exist?
ls -l /data/adb/u2604-mali-host/*.pid

# Optional read-only host check (backend, probes, config, image mount)
su -c 'sh /data/adb/u2604-mali-host/u2604-v760-host-preflight.sh'
```

| 现象 / Symptom | 检查 / Check | 处理 / Action |
|---|---|---|
| 容器停止后仍有键鼠/亮度守护 | `cat /data/local/tmp/mb-sock-ubuntu2604/host-gate.log` | 确认没有旧版手动启动的守护；重新运行 v1.2.1 安装器或 `service.sh` |
| 容器启动后守护未拉起 | 检查 `ubuntu2604.pid` 精确文件与 `/proc/<pid>` | 确认 Droidspaces 版本写入了精确 pidfile；等待 ≤3 s 再看 pidfile |
| 想固定全量常驻 | 哨兵 `always-on` 是否存在 | 按 §4.2 创建/删除哨兵并重跑 `service.sh` |
| 上电后旧守护残留 | 内核日志或 `host-gate.log` | 门控冷启动会执行一次清理；覆盖升级由 `customize.sh` 按精确 PID 退役旧守护 |

> 许可说明 / License note: v1.2.1 宿主模块**不包含**任何未声明许可的
> 第三方 GPU 桥二进制；4 个自编静态守护与 GPL-2.0
> `ko/{ch341,cp210x,pl2303}.ko` 为随包载荷。
>
> The v1.2.1 host module bundles no undeclared-license third-party GPU bridge
> binary; it ships the four self-built static daemons and GPL-2.0
> `ko/{ch341,cp210x,pl2303}.ko`.

---

## 5. 相关文档 / Related documents

- [项目根 README / Repository README](../README.md)
- [容器 rootfs 导入指南 / Import guide](README-IMPORT.md)
- [性能裁剪套件 / T35 perf-trim kit](../container/perf-trim/README.md)
- [PanVK / Mesa `main@1d45bee2` 补丁说明 / PanVK patches](../container/panvk/README.md)
- [xwayland-kbase 加固补丁 / Xwayland hardening](../container/xwayland/README.md)
- Upstream issue #438: <https://github.com/ravindu644/Droidspaces-OSS/issues/438>
- Droidspaces v7.6.0 advisory GHSA-824j-738g-pfpx:
  <https://github.com/ravindu644/Droidspaces-OSS/security/advisories/GHSA-824j-738g-pfpx>
