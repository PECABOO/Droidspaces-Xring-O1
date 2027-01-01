<a id="top"></a>

# 已知问题与排障（v1.2.x）

**[English Version (KNOWN-ISSUES-AND-TROUBLESHOOTING.en.md)](KNOWN-ISSUES-AND-TROUBLESHOOTING.en.md)** · [返回主 README](../README.md) · [维护指南](MAINTAINER-GUIDE.md) · [导入指南](README-IMPORT.md)

> 适用于 `Droidspaces-Xring-O1` v1.2.0 + v1.2.1 宿主模块 / 增量热修复包，设备为小米平板 7 Ultra（`jinghu`，XRING O1，Mali-G925-Immortalis MC16）。

> [!CAUTION]
> **⛔ KernelSU `android17-6.18`：`kg5` vs `kg6` 严禁混用（防变砖）**
>
> XRING O1 当前固件内核 `6.18.21-android17-5-...` 属于 KMI generation 5（**`kg5`**）。上游 `tiann/KernelSU` 在 `v3.3.2` 之后（PR #4079）把 `android17-6.18` 的 LKM 拆成 `kg5` 与 `kg6`：`kg6` 面向 `6.18.65`，`task_struct` 与 `selinux_state` 布局已变化，且未知 generation 时默认回退 `kg6`。**严禁把 `kg6` LKM 刷入/加载到 `6.18.21`，严禁混装两代模块或 CI 构件**——不匹配会导致内核 panic、无法开机甚至变砖。同时，使用 `v1.2.6-antibrick` LKM 路线时不要再刷 `boot-xring-o1-...img`，两条内核路线只能二选一。
>
> ```bash
> uname -r   # XRING O1 stock: 6.18.21-android17-5-g284297031c53-abogki553682993-4k -> kg5
> ```
>
> **安全基线**：KernelSU 官方发布 `v3.3.2` 本身不受影响；自行编译 `main` 时确认 `KMI_GENERATION 5` / `kg5` 产物，不要直接刷入未知代构件。

## 1. Electron / Codex Desktop 花屏与滚动残影

### 症状

Codex Desktop 等 Electron 应用在滚动聊天区出现规则微块点阵（约 16 或 32 device px 方格）及旧内容残影/叠影；同机系统 Chromium、GNOME 桌面、光标和窗口边框正常。

### 根因

| 应用 | GPU 路径 | 说明 |
|---|---|---|
| 系统 Chromium | `/etc/chromium.d/u2604-wayland` → **纯 ANGLE → Vulkan → PanVK** | `--ozone-platform=wayland --use-gl=angle --use-angle=vulkan --ignore-gpu-blocklist --use-webgpu-adapter=opengles` |
| Electron | 不读取 `/etc/chromium.d/*`，只继承会话环境（`ELECTRON_OZONE_PLATFORM_HINT=wayland`）→ **ANGLE → GL → Zink → PanVK** | v1.2.0 上未经重度局部重绘压测，swap/AFBC 时序不一致时出现方格噪声与残影 |

相关：实验性 `GPU_STACK=panfrost` 要求横屏 `3200×2136`（`stride=12800`，`12800 mod 64 = 0`）满足 64 B stride 对齐。2027-01-02 实机复核：竖屏 `2136×3200` 的 Anland 缓冲 `stride=8544`（`8544 mod 64 = 32`），Valhall 线性 plane 描述符按 64 B clump 表达行距，导入阶段必然报 `MESA: error: WSI pitch not properly aligned` 与 `Failed to import Anland buffer 0 (2136x3200, stride 8544, offset 0, modifier 0): EGL failed to allocate resources for the requested operation.`，桌面黑屏并反复重连；根因在 Android 侧 `com.anland.consumer` 按逻辑宽度分配（`2136×4=8544`），容器内 `mutter-anland` 只导入不分配。正确修法是 Anland consumer 分配宽度按 16 px 对齐（`2136 → 2144`，`pitch=8576`）后重编 APK；不要放宽 Panfrost 驱动校验（会变成静默错位/花屏）。排查前先确认显卡栈为默认 `panvk`（竖屏可由 Zink tiling 回退绕过）。

### 规避与修复

| 方案 | 参数 / 命令 |
|---|---|
| 复刻系统 Chromium（推荐先试） | `--use-angle=vulkan --use-webgpu-adapter=opengles --ignore-gpu-blocklist`（可保留 `--ozone-platform=wayland`） |
| 保守逃生开关 | `--disable-gpu-rasterization --disable-partial-raster`；仍异常再依次试 `--disable-gpu-compositing`、`--disable-gpu` 作对照 |
| v1.2.1 推荐包装 | `u2604-electron-run /path/to/app`；`U2604_ELECTRON_SAFE=1` 追加保守开关 |
| v1.2.1 桌面入口包装/回滚 | `sudo u2604-electron-run --wrap-desktop /usr/share/applications/<app>.desktop` / `--rollback-desktop ...`（自动生成 `.u2604-bak`） |
| 脱敏诊断包 | `u2604-gpu-diag -o /tmp/u2604-gpu-diag.tar.gz`（归档 `0600`，自动抹除 home 路径、主机名、邮箱、MAC/IP 与序列号样式值） |

```bash
u2604-gpu-stack status
u2604-electron-run --print-command /path/to/app --user-arg   # 预览注入参数，不启动应用
U2604_ELECTRON_SAFE=1 u2604-electron-run /path/to/app        # 仍有花屏时启用保守开关
ps -eo pid,comm,args | grep -i electron | grep -v grep
tr '\0' '\n' < /proc/<electron-gpu-pid>/environ \
  | grep -E 'ELECTRON_OZONE|GALLIUM|MESA_LOADER|VK_DRIVER|PANVK_KBASE_WAIT_WFE'
```

**Xwayland 判别**：若 `DISPLAY` 非空或 `xlsclients` 有输出，应用已回退到 Xwayland，需检查 `xwayland-kbase` 路径；强制 Wayland 可设 `ELECTRON_OZONE_PLATFORM_HINT=wayland`。v1.2.1 加固版 `xwayland-kbase` 默认 copy 路径（`XWL_KBASE_NO_FLIP=1`），测试 flip 可显式设置 `XWL_KBASE_ALLOW_FLIP=1`。

### Codex 输入时 Dock / 顶栏黑闪（KSU SELinux 规则加载顺序）

若仅在输入时 Dock/顶栏区域闪黑或缺失、静态窗口正常，根因是 KernelSU 按目录顺序加载各模块 `sepolicy.rule`：`u2604_mali_host` 的 `allow untrusted_app_34 droidspacesd fd use` 若早于 Droidspaces 模块声明 `type droidspacesd domain` 被处理会失败，Anland consumer 无法通过 SCM_RIGHTS 接收 `droidspacesd` 导出的 `sync_file` render fence，SurfaceFlinger 提前扫描未完成帧。v1.2.1 模块根目录新增 `post-fs-data.sh`（0755），在所有模块策略加载后重新 `ksud sepolicy apply` 本模块 `sepolicy.rule`；Module zip 必须包含该脚本，`customize.sh` 会显式设置 0755。可手动复核：

```sh
ls -l /data/adb/modules/u2604_mali_host/post-fs-data.sh   # 期望 0755
su -c '/data/adb/ksu/bin/ksud sepolicy apply /data/adb/modules/u2604_mali_host/sepolicy.rule'
```

### HyperOS 小窗 / 实体键盘输入偶发黑屏一瞬（`3200×2136 ↔ 3200×2135`）

- **现象**：在容器全屏上方打开 HyperOS 小窗（如微信），在小窗内切换页面或使用实体键盘打字时，底层容器画面偶发黑屏 1–2 秒后恢复。
- **根因**：HyperOS 在小窗唤起/收起 `VRI-InputMethod` 时会向底层 Anland 下发 1 px 的 `IME bottom inset`；Anland 默认开启「软键盘弹出时抬升桌面」（`keyboard_floating=false`），导致 `SurfaceView` 在 `3200×2136` 与 `3200×2135` 间反复跳变并触发整链路断开重连。
- **修复**：在 **Anland 设置 → Keyboard & Keys → Virtual Keyboard** 中关闭 **`Raise desktop when soft keyboard opens`**（对应 `anland_settings.xml` 写入 `<boolean name="keyboard_floating" value="true" />`），即可永久锁定 `bottomMargin = 0`，不再触发 1 px 重连黑屏。

### 社区报障模板

提交 issue 时请复制以下模板，**必须附原生截图**（GNOME Print-Screen 或 `gnome-screenshot`）；手机拍屏无法量出 16/32 px 周期。

```text
### 环境
- 设备 / ROM / HyperOS：
- Kernel（uname -r）：
- Droidspaces App 版本：
- 宿主模块 u2604_mali_host 版本/versionCode：
- 热修复包：有/无、应用模式：
- Anland APK：anland-consumer-compat-5.19
- 显示：横屏 3200x2136 / 竖屏 / scaling-factor
- GPU 栈（`u2604-gpu-stack status` 输出）：

### 应用
- 应用名 + 版本 + Electron 版本：
- GPU 进程 argv / environ（过滤后关键行）：
- chrome://gpu：GL_RENDERER / Compositing / Rasterization / Partial Swap / Ozone platform：
- Wayland 还是 Xwayland（`xlsclients`、DISPLAY、WAYLAND_DISPLAY）：

### 复现与参数对照
- 步骤 / 期望与实际：
- 原生截图（PNG）：有/无；测得方格周期（device px）：16 / 32 / 未知
- 默认 / --use-angle=vulkan --use-webgpu-adapter=opengles --ignore-gpu-blocklist /
  --disable-gpu-rasterization / --disable-partial-raster / --disable-gpu-compositing / --disable-gpu：
- 额外环境变量：ANLAND_SKIP_IMPLICIT_SYNC_WAIT / PANVK_KBASE_WAIT_WFE：
```

## 2. Droidspaces v7.6.0 兼容性

| 议题 | 处理方式 |
|---|---|
| 必须保持特权模式 | v1.2.0 rootfs **必须 `unprivileged=0`**：容器内 `xring-card0.service` 需 `mknod` 创建 `/dev/dri/card0`（226:0），宿主键鼠桥依赖 `/dev/input` `EVIOCGRAB`，非特权模式还会丢弃 `enable_hw_access` / `enable_android_storage` 回退。**不要**执行 App 的 Convert to unprivileged（`idshift` 镜像迁移）。 |
| 上游 Issue #438：Import rootfs 失败 | v7.6.0 `rootfs_jail.sh`（`unshare -m -p -f` + bind remount）在某些 ROM/内核下看不到 loop 挂载点，报 `mount: can't find .../rootfs in /proc/mounts`。已有 v1.2.0 容器无需重导；新建/恢复走下方 CLI 绕行。 |
| 启动前镜像仍被 loop 挂载 | v7.6.0 `refuse_mounted_image()` 会直接拒绝启动。先 stop，再确认 `losetup -j .../rootfs.img` 与 `grep -F .../rootfs.img /proc/mounts` **均无输出**；有残留则卸载并 `losetup -d /dev/block/loopN`。 |
| `idmapped_binds` 显示 0 | v7.6.0 新增第 36 项**可选**探测。`v1.2.6-antibrick` 路线显示 0 属预期，不影响特权桌面、PanVK、Anland、USB 或 Android 存储；文档口径为“35 项必需/推荐 + 1 项可选”，宿主预检将其标为 `INFO` 而非 `FAIL`。 |
| `bind_mounts=` 与音频 | `bind_mounts=` 只用无选项形式 `SRC:DEST`（或已知 `:ro`/`:rw`/`:owner`），未知选项会被拒绝；`enable_pulseaudio=0` 保持，v7.6.0 宿主 PulseAudio 以 `--disallow-module-loading` 启动，容器音频继续走 PipeWire。 |
| `xring-card0.sh` | v1.2.1 改为软失败（`mknod` 被拒绝时退出 0 并打印原因），`devtmpfs=0` 时补建 `/dev/mali0`（10:295）与 `/dev/dri/card0`（226:0）；桌面会话入口在 GPU 栈降级前重试一次。 |

**配置迁移命令**（热修复包安装到 `/data/adb/u2604-mali-host/tools/`）：

```sh
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-compat-migrate.sh --dry-run'
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-compat-migrate.sh --apply'
```

**升级后推荐顺序**（宿主预检 → 迁移 → 容器内预检）：

```sh
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-host-preflight.sh'
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-compat-migrate.sh --dry-run'
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-compat-migrate.sh --apply'
droidspaces --name=ubuntu2604 run -- sh /usr/local/bin/u2604-v760-preflight.sh
```

**Issue #438 CLI 绕行**（不经过 App 的 `rootfs_jail.sh`）：

```sh
# 先把本仓库的 host/create-ubuntu2604.sh 推到 /data/local/tmp/u2604-host/
su -c 'sh /data/local/tmp/u2604-host/create-ubuntu2604.sh \
  --stage /data/local/tmp/ds-u2604-stage --name ubuntu2604 --no-start'
# --stage 需含 rootfs.tar.xz 与从 APK 提取的 post_extract_fixes.sh（v7.4.0/v7.6.0 均可）
# 或按 docs/README-IMPORT.md §3.3 手动 losetup + tar 导入；v7.6.0 风格需传入 machine-id：
MACHINE_ID=$(tr -d '-\n' < /proc/sys/kernel/random/uuid)
BUSYBOX_PATH=/data/local/Droidspaces/bin/busybox \
  sh /path/to/post_extract_fixes.sh /data/local/tmp/<mountpoint> "$MACHINE_ID"
```

**启动前 loop 挂载检查**：

```sh
droidspaces --name=ubuntu2604 stop
losetup -j /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img
grep -F '/data/local/Droidspaces/Containers/ubuntu2604/rootfs.img' /proc/mounts
```

## 3. `u2604_mali_host` v1.2.1：按需门控与 `always-on` 回退

默认行为（`version=v1.2.1`，`versionCode=1210`）：

- **容器未运行**：只常驻门控 `u2604-host-gate.sh`；键鼠、亮度、功耗、GPU 升频、Anland socket 守护全部停止，uinput 残留为 0；门控每 3 s 用纯 shell builtin 检查 `/data/local/Droidspaces/Pids/ubuntu2604.pid` 与 `/proc/<pid>`，稳态几乎 0 CPU / 0 读流量。
- **容器启动**：门控 ≤3 s 内按序拉起 `anland-sock-watch.sh`、`brightness-supervisor.sh`、`touchpad-grab-supervisor.sh`、`kbd-grab-supervisor.sh`、`u2604-powersave-watch.sh` 与 gpufreq 三层守护链（watchdog → supervisor → boostd）。
- **容器停止**：连续 2 次确认（约 6–10 s 防抖）后，按精确 pidfile + `/proc/<pid>/cmdline` 校验优雅停止全部宿主守护；不使用按进程名批量查杀。
- 4 枚 aarch64 静态守护（`u2604-brightnessd`、`u2604-gpufreq-boostd`、`u2604-kbd-grabd`、`u2604-touchpad-grabd`）与 `u2604-powersave-watch.sh`、`anland-sock-watch.sh` 均为空转修复版本；模块同时附带只读诊断脚本 `u2604-v760-host-preflight.sh`。
- 模块根目录含 `post-fs-data.sh`（0755），用于在 KernelSU 加载完全部模块策略后重放本模块 `sepolicy.rule`；`sepolicy.rule` 仍为最小 3 条 `allow`。

**现有 `v1.1.0` / `v1.2.0` / `v1.2.1` / `v1.2.2` / `v1.2.3` / `v1.2.4` 升级**：可运行 `u2604-upgrade-to-v125.sh` 就地无损升级至 `v1.2.5`（不重下 rootfs、不刷分区、保留现有配置，并自动升级 6 补丁加固 `libmutter-18.so.0.0.0`、安装 `30-self-heal.conf` 与 `u2604-ftun-netns-guard`、刷新 T60 `99-perf-trim.conf` 与 `u2604-touchpad-bridge.service` `Nice=-5`）；升级包 `u2604-upgrade-v1.1.0-v1.2.4-to-v1.2.5.tar.xz` 见 `v1.2.5` Release。升级后确认模块含根目录 `post-fs-data.sh`（0755），并确认 `capslock-led@u2604` 已启用（`gnome-extensions enable capslock-led@u2604`）。

**Caps Lock 物理 LED 与双向继承**：`u2604-kbd-grabd` 仅对 Xiaomi Keyboard（`name="Xiaomi Keyboard"` 且 sysfs HID `0006:15d9:00a3`）通过 `/dev/nanodev0` 写入 HyperOS 验证的 66 字节 Nanosic 帧（OFF `2E 01 FC 62` / ON `2E 01 FD 63`），同时保留标准 `EV_LED/LED_CAPSL`；焦点切换时在 HyperOS 与 Ubuntu 间双向继承 Caps Lock（每次转换最多读取一次 `dumpsys input` MetaState `0x00100000`，空闲不轮询；退出/进入各按需一次 `KEY_CAPSLOCK` 写入或合成按键），由 `capslock-led@u2604` 扩展 → `u2604-kbd-bridge` → 宿主闭环。

**触控板 Stop→Start 与动画**：1/2 指失效和 Stop→Start 后轻点变右键已修复：宿主与桥均使用私有探针 fd（绝不对共享 fd 调 `EVIOCGKEY`），抓取/接入前进行 ≤300 ms 中性态有界等待与 drain，桥在移除 libinput 设备前先恢复 absinfo 分辨率（不再泄漏 54/60），门控在停止/启动时清理陈旧 socket 与 `gpufreq-boost.stopping` 哨兵。三指工作区动画默认 `enable-animations=true`、`settle-ms=300`（ease-out-cubic）；`u2604-perf-trim.sh --apply` 默认保留动画，仅显式 `--disable-animations` 才关闭。

**`always-on` 回退 / 切回门控**（幂等，无需重启系统）：

```sh
touch /data/adb/u2604-mali-host/always-on && sh /data/adb/modules/u2604_mali_host/service.sh
rm -f /data/adb/u2604-mali-host/always-on && sh /data/adb/modules/u2604_mali_host/service.sh
```

**排障命令**：

```sh
ls -l /data/adb/u2604-mali-host/u2604-host-gate.pid
tail -n 30 /data/local/tmp/mb-sock-ubuntu2604/host-gate.log
ls -l /data/adb/u2604-mali-host/*.pid
su -c 'sh /data/adb/u2604-mali-host/u2604-v760-host-preflight.sh'
```

| 现象 | 检查 | 处理 |
|---|---|---|
| 容器停止后仍有键鼠/亮度守护 | `cat /data/local/tmp/mb-sock-ubuntu2604/host-gate.log` | 确认无旧版手动启动的守护；重新运行 v1.2.1 安装器或 `service.sh` |
| 容器启动后守护未拉起 | `ubuntu2604.pid` 精确文件与 `/proc/<pid>` | 确认 Droidspaces 写入了精确 pidfile；等待 ≤3 s 再看 pidfile |
| 想固定全量常驻 | `always-on` 哨兵是否存在 | 按上方命令创建/删除哨兵并重跑 `service.sh` |
| 上电后旧守护残留 | 内核日志或 `host-gate.log` | 门控冷启动执行一次清理；覆盖升级由 `customize.sh` 按精确 PID 退役旧守护 |
| Codex 输入时 Dock/顶栏黑闪 | logcat 是否出现 `untrusted_app_34 ... droidspacesd fd use` 拒绝；`/data/adb/modules/u2604_mali_host/post-fs-data.sh` 权限 | 使用含 `post-fs-data.sh`（0755）的 v1.2.1 模块；必要时手动执行 `su -c '/data/adb/ksu/bin/ksud sepolicy apply /data/adb/modules/u2604_mali_host/sepolicy.rule'` |
| 实体 Caps Lock LED 不亮或状态不同步 | `gnome-extensions info capslock-led@u2604`、`systemctl --user status u2604-kbd-bridge`、宿主 `kbdd.log` | 安装并启用 `capslock-led@u2604` 扩展；确认桥服务与宿主 `u2604-kbd-grabd` 在线；仅 Xiaomi Keyboard 走 `/dev/nanodev0` |
| Stop→Start 后 1 指轻点变右键 / 1-2 指失效 | 宿主 `touchpadd.log` 的 `grab deferred`/`GRABBED ... drained`、容器日志的 `grab attach gate`/`size override` | 确认使用含私有探针 fd、≤300 ms 中性态门控、absinfo 恢复顺序与陈旧 socket 清理的 v1.2.1 组件；重装模块并重启容器 |
| 三指切换工作区动画过快或完全不动 | `gsettings get org.gnome.desktop.interface enable-animations`、`gsettings get org.gnome.shell.extensions.snappy-swipe-u2604 settle-ms` | 保持 `enable-animations=true` 与 `settle-ms=300`；`u2604-perf-trim.sh` 默认保留动画，仅显式 `--disable-animations` 关闭；可重跑 `u2604-tablet-ux-polish.sh --apply` 对账 |

> 许可说明：v1.2.1 宿主模块**不包含**任何未声明许可的第三方 GPU 桥二进制；随包载荷为 4 个自编静态守护与 GPL-2.0 `ko/{ch341,cp210x,pl2303}.ko`。

## 4. 小米 `ftun.ko` `pernet_operations` UAF / 多重 Double-Free 零刷机缓解

### 现象与根因

长期运行 `ubuntu2604` 容器时，原厂 GKI 与自编内核均可能随机爆发 `XR_AP_PANIC`（多见于 `css_rstat_flush`、`destroy_workqueue`、`put_css_set_locked`）。反汇编审计证实根因为小米厂商模块 `ftun.ko`（`tcp-ulp-ftun`）：其 `pernet_operations`（`ftun_proc_init` / `ftun_proc_fini`）每次创建 `net_namespace` 都会覆盖唯一的全局 `__percpu` 指针 `ftun_statistics`，每次销毁 `net_namespace` 又无条件 `free_percpu(ftun_statistics)` 且不置 `NULL`，导致 `mm/percpu.c` 动态槽位被反复 double-free 并与 `css->rstat_cpu` / `wq->cpu_pwq` 等产生别名踩踏（异常活机上 `/proc/net/ftun_stat` 7 项会变为 `4294967296`）。

> [!CAUTION]
> **严禁在已创建多个 `net_namespace` 的活机上直接执行 `rmmod ftun`！** `cleanup_module()` → `unregister_pernet_subsys()` 会对每个存活的 `net_namespace` 逐一调用 `ftun_proc_fini()` → `free_percpu(ftun_statistics)`，立即触发确定性的多重 double-free 崩机。

### 零刷机双层防护

1. **宿主安全卸载（`u2604-ftun-guard.sh`，BusyBox 兼容 + 永久 KSU / 临时 Root 双模真机已验）**：由 `post-fs-data.sh` 与 `service.sh` 顶部（**同步执行**，早于后台启动 `u2604-host-gate.sh` 与任意容器）及门控冷启动调用。已修复 KernelSU `ASH_STANDALONE=1` 下 BusyBox `readlink` 仅接受单参数导致 `unique_netns=0` 误拒的问题（改用 `ls -ld` + `awk` + `sort -u`）。仅在以下 **6 项 fail-closed 安全门全部通过** 时执行 `rmmod ftun`，否则拒绝并写入 `/data/adb/u2604-mali-host/ftun-guard.log`：
   - **永久 KSU**：开机 `post-fs-data.sh` 阶段自动干净卸载（`UNLOADED`），后续 `service.sh` 看到 `ALREADY_ABSENT` 即无操作跳过；
   - **锁 BL 临时 Root（完整支持）**：真机在 HyperOS 桌面就绪后（`uptime 148.64s`，1604 进程，Wi-Fi 已连接）实测仍满足 `unique_netns=1`、`slab=0/0`、`ftun_stat=all0`、`refcnt=0`、`holders=empty`。只要在启动任何容器或创建动态 `netns` **之前**激活临时 Root（触发 `service.sh` 同步运行 `--unload`），即可直接完成 Layer 1 卸载；若用户此前已打开过会创建独立 `netns` 的服务/容器，守卫会安全拒卸（`REFUSED`）并自动交由 Layer 2 接管；
   - **6 项安全门明细**：
     - `/proc/modules` 中存在 `ftun`（已卸载则记录 `ALREADY_ABSENT` 并退出 `0`）；
     - `refcnt == 0`、无依赖模块、状态严格为 `Live`（无 `[permanent]`）且 `/sys/module/ftun/holders/` 为空；
     - `/proc/[0-9]*/ns/net` 唯一目标数严格 `== 1`（仅 `init_net`）；
     - `/proc/slabinfo` 的专用未合并 `net_namespace` 缓存 `active_objs == 0` 且 `num_objs == 0`（证明开机后从未创建过动态 `netns`）；
     - `/proc/net/ftun_stat` 存在且全部 7 项数值严格 `== 0`；
     - 无运行中的 Droidspaces 容器 PID 或挂载目录。
2. **容器条件 systemd 生成器（`u2604-ftun-netns-guard`）**：位于 `/usr/local/lib/systemd/system-generators/`。若 `/proc/net/ftun_stat` **不存在**（宿主已安全卸载 `ftun.ko`），生成器立即退出、零写入，所有服务保留完整原生 `PrivateNetwork=` 沙箱；若仍存在（如重启前或无法早期卸载的临时 Root 环境），仅在运行期生成易失 drop-in 将全部 9 处 `PrivateNetwork=yes/true` 临时置为 `no`（`accounts-daemon`、`polkit`、`power-profiles-daemon`、`systemd-hostnamed`、`systemd-localed`、`polkit-agent-helper@`、`apport-coredump-hook@`、`fstrim`、`e2scrub@`），不修改 `/etc/systemd/system/`。
3. **通用独立 KSU 模块**：发行套件另提供 `xring-o1-ftun-fix-ksu-v1.0.zip`（独立日志 `/data/adb/xring-o1-ftun-fix/ftun-guard.log`），可装在任意 XRING O1 设备与任意容器发行版上，永久 KSU 与锁 BL 临时 Root 均适用，与 `u2604_mali_host` 共存亦完全幂等。

```sh
# 只读自检（不会调用 rmmod）
su -c 'sh /data/adb/u2604-mali-host/u2604-ftun-guard.sh --check'
# 查看重启后是否已彻底卸载（期望无输出且 ftun_stat 不存在）
su -c 'grep "^ftun " /proc/modules; ls /proc/net/ftun_stat 2>&1; tail -n 10 /data/adb/u2604-mali-host/ftun-guard.log'
```

## 5. 相关文档

- [项目根 README](../README.md) · [Maintainer Guide](MAINTAINER-GUIDE.md) · [导入指南](README-IMPORT.md)
- [性能裁剪套件](../container/perf-trim/README.md) · [Mesa `main@1d45bee2` 补丁说明](../container/panvk/README.md) · [Xwayland 加固](../container/xwayland/README.md)
- 上游 Issue #438: <https://github.com/ravindu644/Droidspaces-OSS/issues/438>
- Droidspaces v7.6.0 公告 GHSA-824j-738g-pfpx: <https://github.com/ravindu644/Droidspaces-OSS/security/advisories/GHSA-824j-738g-pfpx>
