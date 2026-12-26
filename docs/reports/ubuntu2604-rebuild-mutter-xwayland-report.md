# `ubuntu2604` 容器重建、`mutter-anland` 全套补丁恢复与 XWayland `glamor` 回归报告

**日期**：2026-12-06（+08:00）\
**设备**：Xiaomi Pad 7 Ultra（`25032RP42C` / `jinghu`）· XRING O1 · Mali-G925-Immortalis MC16 `r0p1` `0x0D080300` · Android 17 / GKI `6.18.21`（`noksu-ds`，KernelSU LKM）\
**容器**：Droidspaces v7.2.0 `ubuntu2604`（Ubuntu 26.04.1 LTS `resolute` `arm64`，GNOME Shell 50.1 / `mutter-anland 50.1-0ubuntu2.5`，Anland Wayland）\
**范围**：误删止损与 64 GB 稀疏镜像重建 → PanVK `502c65c` 全栈重编 → 10 款 ARM64 非 Snap 应用 + 本地化 → `mutter-anland` 四补丁重建（根治 `mutter-x11-frames` `signal 11`）→ 补丁版 `xwayland` 恢复 `glamor` 并全套实机复测

> 本文为**公开脱敏版**。所有本机绝对路径统一为 `<workdir>`，设备序列号统一为
> `<ADB_SERIAL>`；不含任何密钥、令牌、账号或内网地址。

---

## 一、误删止损与 `ubuntu2604` 重建

### 1.1 止损

`/data/local/Droidspaces` 被意外清空后，**第一步不是重装**，而是先确认并停用
会在开机时扫描清理特定目录的第三方隐藏模块（写 `disable` + 终止其守护进程），
再检查 stage 目录是否幸存：

| 目录 | 作用 | 幸存即可纯本地重建 |
|---|---|---|
| `/data/local/Droidspaces/Containers/` | 容器镜像与 `container.config` | 否（需重建） |
| `/data/local/tmp/ds-u2604-stage/` | `rootfs.tar.xz` + 官方 `post_extract_fixes.sh` | **是** |

> 本仓库只记录**路径级**规避提示，不列出任何设备的私有模块清单。

### 1.2 64 GB 稀疏镜像

`host/create-ubuntu2604.sh` 默认 32 GB，本次用 `--size-gb 64`：

```sh
sh host/create-ubuntu2604.sh --stage /data/local/tmp/ds-u2604-stage --size-gb 64
```

镜像为**稀疏**：`ls -lh` 显示 64 GB 表观大小，`du -h` 才是真实占用（初始约
2 GB）。`container.config` 两项必须同步：

```
use_sparse_image=1
sparse_image_size_gb=64
```

`mke2fs` 之后 `chcon u:object_r:vold_data_file:s0 <image>`，否则 `vold` 可能
拒绝挂载。

### 1.3 容器内四件事

1. 锁定 snapd（`/etc/apt/preferences.d/nosnap.pref`，`Pin-Priority: -10`）；
2. 放行 GNOME Software 的 PackageKit 授权（`50-u2604-packagekit.rules`）；
3. `zh_CN.UTF-8` + `Asia/Shanghai`；
4. 装 10 款 ARM64 非 Snap 应用。

可复用脚本：[`container/u2604-container-localization.sh`](../../container/u2604-container-localization.sh)、
[`container/u2604-apps-arm64.sh`](../../container/u2604-apps-arm64.sh)；
完整说明见 [`docs/container-recovery.md`](../container-recovery.md)。

### 1.4 为什么 GNOME Software 会「无权限」

容器图形会话**没有注册到 logind seat**：

```
loginctl show-session c1
  Seat=            <- 空
  Type=unspecified
  Class=manager
  Active=yes
  Remote=no
```

polkit 的 `local` / `active` 两个 subject flag 都来自 logind。seat 为空 +
`Class=manager` ⇒ 既不是 seat-local 也不是图形用户会话，于是 PackageKit 动作
落到 `allow_any` / `allow_inactive`——它们全是 `auth_admin`，会话里又没有绑定
polkit 认证代理，gnome-software 拿到的是**立即返回**的 `Not Authorized`，连
密码框都不会弹：

```
PackageKit[...]: uid 1000 is trying to obtain
  org.freedesktop.packagekit.system-sources-refresh auth (only_trusted:0)
PackageKit[...]: uid 1000 failed to obtain auth
```

规则做得很窄：动作 id 必须以 `org.freedesktop.packagekit.` 开头、subject 必须
属于 `sudo` 组、且 `subject.remote !== true`，才直接 `YES`。普通用户依旧走
原厂策略。

---

## 二、PanVK `502c65c`（`cdeb623`）全栈重编

### 2.1 上游合入（`ccb8bdf..502c65c`，5 个提交）

| commit | 内容 |
|---|---|
| `9438107` | `IO_COHERENT` 自旋等待修复（跳过 `dc civac + dsb sy`、收紧写屏障）、FAU push-UBO（44 qwords / 384B / 4 UBO）、`printf` 空检查快速跳过、合并 `dimensity-9300` DVFS/r44 |
| `6252158` | `kbase_csf_wait` 自旋改用 `cntvct_el0` + 4×`ISB` 退避，大幅降低 vDSO `clock_gettime` 开销 |
| `459ad2a` | X11 WSI 异步围栏 `IMMEDIATE` 呈帧合并与加深管线 |
| `f31b8d4` | Valhall `va_lower_split_64bit.c` 块内重复 64 位源去重 |
| `502c65c` | DVFS 析构退出恢复 + Debian 13 arm64 KRAID CI |

### 2.2 XRING O1 顶部 5 个干净补丁（`xring-o1` @ `cdeb623`）

1. `e45237e`：`panfrost/kbase: allow >=10 shader cores for XRING O1 Mali-G925-Immortalis MC16`
2. `cebe92e`：`panvk/wsi: fix kbase native WSI segfault and keep surface extensions consistent`
3. `df99cce`：`glx: add missing xcb-glx dependency for libglx build`
4. `920658a`：`panfrost/kbase: skip 112-byte CSG_CREATE probe on 16-core G925 and cache ENOTTY`
5. `cdeb623`：`egl: expose EGL device when HAVE_ZINK is enabled (fixes Chromium ANGLE)`

补丁文件见 [`container/panvk/patches/`](../../container/panvk/patches/)。

### 2.3 编译与部署

容器内 `meson setup`（`-Dprefix=/opt/u2604-panvk -Dvulkan-drivers=panfrost
-Dgallium-drivers=zink -Dpanfrost-kmds=kbase,panthor -Dglx=dri -Dglvnd=enabled
-Dbuild-tests=true -Doptimization=3 -Db_ndebug=true`）→ `ninja -j 8` →
`meson test --suite pan-kmod-host` → `meson install`。29 个增量文件
`[279/280]` 一次通过，`kbase_csf_test` 与 `kbase_kmod_test` 全过。

### 2.4 实测对比（800×600）

| 项目 | PanVK `502c65c` | 闭源 MaliBridge | 比值 |
|---|---:|---:|---|
| `vkmark --winsys headless` | **16,400** | 740 | **22.2×** |
| `vkmark --winsys xcb` | **10,262** | — | — |
| `vkmark --winsys wayland -p mailbox` | **6,110** | 1,064 | 5.74× |
| `glmark2-es2-wayland`（7 场景） | **1,878** | 311 | **6.0×** |

**Geekbench 6.7.2 Vulkan Compute（8 项全过）**：PanVK `12,614` vs 闭源 Mali
`12,913` —— 开源 PanVK 已达闭源驱动的 **97.7%**。`dmesg` 零报错。

---

## 三、10 款 ARM64 非 Snap 应用 + 中文/北京时间

| 应用 | 版本 | 来源 |
|---|---|---|
| 微信 WeChat | `4.1.13.29` | 厂商 `.deb` |
| QQ | `3.2.36-55123` | 厂商 `.deb` |
| WPS Office | `12.1.2.29183` | 厂商 `.deb` |
| VS Code | `1.149.0` | 厂商 `.deb` |
| Bilibili（移植版） | `1.21.0-2` | 第三方 `.deb` |
| Chromium | `156.0.8078.79-1~deb13u1` | Debian trixie pinning |
| GNOME Software | `50.0-1` | Ubuntu 仓库（原生 `.deb`） |
| CopyQ | `13.0.0-1.1` | Ubuntu 仓库 |
| Extension Manager | `0.6.5-1` | Ubuntu 仓库 |
| DING + Add to Desktop | `v17` | Ubuntu 仓库 |

- `snapd` 全程保持卸载（`nosnap.pref` 钉死）。
- 本地化：`LANG=zh_CN.UTF-8`，`TZ=Asia/Shanghai`（`date` →
  `2026年 12月 05日 星期六 23:55:21 CST`）。
- 10 个 GNOME 扩展全部 enabled（4 个自研 +
  `add-to-desktop` / `ding` / `tiling-assistant` / `ubuntu-appindicators` /
  `ubuntu-dock` / `web-search-provider`）。
- Chromium 走**原生 2× Wayland**：`/etc/chromium.d/u2604-wayland` 刻意
  **不加** `--force-device-scale-factor=2`（Anland 输出已是 `3200×2136`
  scale 2.0，再强制会双重缩放）。

---

## 四、`mutter-anland 50.1-0ubuntu2.5` 全套补丁重建

### 4.1 五个补丁（全部编入并落盘）

| # | 补丁 | 落地文件 | 关键实现 |
|---|---|---|---|
| 1 | `u2604-anland-scroll-invert.patch` | `anland/meta-anland-input.c` | `anland_env_flag_enabled()` + `ANLAND_INVERT_HSCROLL` / `ANLAND_INVERT_VSCROLL`，同时翻转 `value` 与 `discrete` |
| 2 | `u2604-touchpad-seat-wrappers.patch` | `native/meta-seat-impl.{c,h}`、`native/meta-input-settings-native.c` | 导出 `meta_seat_impl_notify_touchpad_{swipe,pinch,hold}_in_impl()` 三个包装（`NULL` 设备回落虚拟 source pointer）+ 7 处 `libinput_device_config_*()` 的 `NULL` 守卫 |
| 3 | `u2604-touchpad-bridge-client.patch` | `anland/meta-anland-input.c`、新增 `anland/u2604_tp_proto.h` | 非阻塞 `AF_UNIX`/`SOCK_STREAM` 客户端连 `/run/u2604-touchpad-mutter.sock`、32 条残余缓冲整帧对齐、`ev->time_us` ±2s 守卫**时间戳保真**（保住 125Hz 帧间隔，SwipeTracker 速度/惯性才不塌）、`TP_EV_RELEASE_ALL` 直调 `release_all_touchpad_state()`、虚拟 touchpad 设备 + `device-added` 回调 |
| 4 | `u2604-anland-ondemand-present.patch` | `meta-stage-impl.c`、`anland/meta-backend-anland.c` | `ANLAND_ON_DEMAND_PRESENT`（默认开，`0` 回退）、`ANLAND_IDLE_KEEPALIVE_MS=2000`（`100–3500` 钳位，低于 consumer 5s 断连超时）、`anland-rotating-target` 局部重绘升级全屏、**v2 的 2 帧 8ms 尾随释放**（`trailing_release_ticks=2`） |
| 5 | `u2604-kbd-bridge-client.patch` | `anland/meta-anland-input.c`、新增 `anland/u2604_kbd_{proto,map,remap,state}.h` | 非阻塞 `AF_UNIX`/`SOCK_STREAM` 客户端连 `$XDG_RUNTIME_DIR/u2604-kbd-mutter.sock`（回落 `/run/u2604-kbd-mutter.sock`）、64 条残余缓冲整帧对齐、独立虚拟键盘设备 + 只释放本通道按下的键、`KBD_EV_RELEASE_ALL` 直调 `release_all_key_state()`、`ANLAND_DISABLE_KBD_BRIDGE` 一键禁用 |

补丁文件：[`container/mutter-anland/`](../../container/mutter-anland/)。

**可复现性已机器验证**：在「Ubuntu 源码 + Debian quilt series + Anland
`mutter.patch` + Anland overlay」的干净基线上按 1→2→3→4→5 应用后，
`diff -rq src <验证通过的编译树>` 结果为**完全一致**；五个补丁的
`patch -p1 -R` 逆序回放也全部通过。

### 4.2 ⚠️ 根因：`--prefix=/usr` 缺失导致 `mutter-x11-frames` `signal 11`

首次 `meson setup` **漏了 `--prefix`**，meson 默认前缀 `/usr/local` 使
`MUTTER_LIBEXECDIR` 落到 `/usr/local/libexec`。Mutter 于是找不到
`/usr/libexec/mutter-x11-frames`：

```
Could not launch X11 frames client
gnome-shell[...]: crashed with signal 11   (windowManager.js:957)
```

只要有 X11 窗口出现，GNOME Shell 就崩。改用

```bash
--prefix=/usr --libdir=lib/aarch64-linux-gnu
```

重建后崩溃归零。**任何后续重编都不可省略该前缀**——
[`mutter-anland-rebuild.sh`](../../container/mutter-anland/mutter-anland-rebuild.sh)
已固化，并在部署前用 `strings libmutter-18.so.0.0.0 | grep -x /usr/libexec`
做硬门禁，不通过直接 `exit 1`。

### 4.3 部署方式

`strip --strip-unneeded` + `chmod 0644` + `mv -f` **原子替换**（无 `.new`/`.tmp`
残留），先备份原厂基础 deb 库到
`/opt/u2604-panvk/backup/libmutter-18.so.0.0.0.pre-u2604`。
全程**未使用** `pkill -f` / `killall`，重启只走 `systemctl restart` /
`systemctl kill -s SIGKILL <unit>`。

### 4.4 实测验收（全部 PASS）

| # | 验收项 | 实测结果 |
|---|---|---|
| 1 | 五个 marker `strings` 检出 | `ANLAND_ON_DEMAND_PRESENT` ✅ · `ANLAND_IDLE_KEEPALIVE_MS` ✅ · `anland-rotating-target` ✅ · `ANLAND_INVERT_HSCROLL` ✅ · `u2604-touchpad-mutter.sock` ✅ |
| 2 | 部署产物 | `libmutter-18.so.0.0.0` **3,316,584 B**，`ELF 64-bit aarch64, stripped` |
| 3 | `gnome-shell` | 正常运行，`/proc/<pid>/maps` 命中新库 **4 处** |
| 4 | GPU 栈 | `GPU_STACK=panvk`，加载 `libvulkan_panfrost.so` + `libEGL_mesa.so.0.0.0` + `libgallium-26.3.0-devel.so` |
| 5 | 中文 / 时区 | `LANG=zh_CN.UTF-8`、`TZ=Asia/Shanghai` |
| 6 | GNOME 扩展 | 10 个全部 enabled |
| 7 | 触控板桥接 | `u2604-touchpad-bridge.service` **active**；`listening on /run/u2604-touchpad-mutter.sock (0666)` → `consumer connected (n=1)`；`Anland input scroll inversion: hscroll=1 vscroll=0` |
| 8 | **静置 15s CPU** | `gnome-shell` **2.73%**（修复前 54.0%）；宿主 `com.anland.consumer` **1.60%**（修复前 25.7%） |
| 9 | GPU 频率回落 | `cur_freq` = **52.2 MHz**（最低档），`max_freq=960 MHz`，`gpu_temp=30 °C`，`gpufreq-boostd state=IDLE`、`thermal_throttles=0` |
| 10 | 崩溃 / GPU fault | 容器 journal 30 分钟 `crash_count=0`；宿主 `dmesg` `gpu_fault=0` · `segfault=0` · `Unknown ioctl 0xc070803a=0` |

### 4.5 顺带恢复的宿主隐患

宿主 `u2604-mali-bridge`（热备通道）在本次开工前已自行崩溃退出
（`vkbPushDescRaw` / `vkbDescUpdateRaw` 在 `libGLES_mali.so` 内 `signal 11`，
`mali.sock` 缺失）。**与本次任务无关**，已用模块自身幂等入口恢复，5 个宿主
常驻进程全部在线。PanVK 主力通道不受影响。

---

## 五、补丁版 `xwayland 2:24.1.10-1` 恢复 XWayland `glamor`

### 5.1 根因

重建容器时误装了 **Ubuntu 原版** `xwayland 2:24.1.10-1`，漏掉了带
`XWAYLAND_GBM_DEVICE` 回退补丁的 Anland 定制包，于是：

```
gnome-shell: GBM Wayland interfaces not available
Xwayland:    Failed to initialize glamor, falling back to sw
```

Anland 不提供 `wl_drm` / `linux-dmabuf v4` 主设备，原版拿不到 GBM 设备。
上游 `xwayland.patch` 加入的 `XWAYLAND_GBM_DEVICE` 回退（容器内由桌面会话
导出 `=/dev/dri/card0`，因为容器里没有 `renderD128`）正是为此。

### 5.2 修复（单次长会话）

| 步骤 | 实测结果 |
|---|---|
| 装包 | 备份 wrapper/real → 临时移出 dpkg 路径 → `dpkg -i --force-downgrade` **rc=0**（无缺依赖，未触发 `apt-get -f`） |
| 恢复包装 | `/usr/bin/Xwayland` = 智能包装（`0755`），`/usr/bin/Xwayland.real` = 补丁版二进制 |
| Step-1 核验 | `strings Xwayland.real \| grep XWAYLAND_GBM_DEVICE` = **1 命中** ✅；`dpkg-query` = `2:24.1.10-1 hold ok installed` ✅；`apt-mark showhold` 命中 ✅ |
| 桌面重启 | `u2604-gpu-stack panvk` rc=0；`gnome-shell` maps 命中 `libmutter-18.so.0.0.0` ×4 + `libvulkan_panfrost.so` ×4；环境含 `XWAYLAND_GBM_DEVICE=/dev/dri/card0` · `PANVK_KBASE_DRI3_IDLE_FENCE=1` · `U2604_ACTIVE_GPU_STACK=panvk` |
| **glamor** | 补丁命中：`No usable linux-dmabuf main device, falling back to /dev/dri/card0`；**`Failed to initialize glamor` = 0**（修复前每次启动 1 次） |
| XWayland `:0` | `xdpyinfo rc=0`；`Xwayland.real` 命令行**不含 `-shm`** ✅；maps 命中 `dri_gbm.so` ×4 + `libvulkan_panfrost.so` ×4 ✅；扩展数 **24**（sw 回落时 22） |
| `mutter-x11-frames` | `/usr/libexec/mutter-x11-frames` 正常拉起，`Could not launch X11 frames client` = **0** |
| `glxinfo -B` | `direct rendering: Yes` · `zink Vulkan 1.4 (Mali-G925-Immortalis MC16 (MESA_PANVK))` · OpenGL **4.6** · `Accelerated: yes` · GLES 3.2 |
| **`glxgears`** | **568 frames / 5.0 s = 113.564 FPS**（目标 110–120 ✅），存活 6s 后按精确 PID `kill -TERM` 干净退出，无残留 |
| **WPS Office** | `wpsoffice` 1s 内拉起（RSS 137 MB）；`xwininfo -root -tree` 出现 `("mutter-x11-frames" …)` 1148×808 —— 窗口**已被 mutter 接管装饰**；存活 7s 后按精确 PID `kill -TERM` 关闭，无 `wpsoffice`/`kingsoft`/`promecef` 残留、无 defunct 僵死 |
| 事后健康 | **`GS0 == GS1`**（gnome-shell PID 全程未变）；`Failed to initialize glamor`=0 · `Could not launch X11 frames client`=0 · `GNOME Shell crashed`=0 · `segfault`/`SIGSEGV`=0 · `Fatal server error`=0 · `core-dump`=0 |
| `libmutter` 未被触碰 | sha256 校验前后一致 ✅（该脚本全程不动该库） |
| 宿主复核 | `com.anland.consumer` 在线（桌面重启后未掉线，无需 `refresh-display.sh`）；`dmesg` `gpu_fault=0` · `segfault=0` · `mali hang/panic=0`；静置 5s 后 `cur_freq` 由 556.8 MHz **回落 52.2 MHz**；5 个宿主常驻进程全部在线 |

### 5.3 两个接手必读的坑

1. **`XWAYLAND_GBM_DEVICE` 补丁不可丢**。已 `apt-mark hold xwayland`，但任何
   `apt upgrade` / 容器重建后都必须复核
   `strings /usr/bin/Xwayland.real | grep XWAYLAND_GBM_DEVICE`。
2. **包装脚本的 `exec -a Xwayland` + `NODEVICE_SELECT=1` 缺一不可**。把二进制
   改名成 `Xwayland.real` 会破坏 `VK_LAYER_MESA_device_select` 对 `argv[0]`
   的 X11 探测跳过逻辑，XWayland 会 `xcb_connect(":0")` 连上自己**尚未初始化
   完成的监听套接字**而死锁。包装脚本因此固定 `unset DISPLAY` +
   `export NODEVICE_SELECT=1` + `exec -a Xwayland "$REAL" "$@"`。

### 5.4 脚本自身的 bug（已修正）

`xdpyinfo` 的扩展列表是**每行一个裸扩展名，名字在行尾，后面没有空格**：

```
number of extensions:  24

    DRI3
    GLX
    Present
```

早期验收脚本用 `grep -cE "^ *$e "`（要求名字后跟空格）逐项计数，结果
**每一项恒为 0**，看起来像 glamor 没生效，其实是脚本 bug。正确写法是锚定
整行 `grep -cxE '^ +EXT$'`。归档版
[`xwayland-glamor-verify.sh`](../../container/xwayland/xwayland-glamor-verify.sh)
已修正；判断 glamor 是否生效应以 marker / journal / `glxinfo` / FPS 四项交叉
确认为准，不要只看扩展计数。

### 5.5 已知无害日志

`mutter-x11-frames` 启动时会打一条
`MESA-EGL: warning: egl: failed to create dri2 screen`。frames 客户端不需要
DRI2，glamor 走 GBM/DRI3，可忽略。

---

## 六、复现与回滚

```bash
# mutter-anland 完整重建
bash container/mutter-anland/prepare-source.sh                 # 任意 Linux
bash container/mutter-anland/mutter-anland-rebuild.sh          # 容器内 root

# 增量重编（编译树已保留时）
ninja -C <builddir>/obj-aarch64-linux-gnu src/libmutter-18.so.0.0.0

# 回滚 mutter
cp /opt/u2604-panvk/backup/libmutter-18.so.0.0.0.pre-u2604 \
   /usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0

# 回滚 xwayland（会退回 sw 渲染，仅排障用）
apt-mark unhold xwayland
cp /tmp/xw-prev/Xwayland.real.moved /usr/bin/Xwayland.real

# 单次强制 SHM
U2604_XWAYLAND_SHM=1 <command>

# 容器重启后重新挂载 Anland consumer（否则 mutter-anland 卡在等 SCREEN_INFO）
sh <host-stage>/refresh-display.sh ubuntu2604
```

---

## 七、归属与许可

| 组件 | 上游 | 许可 |
|---|---|---|
| `mutter 50.1-0ubuntu2.5` | Ubuntu archive | GPL-2.0-or-later |
| Anland 后端 / `mutter.patch` / `xwayland.patch` | [`SuperTurtleDev/anland`](https://github.com/SuperTurtleDev/anland) | GPL-3.0 |
| PanVK `502c65c` + XRING O1 补丁 | [`Alhkxsj/mesa`](https://github.com/Alhkxsj/mesa) | MIT |
| Droidspaces 容器运行时 | `ravindu644/Droidspaces-OSS` v7.2.0 | 见上游 |
| `u2604-*` mutter 补丁 | 本仓库 | GPL-2.0-or-later |
| 包装脚本、验证脚本 | 本仓库 | MIT + NO CLAUDE License (MITNC-1.0, `LicenseRef-MITNC-1.0`) |

本仓库**不包含**任何 `.deb` / `.tar.*` / `.so` / 日志 / 截图；所有二进制产物
均需按本文流程在容器内现编现装。
