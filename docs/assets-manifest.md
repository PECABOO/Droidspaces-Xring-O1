# 发布资产收集与校验清单（sanitized）

本文件记录 XRING O1 / Droidspaces 方案所依赖的**全部上游资产**：文件名、字节数、
SHA256、来源 URL，以及每个包的内部结构结论。所有校验均为本地重算 SHA256 与
上游 `release digest` / 官方 `SHA256SUMS` / 配套 `.sha256` 三方比对。

> 本仓库**不包含**任何这些二进制。需要时请按表中 URL 自行下载并核对 SHA256。
> 本地路径已全部移除，只保留可复现的上游信息。

## 1. 资产总表（13/13 全部 MATCH）

| # | 文件名 | 字节数 | SHA256 | 上游来源 | 校验 |
|---|--------|--------|--------|----------|------|
| 1 | `Droidspaces-universal-v7.2.0-cdadb9eb.apk` | 7,100,499 | `b1499be2448641ffd6fc7305fd2f60fb5266fef4845c39263714f6e74568d1d2` | [ravindu644/Droidspaces-OSS v7.2.0](https://github.com/ravindu644/Droidspaces-OSS/releases/tag/v7.2.0) | ✅ MATCH（命中官方 `SHA256SUMS`，`sha256sum -c` OK） |
| 2 | `SHA256SUMS.droidspaces-v7.2.0` | 690 | `6636a6db93f57f95f622eec7e3eb0270d8a2fe483d2d6320bd1da60b94c71f84` | 同上 | ✅ MATCH（= release asset digest） |
| 3 | `Anland-v5.24.apk` | 761,345 | `b28078d39d93e7a24104c7cba2e97b2bfc0936ace622f44bb782f7b1eb525720` | [SuperTurtleDev/anland 5.24](https://github.com/SuperTurtleDev/anland/releases/tag/5.24) | ✅ MATCH（= release asset digest） |
| 4 | `anland-consumer-compat-5.19.apk` | 655,037 | `e8568254ee8fee84ec0e8b50d4b8aa809bb08d46dcae8fcb46bdc8f6b93cce35` | [collegeming/xring-o3-droidspaces-package](https://github.com/collegeming/xring-o3-droidspaces-package/releases/tag/anland-consumer-compat-5.19) | ✅ MATCH（命中配套 `.sha256`） |
| 5 | `anland-consumer-compat-5.19.apk.sha256` | 98 | `a84befcb7d388980ea7e96dbb6ce4d5c9d1bea644dfa4fd3982491eff5cbe300` | 同上 | ✅ MATCH |
| 6 | `xring-o3-mali-host-2026.11.08-2.tar.zst` | 3,675,133 | `ce6b5b816d12f10f06aa50d76cfc4c6d96fd62d1482f1a89533a68d769ad91ec` | [xring-o3-mali-host-2026.11.08-2](https://github.com/collegeming/xring-o3-droidspaces-package/releases/tag/xring-o3-mali-host-2026.11.08-2) | ✅ MATCH（命中 `.sha256`） |
| 7 | `xring-o3-mali-host-2026.11.08-2.tar.zst.sha256` | 106 | `9e2111aa1092097ef5555a5e7fb355c2db3e286450d393442bf0ebf82b88b75d` | 同上 | ✅ MATCH |
| 8 | `xring-o3-mali-host-ksu-2026.11.08-2.zip` | 5,235,446 | `ae82f7019976634050d58fa8eff039c8a2a6c8b3e9352c3b0e676cc06fe72055` | 同上 | ✅ MATCH（命中 `.sha256`） |
| 9 | `xring-o3-mali-host-ksu-2026.11.08-2.zip.sha256` | 106 | `137b598cfa87dcd0903522f33cc5862177b24a7175814b0fc2cade11d8c38083` | 同上 | ✅ MATCH |
| 10 | `xring-o3-mali-stack-2026.11.12-v1.tar.zst` | 11,801,790 | `b628b688ccd287a4d7c953c4ae93743b9a79d4e0e6f1cdaac15a2f7e047d3e06` | [xring-o3-mali-stack-2026.11.12](https://github.com/collegeming/xring-o3-droidspaces-package/releases/tag/xring-o3-mali-stack-2026.11.12) | ✅ MATCH（命中 `.sha256`） |
| 11 | `xring-o3-mali-stack-2026.11.12-v1.tar.zst.sha256` | 108 | `1a7d1c2c25c87de297dd98847016db2c31558431a8bcf26e3e443411f77489f9` | 同上 | ✅ MATCH |
| 12 | `ubuntu-26.04-resolute-arm64-rootfs.tar.xz` | 125,556,236 | `7cdff6416ea6f11da781ce6a27e12be158b9473ecf197b1bd0bf21e2ec08e17b` | [images.linuxcontainers.org `ubuntu/resolute/arm64/default/20261202_07:42`](https://images.linuxcontainers.org/images/ubuntu/resolute/arm64/default/) | ✅ MATCH（= `rootfs.json` 期望值，字节数也一致） |
| 13 | `hangover_11.16_ubuntu2604_resolute_arm64.tar` | 305,653,760 | `bdf7d91d67367a3dc6e856be3c6ab16e8d3b9049e7cd197844df20a7e4b45c52` | [AndreRH/hangover hangover-11.16](https://github.com/AndreRH/hangover/releases/tag/hangover-11.16) | ✅ MATCH（= release asset digest，字节数一致） |

> 附带复用：`droidspaces-v7.2.0-cdadb9eb.tar.gz`（1,163,715 B）SHA256 =
> `522228a09a8feee515b87fc628072c7af19b47c9b21f73dcca0a9cd835179773`，与
> `SHA256SUMS` 一致（用于交叉验证 APK 内嵌二进制）。

## 2. 格式与压缩包完整性

| 文件 | `file` 判定 | 完整性测试 |
|------|-------------|-----------|
| `Droidspaces-universal-v7.2.0-cdadb9eb.apk` | Android package (APK), with APK Signing Block | ✅ `unzip -t` 无错误 |
| `Anland-v5.24.apk` | Android package (APK), with APK Signing Block | ✅ `unzip -t` 无错误 |
| `anland-consumer-compat-5.19.apk` | Android package (APK), with APK Signing Block | ✅ `unzip -t` 无错误 |
| `xring-o3-mali-host-2026.11.08-2.tar.zst` | Zstandard compressed data (v0.8+) | ✅ `zstd -t` → 解压 13,568,000 B；包内 `SHA256SUMS` 9/9 项 OK |
| `xring-o3-mali-host-ksu-2026.11.08-2.zip` | Zip archive (v2.0 UNIX) | ✅ `unzip -t` 无错误，15 个条目 |
| `xring-o3-mali-stack-2026.11.12-v1.tar.zst` | Zstandard compressed data (v0.8+) | ✅ `zstd -t` → 解压 50,749,440 B；包内 `SHA256SUMS` 全部 OK |
| `ubuntu-26.04-resolute-arm64-rootfs.tar.xz` | XZ compressed data, checksum CRC64 | ✅ `tar -tJf` 完整遍历 26,019 条目无截断/无 CRC 错 |
| `hangover_11.16_ubuntu2604_resolute_arm64.tar` | POSIX tar archive (GNU) | ✅ `tar -tf` 5 个条目，长度 305,653,760 B 与上游一致 |

## 3. Droidspaces APK 内嵌资产与模块安装结构（关键结论）

### 3.1 APK 内 `assets/` / `lib/` 清单

| 路径 | 字节 | 说明 |
|------|------|------|
| `assets/binaries/droidspaces-aarch64` | 476,744 | 主二进制（静态链接 ELF aarch64，stripped，`--version` = 7.2.0） |
| `assets/binaries/droidspaces-armhf` / `-x86` / `-x86_64` | 439,416 / 521,340 / 456,264 | 其余架构主二进制 |
| `assets/binaries/busybox-aarch64` | 525,816 | 静态 busybox（tar/xzcat/stat/df/sync 等） |
| `assets/binaries/busybox-armhf` / `-x86` / `-x86_64` | 476,300 / 431,212 / 444,048 | 其余架构 busybox |
| `assets/boot-module/module.prop` | 248 | `id=droidspaces`，`version=v7.2.0`，`versionCode=72001606`，author=ravindu644 |
| `assets/boot-module/service.sh` | 4,161 | late_start 服务：启动 daemon、执行 run-at-boot |
| `assets/boot-module/post-fs-data.sh` | 2,753 | 最早拉起 daemon + dmesg 记录 |
| `assets/boot-module/droidspaces_autoboot.sh` | 3,967 | 容器自启逻辑（init 与模块两条路径共用） |
| `assets/boot-module/sepolicy.rule` | 3,414 | **有**。声明 `droidspacesd` 域并 `permissive droidspacesd`，含 init/kernel/ksu/magisk/su 规则 |
| `assets/post_extract_fixes.sh` | 24,742 | rootfs 解包后修补 |
| `assets/sparsemgr.sh` | 19,068 | 稀疏镜像管理 |
| `assets/validate_rootfs.sh` / `export_container.sh` | 2,457 / 7,894 | 校验 / 导出 |
| `assets/chk{systemd,openrc,procd,runit}.sh` | 1,023 ~ 3,138 | init 系统探测 |
| `assets/bugreport.sh`、`assets/contributors.json` | 6,249 / 225,959 | 诊断与署名 |
| `lib/arm64-v8a/libtermux.so`、`libandroidx.graphics.path.so` | 9,928 / 10,096 | JNI 辅助（终端 / 图形） |

**内嵌 module zip：没有。** APK 内不存在任何 `.zip` 形式的模块包；模块是**散文件目录**
`assets/boot-module/`（5 个文件），也没有 `assets/boot-module/system/bin/`。

### 3.2 App 如何在设备上安装后端与 KSU 模块

从 `classes.dex`（`com.droidspaces.app`）提取到的实际执行逻辑：

1. **后端二进制落地**：把 `assets/binaries/{busybox,droidspaces}-<abi>` 解到
   `/data/local/Droidspaces/bin/`，随后所有操作都用
   `/data/local/Droidspaces/bin/droidspaces ...`、`/data/local/Droidspaces/bin/busybox ...`
   绝对路径调用（含 `--json show`、`--json check`、`version`、`tar -xzpf`、`xzcat`）。
2. **模块安装 = 直接写目录，不调 `ksud`**。dex 中的模板串为：
   ``
   { rm -rf '/data/adb/modules/droidspaces' && mkdir -p '/data/adb/modules/droidspaces' && cp -arf <boot-module 临时目录>/* '/data/adb/modules/droidspaces/' \
     && chmod 755 '/data/adb/modules/droidspaces/'*.sh && chmod 644 '/data/adb/modules/droidspaces/'*.prop '/data/adb/modules/droidspaces/sepolicy.rule' \
     && test -f '/data/adb/modules/droidspaces/module.prop' -a -f '/data/adb/modules/droidspaces/sepolicy.rule'; }
   ``
   即：先把 `assets/boot-module/` 解到 App 私有 `boot-module-temp/`，再 `cp -arf` 到
   `/data/adb/modules/droidspaces/`，用 `module.prop` + `sepolicy.rule` 的存在性作为成功判据。
   代码里**没有** `ksud`、`magisk --install-module`、`apd` 调用，也**没有** `modules_update/`
   两阶段安装；写的就是 `modules/`（对 Magisk 而言这是"手工放置"，需重启后由 root 管理器加载）。
3. **`/vendor/bin/droidspaces` 软链**：
   `ln -sf '/data/local/Droidspaces/bin/droidspaces' '/data/adb/modules/droidspaces/system/bin/droidspaces'`，
   配合 `service.sh` 里的"native init 检测"分支（若 `/vendor/bin/droidspaces` 存在则模块让位给 init）。
4. **提权方式**：`su -c '...'`（字符串证据 `su -c 'droidspaces -n "`），root 管理器在 UI 层做检测
   （资源里出现 `KernelSU`/`Magisk`/`APatch` 字样），模块安装路径与 root 管理器无关，
   统一走 `/data/adb/modules/`。
5. **sepolicy**：`sepolicy.rule` 由 root 管理器在开机时加载（Magisk/KSU/APatch 通用格式）；
   `permissive droidspacesd` 是必须项，缺它 daemon 起不来。

### 3.3 安装路径选择

| 方案 | 可行性 | 说明 |
|------|--------|------|
| **A. App 内点"安装模块"** | ✅ 推荐（官方路径） | App 自动完成 解包二进制 → 写 `/data/adb/modules/droidspaces/` → 建 `/vendor/bin` 软链；随后需重启让 root 管理器加载模块与 `sepolicy.rule`。 |
| **B. 直接 `ksud module install`** | ⚠️ 不能直接用 APK | APK 内没有 module zip，`ksud module install <apk>` 不成立。若要脚本化，需自行把 `assets/boot-module/` 5 个文件打成 zip（含 `module.prop`、`sepolicy.rule`、3 个 `.sh`），并额外补 `system/bin/droidspaces` 软链步骤 —— 这一步 App 是单独做的，zip 里没有。 |
| **C. 手工铺目录** | ✅ 可行（本仓库采用） | `mkdir -p /data/adb/modules/droidspaces` + 拷 5 个文件 + 建软链，等价于 App 行为；仍需重启。见 `host/install-droidspaces.sh`。 |

> 结论：**优先走 A（App 点安装）**；若要无人值守，走 C（等价手工铺目录），
> 不要指望 `ksud module install` 直接吃 APK。

## 4. Anland 两个 consumer APK

| 项 | 官方 `Anland-v5.24.apk` | 备选 `anland-consumer-compat-5.19.apk` |
|----|------------------------|----------------------------------------|
| 来源 | `SuperTurtleDev/anland` release `5.24` | `collegeming/xring-o3-droidspaces-package` release `anland-consumer-compat-5.19` |
| 包名 | `com.anland.consumer` | `com.anland.consumer`（同包名，二者互斥安装） |
| versionName | `5.24` | `5.19` |
| 字节 / SHA256 | 761,345 / `b28078d3…525720` | 655,037 / `e8568254…3cce35` |
| `lib/arm64-v8a/` | `libanland_consumer.so` 71,216；`libinputgrab.so` 37,160；`libsettopapp.so` 15,816；`libfdhelper.so` 6,952 | `libanland_consumer.so` 67,648；`libinputgrab.so` 34,464；`libsettopapp.so` 15,816；`libfdhelper.so` 6,952 |
| 特征串 | — | 内嵌 `5.19-gold-identity-15d9` 标记（为 XRING-O3 定制分支） |
| 校验 | ✅ `unzip -t` OK | ✅ `unzip -t` OK，`.sha256` 命中 |

> 两者同包名，切换需先卸载。compat 5.19 体积更小、带 gold-identity 定制标记，
> 是 O3 定向版本。

## 5. O3 Mali 宿主包与 KSU 模块（release `xring-o3-mali-host-2026.11.08-2`）

### 5.1 `xring-o3-mali-host-2026.11.08-2.tar.zst` 顶层结构（13 条目）

``
mali-host/
├── SHA256SUMS                 (790 B，包内 9 项全部校验 OK)
├── manifest.env               (381 B)
├── host.env.example           (1,257 B)
├── bin/vkbridge-server        (13,512,792 B, ELF bionic-aarch64, 0755)
└── scripts/                   (6 个, 0755)
    ├── install-host.sh        (14,920)
    ├── verify-host.sh         (8,426)
    ├── anland-link.sh         (5,552)
    ├── start-bridge.sh        (5,536)
    ├── stop-bridge.sh         (3,438)
    └── bridge-supervisor.sh   (3,393)
``

`manifest.env` 要点：`MALI_HOST_BUNDLE_VERSION=2026.11.08-2`、
`MALI_HOST_SOURCE_MODE=server`、`MALI_HOST_SERVER_ELF=bionic-aarch64`、
`MALI_HOST_SERVER_SIZE_BYTES=13512792`（与包内文件一致）。

### 5.2 `xring-o3-mali-host-ksu-2026.11.08-2.zip` 顶层结构（15 条目，5,235,446 B）

``
module.prop                 (373)   id=xring_o3_mali_host, version=2026.11.08-2, versionCode=2026110802
customize.sh                (3,765) 安装钩子：仅拷贝 payload → /data/local/tmp/xring-o3-host，不启动、不联网、不动 boot/init
service.sh                  (2,335) late_start 启动 MaliBridge host server；AUTOSTART=1 默认开
uninstall.sh                (873)
README.md                   (6,591)
payload/
├── mbsrv/vkbridge-server   (13,512,792)
├── install-host.sh (14,920) / verify-host.sh (8,426) / anland-link.sh (5,552)
├── start-bridge.sh (5,536) / stop-bridge.sh (3,438) / bridge-supervisor.sh (3,393)
└── host.env.example (1,257)
``

要点：`module.prop` 明确写 **"Userspace KernelSU module; no kernel or SELinux changes."**，
并会禁用旧的 `malibridge` 模块；`customize.sh` 不覆盖已有 `host.env`。此 zip
**可直接 `ksud module install`**（标准模块布局：`module.prop` + `customize.sh` +
`service.sh` + `payload/`）。

> 本仓库的 `host/ksu-module/u2604_mali_host/` 是这一思路的**精简重写**：只保留
> `vkbridge-server` + 一个永退不出的 `supervisor.sh`，并把持久化目录改到
> `/data/adb/u2604-mali-host/`（`/data/local/tmp` 会被某些 HyperOS 清理路径回收）。

## 6. O3 Mali 容器栈 bundle（release `xring-o3-mali-stack-2026.11.12`）

`xring-o3-mali-stack-2026.11.12-v1.tar.zst`，11,801,790 B，50 条目，包根即 `.`
（解到目标根目录）。顶层结构：

``
./
├── SHA256SUMS (2,198 B, 全部 OK)   manifest.env (1,863 B)
├── bin/        mbctl(71,840) mb-tray(68,616) zc-run(12,382) zc-sync(12,355)
├── etc/        budget.conf(245)
├── lib/        libdrmfake.so(71,040) libgbm.so.1(72,472) zc-run/zc-classify(7,729)
├── mesa/
│   ├── candidate/usr/lib/  libgallium-26.3.0-devel.so(23,470,328) libEGL_mesa.so.0(541,112) dri/zink_dri.so(144,488)
│   └── kopper/usr/lib/     libgallium-26.3.0-devel.so(23,470,128) libEGL_mesa.so.0(541,112) dri/zink_dri.so(144,488)
├── share/
│   ├── applications/mb-tray.desktop      icons/hicolor/scalable/apps/mb-budget.svg
│   ├── vulkan/icd.d/droidbridge_icd.json + droidbridge-format.json
│   └── xring-o3/noctalia-dt
└── vkbridge/   libvulkan_droidbridge.so(1,002,552)  format/libvulkan_droidbridge.so(1,001,992)  shim/libvkb_wl_gone.so(72,200)
``

`manifest.env` 要点：`MALI_STACK_VERSION=2026.11.12-v1`、`PROFILE=xring-o3`、
`SOC=XRING-O3`、`GPU=Mali-G2-Ultra-NX`、`LAYOUT=v2`、`MESA_VERSION=26.3.0-devel`
（patch `dt-retire`）、`MESA_KOPPER_PATCH=kopper-retire`、
`VKBRIDGE_PATCHES=format-capacity,wsi-lifecycle,wl-surface-gone,hook2-no-detach`、
`ZC_VERSION=0.1.0`。

**已知缺陷（本仓库修正）**：`lib/libgbm.so.1` 是 Arch 上编的，运行时 `dlopen()`
硬编码路径 `/opt/mesa-kopper-retire-42194036783/candidate/usr/lib/libgbm.so.1.0.0`。
Ubuntu 26.04 上该路径不存在，`gbm_create_device()` 直接返回 NULL。
`container/libgbm-shim/shim.c` 是等价的 38 符号转发垫片，编译期绑定
`/usr/lib/aarch64-linux-gnu/libgbm.so.1`。

## 7. Ubuntu 26.04 (resolute) arm64 rootfs

- 索引：`https://raw.githubusercontent.com/Droidspaces/linuxcontainers-mirror/refs/heads/main/rootfs.json`
- 选中条目：`distro=Ubuntu`，`name=Ubuntu resolute`，`architecture=aarch64`，`build_date=20261202`
- URL：`https://images.linuxcontainers.org/images/ubuntu/resolute/arm64/default/20261202_07%3A42/rootfs.tar.xz`
- 期望 sha256：`7cdff6416ea6f11da781ce6a27e12be158b9473ecf197b1bd0bf21e2ec08e17b` / 期望 125,556,236 B
- 实测：sha256 一致，字节数一致，`file` = XZ CRC64，`tar -tJf` 全量 26,019 条目无错
- 内容佐证：`./etc/lsb-release` → `DISTRIB_RELEASE=26.04`、`DISTRIB_CODENAME=resolute`、
  `DISTRIB_DESCRIPTION="Ubuntu 26.04.1 LTS"`；`./usr/bin/bash` = ELF 64-bit ARM aarch64

## 8. Hangover 11.16 Ubuntu 26.04 arm64

`hangover_11.16_ubuntu2604_resolute_arm64.tar`，305,653,760 B，SHA256
`bdf7d91d…4b45c52`（与 release digest 一致）。`tar -tf` 顶层 5 个文件（全部平铺在根，无子目录）：

| 条目 | 字节 |
|------|------|
| `hangover-wine_11.16~resolute_arm64.deb` | 286,860,482 |
| `dxvk-v2.7.1.tar.gz` | 16,475,867 |
| `hangover-wowbox64_11.16_arm64.deb` | 909,264 |
| `hangover-libarm64ecfex_11.16_arm64.deb` | 742,800 |
| `hangover-libwow64fex_11.16_arm64.deb` | 659,824 |

> DXVK 2.7.1 的三个架构目录：`arm64ec/`（ARM64 原生）、`x32/`（32-bit x86 WoW64）、
> `x64/`（64-bit x86_64 via Box64）。三者在本仓库都有实测结论，见根 `README.md` 状态矩阵。

## 9. 备注

- 全程未运行 `adb` / `fastboot` / `sudo` 于资产收集阶段；所有校验均为只读
  （`file` / `unzip -t` / `zstd -t` / `tar -t`）。
- 未使用任何旧的本地缓存副本：上游 digest 已可直接核对，故全部重新下载以保证来源可追溯。
- 本文件**不含**任何 token、设备序列号、本地路径或用户名。
