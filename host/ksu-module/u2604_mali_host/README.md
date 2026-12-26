# `u2604_mali_host` — KernelSU 宿主一键模块（v1.2.5）

把 Droidspaces `ubuntu2604` 容器依赖的宿主常驻守护进程按容器生命周期启停，
并维护 Anland 显示 socket 别名、presenter（`com.anland.consumer`）挂载状态、
T19/T19-FS 前台焦点与全屏门控、T15 磁吸键盘独占与按键分流、T22 息屏/后台功耗联动，
以及 g284 原生 USB 转串口驱动加载。
**纯用户态 + 原生 DLKM**：不改 `boot` / `init_boot`，不改系统 SELinux 策略（仅附带 3 条最小 `allow`），
仓库内不提交任何 `.ko` 或 ELF 二进制。

```
u2604_mali_host/
├── module.prop                 # KernelSU 模块元数据（v1.2.5 / versionCode=1250）
├── customize.sh                # 安装钩子：把 persist/ 载荷复制到 /data/adb/u2604-mali-host
├── service.sh                  # late_start：默认只拉起容器生命周期门控 u2604-host-gate.sh（+ 幂等加载 g284 原生 usbserial/ftdi_sio）；存在 always-on 哨兵时回退旧版全量常驻
├── post-fs-data.sh             # 0755：所有模块策略加载后重放 u2604_mali_host/sepolicy.rule（消除 KSU 规则顺序导致的 Anland fence 黑闪）
├── sepolicy.rule               # 3 条最小 allow（Anland consumer 收 GPU sync_file fd + system_server 读 vendor_default_prop）
├── system.prop                 # vendor.display.support_builtin_high_fps_when_pluggable_connected=1（外接屏时内置屏仍可 120Hz）
├── persist/                    # 运行时载荷（模块升级不丢）
│   ├── anland-sock-watch.sh        # Anland broker socket 别名自愈（零 fork builtin 探测）
│   ├── u2604-host-gate.sh          # 容器生命周期门控：ubuntu2604 停止时停掉全部宿主守护，启动时按序拉起（零 fork builtin 探测）
│   ├── u2604-vpn-sync.sh           # 零空转事件驱动 VPN → Droidspaces NAT 路由同步（FIFO + ip monitor，pref 6098）
│   ├── refresh-display.sh          # 刷新别名 + 确保 consumer 已挂载（见 §3）
│   ├── brightness-supervisor.sh    # u2604-brightnessd 守护
│   ├── touchpad-grab-supervisor.sh # u2604-touchpad-grabd 守护（T19-FS 全屏独占）
│   ├── kbd-grab-supervisor.sh      # u2604-kbd-grabd 守护（T15+T19 磁吸键盘独占）
│   ├── u2604-powersave-watch.sh    # T22 息屏/后台空闲状态发布 + 亮屏 Anland 前台 120Hz 自动锁定 + T57 前台 top-app 调度与 Mali 优先进程
│   ├── u2604-sched-tune.sh         # XRING O1 前台 CPU 调度档（默认 perf，两段温控降档，后台/熄屏/停容器精确还原，sched-profile/no-sched-tune）
│   ├── u2604-fps-lock.sh           # 可逆 SurfaceFlinger 1035 内置屏刷新率锁定/解锁（lock/unlock/status）
│   ├── gpufreq-boost-supervisor.sh # u2604-gpufreq-boostd 守护（第 2 层）
│   ├── gpufreq-boost-watchdog.sh   # gpufreq-boost-supervisor.sh 的守护（第 3 层）
│   ├── load-usb-serial.sh          # 可选 USB 转串口模块手动加载/卸载脚本（ch341/cp210x/pl2303）
│   ├── u2604-v760-host-preflight.sh # 只读宿主预检（Droidspaces v7.4.0 / v7.6.0 兼容）
│   ├── u2604-brightnessd.c         # 亮度 + 音量桥守护源码（poll(-1) 零空转）
│   ├── u2604-touchpad-grabd.c      # 触控板 T19-FS 全屏独占抓取 + 私有探针 fd 中性态门控 + 3-finger 原始 MT 帧采集守护源码
│   ├── u2604-kbd-grabd.c           # 磁吸键盘双 Collection 独占 + /dev/uinput HyperOS 回注 + /dev/nanodev0 物理 Caps Lock LED 与双向继承源码
│   ├── u2604_focus.h               # T19/T19-FS 焦点与窗口模式策略头（oom_score_adj + dumpsys 限流探测）
│   ├── u2604_tp_proto.h            # 触控板桥协议头（与 mutter 补丁及 container/input-bridges/ 逐字节同源）
│   ├── u2604_tp_{raw,mt,3fg,xlate}.h # 3-finger 原始 MT 解析 / EVIOCGMTSLOTS 采样 / 手势状态机 / 单位换算头（与 container/input-bridges/ 同源）
│   ├── u2604_kbd_proto.h           # 键盘桥协议头（与 container/input-bridges/ 同步）
│   ├── u2604_kbd_map.h             # T15 裸功能键 / Fn+F1..F12 路由与 HyperOS uinput 白名单表
│   ├── u2604-focus-test.c          # u2604_focus.h 单元测试套件（338 checks）
│   └── u2604-kbd-uinput-test.c     # 键盘 uinput 白名单一致性测试（35 checks）
└── tests/                      # T34 PC 侧单元 / 集成测试（见 §4）
    ├── daemon-idle-unit.c          # kbd / touchpad 空转策略单测（各 20 checks）
    ├── gate-verify.sh              # 生命周期门控 + 假守护集成测试：含多容器 VPN 跟随 / 随机后缀 pidfile 回归 / 停容器还原调度档（35 checks）
    ├── sched-tune-unit.sh          # XRING O1 前台调度档离线单测：perf/balanced/温控降档/cooldown/哨兵/崩溃恢复/零写入/WALT 写序（403 checks）
    ├── vpn-sync-unit.sh            # VPN 路由同步离线单测：拆分前缀 / 切表 / 清理 / wlan0 误判回归 / FIFO 事件循环（56 checks）
    ├── u2604-kbd-led-unit.c        # Caps Lock LED / Nanosic /dev/nanodev0 单测（104 checks）
    ├── u2604-kbd-caps-sync-unit.c  # HyperOS↔Ubuntu Caps Lock 双向继承单测（87 checks）
    ├── powersave-idle-verify.sh    # 息屏 / Anland 缺失 pidof 限频测试（5 checks）
    ├── idle-runtime-verify.sh      # 真实守护运行时 / strace 窗口验证
    └── t19-daemon-itest-with-client.sh # 真实守护 + bridge client T19 语义回归（88 checks）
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

开箱即用的预编译载荷在 **GitHub Release** 的
`u2604-host-oneclick-1.2.5.zip` 里（标准 KernelSU 模块 zip，含 4 个自编静态二进制以及为 `6.18.21-android17-5-g284297031c53-abogki553682993-4k` 编译的 GPL-2.0 `ko/{ch341,cp210x,pl2303}.ko`）。

## 2. 安装

**方式 A — KernelSU 管理器（推荐）**

1. 下载 Release 里的 `u2604-host-oneclick-1.2.5.zip`；
2. KernelSU → 模块 → 从存储安装 → 选该 zip → 重启。

**方式 B — 源码 + 自行编译**

```bash
# 1) 按 §4 编译 4 个守护进程放进 persist/（可选再按 container/kbuild-tools/ 编译 persist/ko/*.ko）
# 2) 打包成 KernelSU 模块 zip（根目录须有 module.prop / service.sh）
cd host/ksu-module/u2604_mali_host
zip -r -X /tmp/u2604-host-oneclick-1.2.5.zip \
    module.prop service.sh customize.sh post-fs-data.sh sepolicy.rule system.prop persist/
# 3) 安装同上
```

`customize.sh` 会把 `persist/*` 复制到 `/data/adb/u2604-mali-host/`（持久化，
模块升级不丢载荷）并设置权限，同时显式把根目录 `post-fs-data.sh` 设为 0755；
`service.sh` 发现载荷缺失（手动安装场景）时会从模块目录补种。

## 3. 宿主守护进程与核心机制

| 组件 | 作用 | socket / 状态文件（`/data/local/tmp/mb-sock-ubuntu2604/`） |
|---|---|---|
| `u2604-host-gate.sh` | **默认常驻门控**：每 3 s 用纯 builtin 检查 `/data/local/Droidspaces/Pids/ubuntu2604.pid` + `/proc/<pid>`；容器未运行时按精确 pidfile+cmdline 停止全部宿主守护（零 uinput 残留），容器启动 ≤3 s 内按序拉起全部守护；`always-on` 哨兵存在时 `service.sh` 回退旧版全量常驻 | `host-gate.log` |
| `u2604-vpn-sync.sh` | 事件驱动 VPN 路由同步：`ip monitor link rule` 经私有 FIFO 阻塞等待（空闲 0 唤醒），仅当 `tun*`/`wg*`/`tailscale*`/`ds-br0`/`Deleted`/`lookup`/`6098`/`6100` 事件出现时才重新解析 VPN 表并幂等维护 `pref 6098` IPv4/IPv6 策略规则（IPv6 仅当 VPN 表有路由时添加）；**对任意运行中的 Droidspaces 容器（`ubuntu2604`、`test` 等 `<name>.pid` 存活即生效）自动启动**；全部容器停止后由门控停止并 `--cleanup` 清空规则；`no-vpn-sync` 哨兵关闭 | `vpn-sync.log`、`vpn-sync.fifo` |
| `anland-sock-watch.sh` | 每次容器启停后把 `display_daemon.sock` 与 `<ctr>-display.sock` 两个别名重新指向当前 broker socket（以 `/proc/net/unix` 的 `LISTEN` 状态为准） | `anland-sock-watch.log` |
| `refresh-display.sh` | 刷新别名并确保 `com.anland.consumer` 已挂到当前 broker | — |
| `brightness-supervisor.sh` | Android 全局亮度与 `STREAM_MUSIC` 音量桥（容器经 `/opt/mb-sock/brightness.sock` 读写） | `brightness.sock` |
| `touchpad-grab-supervisor.sh` | 磁吸键盘触控板 `EVIOCGRAB` 独占（**T19-FS**：仅在容器 bridge 已连接 ∧ 屏幕亮 ∧ `com.anland.consumer` 真正**全屏**获焦时抓取；小窗/自由窗口下绝不抓取，防止指针被锁死；否则立即 `EVIOCREVOKE` 还给 HyperOS） | `touchpad.sock`、`touchpad-ctl.sock` |
| `kbd-grab-supervisor.sh` | 磁吸键盘双 HID collection（`Xiaomi Keyboard` + `Xiaomi Consumer`）独占与 `/dev/uinput` 回注（**T15+T19**：全屏或小窗获焦时均可抓取；容器 bridge 将 5 个系统快捷键 F1/F2/F3/F5/F6 经 `HOST_KEY` 交由本守护注入 uinput 还给 HyperOS，其余键与 `Fn+F1..F12` 送入容器） | `kbd.sock`、`kbd-ctl.sock` |
| `post-fs-data.sh` | KSU 后置钩子：在所有模块 `sepolicy.rule` 加载完成后重放本模块规则，保证 `allow untrusted_app_34 droidspacesd fd use` 稳定生效（Anland `sync_file` fence 不被拒） | — |
| `u2604-powersave-watch.sh` | **T22** 息屏/后台空闲 watcher：每秒读取背光节点与 `oom_score_adj`，原子发布 `powersave.state` 并经 `powersave.poke` FIFO 通知容器内 `u2604-powersave-agent`；亮屏且 Anland 前台时调用 `u2604-fps-lock.sh lock 120`，切后台/熄屏/停止立即解锁（可用 `no-fps-lock` 哨兵关闭） | `powersave.state`、`powersave.poke` |
| `u2604-sched-tune.sh` | **XRING O1 前台 CPU 调度档**（一次性脚本，0 常驻进程）：亮屏且 `com.anland.consumer` 前台时默认 `perf`（解冻 CPU8/9、`uclamp.min=50.00`、hispeed/WALT 调优），温控二级保护自动降到 `balanced` 或进入 `cooldown` 并恢复原厂；后台/熄屏/停止容器精确还原首次保存的原值。`sched-profile`（`perf`/`balanced`/`off`，缺省 `perf`）、`no-sched-tune` 哨兵 | `run/sched-orig.state`、`run/sched-tier.state`、`run/sched-applied.state`、`sched-profile` |
| `u2604-fps-lock.sh` | 可逆锁定内置屏刷新率（默认 120Hz）/解锁/状态查询；只使用 SurfaceFlinger 事务 1035 与临时非持久化 `cmd display` 请求 | — |
| `gpufreq-boost-supervisor.sh` | XRING O1 GPU 频率按需升频（第 2 层：持有 `gpufreq-boost.lock` 原子锁目录、指数退避重启 `u2604-gpufreq-boostd`） | `gpufreq-boost.status` |
| `gpufreq-boost-watchdog.sh` | 第 3 层守护：supervisor 自身被 SIGKILL / lmkd 回收时将其拉起（零空闲开销） | `gpufreq-boost-wd.pid`、`gpufreq-boost.stopping` |
| `load-usb-serial.sh` | 手动加载/卸载 `/data/adb/u2604-mali-host/ko/{ch341,cp210x,pl2303}.ko`（仅限匹配的 g284 内核）；`service.sh` 启动时仅幂等加载 `/system_dlkm/flatten/lib/modules/{usbserial,ftdi_sio}.ko` | — |
| `u2604-v760-host-preflight.sh` | 只读预检：Droidspaces v7.4.0 / v7.6.0 后端、内核能力、`container.config`、`rootfs.img` 挂载状态 | — |

**按容器生命周期启停（默认）**：`service.sh` 只启动 `u2604-host-gate.sh`。容器未运行时宿主侧只有门控本身，
0 个键鼠/亮度/升频/功耗/socket 守护、0 个 `u2604-kbd-hyperos` uinput 残留；`ubuntu2604` 启动后门控在 ≤3 s 内
按序拉起桌面守护（复用各 supervisor 的 pidfile + cmdline 幂等护栏）。事件驱动的 `u2604-vpn-sync.sh`
**不限于 `ubuntu2604`**：门控会在任意 Droidspaces 容器（如 `ubuntu2604`、`test` 等，对应
`/data/local/Droidspaces/Pids/<name>.pid` 存活或 `/mnt/Droidspaces/<name>/proc/1` 存在）运行时自动启动它，
仅当全部容器停止并确认 2 个轮询周期后才停止该守护并清理 `pref 6098` 规则（此时回到 0 进程 / 0 唤醒）。
桌面守护仍只跟随 `ubuntu2604`。
如需旧版“开机即全量常驻”，创建 `/data/adb/u2604-mali-host/always-on` 即可（无需改脚本）；
如需关闭 VPN 路由同步（不创建任何 `pref 6098` 规则），创建
`/data/adb/u2604-mali-host/no-vpn-sync` 哨兵即可（门控将不再拉起该守护）。

**XRING O1 前台 CPU 调度优化（`u2604-sched-tune.sh`，默认 `perf` 常驻）**

- 触发时机：`u2604-powersave-watch.sh` 在亮屏且 `com.anland.consumer` 前台时调用 `--eval`（进入前台立即执行，稳态约每 5 秒复评一次）；切后台、熄屏、watcher 退出时立即 `--restore`。容器停止时 `u2604-host-gate.sh` 也会无条件调用 `--restore`（即使 watcher 被 SIGKILL 也能回到原厂值）。
- 默认档位为 `perf`：`cpu8/core_ctl/enable=0`（解冻 CPU8/CPU9）、`top-app/cpu.uclamp.min=50.00`（百分比格式）、`policy{2,4,8}/xres/hispeed_freq=1536000/2544000/2793600`（写入前按各自 `scaling_max_freq` 截断）、WALT `sched_upmigrate=75 75 75` / `sched_downmigrate=65 65 65` / `sched_boost=1` / `sched_walt_rotate_big_tasks=1` / `sched_min_task_util_for_{boost,uclamp}=35`。
- 两段温控：`shell≥45°C`、`board≥43°C` 或 `soc≥86°C` 时 `perf` 平滑降到 `balanced`（`uclamp.min=25.00`、`sched_boost=0`、WALT `85/75`、`policy8=2400000`、`policy4` 保留 ≥1728000 的原值；回 `perf` 需同时满足 `shell<42°C`、`board<40°C`、`soc<80°C`）。`shell≥49°C`、`board≥47°C`、`soc≥92°C`、`battery≥41.0°C` 或 `gpufreq-boost.status` 出现 `thermal_guard=1`/`THERMAL_COOLDOWN` 时立即恢复原厂并进入 `cooldown`（恢复需 `shell<43°C`、`board<41°C`、`soc<86°C`、`battery<40.0°C` 且无热保护）。温度节点按 `thermal_zone*/type` 动态解析，只读不写；缺失/不可读时自动跳过。
- 精确还原：首次写入前将每个节点的原始值原子保存到 `run/sched-orig.state`（0600，之后绝不覆盖）；`--restore` 逐项写回并删除 `sched-orig.state`/`sched-applied.state`，档位归 `off`。幂等：档位未变且写入值仍匹配时 0 次 sysfs 写入。
- 控制：`sh /data/adb/u2604-mali-host/u2604-sched-tune.sh --profile balanced|perf|off` 持久化档位（缺省 `perf`），`--status` 查看当前档位/温度/节点值；创建 `/data/adb/u2604-mali-host/no-sched-tune` 哨兵可强制 `off` 并立即还原。绝不写 `thermal_message/*`、`gpufreq`/`ddr_devfreq`/`l3_devfreq` 或 `/system`/`/vendor`/`/odm`。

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
- `u2604-touchpad-grabd.c` 依赖 `persist/u2604_tp_proto.h`、`persist/u2604_tp_mt.h` 与 `persist/u2604_focus.h`。
- `u2604-kbd-grabd.c` 依赖 `persist/u2604_kbd_proto.h`、`persist/u2604_kbd_map.h` 与 `persist/u2604_focus.h`。

**PC 端单元测试（全部在临时目录编译，不修改仓库，无需连接设备或 root）**：

```bash
# T19 / T19-FS 焦点与全屏策略单元测试（338/338 PASS）：
gcc -O2 -Wall -Wextra -Werror -o /tmp/u2604-focus-test persist/u2604-focus-test.c
/tmp/u2604-focus-test

# T15 HyperOS uinput 白名单表单元测试（35/35 PASS）：
gcc -O2 -Wall -Wextra -Werror -o /tmp/u2604-kbd-uinput-test persist/u2604-kbd-uinput-test.c
/tmp/u2604-kbd-uinput-test --table-only

# T34 空转策略单测（kbd / touchpad 各 20/20 PASS）：
gcc -O2 -Wall -Wextra -Werror -o /tmp/kbd-idle-unit tests/daemon-idle-unit.c
gcc -O2 -Wall -Wextra -Werror -DTEST_TP -o /tmp/tp-idle-unit tests/daemon-idle-unit.c
/tmp/kbd-idle-unit && /tmp/tp-idle-unit

# Caps Lock 物理 LED（Nanosic /dev/nanodev0）与双向继承单测（104/104、87/87 PASS）：
gcc -O2 -Wall -Wextra -Werror -o /tmp/kbd-led-unit tests/u2604-kbd-led-unit.c
/tmp/kbd-led-unit
gcc -O2 -Wall -Wextra -Werror -o /tmp/kbd-caps-sync-unit tests/u2604-kbd-caps-sync-unit.c
/tmp/kbd-caps-sync-unit

# T34 门控 / 息屏限频离线集成测试：
sh tests/gate-verify.sh            # 35/35
sh tests/powersave-idle-verify.sh  # 5/5
sh tests/vpn-sync-unit.sh          # 56/56
sh tests/sched-tune-unit.sh        # 403/403
```

`tests/idle-runtime-verify.sh` 与 `tests/t19-daemon-itest-with-client.sh` 需要先在
`/tmp` 下编译 x86_64 守护二进制（`u2604-{kbd,touchpad}-grabd`、
`u2604-{brightnessd,gpufreq-boostd}`），再通过 `BIN_DIR=/tmp/<dir>` 指定路径运行。

## 5. 设计约束

- **不使用按进程名批量查杀**：每个 supervisor 只对**自己启动的那个精确 PID** 发信号，
  且先用 `/proc/<pid>/cmdline` 复核进程名，防止 PID 复用后误杀。
- **不写系统重启指令**：所有脚本与模块加载均幂等就地生效。
- 全部守护 `echo $$ > /sys/fs/cgroup/cgroup.procs` 迁到**根 cgroup**，避免 adb 会话
  断开 / LMKD 内存压力时被回收。`oom_score_adj` 分两档：
  `gpufreq` 守护链为 `-900`；其余守护（brightness、touchpad-grab、kbd-grab、powersave-watch）为 `0`。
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
| 只想恢复旧版常驻 | `ls /data/adb/u2604-mali-host/always-on` | 需要常驻时创建该哨兵并重跑 `service.sh`；删除哨兵再重跑即回到门控 |
| 容器流量不走 VPN（直连 `wlan0`） | `sh /data/adb/u2604-mali-host/u2604-vpn-sync.sh --status` | 确认 `iface`/`table` 非 `none`、`v4_pref_rule` 指向 VPN 表；删除 `no-vpn-sync` 哨兵后重跑 `--once` |
| USB 转串口未加载 | `sh /data/adb/u2604-mali-host/load-usb-serial.sh status` | `sh /data/adb/u2604-mali-host/load-usb-serial.sh load`（需对应内核的 `ko/*.ko`） |
