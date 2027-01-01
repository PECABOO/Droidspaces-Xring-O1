# Droidspaces-Xring-O1 项目维护者接手文档（公开通用版 · 未解锁 BL 约束）

> **适用对象**：准备接手维护、二次开发或适配新机型/新内核的社区开发者。
> **基准快照**：2026-12-25（`v1.2.5` 起；含 v1.2.1/v1.2.2/v1.2.3/v1.2.4 增量：`u2604-host-gate`、`u2604-perf-trim`、Mesa `main@1d45bee2` 3 补丁、Droidspaces v7.6.0 兼容、`u2604-electron-run`、Xwayland 加固、`ftun.ko` 双层防护、v1.2.3 安全/输入桥接修复、v1.2.4 显示卡死加固/自愈/重连修复与 v1.2.5 T57–T62 120 Hz 调度/内存优化 + `kbd-grabd` `uid 1000` 热修）。
> **说明**：本文档仅包含客观技术架构、已验证的工程事实、构建测试命令、安全规范与开放待办事项，不含任何私人环境路径、设备序列号或个人工具工作流约定。

> [!CAUTION]
> **核心前提假设：默认接手者设备未解锁 Bootloader（BL），且严禁修改任何系统/启动分区**
>
> 1. **严禁刷写或修改任何分区**：包括但不限于 `boot`、`init_boot`、`vendor_boot`、`vbmeta`、`system`、`vendor`、`product`、`system_dlkm`、`vendor_dlkm`、`odm` 等。在未解锁 BL（AVB / `dm-verity` 开启）的设备上，任何对上述分区的刷写或改写都会触发校验失败，导致无法开机或直接变砖。
> 2. **全部改动限定在 `/data`、容器 `rootfs.img` 与运行时动态加载内核模块（LKM）内**：内核能力仅通过原厂内核上的运行时 `insmod`（`XringO1-Droidspaces-LKM`）提供；所有宿主守护、性能裁剪与容器图形/音频/输入栈均运行在用户态数据区与容器镜像内，不动任何只读系统分区，卸载/重启即可恢复原厂状态。
> 3. **仓库中的直刷 `boot.img` 与 `kernel/` 仅作历史参考**：仅适用于已解锁 BL 的设备，**未解锁 BL 维护者绝对不要刷入**。

---

## 1. 双仓库总览与当前基线

本项目由两个职责解耦的公开 GitHub 仓库组成：

| 仓库 | 地址 | 定位 | 当前 `main` | 最新 Release | 许可 |
|---|---|---|---|---|---|
| **主仓（系统/桌面/宿主工具）** | `https://github.com/PECABOO/Droidspaces-Xring-O1` | Ubuntu 26.04 ARM64 GNOME 50 桌面容器、Mesa/XWayland 图形栈、宿主守护模块、键鼠/音频/功耗/性能/外设（另保留历史 `kernel/` 供解锁机型参考） | `v1.2.5` 基线及其后修复 | [`v1.2.5`](https://github.com/PECABOO/Droidspaces-Xring-O1/releases/tag/v1.2.5)：`u2604-host-oneclick-1.2.5.zip` + `u2604-upgrade-v1.1.0-v1.2.4-to-v1.2.5.tar.xz`；全量 rootfs 在 [`v1.2.1`](https://github.com/PECABOO/Droidspaces-Xring-O1/releases/tag/v1.2.1) | 整体 MIT + NO CLAUDE License（MITNC-1.0，`LicenseRef-MITNC-1.0`，基于 MIT 的 source-available 许可，排除 Anthropic / Claude 及其关联方）；第三方补丁与 copyleft 衍生组件按上游 MIT / GPL-2.0-or-later / GPL-3.0，见 [`../LICENSES.md`](../LICENSES.md) |
| **内核模块仓（免刷 `boot` LKM · 锁 BL 主路线）** | `https://github.com/PECABOO/XringO1-Droidspaces-LKM` | 面向原厂 `boot` 的防砖运行时内核模块（增强档 `USER_NS` + 稳定档无 `USER_NS`）、完整 C 源码、补丁与预检工具 | `384797d` | [`v1.2.6-antibrick`](https://github.com/PECABOO/XringO1-Droidspaces-LKM/releases/tag/v1.2.6-antibrick)（6 个资产） | GPL-2.0（`src/droid_lkm/webui/` 为 MIT） |

### 1.1 主仓核心目录地图（`Droidspaces-Xring-O1`）

```text
Droidspaces-Xring-O1/
├── kernel/                       # [仅解锁 BL 历史参考，锁 BL 严禁使用] 直刷内核 kABI 补丁与打包脚本
├── host/                         # install-droidspaces / create-ubuntu2604 / rootfs-snapshot / container.config.template
│   ├── u2604-v760-{host-preflight,compat-migrate}.sh  # v7.6.0 宿主预检与幂等配置迁移
│   └── ksu-module/u2604_mali_host/  # 宿主模块 v1.2.1（u2604-host-gate、键鼠/亮度/升频/功耗）与 gpufreq-boost/
├── container/                    # panvk（main@1d45bee2 3 补丁）、mutter-anland、xwayland（v1.2.0+加固）、
│                                 # input-bridges、powersave、perf-trim、desktop-config（electron-run/gpu-diag/xring-card0）、
│                                 # steam、wine、kbuild-tools、gnome-extensions、niri-anland（legacy）
├── docs/                         # 导入指南、免刷 boot 双档指南、已知问题（中/英）、维护指南、实测报告
└── scripts/verify-repo.sh        # 全仓离线门禁脚本（5 项校验）
```

### 1.2 内核模块仓核心目录地图（`XringO1-Droidspaces-LKM`）

```text
XringO1-Droidspaces-LKM/
├── src/                          # Droidspaces-LKM（增强档，已合入 0001..0006）、droid_lkm（稳定档 + GPL-2.0 deps/）
│   ├── jinghu-adaptation/ / jinghu-optional-adaptation/  # 6.18.21 构建标志与 4 个配套模块/夹具
│   ├── build-inputs/             # g1d099/g284 参考 .config、Module.symvers 与导入白名单
│   └── tools/                    # build-userns-618.sh / build-stable-618.sh（内置 -ffile-prefix-map）
├── patches/                      # 0001..0006 六个 0-fuzz 独立补丁
├── antibrick/                    # ds-preflight（C 源码 + 80 单测）、audit-kcfi.py、WebUI、打包与 284 单测
├── docs/ / LICENSES.md / SOURCE-PROVENANCE.md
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

1. **提权环境（未解锁 BL 前提）**：无法刷写 `init_boot`/`boot`，依赖运行时临时 Root 或原厂内核上的 LKM（重启自动回到干净原厂态，不改写只读分区）。若临时 Root 下出现启动容器秒弹回 `exit code: 0`、重启后策略失效或开启 `noseccomp` 后黑屏，先排查提权方案的上下文与 seccomp 限制，而非误判 LKM/镜像故障。
2. **Droidspaces App**：推荐 `v7.4.0+`（兼容 `v7.6.0`，授予 root 权限）。`/data/local/Droidspaces/bin/droidspaces` 标签为 `u:object_r:system_data_file:s0`，须在 root/提权域调用（普通 `shell` 域返回 `126`）。
   - **v7.6.0 兼容**：容器配置必须保持 `unprivileged=0`、`bind_mounts` 无选项、`enable_pulseaudio=0`；升级前后运行 `u2604-v760-host-preflight.sh` / `u2604-v760-compat-migrate.sh --dry-run/--apply` 与容器内 `u2604-v760-preflight.sh`；Issue #438（`rootfs_jail.sh` 导入失败）走 `create-ubuntu2604.sh` 或 CLI 手动导入；`idmapped_binds` 为可选第 36 项探测（LKM 路线显示 0 正常）。
3. **Anland 客户端（硬性版本要求）**：必须使用 **`anland-consumer-compat-5.19.apk`**（`com.anland.consumer` 5.19 兼容版）。上游 `5.23` / `5.24` / `6.x` 无法由 Droidspaces 直接拉起桌面，且在 `xring_gralloc` 上触发 `stride=0`。
4. **上游 KernelSU `kg5`/`kg6` 兼容性**：上游 `tiann/KernelSU` `main`（PR #4079）将 `android17-6.18` 拆分为 `kg5`/`kg6`，未知 gen 默认回退 `kg6`（6.18.65）；当前 `6.18.21` 属于 **`kg5` 族**，严禁混用 `kg6` 或不匹配构建（详见 [`KNOWN-ISSUES-AND-TROUBLESHOOTING.md`](KNOWN-ISSUES-AND-TROUBLESHOOTING.md)）。

---

## 3. 系统架构与已攻克的核心工程陷阱

在「不动系统分区」前提下，全部解决方案落在运行时 LKM、`/data` 宿主守护与容器用户态中。

### 3.1 内核能力层（未解锁 BL 唯一可行路线：运行时 LKM）

- **增强档 `v1.2.6-antibrick`（推荐）**：5 个模块（`droidspaces_ns`、`ds_xt_addrtype`、`ds_ip6table_nat`、`ds_devtmpfs`、`ds_macvlan`），补齐真 `USER_NS`/`bwrap`（`droidspaces check` 35/35）。默认 `mode=l0`（仅安全预检后卸载），需手动触发激活（`action.sh` 或 `ds-userns-on`），重启自动回到干净原厂态。
- **稳定档 `stable-nouserns-v1.2.6`**：无 `USER_NS`，仅 15 个内核 hook（`droidspaces check` 34/35），内置 `ds-fix-container-systemd`。两档**互斥**，不可同时加载。
- **必须保留的 3 个关键内核补丁**：
  - **`0004`（kCFI 16B 桩）**：GKI 6.18 相邻函数可能仅间隔 20 字节，5 条指令（20B）的 inline hook 桩会覆盖下一函数 `-4B` 的 kCFI type hash，导致延迟约 9 秒的静默冷复位；`0004` 强制 `patch_limit(size) = size - 4` 并改用 16 字节 `bti c + adrp + add + br` 桩。
  - **`0005`（`css_rstat_flush` 防护）**：修复长跑 8–21 分钟偶发冷复位（`css_rstat_flush` 解引用 `NULL` / `CSS_RELEASED`），并修正 `ds_userns_free_cgroup_ns` 释放顺序。
  - **`0006`（`PIDFD_GET_USER_NAMESPACE` 放行）**：Ubuntu 26.04 `systemd 259` 创建各类 Directory 时调用 `ioctl(pidfd, PIDFD_GET_USER_NAMESPACE)`，原厂 `CONFIG_USER_NS=n` 返回 `EOPNOTSUPP` 导致 `233/RUNTIME_DIRECTORY`；`0006` 放行 cmd 9，实现无 drop-in 冷启 `systemctl --failed=0`。
- **上游来源**：`Droidspaces-LKM` 源自 `Shikochin/Droidspaces-LKM@8c14b35c`（GPL-2.0），`droid_lkm` 源自 `Dere3046/_patchHarmony@7af2f616`（GPL-2.0），均经 6.18.21 移植。另参考 `misaka5202/droidspaces-lkm` 的 LKM 模块思路（其未覆盖 6.18 且许可需逐文件核对，未复制未授权代码）。
- **关于主仓 `kernel/` 与 `boot.img`**：早期已解锁 BL 的直刷 kABI 参考方案（`task_struct` 空洞补丁，2,786 符号零 CRC 漂移），在锁 BL 前提下仅作代码对照参考，绝对不可刷写。

### 3.2 图形与显示栈（纯容器用户态，不触碰 Android 系统库）

- **Mesa 基线（v1.2.7：`Alhkxsj/mesa` `main@cf5d55b6f4` + 6 个重基 MIT 补丁）**：
  - `patches-kbase-20261218/` 保留 6 个重基补丁（`0001`–`0003` 重基补丁 + `0004`–`0006` T64 clean-room 补丁；原 `0007`/`0008` 已合入上游并退休；合并 `dimensity-9300-fullstack`，同包内置 PanVK+Zink GL 4.6 与 Native Panfrost GL 4.6；桌面通过 `MESA_LOADER_DRIVER_OVERRIDE=zink` + `PANFROST_KBASE_GL_DEFAULT=zink` 默认保持 PanVK+Zink）；旧 `kbase-20261208` 12 补丁中 9 个已合入上游，保留作历史基线。真机离屏 Zink `glmark2-es2-wayland` **3,082 → 10,685（+246.7%）**，`vkmark` +3.2%。
  - 安装于独立前缀 `/opt/u2604-panvk/`（默认主力）与 `/opt/u2604-panfrost-exp/`（实验可切换），不覆盖系统 Mesa；`u2604-gpu-stack panvk|panfrost|bridge` 切换。
  - **日常默认必须是 `GPU_STACK=panvk`**：`panfrost` 在 120Hz 桌面压测中 SurfaceFlinger `missedFrames` 比 `panvk` 差 **11.2×**（67.3 vs 6.0），直连 kbase 存在低频 CSF 上下文回收 `EIO → noop → SIGSEGV`，原厂 kbase 1.30 拒绝 `KCPU_QUEUE_ENQUEUE nr_commands=2`，且竖屏 `2136×3200`（`stride=8544`）不满足 64B 对齐；`panfrost` 仅在纯 OpenGL 吞吐/较低 gnome-shell RSS 上有优势，对 Vulkan（Steam/DXVK/Chromium）无增益。
  - **已知 Android 侧现象（HyperOS `MI-SF` 刷新率投票死锁）**：Anland 前台静止几乎不出帧时 `MI-SF` 的 `setIdleFps`(→60Hz) 与 `isTpIdleScene`(→120Hz) 约 1.0 s 周期互斥切换，肉眼周期性轻度抽搐；已排除渲染错序/撕裂，`min_refresh_rate`/`is_smart_fps` 无效。不允许改 SurfaceFlinger，未来只能从用户态（Anland/mutter 微量心跳帧）缓解。相关高刷/EDID/HWC watchdog 调研参考 `zhentouzz/Xring-144Hz-Unlock`（MIT）与 `liang1228/Midex`（MIT）。
- **`mutter-anland 50.1`**：基于 Ubuntu 26.04 `mutter 50.1-0ubuntu2.5` + `anland@3e7eb52` + 7 个 `u2604-*` 源码补丁（`apt-mark hold` 锁定；发布二进制仍为真机验证的 6 补丁 `d7e7008e...`，第 7 个 `u2604-anland-partial-redraw-pacing.patch` 为 A/B 可选原型）；已审计上游 `SuperTurtleDev/anland@legacy` 的 `producers/gnome/` 与 `mutter.patch` 逐字节未变，无需跟升。补丁/重建见 [`../container/mutter-anland/README.md`](../container/mutter-anland/README.md)。
- **`xwayland-kbase v1.2.0`（`5be94cc4`）+ 加固**：隔离部署于 `/opt/u2604-xwayland-kbase/`（不覆写系统 `/usr/bin/Xwayland`），配套 `libxshmfence.so.1`，默认开启 flip、7 个 AFBC 修饰符，修复 `FenceFromFD` / Issue #5。v1.2.1 的 `patches-hardening/` 两个 MIT 补丁修复 `CloseScreen` 资源释放、AFBC `devKind` pitch 越界与 `wl_registry_bind` 空指针保护，并将默认 Present 路径改为 copy（`XWL_KBASE_NO_FLIP=1`，`XWL_KBASE_ALLOW_FLIP=1` 可显式测试 flip）。详见 [`../container/xwayland/README.md`](../container/xwayland/README.md)。

### 3.3 宿主守护、键鼠、音频与功耗（全部驻留 `/data`，零系统分区改动）

- **v1.2.1 按需门控**：宿主模块 `u2604_mali_host`（`versionCode` 现为 `1250`，必须单调递增、不得回退）默认只常驻 `u2604-host-gate.sh`。容器未运行时宿主侧只有门控本身，每 3 s 用纯 shell builtin 检查 `/data/local/Droidspaces/Pids/ubuntu2604.pid` 与 `/proc/<pid>`（稳态近 0 CPU/读流量）；容器启动 ≤3 s 内按序拉起 `anland-sock-watch.sh`、`brightness-supervisor.sh`、`touchpad-grab-supervisor.sh`、`kbd-grab-supervisor.sh`、`u2604-powersave-watch.sh` 与 gpufreq 三层链（watchdog → supervisor → boostd）；停止时连续两次确认（6–10 s 防抖）后按精确 pidfile + `/proc/<pid>/cmdline` 优雅停止。无 `pkill -f` / `killall`；`/data/adb/u2604-mali-host/always-on` 哨兵可回退旧版常驻。
- **全部宿主守护位于 `/data/adb/u2604-mali-host/`**，依赖仅限只读 `/proc`、`/sys`、`dumpsys` 与 `evdev`；4 个 aarch64 静态守护已做空转修复（无 client 时无限阻塞/短路、`poll(-1)`、`/proc` 扫描限流）。**不再捆绑**未声明许可的第三方 GPU 桥二进制或旧 `supervisor.sh`；另带只读 `u2604-v760-host-preflight.sh`。
- **关键 HyperOS 焦点陷阱（T19 / T19-FS）**：
  1. HyperOS **没有** `/system/bin/window`，焦点探测默认命令为 **`/system/bin/dumpsys window displays`**（`fork+execv+pipe+poll` 异步非阻塞，限频且硬超时）；
  2. HyperOS 会把当前聚焦小窗（`mode=freeform`）的 `oom_score_adj` 压到 `0`：
     - **`u2604-kbd-grabd`**（`require_fullscreen=0`）：全屏与聚焦小窗均接管键盘，失焦立即释放并发送 `RELEASE_ALL`；`Fn+Fx` 透传 `F1–F12`，裸按 `Fx` 仅 F4（`KEY_SYSRQ`）路由到 Ubuntu 截屏；F1/F2/F3/F5/F6 经 `HOST_KEY` 交由 HyperOS。
     - **`u2604-touchpad-grabd`**（`require_fullscreen=1`）：**严格仅全屏接管**——`screen_on=1`、`oom==0` 且 `dumpsys window displays` 确认焦点在 `com.anland.consumer` 且对应 `Task` 为 `mode=fullscreen`（忽略平行视界子 `TaskFragment`）时才 `EVIOCGRAB`；凡小窗/分屏/画中画/`oom!=0` 均释放，切走清缓存、首拍 fail-safe 不抓。
- **音频与功耗**：PipeWire 锁 48 kHz、`quantum=512`（~10.7 ms，自动重连 `anland-speaker`/`anland-mic`）；T22 熄屏/后台联动：宿主监控背光（`backlight==0`），容器 `u2604-powersave-agent` 1 s 内切 `power-saver` 并经 devfreq 钩子把 GPU 封顶至 `441.6 MHz`（`u2604-gpufreq-boostd` 三层链不会覆写该上限；`SIGHUP` 已改为 `SIG_IGN`，只认 `TERM`/`INT`），亮屏秒级恢复；`u2604-powersave-ctl on|off|status` 可手动旁路。

### 3.4 容器权限模型、性能裁剪、游戏转译与外设

- **认证模型**：`PAMName=u2604-autologin` 建立原生 `seat0` 图形会话（`Class=user`），桌面免密自动登录，终端 `sudo` 与图形 Polkit 提权恢复密码交互。**公开镜像 `v1.2.0` 默认账户 `ubuntu`、默认密码 `ubuntu`（`root` 锁定）**。非交互脚本中容器内特权命令用 `droidspaces --name=<name> run -- ...`（默认 root），普通用户用 `runuser -u ubuntu -- ...`，不要在非交互脚本里调 `runuser -u ubuntu -- sudo ...`。
- **T35 性能裁剪**（[`../container/perf-trim/README.md`](../container/perf-trim/README.md)）：`u2604-perf-profile.sh` 只读采样（PSS/RSS、空闲 CPU%、wakeups、GPU devfreq/util、systemd 单元）；`u2604-perf-trim.sh` 幂等、快照可回滚（`--dry-run`/`--apply`/`--rollback`/`--status`）。真机空闲 10 s 采样：PSS **816.16 → 451.88 MiB（-44.6%）**、空闲 CPU **89.49% → 2.50%（-97.2%）**、进程数 103 → 69，保留 Polkit/sudo、PipeWire 48 kHz、键鼠/触控板桥、亮度同步、Steam/Wine/Chromium、`/usr/bin/Xwayland`（含 `apt-mark hold`）、USB 直通、`systemd-resolved`/`networkd`、`fstrim.timer` 与 tmpfiles timer。改动均先快照到 `/var/lib/u2604-perf-trim/`，不覆盖已映射 `.so`、不重启系统。
- **Electron / Xwayland 加固**（[`../container/desktop-config/README.md`](../container/desktop-config/README.md)）：`u2604-electron-run` 给任意 Electron 可执行文件注入与系统 Chromium 一致的纯 ANGLE → Vulkan → PanVK 参数，`U2604_ELECTRON_SAFE=1` 追加 `--disable-partial-raster --disable-gpu-rasterization`，支持 `--print-command` 及带 `.u2604-bak` 的幂等 `--wrap-desktop` / `--rollback-desktop`（拒绝符号链接与 `env -S`）；`u2604-gpu-diag` 生成只读脱敏诊断包（归档 `0600`）。
- **Steam / Wine**：镜像不分发任何 Valve 闭源二进制。`u2604-install-steam` 运行时从 Valve 官方 CDN 拉取并按官方 manifest SHA-256 校验，配置 `steam-panvk`（仅对 Steam CEF 界面剥离 PanVK 并走 X11 软渲防崩溃，游戏子进程走 `u2604-hangover-11.16` → `wine-mali` → PanVK 硬件加速）；三架构 Wine 实测 ARM64/x86/x86_64 均硬件 D3D11 PASS。
- **外设与本地编驱**：`enable_hw_access=1`；`99-u2604-hide-system-volumes.rules` 隐藏宿主内部 UFS 与 loop 卷，`99-power-key.conf` / `sleep.conf.d/99-container.conf` 屏蔽 `xiaomi-hall` 磁吸盖误触发休眠；原厂串口 `usbserial.ko`/`ftdi_sio.ko` 仅从只读 `/system_dlkm/flatten/lib/modules/` 运行时 `insmod`，自编串口 `.ko` 存 `/data/adb/` 按需加载。`/opt/kbuild-6.18-g284/` 保留配置、符号表与 `u2604-build-ko`/`audit-ko.py`（1.74 GB 内核源码未打包，按指南拉取 AOSP `common-android17-6.18`）。
- **软件源与 DNS**：公开镜像默认预配中国大陆镜像源（TUNA APT / USTC Flathub / SJTUG PyPI / npmmirror）与公共 DNS（`223.5.5.5, 119.29.29.29`），海外维护者按常规方式切回官方源即可。

---

## 4. 必须遵守的安全与合规红线（未解锁 BL 适用）

1. **【最高红线】严禁刷写或修改任何系统/启动分区**：严禁向 `boot`、`init_boot`、`vendor_boot`、`vbmeta`、`system`、`vendor`、`product`、`system_dlkm`、`vendor_dlkm`、`odm` 写入；严禁对只读系统分区 `mount -o remount,rw`；严禁在未解锁 BL 设备尝试刷入历史 `boot.img` 或改写 `init_boot`；所有新增逻辑严格限制在 `/data`、容器 `rootfs.img` 与运行时 `insmod` LKM。
2. **禁止用 `cp` 直接覆盖运行中已映射的 `.so`**：会立刻 `SIGBUS`/`SIGSEGV` 崩掉桌面或进程；必须停用使用方或同目录临时文件 + `chmod` + `mv -f`（`rename(2)` 原子替换）。
3. **禁止在守护/脚本中使用 `pkill -f` 或 `killall`**：必须用 pidfile 并核验 `/proc/<pid>/cmdline` 后按精确 PID 发信号，或使用具名 `systemd` unit。
4. **禁止在任何宿主模块脚本中写入 `reboot`、`svc power reboot` 或 `setprop ctl.restart`**：防砖与防 bootloop 铁律。
5. **内核崩溃取证（只读，不改分区）**：冷复位后可读 `/data/vendor/diag/last_kmsg`；在线调试可临时 `echo 0 > /proc/sys/kernel/panic_on_oops`（纯内存 sysctl，重启复原）并配合 `dmesg -w`。
6. **开源许可与发版脱敏门禁**：
   - 严禁分发闭源或未声明许可的第三方二进制（Valve/Steam 客户端、商业桌面软件、`u2604-mali-bridge` / `/opt/mali-stack/` 等；v1.2.1 宿主模块已移除相关桥载荷）；
   - 编译内核模块必须加 `-ffile-prefix-map` 清除构建机路径；发版前对所有文本与二进制 `strings` 做路径/序列号/凭据扫描；新引入的第三方代码须在 [`../LICENSES.md`](../LICENSES.md) 登记上游与许可（当前调研参考项见该文件）；
   - GitHub Release 单文件硬上限 **2.0 GiB（`2,147,483,648` 字节）**，容器 rootfs 发版须预留余量并校对 `SHA256SUMS`。

---

## 5. 常用构建与离线验证命令

> 以下命令假设已分别克隆两个公开仓库至 `<A_REPO>`（`Droidspaces-Xring-O1`）和 `<B_REPO>`（`XringO1-Droidspaces-LKM`）。

### 5.1 主仓离线门禁与单测

```bash
# 1. 全仓 5 项离线门禁（shellcheck / Markdown 链接 / 空白与 CRLF / 隐私扫描 / patch 结构）
cd <A_REPO> && sh scripts/verify-repo.sh

# 2. v1.2.1 新增离线测试：v7.6.0 兼容夹具（迁移/预检/解析/xring-card0）与 Electron/diag 工具
sh tests/v760/run-offline-tests.sh
sh tests/test-electron-diag.sh

# 3. 宿主键鼠焦点状态机单测（338 checks）与 T15 路由单测（1,191 + 161 + 35 checks）
gcc -O2 -Wall -Wextra -Werror -Ihost/ksu-module/u2604_mali_host/persist \
  host/ksu-module/u2604_mali_host/persist/u2604-focus-test.c -o /tmp/u2604-focus-test \
  && /tmp/u2604-focus-test

# 4. 宿主模块门控/空转/息屏离线单测（T34）
sh host/ksu-module/u2604_mali_host/tests/gate-verify.sh
sh host/ksu-module/u2604_mali_host/tests/powersave-idle-verify.sh

# 5. 交叉编译宿主 4 枚守护（aarch64 静态，命令见 host/ksu-module/u2604_mali_host/README.md §4）

# 6. Wine 完善套件单测（72 checks）与功耗代理单测（36 checks）
bash container/wine/t14-polish/tests/test-t14.sh
bash container/powersave/tests/t_agent.sh
```

### 5.2 内核模块仓离线门禁与源码编译

```bash
cd <B_REPO>
# 1. 防砖预检 C 单测（80/80）与打包框架单测（裸克隆 227/227，完整产物 284/284）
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

# 键鼠抓取、功耗联动与 v7.6.0 容器预检
kbd-grab status
touchpad-grab status
u2604-powersave-ctl status
sh /usr/local/bin/u2604-v760-preflight.sh

# 性能基线与裁剪（只读采样 / 预演 / 应用 / 回滚）
sudo u2604-perf-profile.sh --label before --sample-sec 10
sudo u2604-perf-trim.sh --dry-run
sudo u2604-perf-trim.sh --apply --restart-desktop
sudo u2604-perf-trim.sh --rollback --restart-desktop

# Electron/GPU 诊断与 Steam 自检
u2604-electron-run --print-command /path/to/app
u2604-gpu-diag -o /tmp/u2604-gpu-diag.tar.gz
u2604-install-steam --check
```

---

## 6. 开放技术路线图与待跟进事项（均在不动系统分区前提下可推进）

1. **原厂内核 + `v1.2.6-antibrick` 长跑烤机验证**：短时高压压测（3,119 次 `rstat` 拦截）已 0 Oops / 0 冷复位，仍建议在 Chromium / Steam / `bwrap` / 反复休眠唤醒混合负载下完成 1–2 小时真实长跑，复核 `dmesg` 与 `/data/vendor/diag/last_kmsg`。
2. **新 OTA 内核版本的 LKM 适配**：OTA 推送新的 GKI 6.18.x 小版本时，从只读 `/sys/kernel/btf/vmlinux` 与 `uname -r` 核对 BTF/符号导入，用 `src/tools/build-userns-618.sh` + `audit-kcfi.py` 适配；可参考 MIT 的 `UniOHOS/gki-sdk` 离线 GKI 6.18 ELF/kCFI/CRC 门禁。
3. **跟踪上游图形与驱动修复**：
   - **`Alhkxsj/mesa`**：继续保持 `main@1d45bee2` + 3 补丁基线，关注 Native Panfrost 直连 kbase 的 CSF 上下文回收 `EIO → noop → SIGSEGV` 修复与 120Hz 帧调度改进，并跟踪 `kbase` 新提交是否需要继续减少补丁数量；
   - **Xwayland 加固**：跟踪 `eMoonT/xwayland-kbase` 上游与 `patches-hardening/` 是否可合入；
   - **Mali kbase 内核驱动**：观察后续 OTA 是否放开 `KCPU_QUEUE_ENQUEUE nr_commands=2`（当前 `-EINVAL` 自动降级，无副作用）。
4. **跟踪 Ubuntu 26.04 `mutter` 升级**：`mutter 50.1` 升级到更高 `50.x` 时，在 `container/mutter-anland/` 重放 5 个 `u2604-*` 补丁并复核 `apt-mark hold`。
5. **跟踪 Droidspaces 上游**：v7.6.0 兼容层（`unprivileged=0`、Issue #438、`refuse_mounted_image`、`idmapped_binds`）随上游修复收敛；已提交的 PR #432（无 render node 时镜像 card 节点）与 PR #433（seccomp 精确拦截 `mknod/mknodat`）待上游审阅合入。
6. **可选体验增强（纯用户态 / LKM 范围）**：
   - **HyperOS `MI-SF` 空闲 60Hz↔120Hz 翻转缓解**：已由 `u2604-fps-lock.sh` + `u2604-powersave-watch.sh`（仅亮屏且 Anland 前台时经可逆 SF 事务 1035 锁 120Hz，切后台/熄屏/停止立即解锁恢复 LTPO）在真机验证消除周期性抽搐；Anland/mutter 侧极低开销心跳帧可作为后续备选，高刷/EDID/热/OPP 调研参考 `zhentouzz/Xring-144Hz-Unlock`、`liang1228/Midex` 与 `liang1228/UniXNU-xring-o1-common`；
   - **稳定档 Release 重打包**：`src/tools/build-stable-618.sh` 已验证可编出零 `.rodata` 构建机路径残留的 `droid_lkm.ko`，发新小版本前在真机冒烟验证后替换预编译包；
   - **多机型与竖屏支持**：当前 `v1.2.0` 面向横屏桌面，未维护独立 Anland APK 分支；Native Panfrost 竖屏支持的核心改动点是 Anland 应用层 gralloc 线性步长 64 字节对齐（如 `2136 → 2144`、`pitch=8576`），不涉及系统分区。2027-01-02 真机复核确认竖屏 `2136×3200`（`stride=8544`，`8544 mod 64 = 32`）在 `c2`/`mutter-anland` 导入 EGL 时被 Panfrost 的 64 B clump 行距校验拒绝（`WSI pitch not properly aligned` / `Failed to import Anland buffer ... stride 8544`），桌面黑屏；Anland consumer 分配端对齐到 2144 px 后即可零拷贝通过，`panvk` 默认栈不受影响；
   - **容器内存上限参考**：实测桌面+应用峰值约 4.6 GB，建议在 `container.config` 写入 `memory_limit=8589934592`（8 GiB；Droidspaces v7.6.0 配置解析器只接受纯字节整数，`memory_limit=8G` 会被忽略并告警），由 `u2604-host-gate.sh` 在容器 cgroup 上自动写入 `memory.high=6442450944`（6 GiB 软上限，避免对 `oom_score_adj=-1000` 进程施加内存压力导致抖动；可用 `no-memcg-high` 哨兵或 `U2604_MEMCG_HIGH=0` 关闭）。

## ftun.ko 随机重启根因与双层防护（v1.2.2 起）

- **根因**：随机 `XR_AP_PANIC` 的真正来源是小米原厂 `ftun.ko` 的 `pernet_operations`：全局 `__percpu` 指针 use-after-free，并伴随多重 double-free；在多 `netns`（容器、`PrivateNetwork=yes` 的 systemd 服务）下被触发。此前归因于 `memcg rstat` 的说法已勘误。
- **Layer 1（宿主）**：`persist/u2604-ftun-guard.sh`。永久 KSU 由 `post-fs-data.sh` 在 Android 启动前安全卸载；锁 BL 临时 Root 由 `service.sh` 顶部同步运行（`--unload`，6 道安全门，BusyBox `ASH_STANDALONE=1` 验证，任一门不满足即 fail-closed `REFUSED`）。通用独立模块：`xring-o1-ftun-fix-ksu-v1.0.zip`。
- **Layer 2（容器）**：`u2604-ftun-netns-guard` systemd generator。宿主已安全卸载 `ftun.ko` 且 `/proc/net/ftun_stat` 不存在时零写入；否则临时生成 9 个 `PrivateNetwork=no` 易失 drop-in。
- **红线**：严禁在存在多个动态 `netns` 的活机上 `rmmod ftun`（热卸载会直接触发 UAF）；锁 BL 临时 Root 须在启动任何容器**之前**激活 Root。仍然遵守：默认未解锁 BL，不修改任何系统/启动分区。
- **版本**：`v1.2.1`（全量 rootfs 基线）→ `v1.2.2`（ftun 防护）→ `v1.2.3`（安全加固 + 输入桥接修复）→ `v1.2.4`（显示卡死加固 + `30-self-heal.conf` 自愈 + `refresh-display.sh` 跨 netns 修复）→ `v1.2.5`（T57–T62 120 Hz 调度/帧节奏/内存优化 + `kbd-grabd` `uid 1000` 热修 + T60 自动刷新 + 就地升级脚本 `u2604-upgrade-to-v125.sh`）；仓库 `module.prop` 为 `v1.2.5` / `versionCode=1250`。
