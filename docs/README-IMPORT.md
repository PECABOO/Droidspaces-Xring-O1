# ubuntu2604-xring-o1-panvk-public-rootfs (v1.2.1) — Import Guide / 导入指南

> [!IMPORTANT]
> **v1.2.5 叠加说明 / v1.2.5 overlay note**：当前宿主模块 `u2604-host-oneclick-1.2.5.zip`（仓库 `module.prop` 为 `v1.2.5` / `versionCode=1250`）自 `v1.2.2` 起修复小米 `ftun.ko` 导致的随机重启（永久 KSU 与锁 BL 临时 Root 均覆盖），并在容器内增加 `u2604-ftun-netns-guard`；`v1.2.3` 包含宿主/容器安全加固与输入桥接修复；`v1.2.4` 新增 `mutter-anland` 显示卡死加固、`30-self-heal.conf` 自愈与跨 netns `refresh-display.sh` 修复；`v1.2.5` 新增 T57–T62 120 Hz 帧节奏/调度/内存优化（`gpufreq-boostd` v3.3、T57 前台 `top-app`、T60 1 MiB/2G `perf-trim`、T61 容器内存调优、T62 共享 `focus.cache`）与 `kbd-grabd` `uid 1000` 关键热修。全新安装请用本 v1.2.1 rootfs，再叠加 v1.2.5 宿主模块或通用 `xring-o1-ftun-fix-ksu-v1.0.zip`；锁 BL 临时 Root 请在启动容器前先激活 Root；已有 `v1.1.0` / `v1.2.0` / `v1.2.1` / `v1.2.2` / `v1.2.3` / `v1.2.4` 用户可运行 `u2604-upgrade-to-v125.sh`（升级包 `u2604-upgrade-v1.1.0-v1.2.4-to-v1.2.5.tar.xz`）。 / Since `v1.2.2` the host module (`u2604-host-oneclick-1.2.5.zip`; repo `module.prop` is `v1.2.5` / `versionCode=1250`) fixes the random reboots caused by Xiaomi `ftun.ko` (permanent KSU and locked-BL temporary root) and adds the in-container `u2604-ftun-netns-guard`; `v1.2.3` adds host/container security hardening and input-bridge fixes; `v1.2.4` adds `mutter-anland` display-freeze hardening, `30-self-heal.conf` self-healing, and cross-netns `refresh-display.sh` fixes; `v1.2.5` adds T57–T62 120 Hz frame-pacing/scheduling/memory tuning (`gpufreq-boostd` v3.3, T57 foreground `top-app`, T60 1 MiB/2G `perf-trim`, T61 container memory tuning, T62 shared `focus.cache`) and the critical `kbd-grabd` `uid 1000` hotfix. For a fresh install use this v1.2.1 rootfs and then overlay the v1.2.5 host module or the universal `xring-o1-ftun-fix-ksu-v1.0.zip`; with locked-BL temporary root, activate root before starting the container. Existing `v1.1.0` / `v1.2.0` / `v1.2.1` / `v1.2.2` / `v1.2.3` / `v1.2.4` users can run `u2604-upgrade-to-v125.sh` (bundle `u2604-upgrade-v1.1.0-v1.2.4-to-v1.2.5.tar.xz`).

> **非官方社区研究项目 / Unofficial community research project.**
> 与小米（Xiaomi）、玄戒（XRING）、ARM、Google、Canonical、Valve 及任何上游项目官方无关。
> Not affiliated with Xiaomi, XRING, ARM, Google, Canonical, Valve, or any upstream project.

> [!CAUTION]
> **⚠️ 高风险操作警示 / High-Risk Warning**
> 本发布涉及容器特权配置、KernelSU 模块与替换容器图形栈。操作不当可能导致**设备变砖、数据永久丢失、官方保修与 OTA 失效、TEE / DRM 降级及风控/支付应用不可用**。**严禁在主力日常机或未完整备份的重要设备上使用！** 动手前请完整阅读第 6 节免责声明，所有风险由使用者自行承担。
>
> This release involves privileged container configs, KernelSU modules, and custom container GPU stacks. Improper use can **brick the device, cause permanent data loss, void warranty, break OTA/TEE/DRM, and trigger banking/payment/anti-cheat checks**. **Do NOT use on a primary/unbacked-up device.** Read Section 6 (Disclaimer) first; you assume 100% of all risk.

> [!IMPORTANT]
> **🔑 默认容器账户与密码 / Default Container Credentials (`ubuntu` / `ubuntu`)**
> - **默认用户名 / Username**: `ubuntu`
> - **默认密码 / Default Password**: **`ubuntu`**（用于终端 `sudo` 与 GNOME 图形界面 Polkit 提权弹窗 / for terminal `sudo` & GNOME Polkit GUI prompts）
> - **`root` 账户与自动登录 / `root` & Auto-Login**: `root` 账户已锁定（`root` locked）；桌面已启用自动登录（desktop auto-login enabled）
> - **安全提醒 / Security Reminder**: 首次登录后请立即在终端执行 `passwd` 修改默认密码！Change the password immediately via `passwd` after first login!

> [!IMPORTANT]
> **🛡️ Droidspaces v7.6.0 兼容要求 / Droidspaces v7.6.0 Compatibility (`unprivileged=0`)**
> - **`container.config` 必须显式包含 `unprivileged=0`**（保持特权容器）。v7.6.0 会托管该键并在每次保存时重写，缺少它可能被 App 误转换；`mknod`（`/dev/dri/card0`、`/dev/mali0`）、`EVIOCGRAB` 输入桥与 Android 存储均依赖特权路径。
> - **`container.config` MUST explicitly contain `unprivileged=0`** (keep the container privileged). v7.6.0 manages this key on every save; `mknod` (`/dev/dri/card0`, `/dev/mali0`), `EVIOCGRAB` input bridges and Android storage all require the privileged path.
> - 增量热修复包自带幂等迁移脚本 `u2604-v760-compat-migrate.sh`（`apply-hotfix.sh --context host --apply` 自动调用），模板 `container.config.template` 也已显式写入 `unprivileged=0`、注释掉 `uuid=`/`static_nat_ip=` 占位行并使用 v7.4.0/v7.6.0 通用 `bind_mounts`。
> - The incremental hotfix pack ships the idempotent `u2604-v760-compat-migrate.sh` migration (invoked by `apply-hotfix.sh --context host --apply`); `container.config.template` already writes explicit `unprivileged=0`, comments out the `uuid=` / `static_nat_ip=` placeholder lines, and uses v7.4.0/v7.6.0-compatible `bind_mounts`.

> [!NOTE]
> **🔁 Existing v1.1.0 / v1.2.0 Users / 已有 v1.1.0 / v1.2.0 用户**
> - **请先阅读 [`README-UPGRADE.md`](../container/upgrade/README-UPGRADE.md)**（English: `README-UPGRADE.en.md`）：面向已安装 v1.1.0 / v1.2.0 的原地无损升级指南；无需重新导入整个 rootfs。先覆盖安装本 v1.2.1 宿主模块，再按升级指南执行 `--dry-run` → `--apply`；如同时升级 Droidspaces 到 v7.6.0，模块载荷中已附带 `u2604-v760-compat-migrate.sh`。
> - **Read [`README-UPGRADE.md`](../container/upgrade/README-UPGRADE.md)** (English: `README-UPGRADE.en.md`) for the in-place, lossless upgrade path for existing v1.1.0 / v1.2.0 installs — no full rootfs re-import required. Override-install this v1.2.1 host module first, then follow the guide's `--dry-run` → `--apply`; the idempotent `u2604-v760-compat-migrate.sh` is included in the module payload for Droidspaces v7.6.0 migration.

---

## 0. What this is / 这是什么

**中文**
这是面向 **Xiaomi Pad 7 Ultra（`jinghu`，玄戒 O1 / XRING O1，Mali-G925-Immortalis MC16）** 的 Droidspaces 容器公开版 **v1.2.1**：Ubuntu 26.04.1 LTS ARM64 + GNOME 50（`mutter-anland` 50.1），默认采用 **PanVK 直驱 GPU 栈（`GPU_STACK=panvk`）**——已晋升 `git-ecf822a960`（Zink 路径 +246.7%）、可切换实验性 Native Panfrost 栈（`u2604-gpu-stack panvk|panfrost`）与加固版 **`xwayland-kbase 1.2.0-b8025da`**，并晋升 **`u2604-box64-exp v0.4.5 c1e220fd6`**。

相对 v1.2.0，v1.2.1 汇总 Wave B / Wave B2 与 T34–T38 成果：
- **宿主侧**：零空转容器生命周期门控（`u2604-host-gate.sh`）、`u2604-gpufreq-boostd v3.3`（T58 前台低延迟升频 + SoC/电池热保护）、集成 120 Hz `u2604-powersave-watch.sh` + `u2604-fps-lock.sh` 自动锁/解锁帧率；
- **输入与桌面**：三指触控板几何校准 `u2604-touchpad-grabd` / `u2604-touchpad-bridge` + 新版 `snappy-swipe@u2604` 扩展（含编译 schema）、协调版平板 UX 润色（灰度抗锯齿 + 中文 SC 回退、Chromium `--disable-lcd-text`、dconf 默认值）、`u2604-electron-run` 与增强版 `u2604-gpu-diag`；
- **性能与兼容**：T35 可回滚性能裁剪套件与已应用的裁剪配置、XRING O1 禁用 MediaTek 专用 powerd/profile 探测（`PANVK_KBASE_MTK_PROFILE=off` 等）、T37 Droidspaces v7.4.0/v7.6.0 双兼容（`unprivileged=0`、`xring-card0.sh` 软失败与 `devtmpfs=0` 回退）、`u2604-v760-preflight.sh` / `u2604-v760-host-preflight.sh`。

全包按**开源合规公开版**完成清洗与脱敏：不含任何闭源商业应用、Steam 闭源客户端、未声明许可的第三方 GPU 桥接组件、多 GB 回滚备份、日志、密钥环、浏览器数据或个人隐私。

**English**
Public **v1.2.1** Droidspaces container release for **Xiaomi Pad 7 Ultra (`jinghu`, XRING O1, Mali-G925-Immortalis MC16)**: Ubuntu 26.04.1 LTS ARM64 + GNOME 50 (`mutter-anland` 50.1), defaulting to the **PanVK direct-drive GPU stack (`GPU_STACK=panvk`)** promoted to `git-ecf822a960` (+246.7% on the Zink path), switchable to the experimental Native Panfrost stack via `u2604-gpu-stack panvk|panfrost`, paired with hardened **`xwayland-kbase 1.2.0-b8025da`** and promoted **`u2604-box64-exp v0.4.5 c1e220fd6`**.

Compared with v1.2.0, v1.2.1 rolls up Wave B / Wave B2 and T34–T38:
- **Host side**: zero-idle container lifecycle gate (`u2604-host-gate.sh`), `u2604-gpufreq-boostd v3.3` (T58 foreground low-latency boost + SoC/battery thermal guards), integrated 120 Hz `u2604-powersave-watch.sh` + `u2604-fps-lock.sh` auto lock/unlock;
- **Input & desktop**: geometry-calibrated 3-finger `u2604-touchpad-grabd` / `u2604-touchpad-bridge` + updated `snappy-swipe@u2604` extension (compiled schema), reconciled tablet UX polish (grayscale AA + Simplified Chinese SC fallback, Chromium `--disable-lcd-text`, dconf defaults), `u2604-electron-run` and enriched `u2604-gpu-diag`;
- **Performance & compatibility**: T35 reversible perf-trim kit and applied trim configs, XRING O1 MediaTek-only powerd/profile probing disabled (`PANVK_KBASE_MTK_PROFILE=off` etc.), T37 Droidspaces v7.4.0/v7.6.0 dual compatibility (`unprivileged=0`, soft-fail `xring-card0.sh` with `devtmpfs=0` fallback), and `u2604-v760-preflight.sh` / `u2604-v760-host-preflight.sh`.

Cleaned and de-identified under our open-source redistribution policy: zero closed-source commercial apps, zero Valve binaries, zero undeclared-license third-party GPU bridge components, zero `.bak-pre-*` bloat, zero logs/keyrings/browser profiles/personal secrets.

### Files in this release / 本次发布文件

> Exact sizes and SHA-256 checksums are recorded in `SHA256SUMS`.

| File | Public? | Description |
|---|---|---|
| `ubuntu2604-xring-o1-panvk-public-rootfs-v1.2.1.tar.xz` | ✅ public | Sanitized v1.2.1 Ubuntu 26.04.1 ARM64 rootfs (`.tar.xz`, under GitHub 2 GiB limit; supports Droidspaces App "Import rootfs" and manual CLI `xz -dc \| tar`). Includes all five post-04:30 live-verified fixes: neutral-gate `u2604-touchpad-bridge`, bidirectional Caps Lock `u2604-kbd-bridge`, `snappy-swipe@u2604` `settle-ms=300`, `capslock-led@u2604`, `u2604-perf-trim.sh` animations-on default and `u2604-tablet-ux-polish.sh` `settle-ms=300`. |
| `u2604-host-oneclick-1.2.5.zip` | ✅ public | KernelSU host module (`version=v1.2.5`, `versionCode=1250`): `post-fs-data.sh` deterministic SELinux rule re-apply (`0755`) + updated `sepolicy.rule` + `customize.sh`, hardened `u2604-host-gate.sh` (zero-idle gate + live-socket protection + exact-PID checks + T61 container-scoped THP/swappiness/compaction), hardened `refresh-display.sh` (cross-netns `attached()`, atomic symlink, auto `am force-stop`), `u2604-ftun-guard.sh` (fail-closed `ftun.ko` unload guard) + synchronous `service.sh` hook, `anland-sock-watch`, hardened `brightnessd` (`cred.pid > 0` + rate-limit), neutral-gate 3-finger `touchpad-grabd` + T62 shared `focus.cache`, bidirectional Nanosic Caps Lock LED `kbd-grabd` + `uid 1000` `SO_PEERCRED` hotfix + T62 `focus.cache`, `gpufreq-boostd v3.3` (T58 70 ms IDLE poll / staged DDR+L3 / soft shell step-down), `powersave-watch` (120 Hz fps-lock + T57 foreground `top-app` scheduling + Mali priority) + `fps-lock.sh`, `u2604-v760-host-preflight.sh`, `u2604-v760-compat-migrate.sh`, `system.prop`, stock `usbserial`/`ftdi_sio` guard + GPL-2.0 `ko/{ch341,cp210x,pl2303}.ko` |
| `container.config.template` | ✅ public | De-identified v7.6.0-compatible container config (`unprivileged=0`, default `ubuntu`/`ubuntu` login note, commented `uuid=`/`static_nat_ip=`, option-free `bind_mounts`, `enable_hw_access=1`, `dns_servers=223.5.5.5,119.29.29.29`, pointer to `README-UPGRADE.md`) |
| `README-IMPORT.md` | ✅ public | This bilingual guide (default `ubuntu`/`ubuntu` credentials banner, Droidspaces v7.6.0 `unprivileged=0` requirements, upgrade pointer) |

---

## 1. Host Requirements & Kernel Choices / 宿主机要求与内核路线选择

### 1.1 Mandatory App Requirements / 必备客户端要求

1. **Droidspaces App**: **v7.4.0** recommended, **v7.6.0** compatible (minimum v7.2.0+, bundles `droidspaces` + `busybox` runtime), granted root in KernelSU. On v7.6.0 keep **`unprivileged=0`** as described above.
2. **Anland App (MANDATORY VERSION / 版本硬性要求)**: You **MUST** install **`anland-consumer-compat-5.19.apk`** (`com.anland.consumer` **5.19 compat**) from [`collegeming/xring-o3-droidspaces-package` Releases](https://github.com/collegeming/xring-o3-droidspaces-package/releases). Do **not** use upstream 5.23 / 5.24 / 6.x — otherwise Droidspaces cannot directly launch the Anland desktop and `xring_gralloc` hits `stride=0`.
3. **Storage**: ≥ 25 GB free on `/data` (64 GB sparse image recommended; expands to ~9.7 GiB).
4. **PC tools**: `adb` (`xz` / GNU `tar` only if taking the manual CLI rootfs path).

### 1.2 Kernel Route A (Recommended, No-Flash-`boot`): `v1.2.6-antibrick` LKM / 推荐路线 A（免刷 `boot`）：`v1.2.6-antibrick` LKM

Works on the **stock `boot` partition** (`6.18.21-android17-5-g284297031c53-abogki553682993-4k`), including **locked-Bootloader temporary-root devices** and unlocked devices that prefer not to modify `boot`:

- Install from sister repository **[`PECABOO/XringO1-Droidspaces-LKM`](https://github.com/PECABOO/XringO1-Droidspaces-LKM/releases/tag/v1.2.6-antibrick)**:
  - **Enhanced tier `v1.2.6-antibrick` (recommended)**: full `USER_NS` / `bwrap` (`droidspaces check` **35/35**), built-in kCFI 16B stub, `css_rstat_flush` NULL guard, and kernel-level `PIDFD_GET_USER_NAMESPACE` support — Ubuntu 26.04 (`systemd 259`) starts cleanly out of the box with zero `233/RUNTIME_DIRECTORY` workarounds. Default `mode=l0` preflights on boot; tap **Run** (`action.sh`) in KernelSU after each device restart.
  - **Stable tier `stable-nouserns-v1.2.6`**: no `USER_NS` / `bwrap`, 15 kernel hooks only, auto-loads ~30 s after boot (`34/35`); run the bundled `bin/ds-fix-container-systemd <name>` once for systemd 259.
- **Do NOT mix routes**: when using either LKM tier, do **not** install any alternate prebuilt `boot` image.

> [!NOTE]
> **Temporary-Root Compatibility Note / 锁 BL 临时 Root 兼容提示**: If a locked-BL temporary-root setup hits `exit code: 0` bounce-back or black screen under `noseccomp`, verify the temporary-root provider itself (see upstream README for community reference). External methods are third-party and used strictly at your own risk.

### 1.3 Kernel Route B (Legacy Optional) / 路线 B（可选历史路线）

The v1.2.1 Release Suite does **not** ship a `boot` image and requires no partition modification. Users who already run the v1.2.0 `noksu-ds` kernel or prefer Route A can keep their existing setup; Route A (`v1.2.6-antibrick` LKM) is recommended for all new installs. Never mix LKM and prebuilt-kernel routes.

---

## 2. Default Credentials & Auth Model / 默认凭据与权限模型

In v1.2.0+ (**T27**), passwordless `NOPASSWD` sudoers and temporary Polkit bypass rules were removed to match native Ubuntu desktop behavior; v1.2.1 preserves the same model:

| Item | Value / Behavior |
|---|---|
| Desktop & default user | `ubuntu` (UID `1000`, GID `1000`, groups incl. `sudo`, `video`, `render`, `plugdev`, `dialout`) |
| Default password (`ubuntu`) | **`ubuntu`** *(public release default — **change immediately** on first login via `passwd`!)* |
| `root` account | **Locked** (`root:*:` in `/etc/shadow`; use `sudo` from `ubuntu`) |
| Auto-login | Native `seat0` graphical session via `PAMName=u2604-autologin` (`Active=yes`, `Class=user`) — desktop starts straight in without a login screen |
| `sudo` & GUI elevation | Interactive password required (`sudo` in terminal and native GNOME Polkit prompt in GUI apps) |
| SSH | No SSH host keys pre-generated; if enabling `sshd`, run `sudo dpkg-reconfigure openssh-server` first |

> [!IMPORTANT]
> **Security reminder / 安全提醒**: Because `ubuntu` uses a known public release default password (`ubuntu`), run `passwd` immediately after importing the container, especially before enabling any network-facing services.

---

## 3. Quick Import & Setup / 快速导入与部署

### 3.1 Verify Checksums (PC) / 校验完整性

```bash
unzip -t u2604-host-oneclick-1.2.5.zip
xz -t ubuntu2604-xring-o1-panvk-public-rootfs-v1.2.1.tar.xz
```

### 3.2 Install Host Module & Apps / 安装客户端与宿主一键模块

1. Install **Droidspaces App** (`v7.4.0` recommended, `v7.6.0` compatible) and **`anland-consumer-compat-5.19.apk`**; grant root to both in KernelSU.
2. Install your chosen kernel route (§1.2 `v1.2.6-antibrick` LKM recommended).
3. In KernelSU Manager → Modules → Install from storage, install **`u2604-host-oneclick-1.2.5.zip`** (`version=v1.2.5`, `versionCode=1250`) and let the device start fresh.
   - The module installs payloads into `/data/adb/u2604-mali-host/` (persisting across upgrades), ships `post-fs-data.sh` (`0755`, re-applies `sepolicy.rule` after all KernelSU module policies load so the dock/top-bar `sync_file` flicker cannot recur), configures `system.prop` (`vendor.display.support_builtin_high_fps_when_pluggable_connected=1`) and the updated `sepolicy.rule` (incl. `vendor_default_prop`), and runs `u2604-host-gate.sh` (zero-idle lifecycle gate with `clean_stale_sockets()` and `gpufreq-boost.stopping` cleanup) to start `anland-sock-watch.sh`, `brightnessd`, neutral-gate 3-finger `touchpad-grabd`, bidirectional-Caps-Lock `kbd-grabd`, `gpufreq-boostd v3.3` (+ supervisor/watchdog), `u2604-powersave-watch.sh` + `u2604-fps-lock.sh` (120 Hz auto lock/unlock), `u2604-v760-host-preflight.sh` / `u2604-v760-compat-migrate.sh`, and stock `usbserial`/`ftdi_sio` if present on `/vendor_dlkm`. An `/data/adb/u2604-mali-host/always-on` sentinel switches to legacy always-on mode.
   - **Undeclared-license third-party GPU bridge components are NOT bundled** (neither the bridge binary nor its container stack directory). `GPU_STACK=panvk` is the default and `GPU_STACK=panfrost` is supported out of the box; no third-party bridge stack is required.
4. **Existing v1.1.0 / v1.2.0 / v1.2.1 / v1.2.2 / v1.2.3 / v1.2.4 installs (in-place upgrade)**: follow **`README-UPGRADE.md`** (English: `README-UPGRADE.en.md`) for the lossless in-place upgrade path — no rootfs re-import needed. Override-install `u2604-host-oneclick-1.2.5.zip` first, then run `u2604-upgrade-to-v125.sh` (`--dry-run` → `--apply`; bundle `u2604-upgrade-v1.1.0-v1.2.4-to-v1.2.5.tar.xz`). If moving Droidspaces to v7.6.0, the module payload includes the idempotent `u2604-v760-compat-migrate.sh` (`--dry-run` / `--apply` / `--rollback`; enforces `unprivileged=0` and repairs template placeholders).

### 3.3 Import Rootfs / 导入容器镜像

**Path A — Droidspaces App (`.tar.xz`, recommended for ease)**
1. Push the `.tar.xz` archive to `/sdcard/Download/`.
2. In Droidspaces App, tap **Import rootfs**, select `ubuntu2604-xring-o1-panvk-public-rootfs-v1.2.1.tar.xz`, and **manually set the Sparse Image size to ≥ 16 GB (`64 GB` recommended)** before installing — Droidspaces defaults to `8 GB`, which fails mid-extraction with `tar: write error: No space left on device` because the extracted rootfs is ~9.7 GiB (a sparse ext4 image only allocates actually written blocks; `post_extract_fixes.sh` runs automatically).
   - On **v7.6.0**, if the App's jailed unpacking fails with `mount: can't find .../rootfs in /proc/mounts` (upstream Issue #438), use Path B or the repository's `create-ubuntu2604.sh` host helper.

**Path B — Manual CLI (`.tar.xz`, when preferring manual `losetup` + `tar`)**
```bash
adb shell su -c 'mkdir -p /data/local/Droidspaces/Containers/ubuntu2604'
adb shell su -c 'truncate -s 64G /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img'
adb shell su -c 'mkfs.ext4 -F -L u2604root /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img'
adb push ubuntu2604-xring-o1-panvk-public-rootfs-v1.2.1.tar.xz /data/local/tmp/
adb shell su -c '
  set -e
  W=/data/local/tmp/u2604-import
  mkdir -p "$W/mnt"
  LOOP=$(losetup -f --show /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img)
  mount -o rw,noatime "$LOOP" "$W/mnt"
  xz -dc /data/local/tmp/ubuntu2604-xring-o1-panvk-public-rootfs-v1.2.1.tar.xz \
    | tar --numeric-owner --xattrs --acls -xf - -C "$W/mnt"
  sync
  umount "$W/mnt"
  losetup -d "$LOOP"
  rmdir "$W/mnt" "$W"
  rm -f /data/local/tmp/ubuntu2604-xring-o1-panvk-public-rootfs-v1.2.1.tar.xz
'
```
*(Use GNU `tar` on the tablet; Toybox `tar` does not support `--xattrs` / `--acls`.)*

### 3.4 Configure Container (`container.config.template`) / 配置容器

Apply the settings from `container.config.template` to `/data/local/Droidspaces/Containers/ubuntu2604/container.config`:
- **`unprivileged=0`**: keep this line explicitly (mandatory on Droidspaces v7.6.0; harmless on v7.4.0).
- **`uuid=` / `static_nat_ip=`**: the template comments both placeholder lines out — leave them commented for a fresh auto-generated UUID + DHCP, or uncomment and fill in your own values (UUID must be 32 hex digits; fixed IP must be free in your host NAT subnet).
- **`enable_anland=1`**, **`enable_gpu_mode=1`**, **`enable_hw_access=1`** (T26 USB/peripheral passthrough; `xiaomi-hall` false-suspend already mitigated in `/etc/systemd/logind.conf.d/99-power-key.conf` & `sleep.conf.d/99-container.conf`).
- **`dns_servers=223.5.5.5,119.29.29.29`** (T28 persistent public DNS so domestic mirrors resolve cleanly without overseas CDN routing).
- **`bind_mounts=/dev/dma_heap:/dev/dma_heap,/data/local/tmp/mb-sock-ubuntu2604:/opt/mb-sock`** (option-free binds for v7.4.0/v7.6.0 compatibility).
- Before starting on v7.6.0, stop the container and make sure `rootfs.img` is not still loop-mounted (`v7.6.0` refuses a mounted image).

### 3.5 First Boot & Sanity Check / 首次启动与自检

1. If using `v1.2.6-antibrick`, tap **Run** in KernelSU Manager first.
2. Start `ubuntu2604` in Droidspaces App and open **Anland** (`com.anland.consumer`). If the presenter fails to attach after a restart, run:
   ```bash
   adb shell su -c 'sh /data/local/tmp/mb-sock-ubuntu2604/refresh-display.sh ubuntu2604'
   ```
3. Verify inside the container (`droidspaces --name=ubuntu2604 run -- /bin/bash -c '...'`):
   ```bash
   systemctl --failed                                # expect 0 failed units
   cat /etc/ubuntu2604-desktop.conf                  # expect GPU_STACK=panvk
   u2604-gpu-stack status                            # active stack + loaded libraries
   /opt/u2604-xwayland-kbase/bin/Xwayland -version   # expect xwayland-kbase 1.2.0-b8025da
   u2604-gpu-diag --tips                             # enriched diagnostic hints
   u2604-v760-preflight.sh                           # Droidspaces v7.4.0/v7.6.0 readiness
   ```
4. Host-side check: `u2604-v760-host-preflight.sh` (installed to `/data/adb/u2604-mali-host/` by the module) validates backend, kernel probes, config (`unprivileged=0`), and image mount state.

---

## 4. Built-in Features & Usage in v1.2.1 / v1.2.1 核心特性与用法

| Subsystem | What's included & how to use it |
|---|---|
| **GPU Stack (`u2604-gpu-stack`)** | Promoted **PanVK** `git-ecf822a960` (+246.7% on the Zink path), Native Panfrost `u2604-panfrost-exp`, and hardened **`xwayland-kbase 1.2.0-b8025da`**; **`u2604-box64-exp v0.4.5 c1e220fd6`**; DXVK 2.7.1 (bundled default; 3.2.1 is only an optional isolated self-build guide, see `container/wine/BUILD-DXVK-BOX64.md`). XRING O1 disables MediaTek-only powerd/profile probes (`PANVK_KBASE_MTK_PROFILE=off`, `PANVK_KBASE_MTK_BOOST=0`, `PANVK_KBASE_DDR_BOOST=0`, `PANVK_KBASE_MEM_GROUP=0`, `PANVK_KBASE_POWERD*` unset) in desktop-session, `panvk-run`, `panfrost-run`. Default **`GPU_STACK=panvk`**; switch via `sudo u2604-gpu-stack panvk\|panfrost`. |
| **Host Lifecycle & 120 Hz Lock** | `u2604-host-gate.sh` keeps host daemons stopped while `ubuntu2604` is not running (zero-idle), removes stale sockets via `clean_stale_sockets()` and clears the 0-byte `gpufreq-boost.stopping` sentinel on stop/start; `post-fs-data.sh` deterministically re-applies `sepolicy.rule` after all KernelSU module policies load; `u2604-powersave-watch.sh` integrates `u2604-fps-lock.sh` (120 Hz lock only when screen-on + Anland foreground; immediate unlock on background/screen-off; zero-fork steady state) and pairs with `u2604-gpufreq-boostd v3.3` (T58 70 ms foreground IDLE poll, low-frequency fast-path, staged DDR/L3 boost, soft shell step-down) and T57 foreground `top-app` cpuset/cpuctl + Mali priority; T61 container-scoped THP/swappiness/compaction; T62 800 ms focus polling + shared `focus.cache`. |
| **Keyboard & 3-Finger Touchpad** | `u2604-kbd-grabd` + `u2604-kbd-bridge`: **Fn+Fx** sends `F1..F12`; bare **F4** = screenshot. `u2604-touchpad-grabd` + `u2604-touchpad-bridge` (3-finger geometry-calibrated, neutral-state grab gate, pre-handoff drain, absinfo restore before teardown, `SENSITIVITY_X/Y=1.0`) with updated `snappy-swipe@u2604` extension (`touchpad-speed=0.4`, `velocity-multiplier=1.15`, `cancel-threshold=0.12`, `flick-threshold=0.0012`, `settle-ms=300` default) and compiled `schemas/gschemas.compiled`; `capslock-led@u2604` + `u2604-kbd-bridge` provide bidirectional Nanosic Caps Lock LED sync; fullscreen-only grab (T19-FS) preserved. |
| **Tablet UX Polish** | `u2604-tablet-ux-polish.sh` (`--status`/`--dry-run`/`--apply`/`--rollback`; `settle-ms=300`, `enable-animations=true`): `/etc/fonts/conf.d/99-u2604-tablet-fonts.conf` (grayscale AA + zh/zh-hans SC fallback), `/etc/chromium.d/60-u2604-tablet-ux` (`--disable-lcd-text`), calibrated `/etc/ubuntu2604-touchpad.conf`, GTK Android-storage bookmark, dconf defaults (`/etc/dconf/db/local.d/90-u2604-tablet-ux`). |
| **Electron & GPU Diagnostics** | `u2604-electron-run` (pure ANGLE → Vulkan → PanVK wrapper, `U2604_ELECTRON_SAFE=1`, desktop wrap/rollback) and enriched `u2604-gpu-diag` (read-only redacted bundle, MTK/powerd audit, `getcap` section, `--tips`, `95-debug-hints.txt`). |
| **Performance Trim (T35)** | Read-only profiler `u2604-perf-profile.sh` and reversible `u2604-perf-trim.sh` (`--dry-run`/`--apply`/`--status`/`--rollback`; animations stay ON by default, `--disable-animations` is opt-in); the rootfs already ships the applied trim configs (journald, GNOME shell/portal drop-ins, WirePlumber, PackageKit, autostart, user-unit masks). Verified on-device: PSS -44.6%, idle CPU -97.2%, wakeups -93.0%. |
| **Steam Online Installer** | Zero Valve closed binaries pre-bundled. Run `u2604-install-steam` as `ubuntu` (or the desktop "Install Steam" entry) to fetch official Linux ARM64 Steam from the vendor CDN with size+SHA-256 verification, set up `steam-panvk` and Hangover compat template. |
| **Wine / Audio / Power / Peripherals** | Wine/Hangover 11.16 CJK + HiDPI polish (`wine-u2604`), PipeWire 48 kHz low-latency (`/etc/pipewire/pipewire.conf.d/60-u2604-48k-lowlatency.conf`), screen-off `u2604-powersave-agent`, USB/serial udev rules & `other-seat` automount, Dock volume hiding, weekly `fstrim.timer`, `/opt/kbuild-6.18-g284/` metadata + `u2604-build-ko` (`src/` & `build/` excluded for the 2 GiB cap). |
| **Desktop Apps & Mirrors** | Native `.deb` Chromium (`nosnap.pref` blocks `snapd`), GNOME Software + Flatpak (Flathub), CopyQ, LocalSend, open-source music client, desktop utilities (`loupe`, `papers`, `file-roller`, `baobab`, `ffmpeg`, `localsearch-3`). Preconfigured domestic mirrors (TUNA APT, USTC Flathub, SJTUG PyPI, Ali `npmmirror`). Node/`nvm` toolchain and personal desktop AI app package are omitted; `.local/share/Steam`, personal configs, all `.bak-pre-*` backups, apt caches and logs are stripped. |

---

## 5. De-identification & Cleanliness Summary / 脱敏与合规清单

- **Removed proprietary/closed/unlicensed items**: zero closed-source commercial apps, packages, desktop entries, icons, MIME definitions or configs; zero personal chat/office/editor/browser profile data; zero Valve/Steam client binaries (`~/.local/share/Steam`, `~/.steam`, shim layers); zero undeclared-license third-party GPU bridge binary or bridge stack directory; zero closed Windows fonts; zero root cron debug hooks (`/etc/cron.d/dsprobe`); zero root-level stray Mesa/bridge libraries.
- **Removed bloat & backups**: purged `/opt/*.bak-pre-*` (PanVK, Panfrost, Box64, Xwayland kbase backups), `/opt/u2604-mesa-next-exp` duplicate staging, `/opt/kbuild-6.18-g284/{src,build}`, `/home/ubuntu/.nvm` (Node/nvm omitted to stay under GitHub's 2 GiB asset cap), `/root/u2604-*-backup*`, `/var/lib/u2604-perf-trim` rollback backups, `~/.local/share/gnome-shell/*.bak-pre-*`, apt caches and logs (`/var/log`).
- **Scrubbed personal state**: `/etc/machine-id` zeroed (0 bytes, `0444`, `/var/lib/dbus/machine-id` symlinked), `/etc/ssh/ssh_host_*` removed, browser profiles/keyrings/shell histories/Wine user prefixes/personal clipboard & app state wiped, `dconf` user database cleaned (purged app sections/notifications/favorites), `mimeapps.list` & desktop/MIME/icon caches regenerated, `/usr/bin/Xwayland` and user systemd units stripped of local build paths, `/etc/shadow` reset (`ubuntu` SHA-512 hash verified for password `ubuntu`, `root` locked `*`), `/etc/shadow-`/`/etc/gshadow-` removed, all `.bak-pre-*` backups and `/var/lib/u2604-perf-trim`/`/var/lib/u2604-tablet-ux` state removed, `dpkg --audit` clean after PC-side purge of the seven closed-source packages (including the personal desktop AI package `26.1215.40051`, its APT source/keyring, and `~/.nvm`/`@openai/codex` state), and fixed v1.2.1 scripts synced into `/usr/local/bin/`.
- **Privacy & license scan**: 0 hits across the sanitized rootfs for local developer paths, device serials, host user identifiers, personal PINs, the removed personal desktop AI package name, private keys/tokens, undeclared third-party bridge identifiers, or personal app payloads. Only known upstream fixtures/ELF string tables (OpenSSL/GnuTLS test certificates, OpenCV's open-source QR module name, Chromium locale resource IDs) remain as non-secret false positives.

---

## 6. Disclaimer / 免责声明

**中文**：本项目为**非官方社区研究项目**，与小米（Xiaomi）、玄戒（XRING）、ARM、Google、Canonical、Valve 及任何上游开源项目官方无关。**不包含**任何厂商专有闭源二进制（Mali 闭源驱动、固件、厂商 HAL 等）或商业软件。严禁用于规避 DRM、反作弊、许可校验或未授权访问。本项目严格按**「现状」（AS IS）**提供，不附带任何明示或默示担保；在生产设备、唯一设备或含重要数据的设备上使用的一切后果与风险均由使用者自行承担。完整条款见上游仓库 `DISCLAIMER.md`。

**English**: This is an **unofficial community research project**, not affiliated with Xiaomi, XRING, ARM, Google, Canonical, Valve, or any upstream project. It ships **no** vendor-proprietary binaries or closed-source commercial software and **must not** be used to circumvent DRM, anti-cheat, licensing, or device security. Provided **"AS IS"** without warranty of any kind; you assume 100% of all risk. See `DISCLAIMER.md` in the upstream repository for full terms.

---

## 7. Open-Source Licenses & Attribution / 开源许可归属

The project's own scripts, tools, and docs are released under **MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`; source-available, excludes Anthropic / Claude)** (see `LICENSE` and `LICENSES.md`); third-party patches and copyleft-derived paths follow their upstream licenses (Mesa/Xwayland patches MIT, mutter patches GPL-2.0-or-later, kernel kABI patch GPL-3.0-only, `host/frametime-observer/**` and `container/gnome-extensions/**` GPL-3.0). Each packaged component's license text is preserved inside the rootfs at `/usr/share/doc/<pkg>/copyright` (and `/usr/share/common-licenses/`).

| Component | License | Upstream / Notes |
|---|---|---|
| [ravindu644/Droidspaces-OSS](https://github.com/ravindu644/Droidspaces-OSS) | GPL-3.0 | Container runtime (`v7.4.0` recommended, `v7.6.0` compatible) |
| [PECABOO/XringO1-Droidspaces-LKM](https://github.com/PECABOO/XringO1-Droidspaces-LKM) & [tiann/KernelSU](https://github.com/tiann/KernelSU) | GPL-2.0 / GPL-3.0 | No-flash-`boot` `v1.2.6-antibrick` LKM & KernelSU |
| [mesa3d/mesa](https://gitlab.freedesktop.org/mesa/mesa) / [Alhkxsj/mesa](https://github.com/Alhkxsj/mesa) | MIT | Mesa `kbase-20261208` promoted PanVK (`git-ecf822a960`) / Native Panfrost + P0/P1 patches |
| [eMoonT/xwayland-kbase](https://github.com/eMoonT/xwayland-kbase) | MIT / X11 | `xwayland-kbase 1.2.0-b8025da` hardened build |
| [GNOME/mutter](https://gitlab.gnome.org/GNOME/mutter) & [SuperTurtleDev/anland](https://github.com/SuperTurtleDev/anland) | GPL-2.0-or-later / GPL-3.0 | GNOME 50 `mutter-anland` 50.1 + 5 `u2604-*` patches + Anland display pipe |
| [AndreRH/hangover](https://github.com/AndreRH/hangover), [doitsujin/dxvk](https://github.com/doitsujin/dxvk), [ptitSeb/box64](https://github.com/ptitSeb/box64) | LGPL-2.1 / Zlib / MIT | Wine Hangover 11.16, DXVK 2.7.1 / 3.2.1 `arm64ec`, Box64 `v0.4.5 c1e220fd6` |
| `container/steam/*` (`u2604-install-steam`, `steam-panvk`, `compat-hangover`) | MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`) | Original online installer scripts; zero Valve binaries bundled |
| `kbd-grab`, `touchpad-bridge`, `gpufreq-boost`, `powersave`, `fps-lock`, `wine-polish` | MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`) | Original host/container daemons & scripts (`PECABOO/Droidspaces-Xring-O1`) |
| [collegeming/xring-o3-droidspaces-package](https://github.com/collegeming/xring-o3-droidspaces-package) | **Undeclared (未声明)** — **NOT bundled** | Referenced only for `anland-consumer-compat-5.19.apk` (user-installed on host); all undeclared third-party bridge components are **excluded** from v1.2.1 archives |
| Ubuntu 26.04.1 LTS packages | See `/usr/share/doc/<pkg>/copyright` | System, GNOME 50, PipeWire, Flatpak, and open-source desktop apps |

Full license details, acknowledgements, and upstream source links: <https://github.com/PECABOO/Droidspaces-Xring-O1> (`LICENSES.md`, `ACKNOWLEDGEMENTS.md`, `DISCLAIMER.md`).
