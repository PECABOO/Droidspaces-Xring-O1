# host/ — Android 侧（宿主）安装脚本

宿主侧只做三件事：装 Droidspaces 守护进程、造 Ubuntu 26.04 容器、把 MaliBridge
服务端常驻起来。**不碰 boot / init_boot，不改 SELinux 策略，不内置任何内核模块。**

```
host/
├── install-droidspaces.sh                  # Droidspaces + Anland compat + 守护验证
├── create-ubuntu2604.sh                    # 32 GB 稀疏 ext4 Ubuntu 26.04 ARM64 容器
├── u2604-rootfs-snapshot.sh                # rootfs.img 版本化快照 / 校验 / 回滚（fast / zstd）
├── container.config.template               # v1.2.0 脱敏容器配置模板（enable_hw_access=1）
├── gpufreq-boost/                          # XRING O1 GPU 频率按需升频（boostd 源码 + 容器内 CLI）
└── ksu-module/u2604_mali_host/             # KernelSU 一键模块 v1.2.0（见其 README.md）
    ├── module.prop                         # KernelSU 模块元数据（v1.2.0 / versionCode=1200）
    ├── customize.sh                        # 安装钩子：persist/ → /data/adb/u2604-mali-host
    ├── service.sh                          # late_start：按 pidfile + cmdline 守护拉起各常驻并加载 g284 usbserial/ftdi_sio
    ├── sepolicy.rule                       # 2 条最小 allow（Anland consumer 收 GPU sync_file fd）
    ├── install-host-mali.sh                # 可选：手工装 MaliBridge 宿主侧（需自备第三方二进制）
    ├── README.md                           # 模块说明、守护清单、refresh-display.sh 判定、编译与单测方法
    └── persist/                            # 运行时载荷（模块升级不丢）
        ├── anland-sock-watch.sh            # Anland broker socket 别名自愈
        ├── refresh-display.sh              # 刷新别名 + 确保 com.anland.consumer 已挂载
        ├── brightness-supervisor.sh        # u2604-brightnessd 守护
        ├── touchpad-grab-supervisor.sh     # u2604-touchpad-grabd 守护（T19-FS 全屏独占）
        ├── kbd-grab-supervisor.sh          # u2604-kbd-grabd 守护（T15+T19 磁吸键盘独占）
        ├── u2604-powersave-watch.sh        # T22 息屏/后台空闲状态发布（powersave.state + poke FIFO）
        ├── gpufreq-boost-supervisor.sh     # u2604-gpufreq-boostd 守护（192 行加固版，oom=-900）
        ├── gpufreq-boost-watchdog.sh       # 第 3 层守护：supervisor 被杀时重新拉起
        ├── load-usb-serial.sh              # 可选 USB 转串口模块手动加载/卸载（ch341/cp210x/pl2303）
        ├── supervisor.sh                   # MaliBridge（热备 GPU 栈）守护
        ├── u2604-brightnessd.c             # 亮度 + 音量桥守护源码
        ├── u2604-touchpad-grabd.c          # 触控板 T19-FS 全屏独占抓取守护源码
        ├── u2604-kbd-grabd.c               # 磁吸键盘双 Collection 独占 + /dev/uinput 回注守护源码
        ├── u2604_focus.h                   # T19/T19-FS 前台焦点与窗口模式策略头
        ├── u2604_tp_proto.h                # 触控板桥协议头（与 mutter 补丁及 container/input-bridges/ 逐字节同源）
        ├── u2604_kbd_proto.h               # 键盘桥协议头（与 container/input-bridges/ 同步）
        ├── u2604_kbd_map.h                 # T15 裸功能键 / Fn+F1..F12 路由与 HyperOS uinput 白名单表
        ├── u2604-focus-test.c              # u2604_focus.h 单元测试（338 checks）
        └── u2604-kbd-uinput-test.c         # 键盘 uinput 白名单单元测试（35 checks）
```

> **v1.1.0 → v1.2.0**：新增磁吸键盘独占与按键分流守护（`u2604-kbd-grabd` + `kbd-grab-supervisor.sh`）、
> `touchpad-grabd` **T19-FS** 全屏独占门控（`u2604_focus.h`）、**T22** 息屏/后台功耗联动（`u2604-powersave-watch.sh`）、
> `service.sh` 幂等加载 `g284` 原生 `usbserial`/`ftdi_sio` 及可选 `load-usb-serial.sh`（`ko/*.ko` 可由
> [`../container/kbuild-tools/`](../container/kbuild-tools/README.md) 从 GPL-2.0 内核源码现编），并同步脱敏配置模板
> [`container.config.template`](container.config.template)（`enable_hw_access=1`）。**仓库不提交任何 ELF 二进制或 `.ko`** ——
> 预编译载荷在 Release 的 `u2604-host-oneclick-1.2.0.zip` 里，或按
> [`ksu-module/u2604_mali_host/README.md`](ksu-module/u2604_mali_host/README.md) §4
> 从源码自行编译。第三方 `u2604-mali-bridge`（`vkbridge-server`，许可未声明）**不随模块分发**。

## 0. 前置

| 项 | 要求 |
|---|---|
| 内核 | `noksu-ds` GKI 6.18.21（见 `../kernel/`）或任何 `droidspaces check` 全绿的 6.18 |
| Root | KernelSU（LKM 即可，`ksud 3.3.1` 实测） |
| SELinux | Enforcing（本方案全程不关） |
| 空间 | `/data` 至少 40 GB 空闲（镜像稀疏，实际占用约 2–3 GB） |
| 节点 | `/dev/mali0`、`/dev/dma_heap/system`、`/dev/loop-control` 存在 |

## 1. 装 Droidspaces

从 Release `v1.0.0` 取 `Droidspaces-universal-v7.2.0-cdadb9eb.apk`，解出
`assets/binaries/droidspaces-aarch64`、`assets/binaries/busybox-aarch64` 和
`assets/boot-module/`，连同 `Anland-v5.24.apk` 推到设备：

```bash
STAGE=/data/local/tmp/ds-install
adb shell su -c "mkdir -p $STAGE"
adb push droidspaces-aarch64 busybox-aarch64 boot-module Anland-v5.24.apk "$STAGE/"

adb push host/install-droidspaces.sh /data/local/tmp/
adb shell su -c 'sh /data/local/tmp/install-droidspaces.sh \
    --stage /data/local/tmp/ds-install \
    --anland-apk /data/local/tmp/ds-install/Anland-v5.24.apk'
```

脚本做的事：

1. `droidspaces` + `busybox` → `/data/local/Droidspaces/bin/`，`chmod 755`
2. 写 `/data/local/Droidspaces/.daemon_mode` = `1`（常驻 `droidspacesd`，不是一次性 CLI）
3. boot module → `/data/adb/modules/droidspaces/`，并软链 `system/bin/droidspaces`
4. `pm install -r -d` 装 Anland v5.24
5. `cmd deviceidle whitelist +com.droidspaces.app` / `+com.anland.consumer`
   （HyperOS 的 SmartPower 会杀后台，不白名单则息屏后显示 broker 被回收）
6. 验证：`boot-module.log`、`ps -AZ`、`ls -Z`、`droidspaces version`、
   `droidspaces show`、`getenforce`、`droidspaces check`

**装完必须重启一次**，让 boot module 在正确的 SELinux 上下文里拉起 `droidspacesd`。
重启后复查：

```bash
adb shell su -c '/data/local/Droidspaces/bin/droidspaces check'
# 期望：10/10 [MUST HAVE] + 9/10 [RECOMMENDED] + 9/9 [OPTIONAL]
```

> **勘误**：早期文档写的是「13/13 `[OPTIONAL]`（含 `USER_NS`）」—— 实测**有误**。
> `droidspaces check` 在本机 `noksu-ds` GKI 6.18.21 上的真实结果是
> **`MUST HAVE 10/10`**、**`RECOMMENDED 9/10`**（缺 `devtmpfs`，报
> 「tmpfs fallback used otherwise」）、**`OPTIONAL 9/9`**（FUSE、TUN/TAP、
> OverlayFS、Network NS、Bridge、Veth、Macvlan、IPv6 NAT、Memory limit、
> Swap limit）。`check` 列表里**没有** `USER_NS` 项。
> `RECOMMENDED` 缺 `devtmpfs` 不影响本方案：`container.config` 里
> `enable_hw_access=0`（不要整份 devtmpfs 直通）。

## 2. 造 Ubuntu 26.04 容器

`create-ubuntu2604.sh` 需要两个文件在 `--stage` 里：

| 文件 | 来源 | SHA256 |
|---|---|---|
| `rootfs.tar.xz` | `ubuntu/resolute/arm64/default/…`（linuxcontainers.org 镜像） | `7cdff6416ea6f11da781ce6a27e12be158b9473ecf197b1bd0bf21e2ec08e17b` |
| `post_extract_fixes.sh` | Droidspaces APK `assets/post_extract_fixes.sh` | 随 APK |

```bash
STAGE=/data/local/tmp/ds-u2604-stage
adb shell su -c "mkdir -p $STAGE"
adb push ubuntu-26.04-resolute-arm64-rootfs.tar.xz "$STAGE/rootfs.tar.xz"
adb push post_extract_fixes.sh "$STAGE/"

adb push host/create-ubuntu2604.sh /data/local/tmp/
adb shell su -c 'sh /data/local/tmp/create-ubuntu2604.sh \
    --stage /data/local/tmp/ds-u2604-stage \
    --name ubuntu2604 \
    --size-gb 32 \
    --mirror https://mirrors.tuna.tsinghua.edu.cn/ubuntu-ports'
```

七个阶段：

1. `truncate -s 32G` + `mke2fs -t ext4`，`chcon u:object_r:vold_data_file:s0`
   （稀疏镜像：`ls -lh` 显示 32 G，`du -h` 显示实际占用）
2. `losetup -f` + `mount` + `xzcat | tar -xp`
3. 跑官方 `post_extract_fixes.sh`（每个修复都以 rootfs 里实际存在的文件为条件，
   不做任何假设；这是让「用户自备 tarball」和「官方首方 rootfs」行为一致的关键）
4. 建 `/opt/mb-sock`（0777）、`/opt/mali-stack`；把 deb822 格式的
   `/etc/apt/sources.list.d/ubuntu.sources` 里 `ports.ubuntu.com` 换成镜像；
   把指向 `systemd-resolved` stub 的 `resolv.conf` 换成真实 DNS
5. `sync` + `umount` + `losetup -d` + 再 `chcon`
6. 写 `container.config`（关键项见下）
7. `droidspaces -C <cfg> start` + 容器内自检

### `container.config` 里几个非显然的取值

| 键 | 值 | 原因 |
|---|---|---|
| `enable_hw_access` | `0` | 不要整份 devtmpfs 直通 |
| `enable_gpu_mode` | `1` | 只镜像 `/dev/mali0` 与 `/dev/dma_heap` |
| `selinux_permissive` | `0` | 容器跑在自己的域里，`droidspacesd` 已在 Enforcing 下验证 |
| `allow_sandboxing` | `1` | 放开 `USER_NS`，容器内 Docker/Chromium 沙箱可用 |
| `bind_mounts` | `…/mb-sock-ubuntu2604:/opt/mb-sock,/dev/dma_heap:/dev/dma_heap` | MaliBridge socket + dma-buf 实验 |
| `enable_anland` | `1` | 内嵌 Anland broker，socket 固定为容器内 `/run/display.sock` |

> **`/dev/dri/card0` 不在这里出现**：XRING O1 只有 `/dev/dri/card0`（226:0），
> 没有 `renderD*`。Droidspaces 的 `--gpu` 镜像表只按 `renderD` 前缀扫 `/dev/dri`，
> 所以 `card0` 必须由容器内的 `xring-card0.service` 用 `mknod c 226 0` 自建
> （见 `../container/setup-mali-stack.sh`）。

## 3. 常驻 MaliBridge 服务端

### 3.1 为什么需要 `supervisor.sh`

`vkbridge-server` 装了 `PR_SET_PDEATHSIG`：父线程一死，内核立刻 SIGKILL 它。
在 `adb shell su -c '...'` 下父进程就是 adbd 会话，adb 一断，Android 顺手把整个
cgroup 回收 —— GPU 桥在渲染中途消失，容器里的 Vulkan 客户端拿到 `ECONNRESET`
或直接挂死。

两处修复，缺一不可：

1. **永退不出的父进程**：`supervisor.sh` 自己不会退出，所以 PDEATHSIG 永不触发；
   子进程若因别的原因死了，它 `sleep 1` 后重启（吸收瞬时 `EADDRINUSE`）。
2. **迁移到根 cgroup**：把 supervisor 和 server 的 PID 都写进
   `/sys/fs/cgroup/cgroup.procs`，Android 的「按会话回收 cgroup」就收不到它们。

另外 MaliBridge 守护链 `oom_score_adj = 0`，避免 LMKD 在内存压力下挑 GPU 桥开刀。
（注意：`gpufreq` 守护链例外 —— `gpufreq-boost-watchdog.sh` /
`gpufreq-boost-supervisor.sh` / `u2604-gpufreq-boostd` 全链为 `-900`，
见 [`ksu-module/u2604_mali_host/README.md`](ksu-module/u2604_mali_host/README.md) §5。）

> **supervisor 统一归口**：`gpufreq-boostd` 的守护只有一份 ——
> `persist/gpufreq-boost-supervisor.sh`（192 行加固版：原子锁目录、指数退避、
> `oom_score_adj=-900`，且 **SIGHUP 不是停止信号**）。`gpufreq-boost/` 下不再
> 保留 48 行简版副本；`gpufreq-boost/` 目录只放 `u2604-gpufreq-boostd.c` 源码
> 与容器内 CLI `u2604-gpufreq-boost`。

### 3.2 安装

```bash
STAGE=/data/local/tmp/ds-mali-stage
adb shell su -c "mkdir -p $STAGE"
# vkbridge-server 来自 xring-o3-mali-host-2026.11.08-2.tar.zst 的 mali-host/bin/
adb push vkbridge-server "$STAGE/"

adb push host/ksu-module/u2604_mali_host /data/local/tmp/u2604_mali_host
adb shell su -c 'sh /data/local/tmp/u2604_mali_host/install-host-mali.sh \
    --stage /data/local/tmp/ds-mali-stage'
```

> 脚本会把上游的 `vkbridge-server` **改名安装**为 `u2604-mali-bridge`
> （v1.1.0 的 `persist/supervisor.sh` 启动的就是这个名字；改名的目的是让按
> `vkbridge-server` 名字匹配的无关工具找不到它）。该二进制是第三方产物
> （许可未声明），**不随一键模块 zip 分发**。

安装布局：

```
/data/adb/u2604-mali-host/            # 持久化（/data/local/tmp 会被某些清理路径干掉）
├── u2604-mali-bridge                 # 由 vkbridge-server 改名而来
├── supervisor.sh
├── sup.pid
└── server.pid

/data/adb/modules/u2604_mali_host/    # KernelSU 模块（纯用户态）
├── module.prop
└── service.sh
```

### 3.3 重启后自检

```bash
adb reboot
adb shell su -c 'ls -la /data/local/tmp/mb-sock-ubuntu2604/mali.sock'
adb shell su -c 'ps -A | grep u2604-mali-bridge'
adb shell su -c 'cat /data/local/tmp/mb-sock-ubuntu2604/server.log | tail -20'
```

socket 必须存在且权限为 `srw-rw-rw-`，否则容器内的
`VKBRIDGE_SOCKET=/opt/mb-sock/mali.sock` 连不上。

### 3.4 环境变量（内存预算）

`supervisor.sh` 导出的默认值：

| 变量 | 默认 | 含义 |
|---|---|---|
| `VKBRIDGE_MEM_BUDGET_TOTAL_MB` | 4096 | 全桥总预算 |
| `VKBRIDGE_MEM_BUDGET_PID_MB` | 2048 | 单客户端上限 |
| `VKBRIDGE_MEM_MIN_AVAIL_MB` | 2048 | 系统可用内存下限，低于此拒绝新分配 |
| `VKBRIDGE_MAP_LIMIT` | 60000 | 单进程映射数上限 |
| `VKBRIDGE_MEM_STATS` | 1 | 周期性打印内存统计 |
| `VKBRIDGE_CACHED_READBACK` | 1 | 缓存回读（合成器路径必需） |

不设预算时，一个跑飞的客户端可以把整机内存钉住 —— 这是实测踩过的坑。

## 4. 一键顺序

**最省事的路径**：刷内核（或用 [`v1.2.6-antibrick`](https://github.com/PECABOO/XringO1-Droidspaces-LKM/releases/tag/v1.2.6-antibrick) 免刷 `boot` LKM）→ 装 Droidspaces / Anland 5.19 compat 并授权 → KernelSU 里装
`u2604-host-oneclick-1.2.0.zip` → 在 Droidspaces App 里 Import rootfs 并应用 [`container.config.template`](container.config.template)。完整步骤见
[`../docs/README-IMPORT.md`](../docs/README-IMPORT.md)。

从源码手工搭的顺序：

```bash
# 1) 内核（另见 ../kernel/）
./kernel/repack-boot.sh --stock boot_b.stock.img --kernel out/Image --out new-boot.img
fastboot flash boot_b new-boot.img

# 2) 宿主
sh install-droidspaces.sh --stage /data/local/tmp/ds-install --anland-apk …/Anland-v5.24.apk
# 重启
sh create-ubuntu2604.sh --stage /data/local/tmp/ds-u2604-stage
sh ksu-module/u2604_mali_host/install-host-mali.sh --stage /data/local/tmp/ds-mali-stage

# 3) 容器内（另见 ../container/）
sh setup-mali-stack.sh --stage /opt/mb-sock
bash niri-anland/build-niri-ubuntu2604.sh
sh wine/setup-wine-dxvk.sh --stage /opt/mb-sock
```

## 5. 排错

| 症状 | 检查 | 处置 |
|---|---|---|
| `droidspaces check` 有 ❌ | `zcat /proc/config.gz \| grep -E 'PID_NS\|IPC_NS\|SYSVIPC'` | 内核不对，回去刷 `noksu-ds` |
| 容器起不来，`losetup` 报错 | `ls -l /dev/loop-control`、`losetup -f` | 内核缺 `CONFIG_BLK_DEV_LOOP` |
| `mali.sock` 不存在 | `tail /data/local/tmp/mb-sock-ubuntu2604/stdout.log` | 二进制缺失或 `/dev/mali0` 还没 probe |
| 桥反复重启 | `dmesg \| grep -i avc` | SELinux 拒绝；确认 `droidspacesd` 上下文正确 |
| 容器内 `vulkaninfo` 报 `ERROR_INCOMPATIBLE_DRIVER` | `cat /usr/share/vulkan/icd.d/90-droidbridge.json` | ICD 必须是**绝对路径**（见 `../container/`） |
| 息屏后桥消失 | `ps -A \| grep u2604-mali-bridge` | SmartPower 白名单没生效，重跑 `install-droidspaces.sh` |
| 桌面无显示 / gnome-shell 反复 90 s 超时 | `readlink /data/local/tmp/ubuntu2604-display.sock` | `sh /data/adb/u2604-mali-host/refresh-display.sh ubuntu2604` |
| 三指手势被 HyperOS 截走 | 容器内 `touchpad-grab status`（`grabbed=` / `anland_fg=` / `focus_mode=`） | 确认 Anland 处于全屏（T19-FS 小窗有意不抓）；若 `anland_fg=0` 跑 `refresh-display.sh` |
| 磁吸键盘快捷键无效 | 容器内 `kbd-grab status` | 确认 `u2604-kbd-grabd` 与用户级 `u2604-kbd-bridge.service` 在线 |

## 6. `rootfs.img` 快照与回滚

`u2604-rootfs-snapshot.sh` 在**宿主**上为稀疏 ext4 镜像做版本化快照；不调用 adb、
不刷写分区，只读写 `IMG` 与 `SNAP_ROOT`。

```bash
adb push host/u2604-rootfs-snapshot.sh /data/local/tmp/
adb shell su -c 'sh /data/local/tmp/u2604-rootfs-snapshot.sh create \
    --tag pre-upgrade --mode zstd'
adb shell su -c 'sh /data/local/tmp/u2604-rootfs-snapshot.sh list'
adb shell su -c 'sh /data/local/tmp/u2604-rootfs-snapshot.sh verify --all'
adb shell su -c 'sh /data/local/tmp/u2604-rootfs-snapshot.sh rollback latest'
```

默认坐标（可用 `CTR` / `IMG` / `SNAP_ROOT` 覆盖）：

| 项 | 默认值 |
|---|---|
| 容器名 | `ubuntu2604` |
| 镜像 | `/data/local/Droidspaces/Containers/ubuntu2604/rootfs.img` |
| 快照根 | `/data/local/Droidspaces/Snapshots/ubuntu2604/` |

四个子命令：

| 子命令 | 行为 |
|---|---|
| `create` | 复制/压缩镜像，写 `<payload>.sha256`，重新计算校验通过后才落 `meta.env` |
| `list` | 列出快照 ID、模式、载荷、磁盘占用与 sidecar 状态 |
| `verify` | 重算 sidecar；压缩快照额外做流完整性测试（`zstd -t` / `gzip -t`） |
| `rollback` | 先 `verify` 目标快照，再把当前镜像保留为 `rollback-backup-<UTC>`，最后原子替换 |

模式：

- `--mode fast`（默认）：`cp --reflink=auto --sparse=always`，失败依次回退
  `cp --sparse=always`、`dd conv=sparse`；保持稀疏，不把 64 GB 空洞写成实块。
- `--mode zstd`：`zstd -T0`；无 zstd（或 zstd 失败）时回退 `gzip -6`。

安全约束：

1. **容器必须先停**：镜像只要还被 loop 设备引用或出现在 `/proc/mounts`，脚本直接拒绝；
   `droidspaces show` 可用时再补一层运行态判断。
2. 复制/解压前用 `df -Pk` 检查剩余空间（估算 + 256 MiB 余量），不够就拒绝。
3. 回滚前自动保留当前镜像；恢复先写 `rootfs.img.restore.<pid>`，校验
   `IMAGE_SHA256` 通过后才 `mv` 覆盖，失败时原镜像不动。
4. `--dry-run` 可用于 `create` / `verify` / `rollback`，只打印计划不落盘。

> PC 侧离线冒烟：把 `IMG` 与 `SNAP_ROOT` 指到 `/tmp` 下的微小稀疏文件即可跑完整
> create → list → verify → rollback；脚本本身不依赖 Android 专有命令。
> 全仓离线门禁见 [`../scripts/README.md`](../scripts/README.md)。
