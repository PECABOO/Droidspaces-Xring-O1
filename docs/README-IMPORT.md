# ubuntu2604-xring-o1-panvk-public-rootfs (v1.2.0) — Import Guide / 导入指南

> **非官方社区研究项目 / Unofficial community research project.**
> 与小米（Xiaomi）、玄戒（XRING）、ARM、Google、Canonical、Valve 及任何上游项目官方无关。
> Not affiliated with Xiaomi, XRING, ARM, Google, Canonical, Valve, or any upstream project.

> [!CAUTION]
> **⚠️ 高风险操作警示 / High-Risk Warning**
> 本发布涉及容器特权配置、KernelSU 模块、可选 `boot` 分区内核刷写与替换容器图形栈。操作不当可能导致**设备变砖（未解锁 Bootloader 设备严禁刷入 `boot.img`）、数据永久丢失、官方保修与 OTA 失效、TEE / DRM 降级及风控/支付应用不可用**。**严禁在主力日常机或未完整备份的重要设备上使用！** 动手前请完整阅读第 6 节免责声明，所有风险由使用者自行承担。
>
> This release involves privileged container configs, KernelSU modules, optional `boot` kernel flashing, and custom container GPU stacks. Improper use can **brick the device (locked-BL devices must NEVER flash `boot.img`), cause permanent data loss, void warranty, break OTA/TEE/DRM, and trigger banking/payment/anti-cheat checks**. **Do NOT use on a primary/unbacked-up device.** Read Section 6 (Disclaimer) first; you assume 100% of all risk.

> [!IMPORTANT]
> **🔑 默认容器账户与密码 / Default Container Credentials (`ubuntu` / `ubuntu`)**
> - **默认用户名 / Username**: `ubuntu`
> - **默认密码 / Default Password**: **`ubuntu`**（用于终端 `sudo` 与 GNOME 图形界面 Polkit 提权弹窗 / for terminal `sudo` & GNOME Polkit GUI prompts）
> - **`root` 账户与自动登录 / `root` & Auto-Login**: `root` 账户已锁定（`root` locked）；桌面已启用自动登录（desktop auto-login enabled）
> - **安全提醒 / Security Reminder**: 首次登录后请立即在终端执行 `passwd` 修改默认密码！Change the password immediately via `passwd` after first login!

---

## 0. What this is / 这是什么

**中文**
这是面向 **Xiaomi Pad 7 Ultra（`jinghu`，玄戒 O1 / XRING O1，Mali-G925-Immortalis MC16）** 的 Droidspaces 容器公开版 **v1.2.0**：Ubuntu 26.04.1 LTS ARM64 + GNOME 50（`mutter-anland` 50.1），默认采用升级至统一基线 `kbase-20261208`（含 P0 原生 `sync_file` 围栏与 P1 4K 快路径）的 **PanVK 直驱 GPU 栈（`GPU_STACK=panvk`）**、可切换的实验性 Native Panfrost 栈（`u2604-gpu-stack panvk|panfrost|bridge`）与 **`xwayland-kbase v1.2.0`**（默认开启 flip、7 个 AFBC 修饰符、`FenceFromFD` 修复）。

相对 v1.1.0，v1.2.0 新增了原生 `seat0` 图形会话与终端/Polkit 密码认证回归、Steam 在线一键安装器（`u2604-install-steam`，零 Valve 闭源分发）、Wine/Hangover 中文字体与 HiDPI 完善套件、实体键盘 Fn/Fx 反转与 F4 截屏（T15）、触控板严格仅全屏接管（T19-FS，小窗/分屏永不锁死指针）、48 kHz 低延迟 PipeWire 音频（T20）、熄屏/后台功耗联动（T22）、外设直通与平板本地编驱环境（T26）、国内镜像与公共 DNS 持久化（T28）以及免刷 `boot` 防砖 LKM（`v1.2.6-antibrick`）全面兼容。全包按**开源合规公开版**完成清洗与脱敏：不含任何闭源商业应用、Steam 闭源客户端、`u2604-mali-bridge`、多 GB 回滚备份、日志、密钥环、浏览器数据或个人隐私。

**English**
Public **v1.2.0** Droidspaces container release for **Xiaomi Pad 7 Ultra (`jinghu`, XRING O1, Mali-G925-Immortalis MC16)**: Ubuntu 26.04.1 LTS ARM64 + GNOME 50 (`mutter-anland` 50.1), defaulting to the **PanVK direct-drive GPU stack (`GPU_STACK=panvk`)** upgraded to the unified `kbase-20261208` baseline (with P0 native `sync_file` fences and P1 4K fast batch), switchable via `u2604-gpu-stack panvk|panfrost|bridge`, paired with **`xwayland-kbase v1.2.0`** (flip enabled by default, 7 AFBC modifiers, `FenceFromFD` fix).

Compared with v1.1.0, v1.2.0 adds a native `seat0` graphical session with restored `sudo` & Polkit password auth, an online Steam installer (`u2604-install-steam`, zero Valve binary redistribution), Wine/Hangover CJK/HiDPI polish, keyboard Fn/Fx inversion + F4 screenshot (T15), fullscreen-only touchpad grab (T19-FS, freeform/split-screen never locks the pointer), 48 kHz low-latency PipeWire audio (T20), screen-off/idle power-saving sync (T22), USB peripheral passthrough & local kbuild support (T26), persistent China mirrors/DNS (T28), and full compatibility with the no-flash-`boot` `v1.2.6-antibrick` LKM. Cleaned and de-identified under our open-source redistribution policy: zero closed-source commercial apps, zero Valve binaries, zero `u2604-mali-bridge`, zero `.bak-pre-*` bloat, zero logs/keyrings/browser profiles/personal secrets.

### Files in this release / 本次发布文件

> Exact sizes and SHA-256 checksums are recorded in `SHA256SUMS` and `RELEASE-NOTES-v1.2.0.md`.

| File | Public? | Description |
|---|---|---|
| `ubuntu2604-xring-o1-panvk-public-rootfs-v1.2.0.tar.xz` | ✅ public | Cleaned v1.2.0 Ubuntu 26.04.1 ARM64 rootfs (under GitHub 2 GiB limit; supports both Droidspaces App "Import rootfs" and manual CLI `xz -dc \| tar`) |
| `u2604-host-oneclick-1.2.0.zip` | ✅ public | KernelSU host module (`version=v1.2.0`, `versionCode=1200`): `anland-sock-watch`, `brightnessd`, `touchpad-grabd` (T19-FS), `kbd-grabd` (T15+T19), `gpufreq-boostd`, `powersave-watch` (T22), `refresh-display.sh`, stock `usbserial`/`ftdi_sio` guard + optional GPL-2.0 `ko/{ch341,cp210x,pl2303}.ko` (`u2604-mali-bridge` **not** bundled) |
| `boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img` | ✅ public | **Optional** prebuilt kABI-safe `noksu-ds` GKI 6.18.21 `boot.img` (identical to v1.1.0; **unlocked BL ONLY** — skip if using `v1.2.6-antibrick` LKM) |
| `container.config.template` | ✅ public | De-identified v1.2.0 container config (`enable_hw_access=1`, `dns_servers=223.5.5.5,119.29.29.29`, blank `uuid`/`static_nat_ip`) |
| `README-IMPORT.md` | ✅ public | This bilingual guide |
| `RELEASE-NOTES-v1.2.0.md` | ✅ public | Concise bilingual v1.2.0 vs v1.1.0 changelog |
| `SHA256SUMS` | ✅ public | SHA-256 checksums of all release assets |

---

## 1. Host Requirements & Kernel Choices / 宿主机要求与内核路线选择

### 1.1 Mandatory App Requirements / 必备客户端要求

1. **Droidspaces App**: **v7.4.0** recommended (minimum v7.2.0+, bundles `droidspaces` + `busybox` runtime), granted root in KernelSU.
2. **Anland App (MANDATORY VERSION / 版本硬性要求)**: You **MUST** install **`anland-consumer-compat-5.19.apk`** (`com.anland.consumer` **5.19 compat**) from [`collegeming/xring-o3-droidspaces-package` Releases](https://github.com/collegeming/xring-o3-droidspaces-package/releases). Do **not** use upstream 5.23 / 5.24 / 6.x — otherwise Droidspaces cannot directly launch the Anland desktop and `xring_gralloc` hits `stride=0`.
3. **Storage**: ≥ 25 GB free on `/data` (64 GB sparse image recommended; expands to ~9.7 GiB).
4. **PC tools**: `adb` (`xz` / GNU `tar` only if taking the manual CLI rootfs path).

### 1.2 Kernel Route A (Recommended, No-Flash-`boot`): `v1.2.6-antibrick` LKM / 推荐路线 A（免刷 `boot`）：`v1.2.6-antibrick` LKM

Works on the **stock `boot` partition** (`6.18.21-android17-5-g284297031c53-abogki553682993-4k`), including **locked-Bootloader temporary-root devices** and unlocked devices that prefer not to modify `boot`:

- Install from sister repository **[`PECABOO/XringO1-Droidspaces-LKM`](https://github.com/PECABOO/XringO1-Droidspaces-LKM/releases/tag/v1.2.6-antibrick)**:
  - **Enhanced tier `v1.2.6-antibrick` (recommended)**: full `USER_NS` / `bwrap` (`droidspaces check` **35/35**), built-in kCFI 16B stub, `css_rstat_flush` NULL guard, and kernel-level `PIDFD_GET_USER_NAMESPACE` support — Ubuntu 26.04 (`systemd 259`) boots cleanly out of the box with zero `233/RUNTIME_DIRECTORY` workarounds. Default `mode=l0` preflights on boot; tap **Run** (`action.sh`) in KernelSU after each reboot.
  - **Stable tier `stable-nouserns-v1.2.6`**: no `USER_NS` / `bwrap`, 15 kernel hooks only, auto-loads ~30 s after boot (`34/35`); run the bundled `bin/ds-fix-container-systemd <name>` once for systemd 259.
- **Do NOT mix routes**: when using either LKM tier, **do NOT flash `boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img`**.

> [!NOTE]
> **Temporary-Root Compatibility Note / 锁 BL 临时 Root 兼容提示**: If a locked-BL temporary-root setup hits `exit code: 0` bounce-back or black screen under `noseccomp`, verify the temporary-root provider itself (see upstream README for community reference). External methods are third-party and used strictly at your own risk.

### 1.3 Kernel Route B (Optional, Unlocked BL Only): Direct `boot` Flash / 可选路线 B（仅限已解锁 BL）：直刷 `noksu-ds` 内核

- Only for **unlocked Bootloader** devices with KernelSU LKM in `init_boot` (never modify `init_boot`), whose stock `uname -r` matches `6.18.21-android17-5-g284297031c53-abogki553682993-4k`.
- Back up stock `boot_b` first, verify SHA-256 of `boot-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.img`, flash `boot` (`fastboot flash boot ...` or Kernel Flasher) without unpacking, and **disable all `XringO1-Droidspaces-LKM` tiers** before booting.

---

## 2. Default Credentials & Auth Model / 默认凭据与权限模型

In v1.2.0 (**T27**), passwordless `NOPASSWD` sudoers and temporary Polkit bypass rules were removed to match native Ubuntu desktop behavior:

| Item | Value / Behavior |
|---|---|
| Desktop & default user | `ubuntu` (UID `1000`, GID `1000`, groups incl. `sudo`, `video`, `render`, `plugdev`, `dialout`) |
| Default password (`ubuntu`) | **`ubuntu`** *(public release default — **change immediately** on first login via `passwd`!)* |
| `root` account | **Locked** (`root:*:` in `/etc/shadow`; use `sudo` from `ubuntu`) |
| Auto-login | Native `seat0` graphical session via `PAMName=u2604-autologin` (`Active=yes`, `Class=user`) — desktop boots straight in without a login screen |
| `sudo` & GUI elevation | Interactive password required (`sudo` in terminal and native GNOME Polkit prompt in GUI apps) |
| SSH | No SSH host keys pre-generated; if enabling `sshd`, run `sudo dpkg-reconfigure openssh-server` first |

> [!IMPORTANT]
> **Security reminder / 安全提醒**: Because `ubuntu` uses a known public release default password (`ubuntu`), run `passwd` immediately after importing the container, especially before enabling any network-facing services.

---

## 3. Quick Import & Setup / 快速导入与部署

### 3.1 Verify Checksums (PC) / 校验完整性

```bash
sha256sum -c SHA256SUMS
unzip -t u2604-host-oneclick-1.2.0.zip
```

### 3.2 Install Host Module & Apps / 安装客户端与宿主一键模块

1. Install **Droidspaces App** (`v7.4.0` recommended) and **`anland-consumer-compat-5.19.apk`**; grant root to both in KernelSU.
2. Install your chosen kernel route (§1.2 `v1.2.6-antibrick` LKM **or** §1.3 `boot.img` on unlocked BL).
3. In KernelSU Manager → Modules → Install from storage, flash **`u2604-host-oneclick-1.2.0.zip`** and reboot once.
   - The module installs payloads into `/data/adb/u2604-mali-host/` (persisting across upgrades), configures `sepolicy.rule`, starts `anland-sock-watch.sh`, `brightnessd`, `touchpad-grabd` (T19-FS), `kbd-grabd` (T15+T19), `gpufreq-boostd` (+ supervisor/watchdog), `u2604-powersave-watch.sh` (T22), and loads stock `usbserial`/`ftdi_sio` if present on `/vendor_dlkm`.
   - **`u2604-mali-bridge` and `/opt/mali-stack/` are NOT bundled** (undeclared-license third-party components from `collegeming/xring-o3-droidspaces-package`); `GPU_STACK=panvk` and `GPU_STACK=panfrost` do not need them. Only users wanting the `GPU_STACK=bridge` fallback must source `xring-o3-mali-stack` and `vkbridge-server` themselves (`/opt/mali-stack/` inside the container and `/data/adb/u2604-mali-host/u2604-mali-bridge` `0755` on the host).

### 3.3 Import Rootfs / 导入容器镜像

**Path A — Droidspaces App (`.tar.xz`, recommended for ease)**
1. Push the `.tar.xz` archive to `/sdcard/Download/`.
2. In Droidspaces App, tap **Import rootfs** and select the `.tar.xz` (creates a 64 GB sparse ext4 image and runs `post_extract_fixes.sh`).

**Path B — Manual CLI (`.tar.xz`, when preferring manual `losetup` + `tar`)**
```bash
adb shell su -c 'mkdir -p /data/local/Droidspaces/Containers/ubuntu2604'
adb shell su -c 'truncate -s 64G /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img'
adb shell su -c 'mkfs.ext4 -F -L u2604root /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img'
adb push ubuntu2604-xring-o1-panvk-public-rootfs-v1.2.0.tar.xz /data/local/tmp/
adb shell su -c '
  set -e
  W=/data/local/tmp/u2604-import
  mkdir -p "$W/mnt"
  LOOP=$(losetup -f --show /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img)
  mount -o rw,noatime "$LOOP" "$W/mnt"
  xz -dc /data/local/tmp/ubuntu2604-xring-o1-panvk-public-rootfs-v1.2.0.tar.xz \
    | tar --numeric-owner --xattrs --acls -xf - -C "$W/mnt"
  sync
  umount "$W/mnt"
  losetup -d "$LOOP"
  rmdir "$W/mnt" "$W"
  rm -f /data/local/tmp/ubuntu2604-xring-o1-panvk-public-rootfs-v1.2.0.tar.xz
'
```
*(Use GNU `tar` on the tablet; Toybox `tar` does not support `--xattrs` / `--acls`.)*

### 3.4 Configure Container (`container.config.template`) / 配置容器

Apply the settings from `container.config.template` to `/data/local/Droidspaces/Containers/ubuntu2604/container.config`:
- **`uuid=`**: **delete the placeholder line** so Droidspaces generates a fresh 32-hex UUID on first start.
- **`static_nat_ip=`**: set an unused IP in your host NAT subnet or delete the line for DHCP.
- **`enable_anland=1`**, **`enable_gpu_mode=1`**, **`enable_hw_access=1`** (T26 USB/peripheral passthrough; `xiaomi-hall` false-suspend already mitigated in `/etc/systemd/logind.conf.d/99-power-key.conf` & `sleep.conf.d/99-container.conf`).
- **`dns_servers=223.5.5.5,119.29.29.29`** (T28 persistent public DNS so domestic mirrors resolve cleanly without overseas CDN routing).
- **`bind_mounts=/dev/dma_heap:/dev/dma_heap,/data/local/tmp/mb-sock-ubuntu2604:/opt/mb-sock`**.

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
   u2604-gpu-stack status                            # active stack + available stacks
   /opt/u2604-xwayland-kbase/bin/Xwayland -version   # expect xwayland-kbase 1.2.0-5be94cc
   ```

---

## 4. Built-in Features & Usage in v1.2.0 / v1.2.0 核心特性与用法

| Subsystem | What's included & how to use it |
|---|---|
| **GPU Stack (`u2604-gpu-stack`)** | Unified **`kbase-20261208`** Mesa 26.3.0-devel (`PANVK_KBASE_WAIT_WFE` opt-in, P0 native `sync_file` fences, P1 4K fast batch, Valhall `DCD_FLAGS_2` HSR) + **`xwayland-kbase v1.2.0`** (flip on by default, 7 AFBC modifiers, Issue #5 + `FenceFromFD` fixed). Default **`GPU_STACK=panvk`** (120 Hz steady, zero crashes). Switch anytime via `sudo u2604-gpu-stack panvk\|panfrost\|bridge`. *(Note: experimental `panfrost` requires landscape `3200×2136` for 64 B stride alignment.)* |
| **Steam (`u2604-install-steam`)** | Zero Valve closed binaries pre-bundled. Double-click **"Install Steam"** on the desktop or run `u2604-install-steam` as `ubuntu` to fetch official `steamdeck_publicbeta_linuxarm64` from Valve CDN (SHA-256 verified), set up `steam-panvk`, official 128×128 icon, and `u2604-hangover-11.16` (Hangover 11.16 + DXVK 2.7.1 `arm64ec`). |
| **Wine / Hangover Polish (T14)** | `u2604-wine-polish.sh`, `wine-u2604`, `u2604-wine-smoke.sh`, and `u2604-probe.exe` pre-installed for CJK font substitution/FontLink, 144 DPI HiDPI scaling, Chinese IME, and PulseAudio 48 kHz routing (plus `DXVK v3.2.1` & `Box64` where included per manifest). |
| **Keyboard & Touchpad (T15 / T19 / T19-FS)** | `u2604-kbd-grabd` + `u2604-kbd-bridge`: **Fn+Fx** sends `F1..F12` to Ubuntu; **bare Fx** triggers shortcuts (**F4 `KEY_SYSRQ`** → Ubuntu screenshot; F1/F2/F3/F5/F6 → HyperOS; F7–F12 → Ubuntu). `u2604-touchpad-grabd` + `u2604-touchpad-bridge` (**T19-FS**): exclusively grabs touchpad **only when Anland is focused AND `mode=fullscreen`** — freeform/split-screen/PiP windows never trap the pointer! |
| **Audio (T20)** | PipeWire 1.6.2 locked to **48 kHz** (`/etc/pipewire/pipewire.conf.d/60-u2604-48k-lowlatency.conf`, `quantum=512` ≈ 10.7 ms, `min=256`, `max=1024`) with automatic `anland-speaker` / `anland-mic` reconnect. |
| **Power Saving (T22)** | Host `u2604-powersave-watch.sh` detects screen-off (`backlight==0`) or 60 s background idle → container `u2604-powersave-agent` switches PPD profile + `u2604-powersave-devfreq` caps GPU `max_freq` at 441.6 MHz & sets `balance_mode=1`, restoring on wake in <1 s. Control manually via `u2604-powersave-ctl on\|off\|status`. |
| **Peripherals & Disk Trim (T25 / T26)** | USB/serial/hidraw udev rules (`99-u2604-usb-dev.rules`), `other-seat` USB removable-media automount (`51-u2604-udisks-usb.rules`), Dock internal-disk hiding (`99-u2604-hide-system-volumes.rules`), `ubuntu` in `dialout`/`plugdev`, `fstrim.timer` weekly sparse image trim (`99-container.conf`), and `/opt/kbuild-6.18-g284/` metadata/symvers/audit tools (`g284.config`, `g284.Module.symvers`, `audit-ko.py`, `stock/`, `out/`) + `u2604-build-ko` (`src/` & `build/` 1.74 GiB excluded to stay under GitHub's 2 GiB asset limit; clone AOSP `common-android17-6.18` into `src/` if compiling on-device). |
| **Desktop Apps & Mirrors (T27 / T28)** | Native `.deb` Chromium (`nosnap.pref` blocks `snapd`), GNOME Software + Flatpak (`flathub`), CopyQ, LocalSend, `netease-cloud-music-gtk`, desktop utilities (`loupe`, `papers`, `file-roller`, `baobab`, `ffmpeg`, `localsearch-3`). Preconfigured domestic mirrors: TUNA APT, USTC Flathub, SJTUG PyPI, Ali `npmmirror` (run `u2604-apps-arm64.sh` with your own vendor `.deb`s if you want WeChat/QQ/WPS/VS Code/Bilibili; `~/.nvm` Node/`@deepseek-ai/dsh` omitted in v1.2.0 to keep `.tar.xz` under GitHub's 2 GiB cap). |

---

## 5. De-identification & Cleanliness Summary / 脱敏与合规清单

- **Removed proprietary/closed/unlicensed items**: zero WPS / VS Code / WeChat / QQ / Bilibili, zero personal `clash-verge` packages/configs, zero Valve/Steam client binaries (`~/.local/share/Steam`, `~/.steam`), zero `u2604-mali-bridge` and zero `/opt/mali-stack/` (strict license compliance), zero closed Windows fonts, zero root cron debug hooks (`/etc/cron.d/dsprobe`).
- **Removed bloat & backups**: purged `/opt/u2604-panvk.bak-pre-*`, `/opt/u2604-panfrost-exp.bak-pre-*`, `/opt/u2604-mesa-20261208-exp`, `/opt/u2604-xwayland-kbase.bak-*`, `/opt/kbuild-6.18-g284/{src,build}` (1.74 GiB), `/home/ubuntu/.nvm` (Node/`dsh`, excluded to stay under GitHub's 2 GiB asset cap), `/root/u2604-*-backup*`, apt caches, and logs (`/var/log`).
- **Scrubbed personal state**: `/etc/machine-id` zeroed (with `/var/lib/dbus/machine-id` symlinked), `/etc/ssh/ssh_host_*` removed, browser profiles/keyrings/shell histories/Wine user prefixes wiped, `/etc/shadow` reset (`ubuntu` → `ubuntu`, `root` locked), and all scripts/docs/binaries scanned with **0 hits** for local build paths, device serials, hostnames, private keys, or tokens.

---

## 6. Disclaimer / 免责声明

**中文**：本项目为**非官方社区研究项目**，与小米（Xiaomi）、玄戒（XRING）、ARM、Google、Canonical、Valve 及任何上游开源项目官方无关。**不包含**任何厂商专有闭源二进制（Mali 闭源驱动、固件、厂商 HAL 等）或商业软件。严禁用于规避 DRM、反作弊、许可校验或未授权访问。本项目严格按**「现状」（AS IS）**提供，不附带任何明示或默示担保；在生产设备、唯一设备或含重要数据的设备上使用的一切后果与风险均由使用者自行承担。完整条款见上游仓库 `DISCLAIMER.md`。

**English**: This is an **unofficial community research project**, not affiliated with Xiaomi, XRING, ARM, Google, Canonical, Valve, or any upstream project. It ships **no** vendor-proprietary binaries or closed-source commercial software and **must not** be used to circumvent DRM, anti-cheat, licensing, or device security. Provided **"AS IS"** without warranty of any kind; you assume 100% of all risk. See `DISCLAIMER.md` in the upstream repository for full terms.

---

## 7. Open-Source Licenses & Attribution / 开源许可归属

The project's own scripts and patches are released under **GPL-3.0** (third-party patches follow their upstream licenses: Mesa MIT, mutter GPL-2.0-or-later). Each packaged component's license text is preserved inside the rootfs at `/usr/share/doc/<pkg>/copyright` (and `/usr/share/common-licenses/`).

| Component | License | Upstream / Notes |
|---|---|---|
| [ravindu644/Droidspaces-OSS](https://github.com/ravindu644/Droidspaces-OSS) | GPL-3.0 | Container runtime (`v7.4.0` recommended) |
| [PECABOO/XringO1-Droidspaces-LKM](https://github.com/PECABOO/XringO1-Droidspaces-LKM) & [tiann/KernelSU](https://github.com/tiann/KernelSU) | GPL-2.0 / GPL-3.0 | No-flash-`boot` `v1.2.6-antibrick` LKM (co-maintained with `@ayyy7128`) & KernelSU |
| [mesa3d/mesa](https://gitlab.freedesktop.org/mesa/mesa) / [Alhkxsj/mesa](https://github.com/Alhkxsj/mesa) | MIT | Mesa `kbase-20261208` + PanVK / Native Panfrost + P0/P1 patches |
| [eMoonT/xwayland-kbase](https://github.com/eMoonT/xwayland-kbase) | MIT / X11 | `xwayland-kbase v1.2.0` (`5be94cc`) |
| [GNOME/mutter](https://gitlab.gnome.org/GNOME/mutter) & [SuperTurtleDev/anland](https://github.com/SuperTurtleDev/anland) | GPL-2.0-or-later / GPL-3.0 | GNOME 50 `mutter-anland` 50.1 + 4 `u2604-*` patches + Anland display pipe |
| [AndreRH/hangover](https://github.com/AndreRH/hangover), [doitsujin/dxvk](https://github.com/doitsujin/dxvk), [ptitSeb/box64](https://github.com/ptitSeb/box64) | LGPL-2.1 / Zlib / MIT | Wine Hangover 11.16, DXVK 2.7.1 / 3.2.1 `arm64ec`, Box64 |
| `container/steam/*` (`u2604-install-steam`, `steam-panvk`, `compat-hangover`) | GPL-3.0-or-later | Original online installer scripts; zero Valve binaries bundled |
| `kbd-grab`, `touchpad-bridge`, `gpufreq-boost`, `powersave`, `wine-polish` | GPL-3.0 | Original host/container daemons & scripts (`PECABOO/Droidspaces-Xring-O1`) |
| [collegeming/xring-o3-droidspaces-package](https://github.com/collegeming/xring-o3-droidspaces-package) | **Undeclared (未声明)** — **NOT bundled** | Referenced only for `anland-consumer-compat-5.19.apk` (user-installed on host) and optional user-supplied `GPU_STACK=bridge`; both `u2604-mali-bridge` and `/opt/mali-stack/` are **excluded** from v1.2.0 archives |
| Ubuntu 26.04.1 LTS packages | See `/usr/share/doc/<pkg>/copyright` | System, GNOME 50, PipeWire, Flatpak, and open-source desktop apps |

Full license details, acknowledgements, and upstream source links: <https://github.com/PECABOO/Droidspaces-Xring-O1> (`LICENSES.md`, `ACKNOWLEDGEMENTS.md`, `DISCLAIMER.md`).
