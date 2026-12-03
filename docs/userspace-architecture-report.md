# Droidspaces + Ubuntu 26.04 + niri-anland + Mali 用户态调研报告

> 设备：小米平板 7 Ultra `jinghu` / XRING O1 / Mali-G925-Immortalis MC16 / Android 17 / kernel 6.18.21（4K 页，VA_BITS=39）
> 调研方式：本地文件 + GitHub API / 浅克隆（`<research-cache>/`）+ Launchpad/packages.ubuntu.com。**只读，未修改任何项目文件。**

---

## 1. Droidspaces-OSS：release、安装方式、rootfs、配置键、Anland 集成

### 1.1 最新 release 与安装方式

【事实】最新正式 release 是 **v7.2.0**（2026-11-07），资产：`Droidspaces-universal-v7.2.0-cdadb9eb.apk`(7,100,499 B)、`droidspaces-v7.2.0-cdadb9eb.tar.gz`、`droidspaces_7.2.0-1_{amd64,arm64,armhf,i386,riscv64}.deb`、`SHA256SUMS`。v7.1.0（2026-10-27，APK 13,356,637 B）是 O3 同族包用的版本。仓库 `main`/`dev` 同 commit `77e6332`（2026-11-24），`DS_VERSION "7.2.0"` 未变 —— 即 v7.2.0 之后只有文档/CI 提交。
出处：`https://api.github.com/repos/ravindu644/Droidspaces-OSS/releases`；本地克隆 `src/include/droidspaces.h:76`；`git log --oneline -1` = `77e6332`。

【事实】Android 侧安装＝装 APK，App 自己把 `droidspaces` 二进制 + 静态 BusyBox 装到 `/data/local/Droidspaces/bin`，并往 root 管理器装一个开机模块；**该目录不在 PATH**。后端（`check`）会探测内核能力，失败即报"kernel has no Droidspaces support"。
出处：`Documentation/Installation-Android.md:35`；O3 包 `docs/00-architecture.md:53`（`/data/local/Droidspaces/bin/droidspaces`，v7.1.0，APK 安装，不在 PATH）。

### 1.2 官方是否提供 Ubuntu 26.04 arm64 rootfs

【事实】**官方仓库没有 Ubuntu 26.04**。官方 `rootfs.json` 共 19 条，Ubuntu 只有 `22.04.5 LTS`（Base/Minimal）与 `24.04.04 LTS`（Base/Minimal/XFCE/bspwm），其余为 Alpine 3.23 / Arch / Azure Linux 3.0 / Debian 13 / Kali / OpenWrt 24.10。
出处：`https://raw.githubusercontent.com/Droidspaces/Droidspaces-rootfs-builder/refs/heads/main/rootfs.json`（App 内 `Android/app/src/main/java/com/droidspaces/app/util/RootfsRepository.kt:51-52` 指向它）。

【事实】App 可订阅的 Linux Containers 镜像源里**有 Ubuntu 26.04（resolute）aarch64**：`ubuntu/resolute/arm64/default/20261202_07:42/rootfs.tar.xz`，125,556,236 B，sha256 `7cdff6416ea6f11da781ce6a27e12be158b9473ecf197b1bd0bf21e2ec08e17b`。但这是上游 stock 构建，只套用通用 Android 修复，**不含 Mali/Anland/桌面**。
出处：`https://raw.githubusercontent.com/Droidspaces/linuxcontainers-mirror/refs/heads/main/rootfs.json`；`Documentation/Installation-Android.md:47-53`。

【事实】自建 sparse ext4 image 的官方口径：`truncate -s 16G x.img && mkfs.ext4 -L x x.img`（文件稀疏，16 GB 只占实际用量），App 内默认 `sparse_image_size_gb=8`；`--rootfs-img` 也接受块设备，启动时 loop 挂载，superblock 要求时跑 `e2fsck`。
出处：`Documentation/Installation-Linux.md:55-61`；`Android/.../util/RootfsConfig.kt:55`、`ContainerInstaller.kt:128`；`Documentation/Features.md:168`。

【事实】O3 实际使用的容器配置（可直接抄）：
```ini
enable_anland=1
enable_gpu_mode=1
bind_mounts=/data/local/tmp/vtest:/run/ds-gpu,/dev/dma_heap:/dev/dma_heap
```
出处：`o3pkg/docs/01-reproduce.md:110-114`。

### 1.3 配置键的确切名字与含义

【事实】CLI flag ↔ config key 对照（`Documentation/Linux-CLI.md:60-64,68`）：
| flag | config key | 含义 |
|---|---|---|
| `--gpu` | `enable_gpu_mode` | 私有 tmpfs `/dev` 里**只镜像 GPU 节点** |
| `-H/--hw-access` | `enable_hw_access` | 整份 devtmpfs 直通（含 card 节点）；会顺带开启 GPU 组 |
| `--anland` | `enable_anland` | 内嵌 Anland broker daemon（仅 Android） |
| `-B/--bind` | `bind_mounts` | `SRC:DEST[:ro]`，逗号分隔 |
| `-P/--selinux-permissive` | `selinux_permissive` | 目标域 permissive |
| `--allow-sandboxing` | `sandboxing_allowed` | 放开 USER_NS（容器内 Docker/Chromium 沙箱） |
| `--privileged` | `privileged` | `nomask,nocaps,noseccomp,shared,full` |

【事实】`--gpu` 的镜像表是 `{"/dev/dri","renderD"}, {"/dev","nvidia"}, {"/dev","video"}, {"/dev/nvidia-caps"}, {"/dev","mali"}, {"/dev","kgsl"}, {"/dev/dma_heap"}` + 静态表（`/dev/mali`、`/dev/ion`、`/dev/ashmem`、`/dev/binder*`…）。**注意 `/dev/dri` 只按前缀 `renderD` 扫，`card0` 不会被镜像** —— 本机没有 `renderD*`，所以 `--gpu` 只带来 `/dev/mali0` 与 `/dev/dma_heap/*`，`card0` 必须靠 `--hw-access` 或容器内 `mknod c 226 0` 自建。
出处：`src/hw/gpu.c:34-41`（扫描表）、`:100-190`（`mirror_gpu_node`）、`:7-8`（注释：只带 render 节点）；O3 的解法 `o3pkg/rootfs/device/xring-o3/card0.sh:63`（`mknod -- "$DEVICE" c 226 0`）。

【事实】镜像进来的节点 `chown 0:786`、`chmod 0660`，统一组名 `droidspaces-gpu` / GID **786**；`--hw-access` 会保留大部分 capability 边界，标准模式则丢 `CAP_SYS_RAWIO/PTRACE/...`（`CAP_SYS_MODULE` 永远丢）。
出处：`src/hw/internal.h:22-23`；`src/hw/gpu.c:186-188`；`src/hw/hardware.c:100-112`；`src/security/caps.c:29-72`。

### 1.4 Anland 集成的官方文档

【事实】Droidspaces 官方 Anland 指南要求：① 打开 **GPU Access**（Hardware Access 也满足）；② 打开 **Anland Display**；③ 关闭 **Configure Termux:X11**；CLI 用 `--anland` / `enable_anland`。推荐关掉 PulseAudio（Anland 自带音频），SELinux 先保持 enforcing，KDE 类桌面才开 Allow Sandboxing。
出处：`Documentation/Anland.md:112-126`（`:112` GPU Access、`:117` CLI key、`:124-126` 推荐项）。

【事实】容器侧 broker socket 固定为 **`/run/display.sock`**：Droidspaces 每个容器起一个 daemon，socket 实际落在 `<workspace>/Net/anland-<uuid>.sock`（chmod 0666），post-pivot 后 bind-mount 到 `/run/display.sock`；pid/sock 记录为 `Pids/<name>.apid` / `.asock`。
出处：`src/android/anland/anland.c:125-126`（路径）、`:147`（chmod）、`:196`（bind mount）、`:34-35`（记录后缀）、`:115-119`（为何不放 `/data/local/tmp`）。

【事实】broker 是**裁剪过的 Anland 5.x 控制面**：vendored `protocol.h` 只保留 `CONSUMER_HELLO/PRODUCER_HELLO/SCREEN_INFO/PICKUP_FDS/FDS_READY`，删掉了 `REJECT`、全部 `DATA_MSG_*`、`buf_info`、`InputEvent`、`OutputEvent`、audio 结构；角色鉴权（consumer 必须 root、producer 必须来自容器）+ 每客户端 2 s 读写超时是 Droidspaces 自己加的。
出处：`src/android/anland/protocol.h`（与 `anland/common/protocol.h` diff：缺 12-160 行）；`src/android/anland/display_daemon.c:1-40`。

【事实】Android consumer APK 版本要求：官方文档写"只支持 Anland **5.x**，6.x 是另一个 App 且不兼容"，下载 `anland-v5.apk`（最新 5.x）。
出处：`Documentation/Anland.md:100`。

【事实】Droidspaces App 的"启动 Anland"按钮硬编码调 `com.anland.consumer.SecondaryActivity`，extras 是 `socket_path` / `window_name`，flag `NEW_TASK|MULTIPLE_TASK`。
出处：`Android/app/src/main/java/com/droidspaces/app/util/AnlandUtils.kt:11-15,24-29`。

---

## 2. SuperTurtleDev/anland：分支、niri producer、打包、Rust 要求、APK 契约

### 2.1 分支定位

【事实】默认分支是 **`legacy`**（5.x，378 stars，2026-12-01 推送，HEAD `3e7eb52`）；`main` 是 6.x 重写（HEAD `06403c2`），README 明说"6.x 尚未达到 5.x 的功能完整度，要稳定和完整桌面请用 legacy；5.x 只做 bug fix 维护"。
出处：`https://api.github.com/repos/SuperTurtleDev/anland`；`README.md:10-16`（`main` 分支）。

【事实】6.x 的架构变化：不再有"每合成器一套私有 display protocol 适配"，改成让 Wayland 本身做帧交换（每个 `xdg_toplevel` = 一个真 Android 窗口，fd 走 binder，无 socket 文件）。**这意味着 6.x 与 Droidspaces 的 `/run/display.sock` broker 模型不兼容。**
出处：`README.md:17-27`、`:30-46`（`main` 分支对比表）。

### 2.2 niri producer 的源码位置与构建方式

【事实】niri producer 在 `producers/niri/anland_backend/`：C 桥 `anland_niri_bridge.c`（270 行）+ Rust overlay `mod.rs`(1255) / `input.rs`(1213) / `client.rs`(272) / `ffi.rs`(182) / `frame_state.rs` / `clipboard.rs` / `text_keyboard.rs`。构建是"官方 niri 源码 + `niri.patch` + `smithay.patch` + 把这批 `.rs` 拷进 `niri/src/backend/anland/`"，并用 CMake 单独编 `libanland_niri_bridge.so`（链接仓库根的 `libdisplay_producer`）。
出处：`anland/producers/niri/anland_backend/`（文件清单）；`producers/niri/Arch_v5/PKGBUILD:57-63`（`patch` + `install -m644 overlay/*.rs`）；`producers/niri/anland_backend/CMakeLists.txt:4-7`。

【事实】Ubuntu 26.04 专用配方已存在：`producers/niri/Ubuntu2604_v5/build.sh`，开头硬性 `ubuntu_preflight()` 要求 `ID=ubuntu && VERSION_ID=26.04 && dpkg --print-architecture=arm64`，且**必须以普通用户编译**（`id -u != 0`）。
出处：`producers/niri/Ubuntu2604_v5/build.sh:21-30`。

【事实】固定源码版本：niri `8ed0da44d974c32c6877d2f4630c314da0717ecb`（v26.4.0）、Smithay `ff5fa7df392cecfba049ffed55cdaa4e98a8e7ef`（0.7.0）、xwayland-satellite 走最新 git；patch 校验和 `niri.patch 18b8a8de…`、`smithay.patch 6e6c22b4…`、`xwayland.patch a71a000d…`。
出处：`producers/niri/Ubuntu2604_v5/sources.json:1-20`。

【事实】构建依赖清单（`build_deps`）已包含 `cargo rustc clang libclang-dev libpipewire-0.3-dev libinput-dev libudev-dev libseat-dev libdisplay-info-dev libgbm-dev libegl-dev libgles-dev libxkbcommon-dev libwayland-dev libpango1.0-dev libcairo2-dev libpixman-1-dev libfontconfig-dev libxcb*-dev libdrm-dev wayland-protocols xkb-data`，外加 `dpkg-dev debhelper fakeroot quilt` 以出 deb。
出处：`producers/niri/Ubuntu2604_v5/build.sh:215`。

【事实】构建流程：`cargo fetch --locked --target aarch64-unknown-linux-gnu` → CMake 编 bridge（`-DCMAKE_INSTALL_RPATH=$ORIGIN`）→ `cargo build --release --locked --offline`（带 `-C link-arg=-Wl,-rpath,$ORIGIN/../lib/niri-anland`）→ `dpkg-shlibdeps` 推依赖 → `dpkg-deb -Zxz` 出 `niri-anland_<ver>+anland5-1_arm64.deb`、`xwayland-satellite_*.deb`、再自编 `xwayland` deb。
出处：`producers/niri/Ubuntu2604_v5/build.sh:180-200`（编）、`:151`（shlibdeps）、`:193-194`（版本号后缀 `+anland5-1`）、`:44-58`（xwayland）。

### 2.3 是否有 deb / 只有 Arch？

【事实】**两种都有，且 deb 已有现成产物**。
- anland 官方 `Ubuntu2604_v5/build.sh` 自己就产 `.deb`（上面 §2.2）。
- 第三方已发布 Ubuntu 26.04 预编译包：`Goldzxcbug/droidspaces-package` release `anland-niri-packages` 里 `anland-niri-ubuntu2604-26.4.0+anland5-arm64.tar.gz`（25,382,588 B，sha256 `d5bbce64…`），内含 `niri-anland_26.4.0+anland5-1_arm64.deb`、`xwayland-satellite_0.8.3+anland5-1_arm64.deb`、`xwayland_24.1.10-1_arm64.deb`。manifest 记录 `source_ref=legacy`、`source_commit=3e7eb528…`（= 当前 legacy HEAD）。
- O3 包自己只发 Arch 包：`niri-anland-26.4.0-1-aarch64.pkg.tar.xz` + `xorg-xwayland-*.pkg.tar.xz`。
出处：`https://api.github.com/repos/Goldzxcbug/droidspaces-package/releases/tags/anland-niri-packages`；`anland-niri-manifest`（`ubuntu2604_sha256`、`ubuntu2604_source_commit`）；`o3pkg/README.md:220-224`。

【事实】该预编译 deb 的 `Depends` 里明确写 `libc6 (>= 2.43)`，与我们 Ubuntu 26.04 的 glibc 2.43 精确对应；`xwayland-satellite` deb 同样 `libc6 (>= 2.43)`。**但**它**不含** O3 的 touch-seat / AFBC 两个补丁 —— 我在二进制里找不到 `queue_consumer_device_added`/`has_linear_layout` 相关符号，`smithay.patch` 的 sha 也与 O3 修改后的 `98f5f457…` 不同。
出处：`dpkg-deb -f niri-anland_26.4.0+anland5-1_arm64.deb`（实测）；`anland/producers/niri/Ubuntu2604_v5/sources.json:18`（`smithay.patch` = `6e6c22b4…`，未打 AFBC 补丁）；`o3pkg/patches/smithay/0001-afbc-linear-size-check.patch`（把 sha 改为 `98f5f457…`）。

### 2.4 Ubuntu 26.04 arm64 自编 niri-anland 的依赖与 Rust 版本

【事实】niri v26.4.0 与 Smithay 0.7.0 都声明 `rust-version = "1.85"`；Debian13 配方额外 pin 了 `rust_toolchain = 1.98.0`（只为可复现，不是 MSRV），**Ubuntu2604 配方没有 pin，用系统 rustc**。
出处：`https://raw.githubusercontent.com/niri-wm/niri/8ed0da44…/Cargo.toml`（`rust-version = "1.85"`）；`Smithay ff5fa7df…/Cargo.toml:13`；`anland/producers/niri/Debian13_v5/sources.json:21`；`Ubuntu2604_v5/sources.json`（无 `rust_toolchain` 键，实测 keys = `niri/smithay/satellite/patches`）。

【事实】Ubuntu 26.04 (resolute) 官方仓库 `rustc 1.93.1ubuntu1`、`cargo 1.93.1ubuntu1`（另有 `rustc-1.76/1.85/1.89` 并行包可 pin）→ **满足 1.85 MSRV**。
出处：`https://packages.ubuntu.com/resolute/rustc`、`/resolute/cargo`；Launchpad resolute 源（`rustc`/`cargo` source 名未单列，由 `rust-defaults` 提供）。

【事实】系统库版本（resolute release pocket）：`mesa 26.0.3-1ubuntu1`（updates 26.0.8）、`libgbm1 26.0.3-1ubuntu1`、`wayland-protocols 1.47-1`、`glibc 2.43`、`libinput`/`libdisplay-info3 (>=0.3.0)`/`libseat1`/`libpipewire-0.3-0t64` 均在 deb 依赖里被 `dpkg-shlibdeps` 推导。
出处：Launchpad `getPublishedSources?distro_series=…/resolute`；`dpkg-deb -f niri-anland…deb` 的 `Depends` 行。

### 2.5 Anland consumer APK 的版本契约（重要更正）

【事实】**实测三个 APK 的 `AndroidManifest.xml` 都声明了 `com.anland.consumer.SecondaryActivity`**（`exported=true`、`launchMode=standard`、`documentLaunchMode=always`）：
| APK | versionCode | versionName | SecondaryActivity |
|---|---|---|---|
| `anland-v5.apk`（release 5.23） | 389 | `5.23-3672217` | **有** |
| `Anland-v5.24.apk`（release 5.24） | 446 | `5.24-715e8e0` | **有**（另加 `HudEditorActivity`） |
| `anland-consumer-compat-5.19.apk` | 421 | `5.19-gold-identity-15d9` | **有** |
出处：我下载后 AXML 解析 `AndroidManifest.xml` 实测（`<research-cache>/apk/`）；源码侧 `git show 5.23:…/SecondaryActivity.java` 存在，`git tag --contains b637876` 含 5.19–5.23。

【事实】因此 O3 包 README 的说法"上游 5.23-legacy 已移除 `SecondaryActivity`"**与 5.23 官方 APK 实测不符**（`o3pkg/README.md:206,224,299`）。5.23/5.24 与 5.19 兼容包的真实差异是**签名不同**（O3 明确写"两个 consumer APK 签名不同，覆盖安装前先 `pm uninstall -k com.anland.consumer`"，`o3pkg/README.md:226`）与 5.24 新增 HUD activity。Droidspaces App 的启动 Intent（`SecondaryActivity` + `socket_path`/`window_name`）在 5.23/5.24 上**理论上可直接命中** —— 【推测】需上机确认 5.24 的 extras 语义未变（源码 `MainActivity.java:97-98` 与 legacy 一致，`5.24` 与 `legacy` 该文件同源）。

【事实】协议侧真正的版本墙是 **V3（含剪贴板）**：`INPUT_TYPE_CLIPBOARD(8)`、`DATA_MSG_OUTPUT_EVENT(103)`、变长 payload 引入 ABI/API 不兼容；V2 producer + V3 consumer（或反之）会**污染数据流**。Droidspaces 的 broker 不受影响（"daemon 零改动，二进制兼容"），但**容器内 producer 必须实现 `handle_unhandled_event()`**。legacy 的 niri backend 已实现（`mod.rs:866-868` 处理 `INPUT_TYPE_CLIPBOARD|INPUT_TYPE_TEXT_INPUT`）。
出处：`anland/README.md:9-16,45-60,590-700`（V2→V3 兼容矩阵）；`anland/producers/niri/anland_backend/mod.rs:866`；`anland/common/protocol.h:42-49`（`buf_info` 含 `uint64_t modifier`，V2/V3 不变）。

---

## 3. O3 同族包：可复用 vs 需重编、glibc、G2-Ultra vs G925

### 3.1 与发行版无关、可直接复用

【事实】以下组件 O3 自己就标为跨发行版可复用（`o3pkg/docs/01-reproduce.md:178-192` 与 `docs/02-consolidation.md:59-69` 的复用表）：
| 组件 | 复用度 | 前提 |
|---|---|---|
| `host/`（`vkbridge-server` + supervisor + `anland-link.sh` + `verify-host.sh`） | 高 | 仍是 Android + bionic + vendor Mali，与容器发行版无关 |
| `ksu-module/mali-host` | 高 | KernelSU；默认不自启 |
| `zc-run` / `zc-sync` / `zc-classify` | 高 | **纯 shell/python**，只依赖 `/bin/sh`、`readlink`、`grep`（实测 `file` = Bourne-Again shell script / Python script） |
| `mbctl` | 高 | 单个 ELF，只 `NEEDED libc.so.6`，要求 `GLIBC_2.38` |
| `systemd unit`（`desktop-session`、`card0`、`anland-check`） | 高 | 目标用 systemd 即可 |
| Mali 栈 bundle 的 Mesa/ICD/shim | 中高 | glibc AArch64 且符号版本兼容 |
| `libdrmfake.so` | 中 | 仅测试用，O3 自己注明"never installed into the container's library path" |

### 3.2 绑定 Arch、必须为 Ubuntu 重做

【事实】
- **pacman 钩子**：`rootfs/device/xring-o3/xring-desktop-wrap.hook` + `zc-desktop-normalize.py` —— 每次 pacman 事务后给新装 Chromium/Electron 改桌面条目。Ubuntu 需换 dpkg/apt 触发（`Dpkg::Post-Invoke`）或改用 `update-desktop-database` 钩子。
- **Arch 二进制包**：`niri-anland-*.pkg.tar.xz`、`xorg-xwayland-*.pkg.tar.xz`（`anland-niri-packages` release）。
- **`preferences` 整层**：pacman、Arch 镜像源、fcitx5/Rime 配置、Noctalia 主题（`o3pkg/docs/02-consolidation.md:68`：`preferences` 复用度"低，仅 Arch + niri + Noctalia"）。
- **`libgbm` 垫片源码里硬编码了 Arch 路径**：`REAL_LIB = "/opt/mesa-kopper-retire-42194036783/candidate/usr/lib/libgbm.so.1.0.0"` —— 换发行版/换栈版本必须改这行重编。
出处：`o3pkg/src/libgbm-shim/shim.c:18`；`o3pkg/rootfs/device/xring-o3/xring-desktop-wrap.hook`；`o3pkg/docs/02-consolidation.md:59-69`。

### 3.3 Mali 栈 bundle 的二进制是给哪个 glibc 编的？

【事实】我下载并解包了 `xring-o3-mali-stack-2026.11.12-v1.tar.zst`（11,801,790 B，sha256 `b628b688…`，manifest 与 `SHA256SUMS` 齐全，23 文件、ELF 全 AArch64），逐个 `readelf -V` 的最高符号版本：

| 文件 | 最高 GLIBC 需求 |
|---|---|
| `lib/libgbm.so.1`、`lib/libdrmfake.so`、`vkbridge/shim/libvkb_wl_gone.so` | 2.34 |
| `vkbridge/{,format/}libvulkan_droidbridge.so` | 2.38 |
| `bin/mbctl`、`bin/mb-tray` | 2.38（mb-tray 另需 `libgio/libgobject/libglib`） |
| `mesa/*/libEGL_mesa.so.0`、`mesa/*/dri/zink_dri.so` | 2.38 / 2.34 |
| **`mesa/{candidate,kopper}/libgallium-26.3.0-devel.so`** | **2.43**（`asinf`/`atan2f`/`acosf@GLIBC_2.43`） |

出处：本地 `readelf -V` / `--dyn-syms` 实测；`o3pkg/.github/workflows/build-mesa.yml:71-72`（`runs-on: ubuntu-24.04-arm` + `container: ubuntu:26.04`）——**它们是在 Ubuntu 26.04 容器里编的，不是 Arch**。

【事实】Ubuntu 26.04 = **glibc 2.43**（release `2.43-2ubuntu2`，updates `2.43-2ubuntu2.7`；`packages.ubuntu.com` 显示 `2.43-2ubuntu2.4`）。Arch Linux ARM aarch64 当前 glibc = `2.43+r22+g8362e8ce10b2-2`。两者都是 2.43 → **bundle 在 Ubuntu 26.04 上可直接跑，无需重编**（这是本次最省力的结论之一）。
出处：`https://api.launchpad.net/1.0/ubuntu/+archive/primary?ws.op=getPublishedSources&source_name=glibc&distro_series=…/resolute`；`https://packages.ubuntu.com/resolute/libc6`；`https://archlinuxarm.org/packages/aarch64/glibc`。

【事实】MaliBridge 客户端两个变体与 host server 的构建入口都在 Ubuntu 26.04 容器里（`build-malibridge.yml:71-72`，`MB_REVISION=47ec18ea…`，NDK r27c 编 bionic server），产物 `vkbridge-server` = `bionic-aarch64`、`interpreter /system/bin/linker64`、`NEEDED libdl/libm/liblog/libc`，13,512,792 B，sha256 `91afcaf0…`。
出处：`o3pkg/.github/workflows/build-malibridge.yml:52-56,71-72`；我下载 host bundle 后 `file`+`readelf`+`sha256sum` 实测；`o3pkg/host/manifest.env`（`MALI_HOST_SERVER_ELF=bionic-aarch64`）。

### 3.4 G2-Ultra 与 G925 的差异（关键风险）

【事实】O3 的 AFBC 补丁全部基于 **Mali-G2-Ultra-NX MC16 / 驱动 r56**（2026-11-08 实测），关键数据：AFBC modifier `0x0820000000000101`、1668×2173 BGRA8 的 `vkGetImageSubresourceLayout` = `offset 0, rowPitch 27,648, size 3,760,128`。
出处：`o3pkg/patches/malibridge/afbc/0001-afbc-export-metadata.patch`（`docs/afbc-dmabuf-import.md` 段，第 55-60 行表格）。

【事实】本机是 **Mali-G925-Immortalis MC16，Vulkan api 1.3.278，driverVersion `0x0c401000`** → 按 Vulkan 版本编码解出 **r49p1**（major 49, minor 1, patch 0），不是 r56。同一份 vendor 栈的 PanVK 报告 `apiVersion 1.4.363`。
出处：`01-docs/03-DMABUF导入实验.md:59`；`02-gpu-assets/panvk/panvk-caps.txt:2`；`python3` 解 `(v>>22)&0x3ff, (v>>12)&0x3ff, v&0xfff`。

【推测】因此 MaliBridge 的 **AFBC 导出元数据补丁在本机可能行为不同**（该补丁的核心假设是"r56 用 superblock row pitch 回答 `vkGetImageSubresourceLayout`"）；r49p1 是否同样回答压缩 pitch、是否同样拒绝显式 AFBC layout + 完整 plane layout，都需要上机复测。**这是 Mali 栈侧第一优先的验证项。**

---

## 4. AFBC：补丁内容、consumer 分配的 modifier、O3 的 import 处理

### 4.1 `patches/smithay`（合成器侧）

【事实】`0001-afbc-linear-size-check.patch` 只改 Smithay `src/wayland/dmabuf/mod.rs`：把 plane-0 的 `stride*height+offset > size` 越界检查**限定在 LINEAR / MOD_INVALID / 未设 modifier** 时才做，非线性的显式 modifier 交给 renderer 在 EGL import 时校验。理由写在注释里："compressed modifier's stride is the pitch of the compressed block stream, not of a row of pixels"。副作用是把 `self.modifier` 提前 `lock()` 取出复用。MSRV 说明：`Option::is_none_or` 需 Rust ≥1.82，Smithay 声明 1.85，配方 pin 1.98，故不需改写。
出处：`o3pkg/patches/smithay/0001-afbc-linear-size-check.patch`（`--- a/src/wayland/dmabuf/mod.rs` 段，@@ -1130,6 +1130,17 @@ 与 @@ -1174,7 +1185,8 @@）。

【事实】该补丁打的是 **Anland 仓库里的 `producers/niri/Arch_v5/smithay.patch` 文件本身**（不是 Smithay 源码），并同步更新 Debian13/Ubuntu2604 两个 `sources.json` 的 sha256。我实测：对当前 legacy HEAD，`git apply --check --exclude='producers/niri/*/sources.json'` **通过**（`sources.json` 那段因基线 sha 已变而失败，属预期）。
出处：补丁头 `Subject`/`---` 段；本地 `git apply --check --exclude=…` 实测 exit 0。

### 4.2 `patches/malibridge`（bridge 服务端侧）

【事实】`afbc/0001-afbc-export-metadata.patch` 新增 `server/server_dmabuf_meta.c/.h`：服务端维护"最近 64 个 dma-buf 导出"的寄存器（format、extent、mips、layers、驱动实际选的 modifier、`vkGetImageSubresourceLayout` 的 offset/rowPitch/size）；`server_emu_layer.c` 的 `emu_CreateImage` 在**导入**时若形状+plane layout 命中寄存器，就**去掉 `VK_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT`、改用 `VkImageDrmFormatModifierListCreateInfoEXT{1, &export_modifier}`**，让驱动按导出方的方式布局；失败则回退到 app 原本的 create info。LINEAR 导出不入寄存器（"importers are right about LINEAR"）。
出处：`o3pkg/patches/malibridge/afbc/0001-afbc-export-metadata.patch`（`server_dmabuf_meta.c` 段 `vkb_meta_note`/`vkb_meta_match`；`server_emu_layer.c` 段 `import_meta_shape`/`export_meta_note`/`meta_mod` 分支）。

【事实】该补丁给出的失败链（r56 实测）：导出 AFBC 1668×2173 BGRA8（3,760,128 B，modifier `0x0820000000000101`）→ 导入方按 LINEAR + rowPitch 27,648 建 image → 驱动按像素行算 `27,648×2172+6,672 = 60,058,128` → `vkAllocateMemory` 报 `VK_ERROR_INVALID_EXTERNAL_HANDLE (-1000072003)` → Zink 丢 surface、Gecko 退 `wl_shm`。显式 AFBC + 完整 layout 则被 `VK_ERROR_INVALID_DRM_FORMAT_MODIFIER_PLANE_LAYOUT_EXT` 拒绝；AFBC + 只给 rowPitch 可以成功。
出处：同上补丁内 `docs/afbc-dmabuf-import.md` 段（"Measured on Mali-G2-Ultra-NX MC16 (driver r56)" 表格与三行结论）。

【事实】补丁作者自己承认的遗留边界：修好后 Zen 仍报 `Wayland protocol error: … Invalid stride (27648) or height (2173) for plane 0` —— 因为 **exporter（Zen 的 wl_buffer）把压缩 stride 配着 `DRM_FORMAT_MOD_LINEAR` 名字交出去**，合成器据名字校验失败。责任在 exporter，不在 bridge。
出处：同上补丁 `docs/afbc-dmabuf-import.md` 段末"Measured with an application: Zen 1.24.1b"。

### 4.3 Anland consumer 分配的 buffer 带 AFBC 吗？（关系到我们未验证的 AFBC import）

【事实】**Anland consumer 明确把 modifier 写成 0（LINEAR），且用 CPU 可写的方式拿 buffer**：
```c
s->dmabuf_infos[found].stride   = stride * 4;
s->dmabuf_infos[found].format   = (uint32_t)anb->format;
s->dmabuf_infos[found].modifier = 0;      // ← 硬编码 LINEAR
s->dmabuf_infos[found].offset   = 0;
```
buffer 来自 `ANativeWindow`（`dequeueBuffer`/`queueBuffer`），窗口先 `anw_api_disconnect(win, ANW_API_CPU)` 再 `anw_api_connect(win, ANW_API_CPU)`，并用 `ANativeWindow_setBuffersGeometry` 设 `R8G8B8A8_UNORM`（HDR 时 `R10G10B10A2_UNORM`）。
出处：`anland/consumers/anland_v5/android_consumer/app/src/main/jni/native_consumer.c:392-396`（modifier=0）、`:996-997`（API_CPU connect）、`:1002-1013`（setBuffersGeometry + dataspace）。

【事实】producer 侧就是照抄这个 modifier 去建 `Dmabuf`：`Dmabuf::builder((w,h), format, Modifier::from(info.modifier), …)` + `add_plane(fd, 0, offset, stride)`，然后 `renderer.bind(&mut dmabuf)`。
出处：`anland/producers/niri/anland_backend/mod.rs:1070-1085`（builder）、`:1116`（bind）。

【推测，但与已有实证高度吻合】**Anland 上屏这条链上不存在 AFBC dma-buf**：
1. consumer 走 `ANW_API_CPU` 连接，SurfaceFlinger/gralloc 必须给 CPU 可写缓冲，AFBC 压缩缓冲无法直接 CPU 写；
2. consumer 把 `modifier` 硬编码成 0，producer 据此按 LINEAR 建 image；
3. 我们已实证本机 LINEAR（`TILING_DRM_FORMAT_MODIFIER_EXT` + `DRM_FORMAT_MOD_LINEAR`）dma-buf import 完全可用，像素逐点正确（`01-docs/03-DMABUF导入实验.md:45`、§3 结论表）。

→ **HANDOFF §7 的 E8「AFBC import 唯一未知」很可能不是 Anland 链路的阻塞项**；AFBC 只出现在另一条支路：**客户端（Zink / MaliBridge WSI）自己导出 AFBC 缓冲、交给 niri 当 wl_buffer 时**。这正好解释了 O3 为什么需要 smithay 的 size-check 补丁（否则 niri 直接以 "Invalid stride" 拒掉）。E8 仍值得跑，但它的结论决定的是"Firefox/Zink 类客户端能否零拷贝"，不是"Anland 能否上屏"。

---

## 5. Wine on arm64 Linux 容器（Ubuntu 26.04）

### 5.1 当前最可行的组合

【事实】Ubuntu 26.04 (resolute) 官方 wine 是 **10.0~repack-12ubuntu1**，且 arm64 构建只 `--enable-archs=aarch64,arm`：`libwine` arm64 包里有 `aarch64-unix/`(36 .so)、`aarch64-windows/`(747)、`arm-windows/`(745)，**`x86_64-windows/` 与 `i386-windows/` 为空，无 `xtajit64.dll`、无 `wow64cpu.dll`**。`wine32` 在 arm64 上根本不存在（Launchpad 返回 0 条）。
出处：`https://git.launchpad.net/ubuntu/+source/wine/plain/debian/rules?id=ubuntu/devel:53-54`；我下载 `libwine_10.0~repack-12ubuntu1_arm64.deb` 解包实测目录计数；`getPublishedBinaries?binary_name=wine32&…/resolute/arm64` = 空。

【事实】Wine 11 的 ARM64EC 是**编译期开关 + 空壳运行器**：`configure.ac` 接受 `--enable-archs=…,arm64ec`、默认 `enable_xtajit64=arm64ec`，但 `dlls/xtajit64/cpu.c` 的 `DispatchJump`/`BeginSimulation`/`ExitToX64` 全是 `ERR("x64 emulation not implemented")` + `NtTerminateProcess`；`ntdll/loader.c` 从注册表 `HKLM\Software\Microsoft\Wow64\amd64` 读模拟器 DLL 名（默认 `xtajit64.dll`）。
出处：`https://gitlab.winehq.org/wine/wine/-/raw/wine-11.0/configure.ac:381,2397-2398`；`…/wine-11.0/dlls/xtajit64/cpu.c:41,53,65,75`；`…/wine-11.0/dlls/ntdll/loader.c:4245-4272`。

【事实】三条路的现状：
| 路线 | 现状 | 出处 |
|---|---|---|
| **Wine + FEX（ARM64EC）** | 需外部 `libarm64ecfex.{dll,so}` + 注册表切换。FEX 官方 PPA 已有 **resolute arm64** 的 `fex-emu-wine 2611.1~3-2~r`，补的正是 `aarch64-unix/libarm64ecfex.so` 与 `aarch64-windows/libarm64ecfex.dll` | `https://launchpad.net/~fex-emu/+archive/ubuntu/fex/+packages?field.series_filter=resolute`；FEX wiki ARM64EC |
| **Box64 + x86_64 Wine** | Ubuntu resolute 有 `box64 0.3.8+dfsg-1`（`BOX32=1`，**无 WOW64、无 arm64ec**，官方文档写"plan to support Arm64EC in the future"）。本机已实证 **box64 v0.4.5 + wine64:amd64 6.0.3 能跑 x86-64 exe**（putty/7za/cmd） | `https://git.launchpad.net/ubuntu/+source/box64/plain/debian/rules`；`box64/docs/WINE.md:42`；`WINE-COMPAT.md:14` |
| **Hangover** | 最新 `hangover-11.16`（2026-08-30），**有 `hangover_11.16_ubuntu2604_resolute_arm64.tar`（305,653,760 B）**；`dlls.tar` 含 `dxvk-v2.7.1.tar.gz`、`libarm64ecfex.dll`、`libwow64fex.dll`、`wowbox64.dll`。第三方已发 `hangover-wine-ubuntu2604-11.16-10-g237a7ac7-arm64.tar.gz`（295,036,334 B） | `https://api.github.com/repos/AndreRH/hangover/releases`；`https://api.github.com/repos/Goldzxcbug/droidspaces-package/releases/tags/hangover-wine-packages` |

【事实】本机既有结论（Ubuntu 22.04 chroot，glibc 2.35）：x86-64 GUI/console exe 全通；ARM64 PE 走 Hangover 11.16 通；**32 位 exe 不通**（缺 i386 运行时，`version mismatch 652/961`）；x86-64 PE 走 Hangover/FEX 不通（`c000001d` SIGILL）；DXVK **2.3.1 必崩、1.10.3 完全可用**（740.7 fps 离屏、真 WSI 交换链成功）；vkd3d-proton **2.6 可建 device**，2.14.1 要求 Vulkan ≥1.3 而 wine 6.0.3 报 <1.3。
出处：`docs/WINE-COMPAT.md:9-18`；`DXVK-BLOCKED.md:8-14`。

### 5.2 39 位 VA（VA_BITS=39，不可改）的影响

【事实】本机 `CONFIG_ARM64_VA_BITS_39=y` / `CONFIG_ARM64_VA_BITS=39`，用户态上限 **2^39 = 512 GiB**；自编 VA=48 内核三次刷机全 bootloop，已回滚。
出处：`本机引擎目录/ELECTRON-MODERN.md:41-45`；`KERNEL-48BIT.md:60-64`；`HANDOFF-2026-11-23.md:35`。

【事实】Wine 自身的 39 位 bug **已修**：Bug 59898（preloader 在 `-static-pie` 不可用时用 47 位固定装载地址 `0x7d7d00000000` → 39 位内核直接 SIGSEGV），由 commit `b969dd67` 改为 aarch64 用 39 位地址 `0x7d7d000000`，**Wine 11.15 起包含**。Ubuntu 26.04 的 wine 10.0 **不含**该修复（10.0 的 `configure.ac:743-745` 仍是 47 位 fallback），但它只在"工具链不支持 `-static-pie`"时触发；现代 gcc/glibc 2.43 支持 `-static-pie`，所以【推测】Ubuntu 10.0 包在本机大概率不会踩这个坑，但**若自编 wine 请确认 `WINEPRELOADER_LDFLAGS` 不含 `-Ttext=0x7d7d00000000`**。
出处：`https://bugs.winehq.org/show_bug.cgi?id=59898`（`Fixed by SHA1: b969dd67…`，"Closing bugs fixed in 11.15"）；`https://gitlab.winehq.org/wine/wine/-/commit/b969dd675a0d1c8fbf6dbee388a2c2e8e75e3bf7.patch`；`wine-10.0/configure.ac:739-747`。

【事实】FEX 对 39 位是"能用但少一条快路径"：`Allocator.cpp` 用 `TLBSizes={57,52,48,47,42,39,36}` 逐档探测，`Bits<48` 时**跳过 48 位分配器**；issue #1708 原文"Anything setup with smaller VA is spared this horror"；PR #4299 原文"On 39-bit VA systems this isn't a problem because the mmap fails outright with a warning message from WINE"。
出处：`https://raw.githubusercontent.com/FEX-Emu/FEX/main/FEXCore/Source/Utils/Allocator.cpp:114,118,369-372`；`https://github.com/FEX-Emu/FEX/issues/1708`；`https://github.com/FEX-Emu/FEX/pull/4299`。

【事实】Box64 **不要求 48 位**：`custommem.c` 先 `mmap(0x7fff00000000)` 探测，失败则打印 `Didn't detect 48bits of address space, considering it's 39bits`，ELF 装载起点从 `0x7fff00000000` 改为 `0x3f00000000`（≈252 GB）。39 位相关已知问题：issue #3893（open，Qt5Core SIGSEGV on 39-bit）、PR #4377（已合，39 位平台把 `MAP_NORESERVE` mmap 限到 96 GiB，新增 `BOX64_MMAP_LIMIT`）、issue #4084（48 位被误判为 39 位）。
出处：`https://raw.githubusercontent.com/ptitSeb/box64/main/src/custommem.c:2948-2963,3272`；`https://github.com/ptitSeb/box64/issues/3893`；`https://github.com/ptitSeb/box64/pull/4377`；`https://github.com/ptitSeb/box64/issues/4084`。

【事实】本仓库实测的硬阻塞不是 VA 而是 **icache 维护**：Hangover 的 FEX 在 Android 内核上跑 x86-64 PE 报 `err:seh:NtRaiseException Unhandled exception code c000001d`（SIGILL），疑因 EL0 无法执行 `dc cvau / ic ivau`；同一台机器上 box64 的 JIT 反而正常。
出处：`本机引擎目录/CONTAINER-NOTES.md:164-168`；`WINE-COMPAT.md:18`；`CONTAINER-NOTES.md:211-216`（box64 可用）。

【事实】Electron ≥25 / Chromium 的 V8 sandbox 要 1.09–1.51 TB 连续 VA > 512 GB，在 39 位下**结构性不可行**（在 Wine 里表现为可存活的 `allocate_virtual_memory` 报错噪声，Chromium 会退化到小预留继续跑）。这直接影响 Wine 里跑"Electron 系 Windows 应用"（Discord/新版 VSCode 等）。
出处：`本机引擎目录/COMPAT.md:33`；`ELECTRON-MODERN.md:13,36-56`。

### 5.3 Ubuntu 26.04 官方仓库的包版本

【事实】
| 包 | resolute 版本 | 备注 |
|---|---|---|
| `wine` / `wine64` / `libwine` | `10.0~repack-12ubuntu1` | universe；arm64 只 aarch64+arm |
| `box64` | `0.3.8+dfsg-1` | `BOX32=1`，无 WOW64 |
| `dxvk` | `2.6+ds-1`（arch:all，仅 `dxvk-setup` 脚本） | 另有 `dxvk-wine64 2.6+ds-1`(arm64)，内容为 **PE32+ x86-64** 的 `d3d8/9/10core/11/dxgi.dll.so`；**arm64 无 `dxvk-wine32`** |
| `vkd3d` / `libvkd3d1` / `vkd3d-compiler` | `1.2-15build1` | 是 vkd3d（非 proton） |
| `fex` | `20160919-2` | **无关的 web 服务包**，不是 FEX-Emu |
| `hangover` | 不存在 | 归档里没有 |
| `glibc` | `2.43-2ubuntu2`（updates `.7`） | |
| `rustc` / `cargo` | `1.93.1ubuntu1` | 满足 niri MSRV 1.85 |
| `mesa` / `libgbm1` | `26.0.3-1ubuntu1` | |

出处：`http://ports.ubuntu.com/ubuntu-ports/dists/resolute/universe/binary-arm64/Packages.gz`；`https://packages.ubuntu.com/resolute/{wine,wine64,box64,dxvk,vkd3d,rustc,cargo,libc6}`；Launchpad `getPublishedSources/getPublishedBinaries`。

【事实】WineHQ 自有仓库有 resolute 但**只有 amd64**（`wine-stable 11.0.0.0~resolute-1`、`wine-devel/staging 11.23~resolute-1`），`dists/resolute/main/binary-arm64/Packages.gz` 404。→ **arm64 上没有现成的 Wine 11 包**。
出处：`https://dl.winehq.org/wine-builds/ubuntu/dists/resolute/main/binary-amd64/Packages.gz`。

### 5.4 DXVK / vkd3d-proton 在 arm64ec 下的取得方式

【事实】上游 DXVK release **不含 arm64ec/aarch64**（`dxvk-2.7.1.tar.gz`、`dxvk-3.2.tar.gz` 只有 `x32/`、`x64/`）；`arm64ec/` 与 `aarch64/` 只出现在 **Hangover 重打包**的 `dxvk-v2.7.1.tar.gz`（四目录并存，`arm64ec/d3d11.dll` 带 CHPE LoadConfig 0x138）。
出处：我下载 release tarball 后 `tar tzf` + PE 解析实测；`DXVK-BLOCKED.md:84`；`https://api.github.com/repos/doitsujin/dxvk/releases`。

【事实】自建 arm64ec 的路径已存在：DXVK v3.2 的 `package-release.sh` 支持 `--build-arm64x`，crossfile `build-arm64x.txt` 用 `arm64ec-w64-mingw32-gcc` + `-march=armv8.2-a -marm64x`（该文件在 v3.1.1/v2.7.1 中不存在）；vkd3d-proton 仓库也有 `build-arm64x.txt`，但 release tarball 只有 `x64/`、`x86/`。FEX wiki 给出完整 meson cross file 模板。
出处：`https://raw.githubusercontent.com/doitsujin/dxvk/v3.2/build-arm64x.txt`；`https://raw.githubusercontent.com/HansKristian-Work/vkd3d-proton/master/README.md`；`https://wiki.fex-emu.com/index.php?title=Development:ARM64EC`。

【事实】Hangover README 的部署口径：x32 → `syswow64`；`arm64ec`/`aarch64`/`x64` → `system32`，"For x86_64 applications first try **arm64ec**"，然后在 winecfg 给 `d3d8/d3d9/d3d10core/d3d11/dxgi` 加 native override。
出处：`https://raw.githubusercontent.com/AndreRH/hangover/master/README.md`。

### 5.5 winewayland.drv 可用性

【事实】Wine 11 仍称其为 "**experimental** Wayland driver"；**不是默认** —— `programs/explorer/desktop.c:43` 的 `default_driver[] = L"mac,x11,wayland"`，x11 在前，只有 x11 加载失败才回落 wayland；要强制用 `HKCU\Software\Wine\Drivers` 的 `Graphics` 值。
出处：`https://gitlab.winehq.org/wine/wine/-/raw/wine-11.0/programs/explorer/desktop.c:43,1008-1016`；Hangover README 同口径。

【事实】Ubuntu 26.04 的 `libwine` arm64 **确实编了** wayland：`aarch64-unix/winewayland.so` 与 `aarch64-windows/winewayland.drv` 都在包内。但 DXVK 3.2 release note 明确"Upstream `winewayland` currently does not work properly on all setups"（present-timing 需合成器支持 `commit-timing-v1`，XWayland 也不满足）。
出处：`libwine_10.0~repack-12ubuntu1_arm64.deb` 解包实测；`https://api.github.com/repos/doitsujin/dxvk/releases/latest`。

【推测】niri 26.04 对 `commit-timing-v1` 的支持情况未知；在 niri 下跑 Wine，**先按 X11（Xwayland via xwayland-satellite）起步更稳**，wayland driver 作为后续优化项。

---

## 6. 推荐的用户态搭建顺序

### 阶段 0 · 前置（不动内核也能做）

1. **确认内核已具备 namespace**（HANDOFF 路线 A/B 的前置，不阻塞用户态验证）：`ls /proc/self/ns/`、`unshare -p -f true`。
2. **装 Droidspaces v7.2.0 APK**，让 App 自装后端；`droidspaces check` 必须过 seccomp 探针。

### 阶段 1 · 宿主侧（几乎零改动，直接复用 O3 的）

3. 复用 `xring-o3-mali-host-2026.11.08-2.tar.zst` 里的 `vkbridge-server`（bionic，13.5 MB，sha256 `91afcaf0…`）+ `bridge-supervisor.sh` + `start/stop-bridge.sh` + `verify-host.sh`；只改 `host.env` 里的 `CTR` / `ROOTFS` / `ANLAND_LINK`。
4. 复用 `anland-link.sh` 做稳定 socket 别名；`verify-host.sh` 要全 PASS（它会检查 `/vendor/lib64/{egl/libGLES_mali.so, hw/vulkan.mali.so}`）。
5. 装 **Anland consumer APK**：先用官方 **5.24**（我实测它仍有 `SecondaryActivity`，与 Droidspaces App 的启动 Intent 匹配）；若启动按钮失效，退回 `anland-consumer-compat-5.19.apk`（换签名前必须 `pm uninstall -k com.anland.consumer`）。

### 阶段 2 · 容器 rootfs（自建，1 个新组件）

6. 取 LXC `ubuntu/resolute/arm64` rootfs（sha256 `7cdff641…`），解到 sparse ext4 image：`truncate -s 16G && mkfs.ext4`，App 里也可直接选 8 GB 起、后续 resize。
7. 容器配置照抄 O3：`enable_anland=1`、`enable_gpu_mode=1`、`bind_mounts=/dev/dma_heap:/dev/dma_heap`；**另加** `/dev/dri/card0` 的 bind（因为 `--gpu` 只镜像 `renderD*`），或复用 `card0.sh` 的 `mknod c 226 0` oneshot。
8. 容器内 `usermod -aG droidspaces-gpu <user>`（GID 786）。

### 阶段 3 · GPU 栈（**零重编**，直接复用 O3 bundle）

9. 装 `xring-o3-mali-stack-2026.11.12-v1.tar.zst` 到 `/opt/mali-stack/<ver>`，`current` 原子切换。**glibc 完全匹配**（bundle 最高要 2.43，Ubuntu 26.04 = 2.43）。
10. 只改两处：`libgbm` 垫片源码里硬编码的 `REAL_LIB` 路径（需重编一次），以及 `profile.sh` 里 `XRING_O3_DRM_DEVICE`（本机 `card0` 与 O3 相同，可能不用改）。
11. 上机复测 AFBC：先按现有 `vkbridge-server` 跑 O3 的 `dbmeta_unit` 场景，确认 r49p1 的 `vkGetImageSubresourceLayout` 是否也回答 superblock pitch。

### 阶段 4 · 桌面（**唯一必须自编的组件**）

12. 在容器内跑 `anland/producers/niri/Ubuntu2604_v5/build.sh`（`ANLAND_WITH_DEPS=1 JOBS=4 ANLAND_INSTALL=1`），它自带 `ubuntu_preflight`（强制 26.04/arm64/非 root）与全套 `build_deps`，产出 3 个 deb：`niri-anland`、`xwayland-satellite`、`xwayland`。
13. **必须额外打两个 O3 补丁**（官方配方里没有）：
    ```sh
    git -C anland apply patches/anland/0001-touch-seat.patch          # 触摸 seat（实测可 apply，偏移 32 行）
    git -C anland apply --exclude='producers/niri/*/sources.json' \
        patches/smithay/0001-afbc-linear-size-check.patch              # AFBC 线性尺寸校验
    ```
14. `niri-anland-start` 的默认 `ANLAND_DRM_DEVICE=/dev/dri/renderD128` **必须覆盖成 `/dev/dri/card0`**（本机无 renderD）。这是最容易漏的一步。

### 阶段 5 · Wine（先 box64，再考虑 ARM64EC）

15. **第一优先：box64 + x86_64 wine**（本机已实证可跑 x86-64 exe，DXVK 1.10.3 可用）。Ubuntu 26.04 有 `box64 0.3.8`，但注意它是 `BOX32=1` 且无 WOW64；需自备 amd64 wine（解包到独立前缀，勿与 arm64 wine 混装）。
16. **第二优先：FEX PPA 的 `fex-emu-wine`（resolute arm64 已有）** —— 它补齐了本地一直缺的 `aarch64-unix/libarm64ecfex.so`，配 `HKLM\Software\Microsoft\Wow64\amd64 = libarm64ecfex.dll`。但本机实测 FEX JIT 在此内核上 SIGILL（疑 icache 维护），**先做最小验证再投入**。
17. **Hangover 11.16 有现成 `ubuntu2604_resolute_arm64` 包**（305 MB），是 ARM64 PE + arm64ec DXVK 的最短路径。
18. 39 位 VA 的硬边界要提前告知：Electron ≥25 系 Windows 应用不可行；自编 wine 时检查 `WINEPRELOADER_LDFLAGS` 不含 47 位 `-Ttext`。

### 需要自编的组件清单（共 4 项）

| 组件 | 为什么必须自编 |
|---|---|
| `niri-anland` + `xwayland-satellite` + `xwayland`（deb） | 无 Ubuntu 26.04 官方包；且必须叠加 touch-seat + AFBC 两个补丁（现成第三方 deb 不含） |
| `libgbm.so.1` 垫片 | 源码硬编码 Arch 路径 `/opt/mesa-kopper-retire-42194036783/...` |
| （可选）`vkbridge-server` | 仅当需要 r49p1 专属的 AFBC 行为调整；否则直接用 O3 的 bionic 二进制 |
| （可选）Wine / DXVK arm64ec | 上游不发 arm64ec DXVK；Hangover 重打包版可免编 |

### 可直接复用的组件清单

- `vkbridge-server`（bionic，13.5 MB）+ supervisor + `start/stop-bridge.sh` + `verify-host.sh` + `anland-link.sh`
- `xring-o3-mali-stack-2026.11.12-v1` 整包（Mesa dt-retire/kopper-retire、两个 MaliBridge 客户端、`libvkb_wl_gone.so`、`libdrmfake.so`、`zc-run`/`zc-sync`/`zc-classify`、`mbctl`、`budget.conf`、两个 ICD json）
- `ksu-module/mali-host`（KSU 模块）、`card0.sh` / `anland.sh` 的 systemd unit 模板
- Anland 官方 consumer APK（5.24 或 5.19 兼容包）
- Hangover `hangover_11.16_ubuntu2604_resolute_arm64.tar`、`hangover-wine-ubuntu2604-11.16-10-*.tar.gz`
- FEX PPA `fex-emu-wine`（resolute arm64）

### 主要风险（按严重度）

1. **`card0` 不在 `--gpu` 镜像表里** —— 忘了 bind 或 `mknod`，Mesa/Zink 直接起不来（O3 用 oneshot 服务兜底，我们必须照做）。
2. **`niri-anland-start` 默认指向 `renderD128`** —— 本机没有该节点，不覆盖 `ANLAND_DRM_DEVICE` 就无 renderer。
3. **Mali 驱动版本差异（r49p1 vs r56）** —— MaliBridge 的 AFBC 导出元数据补丁是按 r56 的行为写的，本机行为未验证；这是 Mali 栈侧唯一需要实测的假设。
4. **AFBC 的真实作用域** —— 我判断 Anland 链路是 LINEAR（consumer 硬编码 `modifier=0` + `ANW_API_CPU`），AFBC 风险落在"客户端自己导出 AFBC 给 niri"这条支路；若判断错，niri 会以 `Invalid stride` 拒缓冲（O3 已踩过）。
5. **FEX JIT 在本内核 SIGILL** —— 已实测，ARM64EC 路线可能整条不通；box64 是更稳的退路。
6. **39 位 VA 不可改** —— Electron ≥25 类 Windows 应用结构性不可行；32 位 exe 在 arm64 上缺 i386 运行时（Ubuntu 无 `wine32:arm64`）。
7. **SELinux Enforcing** —— 目标域必须 permissive，且 `service.sh` 里 `ksud sepolicy apply` 那行若被注释掉，容器与会话会 11 ms 即退（HANDOFF §6 第 5 条已踩两次）。
8. **Anland 一次只能一个容器上屏** —— 切换容器要重指 socket（`anland-link.sh` + `am start`）。
9. **第三方 Ubuntu deb 的补丁缺口** —— `anland-niri-ubuntu2604-26.4.0+anland5` 不含 touch-seat / AFBC，别图省事直接 `dpkg -i`。

---

只读调研完成，未修改任何项目文件。