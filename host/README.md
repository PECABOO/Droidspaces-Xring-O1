# host/ — Android 侧（宿主）安装、容器创建与 KernelSU 模块

宿主侧只做三件事：装 Droidspaces/Anland 客户端、创建与管理 Ubuntu 26.04 容器、提供 `/data` 下的宿主守护模块（v1.2.5 默认按容器生命周期门控）。**不刷写 `boot`/`init_boot`、不改系统分区，仅附带 3 条最小 SELinux `allow`（Anland 收 GPU fence + 外接屏内置高刷属性）；仓库不提交 ELF 二进制或 `.ko`**（预编译载荷在 Release zip 中，或按下方源码自行编译）。可选 `boot.img` 路线见 [`../kernel/README.md`](../kernel/README.md)，免刷 `boot` 的锁 BL 主路线见 [`../docs/no-flash-boot-lkm-guide.md`](../docs/no-flash-boot-lkm-guide.md)。

```text
host/
├── install-droidspaces.sh          # Droidspaces + Anland 5.19 compat + 守护/白名单验证
├── create-ubuntu2604.sh            # 64 GB 稀疏 ext4 Ubuntu 26.04 ARM64（兼容 v7.4.0/v7.6.0 post_extract_fixes.sh）
├── u2604-rootfs-snapshot.sh        # rootfs.img 版本化快照 / 校验 / 回滚（fast / zstd）
├── u2604-v760-host-preflight.sh    # 只读宿主预检（v7.4.0 / v7.6.0 兼容、内核探测、镜像挂载）
├── u2604-v760-compat-migrate.sh    # 幂等 container.config 迁移（unprivileged=0 / binds / 占位符 / 音频提示）
├── container.config.template       # v1.2.1 脱敏配置模板（unprivileged=0、enable_hw_access=1）
├── gpufreq-boost/                  # u2604-gpufreq-boostd v3.4（T58 前台低延迟升频 + T67 4200 DDR/MID/warm pre-cap + SoC/电池滞回热保护）源码 + 容器内 CLI
├── frametime-observer/             # u2604-frametime（T63 只读 Android 17 Surface::hook_queueBuffer eBPF 帧时间 p50/p95/p99 观测器，GPL-3.0）源码 + 构建脚本
├── vdec-bridge/                    # T74 Phase 1 XRING O1 跨容器零拷贝 DMA-BUF 硬解桥（MIT + NO CLAUDE / MITNC-1.0 / LicenseRef-MITNC-1.0）源码 + 构建/测试脚本
└── ksu-module/u2604_mali_host/     # KernelSU 一键模块 v1.2.5（versionCode=1250，见其 README.md）
    ├── module.prop / customize.sh / service.sh / post-fs-data.sh / sepolicy.rule / system.prop
    ├── tests/                      # T34 PC 侧离线单测/集成测试（空转、门控、息屏限频、T19 回归）
    └── persist/                    # 运行时载荷（升级不丢）：
        ├── u2604-host-gate.sh              # 容器生命周期门控（零 fork builtin 探测）
        ├── anland-sock-watch.sh / refresh-display.sh
        ├── brightness/touchpad-grab/kbd-grab/gpufreq-boost supervisor + gpufreq watchdog
        ├── u2604-powersave-watch.sh（含 120Hz 前台自动锁定联动） / u2604-fps-lock.sh
        ├── load-usb-serial.sh / u2604-v760-host-preflight.sh
        ├── u2604-{brightnessd,gpufreq-boostd,kbd-grabd,touchpad-grabd}.c
        └── u2604_focus.h / u2604_tp_{proto,raw,mt,3fg,xlate}.h / u2604_kbd_proto.h / u2604_kbd_map.h / 单测源码
```

> **v1.2.0 → v1.2.1**：默认只常驻 `u2604-host-gate.sh`（`always-on` 哨兵可回退旧版全量常驻）；4 个静态守护与脚本完成空转修复；新增 `u2604-v760-host-preflight.sh` / `u2604-v760-compat-migrate.sh` 与服务端 v7.6.0 兼容；新增根目录 `post-fs-data.sh`（修复 KSU SELinux 规则加载顺序导致的 Anland fence 黑闪）、Caps Lock 物理 LED 双向同步、触控板 Stop→Start 中性态门控与 300 ms 动画默认值；**不再捆绑**任何未声明许可的 `u2604-mali-bridge` / `vkbridge-server` 或旧 `supervisor.sh`。仓库不含 `.ko`，Release zip 内含 4 个自编守护及 GPL-2.0 `ko/{ch341,cp210x,pl2303}.ko`。

## 0. 前置

| 项 | 要求 |
|---|---|
| 内核 | 原厂 `6.18.21` + `v1.2.6-antibrick` LKM，或 `noksu-ds` GKI 6.18.21（见 [`../kernel/README.md`](../kernel/README.md)）；`droidspaces check` 必需项全绿 |
| Root | KernelSU（`ksud 3.3.1` 实测），`init_boot` 保持不动 |
| SELinux | Enforcing（仅 3 条最小 `allow`，不关全局策略） |
| 应用 | Droidspaces App **v7.4.0+**（兼容 **v7.6.0**）；Anland 必须用 **`anland-consumer-compat-5.19.apk`** |
| 空间 / 节点 | `/data` 至少 40 GB 空闲（稀疏镜像实际约 2–3 GB）；`/dev/mali0`、`/dev/dma_heap/system`、`/dev/loop-control` 存在 |

## 1. 安装 Droidspaces + Anland

从 Droidspaces APK 解出 `assets/binaries/droidspaces-aarch64`、`assets/binaries/busybox-aarch64` 与 `assets/boot-module/`，并准备 [`collegeming/xring-o3-droidspaces-package` Releases](https://github.com/collegeming/xring-o3-droidspaces-package/releases) 的 `anland-consumer-compat-5.19.apk`：

```bash
STAGE=/data/local/tmp/ds-install
adb shell su -c "mkdir -p $STAGE"
adb push droidspaces-aarch64 busybox-aarch64 boot-module anland-consumer-compat-5.19.apk "$STAGE/"
adb push host/install-droidspaces.sh /data/local/tmp/
adb shell su -c 'sh /data/local/tmp/install-droidspaces.sh \
    --stage /data/local/tmp/ds-install \
    --anland-apk /data/local/tmp/ds-install/anland-consumer-compat-5.19.apk'
```

脚本只写 `/data/local/Droidspaces` 与 `/data/adb/modules/droidspaces`：安装二进制/boot module、写入 `.daemon_mode=1`、安装并授权 Anland compat、把 `com.droidspaces.app` / `com.anland.consumer` 加入 HyperOS 电池白名单，并验证 `boot-module.log`、`ps -AZ`、`ls -Z`、`getenforce` 与 `droidspaces check`。**装完重启一次**，让 boot module 在正确 SELinux 上下文拉起 `droidspacesd`，然后复查：

```bash
adb shell su -c '/data/local/Droidspaces/bin/droidspaces check'
# 期望：10/10 [MUST HAVE] + 9/10 [RECOMMENDED] + 9/9 [OPTIONAL]
```

> 实测口径：`noksu-ds` GKI 6.18.21 上 `RECOMMENDED` 唯一缺项为 `devtmpfs`（tmpfs 回退，不影响本方案）；`check` 列表不含 `USER_NS`（由 LKM 路线另行补齐至 35/35）。v7.6.0 另加第 36 项可选探测 `idmapped_binds`（LKM 路线显示 0 属正常，见 [`../docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.md`](../docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.md)）。

## 2. 创建 Ubuntu 26.04 容器

`create-ubuntu2604.sh` 的 `--stage` 需要 `rootfs.tar.xz`（Ubuntu 26.04 resolute arm64）与 Droidspaces APK 的 `assets/post_extract_fixes.sh`（同时接受 v7.4.0 与 v7.6.0 调用约定）：

```bash
STAGE=/data/local/tmp/ds-u2604-stage
adb shell su -c "mkdir -p $STAGE"
adb push ubuntu-26.04-resolute-arm64-rootfs.tar.xz "$STAGE/rootfs.tar.xz"
adb push post_extract_fixes.sh "$STAGE/"
adb push host/create-ubuntu2604.sh /data/local/tmp/
adb shell su -c 'sh /data/local/tmp/create-ubuntu2604.sh \
    --stage /data/local/tmp/ds-u2604-stage --name ubuntu2604 --size-gb 64 \
    --mirror https://mirrors.tuna.tsinghua.edu.cn/ubuntu-ports'
```

流程：建稀疏 ext4 并设标签 → `losetup` + `mount` + `xzcat | tar` → 按版本调用 `post_extract_fixes.sh` → 建 `/opt/mb-sock` 与 `/opt/mali-stack`、切换 APT 镜像与 DNS → `sync`/卸载 → 写 `container.config` → 启动并自检。若只建镜像不启动，加 `--no-start`（`docs/README-IMPORT.md` 的 App 导入与 CLI 路径同样适用）。

`container.config` 关键项（完整模板见 [`container.config.template`](container.config.template)）：

| 键 | 值 | 原因 |
|---|---|---|
| `unprivileged` | `0` | v7.6.0 必须保持特权模式：`mknod /dev/dri/card0`、`EVIOCGRAB` 输入桥与存储回退依赖它；**不要** Convert to unprivileged |
| `enable_hw_access` | `1` | 按模板启用硬件访问；`enable_gpu_mode=1` 镜像 `/dev/mali0` 与 `/dev/dma_heap` |
| `selinux_permissive` | `0` | 容器跑在自己的域，`droidspacesd` 已在 Enforcing 下验证 |
| `allow_sandboxing` | `1` | 放开容器内 `USER_NS` 沙箱 |
| `enable_anland` | `1` | 内嵌 Anland broker，socket 固定 `/run/display.sock` |
| `enable_pulseaudio` | `0` | v7.6.0 宿主 PulseAudio 禁止 `pactl load-module`；音频走容器内 PipeWire（T20） |
| `memory_limit` | `8589934592` | 8 GiB 硬上限（v7.6.0 `container.config` 解析器只接受纯字节数，`8G` 会被忽略并告警）；宿主门控再写 `memory.high` 6 GiB 软上限（T17） |
| `bind_mounts` | `…/mb-sock-ubuntu2604:/opt/mb-sock,/dev/dma_heap:/dev/dma_heap` | 只用无选项 `SRC:DEST`（v7.6.0 拒绝未知选项） |

`/dev/dri/card0`（226:0）不在 Droidspaces `--gpu` 扫描范围内（只按 `renderD*` 前缀），由容器内 `xring-card0.service` / `xring-card0.sh` 用 `mknod c 226 0` 自建，`devtmpfs=0` 时同时补建 `/dev/mali0`（10:295）。

## 3. 一键顺序与 v7.6.0 升级

1. 选内核路线（默认锁 BL：`v1.2.6-antibrick` LKM；可选解锁 BL：`boot.img`）→ 安装 Droidspaces v7.4.0+ 与 Anland 5.19 compat → KernelSU 安装最新宿主模块 `u2604-host-oneclick-1.2.5.zip`（仓库 `module.prop` 为 `v1.2.5` / `versionCode=1250`）并重启。
2. 通过 Droidspaces App **Import rootfs** 导入 `ubuntu2604-xring-o1-panvk-public-rootfs-v1.2.1.tar.xz`，应用 `container.config.template`（或按上文脚本自建容器）。详细步骤见 [`../docs/README-IMPORT.md`](../docs/README-IMPORT.md)。
3. 已有 v1.1.0 / v1.2.0 / v1.2.1 / v1.2.2 / v1.2.3 / v1.2.4 用户升级：运行 `container/upgrade/u2604-upgrade-to-v125.sh`（见 `v1.2.5` Release 的 `u2604-upgrade-v1.1.0-v1.2.4-to-v1.2.5.tar.xz` 与 [`../container/upgrade/README-UPGRADE.md`](../container/upgrade/README-UPGRADE.md)）；仅修复随机重启可单独安装 `xring-o1-ftun-fix-ksu-v1.0.zip`。
4. 升级 Droidspaces v7.6.0 前后按顺序预检/迁移：

```sh
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-host-preflight.sh'
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-compat-migrate.sh --dry-run'
su -c 'sh /data/adb/u2604-mali-host/tools/u2604-v760-compat-migrate.sh --apply'
droidspaces --name=ubuntu2604 run -- sh /usr/local/bin/u2604-v760-preflight.sh
```

5. v1.2.1 宿主模块默认按容器生命周期启停守护；如需旧版常驻，创建 `/data/adb/u2604-mali-host/always-on` 后重跑 `service.sh`，删除哨兵再重跑即切回门控。
6. 可选第三方 GPU 桥（`GPU_STACK=bridge`）：v1.2.1 宿主模块不再捆绑或安装未声明许可的桥二进制与旧 supervisor；PanVK/Native Panfrost 主力栈不需要它。

## 4. 排错

| 症状 | 检查 | 处置 |
|---|---|---|
| `droidspaces check` 缺必需项 | `zcat /proc/config.gz \| grep -E 'PID_NS\|IPC_NS\|SYSVIPC'` | 内核/LKM 路线不对；核对 `uname -r` 并确认 LKM 已激活 |
| 容器起不来 / v7.6.0 拒绝启动 | `losetup -j .../rootfs.img`、`grep -F .../rootfs.img /proc/mounts` | 先 stop 并卸载/`losetup -d` 残留 loop；确认 `unprivileged=0` |
| v7.6.0 App Import rootfs 失败 | 日志出现 `can't find .../rootfs in /proc/mounts` | 上游 Issue #438；改用 `create-ubuntu2604.sh` 或 CLI 手动导入 |
| 容器启动后宿主守护未拉起 | `ls -l /data/adb/u2604-mali-host/*.pid`、`host-gate.log` | 等待 ≤3 s；确认 `ubuntu2604.pid` 存在；必要时重装 v1.2.1 模块 |
| 容器停止后仍有键鼠/亮度守护 | `tail -n 30 /data/local/tmp/mb-sock-ubuntu2604/host-gate.log` | 确认无旧版手动启动守护；重跑 `service.sh` 或安装器 |
| 桌面无显示 / `gnome-shell` 反复 90 s 超时 | `readlink /data/local/tmp/ubuntu2604-display.sock` | `sh /data/adb/u2604-mali-host/refresh-display.sh ubuntu2604` |
| 三指手势被 HyperOS 截走 | 容器内 `touchpad-grab status` | Anland 需处于全屏（T19-FS 小窗有意不抓）；`anland_fg=0` 时跑 `refresh-display.sh` |
| 磁吸键盘快捷键无效 | 容器内 `kbd-grab status` | 确认 `u2604-kbd-grabd` 与用户级 `u2604-kbd-bridge.service` 在线 |
| 容器内 `vulkaninfo` 报 `ERROR_INCOMPATIBLE_DRIVER` | `cat /usr/share/vulkan/icd.d/90-droidbridge.json` | ICD 必须是绝对路径（见 [`../container/README.md`](../container/README.md)） |
| 卡顿/高内存/空转 CPU 偏高 | 容器内 `u2604-perf-profile.sh` | 按 [`../container/perf-trim/README.md`](../container/perf-trim/README.md) 跑 `u2604-perf-trim.sh --dry-run/--apply` |

## 5. `rootfs.img` 快照与回滚

`u2604-rootfs-snapshot.sh` 在宿主侧为稀疏 ext4 镜像做版本化快照；不调用 adb、不刷分区，只读写 `IMG` 与 `SNAP_ROOT`。**容器必须先停且镜像未被 loop/挂载**，脚本会检查空间并自动保留 `rollback-backup-<UTC>`。

```bash
adb push host/u2604-rootfs-snapshot.sh /data/local/tmp/
adb shell su -c 'sh /data/local/tmp/u2604-rootfs-snapshot.sh create --tag pre-upgrade --mode zstd'
adb shell su -c 'sh /data/local/tmp/u2604-rootfs-snapshot.sh list'
adb shell su -c 'sh /data/local/tmp/u2604-rootfs-snapshot.sh verify --all'
adb shell su -c 'sh /data/local/tmp/u2604-rootfs-snapshot.sh rollback latest'
```

| 子命令 / 默认坐标 | 行为 / 值 |
|---|---|
| `create` / `list` / `verify` / `rollback` | `create` 复制/压缩并写 sidecar `.sha256` 与 `meta.env`；`verify` 重算校验（压缩快照做 `zstd -t`/`gzip -t`）；`rollback` 先校验目标并把当前镜像留作 `rollback-backup-<UTC>` 后原子替换；`--dry-run` 仅打印计划 |
| `--mode fast`（默认） / `--mode zstd` | `cp --reflink=auto --sparse=always`（回退 `cp --sparse`、`dd conv=sparse`）/ `zstd -T0`（回退 `gzip -6`） |
| 默认坐标 | 容器 `ubuntu2604`；镜像 `/data/local/Droidspaces/Containers/ubuntu2604/rootfs.img`；快照根 `/data/local/Droidspaces/Snapshots/ubuntu2604/`（可用 `CTR`/`IMG`/`SNAP_ROOT` 覆盖） |

> PC 侧离线冒烟：把 `IMG` 与 `SNAP_ROOT` 指到 `/tmp` 下的小型稀疏文件即可跑完整 create → list → verify → rollback。全仓离线门禁见 [`../scripts/README.md`](../scripts/README.md)。

## 6. `vdec-bridge/` 跨容器零拷贝 DMA-BUF 硬解桥

[`vdec-bridge/README.md`](vdec-bridge/README.md) 记录 T74 Phase 1 的 XRING O1 硬解桥
（Android `c2.xring.*` + `AImageReader` → `AF_UNIX` `SCM_RIGHTS` → 容器内 `mmap` NV12
DMA-BUF）。默认 `--isolate 1` 为每个会话派生独立 worker 进程，规避 Android 17
libmediandk ashmem fd 滞留，并在 worker 退出时由内核回收全部解码资源；文档包含线协议、
构建 / 152 项 host 集成测试方法，以及实机数据（1080p60 AVC 434.8 FPS、4K120 HEVC
167–173 FPS 约 41% 单核综合 CPU、720p60 VP9 491.9 FPS、12 轮 parent 6 fds / 1 线程 /
0 增长）。仓库只含源码与脚本，不提交 ELF 产物。
