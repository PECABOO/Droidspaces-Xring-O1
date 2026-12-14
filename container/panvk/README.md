# `container/panvk/` — Mesa `kbase-20261208` (PanVK + Zink & Native Panfrost)

> **License / 许可证**:
> - `patches-kbase-20261208/*.patch` & `patches/*.patch`: `SPDX-License-Identifier: MIT` (upstream `Alhkxsj/mesa` + XRING O1 patches)
> - `u2604-gpu-stack`, `panvk-run`, `panfrost-run`: `GPL-3.0-or-later` (see [../../LICENSES.md](../../LICENSES.md))

## 目录内容

| 路径 | 说明 |
|---|---|
| [`patches-kbase-20261208/`](patches-kbase-20261208/) | v1.2.0 统一基线（`Alhkxsj/mesa` `main` @ `kbase-20261208` / `d7d33b99` + XRING O1 PanVK/Native Panfrost P0+P1 共 12 个 MIT 补丁） |
| [`patches/`](patches/) | v1.1.0 早期参考补丁（5 个 MIT 补丁，保留供对照） |
| [`u2604-gpu-stack`](u2604-gpu-stack) | 容器内 GPU 栈切换命令（`status` / `panvk` / `panfrost` / `bridge`） |
| [`panvk-run`](panvk-run) | 隔离运行包装：PanVK + Zink/kopper 栈（`/opt/u2604-panvk`） |
| [`panfrost-run`](panfrost-run) | 隔离运行包装：Native Gallium Panfrost（GL/GLES 直驱 `/dev/mali0`）+ PanVK（Vulkan） |

---

## 一、补丁栈说明（`patches-kbase-20261208/`）

基线为 [`Alhkxsj/mesa`](https://github.com/Alhkxsj/mesa) 的 `kbase-20261208` 标签（commit `d7d33b99`），依次叠加 12 个补丁：

1. `0001` — `panfrost/kbase`: 放开 `shader_present` 核心数校验至 `>= 10`（适配 XRING O1 Mali-G925-Immortalis MC16，`0x5770677`）
2. `0002` — `panvk/wsi`: 修复 kbase 原生 WSI（`panvk_kbase_wsi_mode`）空指针段错误并保持实例/设备扩展一致
3. `0003` — `glx`: 为 `libglx` 补齐 `dep_xcb_glx` 依赖
4. `0004` — `panfrost/kbase`: 在 16 核 G925 上跳过 112 字节 `CSG_CREATE` 探测并按上下文缓存 `ENOTTY`
5. `0005` — `egl`: 在启用 `HAVE_ZINK` 时暴露 EGL device（修复 Chromium ANGLE 枚举）
6. `0006` — `panfrost/kbase`: 保持 AArch64 `WFE` 等待为显式 `opt-in`（`PANVK_KBASE_WAIT_WFE=1` 才启用，默认 `0`）
7. `0007` — `xring-o1`: Native Panfrost on kbase 的 Wayland + `zwp_linux_dmabuf_v1` 零拷贝支持
8. `0008` — `xring-o1`: P0 异步 KCPU `sync_file` present sync，并在 `SwapInterval=0` 时跳过 `wl_display_sync`
9. `0009` — `xring-o1`: `kbase_csf_test.c` 的 `ppoll` 竞态与 WFE opt-in 单元测试增量
10. `0010` — `xring-o1`: 为 Valhall v13+ 正确填充 `DCD_FLAGS_2`（HSR 寄存器位，不再整字段清零；可用 `PANFROST_KBASE_NO_HSR_DCD2=1` 回退）
11. `0011` — `xring-o1`: P0 导出/导入 kbase `sync_file` fence（`PANFROST_KBASE_SYNC_FD`，默认启用）
12. `0012` — `xring-o1`: P1-A KCPU `CQS_WAIT` + `FENCE_SIGNAL` 批量入队（`PANFROST_KBASE_KCPU_BATCH`，内核不支持时自动回落双次入队）与 P1-B 非 OOM 快路径放宽至 4K（`PANFROST_KBASE_FAST_BATCH_4K`，默认 `4096`）

---

## 二、从源码构建（容器内 ARM64）

所有构建产物均安装到独立前缀（`/opt/u2604-panvk` 或 `/opt/u2604-panfrost-exp`），不覆盖系统 `/usr/lib/aarch64-linux-gnu/` 下的发行版 Mesa。

### 1. 拉取基线并应用补丁

```bash
git clone https://github.com/Alhkxsj/mesa.git mesa-kbase
cd mesa-kbase
git checkout kbase-20261208   # commit d7d33b99
git am /path/to/container/panvk/patches-kbase-20261208/*.patch
# 若用 patch -p1:
# for p in /path/to/container/panvk/patches-kbase-20261208/*.patch; do patch -p1 < "$p"; done
```

### 2. 构建 PanVK + Zink/kopper 栈（`/opt/u2604-panvk`）

```bash
meson setup build-panvk . \
  -Dprefix=/opt/u2604-panvk \
  -Dlibdir=lib \
  -Dplatforms=wayland,x11 \
  -Dvulkan-drivers=panfrost \
  -Dgallium-drivers=zink \
  -Dpan-kmod-backends=kbase,panthor \
  -Dopengl=true -Dgles1=enabled -Dgles2=enabled -Degl=enabled \
  -Dglx=dri -Dglvnd=enabled -Dglvnd-vendor-name=mesa \
  -Dllvm=enabled -Dgbm=enabled -Dxmlconfig=enabled \
  -Dvalgrind=disabled -Dbuild-tests=true \
  -Dbuildtype=debugoptimized -Doptimization=3 -Db_ndebug=true

ninja -C build-panvk -j"$(nproc)"
meson test -C build-panvk --suite pan-kmod-host --print-errorlogs
meson install -C build-panvk --no-rebuild
ln -sfn /opt/u2604-panvk/lib/libvulkan_panfrost.so /opt/u2604-panvk/libvulkan_panfrost.so
```

安装后生成 `/opt/u2604-panvk/panfrost_icd.aarch64.json`，将 `library_path` 指向 `/opt/u2604-panvk/libvulkan_panfrost.so`（与 [`panvk-run`](panvk-run) 保持一致）。

### 3. 构建 Native Gallium Panfrost 栈（`/opt/u2604-panfrost-exp`）

同一份源码树可同时编出直驱 `/dev/mali0` 的 Native Gallium Panfrost（Vulkan 仍走 `/opt/u2604-panvk`）：

```bash
meson setup build-panfrost . \
  -Dprefix=/opt/u2604-panfrost-exp \
  -Dlibdir=lib \
  -Dplatforms=wayland,x11 \
  -Dvulkan-drivers=panfrost \
  -Dgallium-drivers=panfrost \
  -Dpan-kmod-backends=kbase \
  -Dopengl=true -Dgles1=enabled -Dgles2=enabled -Degl=enabled \
  -Dglx=dri -Dglvnd=enabled -Dglvnd-vendor-name=mesa \
  -Dllvm=enabled -Dgbm=enabled -Dxmlconfig=enabled \
  -Dvalgrind=disabled -Dbuild-tests=true \
  -Dbuildtype=debugoptimized -Doptimization=3 -Db_ndebug=true

ninja -C build-panfrost -j"$(nproc)"
meson test -C build-panfrost --suite pan-kmod-host --print-errorlogs
meson install -C build-panfrost --no-rebuild
```

> 注：Ubuntu 26.04 缺少部分可选开发包时，可在 `/opt/u2604-panvk/pkgconfig` 下补充对应 `.pc` 并传入 `-Dpkg_config_path=...`。`pan-kmod-host` 单元测试套在 `kbase-20261208` + P0/P1 下为 87/87 PASS。

---

## 三、运行时切换与调试环境变量

```bash
# 查看当前桌面 GPU 栈与 gnome-shell 实际映射
u2604-gpu-stack status

# 切换桌面栈并重启会话（三选一）
sudo u2604-gpu-stack panvk     # PanVK + Zink/kopper
sudo u2604-gpu-stack panfrost  # Native Gallium Panfrost + PanVK
sudo u2604-gpu-stack bridge    # 回退栈

# 单应用隔离运行
panvk-run glxinfo -B
panfrost-run glxinfo -B
```

常用调试开关：

| 变量 | 默认值 | 说明 |
|---|---|---|
| `PANVK_KBASE_DEVICE` / `PANFROST_KBASE_DEVICE` | `/dev/mali0` | kbase 设备节点 |
| `PAN_KMOD_RESTRICT_TO_BACKENDS` | `kbase` | 限制 `pan_kmod` 后端 |
| `PANVK_KBASE_DRI3_IDLE_FENCE` | `1` | XWayland DRI3/Present 空闲同步围栏 |
| `PANVK_KBASE_WAIT_WFE` | `0` | 仅设为 `1` 时启用 AArch64 WFE 等待 |
| `PANFROST_KBASE_SYNC_FD` | `true` | P0 `sync_file` 异步导入导出 |
| `PANFROST_KBASE_KCPU_BATCH` | `true` | P1-A KCPU 双命令批量入队 |
| `PANFROST_KBASE_FAST_BATCH_4K` | `true` | P1-B 非 OOM 快路径 4K 阈值 |
| `PANFROST_KBASE_NO_HSR_DCD2` | `false` | 设为 `1` 可禁用 `DCD_FLAGS_2` HSR 编程 |
