<a id="top"></a>

# Droidspaces on XRING O1 — GKI 6.18 kABI 安全内核 + Ubuntu 26.04 GPU 桌面 + 三架构 Wine

**[English Version (README.en.md)](README.en.md)** · [快速上手](#快速上手) · [已知问题](docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.md) · [维护指南](docs/MAINTAINER-GUIDE.md) · [致谢](#致谢) · [许可](#许可)

> [!CAUTION]
> **红线警告：未解锁 Bootloader（BL）的设备严禁刷入任何 `boot.img`！**
>
> - 发布页附带的 `boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img` **仅限已解锁 BL 且原厂内核严格匹配 `6.18.21-android17-5-g284297031c53-abogki553682993-4k` 的设备**。
> - **未解锁 BL（锁 BL / 临时 Root）或不想改动 `boot` 分区的设备，绝对不要刷入 `boot.img`**（强刷会触发 AVB 校验失败、无法开机甚至变砖）；请直接保持原厂 `boot` 不动，改用免刷 `boot` 的内核模块仓库 [`PECABOO/XringO1-Droidspaces-LKM`](https://github.com/PECABOO/XringO1-Droidspaces-LKM)。

> **在小米平板 7 Ultra（`jinghu`，XRING O1）上完整跑通 GPU 加速 Linux 桌面容器的可复现方案**：2,786 个导出符号 CRC 零漂移的 GKI 6.18.21 内核（或免刷 `boot` 的 `v1.3.2-antibrick` LKM 路线）+ Ubuntu 26.04.1 ARM64 + GNOME 50/`mutter-anland` 120 Hz + Native Panfrost GL 4.6 默认桌面（PanVK/Zink 可一键回退）+ 三架构 Wine/DXVK + 原生 ARM64 Steam。

> [!IMPORTANT]
> **⚠️ 开始前必读（仅此一处，全文不再重复）**
>
> - **默认容器账户**：`ubuntu` / `ubuntu`（`root` 已锁定，请用 `sudo`；首次登录后立即执行 `passwd`）。
> - **锁 BL / 零分区改动优先路线**：保持原厂 `boot` 不动，通过 [`PECABOO/XringO1-Droidspaces-LKM`](https://github.com/PECABOO/XringO1-Droidspaces-LKM) `v1.3.2-antibrick` 在运行时加载 LKM，仅改 `/data`、容器 `rootfs.img` 与 `init_boot` 既有 KernelSU。可选 `boot.img`（`v1.2.1` Release）**仅限已解锁 BL 设备**；两条内核路线二选一，切勿混用，也不要混装两档 LKM 或不同版本的 CI 构件。
> - **KernelSU `android17-6.18` 严禁混用 `kg5` / `kg6`**：XRING O1 `6.18.21` 属于 `kg5`，`kg6` 面向 `6.18.65`；错刷轻则内核 panic，重则无法开机/变砖。从 `main` 或 CI 取件前必须手动确认 `kg5`。
> - **Anland 必须使用 `anland-consumer-compat-5.19.apk`**（[`collegeming/xring-o3-droidspaces-package` Releases](https://github.com/collegeming/xring-o3-droidspaces-package/releases)），原版 5.23/5.24/6.x 无法由 Droidspaces 直接拉起桌面，且会在 `xring_gralloc` 触发 `stride=0`。
> - **风险自担**：非官方社区研究项目，与小米、玄戒/XRING、Google 及各上游均无隶属或背书关系。刷机、LKM、临时 Root、SELinux 与图形栈修改可能导致变砖、数据丢失、保修/OTA/DRM/反作弊异常；严禁在主力机操作，使用即视为接受 [`DISCLAIMER.md`](DISCLAIMER.md)。锁 BL 临时 Root 若遇启动容器秒弹回 `exit code: 0`、重启后失效或必须开启 `noseccomp` 才启动，多为提权方案本身问题，可参考[社区帖子](https://www.coolapk.com/feed/75269099)（第三方，自行甄别）。

## 硬件与版本支持矩阵

| 项 | 规格 / 版本（真机已验 ✅） |
|---|---|
| 设备 | 小米平板 7 Ultra `jinghu` / `25032RP42C`，3200×2136 @ 120 Hz，密度 360 |
| SoC / GPU | XRING O1 / Mali-G925-Immortalis MC16 r0p1，Vulkan 1.3.278，kbase r49p1（CSF） |
| 系统 / 内核 | Android 17（SDK 37，4K 页）；GKI `6.18.21-android17-5-g284297031c53-abogki553682993-4k`（兼容 `6.18.21-android17-5-g1d099fcb35e0-abogki538445360-4k`），**VA_BITS=39**；2,786/2,786 CRC 零漂移，286 个原厂模块正常加载 |
| DRM / Root | 仅 `/dev/dri/card0`（226:0，无 `renderD*`）；KernelSU `ksud 3.3.1` LKM 驻留 `init_boot`；宿主模块 `u2604_mali_host` v1.2.9（`versionCode=1290`） |
| 容器 / 桌面 | Ubuntu 26.04.1 ARM64（稀疏 ext4，systemd PID 1）；GNOME 50 + `mutter-anland` 50.1（GNOME Shell 内建 Xwayland）；legacy `niri-anland` 26.4.0 可选 |
| 运行时 / 显示 | Droidspaces v7.4.0（兼容 v7.2.0+ 与 v7.6.0）；Anland `5.19 compat` 120 Hz 零拷贝上屏 |
| 图形栈 | Mesa `main@cf5d55b6f4` + 7 个 XRING O1 MIT 补丁（`patches-kbase-20261218/`，含 v1.2.9 `0007` 防 `TILE_RANGE_FAULT` 加固；原 `0007`/`0008` 已合入上游退休；合并 `dimensity-9300-fullstack`，同包内置 Native Panfrost GL 4.6 与 PanVK Vulkan 1.4）；桌面默认 `GPU_STACK=panfrost`（统一前缀 `/opt/u2604-panvk`，`MESA_LOADER_DRIVER_OVERRIDE=panfrost` + `GALLIUM_DRIVER=panfrost` + `GSK_RENDERER=gl`），`u2604-gpu-stack panvk` / `panvk-run` 可即时回退 PanVK+Zink；`xwayland-kbase` v1.2.0 + 2 个审计加固补丁 |
| VA-API 视频 | 纯用户态 VA-API 1.23 驱动：T74/T86 硬件解码（H.264/HEVC/VP9 零拷贝）+ T86 Part 4 硬件编码（宿主 `u2604-vencd`，Android 17 CQP `quality` 修复，H.264/HEVC）；OBS 经 `u2604-obs`/`obs` 包装自动注入 `renderD128→card0` 垫片与 `LIBVA_DRIVER_NAME=u2604` |
| Wine / Steam | Hangover 11.16、Box64 v0.4.5、Wine 11.23、DXVK 2.7.1（`arm64ec` / `x32` / `x64`）；原生 ARM64 Steam 在线安装器 |
| 内存 / 屏幕 | 15.9 GB RAM + 8 GB swapfile + 16 GB zram（lzo-rle）；T17 容器内存护栏：`memory_limit=8589934592`（8 GiB 硬上限）+ 宿主 `memory.high=6442450944`（6 GiB 软上限）；3200×2136 @ 120 Hz |

## 核心亮点（v1.2.9）

- **v1.2.9 · Native Panfrost GL 4.6 默认桌面与 OpenGL 路由**：`etc/ubuntu2604-desktop.conf` 默认改为 `GPU_STACK=panfrost`，`ubuntu2604-desktop-session` 优先统一前缀 `/opt/u2604-panvk`（旧 `/opt/u2604-panfrost-exp` 自动回退）并导出 `GALLIUM_DRIVER=panfrost` + `MESA_LOADER_DRIVER_OVERRIDE=panfrost` + `GSK_RENDERER=gl`（GTK 4.22 走 Native Panfrost GL 4.6 而非 PanVK Vulkan）；`/usr/bin/Xwayland` 对 `panvk` 与 `panfrost` 均自动启用 glamor；Wine/Box64/Steam（`wine-mali`、`wine64-box`、`wine-u2604`、`steam-panvk`、`u2604-install-steam`）把 OpenGL 路由到 Native Panfrost GL 4.6，同时 DXVK/Vulkan、Chromium、Electron 保持 PanVK Vulkan 1.4。实机 `glxinfo`/OBS 均显示 `OpenGL 4.6 (Core Profile) Mesa 26.3.0-devel`（Panfrost 适配器）且 0 `llvmpipe`/`swrast`；`u2604-gpu-stack panvk` / `panvk-run` 保留即时回退。竖屏 `2136×3200` 因 Android `com.anland.consumer` 分配 `stride=8544`（非 64 B 对齐）仍会黑屏，详见 [`docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.md`](docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.md)（横屏 `3200×2136` 正常，或切回 `panvk`）。
- **v1.2.9 · T86 Part 4 VA-API 硬件编码 + OBS VA-API 包装**：宿主新增 `u2604-vencd`（由 `u2604-host-gate.sh` 随容器生命周期启停，`u2604-venc` 协议 + `AMediaCodec` `c2.xring.{avc,hevc}.encoder`），修复 Android 17 Codec2 CQ/CQP 必须携带 `quality` 且 `video-qp-average` 仅作输出键的问题（`quality=clamp(2*(51-QP),0,100)`）；容器更新 `u2604_drv_video.so`（`VAEntrypointEncSlice` + HEVC surface 尺寸）并新增 `/usr/local/bin/u2604-obs` + `/usr/local/bin/obs` 包装（自动 `LD_PRELOAD=/usr/lib/aarch64-linux-gnu/libu2604_dri_render.so` 把 `renderD128` 重定向到 `card0` 并导出 `LIBVA_DRIVER_NAME=u2604`）。实机 `ffmpeg` CQP 实测：`h264_vaapi -qp 24/40` 实际 QP 精确 24/40、回读 PSNR **49.79/36.68 dB**；`hevc_vaapi -qp 24/40` PSNR **49.36/36.99 dB**；OBS Studio 32.1.0 通过 `u2604-obs` 在 Native Panfrost GL 4.6 上录出 H.264 1280×720@30 **239 帧 / 313 kbps** 与 HEVC **120 帧 / 325 kbps**，宿主 `u2604-vencd` 实际处理编码会话，`dmesg` 0 条 `TILE_RANGE_FAULT`/`CS_FAULT`。
- **v1.2.9 · T17 容器内存软护栏**：`container.config.template` 与 `create-ubuntu2604.sh` 写入纯字节 `memory_limit=8589934592`（Droidspaces v7.6.0 配置解析器只接受纯字节，`memory_limit=8G` 会被忽略并告警），`u2604-host-gate.sh` 在容器启动时对 `/sys/fs/cgroup/droidspaces/ubuntu2604/memory.high` 写入 `6442450944`（6 GiB 软上限，先于硬上限触发回收），可用 `no-memcg-high` 哨兵或 `U2604_MEMCG_HIGH=0` 关闭；实机 `memory.max=8589934592`、`memory.high=6442450944`，`memory.events` 无 OOM。
- **v1.2.9 · Mesa `0007` 防御性加固补丁**：`container/panvk/patches-kbase-20261218/0007-panfrost-defensive-tile-range-fault-hardening.patch` 在 release/NDEBUG 构建下加固 `panfrost_batch_union_scissor()`、`panfrost_batch_to_fb_info()`、`emit_fragment_job()` 与 `panfrost_draw_fullscreen()`，防止空/反向 batch 边界或 `KHR_partial_update` 损坏区域触发 `BBOX_MIN > BBOX_MAX` 导致的 `TILE_RANGE_FAULT`（`CS_FAULT 0x59`）；v1.2.9 发布载荷沿用现有 6 补丁 Mesa 二进制，补丁供后续重建合入。
- **v1.2.9 · 宿主一键模块与无损原地升级**：`u2604-host-oneclick-1.2.9.zip`（`u2604_mali_host` `version=v1.2.9` / `versionCode=1290`，新增 `persist/u2604-vencd`、更新 `u2604-host-gate.sh`/`customize.sh`/`service.sh`）；容器升级包 `u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.9.tar.xz` + `u2604-upgrade-to-v129.sh` 支持 `v1.1.0`–`v1.2.8` 无损升级（原子替换 `u2604_drv_video.so`、双路径 `libu2604_dri_render.so`、`/usr/bin/Xwayland`、`u2604-obs`/`obs` 与全部 GPU 包装脚本；安全迁移 `/etc/ubuntu2604-desktop.conf` 至 `GPU_STACK=panfrost` 并保留用户 `DESKTOP_SESSION`，备份可 `--rollback` 逐字节还原）。

- **零空转宿主门控 `u2604-host-gate.sh`**：容器停止时宿主只常驻门控（零 fork builtin 每 3 s 检查 pidfile + `/proc/<pid>`），零 uinput 残留；容器启动 ≤3 s 内按序拉起全部守护，停止时连续两次确认后按精确 pidfile + cmdline 优雅回收；`always-on` 哨兵可回退旧版常驻。
- **性能裁剪 `u2604-perf-trim.sh`**：可快照回滚的 RAM / CPU / GPU 裁剪；真机空闲 10 s 采样 PSS **816.16 → 451.88 MiB（-44.6%）**、空闲 CPU **89.49% → 2.50%（-97.2%）**、wakeups **-93.0%**，保留 Polkit/sudo、PipeWire 48 kHz、键鼠桥与 USB 直通；配套只读采样器 `u2604-perf-profile.sh`。
- **120 Hz 前台自动锁频 + v3.3 低延迟升频 + T57–T62 调度/内存优化**：`u2604-fps-lock.sh` 经可逆 SurfaceFlinger 事务 `1035` 锁定内置屏 120 Hz，`u2604-powersave-watch.sh` 仅在亮屏且 Anland 前台时自动锁定、切后台/熄屏/停止立即解锁恢复 LTPO，真机消除 `MI-SF` 60↔120 Hz 周期性抽搐且熄屏空闲 CPU **0.200%**；`u2604-gpufreq-boostd` v3.3 前台 IDLE 轮询 70 ms、低频快通道、分阶段 DDR/L3 升频、软壳温降档，并保留 SoC ≥75 °C / 电池 ≥41 °C 滞回 fail-closed 保护与 `--root` 离线单测；T57 前台 `top-app` cpuset/cpuctl + Mali 优先进程、T60 `perf-trim` 1 MiB malloc 阈值 + 2G shader cache、T61 容器作用域 THP/swappiness/compaction、T62 800 ms 焦点轮询 + 共享 `focus.cache`；容器会话与 `panvk-run` / `panfrost-run` 默认关闭 MTK-only PanVK powerd 探测。
- **三指触控板重构 + 平板 UX 润色**：宿主抓取与容器桥改用私有探针 fd 的原始 MT 槽位质心 + 几何推导手势单位（消除 libinput 切换超时与旧 5.24× 过灵敏），修复共享 fd `EVIOCGKEY` 丢失按键事件导致的 1/2 指失效；Stop→Start 增加 ≤300 ms 中性态门控、交接前 drain、按序恢复 absinfo 分辨率与陈旧 socket/`gpufreq-boost.stopping` 清理。`snappy-swipe@u2604` 扩展/schema 默认 `settle-ms=300`、`enable-animations=true`（约 300 ms ease-out-cubic，匹配 x86 GNOME 50 节奏）；`u2604-perf-trim.sh` 默认保留动画（仅 `--disable-animations` 关闭）；`u2604-tablet-ux-polish.sh` 聚合小米平板 5/6/6S Pro/7/8 Pro 社区 Ubuntu 经验（灰阶字体、Chromium `--disable-lcd-text`、触控板/动画配置对账、dconf/书签），全部可回滚。
- **物理 Caps Lock LED 双向同步（`/dev/nanodev0`）**：`u2604-kbd-grabd` 对 Xiaomi Keyboard（严格 HID `0006:15d9:00a3` 守卫）发送 HyperOS 验证的 66 字节 Nanosic I2C 帧（OFF `FC 62` / ON `FD 63`），并在焦点切换时完成 HyperOS↔Ubuntu 双向继承（退出前按需回写一次 `KEY_CAPSLOCK` 并保留 Ubuntu 状态 LED；进入前读取 HyperOS `dumpsys input` MetaState `0x00100000` 并向容器发送 `SYNC_CAPSLOCK`）；新增 `capslock-led@u2604` GNOME 扩展经 `u2604-kbd-bridge` 同步 GNOME 真实 Caps Lock 状态。
- **KSU SELinux 规则加载顺序修复**：`u2604_mali_host/post-fs-data.sh`（0755）在所有模块策略加载完成后重新 `ksud sepolicy apply` 本模块 `sepolicy.rule`，确保 `allow untrusted_app_34 droidspacesd fd use` 稳定生效，消除 Codex 输入时 Anland `sync_file` fence 被拒导致的 Dock/顶栏黑闪。
- **小米 `ftun.ko` 零刷机安全缓解（防随机 `XR_AP_PANIC`，永久 KSU 与锁 BL 临时 Root 双模式真机已验）**：`u2604-ftun-guard.sh`（已修复 BusyBox `ASH_STANDALONE=1` 单参数 `readlink` 兼容）在 `post-fs-data.sh`（永久 KSU 开机前）与 `service.sh` 顶部（**同步执行**，适配锁 BL 临时 Root 激活时）运行严格 6 项 fail-closed 安全门：仅在 `unique_netns=1`、`net_namespace` slab `0/0`、7 项 `/proc/net/ftun_stat` 全 `0`、`refcnt=0`、`holders/` 为空且无容器运行时卸载 `ftun.ko`。锁 BL 临时 Root 用户只需在启动任何容器/动态 `netns` **之前**激活临时 Root（让 `service.sh` 运行，实测桌面就绪 `uptime 148.64s` 仍为 `slab=0/0`、`unique_netns=1`、`ftun_stat=all0`）；若此前已产生动态 `netns`，守卫会安全拒卸（`REFUSED`），并由容器侧条件 systemd 生成器 `u2604-ftun-netns-guard` 自动屏蔽全部 9 个 `PrivateNetwork=yes/true` 抖动（`ftun.ko` 已卸载时零改动保留原生沙箱）。另有通用独立 KSU 模块 `xring-o1-ftun-fix-ksu-v1.0.zip` 适用于任意 XRING O1 设备与任意容器发行版。
- **新 Mesa 基线 `main@1d45bee2`**：`kbase-20261208` 的 12 个补丁已有 9 个合入上游，新基线仅需 3 个 MIT 补丁；离屏 Zink `glmark2-es2-wayland` **3,082 → 10,685（+246.7%，3.47×）**，`vkmark` +3.2%；PanVK 与 Native Panfrost 安装于独立前缀 `/opt/u2604-panvk` 与 `/opt/u2604-panfrost-exp`。
- **Droidspaces v7.6.0 兼容**：`u2604-v760-host-preflight.sh` / `u2604-v760-preflight.sh` 只读预检、`u2604-v760-compat-migrate.sh` 幂等迁移（保持 `unprivileged=0`、修复 `bind_mounts` / 占位符、提示 PulseAudio 模块锁）；上游 Issue #438 的 `rootfs_jail.sh` 导入失败可走 `create-ubuntu2604.sh` 或 CLI 手动导入；`idmapped_binds` 为第 36 项可选探测（LKM 路线显示 0 正常）。
- **Electron / Xwayland 加固**：`u2604-electron-run` 为 Electron 注入纯 ANGLE → Vulkan → PanVK（`U2604_ELECTRON_SAFE=1`、`--print-command`、`.desktop` 包装/回滚）；`u2604-gpu-diag` 生成只读脱敏诊断包并新增 `--tips` 调试速查、文件 capabilities / `LD_LIBRARY_PATH` 风险检查；`xwayland-kbase` 加固补丁修复 `CloseScreen` 清理与 AFBC pitch 越界，默认 copy 路径（`XWL_KBASE_NO_FLIP=1`），`XWL_KBASE_ALLOW_FLIP=1` 可切回 flip。
- **完整桌面与外设链路**：120 Hz GNOME 50 + `mutter-anland`、磁吸键盘 Fn/Fx 与 F4 截屏、T19-FS 全屏触控板独占与三指手势、T20 PipeWire 48 kHz 低延迟、T22 熄屏 1 s 内降频（GPU 封顶 441.6 MHz）、外接 DP 高刷与内置屏解锁指南、T26 平板本地编 `.ko` 与外设直通、T28 国内源/公共 DNS 预设。

## 快速上手

**第 1 步 · 选内核路线 + 安装客户端 App**

- **路线 A（推荐，锁 BL / 零分区刷写）**：在 KernelSU 安装姊妹仓库 [`PECABOO/XringO1-Droidspaces-LKM`](https://github.com/PECABOO/XringO1-Droidspaces-LKM) 的 [`v1.3.2-antibrick`](https://github.com/PECABOO/XringO1-Droidspaces-LKM/releases/tag/v1.3.2-antibrick)（增强档，真 `USER_NS`/`bwrap`，`droidspaces check` 36/36），详见 [`docs/no-flash-boot-lkm-guide.md`](docs/no-flash-boot-lkm-guide.md)。
- **路线 B（已解锁 BL）**：从 [`v1.2.1` Release](https://github.com/PECABOO/Droidspaces-Xring-O1/releases/tag/v1.2.1) 下载 `boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img`，备份原厂 `boot_b` 并校验 SHA256 后刷入；`init_boot` 的 KernelSU LKM 保持不动。
- 安装 **Droidspaces App v7.4.0+**（兼容 v7.6.0）与 **Anland 5.19 兼容版** `anland-consumer-compat-5.19.apk`，并将 `com.droidspaces.app` / `com.anland.consumer` 加入 HyperOS 电池白名单。

```bash
# 路线 B：先备份原厂 boot_b（回滚唯一救命稻草）
adb shell su -c 'dd if=/dev/block/by-name/boot_b of=/sdcard/boot_b.stock.img' && adb pull /sdcard/boot_b.stock.img
# 校验镜像 SHA256（期望 b816785a...9157e），再按槽位刷入 boot / boot_b
sha256sum boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img
fastboot flash boot boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img && fastboot reboot
uname -r   # 期望：6.18.21-android17-5-g284297031c53-abogki553682993-4k
```

**第 2 步 · 安装宿主模块并导入容器**

- **全新安装**：完整基线 rootfs 镜像继续沿用 **`v1.2.6`** Release（不重打包 rootfs）：从其 Release 下载全量基线 rootfs 镜像、`container.config.template` 与 `SHA256SUMS` 并校验；再从 [`v1.2.9` Release](https://github.com/PECABOO/Droidspaces-Xring-O1/releases/tag/v1.2.9) 下载最新宿主模块 `u2604-host-oneclick-1.2.9.zip`（含 `u2604-vencd` 硬件编码桥、T17 memcg 软护栏与更新后的 `u2604-host-gate.sh`/`customize.sh`/`service.sh`）与容器升级包 `u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.9.tar.xz`，在 KernelSU 安装宿主模块并重启（仓库 `module.prop` 为 `v1.2.9` / `versionCode=1290`），再按下面“已有版本用户”步骤在容器内运行 `u2604-upgrade-to-v129.sh --apply`。
- **已有 `v1.1.0` / `v1.2.0` / `v1.2.1` / `v1.2.2` / `v1.2.3` / `v1.2.4` / `v1.2.5` / `v1.2.6` / `v1.2.7` / `v1.2.8` 用户**：解压 `u2604-upgrade-v1.1.0-v1.2.8-to-v1.2.9.tar.xz` 后运行 `sudo bash u2604-upgrade-to-v129.sh --dry-run` / `--apply` 即可就地无损升级（不重下 rootfs、不刷分区；原子更新 `u2604_drv_video.so`、双路径 `libu2604_dri_render.so`、`/usr/bin/Xwayland`、`u2604-obs`/`obs` 与全部 Native Panfrost 默认路由脚本；安全将 `etc/ubuntu2604-desktop.conf` 从 `GPU_STACK=panvk` 迁移到 `panfrost` 并保留用户 `DESKTOP_SESSION`，`--rollback` 逐字节还原；完整步骤见 [`container/upgrade/README-UPGRADE.md`](container/upgrade/README-UPGRADE.md)）。只想修复随机重启的用户也可单独安装通用的 `xring-o1-ftun-fix-ksu-v1.0.zip`（KernelSU 模块）。
- 用 Droidspaces App **Import rootfs** 导入 `v1.2.6` Release 的全量基线 rootfs 镜像（**务必在导入界面手动把 Sparse Image 大小从默认 `8 GB` 调大到 ≥ 16 GB，推荐 `64 GB`**——解压后约 ~9.7 GiB，默认 8 GB 会报 `tar: write error: No space left on device`；稀疏镜像按实际写入占用），再应用 `container.config.template`（保持 `unprivileged=0`，并写入 `memory_limit=8589934592`）；手动 CLI 导入与脱敏清单见 [`docs/README-IMPORT.md`](docs/README-IMPORT.md)。

```bash
sha256sum -c SHA256SUMS
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-host-preflight.sh'
```

**第 3 步 · 启动桌面并进行预检/优化**

在 Droidspaces App 启动 `ubuntu2604`，打开 Anland App 即可进入 **120 Hz GNOME 50 + Native Panfrost GL 4.6** 默认桌面（`GPU_STACK=panfrost`；如遇竖屏或应用兼容问题，可在容器内执行 `sudo u2604-gpu-stack panvk` 切回 PanVK+Zink，或 `u2604-gpu-stack panvk` 后重启桌面会话）。

```bash
droidspaces --name=ubuntu2604 run -- u2604-gpu-stack status
droidspaces --name=ubuntu2604 run -- sh /usr/local/bin/u2604-v760-preflight.sh
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-compat-migrate.sh --dry-run'   # 升级 v7.6.0 时
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-compat-migrate.sh --apply'
droidspaces --name=ubuntu2604 run -- sudo /usr/local/bin/u2604-perf-profile.sh --label before --sample-sec 10
droidspaces --name=ubuntu2604 run -- sudo /usr/local/bin/u2604-perf-trim.sh --dry-run
droidspaces --name=ubuntu2604 run -- sudo /usr/local/bin/u2604-perf-trim.sh --apply --restart-desktop
droidspaces --name=ubuntu2604 run -- runuser -u ubuntu -- u2604-electron-run --print-command /path/to/app
droidspaces --name=ubuntu2604 run -- u2604-gpu-diag -o /tmp/u2604-gpu-diag.tar.gz
droidspaces --name=ubuntu2604 run -- u2604-gpu-diag --tips
su -c 'sh /data/adb/u2604-mali-host/u2604-fps-lock.sh status'
```

## 复现与回滚

完整步骤见 [`kernel/README.md`](kernel/README.md)、[`host/README.md`](host/README.md)、[`container/README.md`](container/README.md) 与 [`repro/README.md`](repro/README.md)；关键命令如下：

```bash
# 内核（解锁 BL 路线；应用 kABI 补丁后跑 CI，再过 CRC/BTF/config 闸门）
git clone https://github.com/shu0011/dijun-kernel-ci && cd dijun-kernel-ci && git checkout 298abc34
git apply /path/to/repo/kernel/patches/001.GKI-6.12-or-above-fix_sysvipc_kabi.patch
python3 /path/to/repo/kernel/verify-kernel-artifact.py ci-out/noksu-ds/out --variant noksu-ds --stock-dir stock
/path/to/repo/kernel/repack-boot.sh --stock boot_b.stock.img --kernel ci-out/noksu-ds/out/Image --out new-boot.img \
  --expect-sha256 721e206940f962c3cb9c04dacd06100943801462251be8da62618ee315f8bb39
# 宿主与容器从源码安装（stage 目录准备见 host/README.md 与 docs/README-IMPORT.md）
sh host/install-droidspaces.sh --stage /data/local/tmp/ds-install --anland-apk /data/local/tmp/ds-install/anland-consumer-compat-5.19.apk
sh host/create-ubuntu2604.sh --stage /data/local/tmp/ds-u2604-stage --name ubuntu2604 --size-gb 64
droidspaces -n ubuntu2604 run -- bash /opt/mb-sock/setup-mali-stack.sh --stage /opt/mb-sock
droidspaces -n ubuntu2604 run -- bash /opt/mb-sock/setup-wine-dxvk.sh --stage /opt/mb-sock
HODLL=wowbox64.dll wine-mali 'Z:\tmp\dxvk_probe_x86.exe'   # 32-bit D3D11 硬件探针
wine64-box 'Z:\tmp\dxvk_probe_x64.exe'                      # 64-bit D3D11 硬件探针
sudo bash container/steam/deploy-steam-installer.sh && u2604-install-steam
bash repro/dmabuf-test/run.sh && python3 repro/panvk/kbase-ioctl-fix.py <so> --check
# 回滚内核（路线 B）：fastboot flash boot_b boot_b.stock.img && fastboot reboot
```

## 仓库结构索引

```text
.
├── README.md / README.en.md        # 中文主文档 / English mirror
├── LICENSES.md / ACKNOWLEDGEMENTS.md / DISCLAIMER.md / LICENSE
├── kernel/                         # 解锁 BL 直刷内核：kABI 补丁、CRC 闸门、重打包
├── host/                           # 宿主安装、容器创建、快照、KSU 模块 v1.2.9、v7.6 兼容
├── container/                      # GPU/Mesa、mutter-anland、xwayland、键鼠、功耗、perf-trim、Wine、Steam
├── docs/                           # 论证/报告、导入指南、LKM 指南、已知问题、维护指南、guides/
├── repro/                          # dma-buf 与 PanVK 复现实验
└── scripts/verify-repo.sh          # PC 侧 5 项离线门禁（shellcheck / 链接 / 空白 / 隐私 / patch）
```

| 文档 | 用途 |
|---|---|
| [`docs/README-IMPORT.md`](docs/README-IMPORT.md) | rootfs 一键/CLI 导入、默认凭据、脱敏与许可 |
| [`docs/no-flash-boot-lkm-guide.md`](docs/no-flash-boot-lkm-guide.md) | 免刷 `boot` LKM 双档对比、SHA-256 与运维 |
| [`docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.md`](docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.md) | Electron / v7.6.0 / kg5-kg6 / 宿主门控排障（[EN](docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.en.md)） |
| [`docs/MAINTAINER-GUIDE.md`](docs/MAINTAINER-GUIDE.md) | 维护者接手：双仓地图、红线、构建与路线图 |
| [`docs/README.md`](docs/README.md) | 技术文档总索引与上游 commit 对照 |
| [`container/perf-trim/README.md`](container/perf-trim/README.md) · [`container/panvk/README.md`](container/panvk/README.md) · [`container/xwayland/README.md`](container/xwayland/README.md) | 性能裁剪 / Mesa 新基线 / Xwayland 加固 |
| [`docs/guides/EXTERNAL-DP-DISPLAY-GUIDE.md`](docs/guides/EXTERNAL-DP-DISPLAY-GUIDE.md) · [`container/tablet-ux/README.md`](container/tablet-ux/README.md) | 外接 DP 高刷时序、内置屏解锁属性与 `u2604-fps-lock.sh`；平板 UX 润色脚本与回滚 |

## 致谢

本项目完全建立在以下公开工作之上；仅参考思路或接口的未声明许可仓库未复制其代码，完整清单与许可对照见 [`ACKNOWLEDGEMENTS.md`](ACKNOWLEDGEMENTS.md) 与 [`LICENSES.md`](LICENSES.md)。

| 领域 | 项目（许可） | 在本项目中的作用 |
|---|---|---|
| 容器 / 内核 | [ravindu644/Droidspaces-OSS](https://github.com/ravindu644/Droidspaces-OSS)（GPL-3.0）· [tiann/KernelSU](https://github.com/tiann/KernelSU)（GPL-2.0/3.0）· [PECABOO/XringO1-Droidspaces-LKM](https://github.com/PECABOO/XringO1-Droidspaces-LKM)（GPL-2.0，与 `@ayyy7128` 联合维护）· [Shikochin/Droidspaces-LKM](https://github.com/Shikochin/Droidspaces-LKM)（GPL-2.0）· [misaka5202/droidspaces-lkm](https://github.com/misaka5202/droidspaces-lkm)（仅 GPL-2.0 文件/思路参考）· [shu0011/dijun-kernel-ci](https://github.com/shu0011/dijun-kernel-ci)（未声明，仅参考）· [torvalds/linux](https://github.com/torvalds/linux)（GPL-2.0-only） | 运行时本体、GKI kABI 补丁、`init_boot` KernelSU、免刷 `boot` 双档 LKM、6.18 LKM 蓝本与内核上游 |
| 图形 / 桌面 | [Alhkxsj/mesa](https://github.com/Alhkxsj/mesa)（MIT）· [mesa3d/mesa](https://gitlab.freedesktop.org/mesa/mesa)（MIT）· [PECABOO/mesa-panvk-xring-o1](https://github.com/PECABOO/mesa-panvk-xring-o1)（MIT）· [eMoonT/xwayland-kbase](https://github.com/eMoonT/xwayland-kbase)（MIT）· [xorg/xserver](https://gitlab.freedesktop.org/xorg/xserver)（MIT）· [SuperTurtleDev/anland](https://github.com/SuperTurtleDev/anland)（GPL-3.0）· [GNOME/mutter](https://gitlab.gnome.org/GNOME/mutter)（GPL-2.0-or-later）· [Ubuntu](https://ubuntu.com) · [GNOME](https://www.gnome.org) · [PipeWire](https://pipewire.org) / [WirePlumber](https://pipewire.pages.freedesktop.org/wireplumber/) · [collegeming/xring-o3-droidspaces-package](https://github.com/collegeming/xring-o3-droidspaces-package)（未声明，仅引用 5.19 兼容 APK/布局） | Mesa `kbase`/PanVK/Zink、Xwayland DRI3 直通与加固、Anland 上屏、GNOME 50 桌面与 48 kHz 音频 |
| 兼容层 / 游戏 | [ptitSeb/box64](https://github.com/ptitSeb/box64)（MIT）· [doitsujin/dxvk](https://github.com/doitsujin/dxvk)（Zlib）· [AndreRH/hangover](https://github.com/AndreRH/hangover)（LGPL-2.1）· [WineHQ](https://www.winehq.org)（LGPL-2.1+）· [FEX-Emu/FEX](https://github.com/FEX-Emu/FEX)（MIT）· [osm0sis/AnyKernel3](https://github.com/osm0sis/AnyKernel3)（见上游）· MaliBridge（O3 包，历史可选） | 三架构 Wine/D3D11、Box64 v0.4.5、Steam 兼容层与 legacy 打包模板 |
| XRING O1 生态调研 / 借鉴 | [zhentouzz/Xring-144Hz-Unlock](https://github.com/zhentouzz/Xring-144Hz-Unlock)（MIT）· [liang1228/Midex](https://github.com/liang1228/Midex)（MIT）· [liang1228/UniXNU-xring-o1-common](https://github.com/liang1228/UniXNU-xring-o1-common)（BSD-2-Clause-Patent）· [UniOHOS/gki-sdk](https://github.com/UniOHOS/gki-sdk)（MIT，含 Apache-2.0 脚本）· [Hi-Jiajun/xiaomi-dijun-devicetree](https://github.com/Hi-Jiajun/xiaomi-dijun-devicetree)（GPL-2.0-only，脚本 MIT）· [nasister/MaliShim](https://github.com/nasister/MaliShim)（无许可，仅思路）· [MrClone22/PanVK-Mali](https://github.com/MrClone22/PanVK-Mali)（无许可，仅排障参考）· [JimVulkan/mali-panvk](https://github.com/JimVulkan/mali-panvk)（MIT）· [LyraVoid/FinaSU](https://github.com/LyraVoid/FinaSU)（GPL-3.0）· [YaLTeR/niri](https://github.com/YaLTeR/niri) / [Supreeeme/xwayland-satellite](https://github.com/Supreeeme/xwayland-satellite) / [Smithay/Smithay](https://github.com/Smithay/Smithay)（GPL-3.0 / MPL-2.0 / MIT） | 高刷/EDID/HWC watchdog、外接桌面/触控板、XRING O1 GPU/热/OPP/DPU 设备树、GKI 6.18 ELF/kCFI/CRC 门禁、Mali-G925 几何/排障洞察与 legacy `niri-anland` |
| 小米平板 Linux 社区 | [Huabin1010/dagu-mainline-linux](https://github.com/Huabin1010/dagu-mainline-linux)（GPL-2.0）· [yzddmr6/xiaomipad-6pro-mainline](https://github.com/yzddmr6/xiaomipad-6pro-mainline)（MIT）· [yzddmr6/xiaomipad-8pro-mainline](https://github.com/yzddmr6/xiaomipad-8pro-mainline)（MIT）· [yzddmr6/linux-sm8750](https://github.com/yzddmr6/linux-sm8750)（GPL-2.0）· [map220v/sm8550-mainline](https://github.com/map220v/sm8550-mainline) / [map220v/sm8150-mainline](https://github.com/map220v/sm8150-mainline)（GPL-2.0） | Pad 5/6/6S Pro/7/8 Pro 灰阶字体、Chromium、触控板 udev/OSK 与 Nanosic 键盘/触控板事实参考；完整清单见 [`ACKNOWLEDGEMENTS.md`](ACKNOWLEDGEMENTS.md) |

> 说明：[`lfdevs/termux-va`](https://github.com/lfdevs/termux-va)（GPL-3.0）已在 Wave B 实测评估但**未采用**，当前不随仓分发或启用。

## 许可

- 本仓库原创代码、脚本与文档：**MIT + NO CLAUDE License（MITNC-1.0，`LicenseRef-MITNC-1.0`）**——基于 MIT 的 source-available 许可，排除 Anthropic / Claude 及其关联方；完整条款见 [`LICENSE`](LICENSE)。
- 第三方补丁与 copyleft 衍生组件保留各自上游许可：内核补丁（sysvipc kABI 补丁）`GPL-3.0-only`、mutter 补丁 `GPL-2.0-or-later`、Mesa/Xwayland 补丁 `MIT`、`host/frametime-observer/**` 与 `container/gnome-extensions/**` `GPL-3.0`（GNOME Shell JS 扩展导入 GNOME Shell 内部 GPL-2.0+ 模块/API，保留 GPL 兼容性）、xwayland-satellite 相关 `MPL-2.0`；逐路径对照见 [`LICENSES.md`](LICENSES.md)。
- 完整免责条款见 [`DISCLAIMER.md`](DISCLAIMER.md)。欢迎 Issue/PR；反馈请附 `uname -r`、`droidspaces version` 与 `kernel/verify-kernel-artifact.py` 输出。
