# `mutter-anland` — Anland 后端 + u2604 补丁集（干净源码补丁与重建脚本）

本目录只包含**纯文本源码补丁与脚本**，不含任何 `.deb` / `.tar.*` / `.so` / 日志 /
截图。所有二进制产物（`libmutter-18.so.0.0.0`、`mutter-anland` deb）请在容器内
按下面的流程现编现装。

## 一、基线与归属

| 层 | 来源 | 许可 |
|---|---|---|
| `mutter 50.1-0ubuntu2.5` 源码 | Ubuntu archive（`ports.ubuntu.com`） | GPL-2.0-or-later |
| `mutter.patch`（27 文件，Anland 选项/symbols/后端胶水） | [`SuperTurtleDev/anland`](https://github.com/SuperTurtleDev/anland) `producers/gnome/Ubuntu2604_v5/` | GPL-3.0 |
| `anland_backend/mutter` overlay（`backends/anland/**` + `libdisplay_producer`） | 同上 | GPL-3.0 |
| `u2604-*.patch`（本目录 9 个） | 本仓库 | GPL-2.0-or-later |

Anland 后端本身来自上游 `SuperTurtleDev/anland`，本仓库**不复制**其源码，只在
`prepare-source.sh` 里从上游 clone 并叠加 overlay。

## 二、九个 u2604 补丁（按此顺序应用）

| # | 补丁 | 落地文件 | 作用 |
|---|---|---|---|
| 1 | `u2604-anland-scroll-invert.patch` | `src/backends/anland/meta-anland-input.c` | `anland_env_flag_enabled()` + `ANLAND_INVERT_HSCROLL` / `ANLAND_INVERT_VSCROLL`，同时翻转 `value` 与 `discrete`，修复双指水平滚动反向 |
| 2 | `u2604-touchpad-seat-wrappers.patch` | `src/backends/native/meta-seat-impl.{c,h}`、`src/backends/native/meta-input-settings-native.c` | 导出 `meta_seat_impl_notify_touchpad_{swipe,pinch,hold}_in_impl()` 三个包装（`NULL` 设备回落虚拟 source pointer），并给 7 处 `libinput_device_config_*()` 加 `NULL` 守卫（虚拟设备无 libinput 句柄） |
| 3 | `u2604-touchpad-bridge-client.patch` | `src/backends/anland/meta-anland-input.c`、新增 `src/backends/anland/u2604_tp_proto.h` | 非阻塞 `AF_UNIX`/`SOCK_STREAM` 客户端连 `/run/u2604-touchpad-mutter.sock`；32 条残余缓冲整帧对齐；`ev->time_us` ±2s 守卫时间戳保真（保住 125Hz 帧间隔，SwipeTracker 速度/惯性才不塌）；`TP_EV_RELEASE_ALL` 直调 `release_all_touchpad_state()`；虚拟 touchpad 设备 + `device-added` 回调 |
| 4 | `u2604-anland-ondemand-present.patch` | `src/backends/meta-stage-impl.c`、`src/backends/anland/meta-backend-anland.c` | 按需呈帧 `ANLAND_ON_DEMAND_PRESENT`（默认开，`0` 一键回退）、空闲保活 `ANLAND_IDLE_KEEPALIVE_MS=2000`（100–3500 钳位，低于 consumer 5s 断连超时）、`anland-rotating-target` 局部重绘升级全屏、**v2 的 2 帧 8ms 尾随释放**（`trailing_release_ticks=2`） |
| 5 | `u2604-kbd-bridge-client.patch` | `src/backends/anland/meta-anland-input.c`、新增 `src/backends/anland/u2604_kbd_proto.h` / `u2604_kbd_map.h` / `u2604_kbd_remap.h` / `u2604_kbd_state.h` | 非阻塞 `AF_UNIX`/`SOCK_STREAM` 客户端连 `$XDG_RUNTIME_DIR/u2604-kbd-mutter.sock`（回落 `/run/u2604-kbd-mutter.sock`）；64 条残余缓冲整帧对齐；在独立虚拟键盘设备上注入按键（与 text-input 路径的按下计数隔离，`KBD_EV_RELEASE_ALL` 只释放本通道按下的键）；`ANLAND_DISABLE_KBD_BRIDGE` 可一键禁用；2s 自动重连 |
| 6 | `u2604-anland-freeze-hardening.patch` | `src/backends/anland/meta-backend-anland.c`、`libdisplay_producer/{display_producer.c,display_producer.h,anland_scene_legacy.c}` | 显示卡死加固：①启动后所有重连改用 `defer_connector`（原 `connect_to_deamon()` 在 GLib 主线程 `poll(-1)` 等 `SCREEN_INFO`，无 consumer 时整个合成器冻死）+ 兜底 `display_producer_set_connect_timeout_ms()`；②`on_input_display_refresh()` 失败后补 `schedule_reconnect()`；③按需呈帧 keepalive 在帧完成/丢弃/`on_stage_view_present()` 早退时重新装填；④`frame_pending` 看门狗 `ANLAND_FRAME_WATCHDOG_MS`（默认 4000，`0` 关闭，1000–60000）+ 提交持续被拒保护 → `invalidate_consumer()` 并重连；⑤`anland_scene_legacy_present()` 拒绝交接时丢弃挂起 commit 并关闭 fence（否则 `legacy_submit()` 永久拒绝后续帧 = 活着的 consumer 下永久卡死） |
| 7 | `u2604-anland-partial-redraw-pacing.patch` | `clutter/clutter/clutter-stage-view.{c,-private.h}`、`debian/libmutter-18-0.symbols`、`src/backends/meta-stage-impl.c`、`src/backends/anland/meta-backend-anland.c` | 帧节奏与缓冲龄局部重绘原型：①`ANLAND_TRAILING_TICKS`（钳位 `0..2`，默认 `1`）配置每帧尾随释放次数（`0` 会退回 4 FPS FIFO 卡顿，`2` 恢复 v1.2.4 实测值）；②`ANLAND_KEEPALIVE_MODE`（默认 `smart`，`legacy`/`timer` 回退）在已有待绘 clip/帧时钟 tick 时不再挂 8ms `g_timeout_add()`，消除相位漂移；③`ANLAND_PARTIAL_REDRAW`（默认 `0`，设 `1` 启用）复用 `buffer_damage[]` 维护旋转 SDR 目标槽的累积 damage，在 Clutter 侧传入 union clip 并替代 `is_full_redraw = TRUE`（首次使用/缩放/重分配/区域溢出自动回退全屏；HDR 路径不变） |
| 8 | `u2604-x11-moveresize-hidpi-fallback.patch` | `src/x11/window-x11.c` | 修复 2× HiDPI 缩放 Xwayland 下 X11 CSD（Chromium/Electron Ozone X11，如 Bilibili `--gpu-compositing`）触摸移动/缩放窗口失效：①修复 `nearest_device_func()` 首个候选 sprite 被零初始化 `device_point=(0,0)` 误拒并用欧氏距离挑最近点；②在 `_NET_WM_MOVERESIZE` 中，先跑原生 `meta_window_protocol_to_stage_point()`，缩放场景下未命中或偏远时，补充校验 `window_origin_px + local_dip`（减去 `win_proto - win_stage`）及纯 DIP 候选点，仍要求 64 逻辑 px 内存在真实按下的指针或活跃触点，1× 屏与合规 X11 客户端行为不变 |
| 9 | `u2604-anland-reconnect-backoff.patch` | `src/backends/anland/meta-backend-anland.c` | 借鉴 `SuperTurtleDev/anland` PR #160，为消费端断开期间的 `reconnect_cb()` 轮询添加指数退避：从固定 200 ms（5 次/秒）改为失败时按 `200 → 400 → 800 → 1600 → 2000 ms` 递增（上限由 `ANLAND_RECONNECT_MAX_MS` 覆写，钳位 `200..10000`，默认 `2000`）；重连前清零旧 `reconnect_source_id` 避免双定时器/泄漏；在重连成功、`invalidate_consumer()`、`on_device_fallback()`、`on_input_display_refresh()` 路径立即复位为 200 ms |

顺序不可调换：#9 依赖 #6/#7 修改后的 `meta-backend-anland.c`；#7 必须先于 #9 修改 `meta-backend-anland.c`（扩展 #4 的按需呈帧/keepalive/`rotating-target` 与 #6 的
提交/看门狗状态）；#6 依赖 #4；#1、#3 与 #5 改同一个文件，#3 依赖 #1 的
`anland_env_flag_enabled()` 前向声明；#2 必须先于 #3（#3 调用 #2 导出的三个包装）；
#5 的 diff 上下文建立在 #1/#3 之后（`u2604_tp_proto.h` include 与
`touchpad_bridge_*` 函数），因此必须排在 #3 之后；#4 与 #1/#2/#3 独立文件；#8 仅修改
`src/x11/window-x11.c`，与前 7 个及第 9 个补丁文件无重叠。

**可复现性验证**：在「Ubuntu 源码 + Debian quilt series + Anland patch + Anland
overlay」的干净基线上按 1→2→3→4→5→6→7→8→9 应用（`patch --fuzz=0` 零 fuzz），
且按逆序 9→1 `patch -p1 -R --fuzz=0` 回放全部通过。

## 三、⚠️ 必读：`--prefix=/usr` 不可省略

首次构建漏了 `--prefix`，meson 默认前缀 `/usr/local` 使 `MUTTER_LIBEXECDIR`
落到 `/usr/local/libexec`。Mutter 于是找不到 `/usr/libexec/mutter-x11-frames`，
日志出现：

```
Could not launch X11 frames client
gnome-shell[...]: crashed with signal 11   (windowManager.js)
```

只要有 X11 窗口出现，GNOME Shell 就崩。**任何后续重编都必须带**：

```bash
meson setup <build> . \
  --prefix=/usr \
  --libdir=lib/aarch64-linux-gnu \
  -Danland=enabled -Dc_args=-DANLAND_MUTTER_50 ...
```

`mutter-anland-rebuild.sh` 已固化该前缀，并在部署前用
`strings libmutter-18.so.0.0.0 | grep -x /usr/libexec` 做硬门禁，不通过直接
`exit 1`。

## 四、脚本

| 脚本 | 在哪跑 | 作用 |
|---|---|---|
| `prepare-source.sh` | 任意 Linux（需 `dpkg-dev` / `quilt` / `patch` / `git`） | 拉 Ubuntu 源码 → quilt series → Anland patch + overlay → 依次打 9 个 u2604 补丁 → 校验 marker → 打包 `mutter-anland-src.tar.gz` |
| `mutter-anland-rebuild.sh` | 容器内 root | 装编译依赖 → `meson setup --prefix=/usr` → `ninja` → libexecdir 门禁 → marker 门禁 → 备份 + `strip`/`chmod`/`mv -f` 原子替换 → 重启 bridge 与桌面 → 崩溃扫描 / 扩展列表 / 15s 静置 CPU 验收 |

两个脚本都**不使用** `pkill -f` / `killall`，重启只走 `systemctl restart` /
`systemctl kill -s SIGKILL <unit>`。

### 复现

```bash
# 1) 任意 Linux：生成打好补丁的源码树
bash container/mutter-anland/prepare-source.sh

# 2) 把 tarball 送进容器后（容器内 root）
tar xzf mutter-anland-src.tar.gz -C /home/ubuntu/mutter-anland-build/build-mutter
SRC_TREE=/home/ubuntu/mutter-anland-build/build-mutter/mutter-50.1 \
  bash container/mutter-anland/mutter-anland-rebuild.sh
```

### 增量重编（编译树已保留时）

```bash
ninja -C /home/ubuntu/mutter-anland-build/build-mutter/mutter/obj-aarch64-linux-gnu \
      src/libmutter-18.so.0.0.0
```

### 回滚

```bash
cp /opt/u2604-panvk/backup/libmutter-18.so.0.0.0.pre-u2604 \
   /usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0
systemctl restart u2604-touchpad-bridge.service
systemctl kill -s SIGKILL desktop-session.service
systemctl restart desktop-session.service
```

### 运行时开关

| 环境变量 | 默认 | 含义 |
|---|---|---|
| `ANLAND_ON_DEMAND_PRESENT` | `1` | 按需呈帧；设 `0` 一键回退原厂行为 |
| `ANLAND_IDLE_KEEPALIVE_MS` | `2000` | 空闲保活间隔，钳位 `100–3500` |
| `ANLAND_INVERT_HSCROLL` | 未设 | 双指水平滚动反向 |
| `ANLAND_INVERT_VSCROLL` | 未设 | 双指垂直滚动反向 |
| `ANLAND_DISABLE_KBD_BRIDGE` | 未设 | 设为 `1` 时禁用键盘桥客户端（不连接 `u2604-kbd-mutter.sock`） |
| `ANLAND_TRAILING_TICKS` | `1` | 每帧后 8ms 尾随释放次数，钳位 `0..2`；`0` 会重现 Wayland FIFO ~4 FPS 卡顿，`2` 恢复 v1.2.4 实测值 |
| `ANLAND_KEEPALIVE_MODE` | `smart` | `smart` 在已有待绘 clip（帧时钟 tick 已排期）时不挂 8ms 定时器；`legacy`/`timer` 恢复 v1.2.4 无条件定时器 |
| `ANLAND_PARTIAL_REDRAW` | `0` | 设 `1` 启用旋转 SDR 目标的每槽累积 damage 局部重绘；首次使用/缩放/重分配/溢出自动回退全屏 |
| `ANLAND_RECONNECT_MAX_MS` | `2000` | 断连指数退避重连上限（ms），钳位 `200..10000`；失败时从 200 ms 加倍至上限，重连或显式刷新时复位 |

## 五、实测验收（本套补丁编译部署后）

| 项 | 结果 |
|---|---|
| 全部 marker `strings` 检出（含第 7 补丁 3 个新开关） | 全部命中 |
| 部署产物 | `libmutter-18.so.0.0.0` 3,316,584 B，`ELF 64-bit aarch64, stripped` |
| 静置 15s `gnome-shell` CPU | **2.73%**（补丁前 54.0%） |
| 静置宿主 `com.anland.consumer` CPU | **1.60%**（补丁前 25.7%） |
| GPU 频率回落 | **52.2 MHz**（最低档），`max_freq=960 MHz` |
| 容器 journal 30 分钟崩溃扫描 | `crash_count=0` |
| 触控板桥接 | `consumer connected (n=1)`，`Anland input scroll inversion: hscroll=1 vscroll=0` |
| `mutter-x11-frames` | 正常拉起，`Could not launch X11 frames client` = 0 |

详见 [`docs/reports/ubuntu2604-rebuild-mutter-xwayland-report.md`](../../docs/reports/ubuntu2604-rebuild-mutter-xwayland-report.md)。
