# `u2604_mali_host` — KernelSU 宿主一键模块（v1.2.0）

把 Droidspaces `ubuntu2604` 容器依赖的宿主常驻守护进程在开机时拉起来，
并维护 Anland 显示 socket 别名、presenter（`com.anland.consumer`）挂载状态、
T19/T19-FS 前台焦点与全屏门控、T15 磁吸键盘独占与按键分流、T22 息屏/后台功耗联动，
以及 g284 原生 USB 转串口驱动加载。
**纯用户态 + 原生 DLKM**：不改 `boot` / `init_boot`，不改系统 SELinux 策略（仅附带 2 条最小 `allow`），
仓库内不提交任何 `.ko` 或 ELF 二进制。

```
u2604_mali_host/
├── module.prop                 # KernelSU 模块元数据（v1.2.0 / versionCode=1200）
├── customize.sh                # 安装钩子：把 persist/ 载荷复制到 /data/adb/u2604-mali-host
├── service.sh                  # late_start：按 pidfile + /proc/<pid>/cmdline 守护拉起各 supervisor，并幂等加载 g284 原生 usbserial/ftdi_sio
├── sepolicy.rule               # 2 条最小 allow（Anland consumer 收 GPU sync_file fd）
├── install-host-mali.sh        # 可选：手工安装 MaliBridge 宿主侧（需自备第三方二进制）
└── persist/                    # 运行时载荷（模块升级不丢）
    ├── anland-sock-watch.sh        # Anland broker socket 别名自愈
    ├── refresh-display.sh          # 刷新别名 + 确保 consumer 已挂载（见 §3）
    ├── brightness-supervisor.sh    # u2604-brightnessd 守护
    ├── touchpad-grab-supervisor.sh # u2604-touchpad-grabd 守护（T19-FS 全屏独占）
    ├── kbd-grab-supervisor.sh      # u2604-kbd-grabd 守护（T15+T19 磁吸键盘独占）
    ├── u2604-powersave-watch.sh    # T22 息屏/后台空闲状态发布（powersave.state + poke FIFO）
    ├── gpufreq-boost-supervisor.sh # u2604-gpufreq-boostd 守护（第 2 层）
    ├── gpufreq-boost-watchdog.sh   # gpufreq-boost-supervisor.sh 的守护（第 3 层）
    ├── load-usb-serial.sh          # 可选 USB 转串口模块手动加载/卸载脚本（ch341/cp210x/pl2303）
    ├── supervisor.sh               # MaliBridge（可选热备 GPU 栈）守护
    ├── u2604-brightnessd.c         # 亮度 + 音量桥守护源码
    ├── u2604-touchpad-grabd.c      # 触控板 T19-FS 全屏独占抓取守护源码
    ├── u2604-kbd-grabd.c           # 磁吸键盘双 Collection 独占 + /dev/uinput HyperOS 回注守护源码
    ├── u2604_focus.h               # T19/T19-FS 焦点与窗口模式策略头（oom_score_adj + dumpsys 限流探测）
    ├── u2604_tp_proto.h            # 触控板桥协议头（与 mutter 补丁及 container/input-bridges/ 逐字节同源）
    ├── u2604_kbd_proto.h           # 键盘桥协议头（与 container/input-bridges/ 同步）
    ├── u2604_kbd_map.h             # T15 裸功能键 / Fn+F1..F12 路由与 HyperOS uinput 白名单表
    ├── u2604-focus-test.c          # u2604_focus.h 单元测试套件（338 checks）
    └── u2604-kbd-uinput-test.c     # 键盘 uinput 白名单一致性测试（35 checks）
```

## 1. 关于编译产物与内核模块（重要）

**本仓库不提交任何 ELF 二进制或 `.ko` 内核模块**（仓库保持纯文本 / 源码 / 脚本 / 文档）。

| 产物 | 源码位置 |
|---|---|
| `u2604-brightnessd` | 由 `persist/u2604-brightnessd.c` 编译（见 §4） |
| `u2604-touchpad-grabd` | 由 `persist/u2604-touchpad-grabd.c` 编译（见 §4） |
| `u2604-kbd-grabd` | 由 `persist/u2604-kbd-grabd.c` 编译（见 §4） |
| `u2604-gpufreq-boostd` | 由 [`../../gpufreq-boost/u2604-gpufreq-boostd.c`](../../gpufreq-boost/u2604-gpufreq-boostd.c) 编译 |
| `ko/{ch341,cp210x,pl2303}.ko`（可选） | **不随源码仓库提交**；基于 Linux 6.18.21 GKI GPL-2.0 源码通过容器内 `container/kbuild-tools/` 现编，安装到 `/data/adb/u2604-mali-host/ko/` 后由 `load-usb-serial.sh` 手动加载 |
| `u2604-mali-bridge`（可选热备） | **第三方二进制，不随模块分发**（`collegeming/xring-o3-droidspaces-package`，许可未声明）。需要热备 GPU 栈时自行放到 `/data/adb/u2604-mali-host/u2604-mali-bridge` |

开箱即用的预编译载荷在 **GitHub Release** 的
`u2604-host-oneclick-1.2.0.zip` 里（标准 KernelSU 模块 zip，含 4 个自编静态二进制以及为 `6.18.21-android17-5-g284297031c53-abogki553682993-4k` 编译的 GPL-2.0 `ko/{ch341,cp210x,pl2303}.ko`，
**不含** `u2604-mali-bridge`）。只想用 PanVK 主力栈的话，宿主侧不需要 MaliBridge。

## 2. 安装

**方式 A — KernelSU 管理器（推荐）**

1. 下载 Release 里的 `u2604-host-oneclick-1.2.0.zip`；
2. KernelSU → 模块 → 从存储安装 → 选该 zip → 重启。

**方式 B — 源码 + 自行编译**

```bash
# 1) 按 §4 编译 4 个守护进程放进 persist/（可选再按 container/kbuild-tools/ 编译 persist/ko/*.ko）
# 2) 打包成 KernelSU 模块 zip（根目录须有 module.prop / service.sh）
cd host/ksu-module/u2604_mali_host
zip -r -X /tmp/u2604-host-oneclick-1.2.0.zip \
    module.prop service.sh customize.sh sepolicy.rule persist/
# 3) 安装同上
```

`customize.sh` 会把 `persist/*` 复制到 `/data/adb/u2604-mali-host/`（持久化，
模块升级不丢载荷）并设置权限；`service.sh` 发现载荷缺失（手动安装场景）
时会从模块目录补种。

## 3. 宿主守护进程与核心机制

| 组件 | 作用 | socket / 状态文件（`/data/local/tmp/mb-sock-ubuntu2604/`） |
|---|---|---|
| `anland-sock-watch.sh` | 每次容器启停后把 `display_daemon.sock` 与 `<ctr>-display.sock` 两个别名重新指向当前 broker socket（以 `/proc/net/unix` 的 `LISTEN` 状态为准） | `anland-sock-watch.log` |
| `refresh-display.sh` | 刷新别名并确保 `com.anland.consumer` 已挂到当前 broker | — |
| `brightness-supervisor.sh` | Android 全局亮度与 `STREAM_MUSIC` 音量桥（容器经 `/opt/mb-sock/brightness.sock` 读写） | `brightness.sock` |
| `touchpad-grab-supervisor.sh` | 磁吸键盘触控板 `EVIOCGRAB` 独占（**T19-FS**：仅在容器 bridge 已连接 ∧ 屏幕亮 ∧ `com.anland.consumer` 真正**全屏**获焦时抓取；小窗/自由窗口下绝不抓取，防止指针被锁死；否则立即 `EVIOCREVOKE` 还给 HyperOS） | `touchpad.sock`、`touchpad-ctl.sock` |
| `kbd-grab-supervisor.sh` | 磁吸键盘双 HID collection（`Xiaomi Keyboard` + `Xiaomi Consumer`）独占与 `/dev/uinput` 回注（**T15+T19**：全屏或小窗获焦时均可抓取；容器 bridge 将 5 个系统快捷键 F1/F2/F3/F5/F6 经 `HOST_KEY` 交由本守护注入 uinput 还给 HyperOS，其余键与 `Fn+F1..F12` 送入容器） | `kbd.sock`、`kbd-ctl.sock` |
| `u2604-powersave-watch.sh` | **T22** 息屏/后台空闲 watcher：每秒读取背光节点与 `oom_score_adj`，原子发布 `powersave.state` 并经 `powersave.poke` FIFO 通知容器内 `u2604-powersave-agent` | `powersave.state`、`powersave.poke` |
| `gpufreq-boost-supervisor.sh` | XRING O1 GPU 频率按需升频（第 2 层：持有 `gpufreq-boost.lock` 原子锁目录、指数退避重启 `u2604-gpufreq-boostd`） | `gpufreq-boost.status` |
| `gpufreq-boost-watchdog.sh` | 第 3 层守护：supervisor 自身被 SIGKILL / lmkd 回收时将其拉起（零空闲开销） | `gpufreq-boost-wd.pid`、`gpufreq-boost.stopping` |
| `load-usb-serial.sh` | 手动加载/卸载 `/data/adb/u2604-mali-host/ko/{ch341,cp210x,pl2303}.ko`（仅限匹配的 g284 内核）；`service.sh` 启动时仅幂等加载 `/system_dlkm/flatten/lib/modules/{usbserial,ftdi_sio}.ko` | — |
| `supervisor.sh` | MaliBridge 热备栈（仅当用户自备 `u2604-mali-bridge` 存在时启动） | `mali.sock` |

**`refresh-display.sh` 的 `attached()` 判定**

`attached()` 要求**同时**满足两条：

```sh
_cpids=$(pidof com.anland.consumer 2>/dev/null)
[ -n "$_cpids" ] || return 1                                  # consumer 进程存活
_n=$(awk -v p="$ASOCK" '$8==p && $6=="03" {n++} END{print n+0}' /proc/net/unix)
[ "$_n" -ge 2 ] || return 1                                  # broker 上 >=2 条 ESTABLISHED
```

（`mutter-anland` 单独只贡献 1 条，所以「≥2 条 ESTABLISHED」即代表 consumer 已挂上。）

## 4. 从源码编译守护进程与运行单元测试

四个自编守护都是**静态链接**的 aarch64 单文件（宿主侧无外部动态库依赖）：

```bash
# 在 host/ksu-module/u2604_mali_host/ 目录下执行（需要 aarch64-linux-gnu-gcc）：
aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra -Werror \
    -o persist/u2604-brightnessd    persist/u2604-brightnessd.c -lm

aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra -Werror \
    -o persist/u2604-gpufreq-boostd ../../gpufreq-boost/u2604-gpufreq-boostd.c

aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra -Werror \
    -o persist/u2604-touchpad-grabd persist/u2604-touchpad-grabd.c

aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra -Werror \
    -o persist/u2604-kbd-grabd      persist/u2604-kbd-grabd.c
```

依赖头文件说明（均已随 `persist/` 提供）：
- `u2604-brightnessd.c` 使用 `-lm`（`round()`）。
- `u2604-touchpad-grabd.c` 依赖 `persist/u2604_tp_proto.h` 与 `persist/u2604_focus.h`。
- `u2604-kbd-grabd.c` 依赖 `persist/u2604_kbd_proto.h`、`persist/u2604_kbd_map.h` 与 `persist/u2604_focus.h`。

**PC 端单元测试（无需连接设备或 root）**：

```bash
# T19 / T19-FS 焦点与全屏策略单元测试（338/338 PASS）：
gcc -O2 -Wall -Wextra -Werror -o /tmp/u2604-focus-test persist/u2604-focus-test.c
/tmp/u2604-focus-test

# T15 HyperOS uinput 白名单表单元测试（35/35 PASS）：
gcc -O2 -Wall -Wextra -Werror -o /tmp/u2604-kbd-uinput-test persist/u2604-kbd-uinput-test.c
/tmp/u2604-kbd-uinput-test --table-only
```

## 5. 设计约束

- **不使用 `pkill -f` / `killall`**：每个 supervisor 只对**自己启动的那个精确 PID** 发信号，
  且先用 `/proc/<pid>/cmdline` 复核进程名，防止 PID 复用后误杀。
- **不使用 `reboot` / `svc power reboot` / `ctl.restart`**：所有脚本与模块加载均幂等就地生效。
- 全部守护 `echo $$ > /sys/fs/cgroup/cgroup.procs` 迁到**根 cgroup**，避免 adb 会话
  断开 / LMKD 内存压力时被回收。`oom_score_adj` 分两档：
  `gpufreq` 守护链为 `-900`；其余守护（brightness、touchpad-grab、kbd-grab、powersave-watch、MaliBridge supervisor）为 `0`。
- `anland-sock-watch.sh` **不向任何进程发信号**；别名用 `ln + mv`（`rename(2)`）原子替换。
- 所有脚本通过 `sh -n` 与 `shellcheck -S warning`。

## 6. 排错

| 症状 | 检查 | 处置 |
|---|---|---|
| 桌面无显示 / gnome-shell 反复 90 s 超时 | `cat /data/local/Droidspaces/Pids/ubuntu2604.asock`、`readlink /data/local/tmp/ubuntu2604-display.sock` | `sh /data/adb/u2604-mali-host/refresh-display.sh ubuntu2604` |
| 三指手势被 HyperOS 截走 | 容器内 `touchpad-grab status`（`grabbed=` / `anland_fg=` / `focus_mode=`） | 确认 Anland 处于**全屏**（非小窗）；若 `anland_fg=0` 跑 `refresh-display.sh` |
| 磁吸键盘不响应或快捷键失效 | 容器内 `kbd-grab status`、`systemctl --user status u2604-kbd-bridge` | 确认 `u2604-kbd-grabd` 与用户级 `u2604-kbd-bridge.service` 均在线 |
| 亮度/音量滑块不动 | `tail /data/local/tmp/mb-sock-ubuntu2604/brightnessd.log` | 确认容器内 `/opt/mb-sock/brightness.sock` 存在且 `srw-rw-rw-` |
| 守护没起来 | `ls -la /data/adb/u2604-mali-host/*.pid` | `sh /data/adb/modules/u2604_mali_host/service.sh`（幂等，可重复执行） |
| USB 转串口未加载 | `sh /data/adb/u2604-mali-host/load-usb-serial.sh status` | `sh /data/adb/u2604-mali-host/load-usb-serial.sh load`（需对应内核的 `ko/*.ko`） |
