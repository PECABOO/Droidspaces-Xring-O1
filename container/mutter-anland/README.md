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
| `u2604-*.patch`（本目录 4 个；第 5 个 keyboard-bridge 补丁尚未入库，见下） | 本仓库 | GPL-3.0 |

Anland 后端本身来自上游 `SuperTurtleDev/anland`，本仓库**不复制**其源码，只在
`prepare-source.sh` 里从上游 clone 并叠加 overlay。

## 二、四个 u2604 补丁（按此顺序应用）

| # | 补丁 | 落地文件 | 作用 |
|---|---|---|---|
| 1 | `u2604-anland-scroll-invert.patch` | `src/backends/anland/meta-anland-input.c` | `anland_env_flag_enabled()` + `ANLAND_INVERT_HSCROLL` / `ANLAND_INVERT_VSCROLL`，同时翻转 `value` 与 `discrete`，修复双指水平滚动反向 |
| 2 | `u2604-touchpad-seat-wrappers.patch` | `src/backends/native/meta-seat-impl.{c,h}`、`src/backends/native/meta-input-settings-native.c` | 导出 `meta_seat_impl_notify_touchpad_{swipe,pinch,hold}_in_impl()` 三个包装（`NULL` 设备回落虚拟 source pointer），并给 7 处 `libinput_device_config_*()` 加 `NULL` 守卫（虚拟设备无 libinput 句柄） |
| 3 | `u2604-touchpad-bridge-client.patch` | `src/backends/anland/meta-anland-input.c`、新增 `src/backends/anland/u2604_tp_proto.h` | 非阻塞 `AF_UNIX`/`SOCK_STREAM` 客户端连 `/run/u2604-touchpad-mutter.sock`；32 条残余缓冲整帧对齐；`ev->time_us` ±2s 守卫时间戳保真（保住 125Hz 帧间隔，SwipeTracker 速度/惯性才不塌）；`TP_EV_RELEASE_ALL` 直调 `release_all_touchpad_state()`；虚拟 touchpad 设备 + `device-added` 回调 |
| 4 | `u2604-anland-ondemand-present.patch` | `src/backends/meta-stage-impl.c`、`src/backends/anland/meta-backend-anland.c` | 按需呈帧 `ANLAND_ON_DEMAND_PRESENT`（默认开，`0` 一键回退）、空闲保活 `ANLAND_IDLE_KEEPALIVE_MS=2000`（100–3500 钳位，低于 consumer 5s 断连超时）、`anland-rotating-target` 局部重绘升级全屏、**v2 的 2 帧 8ms 尾随释放**（`trailing_release_ticks=2`） |

顺序不可调换：#1 与 #3 改同一个文件，#3 依赖 #1 的 `anland_env_flag_enabled()`
前向声明；#2 必须先于 #3（#3 调用 #2 导出的三个包装）。

**可复现性验证**：在「Ubuntu 源码 + Debian quilt series + Anland patch + Anland
overlay」的干净基线上按 1→2→3→4 应用，`diff -rq src <验证通过的编译树>` 结果为
**完全一致**；四个补丁的 `patch -p1 -R --dry-run` 也全部通过。

## 二·补、⚠️ 已知缺口：第 5 个 keyboard-bridge 补丁**不在本仓库**

已部署的 `libmutter-18.so.0.0.0`（`v1.2.0`~`v1.2.2` 随升级包发布，SHA-256 前缀 `8f3df504`）还包含一个 **Mutter 侧 keyboard-bridge 补丁**：
让 mutter 作为客户端连 `/run/u2604-kbd-mutter.sock`，接收容器内 `u2604-kbd-bridge`
（见 [`../input-bridges/`](../input-bridges/)）投递的键盘事件（磁吸键盘 / 消费键 / Caps Lock 闭环）。

**该补丁的源码 diff 没有保存在任何 PC 端仓库或暂存目录**（已搜索本机全部构建 / 暂存 / 仓库目录中的
`*.patch` / `*.diff` / `*.c`，只有 `u2604-kbd-bridge` 这一侧的代码命中 `u2604-kbd-mutter.sock`；
Mutter 侧实现只存在于平板容器内的构建目录）。因此：

- 仅用本目录的 4 个补丁 + `prepare-source.sh` + `mutter-anland-rebuild.sh` 重建出的
  `libmutter-18.so.0.0.0` 是 **pre-keyboard-bridge** 构建，**不能**复现 `8f3df504…` 产物；
  用它替换线上库会让 `u2604-kbd-bridge` 无法向 mutter 投递键盘事件。
- `mutter-anland-rebuild.sh` 的 `MARKERS` 目前**故意不含** `u2604-kbd-mutter.sock`（否则重建必然报
  `markers missing` 并拒绝部署）。待补丁入库后再把它加入 `MARKERS` 与 `prepare-source.sh` 的
  `U2604_PATCHES`（建议文件名 `u2604-kbd-bridge-client.patch`，顺序在 #3 之后）。
- **待办**：从平板容器的 mutter 构建目录（`git diff` / `diff -ru` 相对干净的 #1–#4 基线）导出该补丁，
  审计隐私与 SPDX 头后入库；在此之前**不要用本目录脚本重建并覆盖**已部署的 `libmutter-18.so.0.0.0`。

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
| `prepare-source.sh` | 任意 Linux（需 `dpkg-dev` / `quilt` / `patch` / `git`） | 拉 Ubuntu 源码 → quilt series → Anland patch + overlay → 依次打 4 个 u2604 补丁 → 校验 marker → 打包 `mutter-anland-src.tar.gz` |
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

## 五、实测验收（本套补丁编译部署后）

| 项 | 结果 |
|---|---|
| 五个 marker `strings` 检出 | 全部命中 |
| 部署产物 | `libmutter-18.so.0.0.0` 3,316,584 B，`ELF 64-bit aarch64, stripped` |
| 静置 15s `gnome-shell` CPU | **2.73%**（补丁前 54.0%） |
| 静置宿主 `com.anland.consumer` CPU | **1.60%**（补丁前 25.7%） |
| GPU 频率回落 | **52.2 MHz**（最低档），`max_freq=960 MHz` |
| 容器 journal 30 分钟崩溃扫描 | `crash_count=0` |
| 触控板桥接 | `consumer connected (n=1)`，`Anland input scroll inversion: hscroll=1 vscroll=0` |
| `mutter-x11-frames` | 正常拉起，`Could not launch X11 frames client` = 0 |

详见 [`docs/reports/ubuntu2604-rebuild-mutter-xwayland-report.md`](../../docs/reports/ubuntu2604-rebuild-mutter-xwayland-report.md)。
