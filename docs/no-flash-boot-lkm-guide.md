<a id="top"></a>

# 免刷 `boot` LKM 双档指南（`v1.2.6-antibrick` / `stable-nouserns-v1.2.6`）

**[English Version / Jump to English](#english)** · **[返回主 README](../README.md)** · **[容器导入指南](README-IMPORT.md)**

本指南面向**不想刷写 `boot` 分区**（包括**未解锁 Bootloader 的临时 Root 设备**，以及希望保持 100% 原厂 `boot` 分区的已解锁设备）的小米平板 7 Ultra（`jinghu` / XRING O1）用户。

借助姊妹仓库 **[`PECABOO/XringO1-Droidspaces-LKM`](https://github.com/PECABOO/XringO1-Droidspaces-LKM)**（与 `@ayyy7128` 联合维护，最新 Release **[`v1.2.6-antibrick`](https://github.com/PECABOO/XringO1-Droidspaces-LKM/releases/tag/v1.2.6-antibrick)**），可在**原厂 Android 17 / GKI `6.18.21` 内核**上仅安装一个 KernelSU 模块即补齐 Droidspaces 运行环境，再配合本仓库 `v1.1.0` 的 Ubuntu 26.04 rootfs 与宿主模块点亮完整 GNOME 50 GPU 硬件加速桌面。

> [!CAUTION]
> **切勿混刷内核！** 走本指南的免刷 `boot` 路线时，**完全跳过主 README 的“第 2 步 · 刷入安全内核”**，严禁刷入 `boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img`（未解锁 BL 设备刷写 `boot` 会触发 AVB 校验失败直接变砖）。

> [!IMPORTANT]
> **Anland 版本硬性要求**：请务必安装 **[`collegeming/xring-o3-droidspaces-package` Releases](https://github.com/collegeming/xring-o3-droidspaces-package/releases)** 中的 **`5.19` 兼容版（`anland-consumer-compat-5.19.apk`）**，切勿使用其他版本，否则会导致 **Droidspaces 无法直接启动 Anland 桌面**。

> [!IMPORTANT]
> **临时 Root / 提权方案兼容提示**：若在锁 BL 临时 Root 环境下（尤其在 `jinghu` 机型）遇到容器启动日志 `exit code: 0` 但按钮立刻弹回「启动」、重启后无法启动、或开 `noseccomp` 后黑屏/应用异常，通常是所用提权方案本身不兼容。经实测，**换用该酷安帖子中的提权方案可行**：[酷安临时 Root 提权方案参考帖](https://www.coolapk.com/feed/75269099)（第三方外链，风险自负，动手前请阅读主 README 免责声明）。

---

## 1. 路线对比：直刷内核 vs 免刷 `boot`（双档）

| 维度 | 直刷 `noksu-ds` 内核（本仓库主线） | 免刷 `boot` 增强档 `v1.2.6-antibrick` | 免刷 `boot` 稳定档 `stable-nouserns-v1.2.6` |
|---|---|---|---|
| **Bootloader 要求** | 必须已解锁 BL | 原厂 `boot` 未动（**支持锁 BL 临时 Root**） | 原厂 `boot` 未动（**支持锁 BL 临时 Root**） |
| **内核形态** | 自编 kABI 安全 `boot.img` | 原厂 `boot` + 5 个 `.ko`（155 个内核 hook） | 原厂 `boot` + 4 个 `.ko`（仅 15 个内核 hook） |
| **`droidspaces check`** | 35/35 全能力（含 4 项编译期能力） | **35/35 = 100%**（真 `USER_NS` / `bwrap`） | **34/35**（无 `USER_NS` / `bwrap`） |
| **开机加载方式** | 内核原生就绪，开机即用 | 默认 `mode=l0`（开机仅预检并卸载，每次重启后在 KernelSU 点一次「运行」激活） | 开机 `boot_completed` 宽限 30 秒后由 `service.sh` **自动加载**（无「运行」按钮） |
| **Ubuntu 26.04（systemd 259）`233` 报错** | 原生无报错 | **内核层原生根治**（`patches/0006` 放行 `PIDFD_GET_USER_NAMESPACE`），官方 rootfs 开箱零命令 | 需运行内置 **`bin/ds-fix-container-systemd <容器名>`** 一次（幂等，`--revert` 可逆） |
| **GNOME 50 + GPU 桌面** | 已实证（PanVK / Native Panfrost） | **已实证**（原厂 `boot_b` + `panic_on_oops=1`） | **已实证**（原厂 `boot_b` + `panic_on_oops=1`） |
| **防黑砖机制** | 需自行备份 `boot_b` | 8 道 `ds-preflight` 闸门 + `post-fs-data` 零 `insmod` 熔断哨兵 + 零 `reboot` 铁律 | 同一套 8 道闸门 + 熔断哨兵 + 零 `reboot` 铁律 |
| **`css_rstat_flush` 防护** | 不受 LKM 路径影响 | 内置 `patches/0005` LKM 层拦截与计数，防冷复位 | 无 `USER_NS` 边界，无额外 rstat hook |
| **双档互斥规则** | 启用直刷内核时须停用全部 LKM 档 | `ds-preflight` Gate 7 双向互斥，**不可与稳定档同时启用** | 同左，**不可与增强档同时启用** |

### 选型建议

- **已解锁 BL、追求最高完整性与零运行时 hook 开销**：优先本仓库主线的直刷 `noksu-ds` 内核路线。
- **未解锁 BL（临时 Root）或不想动原厂 `boot` 分区**：
  - 需要真 `USER_NS`、`bwrap`（如 Flatpak / 容器嵌套 / Chromium 沙箱）且希望全新 Ubuntu 26.04 免跑修复命令 → 选 **`v1.2.6-antibrick`**（增强档）；
  - 不需要 `USER_NS` / `bwrap`，更偏好最小 15 hook 侵入面与开机自动加载 → 选 **`stable-nouserns-v1.2.6`**（稳定档）。

---

## 2. 适用内核与前提

1. **适用原厂内核**（在设备执行 `uname -r`，必须逐字匹配）：
   - `6.18.21-android17-5-g284297031c53-abogki553682993-4k`（已预置 BTF 摘要并通过全链路实机验证）
   - `6.18.21-android17-5-g1d099fcb35e0-abogki538445360-4k`（白名单目标；安装前须先在真机执行 `sha256sum /sys/kernel/btf/vmlinux` 并录入 `etc/preflight.conf`，否则 Gate 2 会 fail-closed 拒绝安装）
2. **KernelSU 就绪**：锁 BL 临时 Root 或 `init_boot` LKM 模式 KernelSU 均可。
3. **单后端原则**：若此前安装过另一档位模块（例如从 `stable` 切到 `userns`），**必须先在 KernelSU 中禁用或卸载旧档位并重启**，再启用新档位。

---

## 3. 配合本项目 `v1.2.1` rootfs + `v1.2.5` 宿主模块的快速安装步骤（零刷 `boot`）

### 步骤 1：从姊妹仓库下载并安装所选 LKM 档位

前往 **[`PECABOO/XringO1-Droidspaces-LKM` Release `v1.2.6-antibrick`](https://github.com/PECABOO/XringO1-Droidspaces-LKM/releases/tag/v1.2.6-antibrick)** 下载对应压缩包并核对 SHA-256：

| 档位 | 文件名 | SHA-256 |
|---|---|---|
| **增强档（推荐）** | `xring-o1-droidspaces-userns-v35-v1.2.6-antibrick.zip` | `2ad3d5bd6c9fc31f3ff146f7e52901d7ee383888aac9c64f53128d52211f03a3` |
| **增强档校验旁路** | `xring-o1-droidspaces-userns-v35-v1.2.6-antibrick.zip.sha256` | `ba08bdeaec060851d3b8333ba752de8c4308654133e80ca624ef19fb7d4a7fcf` |
| **稳定档（无 USER_NS）** | `xring-o1-droidspaces-stable-nouserns-v1.2.6-antibrick.zip` | `67ac2140c323147e303b5e1dc0957e4d7b608f8997d9c1214a0f8c6d561cb37d` |
| **稳定档校验旁路** | `xring-o1-droidspaces-stable-nouserns-v1.2.6-antibrick.zip.sha256` | `14c33f87da4222711be615876cb61eab936e8d6ca3aefaee8b4af231f71da7ca` |
| 历史稳定档基线 | `xring-o1-droidspaces-stable-v1.2.0-antibrick.zip` | `3d5abc2a5d339bb307ce5e2fc438d4c35287e14f40989d509e45c5a988ba3e44` |
| 增强档完整转发包（含 0004–0006 补丁） | `xring-o1-droidspaces-userns-v1.2.6-release-bundle.zip` | `2f0733f4b180959b2c36d7cca9098c0b4ec788726ac70d29edd126ffcd88de42` |

在 **KernelSU 管理器 → 模块 → 从本地安装** 中安装所选 zip（安装器只做预检与逐字节哈希校验，绝不加载模块），随后按提示重启一次。

### 步骤 2：安装本仓库的客户端、宿主模块与容器 rootfs

直接按主 README 的 **第 3、4、5 步** 操作（**跳过第 2 步刷 `boot.img`**）：

1. 安装 **Droidspaces App**（建议 `v7.3.0+`）与 **Anland App `5.19` 兼容版**（**务必**使用 [`collegeming/xring-o3-droidspaces-package` Releases](https://github.com/collegeming/xring-o3-droidspaces-package/releases) 中的 `anland-consumer-compat-5.19.apk`，否则 Droidspaces 无法直接启动 Anland 桌面）；
2. **（锁 BL 临时 Root 必读）先激活临时 Root，再启动任何容器**：在 KernelSU 安装 `v1.2.5` Release 的 `u2604-host-oneclick-1.2.5.zip`（或独立的 `xring-o1-ftun-fix-ksu-v1.0.zip`）并重启；模块 `service.sh` 会在容器与动态 `netns` 出现之前同步触发 `u2604-ftun-guard.sh`，安全卸载会导致随机重启的小米 `ftun.ko`（根因：`pernet_operations` 的 `__percpu` 指针 UAF/double-free）。若此前已产生动态 `netns`，安全门会 `REFUSED`，由容器内 `u2604-ftun-netns-guard` 接管；严禁手动 `rmmod ftun`；
3. 导入 `v1.2.1` Release 的 `ubuntu2604-xring-o1-panvk-public-rootfs-v1.2.1.tar.xz`（**导入时务必手动将默认 `8 GB` 稀疏镜像调至 ≥ 16 GB，推荐 `64 GB`**，否则解压 ~9.7 GiB rootfs 时会报 `No space left on device`）。已有 `v1.1.0` / `v1.2.0` / `v1.2.1` / `v1.2.2` / `v1.2.3` / `v1.2.4` 用户请改用 `container/upgrade/u2604-upgrade-to-v125.sh` 就地升级。

### 步骤 3：激活模块并处理容器 systemd（两档差异）

- **若使用增强档 `v1.2.6-antibrick`**：
  1. 每次重启后，在 KernelSU 模块列表对 `玄戒O1 Droidspaces USER_NS` 点一次 **「运行」**（等价命令 `su -c 'sh /data/adb/modules/xring_o1_droidspaces_userns/action.sh'`），载入全部 5 个 `.ko`；
  2. **全新 Ubuntu 26.04 容器直接启动即可亮桌面，无需运行 `ds-fix-container-systemd`**；
  3. 若容器此前曾在 `v1.2.5` 下执行过 `ds-fix-container-systemd`，可运行以下命令撤销旧 drop-in 并重启容器，恢复原生 systemd 行为：

     ```sh
     su -c 'sh /data/adb/modules/xring_o1_droidspaces_userns/bin/ds-fix-container-systemd ubuntu2604 --revert'
     ```

- **若使用稳定档 `stable-nouserns-v1.2.6`**：
  1. 开机约 30 秒后模块自动加载（无需点「运行」）；
  2. 全新 Ubuntu 26.04（systemd 259）容器首次启动前/后运行一次内置修复脚本（幂等，若将来升级增强档可用 `--revert` 撤销）：

     ```sh
     su -c 'sh /data/adb/modules/xring_o1_droidspaces/bin/ds-fix-container-systemd ubuntu2604'
     ```

### 步骤 4：启动容器并打开 Anland 进入桌面

在 Droidspaces App 中启动 `ubuntu2604` 容器，随后打开 **Anland App** 即可进入横屏 GNOME 50 硬件加速桌面。

> **桌面图形栈提示**：`v1.2.1` 公开 rootfs 默认使用 `GPU_STACK=panvk`（PanVK 16 核直驱），横屏与竖屏均兼容；若手动切换至实验性 `GPU_STACK=panfrost`，请保持横屏 `3200×2136`（`stride=12800`，满足 64 字节对齐）。

---

## 4. 已知边界与常用运维命令

### 4.1 四项 LKM 架构上限（非模块 bug）

以下 4 项能力强依赖内核编译期配置，运行时 LKM 无法补齐，仅直刷 `noksu-ds` 内核具备：

1. `tmpfs` 的 `xattr` / `POSIX ACL`（`CONFIG_TMPFS_XATTR` / `CONFIG_TMPFS_POSIX_ACL`）
2. `MEMCG_SWAP`（cgroup v2 内存与 swap 统一记账）
3. `nf_tables`（完整表达式与钩子框架）
4. `br_netfilter`（网桥流量过 iptables）

另：`ds_devtmpfs` 与激活后的 `droidspaces_ns` 均无法 `rmmod`，卸载或切换档位需通过重启释放。

### 4.2 常用排查与熔断恢复命令

```sh
# 增强档路径：/data/adb/modules/xring_o1_droidspaces_userns
# 稳定档路径：/data/adb/modules/xring_o1_droidspaces
M=/data/adb/modules/xring_o1_droidspaces_userns

su -c "sh $M/bin/ds-guard status"   # 查看哨兵计数、disable 状态、breaker.log 与模块驻留
su -c "sh $M/bin/ds-guard reset"    # 若触发防砖熔断，排查原因后清零恢复
su -c "dmesg | grep 'rstat guard'"  # （仅增强档）查看 patches/0005 rstat 防护拦截计数
```

如遇异常冷复位，重启后可直接读取 `/data/vendor/diag/last_kmsg` 获取上一次内核日志用于排查。

---

<a id="english"></a>

# No-Flash-`boot` LKM Dual-Tier Guide (`v1.2.6-antibrick` / `stable-nouserns-v1.2.6`)

**[返回中文版 / Back to Chinese](#top)** · **[Main README](../README.md)** · **[Import Guide](README-IMPORT.md)**

This guide is for Xiaomi Pad 7 Ultra (`jinghu` / XRING O1) users who want to **keep the stock `boot` partition untouched** — including **locked-Bootloader temporary-root devices** and unlocked devices preferring a pure KernelSU module approach.

Through the sister repository **[`PECABOO/XringO1-Droidspaces-LKM`](https://github.com/PECABOO/XringO1-Droidspaces-LKM)** (co-authored with `@ayyy7128`, latest Release **[`v1.2.6-antibrick`](https://github.com/PECABOO/XringO1-Droidspaces-LKM/releases/tag/v1.2.6-antibrick)**), a single KernelSU module restores the kernel capabilities required by Droidspaces on the **stock Android 17 / GKI `6.18.21` kernel**, allowing you to pair it directly with this repository's `v1.1.0` Ubuntu 26.04 rootfs and host module for a full GNOME 50 GPU-accelerated desktop.

> [!CAUTION]
> **Never mix routes!** When following this no-flash-`boot` LKM guide, **skip Step 2 (kernel flashing) in the main README completely** and do **NOT** flash `boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img` (flashing `boot` on a locked-BL device triggers an AVB failure and hard-bricks the device).

> [!IMPORTANT]
> **Mandatory Anland Version Requirement**: You **must** install the **`5.19` compatibility release (`anland-consumer-compat-5.19.apk`)** from **[`collegeming/xring-o3-droidspaces-package` Releases](https://github.com/collegeming/xring-o3-droidspaces-package/releases)** — using other versions prevents **Droidspaces from directly launching the Anland desktop**.

> [!IMPORTANT]
> **Temporary-Root / Privilege-Escalation Compatibility**: If a locked-BL temporary-root setup (especially on `jinghu`) hits `exit code: 0` with the Start button bouncing back, fails after a reboot, or gives a black screen / broken apps under `noseccomp`, the issue is typically the temporary-root method itself. Switching to the method in this community post has been verified to work: [Coolapk Temporary-Root Reference](https://www.coolapk.com/feed/75269099) (third-party external link; use strictly at your own risk and read the main README Disclaimer first).

---

## 1. Route Comparison: Direct Kernel Flash vs. No-Flash-`boot` (Dual Tiers)

| Aspect | Direct `noksu-ds` Kernel (This Repo Mainline) | Enhanced Tier `v1.2.6-antibrick` | Stable Tier `stable-nouserns-v1.2.6` |
|---|---|---|---|
| **Bootloader requirement** | Unlocked BL required | Stock `boot` untouched (**locked-BL temp-root supported**) | Stock `boot` untouched (**locked-BL temp-root supported**) |
| **Kernel setup** | Custom kABI-safe `boot.img` | Stock `boot` + 5 `.ko` payloads (155 hooks) | Stock `boot` + 4 `.ko` payloads (15 hooks only) |
| **`droidspaces check`** | 35/35 full (incl. 4 compile-time features) | **35/35 = 100%** (real `USER_NS` / `bwrap`) | **34/35** (no `USER_NS` / `bwrap`) |
| **Boot loading** | Native kernel, ready on boot | Default `mode=l0` (boot preflight & unload; tap "Run" in KernelSU after each reboot) | Auto-loads in `service.sh` 30 s after `boot_completed` (no "Run" button) |
| **Ubuntu 26.04 (systemd 259) `233` error** | None natively | **Fixed natively in kernel** (`patches/0006` allows `PIDFD_GET_USER_NAMESPACE`); stock rootfs works with zero workarounds | Run bundled **`bin/ds-fix-container-systemd <container>`** once (idempotent, `--revert` reversible) |
| **GNOME 50 + GPU desktop** | Verified (PanVK / Native Panfrost) | **Verified on device** (stock `boot_b`, `panic_on_oops=1`) | **Verified on device** (stock `boot_b`, `panic_on_oops=1`) |
| **Antibrick protection** | Manual `boot_b` backup | 8 `ds-preflight` gates + zero-`insmod` `post-fs-data` fuse sentinel + zero-`reboot` rule | Same 8 gates + fuse sentinel + zero-`reboot` rule |
| **`css_rstat_flush` guard** | Not affected by LKM hooks | Built-in `patches/0005` LKM interception & counter | No `USER_NS` boundary; no extra rstat hook |
| **Mutual exclusion** | Disable all LKM tiers when using `noksu-ds` | Bidirectional Gate 7 exclusion — **cannot run alongside stable tier** | Same — **cannot run alongside enhanced tier** |

### Which One to Choose

- **Unlocked BL & maximum completeness / zero runtime hook overhead**: prefer this repository's direct `noksu-ds` kernel flash.
- **Locked BL (temporary root) or keeping stock `boot` untouched**:
  - Need real `USER_NS`, `bwrap`, and zero-workaround Ubuntu 26.04 → choose **`v1.2.6-antibrick`** (enhanced tier);
  - Do not need `USER_NS` / `bwrap` and prefer minimal 15-hook intrusion with automatic boot loading → choose **`stable-nouserns-v1.2.6`** (stable tier).

---

## 2. Target Kernel & Prerequisites

1. **Stock kernel (`uname -r` must match verbatim)**:
   - `6.18.21-android17-5-g284297031c53-abogki553682993-4k` (BTF digest preloaded and fully verified on device)
   - `6.18.21-android17-5-g1d099fcb35e0-abogki538445360-4k` (whitelisted; record `sha256sum /sys/kernel/btf/vmlinux` into `etc/preflight.conf` first or Gate 2 fails closed)
2. **KernelSU ready**: locked-BL temporary root or `init_boot` LKM KernelSU.
3. **Single-backend rule**: disable or uninstall any previously installed tier and reboot before enabling the other tier.

---

## 3. Quick Setup with the `v1.2.1` Rootfs + `v1.2.5` Host Module (No `boot` Flash)

### Step 1: Download & install your chosen LKM tier

Download from **[`PECABOO/XringO1-Droidspaces-LKM` Release `v1.2.6-antibrick`](https://github.com/PECABOO/XringO1-Droidspaces-LKM/releases/tag/v1.2.6-antibrick)** and verify SHA-256:

| Tier | Asset | SHA-256 |
|---|---|---|
| **Enhanced tier (recommended)** | `xring-o1-droidspaces-userns-v35-v1.2.6-antibrick.zip` | `2ad3d5bd6c9fc31f3ff146f7e52901d7ee383888aac9c64f53128d52211f03a3` |
| **Enhanced sidecar** | `xring-o1-droidspaces-userns-v35-v1.2.6-antibrick.zip.sha256` | `ba08bdeaec060851d3b8333ba752de8c4308654133e80ca624ef19fb7d4a7fcf` |
| **Stable tier (no USER_NS)** | `xring-o1-droidspaces-stable-nouserns-v1.2.6-antibrick.zip` | `67ac2140c323147e303b5e1dc0957e4d7b608f8997d9c1214a0f8c6d561cb37d` |
| **Stable sidecar** | `xring-o1-droidspaces-stable-nouserns-v1.2.6-antibrick.zip.sha256` | `14c33f87da4222711be615876cb61eab936e8d6ca3aefaee8b4af231f71da7ca` |
| Legacy stable baseline | `xring-o1-droidspaces-stable-v1.2.0-antibrick.zip` | `3d5abc2a5d339bb307ce5e2fc438d4c35287e14f40989d509e45c5a988ba3e44` |
| Enhanced release bundle (incl. 0004–0006) | `xring-o1-droidspaces-userns-v1.2.6-release-bundle.zip` | `2f0733f4b180959b2c36d7cca9098c0b4ec788726ac70d29edd126ffcd88de42` |

Install via **KernelSU Manager → Modules → Install from storage** (preflight and SHA-256 checks run without loading kernel code), then reboot once.

### Step 2: Install this repo's apps, host module, and rootfs

Follow Steps 3, 4, and 5 of the main README (**skipping Step 2 / `boot.img`**):

1. Install **Droidspaces App** (`v7.3.0+` recommended) and **Anland App `5.19` compat** (**must** use `anland-consumer-compat-5.19.apk` from [`collegeming/xring-o3-droidspaces-package` Releases](https://github.com/collegeming/xring-o3-droidspaces-package/releases), otherwise Droidspaces cannot directly launch the Anland desktop);
2. **(Locked-BL temporary root: read this)** activate temporary root BEFORE starting any container: install `u2604-host-oneclick-1.2.5.zip` from the `v1.2.5` Release (or the standalone `xring-o1-ftun-fix-ksu-v1.0.zip`) in KernelSU and reboot; the module `service.sh` synchronously runs `u2604-ftun-guard.sh` before containers and dynamic `netns` exist, safely unloading Xiaomi `ftun.ko` (root cause of random reboots: `pernet_operations` `__percpu` pointer UAF/double-free). If dynamic `netns` already exist the safety gates answer `REFUSED` and the in-container `u2604-ftun-netns-guard` takes over; never `rmmod ftun` by hand;
3. Import `ubuntu2604-xring-o1-panvk-public-rootfs-v1.2.1.tar.xz` from the `v1.2.1` Release (**manually increase the default `8 GB` sparse image size to ≥ 16 GB — `64 GB` recommended** — or extracting the ~9.7 GiB rootfs fails with `No space left on device`). Existing `v1.1.0` / `v1.2.0` / `v1.2.1` / `v1.2.2` / `v1.2.3` / `v1.2.4` users should upgrade in place with `container/upgrade/u2604-upgrade-to-v125.sh`.

### Step 3: Activate & handle container systemd (tier difference)

- **Enhanced tier `v1.2.6-antibrick`**:
  1. After each reboot, tap **"Run"** on the module in KernelSU (or run `su -c 'sh /data/adb/modules/xring_o1_droidspaces_userns/action.sh'`) to load all 5 payloads;
  2. **Fresh Ubuntu 26.04 containers boot straight to desktop — no `ds-fix-container-systemd` needed**;
  3. Containers previously patched on `v1.2.5` can remove the legacy drop-ins and restart:

     ```sh
     su -c 'sh /data/adb/modules/xring_o1_droidspaces_userns/bin/ds-fix-container-systemd ubuntu2604 --revert'
     ```

- **Stable tier `stable-nouserns-v1.2.6`**:
  1. Modules auto-load ~30 s after boot (no "Run" tap needed);
  2. Run the bundled helper once on fresh Ubuntu 26.04 (systemd 259) containers (idempotent, `--revert` to undo):

     ```sh
     su -c 'sh /data/adb/modules/xring_o1_droidspaces/bin/ds-fix-container-systemd ubuntu2604'
     ```

### Step 4: Start container & launch Anland

Start `ubuntu2604` in Droidspaces App and open **Anland App** to enter the GNOME 50 desktop.

> **GPU stack note**: the `v1.2.1` public rootfs defaults to `GPU_STACK=panvk` (16-core PanVK), which works in both landscape and portrait. If switching to experimental `GPU_STACK=panfrost`, keep landscape `3200×2136` (`stride=12800`, 64-byte aligned).

---

## 4. Known Limits & Maintenance Commands

### 4.1 Four compile-time LKM limits (not bugs)

The following four capabilities require kernel compile-time switches and exist only in the directly flashed `noksu-ds` kernel:

1. `tmpfs` `xattr` / `POSIX ACL` (`CONFIG_TMPFS_XATTR` / `CONFIG_TMPFS_POSIX_ACL`)
2. `MEMCG_SWAP` (cgroup v2 unified memory+swap accounting)
3. `nf_tables`
4. `br_netfilter`

Also note that `ds_devtmpfs` and activated `droidspaces_ns` cannot be `rmmod`'d; reboot to release or switch tiers.

### 4.2 Guard & Forensics Commands

```sh
# Enhanced tier: /data/adb/modules/xring_o1_droidspaces_userns
# Stable tier:   /data/adb/modules/xring_o1_droidspaces
M=/data/adb/modules/xring_o1_droidspaces_userns

su -c "sh $M/bin/ds-guard status"   # sentinel counters, disable flag, breaker.log, module residency
su -c "sh $M/bin/ds-guard reset"    # recover after a breaker trip
su -c "dmesg | grep 'rstat guard'"  # (enhanced tier) inspect patches/0005 interception hits
```

After any unexpected cold reset, inspect `/data/vendor/diag/last_kmsg` for the previous kernel panic trace.
