<a id="top"></a>

# Droidspaces on XRING O1 — GKI 6.18 kABI 安全内核 + Ubuntu 26.04 GPU 桌面 + 三架构 Wine

**[English Version / Jump to English](#english)** · **[一键导入指南 / Import Guide](docs/README-IMPORT.md)** · **[已知问题与排障 / Known Issues](docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.md)** · **[维护者接手指南 / Maintainer Guide](docs/MAINTAINER-GUIDE.md)**

> **在小米平板 7 Ultra（`jinghu`，XRING O1 SoC）上跑通 GPU 加速 Linux 桌面容器、
> 且不破坏厂商 kABI 的完整可复现方案。**
>
> 零 CRC 漂移的 GKI 6.18.21 内核（及免刷 `boot` `v1.2.6-antibrick` LKM 路线）· Droidspaces v7.4.0 · Ubuntu 26.04.1 ARM64 · Mali-G925 PanVK
> （Mesa `kbase-20261208` + `xwayland-kbase v1.2.0`）· GNOME 50 + `mutter-anland` 主线桌面 · T15/T19-FS/T20/T22/T26–T28 全链路优化 · Wine + DXVK 2.7.1 与在线 Steam 安装器。

> [!IMPORTANT]
> **⚠️ 临时 Root / 提权方案兼容提示（必看）**
>
> 若你在**锁 BL / 临时 Root** 环境下（尤其在小米平板 7 Ultra `jinghu` 机型上）遇到以下问题：点击启动容器后前端日志返回 `exit code: 0` 但按钮立刻弹回「启动」、重装正常但重启后无法启动、或必须开启 `noseccomp` 才能启动但随后出现桌面黑屏/打开应用异常——该问题通常源于**所用的临时 Root 提权方案本身**（例如提权上下文、seccomp 限制或重启后模块策略重放异常），而非本仓库镜像或 LKM 模块本体故障。
>
> 经实测，**换用以下酷安帖子中的提权方案即可正常运行**：
> 👉 **[酷安临时 Root 提权方案参考帖](https://www.coolapk.com/feed/75269099?s=NTllNjM4MWIzYjRkYWRnNmIxYWQ2NTh6a1670)**
>
> *注：该链接指向第三方社区帖子，与本项目无任何隶属或背书关系；任何提权/越狱方案均伴随系统与安全风险，请自行甄别并务必先阅读下方免责声明。*

> [!CAUTION]
> **⚠️ 重要免责与高风险警示（动手前必读）**
>
> 本项目为**非官方社区研究与实验项目**，与小米（Xiaomi）、玄戒（XRING）、Google 及任何上游项目官方无关。仓库涉及**刷写 `boot` 分区内核、动态内核模块（LKM）注入、临时 Root / KernelSU 提权、修改 SELinux 策略及替换容器图形栈**等极高风险操作，可能导致**设备永久变砖（硬砖/黑砖）、无限重启、数据永久丢失、官方保修与 OTA 失效、支付/银行/DRM/反作弊应用异常及设备安全沙箱弱化**。**严禁在主力机或未备份的重要设备上操作！一切风险与损失均由使用者自行承担**，下载、刷入或参考本仓库及外部链接的任意内容，即视为无条件接受 **[完整免责声明](#disclaimer-zh)** 与 [`DISCLAIMER.md`](DISCLAIMER.md) 的全部条款。

---

## 摘要

本仓库是小米平板 7 Ultra（`jinghu`，XRING O1 SoC，Mali-G925-Immortalis MC16 r0p1）
上**完整跑通** Droidspaces Linux 桌面容器的可复现方案。核心难点是：厂商内核缺
`CONFIG_PID_NS` / `CONFIG_IPC_NS` / `CONFIG_SYSVIPC`，而补开这些项会改变 `task_struct`
布局，导致 286 个厂商预编译模块因 CRC 不符集体拒载 → bootloop。

本方案的关键结论：**用 Droidspaces 官方的 GKI 6.12+ kABI 补丁，把那 24 字节搬进
`task_struct` 已有的空洞里，配合 `KBUILD_GENDWARFKSYMS_STABLE=1`，可以做到
2,786 个导出符号 CRC 零漂移**，同时拿到全部 namespace 支持。现有 KernelSU LKM
`init_boot` 完全不用动。

在此之上：Ubuntu 26.04 容器、O3 Mali 栈（Vulkan 1.3.278 + Zink OpenGL 4.6）、
GNOME 50 + `mutter-anland` 主线桌面（GNOME Shell 内建 Xwayland；早期
`niri-anland` 对比路线见 [§ legacy](#v100--预构建-gki-61821-kabi-安全内核原始-release-niri-anland-路线-deb)）、以及 Wine + DXVK 2.7.1
的**三种 Windows 架构**（ARM64 原生 / 32 位 x86 / 64 位 x86_64）全部实测跑通硬件 D3D11。

---

## 快速上手（简易使用教程）

> [!CAUTION]
> ## ⚠️ 刷机红线警告（务必先读）
>
> **本教程与 `boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img` 内核镜像
> 仅限「已解锁 Bootloader（BL）」的设备使用！**
>
> **未解锁 BL 的越狱 / 临时 root 设备严禁刷入本内核 —— 否则会触发 AVB 校验失败、
> 无法开机，直接变砖！**
>
> **🔑 本 `boot.img` 不含 KernelSU（`noksu` 纯净内核）—— 需要通过 `init_boot` 分区实现
> KernelSU（LKM 模式）。刷入 `boot` 分区不会影响你已经刷好的 `init_boot` KernelSU。**
>
> 刷入前请务必确认：① 设备已完成 **Bootloader 解锁**；② 已用 `fastboot boot` /
> `dd` 等方式**备份原厂 `boot` 分区镜像**；③ 机型为小米平板 7 Ultra（`jinghu`）。
> **不确定自己是否已解锁 BL 的设备，请不要执行下面第 2 步。**

零基础 6 步，全部资产**直接从 [`v1.2.0`](https://github.com/PECABOO/Droidspaces-Xring-O1/releases/tag/v1.2.0)
一个 release 下载**，无需再翻 `v1.1.0` 或 `v1.0.0`。

> [!IMPORTANT]
> **🔑 默认容器账户与密码：`ubuntu` / `ubuntu`**
>
> - **默认用户名**：`ubuntu`
> - **默认密码**：**`ubuntu`**（用于终端 `sudo` 与 GNOME 图形界面 Polkit 提权弹窗）
> - **`root` 账户与自动登录**：`root` 账户**已锁定**（请使用 `ubuntu` 配合 `sudo` 提权）；桌面已启用自动登录
> - **安全提醒**：首次登录后请立即在终端执行 `passwd` 修改默认密码！

> [!IMPORTANT]
> **⚠️ Anland 版本硬性要求（必看）**
>
> 请务必安装 **[`collegeming/xring-o3-droidspaces-package` Releases](https://github.com/collegeming/xring-o3-droidspaces-package/releases)** 中的 **`5.19` 兼容版（`anland-consumer-compat-5.19.apk`）**，切勿使用其他版本（如原版 5.24 / 5.23 / 6.x），**否则会导致 Droidspaces 无法直接启动 Anland 桌面**（原版在 XRING O1 `xring_gralloc` 上还会触发 `stride=0` 无法分配画面缓冲）。

> [!NOTE]
> **免刷 `boot` 路线（支持未解锁 BL 的临时 Root 设备，已真机闭环验证 ✅）**
>
> 不刷写 `boot` 分区即可使用本项目的 Ubuntu 26.04 容器镜像与宿主模块：请从姊妹仓库 **[`PECABOO/XringO1-Droidspaces-LKM`](https://github.com/PECABOO/XringO1-Droidspaces-LKM)**（与 `@ayyy7128` 联合维护）的 Release **[`v1.2.6-antibrick`](https://github.com/PECABOO/XringO1-Droidspaces-LKM/releases/tag/v1.2.6-antibrick)** 安装防砖 KernelSU 模块，随后**直接跳过下方第 2 步刷内核**并继续执行第 3–6 步：
>
> - **增强档 `v1.2.6-antibrick`（推荐）**：补齐真 `USER_NS` / `bwrap`（`droidspaces check` **35/35**），内置 kCFI 16B 桩、`css_rstat_flush` 防护与内核层 `PIDFD_GET_USER_NAMESPACE` 放行——**全新 Ubuntu 26.04（systemd 259）免手动修 `233` 报错开箱即用**；默认 `mode=l0` 开机仅预检，每次重启后在 KernelSU 点一次「运行」激活；
> - **稳定档 `stable-nouserns-v1.2.6`**：无 `USER_NS`、仅 15 个内核 hook、开机自动加载（`34/35`，已实证稳跑 GNOME 50 桌面）；内置 `bin/ds-fix-container-systemd`，全新 Ubuntu 26.04 容器运行一次即可解决 `233/RUNTIME_DIRECTORY`。
>
> **⚠️ 重要提醒**：走免刷 `boot` 路线时**切勿再额外刷入本项目的 `boot.img`**（锁 BL 设备刷内核会触发 AVB 校验失败直接变砖）；两档 LKM 互斥，不可同时启用。
>
> 完整双档对比、SHA-256 校验与运维命令见 **[`docs/no-flash-boot-lkm-guide.md`](docs/no-flash-boot-lkm-guide.md)** · 酷安 `@ayyy7128` 早期原帖：https://www.coolapk.com/feed/75402077?s=NjgxMTEzNTQzNmZlNDZnNmIxNmIxMTV6a1673

### 第 1 步 · 核对前提（不满足就不要往下走）

- 设备：**小米平板 7 Ultra（`jinghu`，XRING O1）**，且 **Bootloader 已解锁**。
- 已刷好 **KernelSU（LKM 模式）**，`init_boot` 里的 KSU **完全不用动**。
- 在设备上执行 `uname -r`，输出必须**逐字匹配**：

  ```text
  6.18.21-android17-5-g284297031c53-abogki553682993-4k
  ```

  内核版本不一致就**不要刷**，否则大概率开不了机。
- **先备份原厂 `boot` 分区**（变砖或想回退时唯一救命稻草）：

  ```bash
  adb shell su -c 'dd if=/dev/block/bootdevice/by-name/boot_b of=/data/local/tmp/boot_b-backup.img'
  adb pull /data/local/tmp/boot_b-backup.img .
  ```

### 第 2 步 · 刷入安全内核（⚠️ 再次强调：仅限已解锁 BL 的设备）

> [!CAUTION]
> **这一步会替换 `boot` 分区里的内核。再次强调：本 `boot.img` 仅限已解锁 Bootloader（BL）的
> 设备刷入；未解锁 BL 的越狱 / 临时 root 设备严禁刷入内核，否则会直接变砖！**
>
> **🔑 本 `boot.img` 不含 KernelSU（`noksu` 纯净内核）—— KernelSU 需要通过 `init_boot` 分区
> 以 LKM 模式实现。刷入 `boot` 分区不会影响你已经刷好的 `init_boot` KernelSU。**

1. 从 **`v1.2.0`** 下载 `boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img`
   （GKI v4 纯内核镜像，`ramdisk_size == 0`，96 MiB / 100,663,296 字节，**无需解包**），
   并核对校验和：

   ```bash
   sha256sum boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img
   # 期望：b816785aeca1d53ebdeb0f94d09d7d08b7c6bead697a80974c9885279439157e
   ```

2. **无需解包**，直接刷入 `boot` 分区（二选一）：

   ```bash
   # 方式 A：fastboot（按你的槽位选对 boot / boot_b）
   fastboot flash boot boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img
   fastboot reboot
   ```

   **方式 B**：把 `.img` 推到平板，用 **Kernel Flasher** 直接选择该 `boot.img` 刷入 `boot`
   分区并**重启**。

3. 重启后 `uname -r` 应变为 `…-abogki553682993-4k`，且 KernelSU 依旧可用
   —— **本 `boot.img` 不含 KernelSU（`noksu`），你的 KernelSU 来自 `init_boot` 分区
   （LKM 模式），刷 `boot` 分区不会影响它。**

### 第 3 步 · 安装客户端 App

- 安装 **Droidspaces App**（建议 **v7.4.0**，最低 v7.2.0+）。
- 安装 **Anland App `5.19` 兼容版**（**务必**使用 [`collegeming/xring-o3-droidspaces-package` Releases](https://github.com/collegeming/xring-o3-droidspaces-package/releases) 中的 **`anland-consumer-compat-5.19.apk`**，否则会导致 Droidspaces 无法直接启动 Anland 桌面）。

### 第 4 步 · 刷入宿主一键模块

从 **`v1.2.0`** 下载 `u2604-host-oneclick-1.2.0.zip`，在 **KernelSU 管理器**里
「模块 → 从存储安装」选中该 zip，**重启**生效。它会自动完成：

- 配置 **SELinux 规则**，让 `droidspacesd` 在 Enforcing 下正常跑；
- 磁吸键盘**全屏独占触控板**（T19-FS：仅在亮屏、非 OOM 且 Anland 处于 `mode=fullscreen` 全屏前台时抓取，小窗/分屏永不锁死指针）与 **Fn/Fx 反转 + F4 截屏**（T15）；
- **亮度 / 音量同步**（含控制中心亮度条修复）；
- **Anland 守护**、**GPU 升频**、**熄屏/后台功耗联动**（T22）及 USB 串口驱动防护（T26）。

### 第 5 步 · 一键导入容器

从 **`v1.2.0`** 下载容器 rootfs `ubuntu2604-xring-o1-panvk-public-rootfs-v1.2.0.tar.xz`（1.895 GiB，同时支持两种导入方式）：

- **App 图形界面直导（推荐）**：把 `.tar.xz` 推到平板后在 Droidspaces App 里点 **Import rootfs** —— App 自动建 64 GB 稀疏 ext4、解包并跑 `post_extract_fixes.sh`。
- **命令行导入**：按 [`docs/README-IMPORT.md`](docs/README-IMPORT.md) 的手动 CLI `xz -dc | tar` 路径操作。

详细配置勾选项（`container.config.template`）、默认账户（`ubuntu` / `ubuntu`）与健康检查见 [`docs/README-IMPORT.md`](docs/README-IMPORT.md)。

### 第 6 步 · 启动桌面

在 **Droidspaces App** 里启动容器 → 打开 **Anland App**，即可进入
**120Hz GNOME 50 + PanVK（Mesa `kbase-20261208` + `xwayland-kbase v1.2.0`）** 桌面（Mali-G925-Immortalis MC16，16 核全开）。

> [!CAUTION]
> ## ⚠️ 再次提醒（请反复确认）
>
> **严禁在未解锁 Bootloader（BL）的越狱 / 临时 root 设备上刷入本 `boot.img`
> —— 否则会直接变砖！** 本内核镜像与上述刷机流程**仅限已解锁 BL 的设备**使用。
>
> **🔑 本 `boot.img` 不含 KernelSU（`noksu` 纯净内核）—— KernelSU 需要通过 `init_boot` 分区
> 以 LKM 模式实现；刷入 `boot` 分区不会影响你已经刷好的 `init_boot` KernelSU。**
>
> 如需回滚：把第 1 步备份的原厂 `boot.img` 用 `fastboot flash boot` 刷回即可
> （`boot` / `boot_b` 按你的槽位选对）。

---

## 目标平台

| 项 | 值 |
|---|---|
| 设备 | 小米平板 7 Ultra — `jinghu` / `25032RP42C` |
| SoC | XRING O1（`ro.board.platform=O1_asic`） |
| GPU | Mali-G925-Immortalis MC16 **r0p1**，厂商 Vulkan **1.3.278**，kbase **r49p1**（CSF） |
| 系统 | Android 17（SDK 37），A/B，erofs，**4K 页** |
| 内核 | GKI **`6.18.21`** — `6.18.21-android17-5-g284297031c53-abogki553682993-4k` |
| 地址空间 | **`VA_BITS=39`**（512 GB 用户态范围）— **不要**改成 48，会 bootloop |
| DRM 节点 | **只有 `/dev/dri/card0`（226:0）**；不存在 `renderD*` |
| Root | KernelSU（`ksud 3.3.1`），模块位于 `/data/adb/modules/` |
| 内存 | 15.9 GB + 8 GB swapfile + 16 GB zram（lzo-rle） |
| 屏幕 | 3200×2136 @ 120 Hz，密度 360 |

**原样保留：** `init_boot` 里现有的 KernelSU LKM 完全不动、继续可用。
本项目只替换 `boot` 分区里的内核。

---

## 验证状态矩阵

| 组件 | 结果 | 证据 |
|---|---|---|
| **GKI 6.18.21 `noksu-ds` 内核** | ✅ **通过** | **2,786/2,786** 原厂 `vmlinux` CRC **完全一致**（**0 漂移**，`MISMATCHED = 0`）· **0** 个 C 符号 CRC 变化 · `task_struct`=**4736**、`module`=**1664**、`VA_BITS`=**39** · `droidspaces check` **10/10 `[MUST HAVE]` + 9/10 `[RECOMMENDED]` + 9/9 `[OPTIONAL]`** · **286** 个原厂模块正常加载 · 现有 KernelSU LKM 开箱即用 |
| **Droidspaces v7.4.0** | ✅ **通过** | `droidspacesd` 在 **SELinux Enforcing** 下运行（兼容 v7.2.0+） |
| **Ubuntu 26.04 ARM64 容器** | ✅ **通过** | 32 GB **稀疏** ext4 镜像，`systemd` 作为 PID 1，`system-is-running=degraded`→`running` |
| **O3 Mali GPU 栈** | ✅ **通过** | `xring-o3-mali-stack-2026.11.12-v1` + 重编的 Ubuntu 26.04 `libgbm.so.1` shim + 根 cgroup 自动重启的 `vkbridge-server` KSU 模块 → **Vulkan 1.3.278**（`Mali-G925-Immortalis`，r49p1）+ **Zink OpenGL 4.6 Core / GLES 3.2** |
| **原生 ARM64 桌面** | ✅ **通过** | 主线 **GNOME 50 + `mutter-anland` 50.1**（Ubuntu `mutter 50.1` 源码 + Anland 补丁 + 本仓库 4 个 u2604 干净源码补丁，`prepare-source.sh` + `mutter-anland-rebuild.sh` 原子部署）；早期 `niri-anland` **26.4.0** `.deb` 对比路线（`xwayland-satellite` **0.8.3** + `xwayland` **24.1.10**，`desktop-session.service` **active**）见 [§ `v1.0.0` legacy 资产](#v100--预构建-gki-61821-kabi-安全内核原始-release-niri-anland-路线-deb) |
| **Wine — ARM64 原生** | ✅ **通过** | `wine-mali` / Hangover **11.16** |
| **Wine — 32 位 x86** | ✅ **通过** | `wine-mali` + `HODLL=wowbox64.dll` + DXVK 2.7.1 **`x32`** → **D3D11 硬件加速在 `Mali-G925-Immortalis` 上通过** |
| **Wine — 64 位 x86_64** | ✅ **通过** | `wine64-box` / **Box64 v0.4.5** + 便携版 Wine **11.23** + `wineserver-box` + DXVK 2.7.1 **`x64`** → **D3D11 硬件加速在 `Mali-G925-Immortalis` 上通过**（VRAM **15327 MB**，`D3D_FEATURE_LEVEL_11_0`） |
| **原生 ARM64 Steam** | ✅ **通过** | [`container/steam/`](container/steam/) 一键在线安装（零 Valve 二进制分发）+ `steam-panvk`（X11/CEF 可见登录窗 + 官方图标）+ **Hangover 11.16 + DXVK 2.7.1 `arm64ec`**（`u2604-hangover-11.16` 兼容工具，PanVK 硬件 D3D11 真窗口 600 帧 present 全通） |
| **Anland 实时上屏** | ✅ **通过** | 打补丁的 **`anland-consumer-compat-5.19.apk`**（`stride=0 → width` 修正）以 **3200×2136 @ 120 Hz** 连接，**`pacing queue_fps=117`（`queue_fail=0`）**，零拷贝 3200×2136 DMA-BUF 导入 **`Mali-G925-Immortalis`**，`zwp_linux_dmabuf_v1 v3`，`anland-0` 上实时运行 `foot` + `waybar`（`niri-anland` 热重载
`scale 2.0`；该行证据取自早期 niri 对比路线，主线 GNOME 50 + `mutter-anland` 复用同一 Anland 呈现链路） |

图例：✅ 已在小米平板 7 Ultra 真机上端到端验证。

---

## 架构

```mermaid
flowchart TD
    subgraph ANDROID["Android 17 / XRING O1 宿主"]
        direction TB
        BOOT["boot_b<br/>GKI 6.18.21 noksu-ds<br/>VA_BITS=39 · 4K 页<br/>2786/2786 CRC 完全一致"]
        INITBOOT["init_boot<br/>KernelSU LKM（未改动）"]
        DSAPP["Droidspaces v7.3.0 APK"]
        ANLAPP["Anland 5.19 compat APK"]
        KSU["KSU 模块<br/>u2604_mali_host"]
        SUP["supervisor.sh<br/>根 cgroup · 自动重启"]
        VKB["vkbridge-server<br/>MaliBridge 宿主"]
        MALI[("/dev/mali0<br/>kbase r49p1 CSF")]
        CARD0[("/dev/dri/card0<br/>226:0")]
        DMA[("/dev/dma_heap")]
    end

    subgraph CONTAINER["Ubuntu 26.04 ARM64 容器（稀疏 ext4，systemd）"]
        direction TB
        DAEMON["droidspacesd<br/>SELinux Enforcing"]
        ICD["90-droidbridge.json<br/>绝对路径 ICD"]
        STACK["O3 Mali 栈<br/>mesa kopper + zink"]
        GBM["libgbm.so.1 shim<br/>转发 38 个符号"]
        DESKTOP["GNOME 50 · mutter-anland 50.1<br/>gnome-shell（Anland 后端）"]
        XWAY["Xwayland 24.1.10<br/>mutter 内建 + 智能包装"]
        WINE["Wine + DXVK 2.7.1<br/>arm64 · x86 · x86_64"]
    end

    BOOT --> DAEMON
    INITBOOT --> KSU
    KSU --> SUP
    SUP --> VKB
    VKB --> MALI
    DSAPP --> DAEMON
    DAEMON -->|"/run/display.sock"| DESKTOP
    ANLAPP -.->|"display.sock"| DESKTOP

    MALI --> VKB
    VKB -->|"mali.sock"| STACK
    DMA --> STACK
    CARD0 --> DESKTOP
    CARD0 --> XWAY

    ICD --> STACK
    STACK --> GBM
    GBM --> DESKTOP
    STACK --> WINE
    DESKTOP --> XWAY
    DESKTOP -->|"Anland surface"| ANLAPP

    style ANDROID fill:#1a2332,stroke:#4a90d9,color:#e8f0f8
    style CONTAINER fill:#2d2416,stroke:#d9a441,color:#f8f0e8
```

### 数据流（文字说明）

1. **`boot_b`** 承载自编译的 `noksu-ds` 内核。它的导出符号 CRC 与原厂内核逐字节相同，
   因此 `vendor_dlkm` / `system_dlkm` 里全部 286 个厂商模块都能正常加载。
2. **`init_boot`** 保留原厂 KernelSU LKM。`ksuinit` 通过 kallsyms 地址（`SHN_ABS`）绑定符号，
   完全绕过 `check_version()` —— 所以 CRC 与它无关。
3. **KSU 模块** `u2604_mali_host`（v1.1.0）在 `late_start` 阶段拉起 **5 个宿主守护进程**，
   每个都由带 pidfile 守卫的 supervisor 管理。每个 supervisor 都会把自己和子进程移入
   **根 cgroup** 且永不退出，从而同时躲过 `PR_SET_PDEATHSIG` 与 Android 的按会话 cgroup 回收。
   `anland-sock-watch.sh` 还会在每次容器重启后重新指向 Anland 显示套接字别名，
   `refresh-display.sh` 则在 HyperOS 强杀 presenter 后重新附着它。
4. **`vkbridge-server`** 通过 unix 套接字（`mali.sock`）暴露 Mali 的 Vulkan，
   该套接字位于一个 bind mount 上，容器内看到的是 `/opt/mb-sock/mali.sock`。
5. **容器内部**，`libvulkan_droidbridge.so` 由**绝对路径 ICD** 选中；Zink 跑在 `kopper`
   Mesa 构建上，`libgbm.so.1` 是重编的 shim。
6. **GNOME Shell（`mutter-anland` 50.1）** 在 `/dev/dri/card0` 上合成，并把帧交给
   `/run/display.sock` 的 Anland broker，再由 Anland consumer APK 呈现在 Android surface 上
   （早期 `niri-anland` 对比路线走的是同一条 Anland 链路）。
7. **Wine** 用三种不同方式走到 D3D11，最终都落在同一块 Mali 设备上。

---

## 仓库结构

```
.
├── README.md                              # 本文件
├── LICENSE                                # GPL-3.0
├── LICENSES.md                            # 仓内各组件许可归属速查
├── ACKNOWLEDGEMENTS.md                    # 致谢
├── DISCLAIMER.md                          # 免责声明（变砖 / 数据风险）
├── .gitignore
├── kernel/
│   ├── README.md                          # 构建开关、校验器、重打包、刷入/回滚
│   ├── dijun-ci-config.md                 # CI 内核构建改造说明（不逐行拷贝对方仓库）
│   ├── verify-kernel-artifact.py          # 离线 CRC + BTF + config 闸门
│   ├── repack-boot.sh                     # magiskboot 重打包，rm -f kernel_dtb + SHA256 往返校验
│   └── patches/
│       ├── 001.GKI-6.12-or-above-fix_sysvipc_kabi.patch
│       └── README.md                      # 补丁来源与许可
├── host/
│   ├── README.md
│   ├── install-droidspaces.sh             # Droidspaces + Anland 5.19 compat + 守护进程校验
│   ├── create-ubuntu2604.sh               # 32 GB 稀疏 ext4 Ubuntu 26.04 ARM64
│   ├── u2604-rootfs-snapshot.sh           # rootfs.img 版本化快照 / 校验 / 回滚（fast / zstd）
│   ├── container.config.template          # v1.2.0 脱敏容器配置模板（enable_hw_access=1）
│   ├── gpufreq-boost/                     # u2604-gpufreq-boostd 源码 + 容器内 CLI（supervisor 统一归口 persist/）
│   └── ksu-module/u2604_mali_host/        # 一键 KSU 模块 v1.2.0（仅源码，无 ELF / .ko）
│       ├── README.md                      # 守护进程、4 个 C 守护交叉编译命令、单测与 g284 说明
│       ├── module.prop
│       ├── customize.sh
│       ├── service.sh
│       ├── sepolicy.rule
│       ├── install-host-mali.sh
│       └── persist/                       # 10 个守护/管理脚本 + 4 个守护进程 C 源码 + 协议/策略头与单测
├── scripts/
│   └── verify-repo.sh                     # PC 侧离线门禁：shellcheck / 链接 / 空白 / 隐私 / patch 结构
├── container/
│   ├── README.md
│   ├── setup-mali-stack.sh                # O3 栈 + libgbm shim + ICD + card0 + 校验
│   ├── u2604-container-localization.sh     # nosnap 钉死 + PackageKit polkit + zh_CN/Asia-Shanghai
│   ├── u2604-apps-arm64.sh                 # 10 款 ARM64 非 Snap 应用
│   ├── gnome-extensions/                   # 自研 GNOME Shell 50 扩展（仅源码，含 README.md）
│   │   ├── android-brightness@u2604/      # 全宽 QS 亮度滑块，位于音量下方 colSpan=2
│   │   ├── clock-left@u2604/              # 顶栏时间左移避让前置挖孔
│   │   └── snappy-swipe@u2604/            # 触控板三指切换工作区手感优化
│   ├── input-bridges/                      # T15+T19 容器侧触控板/键盘桥接 C 源码、CLI、unit 与单测
│   ├── libgbm-shim/shim.c                 # 38 符号转发 shim
│   ├── mutter-anland/                      # 4 个干净源码补丁 + 重建脚本（无二进制）
│   │   ├── README.md                       # 补丁顺序、必须加 --prefix=/usr 的说明
│   │   ├── prepare-source.sh               # Ubuntu src + quilt + Anland + 4 个 u2604 补丁
│   │   ├── mutter-anland-rebuild.sh        # meson/ninja + 原子部署 + 验收
│   │   ├── u2604-anland-scroll-invert.patch
│   │   ├── u2604-touchpad-seat-wrappers.patch
│   │   ├── u2604-touchpad-bridge-client.patch
│   │   └── u2604-anland-ondemand-present.patch
│   ├── xwayland/                           # GNOME Xwayland 智能包装 + xwayland-kbase v1.2.0 包装 + 验证
│   │   ├── README.md
│   │   ├── Xwayland                        # exec -a Xwayland + NODEVICE_SELECT=1
│   │   ├── Xwayland-kbase                  # eMoonT/xwayland-kbase v1.2.0 启动包装
│   │   └── xwayland-glamor-verify.sh
│   ├── panvk/                             # kbase-20261208 12 个 MIT 补丁 + 5 个参考补丁 + u2604-gpu-stack / panvk-run / panfrost-run
│   ├── powersave/                         # T22 亮熄屏省电闭环容器守护、CLI、devfreq 钩子与单测
│   ├── kbuild-tools/                      # T26 平板本地 ARM64 模块编译（u2604-build-ko）与 kCFI 静态审计
│   ├── desktop-config/                    # 会话入口、PipeWire 48kHz、PAM、udev、Chromium、fstrim 与音量同步
│   ├── niri-anland/                       # legacy 对比路线：niri 构建脚本与会话包装
│   │   ├── build-niri-ubuntu2604.sh       # O3 补丁 + sd-notify 0.5 修正 -> 3 个 .deb
│   │   ├── config.kdl
│   │   ├── ubuntu2604-desktop-session
│   │   └── desktop-session.service
│   ├── wine/
│   │   ├── setup-wine-dxvk.sh             # Hangover + DXVK + Box64 v0.4.5 + Wine 11.23
│   │   ├── BUILD-DXVK-BOX64.md            # DXVK v3.2.1 (arm64ec / x64) 与 Box64 可复现构建指南
│   │   ├── t14-polish/                    # T14 CJK/HiDPI/音频完善包与 72 项离线测试（无 .exe）
│   │   ├── bin/wine-mali
│   │   ├── bin/wine64-box
│   │   ├── bin/wineserver-box
│   │   └── dxvk_probe.c
│   └── steam/                             # 原生 ARM64 Steam 一键安装器 + PanVK 兼容层（零闭源二进制）
│       ├── README.md                      # 安装步骤、与 Wine/PanVK 关系、公开包桌面预置指南
│       ├── u2604-install-steam            # 在线从 Valve 官方 CDN 拉取校验并一键复现完整状态
│       ├── u2604-install-steam.desktop    # 桌面一键安装入口（标准脚本图标 Icon=text-x-script）
│       ├── steam-panvk                    # 桌面启动器（X11/CEF + -nobigpicture + 剔除 UI PanVK 冲突）
│       ├── steam-panvk.desktop            # 安装后生成的 Steam 启动入口（自动提取官方 128x128 图标）
│       ├── deploy-steam-installer.sh      # 容器/镜像打包辅助：把一键安装脚本部署到系统与桌面
│       └── compat-hangover/               # Hangover 11.16 + DXVK 2.7.1 arm64ec 兼容工具模板
├── docs/
│   ├── README.md                          # 索引 + 上游 commit 对照
│   ├── README-IMPORT.md                   # 中英双语 rootfs 导入指南
│   ├── no-flash-boot-lkm-guide.md         # 中英双语免刷 boot LKM 双档指南（v1.2.6 / stable-nouserns-v1.2.6）
│   ├── guides/                            # T25/T26 实操指南（本地编译与外设直通、容器空间在线回收）
│   ├── 01-可行性报告.md … 08-桌面窗口方案定稿.md
│   ├── kernel-6.18-kabi-report.md
│   ├── userspace-architecture-report.md
│   ├── container-recovery.md              # 从零重建 ubuntu2604（64 GB 稀疏）
│   ├── assets-manifest.md
│   └── reports/                           # 已脱敏的工程 / 验收报告
└── repro/
    ├── README.md
    ├── dmabuf-test/                       # 发送端 + 接收端 + 着色器 + 脚本（无二进制）
    └── panvk/                             # kbase-ioctl-fix.py + ICD + caps（无 .so）
```

---

## 预构建产物 — GitHub Releases `v1.2.0`（Latest）+ `v1.1.0` + `v1.0.0`

二进制**不**在 git 里。刷机或安装所需的一切都挂在 release 上。

### `v1.2.0`（Latest）— Mesa `kbase-20261208` + `xwayland-kbase v1.2.0` + GNOME 50 / 键鼠 / 音频 / 功耗公开版

> **v1.2.1 增量更新与排障**：宿主模块 v1.2.1 / 增量热修复包 / 性能裁剪 / Droidspaces v7.6.0 兼容 / Electron GPU 路径与 KernelSU `kg5` vs `kg6` 防变砖提醒见 **[已知问题与排障 / Known Issues & Troubleshooting](docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.md)**。

**[⬇ 前往 Release `v1.2.0`](https://github.com/PECABOO/Droidspaces-Xring-O1/releases/tag/v1.2.0)**

> [!IMPORTANT]
> **🔑 默认容器账户与密码：`ubuntu` / `ubuntu`**
>
> - **默认用户名**：`ubuntu`
> - **默认密码**：**`ubuntu`**（用于终端 `sudo` 与 GNOME 图形界面 Polkit 提权弹窗）
> - **`root` 账户与自动登录**：`root` 账户**已锁定**（请使用 `ubuntu` 配合 `sudo` 提权）；桌面已启用自动登录
> - **安全提醒**：首次登录后请立即在终端执行 `passwd` 修改默认密码！

| 资产 | 用途 | 体积 | SHA256 |
|---|---|---|---|
| `ubuntu2604-xring-o1-panvk-public-rootfs-v1.2.0.tar.xz` | 清洗脱敏后的公开 Ubuntu 26.04.1 ARM64 rootfs（`1.895 GiB`，低于 GitHub 2 GiB 单文件上限；支持 Droidspaces App「Import rootfs」与手动 CLI `xz -dc \| tar`） | `2,034,574,904 B` | `35989be70a70922ac3ea86a1561d6b81e07de8a442ee33c68bba922fc2e3faee` |
| `u2604-host-oneclick-1.2.0.zip` | KernelSU 一键宿主模块 `v1.2.0`（`versionCode=1200`）：`anland-sock-watch`、`brightnessd`、`touchpad-grabd`（T19-FS）、`kbd-grabd`（T15+T19）、`gpufreq-boostd`、`powersave-watch`（T22）、`refresh-display.sh`、USB 串口守护（**不**附带 `u2604-mali-bridge`） | `1,868,459 B` | `df54f2f643d6d617be0da725f4ed16d3eb467ee6639efdaddda0164eb0f8f069` |
| `boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img` | **可选**预构建 kABI 安全内核 `boot.img`（同 `v1.1.0`；`noksu-ds`，VA=39，GKI v4 纯内核）— ⚠️ **仅限已解锁 BL 设备**；走 [`v1.2.6-antibrick`](https://github.com/PECABOO/XringO1-Droidspaces-LKM/releases/tag/v1.2.6-antibrick) 免刷 `boot` LKM 路线请跳过此文件 | `100,663,296 B`（96 MiB） | `b816785aeca1d53ebdeb0f94d09d7d08b7c6bead697a80974c9885279439157e` |
| `container.config.template` | 脱敏容器配置模板（`enable_hw_access=1`、`dns_servers=223.5.5.5,119.29.29.29`，`uuid` / `static_nat_ip` 留空） | `4,317 B` | `73dd568424a18476c80ac3d6937ecf2e908164b7929d244f4a7f8db310dc38e2` |
| `README-IMPORT.md` | 中英双语导入指南（含默认凭据 `ubuntu` / `ubuntu`、脱敏清单与许可归属） | `23,558 B` | `e395d360d65c6558934603d0d314d24db3d7b402d6b370ab14e1c51d86f341d4` |
| `RELEASE-NOTES-v1.2.0.md` | `v1.2.0` 相对 `v1.1.0` 双语更新说明 | `7,998 B` | `1063fb07752557ee5c482aa2c2184458ff5cce8e1321c1812d8a3b893a0ead31` |
| `SHA256SUMS` | 上述 6 个发布文件的校验清单（`sha256sum -c SHA256SUMS` 返回 6/6 `OK`） | `606 B` | `27e8eb8256b83e07e37b377acda490e2af5b245d0b535723c4140d5bb9f5aa1f` |

下载后先校验：

```bash
sha256sum -c SHA256SUMS      # 6 项全部 OK
```

**`v1.2.0` 核心更新亮点**

- **Mesa `kbase-20261208` + `xwayland-kbase v1.2.0`** — PanVK 与 Native Panfrost 统一升级至 `kbase-20261208`（P0 原生 `sync_file` 围栏实现 `0` 回退警告与 `async_ok=1`、P1 4K 快路径、Valhall v13+ `DCD_FLAGS_2` HSR，`PANVK_KBASE_WAIT_WFE` 保持 opt-in）；`xwayland-kbase v1.2.0`（`5be94cc`）默认开启 flip、7 个 AFBC 修饰符并修复 `FenceFromFD` / Issue #5。
- **键鼠、音频与功耗全链路（T15 / T19-FS / T20 / T22）** — 实体键盘 **Fn+Fx 发送 `F1..F12`**、**单按 F4 触发 Ubuntu 截屏**；`touchpad-grabd`（T19-FS）严格仅在亮屏且 Anland `mode=fullscreen` 前台时接管触控板，小窗/分屏绝不锁死指针；PipeWire 锁定 48 kHz 低延迟（`quantum=512` ≈ 10.7 ms）；熄屏/后台 1 秒内自动降频省电，唤醒 1 秒内恢复。
- **原生 `seat0` 会话、Steam 在线安装器与外设/国内源（T26–T28）** — 恢复交互式 `sudo` 与 GNOME Polkit 密码弹窗（移除 `NOPASSWD`），新增 `u2604-install-steam`（从 Valve CDN 在线拉取校验、零闭源分发）、Wine/Hangover CJK/HiDPI 完善、USB 外设/本地 kbuild 元数据与 TUNA/USTC/SJTUG/Ali 国内源，全面兼容 Droidspaces **v7.4.0** 与免刷 `boot` [`v1.2.6-antibrick`](https://github.com/PECABOO/XringO1-Droidspaces-LKM/releases/tag/v1.2.6-antibrick) LKM。

### `v1.1.0`（Previous Release）— PanVK 容器 rootfs + KSU 一键模块 + 预构建 kABI 安全内核

**[⬇ 前往 Release `v1.1.0`](https://github.com/PECABOO/Droidspaces-Xring-O1/releases/tag/v1.1.0)**

| 资产 | 用途 | 体积 | SHA256 |
|---|---|---|---|
| `u2604-host-oneclick-1.1.0.zip` | KernelSU 一键模块：5 个宿主守护进程 + `refresh-display.sh`（**不**附带 MaliBridge 二进制） | 1,037,299 B | `70821c366880e40375d271b68e4b64d0a9c4d2643de8171f8218e2edc2cc6b56` |
| `ubuntu2604-xring-o1-panvk-public-rootfs.tar.xz` | 清洗后的公开容器 rootfs — **Droidspaces App「Import rootfs」一键导入**格式 | 1,595,691,468 B | `08da79008aa10bc1e1fccd0b151d0552ac2018784f8e944200a6d217d7c53618` |
| `ubuntu2604-xring-o1-panvk-public-rootfs.tar.zst` | 同一份 rootfs，供手动 CLI 导入（解压更快） | 1,979,925,049 B | `4d4884d67745206e705927a81dc8159e793afc481ab9c8f114d6d9bf17ee2059` |
| `boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img` | **预构建 kABI 安全内核 `boot.img`（`noksu-ds`，VA=39，GKI v4 纯内核，`ramdisk_size == 0`）— 无需解包，直接 `fastboot flash boot` 或用 Kernel Flasher 刷入 `boot` 分区**；⚠️ **本 `boot.img` 不含 KernelSU（`noksu`），需要通过 `init_boot` 分区实现 KernelSU（LKM 模式），刷 `boot` 不影响已刷好的 `init_boot` KernelSU**；⚠️ **仅限已解锁 Bootloader（BL）的设备使用，越狱 / 未解锁 BL 的设备刷入会直接变砖** | 96 MiB（100,663,296 B） | `b816785aeca1d53ebdeb0f94d09d7d08b7c6bead697a80974c9885279439157e` |
| `README-IMPORT.md` | 中英双语导入指南（含脱敏清单与许可归属） | 33,307 B | `de5da15314b49773036b068b76e24969c17646686191fe15c9691fe691578bae` |
| `container.config.template` | 脱敏后的容器配置模板（`static_nat_ip` 与 `uuid` 留空） | 3,582 B | `02e362aa99faaa81eb3b3d902cbc3465bf6a90bada89b627dc0f9a7cddbf30a5` |
| `SHA256SUMS` | 上述 6 个公开文件的校验和 | 623 B | `5a4ef20d29b9059daff2d7a19b7d4672dc3073d369b0157a68d5c3117fcd4cd7` |

> [!CAUTION]
> **⚠️ `boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img` 仅限已解锁 Bootloader（BL）的
> 设备刷入；未解锁 BL 的越狱 / 临时 root 设备严禁刷入内核，否则会触发 AVB 校验失败、直接变砖！**
>
> **🔑 本 `boot.img` 不含 KernelSU（`noksu` 纯净内核）—— 需要通过 `init_boot` 分区实现 KernelSU
> （LKM 模式）；刷入 `boot` 分区不会影响你已经刷好的 `init_boot` KernelSU。**
>
> 刷机完整流程见上文 [「快速上手（简易使用教程）」](#快速上手简易使用教程)。

下载后先校验：

```bash
sha256sum -c SHA256SUMS      # 6 项全部 OK
```

**`v1.1.0` 亮点**

- **PanVK 16 核直驱开源图形栈** — rootfs 主 GPU 栈为 `GPU_STACK=panvk`（Mali-G925-Immortalis
  **MC16** 16 核全开），全程开源 Mesa / PanVK 直驱，**宿主侧不需要任何 GPU 组件**。
- **KSU 一键模块** `u2604-host-oneclick-1.1.0.zip` — 一个 zip 装齐 5 个宿主守护进程；含磁吸键盘
  **触控板 `EVIOCGRAB` 独占锁定**（仅在容器 bridge 已连接 ∧ consumer 在前台 ∧ 屏幕亮时抓取，
  否则立刻 `EVIOCREVOKE` 还给 HyperOS），以及 **`refresh-display.sh` 修复**：新的 `attached()`
  判定要求 broker 上 **≥2 条 ESTABLISHED** 连接且 consumer 进程存活，
  修掉了「consumer 被 HyperOS 强杀后仍判 already attached → 桌面无 presenter、无法自愈」。
- **控制中心亮度条修复** — 自研 GNOME Shell 扩展 `android-brightness@u2604` 以 `colSpan=2`
  全宽渲染，**紧邻音量条下方**，不再是挤在右侧的窄条。
- **Droidspaces App `.tar.xz` 一键导入** — 把 `…-public-rootfs.tar.xz` 推到平板后在 App 里点
  **Import rootfs** 即可，App 自动建 64 GB 稀疏 ext4、解包并跑 `post_extract_fixes.sh`，
  PC 侧不再需要 `zstd` / GNU `tar`。

**夜间优化补充（2026-12-07，`u2604-host-oneclick-1.1.0.zip` 原地更新）**

- **Mesa 基线已同步到最新上游** — 两条分支都做了 rebase，跑分与功能验证全部在新基线上重做：
  - **PanVK `xring-o1` → `d840285`**，基线 `Alhkxsj/mesa@main 8a8f36e`（6 个提交）。
    **`PANVK_KBASE_WAIT_WFE` 保持 opt-in**（默认关，`=1` 才启用）。
  - **Native Panfrost `xring-o1-native-panfrost` → `7e6aeeb`**，基线
    `Alhkxsj/mesa@panfrost-9300 b3f0e42`（5 个提交），含 **GL 4.6 扩展解锁**与
    **Valhall v13+ `DCD_FLAGS_2` HSR**，并合入 `main@8a8f36e` 的 KRAID 编译器与
    `1eb9b80` Wave 1 kbase 调优。
- **PanVK：WFE 等待保持 opt-in**（`d840285`，`panfrost/kbase: keep the AArch64 WFE wait opt-in`）—
  `PANVK_KBASE_WAIT_WFE` 曾默认开启。但 kbase 1.30 / MC16 CSF 上 `kbase_csf_wait()` 里的 WFE 停顿
  是由**内核完成中断**唤醒的，不是用户态 seqno 轮询，于是 250 µs 轮询窗口退化成一次
  ~19–25 µs 的睡眠，每帧都要付：vkmark headless clear 27.4k → 18.5k、cube 33.6k → 22.8k，
  纯 GPU 场景（phong/cel）只掉 ~3%。现已恢复 opt-in 默认（`PANVK_KBASE_WAIT_WFE=1` 才启用），
  rebase 后复核 `vkmark headless` 与基线持平（`−0.41%`，`clear +0.04%` / `cube −0.21%`），**零 WFE 回退**。
- **Native Panfrost：Valhall v13+ 编程 `DCD_FLAGS_2`**（`7e6aeeb`，`xring-o1: program Valhall v13+
  DCD_FLAGS_2 instead of zeroing it`）— `csf_emit_draw_state()` 过去对 IDVS `DCD2` 写死 0，
  而 `DCD_FLAGS_2` 承载 HSR 预通道控制位（`hsr_can_cull`、`hsr_update_operation`、
  `hsr_prepass_kill_operation`、`enable_varying_shading_in_pre_pass`）以及读写掩码与
  no-shader-depth/stencil-read 提示，等于**永久关掉了 HSR 层级剔除**。现按 PanVK
  `build_dcd_flags()` 的口径，从编译器已收集的 fragment 元数据（`fs.hsr.*`、`outputs_written`、
  `writes_coverage`、`can_discard`、`sidefx`）与 early-Z 判定填充。同二进制 ABBA
  （Mali-G925 MC16，Wayland 800×600）：**refract +42.4%（t=+14.80）、terrain +28.5%（t=+20.29）**，
  shadow 无变化（符合预期）；`glmark2 --validate` 与 dmesg 均无异常。`PAN_ARCH < 13` 行为不变。
- **rebase 到 `b3f0e42` 后的增量收益** — Native Panfrost `68da515 → 7e6aeeb` 同机 ABBA
  （Wayland 800×600，单场景 n=4 交错）：**`refract` 再涨 `+15.41%`（Welch `t=+7.42`，高度显著）**、
  `shadow +6.59%`、`terrain +4.96%`，三个重点场景**全部正向、零回退**；
  8 场景总分 **`2,410 → 2,476`（`+2.57%`）**。`PANFROST_KBASE_LOG_SYNC=1` 复核
  `async_ok=1 fallback_cpu_wait=0`，异步 KCPU `sync_file` 路径 100% 命中、零 CPU 阻塞回退。
- **横向对比：Native 直驱领先 Zink 转译层 `+35.05%`** — 同会话、同 Wayland、同 8 场景
  （`duration=3.0`）：**Native Panfrost `7e6aeeb` 总分 `2,476`** vs **PanVK+Zink `d840285` `1,833`**，
  **8 场景 7 胜 1 负**。差距最大的是重负载几何/光照场景 `ideas +340.9%`、`terrain +105.1%`、
  `bump +42.3%`，唯一落后项 `refract −8.10%`。这正是 Native 直驱相对 Zink 转译的结构性优势。
- **三层守护加固** — gpufreq boost 现在是 `gpufreq-boost-watchdog.sh` → `gpufreq-boost-supervisor.sh`
  → `u2604-gpufreq-boostd` 三层链：watchdog 阻塞在 `wait`（零空闲开销）负责把被 SIGKILL /
  lmkd 回收 / cgroup 拆除的 supervisor 重新拉起，检测到已有存活 supervisor 时进入 ATTACH 模式
  避免两层互相重启；supervisor 持有 `mkdir` 原子锁目录并以 1/2/4/8/16/30 s 指数退避重启子进程。
  `u2604-gpufreq-boostd` 的 `SIGHUP` 处理由「停止」改为 `SIG_IGN`（会话 / cgroup 挂断不再误杀守护），
  只认 `TERM`/`INT`。全部路径只用精确 PID 发信号，无 `pkill`/`killall`。

容器 rootfs 与一键模块的完整说明见
[`docs/README-IMPORT.md`](docs/README-IMPORT.md)（中英双语导入指南，含脱敏清单与许可归属）。

### `v1.0.0` — 预构建 GKI 6.18.21 kABI 安全内核（原始 release）+ `niri-anland` 路线 `.deb`

> **legacy / 可选历史路线**：`niri-anland` 是早期对比方案；主线桌面为
> **GNOME 50 + `mutter-anland` 50.1**（已内建于 `v1.1.0` rootfs）。下面这三个 `.deb`
> 仅作历史资产保留在 `v1.0.0`，主线用户无需下载。

**`v1.1.0` 的内核资产已改为 `boot.img` 直刷格式**（`boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img`，
GKI v4 纯内核、`ramdisk_size == 0`，无需解包）；`v1.0.0` 仍保留原 AnyKernel3 zip 与三个
`niri-anland` 路线 `.deb`：

| 资产 | 是什么 |
|---|---|
| `ak3-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.zip` | AnyKernel3 可刷内核包（`noksu-ds`，VA=39）— **仅存在于 `v1.0.0`；`v1.1.0` 已改用 `boot-…img` 直刷镜像**；⚠️ 仅限已解锁 BL 设备刷入，越狱 / 未解锁 BL 设备刷入直接变砖 |
| `niri-anland_26.4.0.anland5-1_arm64.deb` | 原生 ARM64 `niri-anland` 合成器 |
| `xwayland-satellite_0.8.3.anland5-1_arm64.deb` | Xwayland rootless satellite |
| `xwayland_24.1.10-1_arm64.deb` | 配套的 Xwayland server |

> `v1.1.0` 的 PanVK rootfs 用的是 5 补丁 `libmutter-18.so.0.0.0`（含按需呈帧
> `ANLAND_ON_DEMAND_PRESENT`）与智能包装版 `Xwayland 2:24.1.10-1`，
> 已内建在 rootfs 里，**不需要**上面这三个 `.deb`；它们是 `niri-anland` 路线的资产。

内核 `Image` SHA256（同样内嵌在 `ci-out` summary 里）：

```
721e206940f962c3cb9c04dacd06100943801462251be8da62618ee315f8bb39
```

三个 `.deb` 由 [`container/niri-anland/build-niri-ubuntu2604.sh`](container/niri-anland/build-niri-ubuntu2604.sh) 构建；
内核则是把 kABI 补丁与 [`kernel/dijun-ci-config.md`](kernel/dijun-ci-config.md) 里描述的 CI 改动
应用到 `shu0011/dijun-kernel-ci` @ `298abc34`，再跑它的 CI 得到。

---

## 复现指南

下面每一步都对应仓库里的一个脚本，没有任何「然后魔法发生了」。

### 0. 前置条件

```bash
# 宿主工具链
sudo apt install -y android-tools-adb android-tools-fastboot python3 bpftool \
                    magiskboot build-essential

# 设备：KernelSU 可用，boot_b 已备份
adb shell su -c 'dd if=/dev/block/by-name/boot_b of=/sdcard/boot_b.stock.img'
adb pull /sdcard/boot_b.stock.img
```

### 1. 构建并刷入内核 → [`kernel/README.md`](kernel/README.md)

```bash
# a) 在上游之上应用 CI 补丁
git clone https://github.com/shu0011/dijun-kernel-ci && cd dijun-kernel-ci
git checkout 298abc34
git apply /path/to/repo/kernel/patches/001.GKI-6.12-or-above-fix_sysvipc_kabi.patch
# 然后按 kernel/dijun-ci-config.md 调整你的 CI fork

# b) 运行 noksu-ds workflow，取回 ci-out/noksu-ds/out/

# c) 过闸门 —— 必须打印 FINAL GATE: PASS
python3 /path/to/repo/kernel/verify-kernel-artifact.py \
    ci-out/noksu-ds/out --variant noksu-ds --stock-dir stock

# d) 重打包 boot.img（剔除伪造的 kernel_dtb，并做往返校验）
/path/to/repo/kernel/repack-boot.sh \
    --stock boot_b.stock.img \
    --kernel ci-out/noksu-ds/out/Image \
    --out new-boot.img \
    --expect-sha256 721e206940f962c3cb9c04dacd06100943801462251be8da62618ee315f8bb39

# e) 刷入
adb reboot bootloader
fastboot flash boot_b new-boot.img
fastboot reboot
```

内核补丁与它三个决定成败的开关
（`KBUILD_GENDWARFKSYMS_STABLE=1`、`MODVERSIONS=y`、`MODULE_SCMVERSION=y`）在
[`kernel/README.md`](kernel/README.md) 里有解释。

### 2. 安装 Droidspaces + Anland → [`host/README.md`](host/README.md)

```bash
# 从 Droidspaces APK 里取出二进制与 boot 模块；Anland 请务必使用 5.19 兼容版
# （https://github.com/collegeming/xring-o3-droidspaces-package/releases -> anland-consumer-compat-5.19.apk）
STAGE=/data/local/tmp/ds-install
adb shell su -c "mkdir -p $STAGE"
adb push droidspaces-aarch64 busybox-aarch64 boot-module anland-consumer-compat-5.19.apk "$STAGE/"

adb push host/install-droidspaces.sh /data/local/tmp/
adb shell su -c 'sh /data/local/tmp/install-droidspaces.sh \
    --stage /data/local/tmp/ds-install \
    --anland-apk /data/local/tmp/ds-install/anland-consumer-compat-5.19.apk'

# 重启，让 boot 模块在正确的 SELinux 上下文里启动 droidspacesd
adb reboot
adb shell su -c '/data/local/Droidspaces/bin/droidspaces check'   # 期望 10/10 MUST + 9/10 RECOMMENDED + 9/9 OPTIONAL
```

### 3. 创建 Ubuntu 26.04 容器 → [`host/README.md`](host/README.md)

```bash
STAGE=/data/local/tmp/ds-u2604-stage
adb shell su -c "mkdir -p $STAGE"
adb push ubuntu-26.04-resolute-arm64-rootfs.tar.xz "$STAGE/rootfs.tar.xz"
adb push post_extract_fixes.sh "$STAGE/"

adb push host/create-ubuntu2604.sh /data/local/tmp/
adb shell su -c 'sh /data/local/tmp/create-ubuntu2604.sh \
    --stage /data/local/tmp/ds-u2604-stage --name ubuntu2604 --size-gb 32'
```

### 4. 启动 MaliBridge 宿主 supervisor → [`host/README.md`](host/README.md)

```bash
STAGE=/data/local/tmp/ds-mali-stage
adb shell su -c "mkdir -p $STAGE"
adb push vkbridge-server "$STAGE/"       # 来自 xring-o3-mali-host-2026.11.08-2.tar.zst
adb push host/ksu-module/u2604_mali_host /data/local/tmp/u2604_mali_host
adb shell su -c 'sh /data/local/tmp/u2604_mali_host/install-host-mali.sh --stage /data/local/tmp/ds-mali-stage'
```

### 5. 安装 Mali GPU 栈 → [`container/README.md`](container/README.md)

```bash
adb push container/libgbm-shim/shim.c /data/local/tmp/
DS=/data/local/Droidspaces/bin/droidspaces
adb shell su -c "$DS -n ubuntu2604 run -- bash /opt/mb-sock/setup-mali-stack.sh --stage /opt/mb-sock"
# 期望：Vulkan 1.3.278 Mali-G925-Immortalis r49p1 · Zink OpenGL 4.6 Core
```

### 6. 桌面（主线已内建；构建命令为 legacy 对比路线）

> 主线桌面 **GNOME 50 + `mutter-anland` 50.1** 已内建于 `v1.1.0` rootfs，导入后开箱即用，
> 无需此步；如需重编见 [`container/mutter-anland/README.md`](container/mutter-anland/README.md)。
> 以下命令是早期 `niri-anland` 对比路线（legacy，可选）的从源码构建方法：

```bash
adb push container/niri-anland /data/local/tmp/niri-anland
adb shell su -c "$DS -n ubuntu2604 run -- su - ubuntu -c \
    'bash /opt/mb-sock/build-niri-ubuntu2604.sh --src /opt/mb-sock/anland-patched.tar.gz'"

# 安装会话包装脚本与 unit，然后启动
adb shell su -c "$DS -n ubuntu2604 run -- bash -lc '
    install -m 755 /opt/mb-sock/ubuntu2604-desktop-session /usr/local/bin/
    install -m 644 /opt/mb-sock/desktop-session.service /etc/systemd/system/
    install -m 644 /opt/mb-sock/config.kdl /home/ubuntu/.config/niri/config.kdl
    systemctl daemon-reload && systemctl enable --now desktop-session.service
    systemctl status desktop-session.service --no-pager -l'"
```

### 7. 安装 Wine + DXVK 与原生 ARM64 Steam → [`container/README.md`](container/README.md) · [`container/steam/README.md`](container/steam/README.md)

```bash
adb shell su -c "$DS -n ubuntu2604 run -- bash /opt/mb-sock/setup-wine-dxvk.sh --stage /opt/mb-sock"

# 随时可手动复验
adb shell su -c "$DS -n ubuntu2604 run -- su - ubuntu -c \
    'HODLL=wowbox64.dll wine-mali Z:\\tmp\\dxvk_probe_x86.exe'"
adb shell su -c "$DS -n ubuntu2604 run -- su - ubuntu -c \
    'wine64-box Z:\\tmp\\dxvk_probe_x64.exe'"

# 原生 ARM64 Steam 一键安装（零 Valve 二进制分发；自动配置 steam-panvk、官方图标与 Hangover 11.16 兼容层）
sudo bash container/steam/deploy-steam-installer.sh
u2604-install-steam
```

### 8. （可选）重跑 GPU 缓冲实验 → [`repro/README.md`](repro/README.md)

```bash
bash repro/dmabuf-test/run.sh                      # dma-buf -> VkImage 导入，逐像素校验
python3 repro/panvk/kbase-ioctl-fix.py <so> --check # PanVK ioctl 号 sanity 检查
```

---

## 回滚与安全

**在刷任何东西之前**，确认你有一份可读的 `boot_b` 备份：

```bash
adb shell su -c 'dd if=/dev/block/by-name/boot_b of=/sdcard/boot_b.stock.img'
adb pull /sdcard/boot_b.stock.img
sha256sum boot_b.stock.img      # 记录下来
```

**任何时间、任何理由都能回滚：**

```bash
adb reboot bootloader
fastboot flash boot_b boot_b.stock.img
fastboot reboot
```

本项目的安全属性：

| 属性 | 为什么重要 |
|---|---|
| 绝不触碰 `boot_a` | 最后一根救命稻草的备用槽位 |
| 绝不触碰 `init_boot` | 任何内核回滚都不会影响 KernelSU LKM |
| 内核只替换 `boot` 的 `kernel` 载荷 | ramdisk 不会被重签名或改动 |
| `repack-boot.sh` 往返校验 SHA256 | 损坏的重打包不可能悄悄上机 |
| `verify-kernel-artifact.py` 以 2786 个 CRC + BTF + config 为闸门 | 会拒绝任何会导致 bootloop 的构建 |
| 不调整任何分区大小，不用 `fastboot -w`，不用 `flashall` | 这些脚本里不存在数据丢失路径 |

---

## 关键工程坑点与解法

### 1. `magiskboot` 在 6.18 上的 `kernel` / `kernel_dtb` 拆分 —— 两条 bootloop 路径

在 GKI 6.18 上，boot 镜像里的内核载荷是**单个**未压缩 arm64 `Image`
（内核正文加上追加的 FDT —— jinghu 上为 43,731,456 字节）。`magiskboot unpack` 不会
把它整体保留，而是靠 DTB 扫描启发式地切开：

```
kernel      = 22,482,816 B
kernel_dtb  = 21,248,640 B      # KERNEL_SZ = 两者之和
```

两半都是承重的。切分点只是 magiskboot 扫描的产物，并非真实边界 —— 这就造成
**两条互相独立的 bootloop 路径**：

| 错误做法 | 后果 |
|---|---|
| `rm kernel_dtb` 后重打包**原始** `kernel` | `KERNEL_SZ` 塌缩到 22,482,816 → `Image` 被**截断** → bootloop |
| 把新 `Image` 写进 `kernel` 却**保留** `kernel_dtb` | `KERNEL_SZ` 变成 43,731,456 + 21,248,640 → 载荷**重复** → 损坏 |

**唯一正确的组合是两件事都做**：删掉 `kernel_dtb` *并且* 把完整的 `Image` 装成 `kernel`。
magiskboot 随后会自己重新切分新 Image，`KERNEL_SZ` 就又对了。

因为切分是无损的，重打包后必须成立的不变式是：

```
sha256(cat kernel kernel_dtb) == sha256(Image)
```

[`kernel/repack-boot.sh`](kernel/repack-boot.sh) 在产出镜像前正是强制这一点 ——
只比较 `kernel` 是错的（它只是启发式碎片），只比较大小会漏掉内容损坏。
已端到端验证：喂给它原厂 `boot.img` 与构建出的 `Image`，能**逐字节**复现已知的
参考镜像（`b816785a…`），而截断路径得到 `b5b58f0b…` 并被拒绝。

### 2. `KBUILD_GENDWARFKSYMS_STABLE=1` 不是可选项

Droidspaces 官方补丁把被移动的成员包进
`union { char __kabi_ignored_0; struct sysv_sem sysvsem; }`。这个 `__kabi_ignored` 前缀
**只在** stable 模式下才被认账 —— `scripts/gendwarfksyms/dwarf.c` 的
`is_kabi_ignored()` 开头就是 `if (!stable) return false;`。

若不 `export KBUILD_GENDWARFKSYMS_STABLE=1`：

- 补丁仍然能干净地*打上*，
- 运行时布局仍然*正确*，
- 但 `task_struct` 的类型串变了，于是**每一个**签名里提到 `struct task_struct *`
  的导出符号都会得到新 CRC（WildKernels 在 6.18 上实测 **6,388** 个漂移符号），
  所有厂商模块都会拒载。

因此 `verify-kernel-artifact.py` 会断言 `build.log` 里出现字面串
`KBUILD_GENDWARFKSYMS_STABLE=1`。

### 3. `adbd` 的 cgroup 回收会杀掉 GPU 桥 —— `PR_SET_PDEATHSIG`

`vkbridge-server` 设了 `PR_SET_PDEATHSIG`，父进程一死内核就 SIGKILL 它。
在 `adb shell su -c '...'` 下父进程是 adbd 会话，而 adb 一断开 Android 就会回收
整个按会话的 cgroup。桥会在传帧途中消失，容器里的 Vulkan 客户端拿到
`ECONNRESET` 或者直接卡死。

**解法分两部分，缺一不可：**

1. 一个**永不退出**的 supervisor，让 PDEATHSIG 永不触发，并在 server 因其他任何原因
   死掉时重新 exec 它。
2. 把 supervisor 和 server 都移进**根 cgroup**（把 PID 写进 `/sys/fs/cgroup/cgroup.procs`），
   让按会话的回收够不着它们。

再加上 `oom_score_adj=0`，避免内存压力时 LMKD 挑中 GPU 桥。
> v1.2.1 起宿主模块不再捆绑/安装该可选第三方 GPU 桥 supervisor；宿主守护说明见 [`host/ksu-module/u2604_mali_host/README.md`](host/ksu-module/u2604_mali_host/README.md)。

### 4. 相对路径的 Vulkan ICD 会静默失败

Mali 栈 bundle 里自带的 ICD JSON 写的是：

```json
{ "ICD": { "library_path": "../../../vkbridge/libvulkan_droidbridge.so" } }
```

Vulkan loader 会把相对 `library_path` **相对进程 CWD** 解析，而不是相对 JSON 自己所在目录。
于是它在一个目录下能用，换个目录就返回 `VK_ERROR_INCOMPATIBLE_DRIVER` —— 且完全不提示原因。

**解法：** 永远往系统 ICD 目录里装一份**绝对路径** ICD：

```json
// /usr/share/vulkan/icd.d/90-droidbridge.json
{ "ICD": { "library_path": "/opt/mali-stack/current/vkbridge/libvulkan_droidbridge.so",
           "api_version": "1.4.341" } }
```

### 5. `sd-notify 0.5` 的 API 变更会打断 `xwayland-satellite`

`xwayland-satellite` 调的是 0.4 API：

```rust
sd_notify::notify(true, &[b"READY=1"])   // 0.4：第一个参数是 unset_environment
```

`sd-notify 0.5` 去掉了那个 `bool`。Ubuntu 26.04 带的正是 0.5，于是构建会以 `E0061`
（参数个数不对）失败。修法是一条幂等的 `sed`（0.5 总是 unset，所以丢掉该标志在行为上等价）：

```bash
sed -i -E 's|sd_notify::notify\([[:space:]]*(true|false)[[:space:]]*,[[:space:]]*&|sd_notify::notify(\&|g' "$SAT_LIB"
```

已在 [`container/niri-anland/build-niri-ubuntu2604.sh`](container/niri-anland/build-niri-ubuntu2604.sh) 中处理。

### 6. `WINEDLLOVERRIDES="mscoree,mshtml="` 防的是卡死，不只是噪音

首次 `wineboot --init` 时 Wine 会尝试下载并运行 Mono/Gecko 安装器。在无头容器里这会
永远挂住 —— `wineboot` 永不返回，prefix 停在半初始化状态。脚本化安装必须禁用这两个组件，
而 D3D 应用也从不需要它们。

### 7. Hangover 的 `libarm64ecfex.dll` 在 x86_64 上会执行 `HLT #1`

ARM64EC **不是**通用的 x86_64 CPU。给 Hangover 的模拟层喂 64 位 x86 指令流，它会
执行 `HLT #1` 直接终止进程。这就是 64 位 Windows 二进制**完全无法**走 Hangover 的原因。

### 8. apt 的 Box64 0.3.8 在 39 位 VA 上会崩

XRING O1 跑的是 `VA_BITS=39`（512 GB 用户态范围）。Ubuntu 26.04 打包的 `box64` 是 **0.3.8**，
它假定 48 位地址空间 —— 一旦 guest 映射超过 512 GB，就会在 dynarec 里 `SIGSEGV`
或者因坏 trampoline 而 `SIGILL`。**Box64 v0.4.5** 是 VA-aware 的，由 `setup-wine-dxvk.sh`
从源码构建。

**而且便携版 Wine 构建里的 `wineserver` 本身也是 x86_64**，所以它需要同样处理。
没有 `WINESERVER=/opt/wine-x64/bin/wineserver-box`，每次 `wine` 调用都会永久阻塞，
等一个永远不启动（或以 `Exec format error` 死掉）的 server。

### 9. Mali 栈里的 `libgbm.so.1` 硬编码了一条 Arch 构建路径

自带的 shim 会 `dlopen()` `/opt/mesa-kopper-retire-42194036783/candidate/usr/lib/libgbm.so.1.0.0`，
而 Ubuntu 26.04 上不存在这个文件。`gbm_create_device()` 返回 NULL，所有 EGL/GLES 客户端
（zink、niri、Xwayland）都以 "failed to create gbm device" 死掉。

**解法：** 针对发行版自己的 libgbm 重编一个等价的转发 shim。
[`container/libgbm-shim/shim.c`](container/libgbm-shim/shim.c) 导出同样的 **38** 个符号
（对照随包二进制核过 38/38，无缺无多），并把真实库路径作为编译期常量传入。

### 10. 没有 `renderD*` 节点 —— `card0` 必须手工创建

Droidspaces 的 `--gpu` 镜像表只扫描 `/dev/dri` 里的 **`renderD` 前缀**，所以 `card0`
永远不会被镜像进容器。而 XRING O1 根本没有 render 节点。容器必须自己建：

```sh
mknod /dev/dri/card0 c 226 0 && chmod 0666 /dev/dri/card0
```

已接入 `xring-card0.service`，带 `DefaultDependencies=no` / `Before=graphical.target`。

### 11. `xring_gralloc` 对原版 Anland v5.24 返回 `stride=0`（`usage=0x900`）

原版 `Anland-v5.24.apk` 通过 `ANW_API_CPU` 连接 `SurfaceView` 且不设 producer CPU usage 标志，
于是 `xring_gralloc` 分配出一块合法的线性 `RGBA_8888` 缓冲
（`3200×2136×4 = 27,340,800 B`，`afbc header page num 0`）、`usage=0x900` —— **但返回
`anb->stride == 0`**。原版 Anland 会拒绝它：

```text
E Anland : buffer format/stride mismatch: requested=1 actual=1 stride=0
E Anland : only collected 0/4
```

**解法：** 使用 **`anland-consumer-compat-5.19.apk`**（来自 [`collegeming/xring-o3-droidspaces-package` Releases](https://github.com/collegeming/xring-o3-droidspaces-package/releases)
的 `anland-consumer-compat-5.19`，它会把 `stride=0` 回退成 `width` 并保留
`SecondaryActivity`——不使用该 5.19 版本会导致 **Droidspaces 无法直接启动 Anland 桌面**），并在（legacy `niri-anland` 路线的会话包装）
[`container/niri-anland/ubuntu2604-desktop-session`](container/niri-anland/ubuntu2604-desktop-session)
里设置 `ANLAND_PRESENT_BACKEND=legacy` + `ANLAND_SKIP_IMPLICIT_SYNC_WAIT=1`。
注意 `niri-anland`（及主线桌面）把虚拟输出命名为 **`anland-0`**（不是 `Anland-1`）。

---

## 致谢与上游

本项目完全站在别人的工作之上。

| 项目 | 作用 | 链接 |
|---|---|---|
| **Droidspaces-OSS**（`ravindu644`） | 容器运行时本体、它的 GKI kABI 补丁、`post_extract_fixes.sh`，以及整个 Android 侧模型 | [ravindu644/Droidspaces-OSS](https://github.com/ravindu644/Droidspaces-OSS) |
| **dijun-kernel-ci**（`shu0011`） | 构建 CRC 忠实内核的 GKI 6.18 CI；本仓库补丁即对照 `298abc34` 的 diff | [shu0011/dijun-kernel-ci](https://github.com/shu0011/dijun-kernel-ci) |
| **xring-o3-droidspaces-package**（`collegeming`） | O3 Mali 栈 bundle、MaliBridge 宿主 server，以及 Anland consumer compat 构建 | [collegeming/xring-o3-droidspaces-package](https://github.com/collegeming/xring-o3-droidspaces-package) |
| **anland**（`SuperTurtleDev`） | 显示 broker 与 niri producer，其构建配方产出了桌面的 `.deb` | [SuperTurtleDev/anland](https://github.com/SuperTurtleDev/anland) |
| **MaliBridge** | 把 Mali 带进 glibc 容器的 Vulkan 桥（`libvulkan_droidbridge.so`） | 见上面的 O3 包 |
| **hangover**（`AndreRH`） | 带 `wowbox64` / `libwow64fex` / `libarm64ecfex` WoW64 thunk 的 ARM64 Wine | [AndreRH/hangover](https://github.com/AndreRH/hangover) |
| **box64**（`ptitSeb`） | x86 / x86_64 dynarec；v0.4.5 是第一个 VA-39 安全的版本 | [ptitSeb/box64](https://github.com/ptitSeb/box64) |
| **dxvk**（`doitsujin`） | D3D8/9/10/11 → Vulkan 翻译，三种架构 | [doitsujin/dxvk](https://github.com/doitsujin/dxvk) |

用到但未 vendored 的其他上游：[niri](https://github.com/YaLTeR/niri)、
[Smithay](https://github.com/Smithay/Smithay)、
[xwayland-satellite](https://github.com/Supreeeme/xwayland-satellite)、
[KernelSU](https://github.com/tiann/KernelSU)、
[Mesa](https://gitlab.freedesktop.org/mesa/mesa)、
[AnyKernel3](https://github.com/osm0sis/AnyKernel3)、
[mali-panvk](https://github.com/JimVulkan/mali-panvk)。

---

## 许可证（License）

[GPL-3.0](LICENSE)。

本仓库只包含原创脚本、补丁与文档，外加为本项目撰写、已脱敏的文档副本。
这里不再分发任何第三方二进制；release 资产由上面列出的上游源码构建，仍遵循各自许可
（Droidspaces-OSS 与 MaliBridge 为 GPL-3.0；Hangover、Box64、DXVK 各有自有许可）。

## 贡献（Contributing）

欢迎提 Issue 与 PR，尤其是：

- 其他 `jinghu` 固件版本上的 CRC/BTF 结果，
- Anland 最后一步 root 授权的真机确认，
- 兄弟机型 XRING O1（`dijun`、`violin`）的等价方案。

反馈时请附上 `uname -r`、`droidspaces version`，以及
`python3 kernel/verify-kernel-artifact.py` 的输出。

---

<a id="disclaimer-zh"></a>
## ⚠️ 免责声明 / Disclaimer

> **请务必在下载、编译、刷写、安装、运行或参考本仓库任何内容（含 Release 资产及外部链接）之前完整阅读本免责声明。一旦您获取、使用、传播或依赖本仓库任意内容，即视为您已充分知悉全部风险并无条件接受以下全部条款；若不同意任何一条，请立即停止使用并删除所有相关文件。**

1. **非官方性质与无关联声明**：本项目纯粹为非官方个人及社区技术研究项目，**与小米（Xiaomi）、玄戒（XRING）、ARM、Google、Android、Linux 内核社区、Canonical / Ubuntu、Valve / Steam、KernelSU、Droidspaces、Anland、酷安及任何软硬件厂商、平台或第三方作者均无任何官方隶属、合作、授权、赞助或背书关系**；所有商标与名称归各自权利人所有。
2. **极高风险与不可逆损害警示**：本仓库涉及**自编内核、刷写 `boot` / `init_boot` 分区、加载第三方内核模块（LKM）、解锁 Bootloader、临时 Root / 越狱提权、调整 SELinux 策略与宽容域、以及部署容器与底层 GPU 栈**等高危操作，可能导致**设备永久变砖（硬砖/黑砖/触发 AVB 校验失败）、无限重启（Bootloop）、Kernel Panic / Oops / 冷复位、加密分区（FBE）密钥失效、个人数据永久丢失且无法恢复、以及异常发热或硬件损耗/损坏**。
3. **保修、OTA 与风控生态失效风险**：相关操作可能导致**官方保修与售后作废、系统 OTA 更新失败或在更新后变砖、TEE / Play Integrity / SafetyNet / Widevine L1 降级或失效、以及银行/支付/政务/企业 MDM/反作弊游戏等风控类应用拒绝运行或账号封禁**。
4. **第三方链接、提权方案与外部组件免责**：文档中提及或链接的第三方社区帖子（包括但不限于酷安临时 Root 提权方案链接）、第三方 APK（如 `anland-consumer-compat-5.19.apk`）、第三方内核/二进制/工具链/兼容层均由各自第三方独立发布。**本项目未对其进行安全审计或背书**，不对其内容变更、失效、恶意篡改或由此导致的设备损坏、隐私泄露、资金损失或账号风险承担任何责任。
5. **安全边界弱化与生产设备禁令**：Root / 临时 Root、SELinux 调整、`noseccomp` 等容器特权选项会**显著削弱 Android 原生安全沙箱**。**严禁在主力机、唯一通讯设备、存有未备份重要数据或金融/工作机密的生产设备上使用本项目**；动手前必须自行完成全盘数据与原厂 `boot` / `init_boot` 分区离线备份，并确认自身具备独立救砖能力。
6. **合法合规与禁止规避用途**：本项目**不包含**任何厂商专有闭源二进制，且**严禁用于任何违法违规用途、未授权渗透/提权、规避 DRM、反作弊系统、许可校验或付费机制**；Wine / DXVK / Box64 / Hangover 等兼容层仅限用于运行使用者拥有合法授权的软件。
7. **按“现状”提供、全面无担保与责任完全豁免**：在适用法律允许的最大范围内，本仓库全部源码、脚本、补丁、镜像、文档及讨论回复均按**“现状”（AS IS）**与**“现有可用状态”（AS AVAILABLE）**提供，**不附带任何明示、默示或法定担保**（包括适销性、特定用途适用性、准确性、稳定性、持续维护性及不侵权担保）；无论基于合同、侵权（含过失）、严格责任或其他法律理论，**作者及所有贡献者均不对任何直接、间接、附带、特殊、惩罚性或后果性损失承担任何法律或经济赔偿责任**（含维修更换费、数据丢失、停机、利润损失、账号封禁或第三方索赔）。**所有操作风险与后果由使用者完全自担。**
8. **知识产权与侵权下架通道**：若权利人认为本仓库内容或引用链接侵犯其合法权益，请通过本仓库 Issues 联系说明，核实后将第一时间配合移除。

完整逐条条款另见 [`DISCLAIMER.md`](DISCLAIMER.md)。

## 许可证

- 本仓库自有代码与文档：**GPL-3.0**（见 [`LICENSE`](LICENSE)）。
- 仓库内含**第三方补丁**，各自遵循其上游许可，**不适用**本仓库的 GPL-3.0：
  内核补丁 <code>GPL-2.0-only</code>、mutter 补丁 <code>GPL-2.0-or-later</code>、
  Mesa 补丁 <code>MIT</code>、xwayland-satellite 相关 <code>MPL-2.0</code>。
- 逐文件对照表见 [`LICENSES.md`](LICENSES.md)。

## 参考项目与致谢

本项目建立在以下公开工作的基础上。为避免混淆，下表明确区分**「实际直接使用 / 直接上游」**与**「仅作调研参考 / 可选组件」**；文中仅**参考**未声明许可仓库的思路、文档与接口，**未复制**其代码：

### 1. 实际直接使用 / 直接上游

| 项目 | 许可 | 在本项目中的实际作用 |
|---|---|---|
| [ravindu644/Droidspaces-OSS](https://github.com/ravindu644/Droidspaces-OSS) | GPL-3.0 | 容器运行时本体（APK、CLI、KSU 启动模块，现役已同步 `v7.4.0`） |
| [shu0011/dijun-kernel-ci](https://github.com/shu0011/dijun-kernel-ci) | 未声明 | GKI 6.18 CRC 忠实内核 CI 构建流程参考，见 [`kernel/dijun-ci-config.md`](kernel/dijun-ci-config.md) |
| [torvalds/linux](https://github.com/torvalds/linux) | GPL-2.0-only | Linux GKI 内核最终上游 |
| [tiann/KernelSU](https://github.com/tiann/KernelSU) | GPL-3.0 | `init_boot` LKM 形态 root 方案 |
| [collegeming/xring-o3-droidspaces-package](https://github.com/collegeming/xring-o3-droidspaces-package) | 未声明 | 同族 XRING O3 机型复现包，提供必需的 **`anland-consumer-compat-5.19.apk`**，并参考 MaliBridge 宿主栈布局与资产校验方式 |
| [SuperTurtleDev/anland](https://github.com/SuperTurtleDev/anland) | GPL-3.0 | Anland 显示协议（Wayland on Android）与 `mutter-anland` 补丁基础 |
| [GNOME/mutter](https://gitlab.gnome.org/GNOME/mutter) | GPL-2.0-or-later | 现役 GNOME 50 主力桌面 `mutter-anland 50.1` 的直接上游（承载按需渲染 v2、水平滚动反向、触控板桥接补丁） |
| [mesa3d/mesa](https://gitlab.freedesktop.org/mesa/mesa) | MIT | 上游 Mesa，PanVK 与 Native Panfrost 的最终上游 |
| [Alhkxsj/mesa](https://github.com/Alhkxsj/mesa) | MIT（同上游） | Mali `mali_kbase` CSF 后端上游（`main` PanVK 与 `panfrost-9300` Native Panfrost；本项目已贡献 [PR #2](https://github.com/Alhkxsj/mesa/pull/2) / [PR #3](https://github.com/Alhkxsj/mesa/pull/3)） |
| [PECABOO/mesa-panvk-xring-o1](https://github.com/PECABOO/mesa-panvk-xring-o1) | MIT | 本项目维护的 `Alhkxsj/mesa` 官方 Fork，承载 XRING O1 16 核 PanVK（`xring-o1`）与 Native Panfrost（`xring-o1-native-panfrost`）双主线补丁 |
| [eMoonT/xwayland-kbase](https://github.com/eMoonT/xwayland-kbase) | MIT | Mali `/dev/mali0` kbase 下的 Xwayland DRI3 dma-buf 直通实现（解决 X11 Vulkan `vkcube --wsi xcb` swapchain 失败；本项目已贡献 [PR #1](https://github.com/eMoonT/xwayland-kbase/pull/1) / [PR #2](https://github.com/eMoonT/xwayland-kbase/pull/2) / [PR #3](https://github.com/eMoonT/xwayland-kbase/pull/3)） |
| [xorg/xserver](https://gitlab.freedesktop.org/xorg/xserver) | MIT | Xwayland 上游源码基础 |
| [AndreRH/hangover](https://github.com/AndreRH/hangover) | LGPL-2.1 | ARM64 原生 Wine（`11.16`），已落地 Steam 兼容层（含 `libarm64ecfex` / `libwow64fex` / `wowbox64`） |
| [FEX-Emu/FEX](https://github.com/FEX-Emu/FEX) | MIT | x86 / x86_64 用户态翻译引擎（通过 Hangover `libarm64ecfex.dll` / `libwow64fex.dll` 实际运行） |
| [ptitSeb/box64](https://github.com/ptitSeb/box64) | MIT | x86_64 动态重编译（通过 Hangover `wowbox64.dll` 与早期 VA=39 适配使用） |
| [doitsujin/dxvk](https://github.com/doitsujin/dxvk) | Zlib | D3D8/9/10/11 → Vulkan 翻译层（已实测 `v2.7.1` arm64ec 经 PanVK 600 帧通过） |
| [osm0sis/AnyKernel3](https://github.com/osm0sis/AnyKernel3) | 见上游 | `v1.0.0` AK3 内核 zip 打包模板（`v1.1.0` 起已改为直刷 `boot.img`） |

### 2. 仅参考 / 交叉验证 / 可选上游（未在本项目主力 GNOME 镜像中直接使用）

| 项目 | 许可 | 说明 |
|---|---|---|
| [JimVulkan/mali-panvk](https://github.com/JimVulkan/mali-panvk) | MIT | 早期 PanVK for Mali 移植线，仅用于交叉验证结论，未合入其代码 |
| [LyraVoid/FinaSU](https://github.com/LyraVoid/FinaSU) | GPL-3.0 | 早期 KernelSU 分支调研参考，未在本机或发布包中使用 |
| [YaLTeR/niri](https://github.com/YaLTeR/niri) / [Supreeeme/xwayland-satellite](https://github.com/Supreeeme/xwayland-satellite) / [Smithay/Smithay](https://github.com/Smithay/Smithay) | GPL-3.0 / MPL-2.0 / MIT | `SuperTurtleDev/anland` 另一套可选桌面 `niri-anland` 的上游依赖；本项目主力发布镜像使用 GNOME 50 + `mutter-anland`，仅在早期对比/可选方案中提及 |
| [`PECABOO/XringO1-Droidspaces-LKM`](https://github.com/PECABOO/XringO1-Droidspaces-LKM)（与 `@ayyy7128` 联合维护；[酷安原帖](https://www.coolapk.com/feed/75402077?s=NjgxMTEzNTQzNmZlNDZnNmIxNmIxMTV6a1673)） | GPL-2.0 | 免刷 `boot`（含锁 BL 临时 Root）双档防砖 LKM 姊妹仓库（`v1.2.6-antibrick` / `stable-nouserns-v1.2.6`，已实机验证闭环，详见 [`docs/no-flash-boot-lkm-guide.md`](docs/no-flash-boot-lkm-guide.md)） |

致谢顺序与重要性无关。若你是上述项目的作者并希望调整署名方式，欢迎提 Issue。

完整版致谢清单见 [`ACKNOWLEDGEMENTS.md`](ACKNOWLEDGEMENTS.md)。

## AI 工具使用声明

本仓库的代码、脚本与文档在编写过程中使用了以下 AI 工具辅助：

- **Gemini 4 Neon / Hydrogen**
- **GLM-5.4**
- **DeepSeek V4.1-Flash** / **DeepSeek V4.0-Pro**
- **MiniMax M4**

所有 AI 辅助产出的改动均经**人工审阅**并在真机上**实测验证**后才提交；AI 不参与最终判断，
仓库内容的正确性与安全性仍由维护者负责。

---

<a id="english"></a>

## English

**[返回中文版 / Back to Chinese](#top)** · **[一键导入指南 / Import Guide](docs/README-IMPORT.md)**

> The complete original English README follows, unchanged.

# Droidspaces on XRING O1 — GKI 6.18 kABI-safe kernel + Ubuntu 26.04 GPU desktop + 3-arch Wine

> **A complete, reproducible recipe for running a GPU-accelerated Linux desktop container on a
> Xiaomi Pad 7 Ultra (`jinghu`, XRING O1 SoC) without breaking vendor kABI.**
>
> Zero-CRC-drift GKI 6.18.21 kernel (and no-flash-`boot` `v1.2.6-antibrick` LKM route) · Droidspaces v7.4.0 · Ubuntu 26.04.1 ARM64 · Mali-G925 PanVK
> (Mesa `kbase-20261208` + `xwayland-kbase v1.2.0`) · GNOME 50 + `mutter-anland` primary desktop · T15/T19-FS/T20/T22/T26–T28 polish · Wine + DXVK 2.7.1 & online Steam installer.

> [!IMPORTANT]
> **⚠️ Temporary-Root / Privilege-Escalation Compatibility Notice (Read First)**
>
> If you are using a **locked-Bootloader / temporary-root** setup (especially on Xiaomi Pad 7 Ultra `jinghu`) and encounter symptoms where starting a container prints `exit code: 0` yet the UI button immediately bounces back to "Start", breaks after a reboot despite working right after reinstall, or requires `noseccomp` only to result in a black desktop screen or broken applications — the root cause is typically the **temporary-root privilege-escalation method itself** (e.g., inherited process/seccomp context or incomplete post-reboot module/sepolicy replay) rather than this repository's image or LKM modules.
>
> Switching to the temporary-root method described in the following community post has been verified to resolve the issue:
> 👉 **[Coolapk Temporary-Root Method Reference](https://www.coolapk.com/feed/75269099?s=NTllNjM4MWIzYjRkYWRnNmIxYWQ2NTh6a1670)**
>
> *Note: This link points to a third-party community post unaffiliated with this project. All privilege-escalation/rooting tools carry system and security risks — evaluate independently and read the full Disclaimer carefully before proceeding.*

> [!CAUTION]
> **⚠️ Critical Risk Warning & Disclaimer (Read Before Proceeding)**
>
> This is an **unofficial community research project** unaffiliated with Xiaomi, XRING, Google, or any upstream project. It involves **flashing custom `boot` kernels, dynamic LKM injection, temporary-root / KernelSU privileges, SELinux policy changes, and low-level GPU/container modifications**, which can cause **permanent hardware bricking, bootloops, irreversible data loss, voided warranty, broken OTA updates, broken banking/payment/DRM/anti-cheat apps, and weakened device security**. **NEVER use this on a primary device or any device with unbacked-up data. You assume 100% of all risks.** Using any material or external link in this repository constitutes unconditional acceptance of the **[Full Disclaimer](#disclaimer-en)** and [`DISCLAIMER.md`](DISCLAIMER.md).

> [!IMPORTANT]
> **⚠️ Mandatory Anland Version Requirement**
>
> You **must** install the **`5.19` compatibility release (`anland-consumer-compat-5.19.apk`)** from **[`collegeming/xring-o3-droidspaces-package` Releases](https://github.com/collegeming/xring-o3-droidspaces-package/releases)** — do **not** use other versions (such as stock 5.24 / 5.23 / 6.x), otherwise **Droidspaces cannot directly launch the Anland desktop** (and stock builds also trigger `stride=0` on XRING O1 `xring_gralloc`).

> [!IMPORTANT]
> **🔑 Default Container Credentials: `ubuntu` / `ubuntu`**
>
> - **Username**: `ubuntu`
> - **Default Password**: **`ubuntu`** (for terminal `sudo` and GNOME Polkit GUI elevation prompts)
> - **`root` Account & Auto-Login**: `root` is **locked** (use `sudo` from `ubuntu`); native `seat0` desktop auto-login is enabled
> - **Security Reminder**: Change the default password immediately after first login via `passwd`!

---

## 摘要（中文）

本仓库是小米平板 7 Ultra（`jinghu`，XRING O1 SoC，Mali-G925-Immortalis MC16 r0p1）
上**完整跑通** Droidspaces Linux 桌面容器的可复现方案。核心难点是：厂商内核缺
`CONFIG_PID_NS` / `CONFIG_IPC_NS` / `CONFIG_SYSVIPC`，而补开这些项会改变 `task_struct`
布局，导致 286 个厂商预编译模块因 CRC 不符集体拒载 → bootloop。

本方案的关键结论：**用 Droidspaces 官方的 GKI 6.12+ kABI 补丁，把那 24 字节搬进
`task_struct` 已有的空洞里，配合 `KBUILD_GENDWARFKSYMS_STABLE=1`，可以做到
2,786 个导出符号 CRC 零漂移**，同时拿到全部 namespace 支持。现有 KernelSU LKM
`init_boot` 完全不用动。

在此之上：Ubuntu 26.04 容器、O3 Mali 栈（Vulkan 1.3.278 + Zink OpenGL 4.6）、
GNOME 50 + `mutter-anland` 主线桌面（GNOME Shell 内建 Xwayland；早期
`niri-anland` 对比路线见 [§ legacy](#v100--预构建-gki-61821-kabi-安全内核原始-release-niri-anland-路线-deb)）、以及 Wine + DXVK 2.7.1
的**三种 Windows 架构**（ARM64 原生 / 32 位 x86 / 64 位 x86_64）全部实测跑通硬件 D3D11。

---

## Target platform

| 项 | 值 |
|---|---|
| Device | Xiaomi Pad 7 Ultra — `jinghu` / `25032RP42C` |
| SoC | XRING O1 (`ro.board.platform=O1_asic`) |
| GPU | Mali-G925-Immortalis MC16 **r0p1**, vendor Vulkan **1.3.278**, kbase **r49p1** (CSF) |
| OS | Android 17 (SDK 37), A/B, erofs, **4K pages** |
| Kernel | GKI **`6.18.21`** — `6.18.21-android17-5-g284297031c53-abogki553682993-4k` |
| Address space | **`VA_BITS=39`** (512 GB user range) — do **not** change to 48, it bootloops |
| DRM nodes | **only `/dev/dri/card0` (226:0)**; there is no `renderD*` |
| Root | KernelSU (`ksud 3.3.1`), modules under `/data/adb/modules/` |
| RAM | 15.9 GB + 8 GB swapfile + 16 GB zram (lzo-rle) |
| Panel | 3200×2136 @ 120 Hz, density 360 |

**Preserved as-is:** the existing KernelSU LKM in `init_boot` is untouched and keeps working.
This project only replaces the kernel inside the `boot` partition.

---

## Verified status matrix

| Component | Result | Evidence |
|---|---|---|
| **GKI 6.18.21 `noksu-ds` kernel** | ✅ **PASS** | **2,786/2,786** stock `vmlinux` CRCs **exact match** (**0 drift**, `MISMATCHED = 0`) · **0** C-symbol CRC changes · `task_struct`=**4736**, `module`=**1664**, `VA_BITS`=**39** · `droidspaces check` **10/10 `[MUST HAVE]` + 9/10 `[RECOMMENDED]` + 9/9 `[OPTIONAL]`** · **286** stock modules load cleanly · existing KernelSU LKM works out of the box |
| **Droidspaces v7.4.0** | ✅ **PASS** | `droidspacesd` running under **SELinux Enforcing** (compatible with v7.2.0+) |
| **Ubuntu 26.04 ARM64 container** | ✅ **PASS** | 32 GB **sparse** ext4 image, `systemd` as PID 1, `system-is-running=degraded`→`running` |
| **O3 Mali GPU stack** | ✅ **PASS** | `xring-o3-mali-stack-2026.11.12-v1` + rebuilt Ubuntu 26.04 `libgbm.so.1` shim + root-cgroup auto-restarting `vkbridge-server` KSU module → **Vulkan 1.3.278** (`Mali-G925-Immortalis`, r49p1) + **Zink OpenGL 4.6 Core / GLES 3.2** |
| **Native ARM64 desktop** | ✅ **PASS** | Primary **GNOME 50 + `mutter-anland` 50.1** (Ubuntu `mutter 50.1` source + Anland patches + this repo's 4 clean u2604 source patches, atomically deployed via `prepare-source.sh` + `mutter-anland-rebuild.sh`); early `niri-anland` **26.4.0** `.deb` comparison route (`xwayland-satellite` **0.8.3** + `xwayland` **24.1.10**, `desktop-session.service` **active**) — see the [§ `v1.0.0` legacy assets](#v100--prebuilt-gki-61821-kabi-safe-kernel-original-release--niri-anland-route-debs) |
| **Wine — ARM64 native** | ✅ **PASS** | `wine-mali` / Hangover **11.16** |
| **Wine — 32-bit x86** | ✅ **PASS** | `wine-mali` + `HODLL=wowbox64.dll` + DXVK 2.7.1 **`x32`** → **D3D11 hardware PASS on `Mali-G925-Immortalis`** |
| **Wine — 64-bit x86_64** | ✅ **PASS** | `wine64-box` / **Box64 v0.4.5** + portable Wine **11.23** + `wineserver-box` + DXVK 2.7.1 **`x64`** → **D3D11 hardware PASS on `Mali-G925-Immortalis`** (VRAM **15327 MB**, `D3D_FEATURE_LEVEL_11_0`) |
| **Native ARM64 Steam** | ✅ **PASS** | [`container/steam/`](container/steam/) one-click online installer (zero Valve binaries redistributed) + `steam-panvk` (X11/CEF visible sign-in window + official icon) + **Hangover 11.16 + DXVK 2.7.1 `arm64ec`** (`u2604-hangover-11.16` compat tool, 600-frame hardware D3D11 swapchain present on PanVK) |
| **Anland live on-screen** | ✅ **PASS** | Mali-patched **`anland-consumer-compat-5.19.apk`** (`stride=0 → width` fix) connected at **3200×2136 @ 120 Hz**, **`pacing queue_fps=117` (`queue_fail=0`)**, zero-copy 3200×2136 DMA-BUF imported into **`Mali-G925-Immortalis`**, `zwp_linux_dmabuf_v1 v3`, live `foot` + `waybar` on `anland-0` (`niri-anland` hot-reload `scale 2.0`; this evidence was captured on the early niri comparison route — the primary GNOME 50 + `mutter-anland` desktop reuses the same Anland presentation pipeline) |

Legend: ✅ verified end-to-end on real Xiaomi Pad 7 Ultra hardware.

---

## Architecture

```mermaid
flowchart TD
    subgraph ANDROID["Android 17 / XRING O1 host"]
        direction TB
        BOOT["boot_b<br/>GKI 6.18.21 noksu-ds<br/>VA_BITS=39 · 4K pages<br/>2786/2786 CRC exact"]
        INITBOOT["init_boot<br/>KernelSU LKM (untouched)"]
        DSAPP["Droidspaces v7.3.0 APK"]
        ANLAPP["Anland 5.19 compat APK"]
        KSU["KSU module<br/>u2604_mali_host"]
        SUP["supervisor.sh<br/>root cgroup · auto-restart"]
        VKB["vkbridge-server<br/>MaliBridge host"]
        MALI[("/dev/mali0<br/>kbase r49p1 CSF")]
        CARD0[("/dev/dri/card0<br/>226:0")]
        DMA[("/dev/dma_heap")]
    end

    subgraph CONTAINER["Ubuntu 26.04 ARM64 container (sparse ext4, systemd)"]
        direction TB
        DAEMON["droidspacesd<br/>SELinux Enforcing"]
        ICD["90-droidbridge.json<br/>ABSOLUTE path ICD"]
        STACK["O3 Mali stack<br/>mesa kopper + zink"]
        GBM["libgbm.so.1 shim<br/>38 symbols forwarded"]
        DESKTOP["GNOME 50 · mutter-anland 50.1<br/>gnome-shell (Anland backend)"]
        XWAY["Xwayland 24.1.10<br/>mutter-integrated + smart wrapper"]
        WINE["Wine + DXVK 2.7.1<br/>arm64 · x86 · x86_64"]
    end

    BOOT --> DAEMON
    INITBOOT --> KSU
    KSU --> SUP
    SUP --> VKB
    VKB --> MALI
    DSAPP --> DAEMON
    DAEMON -->|"/run/display.sock"| DESKTOP
    ANLAPP -.->|"display.sock"| DESKTOP

    MALI --> VKB
    VKB -->|"mali.sock"| STACK
    DMA --> STACK
    CARD0 --> DESKTOP
    CARD0 --> XWAY

    ICD --> STACK
    STACK --> GBM
    GBM --> DESKTOP
    STACK --> WINE
    DESKTOP --> XWAY
    DESKTOP -->|"Anland surface"| ANLAPP

    style ANDROID fill:#1a2332,stroke:#4a90d9,color:#e8f0f8
    style CONTAINER fill:#2d2416,stroke:#d9a441,color:#f8f0e8
```

### Data flow, in words

1. **`boot_b`** carries the self-built `noksu-ds` kernel. Its exported-symbol CRCs are
   byte-identical to the stock kernel, so all 286 vendor modules in `vendor_dlkm` /
   `system_dlkm` load without complaint.
2. **`init_boot`** keeps the stock KernelSU LKM. `ksuinit` binds symbols by kallsyms
   address (`SHN_ABS`), which bypasses `check_version()` entirely — so CRCs are irrelevant
   to it.
3. **The KSU module** `u2604_mali_host` (v1.1.0) starts the **5 host daemons** at
   `late_start`, each under its own pidfile-guarded supervisor. Every supervisor moves
   itself and its child into the **root cgroup** and never exits, which defeats both
   `PR_SET_PDEATHSIG` and Android's per-session cgroup reaping.
   `anland-sock-watch.sh` additionally re-points the Anland display-socket aliases after
   every container restart, and `refresh-display.sh` re-attaches the presenter when
   HyperOS has force-stopped it.
4. **`vkbridge-server`** exposes Mali's Vulkan through a unix socket (`mali.sock`) on a
   bind mount that the container sees as `/opt/mb-sock/mali.sock`.
5. **Inside the container**, `libvulkan_droidbridge.so` is selected by an **absolute-path
   ICD**; Zink runs on the `kopper` Mesa build, and `libgbm.so.1` is the rebuilt shim.
6. **GNOME Shell (`mutter-anland` 50.1)** composites on `/dev/dri/card0` and hands frames to
   the Anland broker at `/run/display.sock`, which the Anland consumer APK presents on an
   Android surface (the early `niri-anland` comparison route used the same Anland pipeline).
7. **Wine** reaches D3D11 three different ways, all landing on the same Mali device.

---

## Repository layout

```
.
├── README.md                              # this file
├── LICENSE                                # GPL-3.0
├── LICENSES.md                            # per-component licence quick reference
├── ACKNOWLEDGEMENTS.md                    # acknowledgements
├── DISCLAIMER.md                          # disclaimer (brick / data-loss risks)
├── .gitignore
├── kernel/
│   ├── README.md                          # build switches, verifier, repack, flash/rollback
│   ├── dijun-ci-config.md                 # CI kernel build adaptation notes (no verbatim copies)
│   ├── verify-kernel-artifact.py          # offline CRC + BTF + config gate
│   ├── repack-boot.sh                     # magiskboot repack with rm -f kernel_dtb + SHA256 round-trip
│   └── patches/
│       ├── 001.GKI-6.12-or-above-fix_sysvipc_kabi.patch
│       └── README.md                      # patch provenance and licences
├── host/
│   ├── README.md
│   ├── install-droidspaces.sh             # Droidspaces + Anland 5.19 compat + daemon verify
│   ├── create-ubuntu2604.sh               # 32 GB sparse ext4 Ubuntu 26.04 ARM64
│   ├── u2604-rootfs-snapshot.sh           # versioned rootfs.img snapshot / verify / rollback (fast / zstd)
│   ├── container.config.template          # v1.2.0 de-identified container config template (enable_hw_access=1)
│   ├── gpufreq-boost/                     # u2604-gpufreq-boostd source + in-container CLI (supervisor consolidated into persist/)
│   └── ksu-module/u2604_mali_host/        # one-click KSU module v1.2.0 (source only, no ELF / .ko)
│       ├── README.md                      # daemons, cross-compile cmds for 4 C daemons, unit tests & g284 notes
│       ├── module.prop
│       ├── customize.sh
│       ├── service.sh
│       ├── sepolicy.rule
│       ├── install-host-mali.sh
│       └── persist/                       # 10 daemon/manager scripts + 4 daemon C sources + protocol/focus headers & tests
├── scripts/
│   └── verify-repo.sh                     # PC-side offline gate: shellcheck / links / whitespace / privacy / patch structure
├── container/
│   ├── README.md
│   ├── setup-mali-stack.sh                # O3 stack + libgbm shim + ICD + card0 + verify
│   ├── u2604-container-localization.sh     # nosnap pin + PackageKit polkit + zh_CN/Asia-Shanghai
│   ├── u2604-apps-arm64.sh                 # the 10 ARM64 non-Snap applications
│   ├── gnome-extensions/                   # custom GNOME Shell 50 extensions (source only, incl. README.md)
│   │   ├── android-brightness@u2604/      # full-width QS brightness slider, colSpan=2 below Volume
│   │   ├── clock-left@u2604/              # shifts top-bar clock left of display cutout
│   │   └── snappy-swipe@u2604/            # snappier 3-finger workspace swipe gestures
│   ├── input-bridges/                      # T15+T19 container touchpad/keyboard bridges, CLIs, units & tests
│   ├── libgbm-shim/shim.c                 # 38-symbol forwarding shim
│   ├── mutter-anland/                      # 4 clean source patches + rebuild scripts (no binaries)
│   │   ├── README.md                       # patch order, the mandatory --prefix=/usr note
│   │   ├── prepare-source.sh               # Ubuntu src + quilt + Anland + 4 u2604 patches
│   │   ├── mutter-anland-rebuild.sh        # meson/ninja + atomic deploy + acceptance
│   │   ├── u2604-anland-scroll-invert.patch
│   │   ├── u2604-touchpad-seat-wrappers.patch
│   │   ├── u2604-touchpad-bridge-client.patch
│   │   └── u2604-anland-ondemand-present.patch
│   ├── xwayland/                           # GNOME Xwayland wrapper + xwayland-kbase v1.2.0 wrapper + verification
│   │   ├── README.md
│   │   ├── Xwayland                        # exec -a Xwayland + NODEVICE_SELECT=1
│   │   ├── Xwayland-kbase                  # eMoonT/xwayland-kbase v1.2.0 launch wrapper
│   │   └── xwayland-glamor-verify.sh
│   ├── panvk/                             # kbase-20261208 12 MIT patches + 5 legacy patches + u2604-gpu-stack / panvk-run / panfrost-run
│   ├── powersave/                         # T22 screen-off/idle powersave daemon, CLI, devfreq hooks & tests
│   ├── kbuild-tools/                      # T26 on-tablet ARM64 module builder (u2604-build-ko) & kCFI static auditor
│   ├── desktop-config/                    # session entry, PipeWire 48kHz, PAM, udev, Chromium, fstrim & volume sync
│   ├── niri-anland/                       # legacy comparison route: niri build script + session wrapper
│   │   ├── build-niri-ubuntu2604.sh       # O3 patches + sd-notify 0.5 fix -> 3 .debs
│   │   ├── config.kdl
│   │   ├── ubuntu2604-desktop-session
│   │   └── desktop-session.service
│   ├── wine/
│   │   ├── setup-wine-dxvk.sh             # Hangover + DXVK + Box64 v0.4.5 + Wine 11.23
│   │   ├── BUILD-DXVK-BOX64.md            # reproducible DXVK v3.2.1 (arm64ec / x64) & Box64 build guide
│   │   ├── t14-polish/                    # T14 CJK/HiDPI/audio polish pack & 72-check offline test suite (no .exe)
│   │   ├── bin/wine-mali
│   │   ├── bin/wine64-box
│   │   ├── bin/wineserver-box
│   │   └── dxvk_probe.c
│   └── steam/                             # native ARM64 Steam one-click installer + PanVK compat layer (zero closed-source binaries)
│       ├── README.md                      # install guide, Wine/PanVK notes, desktop pre-seeding checklist
│       ├── u2604-install-steam            # online Valve CDN fetch + SHA256 verify + full state reproduction
│       ├── u2604-install-steam.desktop    # desktop one-click entry (standard script icon Icon=text-x-script)
│       ├── steam-panvk                    # desktop launcher (X11/CEF + -nobigpicture, strips UI PanVK conflict)
│       ├── steam-panvk.desktop            # post-install Steam entry (extracts official 128x128 icon)
│       ├── deploy-steam-installer.sh      # rootfs packaging helper: deploys installer to system & desktop
│       └── compat-hangover/               # Hangover 11.16 + DXVK 2.7.1 arm64ec Steam Play tool template
├── docs/
│   ├── README.md                          # index + upstream commit map
│   ├── README-IMPORT.md                   # bilingual (ZH/EN) rootfs import guide
│   ├── no-flash-boot-lkm-guide.md         # bilingual (ZH/EN) no-flash-boot LKM dual-tier guide (v1.2.6 / stable-nouserns-v1.2.6)
│   ├── guides/                            # T25/T26 practical guides (on-tablet kbuild & peripheral passthrough, online fstrim)
│   ├── 01-可行性报告.md … 08-桌面窗口方案定稿.md
│   ├── kernel-6.18-kabi-report.md
│   ├── userspace-architecture-report.md
│   ├── container-recovery.md              # rebuild ubuntu2604 from scratch (64 GB sparse)
│   ├── assets-manifest.md
│   └── reports/                           # sanitized engineering / acceptance reports
└── repro/
    ├── README.md
    ├── dmabuf-test/                       # sender + importer + shaders + scripts (no binaries)
    └── panvk/                             # kbase-ioctl-fix.py + ICD + caps (no .so)
```

---

## Prebuilt artifacts — GitHub Releases `v1.2.0` (Latest) + `v1.1.0` + `v1.0.0`

Binaries are **not** in git. Everything you need to flash or install is attached to the
releases.

### `v1.2.0` (Latest) — Mesa `kbase-20261208` + `xwayland-kbase v1.2.0` + GNOME 50 / Input / Audio / Powersave Public Rootfs

**[⬇ Go to Release `v1.2.0`](https://github.com/PECABOO/Droidspaces-Xring-O1/releases/tag/v1.2.0)**

> [!IMPORTANT]
> **🔑 Default Container Credentials: `ubuntu` / `ubuntu`**
>
> - **Username**: `ubuntu`
> - **Default Password**: **`ubuntu`** (for terminal `sudo` and GNOME Polkit GUI elevation prompts)
> - **`root` Account & Auto-Login**: `root` is **locked** (use `sudo` from `ubuntu`); native `seat0` desktop auto-login is enabled
> - **Security Reminder**: Change the default password immediately after first login via `passwd`!

| Asset | What it is for | Size | SHA256 |
|---|---|---|---|
| `ubuntu2604-xring-o1-panvk-public-rootfs-v1.2.0.tar.xz` | Cleaned & de-identified public Ubuntu 26.04.1 ARM64 rootfs (`1.895 GiB`, under GitHub's 2 GiB cap; supports Droidspaces App "Import rootfs" & CLI `xz -dc \| tar`) | `2,034,574,904 B` | `35989be70a70922ac3ea86a1561d6b81e07de8a442ee33c68bba922fc2e3faee` |
| `u2604-host-oneclick-1.2.0.zip` | KernelSU host module `v1.2.0` (`versionCode=1200`): `anland-sock-watch`, `brightnessd`, `touchpad-grabd` (T19-FS), `kbd-grabd` (T15+T19), `gpufreq-boostd`, `powersave-watch` (T22), `refresh-display.sh`, USB serial guard (`u2604-mali-bridge` **not** bundled) | `1,868,459 B` | `df54f2f643d6d617be0da725f4ed16d3eb467ee6639efdaddda0164eb0f8f069` |
| `boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img` | **Optional** prebuilt kABI-safe kernel `boot.img` (unchanged from `v1.1.0`; `noksu-ds`, VA=39, GKI v4 pure kernel) — ⚠️ **unlocked-BL devices ONLY**; skip when using [`v1.2.6-antibrick`](https://github.com/PECABOO/XringO1-Droidspaces-LKM/releases/tag/v1.2.6-antibrick) no-flash-`boot` LKM | `100,663,296 B` (96 MiB) | `b816785aeca1d53ebdeb0f94d09d7d08b7c6bead697a80974c9885279439157e` |
| `container.config.template` | De-identified container config template (`enable_hw_access=1`, `dns_servers=223.5.5.5,119.29.29.29`, blank `uuid`/`static_nat_ip`) | `4,317 B` | `73dd568424a18476c80ac3d6937ecf2e908164b7929d244f4a7f8db310dc38e2` |
| `README-IMPORT.md` | Bilingual (ZH/EN) import guide, default credentials (`ubuntu` / `ubuntu`), de-identification summary, and license map | `23,558 B` | `e395d360d65c6558934603d0d314d24db3d7b402d6b370ab14e1c51d86f341d4` |
| `RELEASE-NOTES-v1.2.0.md` | Bilingual `v1.2.0` vs. `v1.1.0` changelog | `7,998 B` | `1063fb07752557ee5c482aa2c2184458ff5cce8e1321c1812d8a3b893a0ead31` |
| `SHA256SUMS` | Checksums of the 6 release files above (`sha256sum -c SHA256SUMS` → 6/6 `OK`) | `606 B` | `27e8eb8256b83e07e37b377acda490e2af5b245d0b535723c4140d5bb9f5aa1f` |

Verify after downloading:

```bash
sha256sum -c SHA256SUMS      # all 6 entries OK
```

**`v1.2.0` quick start & highlights**

- **Quick start (`v1.2.0`)**: Install **Droidspaces App `v7.4.0`** (min v7.2.0+) and **`anland-consumer-compat-5.19.apk`**, choose either the no-flash-`boot` [`v1.2.6-antibrick`](https://github.com/PECABOO/XringO1-Droidspaces-LKM/releases/tag/v1.2.6-antibrick) LKM (stock `boot`, supports locked-BL temp-root) or the optional `boot.img` (unlocked BL only), flash `u2604-host-oneclick-1.2.0.zip` in KernelSU, import `ubuntu2604-xring-o1-panvk-public-rootfs-v1.2.0.tar.xz` via Droidspaces App **Import rootfs** (or manual CLI per [`docs/README-IMPORT.md`](docs/README-IMPORT.md)), and apply `container.config.template`.
- **Mesa `kbase-20261208` + `xwayland-kbase v1.2.0`** — PanVK and Native Panfrost unified on `kbase-20261208` (P0 native `sync_file` fences with `0` fallback warnings and `async_ok=1`, P1 4K fast batch, Valhall v13+ `DCD_FLAGS_2` HSR, `PANVK_KBASE_WAIT_WFE` opt-in); `xwayland-kbase v1.2.0` (`5be94cc`) enables flip by default, 7 AFBC modifiers, and fixes `FenceFromFD` / Issue #5.
- **Input, Audio, & Power Saving (T15 / T19-FS / T20 / T22)** — **Fn+Fx** sends `F1..F12` to Ubuntu and **bare F4** triggers Ubuntu screenshot; `touchpad-grabd` (T19-FS) grabs only when `screen_on=1`, `oom=0`, and Anland is focused in `mode=fullscreen` (freeform/split-screen never traps the pointer); PipeWire locked to 48 kHz (`quantum=512` ≈ 10.7 ms); screen-off/idle caps GPU `max_freq` at 441.6 MHz within 1 s and restores in <1 s on wake.
- **Native `seat0` Session, Steam Installer, & Peripherals (T26–T28)** — Interactive `sudo` & GNOME Polkit password dialogs restored (`NOPASSWD` removed), `u2604-install-steam` online Valve CDN installer (zero binary redistribution), Wine/Hangover CJK/HiDPI polish, USB passthrough/kbuild metadata, and persistent China mirrors (`223.5.5.5,119.29.29.29`).

### `v1.1.0` (Previous Release) — PanVK container rootfs + KSU one-click module + prebuilt kABI-safe kernel

**[⬇ Go to Release `v1.1.0`](https://github.com/PECABOO/Droidspaces-Xring-O1/releases/tag/v1.1.0)**

| Asset | What it is for | Size | SHA256 |
|---|---|---|---|
| `u2604-host-oneclick-1.1.0.zip` | KernelSU one-click module: the 5 host daemons + `refresh-display.sh` (MaliBridge binary **not** bundled) | 1,037,299 B | `70821c366880e40375d271b68e4b64d0a9c4d2643de8171f8218e2edc2cc6b56` |
| `ubuntu2604-xring-o1-panvk-public-rootfs.tar.xz` | cleaned public container rootfs — **Droidspaces App "Import rootfs" one-click import** format | 1,595,691,468 B | `08da79008aa10bc1e1fccd0b151d0552ac2018784f8e944200a6d217d7c53618` |
| `ubuntu2604-xring-o1-panvk-public-rootfs.tar.zst` | same rootfs for manual CLI import (faster to extract) | 1,979,925,049 B | `4d4884d67745206e705927a81dc8159e793afc481ab9c8f114d6d9bf17ee2059` |
| `boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img` | **prebuilt kABI-safe kernel `boot.img` (`noksu-ds`, VA=39, GKI v4 pure kernel, `ramdisk_size == 0`) — no unpacking needed, flash straight to the `boot` partition with `fastboot flash boot` or Kernel Flasher**; ⚠️ **this `boot.img` does NOT contain KernelSU (`noksu`) — KernelSU must be provided through the `init_boot` partition (LKM mode), and flashing `boot` does not affect the KernelSU already in `init_boot`**; ⚠️ **unlocked-Bootloader (BL) devices ONLY — jailbroken / locked-BL devices that flash it will be hard-bricked** | 96 MiB (100,663,296 B) | `b816785aeca1d53ebdeb0f94d09d7d08b7c6bead697a80974c9885279439157e` |
| `README-IMPORT.md` | bilingual (ZH/EN) import guide, with the de-identification list and licence attribution | 33,307 B | `de5da15314b49773036b068b76e24969c17646686191fe15c9691fe691578bae` |
| `container.config.template` | de-identified container config template (`static_nat_ip` and `uuid` blanked) | 3,582 B | `02e362aa99faaa81eb3b3d902cbc3465bf6a90bada89b627dc0f9a7cddbf30a5` |
| `SHA256SUMS` | checksums of the six public files above | 623 B | `5a4ef20d29b9059daff2d7a19b7d4672dc3073d369b0157a68d5c3117fcd4cd7` |

> [!CAUTION]
> **⚠️ `boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img` may ONLY be flashed on devices
> with an unlocked Bootloader (BL); jailbroken / temporary-root devices with a locked BL must
> NEVER flash this kernel — it triggers an AVB verification failure and hard-bricks the device!**
>
> **🔑 This `boot.img` does NOT contain KernelSU (a `noksu` clean kernel) — KernelSU must be
> provided through the `init_boot` partition (LKM mode); flashing the `boot` partition does not
> affect the KernelSU you already have in `init_boot`.**
>
> See the [“Quick start” walkthrough](#快速上手简易使用教程) above for the full flashing flow.

Verify after downloading:

```bash
sha256sum -c SHA256SUMS      # all 6 entries OK
```

> [!NOTE]
> **No-flash-`boot` LKM route (supports locked-Bootloader temporary-root devices — verified on-device ✅)**
>
> You can use this repository's `v1.1.0` Ubuntu 26.04 rootfs and host module **without flashing `boot`**: install an antibrick KernelSU module from our sister repository **[`PECABOO/XringO1-Droidspaces-LKM`](https://github.com/PECABOO/XringO1-Droidspaces-LKM)** (co-authored with `@ayyy7128`, Release **[`v1.2.6-antibrick`](https://github.com/PECABOO/XringO1-Droidspaces-LKM/releases/tag/v1.2.6-antibrick)**), **skip Step 2 (kernel flashing) completely**, and follow Steps 3–6:
>
> - **Enhanced tier `v1.2.6-antibrick` (recommended)**: restores real `USER_NS` / `bwrap` (`droidspaces check` **35/35**), includes the 16B kCFI stub, `css_rstat_flush` guard, and kernel-level `PIDFD_GET_USER_NAMESPACE` support — **fresh Ubuntu 26.04 (systemd 259) containers work out of the box with zero `233` workarounds**; defaults to `mode=l0` (boot preflight only, tap "Run" in KernelSU after each reboot to activate);
> - **Stable tier `stable-nouserns-v1.2.6`**: no `USER_NS`, only 15 kernel hooks, auto-loads at boot (`34/35`, GNOME 50 desktop verified); bundles `bin/ds-fix-container-systemd` so fresh Ubuntu 26.04 containers fix `233/RUNTIME_DIRECTORY` with one command.
>
> **⚠️ Important**: Do **NOT** additionally flash this repository's `boot.img` when using the LKM route (flashing `boot` on a locked-BL device triggers an AVB failure and hard-bricks the device). The two LKM tiers are mutually exclusive and must never be enabled simultaneously.
>
> Full comparison, SHA-256 checksums, and maintenance commands: **[`docs/no-flash-boot-lkm-guide.md`](docs/no-flash-boot-lkm-guide.md#english)** · Original CoolApk post by `@ayyy7128`: https://www.coolapk.com/feed/75402077?s=NjgxMTEzNTQzNmZlNDZnNmIxNmIxMTV6a1673

**`v1.1.0` highlights**

- **PanVK 16-core direct-drive open-source graphics stack** — the rootfs's primary GPU stack is
  `GPU_STACK=panvk` (Mali-G925-Immortalis **MC16**, all 16 cores), pure open-source Mesa / PanVK
  driving the GPU directly, so **nothing is needed on the host side for graphics**.
- **KSU one-click module** `u2604-host-oneclick-1.1.0.zip` — a single zip deploys all 5 host daemons;
  includes magnetic-keyboard **touchpad `EVIOCGRAB` exclusive locking** (grabs only while the
  container bridge is connected ∧ the consumer is in the foreground ∧ the screen is on, otherwise it
  immediately `EVIOCREVOKE`s back to HyperOS), plus the **`refresh-display.sh` fix**: the new
  `attached()` check requires **≥2 ESTABLISHED** connections on the broker *and* a live consumer
  process, which fixes "consumer force-stopped by HyperOS but still judged already attached → no
  presenter on the desktop, never self-healing".
- **Control-centre brightness slider fix** — the in-house GNOME Shell extension
  `android-brightness@u2604` renders full-width with `colSpan=2`, **immediately below the volume
  slider**, instead of being squeezed into a narrow strip on the right.
- **Droidspaces App `.tar.xz` one-click import** — push `…-public-rootfs.tar.xz` to the tablet, tap
  **Import rootfs** in the App, and it creates the 64 GB sparse ext4, extracts and runs
  `post_extract_fixes.sh` for you; `zstd` / GNU `tar` are no longer needed on the PC side.

**Nightly optimisation addendum (2026-12-07, `u2604-host-oneclick-1.1.0.zip` updated in place)**

- **Mesa baselines synced to the latest upstream** — both branches were rebased and every benchmark
  and functional check was redone on the new baseline:
  - **PanVK `xring-o1` → `d840285`**, based on `Alhkxsj/mesa@main 8a8f36e` (6 commits).
    **`PANVK_KBASE_WAIT_WFE` stays opt-in** (off by default, `=1` enables it).
  - **Native Panfrost `xring-o1-native-panfrost` → `7e6aeeb`**, based on
    `Alhkxsj/mesa@panfrost-9300 b3f0e42` (5 commits), with **GL 4.6 extension unlock** and
    **Valhall v13+ `DCD_FLAGS_2` HSR**, plus `main@8a8f36e`'s KRAID compiler and the
    `1eb9b80` Wave 1 kbase tuning.
- **PanVK: WFE wait stays opt-in** (`d840285`, `panfrost/kbase: keep the AArch64 WFE wait opt-in`) —
  `PANVK_KBASE_WAIT_WFE` had defaulted to on. On kbase 1.30 / MC16 CSF the WFE halt inside
  `kbase_csf_wait()` is released by the **kernel completion interrupt**, not by the userspace seqno
  poll, so the 250 µs poll window degenerated into a ~19–25 µs sleep paid every frame: vkmark
  headless clear 27.4k → 18.5k, cube 33.6k → 22.8k, while GPU-bound scenes (phong/cel) lost only
  ~3%. Restored to opt-in (`PANVK_KBASE_WAIT_WFE=1` enables it); after the rebase `vkmark headless`
  is level with the baseline (`−0.41%`, `clear +0.04%` / `cube −0.21%`), **zero WFE regression**.
- **Native Panfrost: program Valhall v13+ `DCD_FLAGS_2`** (`7e6aeeb`, `xring-o1: program Valhall v13+
  DCD_FLAGS_2 instead of zeroing it`) — `csf_emit_draw_state()` used to write a literal zero to IDVS
  `DCD2`. `DCD_FLAGS_2` carries the HSR prepass controls (`hsr_can_cull`, `hsr_update_operation`,
  `hsr_prepass_kill_operation`, `enable_varying_shading_in_pre_pass`) plus the read/write masks and
  the no-shader-depth/stencil-read hints, so hard-coding zero **permanently disabled HSR
  hierarchical culling**. It is now filled from the fragment metadata the compiler already collects
  (`fs.hsr.*`, `outputs_written`, `writes_coverage`, `can_discard`, `sidefx`) and the early-Z
  decision, mirroring PanVK's `build_dcd_flags()`. Same-binary ABBA (Mali-G925 MC16, Wayland
  800×600): **refract +42.4% (t=+14.80), terrain +28.5% (t=+20.29)**, shadow unchanged (as
  expected); `glmark2 --validate` and dmesg stay clean. Behaviour is unchanged on `PAN_ARCH < 13`.
- **Incremental gain from rebasing onto `b3f0e42`** — Native Panfrost `68da515 → 7e6aeeb`, same-machine
  ABBA (Wayland 800×600, per-scene n=4 interleaved): **`refract` gains a further `+15.41%`
  (Welch `t=+7.42`, highly significant)**, `shadow +6.59%`, `terrain +4.96%` — all three key scenes
  positive, **zero regressions**. The 8-scene total goes **`2,410 → 2,476` (`+2.57%`)**.
  `PANFROST_KBASE_LOG_SYNC=1` re-confirms `async_ok=1 fallback_cpu_wait=0`: the async KCPU
  `sync_file` path is hit 100% of the time with no CPU-blocking fallback.
- **Head-to-head: native driver leads the Zink translation layer by `+35.05%`** — same session, same
  Wayland compositor, same 8 scenes (`duration=3.0`): **Native Panfrost `7e6aeeb` totals `2,476`**
  vs **PanVK+Zink `d840285` `1,833`**, i.e. **7 wins out of 8 scenes**. The largest gaps are the
  geometry/lighting-heavy scenes `ideas +340.9%`, `terrain +105.1%` and `bump +42.3%`; the only loss
  is `refract −8.10%`. This is the structural advantage of driving the hardware directly instead of
  going through Zink's translation layer.
- **Three-layer guard hardening** — gpufreq boost is now the chain `gpufreq-boost-watchdog.sh` →
  `gpufreq-boost-supervisor.sh` → `u2604-gpufreq-boostd`. The watchdog blocks in `wait` (zero idle
  cost) and restarts a supervisor killed by SIGKILL, lmkd reclaim or cgroup teardown; when a live
  supervisor already exists it attaches to it instead of starting a rival, so the two layers cannot
  restart each other forever. The supervisor owns an atomic `mkdir` lock directory and restarts its
  child with 1/2/4/8/16/30 s exponential backoff. `u2604-gpufreq-boostd` now sets `SIGHUP` to
  `SIG_IGN` instead of stopping on it (a session/cgroup hangup no longer kills the daemon); only
  `TERM`/`INT` mean stop. Every path signals exact PIDs only — no `pkill`, no `killall`.

The container rootfs and the one-click module are fully documented in
[`docs/README-IMPORT.md`](docs/README-IMPORT.md) (bilingual import guide, with the
de-identification list and licence attribution).

### `v1.0.0` — prebuilt GKI 6.18.21 kABI-safe kernel (original release) + `niri-anland` route `.deb`s

> **Legacy / optional historical route:** `niri-anland` was the early comparison desktop; the
> primary desktop is **GNOME 50 + `mutter-anland` 50.1** (built into the `v1.1.0` rootfs). The
> three `.deb`s below are kept on `v1.0.0` as historical assets only; primary-route users do
> not need them.

**`v1.1.0`'s kernel asset is now a directly flashable `boot.img`**
(`boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img`, a GKI v4 pure-kernel image with
`ramdisk_size == 0`, no unpacking needed); `v1.0.0` still keeps the original AnyKernel3 zip plus
the three `niri-anland` route `.deb`s:

| Asset | What it is |
|---|---|
| `ak3-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.zip` | AnyKernel3 flashable kernel package (`noksu-ds`, VA=39) — **only on `v1.0.0`; `v1.1.0` now ships the directly flashable `boot-…img` image instead**; ⚠️ unlocked-BL devices ONLY, jailbroken / locked-BL devices will be hard-bricked |
| `niri-anland_26.4.0.anland5-1_arm64.deb` | native ARM64 `niri-anland` compositor |
| `xwayland-satellite_0.8.3.anland5-1_arm64.deb` | Xwayland rootless satellite |
| `xwayland_24.1.10-1_arm64.deb` | matching Xwayland server |

> The `v1.1.0` PanVK rootfs ships the 5-patch `libmutter-18.so.0.0.0` (incl. on-demand present
> `ANLAND_ON_DEMAND_PRESENT`) and the smart-wrapper `Xwayland 2:24.1.10-1` built in, so it does
> **not** need the three `.deb`s above; those are the assets for the `niri-anland` route.

Kernel `Image` SHA256 (also embedded in `ci-out` summary):

```
721e206940f962c3cb9c04dacd06100943801462251be8da62618ee315f8bb39
```

The three `.deb`s are built by [`container/niri-anland/build-niri-ubuntu2604.sh`](container/niri-anland/build-niri-ubuntu2604.sh);
the kernel is built by applying the kABI patch and the CI changes described in [`kernel/dijun-ci-config.md`](kernel/dijun-ci-config.md)
to `shu0011/dijun-kernel-ci` @ `298abc34` and running its CI.

---

## Reproduction guide

Every step below maps to a script in this repo. Nothing is left as "and then magic happens".

### 0. Prerequisites

```bash
# host tooling
sudo apt install -y android-tools-adb android-tools-fastboot python3 bpftool \
                    magiskboot build-essential

# device: KernelSU working, boot_b already backed up
adb shell su -c 'dd if=/dev/block/by-name/boot_b of=/sdcard/boot_b.stock.img'
adb pull /sdcard/boot_b.stock.img
```

### 1. Build and flash the kernel → [`kernel/README.md`](kernel/README.md)

```bash
# a) apply the CI patch on top of upstream
git clone https://github.com/shu0011/dijun-kernel-ci && cd dijun-kernel-ci
git checkout 298abc34
git apply /path/to/repo/kernel/patches/001.GKI-6.12-or-above-fix_sysvipc_kabi.patch
# 然后按 kernel/dijun-ci-config.md 调整你的 CI fork

# b) run the noksu-ds workflow, collect ci-out/noksu-ds/out/

# c) gate it — this must print FINAL GATE: PASS
python3 /path/to/repo/kernel/verify-kernel-artifact.py \
    ci-out/noksu-ds/out --variant noksu-ds --stock-dir stock

# d) repack boot.img (strips the bogus kernel_dtb, verifies round-trip)
/path/to/repo/kernel/repack-boot.sh \
    --stock boot_b.stock.img \
    --kernel ci-out/noksu-ds/out/Image \
    --out new-boot.img \
    --expect-sha256 721e206940f962c3cb9c04dacd06100943801462251be8da62618ee315f8bb39

# e) flash
adb reboot bootloader
fastboot flash boot_b new-boot.img
fastboot reboot
```

The kernel patch and its three make-or-break switches
(`KBUILD_GENDWARFKSYMS_STABLE=1`, `MODVERSIONS=y`, `MODULE_SCMVERSION=y`) are explained in
[`kernel/README.md`](kernel/README.md).

### 2. Install Droidspaces + Anland → [`host/README.md`](host/README.md)

```bash
# extract binaries + boot module from the Droidspaces APK; MUST use Anland 5.19 compat build
# (https://github.com/collegeming/xring-o3-droidspaces-package/releases -> anland-consumer-compat-5.19.apk)
STAGE=/data/local/tmp/ds-install
adb shell su -c "mkdir -p $STAGE"
adb push droidspaces-aarch64 busybox-aarch64 boot-module anland-consumer-compat-5.19.apk "$STAGE/"

adb push host/install-droidspaces.sh /data/local/tmp/
adb shell su -c 'sh /data/local/tmp/install-droidspaces.sh \
    --stage /data/local/tmp/ds-install \
    --anland-apk /data/local/tmp/ds-install/anland-consumer-compat-5.19.apk'

# reboot so the boot module starts droidspacesd in the right SELinux context
adb reboot
adb shell su -c '/data/local/Droidspaces/bin/droidspaces check'   # expect 10/10 MUST + 9/10 RECOMMENDED + 9/9 OPTIONAL
```

### 3. Create the Ubuntu 26.04 container → [`host/README.md`](host/README.md)

```bash
STAGE=/data/local/tmp/ds-u2604-stage
adb shell su -c "mkdir -p $STAGE"
adb push ubuntu-26.04-resolute-arm64-rootfs.tar.xz "$STAGE/rootfs.tar.xz"
adb push post_extract_fixes.sh "$STAGE/"

adb push host/create-ubuntu2604.sh /data/local/tmp/
adb shell su -c 'sh /data/local/tmp/create-ubuntu2604.sh \
    --stage /data/local/tmp/ds-u2604-stage --name ubuntu2604 --size-gb 32'
```

### 4. Start the MaliBridge host supervisor → [`host/README.md`](host/README.md)

```bash
STAGE=/data/local/tmp/ds-mali-stage
adb shell su -c "mkdir -p $STAGE"
adb push vkbridge-server "$STAGE/"       # from xring-o3-mali-host-2026.11.08-2.tar.zst
adb push host/ksu-module/u2604_mali_host /data/local/tmp/u2604_mali_host
adb shell su -c 'sh /data/local/tmp/u2604_mali_host/install-host-mali.sh --stage /data/local/tmp/ds-mali-stage'
```

### 5. Install the Mali GPU stack → [`container/README.md`](container/README.md)

```bash
adb push container/libgbm-shim/shim.c /data/local/tmp/
DS=/data/local/Droidspaces/bin/droidspaces
adb shell su -c "$DS -n ubuntu2604 run -- bash /opt/mb-sock/setup-mali-stack.sh --stage /opt/mb-sock"
# expect: Vulkan 1.3.278 Mali-G925-Immortalis r49p1 · Zink OpenGL 4.6 Core
```

### 6. Desktop (primary is built in; the build commands below are the legacy comparison route)

> The primary **GNOME 50 + `mutter-anland` 50.1** desktop already ships inside the `v1.1.0`
> rootfs and works out of the box — no build needed; to rebuild it see
> [`container/mutter-anland/README.md`](container/mutter-anland/README.md).
> The commands below build the early `niri-anland` comparison route (legacy, optional):

```bash
adb push container/niri-anland /data/local/tmp/niri-anland
adb shell su -c "$DS -n ubuntu2604 run -- su - ubuntu -c \
    'bash /opt/mb-sock/build-niri-ubuntu2604.sh --src /opt/mb-sock/anland-patched.tar.gz'"

# install the session wrapper + unit, then start it
adb shell su -c "$DS -n ubuntu2604 run -- bash -lc '
    install -m 755 /opt/mb-sock/ubuntu2604-desktop-session /usr/local/bin/
    install -m 644 /opt/mb-sock/desktop-session.service /etc/systemd/system/
    install -m 644 /opt/mb-sock/config.kdl /home/ubuntu/.config/niri/config.kdl
    systemctl daemon-reload && systemctl enable --now desktop-session.service
    systemctl status desktop-session.service --no-pager -l'"
```

### 7. Install Wine + DXVK & native ARM64 Steam → [`container/README.md`](container/README.md) · [`container/steam/README.md`](container/steam/README.md)

```bash
adb shell su -c "$DS -n ubuntu2604 run -- bash /opt/mb-sock/setup-wine-dxvk.sh --stage /opt/mb-sock"

# manual re-verify at any time
adb shell su -c "$DS -n ubuntu2604 run -- su - ubuntu -c \
    'HODLL=wowbox64.dll wine-mali Z:\\tmp\\dxvk_probe_x86.exe'"
adb shell su -c "$DS -n ubuntu2604 run -- su - ubuntu -c \
    'wine64-box Z:\\tmp\\dxvk_probe_x64.exe'"

# Native ARM64 Steam one-click setup (zero Valve binaries redistributed; configures steam-panvk, official icon & Hangover 11.16 compat layer)
sudo bash container/steam/deploy-steam-installer.sh
u2604-install-steam
```

### 8. (Optional) Re-run the GPU buffer experiments → [`repro/README.md`](repro/README.md)

```bash
bash repro/dmabuf-test/run.sh                      # dma-buf -> VkImage import, pixel-verified
python3 repro/panvk/kbase-ioctl-fix.py <so> --check # PanVK ioctl-number sanity check
```

---

## Rollback & safety

**Before flashing anything**, make sure you have a readable `boot_b` backup:

```bash
adb shell su -c 'dd if=/dev/block/by-name/boot_b of=/sdcard/boot_b.stock.img'
adb pull /sdcard/boot_b.stock.img
sha256sum boot_b.stock.img      # record it
```

**Rollback, any time, any reason:**

```bash
adb reboot bootloader
fastboot flash boot_b boot_b.stock.img
fastboot reboot
```

Safety properties of this project:

| Property | Why it matters |
|---|---|
| `boot_a` is never touched | last-resort fallback slot |
| `init_boot` is never touched | the KernelSU LKM survives any kernel rollback |
| Kernel only replaces `boot`'s `kernel` payload | the ramdisk is not re-signed or modified |
| `repack-boot.sh` round-trip verifies SHA256 | a corrupt repack can never reach the device silently |
| `verify-kernel-artifact.py` gates on 2786 CRCs + BTF + config | refuses to pass a build that would bootloop |
| No partition is resized, no `fastboot -w`, no `flashall` | no data loss path exists in these scripts |

---

## Key engineering pitfalls & solutions

### 1. `magiskboot`'s `kernel` / `kernel_dtb` split on 6.18 — two ways to bootloop

On GKI 6.18 the boot image's kernel payload is a **single** uncompressed arm64 `Image`
(kernel text plus appended FDTs — 43,731,456 B on jinghu). `magiskboot unpack` does not keep
it whole; it heuristically splits it via a DTB scan:

```
kernel      = 22,482,816 B
kernel_dtb  = 21,248,640 B      # KERNEL_SZ = their sum
```

Both halves are load-bearing. The split point is an artifact of magiskboot's scan, not a real
boundary — which creates **two independent bootloop paths**:

| Mistake | What happens |
|---|---|
| `rm kernel_dtb`, then repack the **original** `kernel` | `KERNEL_SZ` collapses to 22,482,816 → `Image` is **truncated** → bootloop |
| Write the new `Image` into `kernel` but **leave** `kernel_dtb` | `KERNEL_SZ` becomes 43,731,456 + 21,248,640 → payload **duplicated** → corrupt |

**The only correct combination is both**: remove `kernel_dtb` *and* install the complete
`Image` as `kernel`. magiskboot then re-splits the new Image itself and `KERNEL_SZ` comes out
right again.

Because the split is lossless, the invariant that must hold after repacking is:

```
sha256(cat kernel kernel_dtb) == sha256(Image)
```

[`kernel/repack-boot.sh`](kernel/repack-boot.sh) enforces exactly that before it will emit an
image — comparing only `kernel` would be wrong (it is a heuristic fragment), and comparing
only sizes would miss content corruption. Verified end to end: feeding it a stock `boot.img`
and the built `Image` reproduces the known-good reference image **byte for byte**
(`b816785a…`), while the truncated path yields `b5b58f0b…` and is rejected.

### 2. `KBUILD_GENDWARFKSYMS_STABLE=1` is not optional

The official Droidspaces patch wraps the moved members in
`union { char __kabi_ignored_0; struct sysv_sem sysvsem; }`. That `__kabi_ignored` prefix is
honoured **only** in stable mode — `scripts/gendwarfksyms/dwarf.c` starts
`is_kabi_ignored()` with `if (!stable) return false;`.

Without `export KBUILD_GENDWARFKSYMS_STABLE=1`:

- the patch still *applies* cleanly,
- the layout is still *correct* at runtime,
- but `task_struct`'s type string changes, so **every** exported symbol whose signature
  mentions `struct task_struct *` gets a new CRC (WildKernels measured **6,388** drifting
  symbols on 6.18), and every vendor module refuses to load.

`verify-kernel-artifact.py` therefore asserts the literal string
`KBUILD_GENDWARFKSYMS_STABLE=1` appears in `build.log`.

### 3. `adbd` cgroup reaping kills the GPU bridge — `PR_SET_PDEATHSIG`

`vkbridge-server` sets `PR_SET_PDEATHSIG`, so the kernel SIGKILLs it the instant its parent
dies. Under `adb shell su -c '...'` the parent is the adbd session, and Android reaps the
whole per-session cgroup when adb disconnects. The bridge vanishes mid-frame and container
Vulkan clients get `ECONNRESET` or hang.

**Fix, two parts, both required:**

1. A supervisor that **never exits**, so PDEATHSIG never fires, and that re-execs the server
   if it dies for any other reason.
2. Move both supervisor and server into the **root cgroup** by writing their PIDs to
   `/sys/fs/cgroup/cgroup.procs`, so per-session reaping cannot reach them.

Plus `oom_score_adj=0` so LMKD does not pick the GPU bridge during memory pressure.
> Since v1.2.1 the host module no longer bundles or installs that optional third-party GPU bridge supervisor; see [`host/ksu-module/u2604_mali_host/README.md`](host/ksu-module/u2604_mali_host/README.md) for the host daemon layout.

### 4. Relative-path Vulkan ICD silently fails

The ICD JSON shipped in the Mali stack bundle uses:

```json
{ "ICD": { "library_path": "../../../vkbridge/libvulkan_droidbridge.so" } }
```

The Vulkan loader resolves a relative `library_path` **against the process CWD**, not against
the JSON's own directory. It works from one directory and returns
`VK_ERROR_INCOMPATIBLE_DRIVER` from everywhere else — with no hint about why.

**Fix:** always install an **absolute-path** ICD into the system ICD dir:

```json
// /usr/share/vulkan/icd.d/90-droidbridge.json
{ "ICD": { "library_path": "/opt/mali-stack/current/vkbridge/libvulkan_droidbridge.so",
           "api_version": "1.4.341" } }
```

### 5. `sd-notify 0.5` API change breaks `xwayland-satellite`

`xwayland-satellite` calls the 0.4 API:

```rust
sd_notify::notify(true, &[b"READY=1"])   // 0.4: first arg is unset_environment
```

`sd-notify 0.5` dropped that `bool`. Ubuntu 26.04 ships 0.5, so the build dies with `E0061`
(wrong number of arguments). The fix is a single idempotent `sed` (0.5 always unsets, so
dropping the flag is behaviourally equivalent):

```bash
sed -i -E 's|sd_notify::notify\([[:space:]]*(true|false)[[:space:]]*,[[:space:]]*&|sd_notify::notify(\&|g' "$SAT_LIB"
```

Handled in [`container/niri-anland/build-niri-ubuntu2604.sh`](container/niri-anland/build-niri-ubuntu2604.sh).

### 6. `WINEDLLOVERRIDES="mscoree,mshtml="` prevents a hang, not just noise

On first `wineboot --init` Wine tries to download and run the Mono/Gecko installers. In a
headless container this hangs forever — `wineboot` never returns and the prefix is left
half-initialised. Disabling those two components is required for a scripted setup, and D3D
applications never need them.

### 7. Hangover's `libarm64ecfex.dll` executes `HLT #1` on x86_64

ARM64EC is **not** a general x86_64 CPU. Hand Hangover's emulation layer a 64-bit x86
instruction stream and it executes `HLT #1`, terminating the process. This is why 64-bit
Windows binaries **cannot** go through Hangover at all.

### 8. apt's Box64 0.3.8 crashes on a 39-bit VA

XRING O1 runs `VA_BITS=39` (512 GB user range). Ubuntu 26.04's packaged `box64` is **0.3.8**,
which assumes a 48-bit address space — the moment a guest maps above 512 GB you get
`SIGSEGV` in the dynarec or `SIGILL` from a bad trampoline. **Box64 v0.4.5** is VA-aware and
is built from source by `setup-wine-dxvk.sh`.

**And `wineserver` itself is x86_64** in the portable Wine build, so it needs the same
treatment. Without `WINESERVER=/opt/wine-x64/bin/wineserver-box`, every `wine` call blocks
forever waiting for a server that never starts (or dies with `Exec format error`).

### 9. `libgbm.so.1` in the Mali stack hardcodes an Arch build path

The bundled shim `dlopen()`s `/opt/mesa-kopper-retire-42194036783/candidate/usr/lib/libgbm.so.1.0.0`,
which does not exist on Ubuntu 26.04. `gbm_create_device()` returns NULL and every
EGL/GLES client (zink, niri, Xwayland) dies with "failed to create gbm device".

**Fix:** rebuild an equivalent forwarding shim against the distro's own libgbm.
[`container/libgbm-shim/shim.c`](container/libgbm-shim/shim.c) exports the same **38**
symbols (verified 38/38 against the shipped binary, no gaps, no extras) and takes the real
library path as a compile-time constant.

### 10. There is no `renderD*` node — `card0` must be created by hand

Droidspaces' `--gpu` mirror table scans `/dev/dri` for the **`renderD` prefix only**, so
`card0` is never mirrored into the container. XRING O1 has no render node at all. The
container must create it itself:

```sh
mknod /dev/dri/card0 c 226 0 && chmod 0666 /dev/dri/card0
```

Wired into `xring-card0.service` with `DefaultDependencies=no` / `Before=graphical.target`.

### 11. `xring_gralloc` returns `stride=0` for stock Anland v5.24 (`usage=0x900`)

Stock `Anland-v5.24.apk` connects its `SurfaceView` via `ANW_API_CPU` without setting a producer
CPU usage flag, so `xring_gralloc` allocates a valid linear `RGBA_8888` buffer
(`3200×2136×4 = 27,340,800 B`, `afbc header page num 0`) with `usage=0x900` — **but returns
`anb->stride == 0`**. Stock Anland rejects it with:

```text
E Anland : buffer format/stride mismatch: requested=1 actual=1 stride=0
E Anland : only collected 0/4
```

**Fix:** use **`anland-consumer-compat-5.19.apk`** (from [`collegeming/xring-o3-droidspaces-package` Releases](https://github.com/collegeming/xring-o3-droidspaces-package/releases),
tag `anland-consumer-compat-5.19`, which falls back `stride=0 → width` and preserves
`SecondaryActivity` — using other versions prevents **Droidspaces from directly launching the Anland desktop**), and set `ANLAND_PRESENT_BACKEND=legacy` + `ANLAND_SKIP_IMPLICIT_SYNC_WAIT=1`
in the (legacy `niri-anland` route's) session wrapper
[`container/niri-anland/ubuntu2604-desktop-session`](container/niri-anland/ubuntu2604-desktop-session).
Note that `niri-anland` (and the primary desktop) name the virtual output **`anland-0`** (not `Anland-1`).

---

## Credits & upstream

This project stands entirely on other people's work.

| Project | Role | Link |
|---|---|---|
| **Droidspaces-OSS** (`ravindu644`) | the container runtime, its GKI kABI patches, `post_extract_fixes.sh`, and the whole Android-side model | [ravindu644/Droidspaces-OSS](https://github.com/ravindu644/Droidspaces-OSS) |
| **dijun-kernel-ci** (`shu0011`) | the GKI 6.18 CI that builds a CRC-faithful kernel; this repo's patch is diffed against `298abc34` | [shu0011/dijun-kernel-ci](https://github.com/shu0011/dijun-kernel-ci) |
| **xring-o3-droidspaces-package** (`collegeming`) | the O3 Mali stack bundle, MaliBridge host server, and the Anland consumer compat build | [collegeming/xring-o3-droidspaces-package](https://github.com/collegeming/xring-o3-droidspaces-package) |
| **anland** (`SuperTurtleDev`) | the display broker and the niri producer whose build recipe produces the desktop `.deb`s | [SuperTurtleDev/anland](https://github.com/SuperTurtleDev/anland) |
| **MaliBridge** | the Vulkan bridge (`libvulkan_droidbridge.so`) that carries Mali into a glibc container | see the O3 package above |
| **hangover** (`AndreRH`) | ARM64 Wine with the `wowbox64` / `libwow64fex` / `libarm64ecfex` WoW64 thunks | [AndreRH/hangover](https://github.com/AndreRH/hangover) |
| **box64** (`ptitSeb`) | the x86 / x86_64 dynarec; v0.4.5 is the first VA-39-safe release | [ptitSeb/box64](https://github.com/ptitSeb/box64) |
| **dxvk** (`doitsujin`) | D3D8/9/10/11 → Vulkan translation, three architectures | [doitsujin/dxvk](https://github.com/doitsujin/dxvk) |

Additional upstreams used but not vendored: [niri](https://github.com/YaLTeR/niri),
[Smithay](https://github.com/Smithay/Smithay),
[xwayland-satellite](https://github.com/Supreeeme/xwayland-satellite),
[KernelSU](https://github.com/tiann/KernelSU),
[Mesa](https://gitlab.freedesktop.org/mesa/mesa),
[AnyKernel3](https://github.com/osm0sis/AnyKernel3),
[mali-panvk](https://github.com/JimVulkan/mali-panvk).

---

## License

[GPL-3.0](LICENSE).

This repository contains only original scripts, patches and documentation, plus sanitized
copies of documents authored for this project. No third-party binaries are redistributed
here; the release assets are built from the upstream sources listed above and remain under
their respective licenses (Droidspaces-OSS and MaliBridge are GPL-3.0; Hangover, Box64 and
DXVK carry their own).

## Contributing

Issues and PRs welcome, especially:

- CRC/BTF results from other `jinghu` firmware builds,
- on-device confirmation of the final Anland root-authorization step,
- equivalent recipes for sibling XRING O1 devices (`dijun`, `violin`).

When reporting, please include `uname -r`, `droidspaces version`, and the output of
`python3 kernel/verify-kernel-artifact.py`.

---

<a id="disclaimer-en"></a>
## ⚠️ Disclaimer

> **Please read this entire Disclaimer carefully before downloading, compiling, flashing, installing, running, or referencing any content (including Release assets and external links) in this repository. Accessing, using, redistributing, or relying on any material herein constitutes your full understanding of all risks and unconditional acceptance of every term below; if you disagree with any part, stop immediately and delete all related files.**

1. **Unofficial Status & Non-Affiliation**: This is strictly an unofficial, community research and experimental project with **no official affiliation, partnership, authorization, sponsorship, or endorsement from Xiaomi, XRING, ARM, Google, Android, the Linux Kernel community, Canonical / Ubuntu, Valve / Steam, KernelSU, Droidspaces, Anland, Coolapk, or any hardware/software vendor or third-party author**. All trademarks and product names belong to their respective owners.
2. **Extreme Risks & Irreversible Damage**: This repository involves **custom kernels, flashing `boot` / `init_boot` partitions, loading third-party kernel modules (LKMs), Bootloader unlocking, temporary-root / privilege-escalation workflows, SELinux policy/permissive adjustments, and low-level container/GPU stacks**, which may cause **permanent hardware bricking (including AVB failures), bootloops, kernel panics / Oopses / cold resets, invalidated Android FBE encryption keys, permanent unrecoverable data loss, abnormal heat, and hardware degradation or damage**.
3. **Warranty, OTA & App Ecosystem Impact**: These operations may **void manufacturer warranty and after-sales service, break OTA updates (or brick upon OTA), degrade or break TEE / Play Integrity / SafetyNet / Widevine L1, and cause banking, payment, government, enterprise MDM, or anti-cheat gaming apps to refuse to run or ban accounts**.
4. **Third-Party Links, Privilege-Escalation Methods & Components**: External community posts (including the Coolapk temporary-root reference post), third-party APKs (such as `anland-consumer-compat-5.19.apk`), third-party kernels, binaries, toolchains, and compatibility layers are independently published by third parties. **This project neither audits nor endorses them** and disclaims all responsibility for content changes, link breakage, tampering, device damage, privacy leaks, financial loss, or account penalties arising from their use.
5. **Weakened Security Boundaries & Production Device Prohibition**: Root / temporary-root access, SELinux modifications, and container privilege flags (such as `noseccomp`) **materially weaken Android's native security sandbox**. **Do NOT use this project on a primary/daily-driver device, sole communication device, or any device containing unbacked-up personal, financial, or confidential work data.** Always make complete offline backups of personal data and stock `boot` / `init_boot` partitions and ensure you can independently unbrick your device.
6. **Lawful Use & No Circumvention**: This project ships **no** proprietary vendor binaries and **must NOT** be used for unlawful purposes, unauthorized access/escalation, or circumventing DRM, anti-cheat systems, licensing checks, or payment mechanisms. Compatibility layers (Wine / DXVK / Box64 / Hangover) are strictly for running software you legally own or are authorized to use.
7. **"AS IS", Complete Warranty Disclaimer & Limitation of Liability**: TO THE MAXIMUM EXTENT PERMITTED BY APPLICABLE LAW, ALL CODE, SCRIPTS, PATCHES, IMAGES, DOCUMENTATION, AND DISCUSSION REPLIES ARE PROVIDED **"AS IS"** AND **"AS AVAILABLE"** WITHOUT ANY EXPRESS, IMPLIED, OR STATUTORY WARRANTIES (INCLUDING MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE, ACCURACY, STABILITY, ONGOING MAINTENANCE, OR NON-INFRINGEMENT). UNDER NO LEGAL THEORY (CONTRACT, TORT INCLUDING NEGLIGENCE, STRICT LIABILITY, OR OTHERWISE) SHALL THE AUTHORS OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, PUNITIVE, OR CONSEQUENTIAL DAMAGES (INCLUDING REPAIR/REPLACEMENT COSTS, DATA LOSS, DOWNTIME, LOST PROFITS, ACCOUNT BANS, OR THIRD-PARTY CLAIMS). **YOU ASSUME 100% OF ALL RISKS AND LEGAL/FINANCIAL RESPONSIBILITY.**
8. **Intellectual Property & Takedown**: If any rights holder believes that content or external links in this repository infringe their legitimate rights, please contact us via GitHub Issues with clear details, and we will promptly remove or adjust the relevant content upon verification.

Full bilingual terms are also maintained in [`DISCLAIMER.md`](DISCLAIMER.md).

## 许可证

- 本仓库自有代码与文档：**GPL-3.0**（见 [`LICENSE`](LICENSE)）。
- 仓库内含**第三方补丁**，各自遵循其上游许可，**不适用**本仓库的 GPL-3.0：
  内核补丁 <code>GPL-2.0-only</code>、mutter 补丁 <code>GPL-2.0-or-later</code>、
  Mesa 补丁 <code>MIT</code>、xwayland-satellite 相关 <code>MPL-2.0</code>。
- 逐文件对照表见 [`LICENSES.md`](LICENSES.md)。

## References & Acknowledgements

This project builds on the public work below. To keep attribution accurate, the tables explicitly separate **actually used / direct upstreams** from **research references / optional components**. For repositories without a declared license, only concepts, documentation, and interfaces are referenced — no code is copied.

### 1. Actually used / direct upstreams

| Project | License | Role in this project |
|---|---|---|
| [ravindu644/Droidspaces-OSS](https://github.com/ravindu644/Droidspaces-OSS) | GPL-3.0 | Container runtime (APK, CLI, KSU boot module; live stack updated to `v7.4.0`) |
| [shu0011/dijun-kernel-ci](https://github.com/shu0011/dijun-kernel-ci) | Undeclared | GKI 6.18 CRC-faithful kernel CI reference (see [`kernel/dijun-ci-config.md`](kernel/dijun-ci-config.md)) |
| [torvalds/linux](https://github.com/torvalds/linux) | GPL-2.0-only | Upstream Linux GKI kernel |
| [tiann/KernelSU](https://github.com/tiann/KernelSU) | GPL-3.0 | `init_boot` LKM root solution |
| [collegeming/xring-o3-droidspaces-package](https://github.com/collegeming/xring-o3-droidspaces-package) | Undeclared | Sibling XRING O3 package providing the required **`anland-consumer-compat-5.19.apk`**, and referenced for MaliBridge host stack layout and asset verification |
| [SuperTurtleDev/anland](https://github.com/SuperTurtleDev/anland) | GPL-3.0 | Anland display protocol (Wayland on Android) and `mutter-anland` patch base |
| [GNOME/mutter](https://gitlab.gnome.org/GNOME/mutter) | GPL-2.0-or-later | Direct upstream of our primary GNOME 50 `mutter-anland 50.1` desktop (on-demand present v2, hscroll inversion, touchpad bridge) |
| [mesa3d/mesa](https://gitlab.freedesktop.org/mesa/mesa) | MIT | Upstream Mesa (foundation for PanVK and Native Panfrost) |
| [Alhkxsj/mesa](https://github.com/Alhkxsj/mesa) | MIT | Mali `mali_kbase` CSF backend upstream (`main` PanVK & `panfrost-9300` Native Panfrost; upstreamed [PR #2](https://github.com/Alhkxsj/mesa/pull/2) & [PR #3](https://github.com/Alhkxsj/mesa/pull/3)) |
| [PECABOO/mesa-panvk-xring-o1](https://github.com/PECABOO/mesa-panvk-xring-o1) | MIT | Official fork of `Alhkxsj/mesa` maintained by this project for XRING O1 MC16 PanVK (`xring-o1`) & Native Panfrost (`xring-o1-native-panfrost`) |
| [eMoonT/xwayland-kbase](https://github.com/eMoonT/xwayland-kbase) | MIT | Xwayland DRI3 dma-buf passthrough for Mali `/dev/mali0` kbase (fixes X11 Vulkan `vkcube --wsi xcb` swapchain failure; upstreamed [PR #1](https://github.com/eMoonT/xwayland-kbase/pull/1) / [PR #2](https://github.com/eMoonT/xwayland-kbase/pull/2) / [PR #3](https://github.com/eMoonT/xwayland-kbase/pull/3)) |
| [xorg/xserver](https://gitlab.freedesktop.org/xorg/xserver) | MIT | Upstream Xwayland source |
| [AndreRH/hangover](https://github.com/AndreRH/hangover) | LGPL-2.1 | Native ARM64 Wine (`11.16`) used for our Steam compatibility layer (`libarm64ecfex` / `libwow64fex` / `wowbox64`) |
| [FEX-Emu/FEX](https://github.com/FEX-Emu/FEX) | MIT | x86 / x86_64 userspace emulator (used via Hangover's `libarm64ecfex.dll` / `libwow64fex.dll`) |
| [ptitSeb/box64](https://github.com/ptitSeb/box64) | MIT | x86_64 dynarec (used via Hangover's `wowbox64.dll` and early VA=39 testing) |
| [doitsujin/dxvk](https://github.com/doitsujin/dxvk) | Zlib | D3D8/9/10/11 → Vulkan translation (`v2.7.1` arm64ec verified for 600 frames on PanVK) |
| [osm0sis/AnyKernel3](https://github.com/osm0sis/AnyKernel3) | See upstream | AK3 kernel zip template used in `v1.0.0` (`v1.1.0` switched to direct `boot.img`) |

### 2. References / cross-checks / optional upstreams (not directly used in our primary GNOME image)

| Project | License | Notes |
|---|---|---|
| [JimVulkan/mali-panvk](https://github.com/JimVulkan/mali-panvk) | MIT | Earlier Mali PanVK port used only for cross-checking findings; no code merged |
| [LyraVoid/FinaSU](https://github.com/LyraVoid/FinaSU) | GPL-3.0 | KernelSU fork referenced during early research; not used on-device or in releases |
| [YaLTeR/niri](https://github.com/YaLTeR/niri) / [Supreeeme/xwayland-satellite](https://github.com/Supreeeme/xwayland-satellite) / [Smithay/Smithay](https://github.com/Smithay/Smithay) | GPL-3.0 / MPL-2.0 / MIT | Upstreams of `SuperTurtleDev/anland`'s optional `niri-anland` desktop; our primary release image uses GNOME 50 + `mutter-anland` |
| [`PECABOO/XringO1-Droidspaces-LKM`](https://github.com/PECABOO/XringO1-Droidspaces-LKM) (co-authored with `@ayyy7128`; [original CoolApk post](https://www.coolapk.com/feed/75402077?s=NjgxMTEzNTQzNmZlNDZnNmIxNmIxMTV6a1673)) | GPL-2.0 | Sister repository for the no-flash-`boot` (incl. locked-BL temp-root) dual-tier antibrick LKM route (`v1.2.6-antibrick` / `stable-nouserns-v1.2.6`, verified on-device; see [`docs/no-flash-boot-lkm-guide.md`](docs/no-flash-boot-lkm-guide.md#english)) |

Listing order does not imply ranking. If you are an author of any project above and would like your attribution updated, please open an Issue.

Full acknowledgements list: [`ACKNOWLEDGEMENTS.md`](ACKNOWLEDGEMENTS.md).

## AI 工具使用声明

本仓库的代码、脚本与文档在编写过程中使用了以下 AI 工具辅助：

- **Gemini 4 Neon / Hydrogen**
- **GLM-5.4**
- **DeepSeek V4.1-Flash** / **DeepSeek V4.0-Pro**
- **MiniMax M4**

所有 AI 辅助产出的改动均经**人工审阅**并在真机上**实测验证**后才提交；AI 不参与最终判断，
仓库内容的正确性与安全性仍由维护者负责。
