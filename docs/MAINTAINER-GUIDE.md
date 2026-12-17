# Droidspaces-Xring-O1 项目维护者接手文档（公开通用版 · 未解锁 BL 约束）

> **适用对象**：准备接手维护、二次开发或适配新机型/新内核的社区开发者。
>
> **基准快照**：2026-12-17
>
> **说明**：本文档仅包含客观技术架构、已验证的工程事实、构建测试命令、安全规范与开放待办事项，不含任何私人环境路径、设备序列号或个人工具工作流约定。

> [!CAUTION]
> **核心前提假设：默认接手者设备未解锁 Bootloader（BL），且严禁修改任何系统/启动分区**
>
> 1. **严禁刷写或修改任何分区**：包括但不限于 `boot`、`init_boot`、`vendor_boot`、`vbmeta`、`system`、`vendor`、`product`、`system_dlkm`、`vendor_dlkm`、`odm` 等。在未解锁 BL（AVB / `dm-verity` 开启）的设备上，任何对上述分区的刷写或改写都会触发校验失败，导致无法开机或直接变砖。
> 2. **全部改动限定在 `/data`、容器 `rootfs.img` 与运行时动态加载内核模块（LKM）内**：内核能力仅通过原厂内核上的运行时 `insmod`（`XringO1-Droidspaces-LKM`）提供；所有宿主守护与容器图形/音频/输入栈均运行在用户态数据区与容器镜像内，不动任何只读系统分区，卸载/重启即可恢复原厂状态。
> 3. **仓库中的直刷 `boot.img` 与 `kernel/` 仅作历史参考**：仅适用于已解锁 BL 的设备，**未解锁 BL 维护者绝对不要刷入**。

---

## 1. 双仓库总览与当前基线

本项目由两个职责解耦的公开 GitHub 仓库组成，源码已与各自最新正式 Release 100% 对齐：

| 仓库 | 地址 | 定位 | 当前 `main` | 最新正式 Release | 许可 |
|---|---|---|---|---|---|
| **主仓（系统/桌面/宿主工具）** | `https://github.com/PECABOO/Droidspaces-Xring-O1` | Ubuntu 26.04 ARM64 GNOME 50 桌面容器、Mesa/XWayland 图形栈、宿主守护模块、键鼠/音频/功耗/外设（另保留历史 `kernel/` 供解锁机型参考） | `4c38058` | [`v1.2.0`](https://github.com/PECABOO/Droidspaces-Xring-O1/releases/tag/v1.2.0)（7 个资产） | 整体 GPL-3.0（按目录遵循上游 MIT / GPL-2.0，见 `LICENSES.md`） |
| **内核模块仓（免刷 `boot` LKM · 锁 BL 主路线）** | `https://github.com/PECABOO/XringO1-Droidspaces-LKM` | 面向原厂 `boot` 的防砖运行时内核模块（增强档 `USER_NS` + 稳定档无 `USER_NS`）、完整 C 源码、补丁与预检工具 | `384797d` | [`v1.2.6-antibrick`](https://github.com/PECABOO/XringO1-Droidspaces-LKM/releases/tag/v1.2.6-antibrick)（6 个资产） | GPL-2.0（`src/droid_lkm/webui/` 为 MIT，见 `LICENSES.md`） |

### 1.1 主仓核心目录地图（`Droidspaces-Xring-O1`）

```text
Droidspaces-Xring-O1/
├── kernel/                       # [仅解锁 BL 历史参考，锁 BL 严禁使用] 直刷内核 kABI 补丁与打包脚本
├── host/
│   ├── ksu-module/u2604_mali_host/  # 宿主模块 v1.2.0 完整源码（键鼠守护、亮度、升频、功耗监控、串口加载，仅写 /data）
│   ├── gpufreq-boost/            # XRING O1 GPU 惰性升频守护源码（u2604-gpufreq-boostd.c）
│   ├── container.config.template # 去标识化容器配置模板（enable_hw_access=1）
│   └── u2604-rootfs-snapshot.sh  # 稀疏 rootfs.img 快照与回滚脚本
├── container/
│   ├── panvk/                    # Mesa kbase-20261208 补丁栈（12 个 MIT 补丁）、u2604-gpu-stack、panfrost-run
│   ├── mutter-anland/            # mutter-anland 50.1 的 4 个 u2604-* quilt 补丁与重编脚本
│   ├── xwayland/                 # Xwayland 包装脚本与 xwayland-kbase v1.2.0 构建说明
│   ├── input-bridges/            # 容器侧键鼠桥接 C 源码、CLI（kbd-grab / touchpad-grab）与单测
│   ├── powersave/                # 容器侧熄屏功耗联动守护、devfreq 钩子与单测
│   ├── steam/                    # 在线 ARM64 Steam 安装器 u2604-install-steam、steam-panvk、compat-hangover
│   ├── wine/                     # Wine/Hangover 完善套件 t14-polish（含 72 项测试）与 DXVK 3.2.1 / Box64 构建配方
│   ├── kbuild-tools/             # 容器本地内核模块构建与 kCFI 审计脚本（u2604-build-ko / audit-ko.py）
│   ├── desktop-config/           # PipeWire 48kHz、PAM seat0、udev/logind/sleep/fstrim/Chromium 配置
│   └── gnome-extensions/         # 自研 GNOME 50 扩展（android-brightness / clock-left / snappy-swipe）
├── docs/                         # 导入指南、免刷 boot 双档指南、外设与空间回收指南、实测报告
└── scripts/verify-repo.sh        # 全仓离线门禁脚本（5 项校验）
```

### 1.2 内核模块仓核心目录地图（`XringO1-Droidspaces-LKM`）

```text
XringO1-Droidspaces-LKM/
├── src/
│   ├── Droidspaces-LKM/          # 增强档 droidspaces_ns.ko 完整源码（已合入 0001..0006 与 DS_KCFI_OPT_OUT）
│   ├── droid_lkm/                # 稳定档 droid_lkm.ko 完整源码（附带 GPL-2.0 deps/ 与 .sdk/，可离线编译）
│   ├── jinghu-adaptation/        # 6.18.21 构建标志（build-flags.h）与适配脚本
│   ├── jinghu-optional-adaptation/  # 4 个配套模块（devtmpfs / ipv6-nat / macvlan / xt_addrtype）与测试夹具
│   ├── build-inputs/             # g1d099/g284 纯文本参考 .config、Module.symvers 与导入符号白名单
│   └── tools/                    # build-userns-618.sh / build-stable-618.sh（内置 -ffile-prefix-map）
├── patches/                      # 0001..0006 六个 0-fuzz 独立补丁（保留历史可追溯性）
├── antibrick/                    # 防砖框架：ds-preflight（C 源码 + 80 单测）、audit-kcfi.py、WebUI、打包与 284 单测
├── docs/                         # BUILD-FROM-SOURCE.md、版本说明与变更日志
├── LICENSES.md                   # 逐目录许可对照表
└── SOURCE-PROVENANCE.md          # 上游基线 commit 与补丁演进脉络
```

---

## 2. 硬件平台、内核与外部客户端基线

### 2.1 目标硬件与原厂内核特征

- **SoC / GPU**：XRING O1 / Mali-G925-Immortalis MC16 r0p1（`0x0D080300`）
- **主要验证机型**：Xiaomi Pad 7 Ultra（`jinghu`，`25032RP42C`，横屏 `3200×2136 @ 120Hz`）；LKM 同步适配同核 GKI 6.18.21 机型
- **目标原厂内核版本（运行 `uname -r` 核对）**：
  - `6.18.21-android17-5-g284297031c53-abogki553682993-4k`（实机全链路主验证目标）
  - `6.18.21-android17-5-g1d099fcb35e0-abogki538445360-4k`（支持列表与编译参考目标）
- **内核安全编译选项（极关键）**：
  - `CONFIG_CFI=y`（**非 permissive**，任意间接调用或函数前 `-4B` type hash 损坏即直接 Oops）
  - `CONFIG_SHADOW_CALL_STACK=y`、`CONFIG_ARM64_BTI=y`
  - 默认 `panic_on_oops=1`、`kernel.panic=-1`（Oops 直接触发静默冷复位）

### 2.2 必需外部应用与未解锁 BL 运行前提

1. **提权环境（未解锁 BL 前提）**：
   - 未解锁 BL 设备无法刷写 `init_boot` / `boot`，需依赖合规范围内的运行时临时 Root 环境（重启后自动失效，不改写任何只读分区）。
   - 若临时 Root 环境下出现 Droidspaces 启动容器秒弹回 `exit code: 0`、重启后策略失效或开启 `noseccomp` 后黑屏，应优先排查所用提权方案的上下文与 seccomp 限制，而非误判为 LKM 或容器镜像损坏。
   - 若设备不使用持久化 KernelSU 开机阶段，宿主守护与 LKM 可在每次获取临时 Root 后通过 `/data/adb/` 下的手动入口脚本按需拉起，全程不修改任何系统分区。
2. **Droidspaces App**：推荐 `v7.4.0+`（授予 root 权限）。
   - 注意 SELinux 上下文：`/data/local/Droidspaces/bin/droidspaces` 标签为 `u:object_r:system_data_file:s0`，须在 root/提权域（`su -c '/data/local/Droidspaces/bin/droidspaces ...'`）调用，普通 `shell` 域会返回 `126`。
3. **Anland 客户端（硬性版本要求）**：必须使用 **`anland-consumer-compat-5.19.apk`**（`com.anland.consumer` 5.19 兼容版）。上游 `5.23` / `5.24` / `6.x` 无法由 Droidspaces 直接拉起桌面，且在 XRING O1 `xring_gralloc` 上会触发 `stride=0`。
4. **上游 KernelSU 兼容性提醒（仅当环境涉及 KSU 组件时）**：上游 `tiann/KernelSU` `main` 分支（PR #4079）将 `android17-6.18` 拆分为 `kg5`/`kg6` 并在未知 gen 时回退到 `kg6`（6.18.65），而当前 `6.18.21` 属于 **`kg5` 族**，切勿混用不匹配的 `kg6` 构建。

---

## 3. 系统架构与已攻克的核心工程陷阱

接手后最容易踩坑的地方集中在以下 5 层；在「不动系统分区」的前提下，全部解决方案均落在运行时 LKM、`/data` 宿主守护与容器用户态中：

### 3.1 内核能力层（未解锁 BL 唯一可行路线：运行时 LKM）

未解锁 BL 无法重编内核，只能通过 `XringO1-Droidspaces-LKM` 在原厂内核上动态加载 `.ko`：

- **增强档 `v1.2.6-antibrick`（推荐）**：5 个模块（`droidspaces_ns`、`ds_xt_addrtype`、`ds_ip6table_nat`、`ds_devtmpfs`、`ds_macvlan`），补齐真 `USER_NS` / `bwrap`（`droidspaces check` 35/35）。默认 `mode=l0`（仅安全预检后卸载），需手动触发激活（`action.sh` 或 `ds-userns-on`），重启自动回到干净原厂态。
- **稳定档 `stable-nouserns-v1.2.6`**：无 `USER_NS`，仅 15 个内核 hook（`droidspaces check` 34/35），内置 `ds-fix-container-systemd` 兼容脚本。两档**互斥**，不可同时加载。
- **必须保留的 3 个关键内核补丁**：
  - **`0004`（kCFI 16B 桩）**：ARM64 GKI 6.18 中相邻函数可能仅间隔 20 字节，5 条指令（20B）的 inline hook 桩会覆盖下一个函数 `-4B` 处的 kCFI type hash，导致延迟约 9 秒的静默冷复位。`0004` 强制 `patch_limit(size) = size - 4` 并改用 16 字节 `bti c + adrp + add + br` 桩根治此问题。
  - **`0005`（`css_rstat_flush` 空指针/已释放防护）**：长跑 8–21 分钟偶发冷复位的根因是 cgroup 清理路径中 `css_rstat_flush` 解引用 `NULL` / `CSS_RELEASED`。`0005` 接管 `css_rstat_flush` / `css_rstat_updated` 拦截异常指针并修正 `ds_userns_free_cgroup_ns` 释放顺序。
  - **`0006`（`PIDFD_GET_USER_NAMESPACE` 放行）**：Ubuntu 26.04 的 `systemd 259` 在创建 `Runtime/State/Cache/Logs/ConfigurationDirectory` 时调用 `ioctl(pidfd, PIDFD_GET_USER_NAMESPACE)`，原厂内核 `CONFIG_USER_NS=n` 返回 `EOPNOTSUPP` 导致大量服务报 `233/RUNTIME_DIRECTORY`。`0006` 在 `ds_pidfd_ioctl` 分发掩码放行 cmd 9，实现无 drop-in 冷启 `systemctl --failed=0`。
- **上游来源**：`Droidspaces-LKM` 源自 `Shikochin/Droidspaces-LKM@8c14b35c`（GPL-2.0），`droid_lkm` 源自 `Dere3046/_patchHarmony@7af2f616`（GPL-2.0），均经 6.18.21 移植。
- **关于主仓 `kernel/` 与 `boot.img`**：那是早期已解锁 BL 的直刷 kABI 参考方案（通过 `task_struct` 空洞补丁实现 2,786 符号零 CRC 漂移），**在未解锁 BL 接手前提下仅作代码对照参考，绝对不可刷写**。

### 3.2 图形与显示栈（纯容器用户态，不触碰 Android 系统库）

- **Mesa 统一基线（`kbase-20261208` + P0 + P1）**：
  - 安装于容器 `/opt/u2604-panvk/`（默认主力）和 `/opt/u2604-panfrost-exp/`（实验可切换），通过 `u2604-gpu-stack panvk|panfrost` 切换。
  - **为什么日常默认必须是 `GPU_STACK=panvk`（而非 `panfrost`）**：
    1. 同基线 120Hz 纯桌面压测中，`panfrost` 的 SurfaceFlinger `missedFrames` 比 `panvk` 差 **11.2×**（67.3 vs 6.0），35–50 ms 与 51–100 ms 长尾分别多 **4.4×** 和 **9.6×**，层 `avgFPS` 低 13%；
    2. `panfrost` 直连 kbase 存在低频 CSF 上下文生命周期缺陷（重 GL 叠加合成时偶发 `Group became unusable` → `kbase CSF cleanup wait failed (errno=5 EIO)` → `marking context noop` → `gnome-shell` SIGSEGV），`panvk` 从未复现；
    3. 原厂 Mali kbase 1.30 内核驱动拒绝 `KCPU_QUEUE_ENQUEUE nr_commands=2`（`-EINVAL`），`panfrost` 每次导出 fence 被迫降级为双次 ioctl；**在不改内核/系统分区的前提下无法从驱动侧放开**；
    4. `panfrost` 对 Valhall 线性步长要求 64B 对齐，竖屏 `2136×3200`（`stride=8544`）会被拒（横屏 `3200×2136` `stride=12800` 正常）。
    - `panfrost` 的优势仅在于纯 OpenGL 吞吐（高 ~40%–2.1×）与较低 `gnome-shell` RSS（~618 MB vs ~1.6 GB），但对走 Vulkan 的 Steam/DXVK/Chromium 无增益。
  - **已知 Android 侧现象（HyperOS `MI-SF` 刷新率投票死锁）**：当 Anland 前台且画面静止几乎不出帧时，HyperOS `MI-SF` 的 `setIdleFps`(→60Hz) 与 `isTpIdleScene`(→120Hz) 会以 ~1.0 s 周期互斥切换（双栈均约 19–21 次/20 s），肉眼表现为周期性轻度抽搐。已排除渲染错序/撕裂，且 `min_refresh_rate` / `is_smart_fps` 无效。**由于不允许改 Android 系统分区（SurfaceFlinger），未来若要缓解只能从用户态（如 Anland/mutter 侧微量心跳帧）入手**。
- **`mutter-anland 50.1`**：
  - 基于 Ubuntu 26.04 `mutter 50.1-0ubuntu2.5` 打入 `anland@3e7eb52` 补丁 + 我方 4 个 `u2604-*` 补丁（`apt-mark hold` 锁定防止 `apt upgrade` 覆盖）。已审计上游 `SuperTurtleDev/anland@legacy`，其 `producers/gnome/` 目录与 `mutter.patch` 逐字节未变，故无需跟升。
- **`xwayland-kbase v1.2.0`（`5be94cc4`）**：
  - 隔离部署于 `/opt/u2604-xwayland-kbase/`（不覆写系统 `/usr/bin/Xwayland`），配套新版 `libxshmfence.so.1`，默认开启 flip、7 个 AFBC 修饰符生效，已修复非 raw `vkcube` 静默停滞（Issue #5 + `FenceFromFD`）。

### 3.3 宿主守护、键鼠、音频与功耗（全部驻留 `/data`，零系统分区改动）

- **所有宿主守护均位于 `/data/adb/u2604-mali-host/`**，由独立 pidfile + `/proc/<pid>/cmdline` 校验的 supervisor 管理（见 `host/ksu-module/u2604_mali_host/service.sh`），零 `pkill -f` / `killall`；对系统的依赖仅限只读 `/proc`、`/sys`、`dumpsys` 与 `evdev` 设备节点，不改 `/system` 或 `/vendor`。
- **关键 HyperOS 焦点陷阱（T19 / T19-FS）**：
  1. HyperOS **没有** `/system/bin/window`，焦点探测默认命令必须为 **`/system/bin/dumpsys window displays`**（通过 `fork+execv+pipe+poll` 异步非阻塞执行，限频且硬超时）；
  2. HyperOS 会把**当前聚焦的小窗（`mode=freeform`）的 `oom_score_adj` 也压到 `0`**。因此：
     - **`u2604-kbd-grabd`**（`require_fullscreen=0`）：全屏与聚焦小窗均接管键盘，失焦立即释放并向容器发送 `RELEASE_ALL` 防卡键；`Fn+Fx` 透传 `F1–F12`，裸按 `Fx` 中仅 F4（`KEY_SYSRQ`）路由至 Ubuntu 截屏，F1/F2/F3/F5/F6 归 HyperOS。
     - **`u2604-touchpad-grabd`**（`require_fullscreen=1`）：**严格仅全屏接管**——仅当 `screen_on=1`、`oom==0` 且 `dumpsys window displays` 同时确认焦点在 `com.anland.consumer` 且对应 `* Task{... #<id> ...}` 行为 `mode=fullscreen`（忽略 MIUI 平行视界子 `TaskFragment{mode=multi-window}`）时才 `EVIOCGRAB`。凡小窗（`mode=freeform`）、分屏、画中画或 `oom!=0` 均释放，切走即清空缓存、首拍 fail-safe 不抓，杜绝小窗锁死指针。
- **音频与功耗**：
  - PipeWire 锁 48 kHz、`quantum=512`（容器图延迟 ~10.7 ms，服务重启/休眠自动重连 `anland-speaker`/`anland-mic`）；
  - T22 熄屏功耗联动：宿主监控面板背光（`backlight==0`），容器 `u2604-powersave-agent` 1 秒内切 `power-saver` 并经 devfreq 钩子将 GPU 封顶至 `441.6 MHz`（宿主 `u2604-gpufreq-boostd` 不会覆写此上限），亮屏秒级恢复；可通过 `u2604-powersave-ctl on|off|status` 手动旁路。

### 3.4 容器权限模型、游戏转译与外设

- **认证模型**：`PAMName=u2604-autologin` 建立原生 `seat0` 图形会话（`Class=user`），桌面免密自动登录，终端 `sudo` 与图形 Polkit 提权恢复密码交互。**公开镜像 `v1.2.0` 默认账户为 `ubuntu`、默认密码为 `ubuntu`（`root` 锁定）**。
  - 在非交互脚本中执行容器内特权命令，应使用 `droidspaces --name=<name> run -- ...`（默认 root），普通用户命令用 `runuser -u ubuntu -- ...`，不要在非交互脚本里调 `runuser -u ubuntu -- sudo ...`。
- **Steam / Wine**：镜像不分发任何 Valve 闭源二进制。`u2604-install-steam` 运行时从 Valve 官方 CDN 拉取并按官方 manifest SHA-256 校验安装，同时配置 `steam-panvk`（仅对 Steam CEF 界面剥离 PanVK 并走 X11 软渲防崩溃，游戏子进程走 `u2604-hangover-11.16` → `wine-mali` → PanVK 硬件加速）。
- **外设与本地编驱**：容器配置 `enable_hw_access=1`，配置 `99-u2604-hide-system-volumes.rules` 隐藏 Dock 系统分区、`99-power-key.conf` 与 `sleep.conf.d/99-container.conf` 屏蔽 `xiaomi-hall` 磁吸盖误触发容器休眠；原厂串口 `usbserial.ko` / `ftdi_sio.ko` 仅从只读 `/system_dlkm/flatten/lib/modules/` 运行时 `insmod`，自编串口 `.ko` 存放在 `/data/adb/` 按需手动加载，均不写系统分区。`/opt/kbuild-6.18-g284/` 保留配置、符号表与 `u2604-build-ko` / `audit-ko.py`（1.74 GB 内核源码未打包进 2 GiB 以内的公开镜像，按指南拉取 AOSP `common-android17-6.18` 即可本地编驱）。
- **软件源与 DNS**：`v1.2.0` 公开镜像默认预配中国大陆镜像源（TUNA APT / USTC Flathub / SJTUG PyPI / npmmirror）与公共 DNS（`223.5.5.5, 119.29.29.29`），海外维护者或用户按常规方式切回官方源即可。

---

## 4. 必须遵守的安全与合规红线（未解锁 BL 适用）

1. **【最高红线】严禁刷写或修改任何系统/启动分区**：
   - 严禁向 `boot`、`init_boot`、`vendor_boot`、`vbmeta`、`system`、`vendor`、`product`、`system_dlkm`、`vendor_dlkm`、`odm` 写入任何内容；
   - 严禁对只读系统分区执行 `mount -o remount,rw` 或写入补丁文件；
   - 严禁在未解锁 BL 设备上尝试刷入本仓库历史 `boot.img` 或任何需要改写 `init_boot` 的持久化 Root 镜像；
   - 所有新增逻辑必须严格限制在 `/data`、容器 `rootfs.img` 和运行时 `insmod` LKM 中。
2. **禁止用 `cp` 直接覆盖运行中已映射的 `.so`**：会立刻触发 `SIGBUS`/`SIGSEGV` 崩掉桌面或进程；必须停用使用方或使用同目录临时文件 + `chmod` + `mv -f`（`rename(2)` 原子替换）。
3. **禁止在守护/脚本中使用 `pkill -f` 或 `killall`**：必须使用 pidfile 并核验 `/proc/<pid>/cmdline` 后按精确 PID 发信号，或使用具名 `systemd` unit。
4. **禁止在任何宿主机模块脚本中写入 `reboot`、`svc power reboot` 或 `setprop ctl.restart`**：防砖与防 bootloop 铁律。
5. **内核崩溃取证（只读，不改分区）**：XRING O1 发生冷复位后，可直接读取 **`/data/vendor/diag/last_kmsg`** 获取完整内核栈；在线调试 Oops 可临时设置 `echo 0 > /proc/sys/kernel/panic_on_oops`（纯内存 sysctl，重启复原）并配合 `dmesg -w`。
6. **开源许可与发版脱敏门禁**：
   - 严禁分发闭源或未声明许可的第三方二进制（如 Valve/Steam 客户端、商业桌面软件、未声明许可的 `u2604-mali-bridge` / `/opt/mali-stack/`）；
   - 编译内核模块必须加 `-ffile-prefix-map` 清除构建机本地路径，发版前对所有文本与二进制 `strings` 做路径/序列号/凭据扫描；
   - GitHub Release 单文件硬上限为 **2.0 GiB（`2,147,483,648` 字节）**，容器 rootfs 发版须预留余量并校对 `SHA256SUMS`。

---

## 5. 常用构建与离线验证命令

> 以下命令假设已分别克隆两个公开仓库至 `<A_REPO>`（`Droidspaces-Xring-O1`）和 `<B_REPO>`（`XringO1-Droidspaces-LKM`）。

### 5.1 主仓离线门禁与单测

```bash
# 1. 全仓 5 项离线门禁（shellcheck / Markdown 链接 / 空白与 CRLF / 隐私扫描 / patch 结构）
cd <A_REPO> && ./scripts/verify-repo.sh

# 2. 宿主键鼠焦点状态机单测（338 checks）与 T15 路由单测（1,191 + 161 + 35 checks）
gcc -O2 -Wall -Wextra -Werror -Ihost/ksu-module/u2604_mali_host/persist \
  host/ksu-module/u2604_mali_host/persist/u2604-focus-test.c -o /tmp/u2604-focus-test \
  && /tmp/u2604-focus-test

# 3. 交叉编译宿主 4 枚守护（aarch64 静态）
# 具体命令见 host/ksu-module/u2604_mali_host/README.md

# 4. Wine 完善套件单测（72 checks）与功耗代理单测（36 checks）
bash container/wine/t14-polish/tests/test-t14.sh
bash container/powersave/tests/t_agent.sh
```

### 5.2 内核模块仓离线门禁与源码编译

```bash
# 1. 防砖预检工具 C 单测（80/80）与打包框架单测（裸克隆 227/227，完整产物 284/284）
cd <B_REPO>
bash antibrick/ds-preflight/tests/test-preflight.sh
bash antibrick/test-antibrick.sh

# 2. 从源码编译增强档 droidspaces_ns.ko 与稳定档 5 模块（自动启用 -ffile-prefix-map）
# 详见 docs/BUILD-FROM-SOURCE.md
bash src/tools/build-userns-618.sh <KSRC> <KBUILD> <OUT_USERNS>
bash src/tools/build-stable-618.sh <KSRC> <KBUILD> <OUT_STABLE>

# 3. kCFI / BTI / 符号导入离线审计
python3 antibrick/tools/audit-kcfi.py <OUT_USERNS>/droidspaces_ns.ko
```

### 5.3 容器内常用运行态核验命令

```bash
# 图形栈状态与切换
u2604-gpu-stack status
u2604-gpu-stack panvk      # 推荐日常默认
u2604-gpu-stack panfrost   # 实验性原生 Panfrost

# 键鼠抓取与功耗联动状态
kbd-grab status
touchpad-grab status
u2604-powersave-ctl status

# Steam 在线安装器自检（不下载不写盘）
u2604-install-steam --check
```

---

## 6. 开放技术路线图与待跟进事项（均在不动系统分区前提下可推进）

所有主线功能均已闭环，后续维护可按需推进以下事项：

1. **原厂内核 + `v1.2.6-antibrick` 长跑烤机验证**：
   - 短时高压压测（3,119 次 `rstat` 拦截）已 0 Oops / 0 冷复位，仍建议在 Chromium / Steam / `bwrap` / 反复休眠唤醒混合负载下完成 1–2 小时真实长跑，复核 `dmesg` 与 `/data/vendor/diag/last_kmsg` 零异常。
2. **新 OTA 内核版本的 LKM 适配**：
   - 当官方 OTA 推送新的 GKI 6.18.x 小版本时，在不动系统分区的前提下，从设备只读提取 `/sys/kernel/btf/vmlinux` 与 `uname -r`，核对 BTF/符号导入并用 `src/tools/build-userns-618.sh` + `audit-kcfi.py` 适配新目标。
3. **跟踪上游图形与驱动修复**：
   - **`Alhkxsj/mesa`**：关注 Native Panfrost 直连 kbase 的 CSF 上下文回收 `EIO → noop → SIGSEGV` 修复及 120Hz 帧调度改进；修复后可重新评估是否切默认 `panfrost`。
   - **Mali kbase 内核驱动**：观察后续官方 OTA 内核是否放开 `KCPU_QUEUE_ENQUEUE nr_commands=2`（当前 `-EINVAL` 已自动降级无副作用）。
4. **跟踪 Ubuntu 26.04 `mutter` 升级**：
   - 当 Ubuntu 仓库将 `mutter` 从 `50.1` 升级至更高 `50.x` 时，在 `container/mutter-anland/` 上重放 4 个 `u2604-*` 补丁并复核 `apt-mark hold`。
5. **跟踪已提交的 Droidspaces 上游 PR**：
   - `ravindu644/Droidspaces-OSS` **PR #432**（无 render node 时镜像 card 节点）与 **PR #433**（seccomp 精确拦截块/字符设备 `mknod/mknodat`），均基于 `dev` 分支，待上游审阅合入。
6. **可选体验增强（纯用户态 / LKM 范围）**：
   - **HyperOS `MI-SF` 空闲 60Hz↔120Hz 翻转缓解**：在不修改 Android 系统分区的前提下，评估在 Anland/mutter 侧维持极低开销心跳帧，避免 `mAverageFrameRate=0` 触发 `setIdleFps`。
   - **稳定档 Release 重打包**：`XringO1-Droidspaces-LKM` 中 `src/tools/build-stable-618.sh` 已验证可编出零 `.rodata` 构建机路径残留的 `droid_lkm.ko`，后续如需发新小版本，可在真机冒烟验证后替换旧预编译包。
   - **多机型与竖屏支持**：当前 `v1.2.0` 面向横屏桌面场景，未维护独立的 Anland APK 分支；若其他维护者需要 Native Panfrost 竖屏支持，核心改动点为 Android 客户端（Anland 应用层）gralloc 线性步长 64 字节对齐（如 `2136 → 2144`、`pitch=8576`），不涉及系统分区改动。
   - **容器内存上限参考**：实测桌面+应用峰值约 4.6 GB，若启用 `memcg` 限制，建议配置 `memory_limit=8G` + `memory.high=6G`（避免对 `oom_score_adj=-1000` 进程施加内存压力导致抖动）。
