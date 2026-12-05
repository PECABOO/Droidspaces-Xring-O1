# `container/xwayland/` — XWayland `glamor` 恢复与验证

| 文件 | 说明 |
|---|---|
| [`Xwayland`](Xwayland) | 智能包装脚本，部署为容器内 `/usr/bin/Xwayland` |
| [`xwayland-glamor-verify.sh`](xwayland-glamor-verify.sh) | 单次长会话：装补丁版包 → 恢复包装 → `hold` → 干净重启桌面 → `xdpyinfo`/`glxinfo`/`glxgears`/WPS Office 实测 → 事后健康扫描 |
| [`README.md`](README.md) | 本文件 |

> 仓库**不包含**任何 `.deb` / 二进制。补丁版 `xwayland` 需自行从上游
> [`SuperTurtleDev/anland`](https://github.com/SuperTurtleDev/anland)
> `producers/kde/ubuntu2604_v5/xwayland.patch` 构建，或复用设备上已装好的那个。

## 一、为什么必须用补丁版 `xwayland 2:24.1.10-1`

Ubuntu 原版 `xwayland` 在 Anland 容器里**必然**回落软件渲染：

```
gnome-shell: GBM Wayland interfaces not available
Xwayland: Failed to initialize glamor, falling back to sw
```

Anland 不提供 `wl_drm` / `linux-dmabuf v4` 主设备，原版因此拿不到 GBM
设备。上游 Anland 的 `xwayland.patch` 加入了 `XWAYLAND_GBM_DEVICE` 回退，
容器内由桌面会话导出 `XWAYLAND_GBM_DEVICE=/dev/dri/card0`（容器内没有
`renderD128`），XWayland 才能初始化 `dri_gbm.so` + PanVK EGL/Zink。

**装完必须立刻 `apt-mark hold xwayland`**，否则任何 `apt upgrade` 或容器重建
都会把补丁版静默换回原版，glamor 再次回落。

### 每次重建后的复核命令

```bash
strings /usr/bin/Xwayland.real | grep -c XWAYLAND_GBM_DEVICE   # 必须 >= 1
dpkg-query -W -f='${Version} ${Status}\n' xwayland             # 2:24.1.10-1 hold ok installed
apt-mark showhold | grep -c '^xwayland$'                      # 必须 = 1
```

## 二、为什么包装脚本的 `exec -a Xwayland` + `NODEVICE_SELECT=1` 缺一不可

Mutter 启动 XWayland 时环境里带着 `DISPLAY=:0`。XWayland 初始化 glamor
（Zink/Vulkan）时，`VK_LAYER_MESA_device_select` 只在 `argv[0]` 是
`Xwayland` 时才跳过 X11 探测。把二进制改名成 `Xwayland.real` 会破坏这个
判断，XWayland 于是对自己**尚未初始化完成的监听套接字**调 `xcb_connect(":0")`
——死锁。

因此包装脚本固定做三件事：

1. `unset DISPLAY`（XWayland 只从 argv 拿 display，绝不读 `$DISPLAY`）
2. `export NODEVICE_SELECT=1`
3. `exec -a Xwayland "$REAL" "$@"`

## 三、包装脚本的运行模式

| `U2604_XWAYLAND_SHM` | 行为 |
|---|---|
| 未设 / `auto` | `U2604_ACTIVE_GPU_STACK=panvk` 且 `/opt/u2604-panvk/lib/libvulkan_panfrost.so` 可读 → **glamor**；`bridge` 栈 → 自动注入 `-shm`（避开 vkbridge pNext-47 `0x0` 段错误） |
| `1` / `true` / `yes` / `on` | 强制 `-shm`（软件渲染，排障用） |
| `0` / `false` / `no` / `off` | 强制 glamor（不注入 `-shm`） |

永久回退：`cp /usr/bin/Xwayland.bak-shm /usr/bin/Xwayland`。

## 四、验证脚本

```bash
# 宿主侧发起，仅 1 次 droidspaces run
droidspaces -C <container.config> run -- /bin/bash /opt/mb-sock/xwayland-glamor-verify.sh
```

### ⚠️ 已知陷阱：`xdpyinfo` 扩展计数正则

`xdpyinfo` 的扩展列表是**每行一个裸扩展名，名字在行尾，后面没有空格**：

```
number of extensions:  24

    DRI3
    GLX
    Present
```

早期版本用 `grep -cE "^ *$e "`（要求名字后跟空格）去数，结果**每一项都恒为 0**，
看起来像 glamor 没生效，其实是脚本自己的 bug。正确写法是锚定整行：

```bash
grep -cxE '^ +EXT$'
```

`xwayland-glamor-verify.sh` 已按此修正。判断 glamor 是否真的生效，请以这三项
交叉确认，而不是只看扩展计数：

- `strings /usr/bin/Xwayland.real | grep XWAYLAND_GBM_DEVICE` ≥ 1
- journal 中 `Failed to initialize glamor` = 0
- `glxinfo -B` 报 `direct rendering: Yes` 且 `glxgears` 达到 110+ FPS

## 五、实测结果（补丁版 `xwayland` + 智能包装）

| 项 | 结果 |
|---|---|
| `dpkg -i --force-downgrade` | `rc=0`，无缺依赖 |
| Step-1 核验 | marker 命中 1、`2:24.1.10-1 hold ok installed`、`showhold` 命中 |
| journal `Failed to initialize glamor` | **0**（修复前每次启动 1 次） |
| 补丁命中日志 | `No usable linux-dmabuf main device, falling back to /dev/dri/card0` |
| XWayland `:0` | `xdpyinfo rc=0`；命令行**不含** `-shm`；maps 命中 `dri_gbm.so` + `libvulkan_panfrost.so`；扩展数 **24**（sw 回落时 22） |
| `mutter-x11-frames` | `/usr/libexec/mutter-x11-frames` 正常拉起，`Could not launch X11 frames client` = **0** |
| `glxinfo -B` | `direct rendering: Yes` · `zink Vulkan 1.4 (Mali-G925-Immortalis MC16 (MESA_PANVK))` · OpenGL **4.6** · `Accelerated: yes` · GLES 3.2 |
| `glxgears` | **568 frames / 5.0 s = 113.564 FPS**，存活 6s 后按精确 PID `kill -TERM` 干净退出，无残留 |
| WPS Office | 1s 内拉起（RSS 137 MB）；`xwininfo` 出现 `("mutter-x11-frames" …)` 1148×808 —— 窗口**已被 mutter 接管装饰**；按精确 PID `kill -TERM` 关闭，无 `wpsoffice`/`kingsoft`/`promecef` 残留、无 defunct 僵死 |
| 事后健康 | `GS0 == GS1`（gnome-shell PID **全程未变**）；`segfault`/`SIGSEGV`/`Fatal server error`/`core-dump` 全 0 |
| `libmutter` | sha256 未变（脚本全程不触碰该库） |

### 已知无害日志

`mutter-x11-frames` 启动时会打一条
`MESA-EGL: warning: egl: failed to create dri2 screen`。frames 客户端不需要
DRI2，glamor 走的是 GBM/DRI3，可忽略。

## 六、回滚

```bash
apt-mark unhold xwayland
# 退回原版二进制（会回落 sw 渲染，仅排障用）
cp /tmp/xw-prev/Xwayland.real.moved /usr/bin/Xwayland.real
# 单次强制 SHM
U2604_XWAYLAND_SHM=1 <command>
```

## 归属

- `xwayland.patch`（`XWAYLAND_GBM_DEVICE` 回退）：[`SuperTurtleDev/anland`](https://github.com/SuperTurtleDev/anland)，GPL-3.0
- `Xwayland` 智能包装、`xwayland-glamor-verify.sh`：本仓库，GPL-3.0
