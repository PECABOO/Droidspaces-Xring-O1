# `container/xwayland/` — XWayland `glamor` 与 `xwayland-kbase v1.2.0`

| 文件 | 说明 |
|---|---|
| [`Xwayland`](Xwayland) | GNOME/Mutter 会话包装脚本，部署为容器内 `/usr/bin/Xwayland` |
| [`Xwayland-kbase`](Xwayland-kbase) | `eMoonT/xwayland-kbase` 独立启动包装，部署为 `/opt/u2604-xwayland-kbase/bin/Xwayland` |
| [`patches-hardening/`](patches-hardening/) | `xwayland-kbase v1.2.0`（`5be94cc4`）的 2 个上游审计加固补丁（`0001-*.patch` + `0002-*.patch`，MIT） |
| [`xwayland-glamor-verify.sh`](xwayland-glamor-verify.sh) | 单次长会话验证：装补丁版包 → 恢复包装 → `hold` → 干净重启桌面 → `xdpyinfo`/`glxinfo`/`glxgears`/WPS Office 实测 → 事后健康扫描 |
| [`README.md`](README.md) | 本文件 |

> 仓库**不包含**任何 `.deb` / 二进制。补丁版 GNOME `xwayland` 可从上游 [`SuperTurtleDev/anland`](https://github.com/SuperTurtleDev/anland) `producers/kde/ubuntu2604_v5/xwayland.patch` 构建；独立直通版 `xwayland-kbase v1.2.0` 从 [`eMoonT/xwayland-kbase`](https://github.com/eMoonT/xwayland-kbase) 构建。

---

## 零、审计加固补丁系列（`patches-hardening/`，v1.2.1）

基于 `eMoonT/xwayland-kbase v1.2.0`（`main@5be94cc4`）导出的 2 个可移植补丁
（作者/提交者 `PECABOO <227432649+PECABOO@users.noreply.github.com>`，`git am` 顺序应用）：

| 补丁 | 上游对应 | 内容 |
|---|---|---|
| `0001-audit-decouple-present.c-from-the-Xwayland-backend-f.patch` | `643fe653` | `present.c` 与 Xwayland 后端解耦（移除 `sync probe` 与后端头文件依赖）；修正 AFBC pixmap 的 `devKind` pitch 越界读取（保留客户端 stride 于 `priv->stride`）；把 `miSyncShmScreenInit()` 移到 `XWL_DMABUF_PASSTHROUGH` 门控之后 |
| `0002-audit-2-release-backend-state-on-CloseScreen-guard-b.patch` | `898f75a3` | `CloseScreen` 清理钩子（释放 `advertised`/state、销毁 linux-dmabuf proxy、恢复钩子）；`wl_registry_bind` 返回 NULL 保护；启动包装默认 `XWL_KBASE_NO_FLIP=1`（copy 路径），`XWL_KBASE_ALLOW_FLIP=1` 显式回切 flip 测试；`build.sh --install` 进程名匹配 `Xwayland.bin` |

应用方式：

```bash
git clone https://github.com/eMoonT/xwayland-kbase.git
cd xwayland-kbase
git checkout 5be94cc47c7e85f8de12652481f2fa640a6526f3   # v1.2.0 + build.sh
for p in /path/to/container/xwayland/patches-hardening/000*.patch; do
    patch -p1 < "$p"
done
```

补丁版 aarch64 实验产物（独立前缀 `/opt/u2604-xwayland-kbase-next-exp/`，
不触碰 `/opt/u2604-xwayland-kbase/` 或系统 `/usr/bin/Xwayland`）以可选附件
`u2604-xwayland-kbase-next-exp.tar.zst` 随 v1.2.1 Release 提供；解包根目录为
`opt/`，需 `tar --zstd -xf ... -C /`。

> 默认 Present 路径在该加固构建中为 copy（`XWL_KBASE_NO_FLIP=1`），
> 如需测试 flip 可显式设置 `XWL_KBASE_ALLOW_FLIP=1`。仓库中的
> [`Xwayland-kbase`](Xwayland-kbase) 仍对应稳定基线 v1.2.0 的启动包装。

---

## 一、`eMoonT/xwayland-kbase v1.2.0`（`5be94cc4`）构建与部署说明

`xwayland-kbase` 为无 DRM 节点的 `kbase` 环境（例如 Niri + `xwayland-satellite`）提供 X11 DRI3 `zwp_linux_dmabuf_v1` 零拷贝直通（`/opt/u2604-xwayland-kbase/`），不修改系统 `/usr/bin/Xwayland`。

### v1.2.0（`dbe6d22` / `main@5be94cc4`）核心变更

1. **默认启用零拷贝 Flip（Issue #5 修复）**：
   - `xwl_dmabuf_params_failed()` 在置 `buffer_failed` 后补发 `wl_buffer.release` / `PresentIdleNotify`，防止客户端等 `PresentCompleteNotify` 超时卡死。
   - Flip 已改为默认路径（`Xwayland-kbase` 启动脚本不再导出 `XWL_KBASE_NO_FLIP=1`，`XWL_KBASE_ALLOW_FLIP` 已移除）；仅排障对比时可设 `XWL_KBASE_NO_FLIP=1` 回退 copy 路径。
2. **完整 7 项 ARM AFBC Modifier 支持**：
   - `xwl_dmabuf_supported_modifiers[]` 包含 `INVALID`、`LINEAR` 与 7 个 AFBC modifier（16x16 SPARSE / +YTR / +SPLIT / +TILED|SC / 32x8 SPLIT / 32x8 YTR+SPLIT）。
   - AFBC pixmap 不做 mmap，但仍写入 DRI3 stride 到 pixmap header，确保 `FenceFromFD` 正常校验。
3. **`FenceFromFD` / `miSyncShmScreenInit` 修复与捆绑 `libxshmfence.so.1`**：
   - `xwl_dmabuf_passthrough_init()` 在注册 private key 后无条件调用 `miSyncShmScreenInit(screen)` 初始化 DRI3 shm-fence private，彻底解决 `FenceFromFD` 返回 `BadMatch` 的问题（不再需要临时绕过变量 `MESA_X11_NO_PRESENT_IDLE_FENCE=1`）。
   - `Xwayland.bin` 依赖 `libxshmfence.so.1` 与新版 `libwayland-{client,cursor,egl,server}.so.0.26.0`，打包时随 `/opt/u2604-xwayland-kbase/deps/lib/` 一并分发，并通过链接期 `RUNPATH=$ORIGIN/deps/lib` 与启动包装 [`Xwayland-kbase`](Xwayland-kbase) 的 `LD_LIBRARY_PATH` 隔离加载。
4. **`create_immed` `(format, modifier)` 预校验（#7）**：
   - 缓存 compositor 通过 `zwp_linux_dmabuf_v1` v3 通告的 `(format, modifier)`；在 `create_params` 前用 `xwl_dmabuf_is_advertised()` 预检，未通告组合自动回落 copy 路径。

### 从源码构建与部署

```bash
git clone https://github.com/eMoonT/xwayland-kbase.git
cd xwayland-kbase
git checkout 5be94cc4   # 或 tag v1.2.0 (dbe6d22)

# 容器内原生构建（需 libgl-dev、mesa-common-dev、libdrm-dev、libxshmfence-dev 等）
./build.sh
```

若以 PC 交叉编译并部署到 `/opt/u2604-xwayland-kbase`（目标 glibc >= 2.43，匹配 Ubuntu 26.04），Meson 关键参数如下：

```bash
meson setup build-xwl xserver \
  -Dxwayland=true -Dxorg=false -Dxnest=false -Dxephyr=false -Dxvfb=false \
  -Dglamor=false -Dxwayland_dmabuf_passthrough=true -Dglx=true \
  -Dxkb_dir=/usr/share/X11/xkb -Dxkb_bin_dir=/usr/bin \
  -Dsystemd_logind=false -Ddpms=false \
  -Dxwayland_kbase_version=1.2.0-5be94cc
```

部署目录布局（`/opt/u2604-xwayland-kbase/`）：
- `bin/Xwayland`：即 [`Xwayland-kbase`](Xwayland-kbase) 启动脚本（注入 `XWL_DMABUF_PASSTHROUGH=1`、`XWL_KBASE_DEVICE=/dev/mali0`、`NODEVICE_SELECT=1`、`unset DISPLAY`、`exec -a Xwayland`）
- `Xwayland.bin`：重链接 `RUNPATH=$ORIGIN/deps/lib` 后的真实可执行文件
- `deps/lib/`：捆绑的 `libxshmfence.so.1` 与 `libwayland-*.so.0.26.0`

**升级 v1.2.0 时的环境变量清理**：确保 `/etc/profile`、`/etc/environment`、systemd unit 中不再残留旧测试开关 `XWL_KBASE_ALLOW_FLIP`、`XWL_KBASE_NO_FLIP` 与 `MESA_X11_NO_PRESENT_IDLE_FENCE`。验证版本输出：

```bash
/opt/u2604-xwayland-kbase/bin/Xwayland -version
# 应包含: xwayland-kbase 1.2.0-5be94cc
```

---

## 二、为什么 GNOME 会话需要补丁版 `xwayland 2:24.1.10-1`

Ubuntu 原版 `xwayland` 在 Anland 容器里**必然**回落软件渲染：

```
gnome-shell: GBM Wayland interfaces not available
Xwayland: Failed to initialize glamor, falling back to sw
```

Anland 不提供 `wl_drm` / `linux-dmabuf v4` 主设备，原版因此拿不到 GBM 设备。上游 Anland 的 `xwayland.patch` 加入了 `XWAYLAND_GBM_DEVICE` 回退，容器内由桌面会话导出 `XWAYLAND_GBM_DEVICE=/dev/dri/card0`（容器内没有 `renderD128`），XWayland 才能初始化 `dri_gbm.so` + PanVK EGL/Zink。

**装完必须立刻 `apt-mark hold xwayland`**，否则任何 `apt upgrade` 或容器重建都会把补丁版静默换回原版，glamor 再次回落。

### 每次重建后的复核命令

```bash
strings /usr/bin/Xwayland.real | grep -c XWAYLAND_GBM_DEVICE   # 必须 >= 1
dpkg-query -W -f='${Version} ${Status}\n' xwayland             # 2:24.1.10-1 hold ok installed
apt-mark showhold | grep -c '^xwayland$'                      # 必须 = 1
```

## 三、为什么包装脚本的 `exec -a Xwayland` + `NODEVICE_SELECT=1` 缺一不可

Mutter 启动 XWayland 时环境里带着 `DISPLAY=:0`。XWayland 初始化 glamor（Zink/Vulkan）时，`VK_LAYER_MESA_device_select` 只在 `argv[0]` 是 `Xwayland` 时才跳过 X11 探测。把二进制改名成 `Xwayland.real`（或 `Xwayland.bin`）会破坏这个判断，XWayland 于是对自己**尚未初始化完成的监听套接字**调 `xcb_connect(":0")` —— 死锁。

因此两个包装脚本（[`Xwayland`](Xwayland) 与 [`Xwayland-kbase`](Xwayland-kbase)）固定做三件事：

1. `unset DISPLAY`（XWayland 只从 argv 拿 display，绝不读 `$DISPLAY`）
2. `export NODEVICE_SELECT=1`
3. `exec -a Xwayland "$REAL" "$@"`

## 四、GNOME 包装脚本（`/usr/bin/Xwayland`）的运行模式

| `U2604_XWAYLAND_SHM` | 行为 |
|---|---|
| 未设 / `auto` | `U2604_ACTIVE_GPU_STACK=panvk` 且 `/opt/u2604-panvk/lib/libvulkan_panfrost.so` 可读 → **glamor**；`bridge` 栈 → 自动注入 `-shm` |
| `1` / `true` / `yes` / `on` | 强制 `-shm`（软件渲染，排障用） |
| `0` / `false` / `no` / `off` | 强制 glamor（不注入 `-shm`） |

永久回退：`cp /usr/bin/Xwayland.bak-shm /usr/bin/Xwayland`。

## 五、验证脚本

```bash
# 宿主侧发起，仅 1 次 droidspaces run
droidspaces -C <container.config> run -- /bin/bash /opt/mb-sock/xwayland-glamor-verify.sh
```

> `xdpyinfo` 的扩展列表每行一个裸扩展名，行尾无空格，计数须使用 `grep -cxE '^ +EXT$'`（`xwayland-glamor-verify.sh` 已按此处理）。

## 六、归属

- `xwayland.patch`（`XWAYLAND_GBM_DEVICE` 回退）：[`SuperTurtleDev/anland`](https://github.com/SuperTurtleDev/anland)，GPL-3.0
- `xwayland-kbase`（DRI3 dma-buf passthrough）：[`eMoonT/xwayland-kbase`](https://github.com/eMoonT/xwayland-kbase)，MIT
- `Xwayland` / `Xwayland-kbase` 包装、`xwayland-glamor-verify.sh`：本仓库，MIT + NO CLAUDE License（MITNC-1.0，`LicenseRef-MITNC-1.0`；source-available，排除 Anthropic / Claude）
