# ubuntu2604-xring-o1-panvk-public-rootfs — Import Guide / 导入指南

> **非官方社区研究项目 / Unofficial community research project.**
> 与小米（Xiaomi）、玄戒（XRING）、Google 及任何上游开源项目官方无关。
> Not affiliated with Xiaomi, XRING, Google, or any upstream project.

---

## 0. What this is / 这是什么

**中文**
这是面向 **Xiaomi Pad 7 Ultra（玄戒 O1 / XRING O1）** 的 Droidspaces 容器 rootfs 公开版：
Ubuntu 26.04 LTS + GNOME 50 桌面，PanVK 直驱 GPU 栈（`502c65c`），5 补丁
`libmutter-18.so.0.0.0`（含按需呈帧 `ANLAND_ON_DEMAND_PRESENT`）与智能包装版
`Xwayland 2:24.1.10-1`。已按 **方案 A（合规开源精简公开版）** 做过清洗与脱敏：
**移除了全部 5 款闭源商业软件**，删除了所有日志、密钥环、浏览器数据与本机路径，
`/etc/machine-id` 置零，无 SSH 主机密钥。

**English**
A public Droidspaces container rootfs for **Xiaomi Pad 7 Ultra (XRING O1)**:
Ubuntu 26.04 LTS + GNOME 50 desktop, PanVK direct-drive GPU stack (`502c65c`),
5-patch `libmutter-18.so.0.0.0` (incl. on-demand present
`ANLAND_ON_DEMAND_PRESENT`) and the smart-wrapper `Xwayland 2:24.1.10-1`.
Cleaned and de-identified under **Plan A (compliant open-source slim public
release)**: **all 5 closed-source commercial apps removed**, all logs, keyrings,
browser data and local paths deleted, `/etc/machine-id` zeroed, no SSH host keys.

### Files in this directory / 本目录文件

| File | Public? | Description |
|---|---|---|
| `ubuntu2604-xring-o1-panvk-public-rootfs.tar.xz` | ✅ public | **Same rootfs, App-importable format** (Droidspaces "Import rootfs" button; ~1.6 GB, slower to extract) |
| `ubuntu2604-xring-o1-panvk-public-rootfs.tar.zst` | ✅ public | Cleaned rootfs archive (manual import via CLI; ~2.0 GB, fast) |
| `container.config.template` | ✅ public | De-identified container config template |
| `u2604-host-oneclick-1.1.0.zip` | ✅ public | KernelSU module: the 5 host daemons + `refresh-display.sh` (§2A.1; MaliBridge binary **not** bundled) |
| `README-IMPORT.md` | ✅ public | This guide |
| `SHA256SUMS` | ✅ public | Checksums of the five public files above |

---

## 1. Host requirements / 宿主机要求

**中文**
1. Xiaomi Pad 7 Ultra（玄戒 O1），已解锁 bootloader；
2. 已刷入支持 Droidspaces 的内核 + KernelSU（LKM 形态，`init_boot` 保持不动）；
3. 已安装 Droidspaces App（建议 v7.3.0+ / v7.2.0+，自带 `droidspaces` + `busybox` 运行时）与 **Anland 5.19 兼容版**（**务必**从 [`collegeming/xring-o3-droidspaces-package` Releases](https://github.com/collegeming/xring-o3-droidspaces-package/releases) 下载 `anland-consumer-compat-5.19.apk`，`com.anland.consumer`，否则会导致 Droidspaces 无法直接启动 Anland 桌面），均已授根权限；
4. 宿主侧 5 个常驻守护进程已部署（Anland socket watch、MaliBridge、brightnessd、
   touchpad-grabd、gpufreq-boostd）——见 §2A 一键模块；
5. `/data` 剩余空间 ≥ 20 GB（rootfs 展开约 8 GiB，镜像按 64 GiB 稀疏创建）；
6. PC 侧：`adb`（走 App 导入时不再需要 `zstd`/GNU `tar`）。

**English**
1. Xiaomi Pad 7 Ultra (XRING O1) with an unlocked bootloader;
2. A Droidspaces-capable kernel + KernelSU (LKM form, `init_boot` untouched);
3. Droidspaces App (v7.3.0+ recommended / v7.2.0+, bundles the `droidspaces` + `busybox` runtime) and **Anland 5.19 compat** (**must** use `anland-consumer-compat-5.19.apk` from [`collegeming/xring-o3-droidspaces-package` Releases](https://github.com/collegeming/xring-o3-droidspaces-package/releases), `com.anland.consumer`; other versions prevent Droidspaces from directly launching the Anland desktop) installed, both granted root;
4. The 5 host-side daemons deployed (Anland socket watch, MaliBridge,
   brightnessd, touchpad-grabd, gpufreq-boostd) — see the one-click module in §2A;
5. ≥ 20 GB free on `/data` (rootfs expands to ~8 GiB; image is created 64 GiB sparse);
6. On the PC: `adb` (`zstd` / GNU `tar` are only needed for the manual CLI path).

> ⚠️ **高风险操作警示 / High-risk warning.** 刷写 boot/init_boot、关闭 KernelSU 集成、
> 修改内核命名空间与 `task_struct` 布局、SELinux permissive、替换系统级 GPU 栈，
> 均可能导致**设备变砖、数据永久丢失、失去保修、OTA 失败、支付类应用不可用**。
> **所有操作风险自负**，动手前请完整备份并确认自己有能力救砖。
> Flashing boot/init_boot, altering kernel namespaces / `task_struct` layout,
> permissive SELinux and replacing the system GPU stack can **brick the device,
> permanently lose data, void the warranty, break OTA and payment apps**.
> **You assume all risk.** Back up everything first and make sure you can unbrick.

---

## 2. Import steps / 导入步骤（manual CLI path / 手动命令行路径）

> Prefer the short path? Jump to **§2A** — App "Import rootfs" + one KernelSU module.
> 想走短路径？直接看 **§2A**：App 导入 + 一个 KernelSU 模块。

### Step 1 — Verify checksums / 校验完整性（PC）

```bash
cd ubuntu2604-xring-o1-20261206
sha256sum -c SHA256SUMS
zstd -t ubuntu2604-xring-o1-panvk-public-rootfs.tar.zst
tar --zstd -tf ubuntu2604-xring-o1-panvk-public-rootfs.tar.zst >/dev/null && echo ARCHIVE_OK
```

All three must succeed. / 三项必须全部通过。

### Step 2 — Create the sparse rootfs image / 创建稀疏镜像（平板）

```bash
adb shell su -c 'mkdir -p /data/local/Droidspaces/Containers/ubuntu2604'
adb shell su -c 'truncate -s 64G /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img'
adb shell su -c 'mkfs.ext4 -F -L u2604root /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img'
```

> `truncate` keeps the image sparse, so it only consumes the ~8 GiB actually
> written. / `truncate` 保持稀疏，实际只占用已写入的约 8 GiB。

### Step 3 — Extract the rootfs into the image / 解包进镜像（平板）

The archive is a standard Droidspaces rootfs: numeric UIDs/GIDs, permissions,
symlinks and xattrs/ACLs are all preserved. Stream it straight into the image:

```bash
adb push ubuntu2604-xring-o1-panvk-public-rootfs.tar.zst /data/local/tmp/
adb shell su -c '
  set -e
  W=/data/local/tmp/u2604-import
  mkdir -p $W/mnt
  LOOP=$(losetup -f --show /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img)
  mount -o rw,noatime "$LOOP" $W/mnt
  zstd -dc /data/local/tmp/ubuntu2604-xring-o1-panvk-public-rootfs.tar.zst \
    | tar --numeric-owner --xattrs --acls -xf - -C $W/mnt
  sync
  umount $W/mnt
  losetup -d "$LOOP"
  rmdir $W/mnt $W
  rm -f /data/local/tmp/ubuntu2604-xring-o1-panvk-public-rootfs.tar.zst
'
```

> Use the tablet's own GNU `tar` (or a chroot of the extracted tree) so that
> `--xattrs`/`--acls` are honoured. Toybox `tar` is **not** sufficient.
> 请使用平板上的 GNU `tar`（或在解包后的树里 chroot），Toybox `tar` 不支持
> `--xattrs` / `--acls`。

### Step 4 — Write the container config / 写入容器配置（平板）

Copy `container.config.template` to
`/data/local/Droidspaces/Containers/ubuntu2604/container.config` and edit:

- **`uuid=`** — **delete the line** so Droidspaces generates a fresh one, or
  supply your own unique 32-hex-digit value. A literal placeholder will not boot.
  **删除整行**让 Droidspaces 自动生成，或自行填入唯一的 32 位十六进制串；
  保留占位符字面量将无法启动。
- **`static_nat_ip=`** — set a free IP inside your own host NAT subnet, or
  delete the line to use DHCP. 改成你自己 NAT 网段内的空闲地址，或删行用 DHCP。
- **`rootfs_path=`** — must match where you created `rootfs.img`.
- **`bind_mounts=`** — the host dir `/data/local/tmp/mb-sock-<name>` must match
  `name=` (here `mb-sock-ubuntu2604`).

### Step 5 — First boot / 首次启动

```bash
adb shell su -c '/data/local/Droidspaces/bin/droidspaces \
  -C /data/local/Droidspaces/Containers/ubuntu2604/container.config start'
adb shell su -c 'sh /data/local/tmp/mb-sock-ubuntu2604/refresh-display.sh ubuntu2604'
```

`refresh-display.sh` repoints the stable display-socket alias at the fresh
per-boot Anland broker socket and re-attaches `com.anland.consumer`. Without it
`gnome-shell` blocks on `SCREEN_INFO` and systemd kills it after its ~90 s
`Type=notify` timeout. 每次容器 stop/start 后都必须执行一次。

### Step 6 — Sanity check / 健康检查

```bash
adb shell su -c '/data/local/Droidspaces/bin/droidspaces \
  -C /data/local/Droidspaces/Containers/ubuntu2604/container.config run -- /bin/bash -s' <<'EOF'
ps -eo pid,args | grep -E "gnome-shell|Xwayland" | grep -v grep
cat /etc/ubuntu2604-desktop.conf          # expect GPU_STACK=panvk
ls -l /opt/u2604-panvk/libvulkan_panfrost.so
EOF
```

Expected: `gnome-shell --mode=ubuntu` and `Xwayland :0` running, and
`GPU_STACK=panvk`. 预期能看到 `gnome-shell` 与 `Xwayland` 进程，且 `GPU_STACK=panvk`。

### Step 7 — Host-side daemons / 宿主守护进程

Make sure the 5 host daemons are running **before** starting the container.
After every container restart, re-run `refresh-display.sh` (Step 5).
容器启动前请确认宿主 5 个守护进程在线；每次容器重启后都要重跑
`refresh-display.sh`。

---

## 2A. One-click path: App import + host module / 一键路径：App 导入 + 宿主模块

The manual path above needs a PC with `zstd`/GNU `tar` and a dozen shell
commands. This section is the short path: one KernelSU module on the host
and one archive imported from the Droidspaces App.

**中文**

| 步骤 | 做什么 | 产物 / 位置 |
|---|---|---|
| 1 | 刷入 `noksu-ds` GKI 6.18.21 内核（Release `v1.1.0` / `v1.0.0`，或按 [`no-flash-boot-lkm-guide.md`](no-flash-boot-lkm-guide.md) 走免刷 `boot` LKM 路线），刷入 KernelSU LKM 版 `init_boot` | 重启后 `droidspaces check` 10/10 MUST + 9/10 RECOMMENDED + 9/9 OPTIONAL |
| 2 | 安装 Droidspaces App（建议 `v7.3.0+`）与 [`collegeming/xring-o3-droidspaces-package` Releases](https://github.com/collegeming/xring-o3-droidspaces-package/releases) 中的 **`anland-consumer-compat-5.19.apk`**（切勿用其他版本，否则 Droidspaces 无法直接启动 Anland 桌面），在 KernelSU 里给两者授根 | `com.droidspaces.app`、`com.anland.consumer` |
| 3 | 在 KernelSU 里安装 **`u2604-host-oneclick-1.1.0.zip`** 模块（§2A.1），重启一次 | `/data/adb/modules/u2604_mali_host/` + `/data/adb/u2604-mali-host/` |
| 4 | 把 `ubuntu2604-xring-o1-panvk-public-rootfs.tar.xz` 推到平板（`adb push … /sdcard/Download/`），在 Droidspaces App 里点 **Import rootfs**，选这个 `.tar.xz` | App 自动建 64 GB 稀疏 ext4、解包、跑 `post_extract_fixes.sh` |
| 5 | 在 App 里按 §2A.2 填容器配置（或直接导入 `container.config.template` 的值） | `Containers/ubuntu2604/container.config` |
| 6 | App 里点 Start。模块里的 `anland-sock-watch` 会自动把 display 别名指向新 broker socket；**若 consumer 没附着**，在宿主跑一次 `sh /data/local/tmp/mb-sock-ubuntu2604/refresh-display.sh ubuntu2604` | 桌面出现 |

**English**

| Step | What | Result / location |
|---|---|---|
| 1 | Flash the `noksu-ds` GKI 6.18.21 kernel (Release `v1.1.0` / `v1.0.0`, or follow [`no-flash-boot-lkm-guide.md`](no-flash-boot-lkm-guide.md#english) for the no-flash-`boot` LKM route) and the KernelSU LKM `init_boot` | After reboot `droidspaces check` reports 10/10 MUST + 9/10 RECOMMENDED + 9/9 OPTIONAL |
| 2 | Install Droidspaces App (`v7.3.0+` recommended) and **`anland-consumer-compat-5.19.apk`** from [`collegeming/xring-o3-droidspaces-package` Releases](https://github.com/collegeming/xring-o3-droidspaces-package/releases) (other versions prevent Droidspaces from directly launching the Anland desktop); grant root to both in KernelSU | `com.droidspaces.app`, `com.anland.consumer` |
| 3 | Install the **`u2604-host-oneclick-1.1.0.zip`** KernelSU module (§2A.1) and reboot once | `/data/adb/modules/u2604_mali_host/` + `/data/adb/u2604-mali-host/` |
| 4 | `adb push ubuntu2604-xring-o1-panvk-public-rootfs.tar.xz /sdcard/Download/`, then **Import rootfs** in the Droidspaces App and pick the `.tar.xz` | The App creates the 64 GB sparse ext4, extracts and runs `post_extract_fixes.sh` |
| 5 | Fill in the container config in the App as in §2A.2 (or paste the values from `container.config.template`) | `Containers/ubuntu2604/container.config` |
| 6 | Tap Start. The module's `anland-sock-watch` re-points the display alias to the new broker socket automatically; **if the consumer is not attached**, run `sh /data/local/tmp/mb-sock-ubuntu2604/refresh-display.sh ubuntu2604` on the host once | Desktop appears |

**Why `.tar.xz` and not `.tar.zst` / 为什么是 `.tar.xz`**
The App's importer only accepts `.tar.gz` (`busybox tar -xzpf`) and `.tar.xz`
(`busybox xzcat | tar -xpf`); `.tar.zst` is rejected by the file picker. Both
archives in this directory hold the **same** 230,360 entries with identical
content — pick whichever path you use. The App's validator requires the
top-level `bin/ sbin/ etc/ usr/` entries to be present at the archive root
(they are) and rejects archives wrapped in a single `rootfs/` folder.
App 导入按钮只认 `.tar.gz`（`busybox tar -xzpf`）与 `.tar.xz`
（`busybox xzcat | tar -xpf`），`.tar.zst` 会被文件选择器拒掉。本目录两个包
内容完全相同（230,360 条目），按路径任选其一。App 的校验器要求归档根下
直接有 `bin/ sbin/ etc/ usr/`（已满足），且拒绝外面套一层 `rootfs/` 目录的包。

**What `post_extract_fixes.sh` does to this rootfs / 导入后 App 会改什么**
The App runs its generic `post_extract_fixes.sh` after extraction. On this
rootfs every change is already present (the reference container was itself
App-imported), so it is idempotent: it rewrites `/etc/machine-id` (a fresh
random one — expected), masks `systemd-networkd-wait-online.service` and
`systemd-journald-audit.socket`, drops `99-netmode-limit.conf` on the network
units, writes `/etc/systemd/network/10-eth-dhcp.network`, `journald.conf.d/ds-logging.conf`
and `logind.conf.d/99-power-key.conf`. busybox `tar` ignores the pax
`xattrs`/`acls` headers; nothing in this rootfs depends on them.
App 解包后会跑通用 `post_extract_fixes.sh`。本 rootfs 的参考容器本身就是 App
导入的，这些改动已经全在，所以是幂等的：重写 `/etc/machine-id`（随机新值，
符合预期）、屏蔽 `systemd-networkd-wait-online.service` 与
`systemd-journald-audit.socket`、给网络单元加 `99-netmode-limit.conf`、写
`10-eth-dhcp.network`、`journald.conf.d/ds-logging.conf` 与
`logind.conf.d/99-power-key.conf`。busybox `tar` 不认 pax 的 `xattrs`/`acls` 头，
本 rootfs 没有依赖它们的内容。

### 2A.1 The host module / 宿主一键模块

`u2604-host-oneclick-1.1.0.zip` is a standard KernelSU module zip (`module.prop` +
`service.sh` + `customize.sh` + `sepolicy.rule` + `persist/` payload). `customize.sh`
copies the payload to `/data/adb/u2604-mali-host/` so it survives module updates. `service.sh` runs at the
late_start stage once `/data` is mounted and launches, each under its own
pidfile-guarded supervisor in the root cgroup:

| Daemon | Serves | Container-side consumer |
|---|---|---|
| `anland-sock-watch.sh` | re-points `/data/local/tmp/display_daemon.sock` and `/data/local/tmp/ubuntu2604-display.sock` to the live `Net/anland-<hash>.sock` within ~2 s of every container (re)start | `mutter-anland` (without it gnome-shell burns a 90 s Type=notify timeout per round) |
| `u2604-mali-bridge` (MaliBridge host, hot-standby stack) — **optional, not bundled** | `/opt/mb-sock/mali.sock` | `/opt/mali-stack` (`GPU_STACK=mali` fallback) |
| `u2604-brightnessd` | `/opt/mb-sock/brightness.sock` | GNOME brightness slider ↔ Android global brightness |
| `u2604-touchpad-grabd` | `/opt/mb-sock/touchpad.sock`, `touchpad-ctl.sock` | `u2604-touchpad-bridge` (magnetic keyboard touchpad) |
| `u2604-gpufreq-boostd` | `/opt/mb-sock/gpufreq-boost.status` | XRING O1 GPU frequency lazy boost |

The module creates `/data/local/tmp/mb-sock-ubuntu2604/` (0777) and copies
`refresh-display.sh` into it. It never uses `pkill`/`killall`; every daemon is
signalled only by the exact PID its supervisor started. It does not touch the
kernel, `init_boot` or the system GPU stack.

> **MaliBridge is not in the zip.** `u2604-mali-bridge` is a renamed third-party
> `vkbridge-server` from `collegeming/xring-o3-droidspaces-package` (release
> `xring-o3-mali-host-2026.11.08-2`), whose licence is undeclared, so it is
> neither bundled here nor in the public repository. The primary GPU stack in
> this rootfs is **PanVK** (`GPU_STACK=panvk`) and needs nothing on the host.
> Only users who want the `GPU_STACK=mali` hot-standby need to fetch that
> release themselves and drop `vkbridge-server` as
> `/data/adb/u2604-mali-host/u2604-mali-bridge` (0755); `service.sh` starts
> `supervisor.sh` only when that file exists.
`u2604-host-oneclick-1.1.0.zip` 是标准 KernelSU 模块包（`module.prop` + `service.sh` +
`customize.sh` + `sepolicy.rule` + `persist/` 载荷），`customize.sh` 会把载荷复制到
`/data/adb/u2604-mali-host/`，模块升级也不会丢。`service.sh` 在 late_start 阶段执行，把 5 个守护各自
用 pidfile 守护的 supervisor 拉到根 cgroup。模块自建
`/data/local/tmp/mb-sock-ubuntu2604/`（0777）并放入 `refresh-display.sh`；全程
不用 `pkill`/`killall`，只对自己启动的精确 PID 发信号；不碰内核、`init_boot`
与系统 GPU 栈。

> **MaliBridge 不在 zip 里。** `u2604-mali-bridge` 是第三方
> `collegeming/xring-o3-droidspaces-package`（release `xring-o3-mali-host-2026.11.08-2`）
> 的 `vkbridge-server` 改名，许可未声明，因此本包与公开仓库都不分发它。本 rootfs
> 的主 GPU 栈是 **PanVK**（`GPU_STACK=panvk`），宿主侧不需要任何东西。只有要用
> `GPU_STACK=mali` 热备的用户才需要自行去该 release 取 `vkbridge-server`，放到
> `/data/adb/u2604-mali-host/u2604-mali-bridge`（0755）；`service.sh` 仅在该文件存在
> 时才启动 `supervisor.sh`。

### 2A.2 Container settings in the App / App 内容器配置

| Key | Value | Note |
|---|---|---|
| name / hostname | `ubuntu2604` | |
| rootfs | **sparse image**, 64 GB | The App's "Import rootfs" creates it |
| `enable_anland` | `1` | Required for the display pipe |
| `enable_gpu_mode` | `1` | Exposes `/dev/mali0`, `/dev/dma_heap/*` into the container |
| `net_mode` | `nat` | `static_nat_ip` optional |
| `bind_mounts` | `/dev/dma_heap:/dev/dma_heap,/data/local/tmp/mb-sock-ubuntu2604:/opt/mb-sock` | The second entry is what the 5 daemons talk through |
| `use_sparse_image` / `sparse_image_size_gb` | `1` / `64` | |
| `uuid` | leave for the App to generate | Do **not** paste the `<GENERATED_…>` placeholder from the template |

Everything else can stay at the App's defaults. `container.config.template` is
the same set of keys with the `static_nat_ip` and `uuid` values blanked.
其余保持 App 默认即可。`container.config.template` 是同一组键，只是
`static_nat_ip` 与 `uuid` 留空。

---

## 3. Built-in software / 内置软件

**中文 — 已保留（开源 / 社区软件）**

| 组件 | 说明 |
|---|---|
| Ubuntu 26.04 LTS + GNOME 50 | 中文 `zh_CN.UTF-8`，时区 `Asia/Shanghai` |
| PanVK 运行时 | `/opt/u2604-panvk`（`lib` / `share` / `include` / `panvk-run` / ICD JSON / `libvulkan_panfrost.so` 软链），基于 `502c65c` |
| Mali 桥接热备栈 | `/opt/mali-stack/current`（Mesa 改版 + 连宿主 `u2604-mali-bridge` 的客户端 ICD，**非 Mali 闭源驱动**，见 §7）；仅 `GPU_STACK=mali` 时启用，默认 `panvk` |
| `libmutter-18.so.0.0.0` | 5 补丁版（含按需呈帧 + 空闲保活） |
| `xwayland 2:24.1.10-1` | 补丁版，`apt-mark hold`，含 `/usr/bin/Xwayland` 智能包装 |
| Chromium | 原生 `.deb`（**非 Snap**，snapd 已被 `nosnap.pref` 钉死） |
| GNOME Software | 含 PackageKit 免密规则 `50-u2604-packagekit.rules` |
| `gnome-shell-extension-manager` | + `Add to Desktop v17` + 4 个定制扩展（`clock-left`、`android-brightness`、`snappy-swipe`、`dsh-focus`） |
| CopyQ | 剪贴板管理 |
| LocalSend | 局域网传文件 |
| `netease-cloud-music-gtk` | 网易云音乐（仅程序，用户数据已清空） |
| **DeepSeek Harness（`@deepseek-ai/dsh` 0.2.2-rc.5，MIT）** + Node 24 | 仅保留程序、桌面快捷方式与本地认证桥 `dsh-portal` / `dsh-auth-bridge.mjs`，**用户数据（`~/.dsh`）已清空** |

> `/usr/local/bin/wine-mali`、`wine64-box` 两个包装脚本依赖的 Box64 / Wine **未随包提供**，
> 仅为热备栈的启动模板，默认不可用。

**English — retained (open-source / community)**

Ubuntu 26.04 LTS + GNOME 50 (`zh_CN.UTF-8`, `Asia/Shanghai`); the PanVK runtime
under `/opt/u2604-panvk` (`lib`/`share`/`include`/`panvk-run`/ICD JSON/
`libvulkan_panfrost.so` symlink) based on `502c65c`; the Mali-bridge hot-standby
stack at `/opt/mali-stack/current` (a Mesa re-build plus a client ICD talking to
the host `u2604-mali-bridge` — **not** a closed Mali driver, see §7; only used
when `GPU_STACK=mali`, default is `panvk`); the 5-patch
`libmutter-18.so.0.0.0`; the patched `xwayland 2:24.1.10-1` on `apt-mark hold`
with the smart `/usr/bin/Xwayland` wrapper; Chromium as a native `.deb` (**not**
Snap — snapd is pinned out by `nosnap.pref`); GNOME Software with the PackageKit
polkit rule; `gnome-shell-extension-manager` + `Add to Desktop v17` + the 4
custom extensions; CopyQ; LocalSend; `netease-cloud-music-gtk` (binary only,
user data wiped); **DeepSeek Harness (`@deepseek-ai/dsh` 0.2.2-rc.5, MIT)** on
Node 24 (program, desktop launcher and the local auth bridge `dsh-portal` /
`dsh-auth-bridge.mjs` only, **`~/.dsh` wiped**).

> The wrapper scripts `/usr/local/bin/wine-mali` and `wine64-box` depend on
> Box64 / Wine that are **not** shipped; they are launch templates for the
> hot-standby stack and inert by default.

---

## 4. Optional closed-source apps — install them yourself / 可选闭源应用（自行安装）

**中文**
本公开版 **不包含** 任何闭源商业软件。以下 5 款已从镜像中彻底移除：

| 软件 | 包名 |
|---|---|
| WPS Office | `wps-office` |
| VS Code | `code` |
| 微信 WeChat | `wechat` |
| QQ | `linuxqq` |
| 哔哩哔哩（移植版） | `io.github.msojocs.bilibili` |

如需使用，请**自行从各厂商官方渠道下载 `.deb`**（本发布不附带任何 `.deb`，
也不提供下载链接），然后在容器内执行镜像自带的两个脚本：

```bash
# 1) 容器本地化（snapd 钉死 / PackageKit 规则 / zh_CN + 北京时间），已预置可跳过
/usr/local/share/u2604/u2604-container-localization.sh

# 2) 放置厂商 .deb 到 /opt/mb-sock/apps-debs 后安装 10 款 ARM64 应用
DEB_DIR=/opt/mb-sock/apps-debs /usr/local/share/u2604/u2604-apps-arm64.sh
```

`u2604-apps-arm64.sh` 负责安装 5 款厂商 `.deb`（WeChat / QQ / WPS / VS Code /
Bilibili）以及开源侧 5 款（Chromium / GNOME Software / CopyQ / Extension
Manager / DING + Add to Desktop）。**本发布已预装开源侧 5 款**，脚本是幂等的，
重复执行只会跳过已安装的包。

**English**
This public release ships **no** closed-source commercial software. The
following 5 were completely removed:

WPS Office (`wps-office`), VS Code (`code`), WeChat (`wechat`), QQ (`linuxqq`),
Bilibili port (`io.github.msojocs.bilibili`).

If you want them, **download the `.deb` files from each vendor's official
channel yourself** (no `.deb` files and no download links are provided here),
then run the two scripts that ship inside the image:

```bash
/usr/local/share/u2604/u2604-container-localization.sh
DEB_DIR=/opt/mb-sock/apps-debs /usr/local/share/u2604/u2604-apps-arm64.sh
```

`u2604-apps-arm64.sh` installs the 5 vendor `.deb`s plus the 5 open-source
ones. The open-source 5 are **already installed** in this release; the script
is idempotent and will simply skip them.

---

## 5. De-identification summary / 脱敏清单

**中文** — 本公开版已执行：

- 卸载并清除 5 款闭源商业软件及其残留目录（`/opt/kingsoft`、`/opt/xiezuo`、
  `/opt/wechat`、`/opt/QQ`、`/opt/apps/io.github.msojocs.bilibili`、`/usr/share/code`、
  桌面快捷方式）；`dpkg --audit` 输出为空；
- 删除构建产物与缓存（`/opt/u2604-panvk/{build,src,backup}`、
  `/home/ubuntu/{mutter-anland-build,_build,.cache,.npm}`、apt 缓存与列表、
  `/var/backups`、`/tmp`、`/var/tmp`），体积从约 21 GiB 降至约 7.7 GiB；
- 删除 `/var/log` 下全部日志（`syslog` / `kern.log` / `auth.log` / `dpkg.log` /
  `apt/*` / `fontconfig.log` 等，仅保留指向 `systemd/README.logs` 的 `README`）
  以及用户目录内的运行残留（CopyQ 日志、billion-context 日志、gvfs 元数据、
  `.dotnet` CRL 缓存、pnpm 悬空项目链）；
- 彻底清除 WPS 卸载后遗留的孤儿文件（`/usr/bin/xiezuo`、
  `/usr/lib/mozilla/plugins/libbrowsergrapher.so`、
  `/usr/share/mime/packages/business-office.xml`、约 240 个
  `application-wps-office.*.png` 图标、`{etc/skel,root,home/ubuntu}/模板/WPS*`
  示例文档），并移除 `~/.config/mimeapps.list` 中 96 条指向已卸载 WPS 的默认关联；
- 删除 foot 残留的 `graphical-session.target.wants/foot-server.{service,socket}`
  悬空软链；
- 清除全部用户隐私：`.bash_history`、`.viminfo`、`.lesshst`、`.pki`、
  `.local/share/keyrings`、`.local/share/pki`、`.config/pulse/cookie`、
  `recently-used.xbel`、浏览器数据（Chromium / Epiphany）、各应用配置与凭据、
  DeepSeek 用户数据、`Downloads/*`、`/root/{.ssh,.cache,.npm,.local}`；
- `/opt/mali-stack/*/manifest.env` 中的设备标识字段去除序列号，只保留机型代号；
- `/etc/machine-id` 截断为 0 字节，`/var/lib/dbus/machine-id` 指向它；删除全部
  `/etc/ssh/ssh_host_*`；
- 全树（`etc`、`usr/local`、`usr/share`、`usr/lib`、`lib`、`home`、`root`、`opt`、`var`，
  文本 + 二进制）自动复扫：构建机本地路径、两台设备序列号、设备型号码、
  API / 网关密钥名、交接文档名、项目目录名等模式 **命中数全部为 0**；
  厂商专有 GPU 二进制（`libGLES_mali` / `libEGL_mali` / `libvulkan.*mali` /
  gralloc / hwcomposer / `ndk_translation` / `.dtb` / `.mbn`）**0 命中**。

**English** — this release has:

- Purged the 5 closed-source apps and all residue dirs; `dpkg --audit` is empty;
- Removed build artifacts and caches, shrinking the image from ~21 GiB to ~7.7 GiB;
- Deleted every file under `/var/log` (`syslog` / `kern.log` / `auth.log` /
  `dpkg.log` / `apt/*` / `fontconfig.log` …; only the `README` →
  `systemd/README.logs` link remains) and the runtime residue inside the home
  directory (CopyQ logs, billion-context logs, gvfs metadata, `.dotnet` CRL
  caches, a dangling pnpm project link);
- Removed the orphan files WPS left behind after its purge (`/usr/bin/xiezuo`,
  `/usr/lib/mozilla/plugins/libbrowsergrapher.so`,
  `/usr/share/mime/packages/business-office.xml`, ~240
  `application-wps-office.*.png` icons, the `{etc/skel,root,home/ubuntu}/模板/WPS*`
  sample documents) and the 96 WPS default-handler lines in `~/.config/mimeapps.list`;
- Removed the dangling `graphical-session.target.wants/foot-server.{service,socket}`
  symlinks left by foot;
- Wiped all user privacy data: shell histories, `.viminfo`, `.lesshst`, `.pki`,
  keyrings, the PulseAudio cookie, `recently-used.xbel`, browser data (Chromium /
  Epiphany), every app config/credential store, DeepSeek user data,
  `Downloads/*` and `/root/{.ssh,.cache,.npm,.local}`;
- Stripped the serial number from the device field of `/opt/mali-stack/*/manifest.env`
  (model code only);
- Zeroed `/etc/machine-id` (with `/var/lib/dbus/machine-id` pointing at it) and
  deleted all `/etc/ssh/ssh_host_*`;
- Passed a full-tree automated re-scan (`etc`, `usr/local`, `usr/share`, `usr/lib`,
  `lib`, `home`, `root`, `opt`, `var`; text + binary) with **zero hits** for the
  build-machine local paths, both device serials, device model codes, API/gateway
  key names, handoff-document names and project directory names; vendor-proprietary
  GPU binaries (`libGLES_mali` / `libEGL_mali` / `libvulkan.*mali` / gralloc /
  hwcomposer / `ndk_translation` / `.dtb` / `.mbn`) — **zero hits**.

---

## 6. Disclaimer / 免责声明

**中文**
本项目为**非官方研究项目**，与小米（Xiaomi）、玄戒（XRING）、Google 及任何上游
开源项目官方无关。**不包含**任何厂商专有二进制（Mali 驱动、固件、厂商 HAL 等），
也**不得**用于规避 DRM、反作弊系统、许可校验或任何付费机制，或绕过设备安全机制
用于未授权访问。本项目按「现状」（AS IS）提供，不附带任何明示或默示担保。在
**生产设备、唯一设备、含重要数据的设备**上使用的后果由使用者自行承担。
若权利人认为本发布内容侵犯其合法权益，请通过上游仓库 Issues 联系，我们会在核实后
及时删除相关内容。

**English**
This is an **unofficial research project**, not affiliated with Xiaomi, XRING,
Google or any upstream project. It contains **no** vendor-proprietary binaries
(Mali drivers, firmware, vendor HALs) and **must not** be used to circumvent DRM,
anti-cheat, licence checks or any payment mechanism, nor to bypass device
security for unauthorised access. Provided **AS IS**, without any express or
implied warranty. Using it on a **production device, your only device, or a
device holding important data** is entirely at your own risk. If a rights holder
believes this release infringes their rights, please open an issue on the
upstream repository and the content will be removed after verification.

---

## 7. Open-source licences & attribution / 开源许可归属

**中文** — 本 rootfs 内含大量第三方开源软件，各自遵循其上游许可（GPL / LGPL /
MIT / MPL / Apache / BSD 等）。整体工程脚本与补丁以 **GPL-3.0** 发布；
第三方补丁沿用其上游许可（Mesa 补丁 **MIT**，mutter 补丁 **GPL-2.0-or-later**）。
核心上游项目与许可：

| 项目 | 许可 | 用途 |
|---|---|---|
| [ravindu644/Droidspaces-OSS](https://github.com/ravindu644/Droidspaces-OSS) | GPL-3.0 | 容器运行时本体（本发布是其机型适配） |
| [tiann/KernelSU](https://github.com/tiann/KernelSU) | GPL-3.0 | LKM 形态 root 方案 |
| [mesa3d/mesa](https://gitlab.freedesktop.org/mesa/mesa) / [Alhkxsj/mesa](https://github.com/Alhkxsj/mesa) | MIT | Mesa / 带 pan_kmod kbase 后端的 PanVK 分支 |
| [GNOME/mutter](https://gitlab.gnome.org/GNOME/mutter) | GPL-2.0-or-later | mutter 本体与补丁上游 |
| [SuperTurtleDev/anland](https://github.com/SuperTurtleDev/anland) | GPL-3.0 | Anland 协议（Wayland 直通 Android 显示） |
| [Smithay/Smithay](https://github.com/Smithay/Smithay) | MIT | anland 依赖的 Wayland 合成器框架 |
| [deepseek-ai/DeepSeek-Harness](https://github.com/deepseek-ai/DeepSeek-Harness) | MIT | DeepSeek Harness（`@deepseek-ai/dsh` 0.2.2-rc.5）本体，`LICENSE` 随包保留；其 npm 依赖（`libreoffice-kit-wasm` MPL-2.0、`@img/sharp-libvips` LGPL-3.0-or-later、`sherpa-onnx` Apache-2.0、其余以 MIT/Apache-2.0/BSD/ISC 为主）各自保留许可文本 |
| [collegeming/xring-o3-droidspaces-package](https://github.com/collegeming/xring-o3-droidspaces-package) | **未声明**（见下） | `/opt/mali-stack/2026.11.12-v1` 热备栈：Mesa 改版（`26.3.0-devel` + `dt-retire`/`kopper-retire` 补丁，Mesa 为 MIT）+ 连宿主 MaliBridge 的客户端 ICD `libvulkan_droidbridge.so` / `libgbm.so.1` 垫片；原样取自上游公开发布包 `xring-o3-mali-stack-2026.11.12-v1.tar.zst`，未修改代码 |
| Ubuntu / Debian 打包的各软件 | 见各自 `copyright` | 系统与桌面全部组件 |

> `/opt/mali-stack` 内的 `libvulkan_droidbridge.so`、`libdrmfake.so`、`libgbm.so.1`
> 垫片等二进制由第三方仓库 `collegeming/xring-o3-droidspaces-package` 以无许可证
> 文件的源码形式公开，本项目原样复用其发布包并仅做了 `manifest.env` 的设备标识
> 脱敏。**这些组件的许可状态为「未声明」**，使用与再分发请自行评估；宿主侧
> `u2604-mali-bridge` 不在本 rootfs 内。Mesa 部分沿用 MIT，其版权声明保留在
> 系统包 `/usr/share/doc/libglvnd0/copyright` 与各 Mesa 包的 `copyright` 内。

完整的许可对照表、致谢与「未声明许可」第三方仓库的处理方式，见上游仓库的
`LICENSES.md`、`ACKNOWLEDGEMENTS.md` 与 `DISCLAIMER.md`
（<https://github.com/PECABOO/Droidspaces-Xring-O1>）。
各软件包自身的许可文本保留在 rootfs 内的
`/usr/share/doc/<pkg>/copyright` 中。

**English** — This rootfs bundles a large amount of third-party open-source
software, each under its own upstream licence (GPL / LGPL / MIT / MPL / Apache /
BSD …). The project's own scripts and patches are released under **GPL-3.0**;
third-party patches keep their upstream licences (Mesa patches **MIT**, mutter
patches **GPL-2.0-or-later**). Core upstream projects (same table above):
Droidspaces-OSS (GPL-3.0), KernelSU (GPL-3.0), Mesa / PanVK (MIT), mutter
(GPL-2.0-or-later), anland (GPL-3.0), Smithay (MIT), DeepSeek Harness
(`@deepseek-ai/dsh`, MIT; its npm deps keep MPL-2.0 / LGPL-3.0-or-later /
Apache-2.0 / MIT / BSD / ISC as shipped) and the `collegeming/xring-o3-droidspaces-package`
hot-standby stack under `/opt/mali-stack` (**no declared licence** — see the note
above). The full per-path licence map, acknowledgements and the handling of
third-party repositories with no declared licence are documented in the
upstream repository's `LICENSES.md`, `ACKNOWLEDGEMENTS.md` and `DISCLAIMER.md`
(<https://github.com/PECABOO/Droidspaces-Xring-O1>). Each package's own licence
text is preserved inside the rootfs at `/usr/share/doc/<pkg>/copyright`.

---

*Revised 2026-12-06 (v3: added the App-importable `.tar.xz`, §2A one-click path and the `u2604-host-oneclick-1.1.0.zip` KernelSU module; v2: post-audit fixes — WPS orphans, dangling symlinks, log removal, `manifest.env` de-identification, `/opt/mali-stack` + DeepSeek Harness attribution) for the `ubuntu2604-xring-o1-20261206` public release.*
