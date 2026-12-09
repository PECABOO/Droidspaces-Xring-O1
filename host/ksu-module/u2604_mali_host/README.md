# `u2604_mali_host` — KernelSU 宿主一键模块（v1.1.0）

把 Droidspaces `ubuntu2604` 容器依赖的 **5 个宿主常驻守护进程**在开机时拉起来，
并维护 Anland 显示 socket 别名与 presenter（`com.anland.consumer`）的挂载状态。
**纯用户态**：不改 boot / init_boot，不改 SELinux 策略（只加 2 条最小 `allow`），
不内置任何内核模块。

```
u2604_mali_host/
├── module.prop                 # KernelSU 模块元数据（id / version / versionCode）
├── customize.sh                # 安装钩子：把 persist/ 载荷复制到 /data/adb/u2604-mali-host
├── service.sh                  # late_start：按 pidfile + /proc/<pid>/cmdline 守护拉起各 supervisor
├── sepolicy.rule               # 2 条最小 allow（Anland consumer 收 GPU sync_file fd）
├── install-host-mali.sh        # 可选：手工安装 MaliBridge 宿主侧（需自备第三方二进制）
└── persist/                    # 运行时载荷（模块升级不丢）
    ├── anland-sock-watch.sh        # Anland broker socket 别名自愈
    ├── refresh-display.sh          # 刷新别名 + 确保 consumer 已挂载（见 §3）
    ├── brightness-supervisor.sh    # u2604-brightnessd 守护
    ├── touchpad-grab-supervisor.sh # u2604-touchpad-grabd 守护
    ├── gpufreq-boost-supervisor.sh # u2604-gpufreq-boostd 守护（第 2 层）
    ├── gpufreq-boost-watchdog.sh   # gpufreq-boost-supervisor.sh 的守护（第 3 层）
    ├── supervisor.sh               # MaliBridge（热备 GPU 栈）守护
    ├── u2604-brightnessd.c         # 亮度桥守护源码
    ├── u2604-touchpad-grabd.c      # 触控板独占抓取守护源码
    └── u2604_tp_proto.h            # 触控板桥协议头（与 mutter 补丁内副本逐字节同源）
```

## 1. 关于编译产物（重要）

**本仓库不提交任何 ELF 二进制**（仓库保持纯文本 / 源码 / 脚本 / 文档）。

| 守护进程 | 二进制来源 |
|---|---|
| `u2604-brightnessd` | 由 `persist/u2604-brightnessd.c` 编译（见 §4） |
| `u2604-touchpad-grabd` | 由 `persist/u2604-touchpad-grabd.c` 编译（见 §4） |
| `u2604-gpufreq-boostd` | 由 [`../../gpufreq-boost/u2604-gpufreq-boostd.c`](../../gpufreq-boost/u2604-gpufreq-boostd.c) 编译 |
| `u2604-mali-bridge` | **第三方二进制，不随模块分发**（`collegeming/xring-o3-droidspaces-package`，许可未声明）。需要热备 GPU 栈时自行放到 `/data/adb/u2604-mali-host/u2604-mali-bridge` |

开箱即用的预编译载荷在 **GitHub Release** 的
`u2604-host-oneclick-1.1.0.zip` 里（标准 KernelSU 模块 zip，含 3 个自编静态二进制，
**不含** `u2604-mali-bridge`）。只想用 PanVK 主力栈的话，宿主侧不需要 MaliBridge。

## 2. 安装

**方式 A — KernelSU 管理器（推荐）**

1. 下载 Release 里的 `u2604-host-oneclick-1.1.0.zip`；
2. KernelSU → 模块 → 从存储安装 → 选该 zip → 重启。

**方式 B — 源码 + 自行编译**

```bash
# 1) 按 §4 编译 3 个守护进程，放进 persist/
# 2) 打包成 KernelSU 模块 zip（根目录须有 module.prop / service.sh）
cd host/ksu-module/u2604_mali_host
zip -r -X /tmp/u2604-host-oneclick-1.1.0.zip \
    module.prop service.sh customize.sh sepolicy.rule persist/
# 3) 安装同上
```

`customize.sh` 会把 `persist/*` 复制到 `/data/adb/u2604-mali-host/`（持久化，
模块升级不丢载荷）并 `chmod 755`；`service.sh` 发现载荷缺失（手动安装场景）
时会从模块目录补种。

## 3. 五个守护进程与 `refresh-display.sh`

| 守护 | 作用 | socket / 状态文件（`/data/local/tmp/mb-sock-ubuntu2604/`） |
|---|---|---|
| `anland-sock-watch.sh` | 每次容器启停后把 `display_daemon.sock` 与 `<ctr>-display.sock` 两个别名重新指向当前 broker socket（以 `/proc/net/unix` 的 `LISTEN` 状态为准，陈旧 socket 文件不会被选中） | `anland-sock-watch.log` |
| `refresh-display.sh` | 刷新别名并确保 `com.anland.consumer` 已挂到当前 broker | — |
| `brightness-supervisor.sh` | Android 全局亮度桥（容器内 GNOME 滑块经 `/opt/mb-sock/brightness.sock` 读写） | `brightness.sock` |
| `touchpad-grab-supervisor.sh` | 磁吸键盘触控板 `EVIOCGRAB` 独占（**仅** 在容器 bridge 已连接 ∧ consumer 在前台 ∧ 屏幕亮 时抓取，否则立刻 `EVIOCREVOKE` 还给 HyperOS） | `touchpad.sock`、`touchpad-ctl.sock` |
| `gpufreq-boost-supervisor.sh` | XRING O1 GPU 频率按需升频（第 2 层：持有 `gpufreq-boost.lock` 原子锁目录、以 1/2/4/8/16/30 s 指数退避重启 `u2604-gpufreq-boostd` 子进程，子进程存活 ≥60 s 才重置退避） | `gpufreq-boost.status` |
| `gpufreq-boost-watchdog.sh` | 第 3 层守护：supervisor 自身被 SIGKILL / lmkd 回收 / cgroup 拆除时把它重新拉起。正常路径启动一次后阻塞在 `wait`，**零空闲开销**；检测到已有存活 supervisor 时进入 ATTACH 模式而不是再起一个（避免两层互相重启） | `gpufreq-boost-wd.pid`、`gpufreq-boost.stopping` |
| `supervisor.sh` | MaliBridge 热备栈（仅当 `u2604-mali-bridge` 存在时启动） | `mali.sock` |

**`refresh-display.sh` 的 `attached()` 判定（v1.1.0 修复）**

旧实现只问「broker socket 上是否有**任意** peer」，而容器自己的 `mutter-anland`
（producer）永远占着一条连接 —— 于是 consumer 已被 HyperOS「上滑清理」
force-stop 时，脚本仍判定「already attached」直接退出，**不重新拉起 presenter**。
结果是桌面没有 presenter、`u2604-touchpad-grabd` 因 `anland_fg==0` 拒绝抓取，
三指手势被 HyperOS 截走且**无法自愈**。

v1.1.0 的判定要求**同时**满足两条：

```sh
_cpids=$(pidof com.anland.consumer 2>/dev/null)
[ -n "$_cpids" ] || return 1                                  # consumer 进程存活
_n=$(awk -v p="$ASOCK" '$8==p && $6=="03" {n++} END{print n+0}' /proc/net/unix)
[ "$_n" -ge 2 ] || return 1                                  # broker 上 >=2 条 ESTABLISHED
```

（`mutter-anland` 单独只贡献 1 条，所以「≥2 条 ESTABLISHED」即代表 consumer 已挂上。
按 consumer 自身 fd inode 匹配**不可行**：AF_UNIX 连接的 client 端在
`/proc/net/unix` 里是无名的，不会带 `$ASOCK` 路径。）

## 4. 从源码编译守护进程

三个自编守护都是**静态链接**的 aarch64 单文件（宿主侧无依赖）：

```bash
# 需要 aarch64 交叉工具链：aarch64-linux-gnu-gcc
aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra \
    -o persist/u2604-brightnessd    persist/u2604-brightnessd.c -lm
aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra \
    -o persist/u2604-touchpad-grabd persist/u2604-touchpad-grabd.c
aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra \
    -o persist/u2604-gpufreq-boostd ../../gpufreq-boost/u2604-gpufreq-boostd.c
```

> 预编译二进制必须与目标设备的 glibc / 内核 ABI 兼容；用 Release zip 里的版本
> 最省事。`u2604-brightnessd.c` 用了 `-lm`（`round()`）。编译
> `u2604-touchpad-grabd.c` 需要 `persist/u2604_tp_proto.h`（已随仓库提供，
> 与 `container/mutter-anland/u2604-touchpad-bridge-client.patch` 内副本
> 逐字节同源，无需手工解补丁）；实测
> `aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra` 零 error、零 warning。

## 5. 设计约束

- **不使用 `pkill -f` / `killall`**：每个 supervisor 只对**自己启动的那个精确 PID** 发信号，
  且先用 `/proc/<pid>/cmdline` 复核进程名，防止 PID 复用后误杀。
- 全部守护 `echo $$ > /sys/fs/cgroup/cgroup.procs` 迁到**根 cgroup**，避免 adb 会话
  断开 / LMKD 内存压力时被回收。`oom_score_adj` 分两档（实测值）：
  **`gpufreq` 守护链（`gpufreq-boost-watchdog.sh`、`gpufreq-boost-supervisor.sh`
  及其 boostd 子进程）为 `-900`**（-1000 是内核保留值，不可写）；
  **其余守护（brightness、touchpad-grab、MaliBridge supervisor）为 `0`**。
- `anland-sock-watch.sh` **不向任何进程发信号**；别名用 `ln + mv`（`rename(2)`）原子替换，
  consumer 任何时刻看到的要么是旧目标要么是新目标，不会出现路径消失。
- 所有脚本通过 `sh -n` 与 `bash -n`。

## 6. 排错

| 症状 | 检查 | 处置 |
|---|---|---|
| 桌面无显示 / gnome-shell 反复 90 s 超时 | `cat /data/local/Droidspaces/Pids/ubuntu2604.asock`、`readlink /data/local/tmp/ubuntu2604-display.sock` | `sh /data/adb/u2604-mali-host/refresh-display.sh ubuntu2604` |
| 三指手势被 HyperOS 截走 | 宿主 `touchpad-grab status`（`grabbed=` / `anland_fg=`） | `anland_fg=0` 说明 consumer 不在前台 → 跑 `refresh-display.sh` 重新拉起 presenter |
| 亮度滑块不动 | `tail /data/local/tmp/mb-sock-ubuntu2604/brightnessd.log` | 确认容器内 `/opt/mb-sock/brightness.sock` 存在且 `srw-rw-rw-` |
| 守护没起来 | `ls -la /data/adb/u2604-mali-host/*.pid` | `sh /data/adb/modules/u2604_mali_host/service.sh`（幂等，可重复执行） |
| `mali.sock` 不存在 | `ls /data/adb/u2604-mali-host/u2604-mali-bridge` | 第三方二进制未放置 → 用 PanVK 主力栈即可，无需处理 |
