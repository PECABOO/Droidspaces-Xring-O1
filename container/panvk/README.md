# `container/panvk/` — Mesa `kbase-20261208` / `main@cf5d55b6f4` (PanVK + Zink & Native Panfrost)

> **License / 许可证**:
> - `patches-kbase-20261218/*.patch`, `patches-kbase-20261208/*.patch` & `patches/*.patch`: `SPDX-License-Identifier: MIT` (upstream `Alhkxsj/mesa` + XRING O1 patches)
> - `u2604-gpu-stack`, `panvk-run`, `panfrost-run`: `MIT + NO CLAUDE License` (MITNC-1.0, `LicenseRef-MITNC-1.0`; source-available, excludes Anthropic / Claude) (see [../../LICENSES.md](../../LICENSES.md))

## 目录内容

| 路径 | 说明 |
|---|---|
| [`patches-kbase-20261218/`](patches-kbase-20261218/) | **v1.2.7 新基线 + v1.2.9 加固**（`Alhkxsj/mesa` `main@cf5d55b6f4` + 7 个 MIT 补丁：3 个重基补丁 + 0004/0005/0006 clean-room PanVK 补丁 + 0007 Panfrost 防 `TILE_RANGE_FAULT` 加固；原 `0007`/`0008` 与 `kbase-20261208` 的 12 个补丁中 9 个已合入上游并退休；合并 `dimensity-9300-fullstack`，同包内置 PanVK+Zink GL 4.6 与 Native Panfrost GL 4.6） |
| [`patches-kbase-20261208/`](patches-kbase-20261208/) | v1.2.0 统一基线（`Alhkxsj/mesa` `main` @ `kbase-20261208` / `d7d33b99` + XRING O1 PanVK/Native Panfrost P0+P1 共 12 个 MIT 补丁） |
| [`patches/`](patches/) | v1.1.0 早期参考补丁（5 个 MIT 补丁，保留供对照） |
| [`u2604-gpu-stack`](u2604-gpu-stack) | 容器内 GPU 栈切换命令（`status` / `panvk` / `panfrost` / `bridge`） |
| [`panvk-run`](panvk-run) | 隔离运行包装：PanVK Vulkan 1.4 + Zink/kopper 栈（`/opt/u2604-panvk`） |
| [`panfrost-run`](panfrost-run) | 隔离运行包装：Native Gallium Panfrost（GL 4.6，优先统一前缀 `/opt/u2604-panvk`，旧 `/opt/u2604-panfrost-exp` 回退）+ PanVK（Vulkan） |

---

## 零、`main@cf5d55b6f4` 7 补丁系列（`patches-kbase-20261218/`，v1.2.7+ / v1.2.9+）

上游 [`Alhkxsj/mesa`](https://github.com/Alhkxsj/mesa) 的 `main` 已推进到
`cf5d55b6f4`（合并 `dimensity-9300-fullstack`；同包内置 PanVK+Zink GL 4.6 与 Native Panfrost GL 4.6，`loader_kbase_prefer_panfrost()` 默认已改为原生 Panfrost）。桌面默认配置 `GPU_STACK=panfrost`（`MESA_LOADER_DRIVER_OVERRIDE=panfrost` + `GALLIUM_DRIVER=panfrost` + `PANFROST_KBASE_GL_DEFAULT=panfrost`，GTK4 通过 `GSK_RENDERER=gl` 走 Native Panfrost GL 4.6），同时保留 `GPU_STACK=panvk`（PanVK+Zink）与 `panvk-run` 作为即时回退；Vulkan 始终走 PanVK Vulkan 1.4。
对比 `d7d33b99..cf5d55b6f4` 后确认：**`patches-kbase-20261208/` 的 12 个补丁中
有 9 个已合入 / 被上游等价实现覆盖**，且原 `0007`（tiler heap drain）与 `0008`（`PANVK_KBASE_DIAG_CSF`）亦已正式合入上游主线并退休。因此新基线保留 6 个重基后的干净 MIT 补丁（`0001`–`0003` 重基补丁 + `0004`–`0006` clean-room PanVK 修正补丁）；v1.2.9 追加第 7 个 clean-room 加固补丁 `0007-panfrost-defensive-tile-range-fault-hardening.patch`（面向 release/NDEBUG 构建，防止空/反向 batch 边界或 `KHR_partial_update` 损坏区域编程 `BBOX_MIN > BBOX_MAX` 触发 `TILE_RANGE_FAULT (CS_FAULT 0x59)`，并为 fullscreen blitter 路径补上全裁剪 scissor 早退）：

| 补丁 | 对应旧补丁 | 说明 |
|---|---|---|
| `0001-panfrost-kbase-skip-112-byte-CSG_CREATE-probe-on-16-.patch` | 旧 `0004` | 16 核 G925（`PAN_PROD_ID(13, 8, 0)`）自动跳过 `0xc070803a` 112 字节 `CSG_CREATE` 探测，保留 `PANVK_KBASE_CSG_CREATE_1_18=0/1` 覆盖与单元测试 |
| `0002-xring-o1-export-and-import-kbase-sync_file-fences.patch` | 旧 `0011` | P0：导出/导入 kbase `sync_file` fence（`PANFROST_KBASE_SYNC_FD`，默认启用；`=0` 回退旧路径） |
| `0003-xring-o1-batch-KCPU-fence-export-widen-non-OOM-fast-.patch` | 旧 `0012` | P1-A：`CQS_WAIT` + `FENCE_SIGNAL` 单 ioctl 批量入队（`PANFROST_KBASE_KCPU_BATCH`，内核不支持自动回落双次入队）；P1-B：非 OOM 快路径放宽至 4096×4096（`PANFROST_KBASE_FAST_BATCH_4K`） |
| `0004-panvk-emit-fragment-job-for-resolve-only-empty-rende.patch` | — | `CmdEndRendering2KHR` 将活动的 tile-internal resolve 目标视为需要 FBD/fragment job，修复仅 resolve 的空 render pass 不发射 fragment job |
| `0005-panvk-kbase-gate-VK_EXT_multisampled_render_to_singl.patch` | — | 以 `PANVK_KBASE_MSRTSS`（默认 Android 开、非 Android 关，`=1/0` 覆盖）在 `apiVersion1.4` 上同时门控 `VK_EXT_multisampled_render_to_single_sampled` 扩展与 `multisampledRenderToSingleSampled` 特性，并补齐能力单测 |
| `0006-panvk-kbase-add-PANVK_KBASE_WLS_PAD-guard-for-small-.patch` | — | 以 `PANVK_KBASE_WLS_PAD` 对 `0 < wls_size <= 4096` 的小型 compute WLS 分配按 `pan_wls_adjust_size(wls_size) * 2` 填充，保持 WLS 缓存键一致 |
| `0007-panfrost-defensive-tile-range-fault-hardening.patch` | — | release/NDEBUG 防御性加固：`panfrost_batch_union_scissor()` 忽略空/反向矩形、`panfrost_batch_to_fb_info()` 仅在交集非空时收窄 `draw_extent`、`emit_fragment_job()` 将空/反向 bbox 钳制到帧缓冲内 1×1、`panfrost_draw_fullscreen()` 在 `scissor_culls_everything` 时早退，消除 `TILE_RANGE_FAULT`（`CS_FAULT 0x59`） |

作者 / 提交者统一为 `PECABOO <227432649+PECABOO@users.noreply.github.com>`。
`patches-kbase-20261208/` 保持原样作为 v1.2.0 历史基线，不删除、不改写。

> 说明：v1.2.9 发布载荷沿用 `main@cf5d55b6f4` 的 6 补丁 Mesa 二进制；`0007` 已同步进本仓库补丁镜像，供后续重新构建 Mesa 时一并应用。

```bash
git clone https://github.com/Alhkxsj/mesa.git mesa-next
cd mesa-next
git checkout cf5d55b6f4   # main@cf5d55b6f4
for p in /path/to/container/panvk/patches-kbase-20261218/*.patch; do
    patch -p1 < "$p"
done
```

对应的实验性 aarch64 产物（独立前缀 `/opt/u2604-mesa-next-exp/`，不覆盖系统 Mesa 或
`/opt/u2604-panvk`）在 Release 中以可选附件 `u2604-mesa-next-exp.tar.zst` 提供。

---

## 一、旧基线补丁栈说明（`patches-kbase-20261208/`，保留作历史对照）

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

### 1. 拉取基线并应用补丁（v1.2.0 / `kbase-20261208` 历史路径）

```bash
git clone https://github.com/Alhkxsj/mesa.git mesa-kbase
cd mesa-kbase
git checkout kbase-20261208   # commit d7d33b99
for p in /path/to/container/panvk/patches-kbase-20261208/*.patch; do
    patch -p1 < "$p"
done
```

> v1.2.7 起推荐使用上面的 `main@cf5d55b6f4` + `patches-kbase-20261218/` 7 补丁系列；
> 本节保留用于复现 v1.2.0 基线或对照旧补丁。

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
| `PANVK_KBASE_MSRTSS` | Android `1` / 非 Android `0` | 在 `apiVersion1.4` 上启用 `VK_EXT_multisampled_render_to_single_sampled`；`=1/0` 显式覆盖 |
| `PANVK_KBASE_WLS_PAD` | Android `0` / 非 Android `1` | 对 `0 < wls_size <= 4096` 的小型 compute WLS 分配填充至 `pan_wls_adjust_size(wls_size) * 2` |
| `PANVK_KBASE_DIAG_CSF` | `0` | 设为 `1` 时打印 kbase CSG 队列组错误句柄、类型与原始载荷（`main@cf5d55b6f4` 已合入上游） |
| `PANFROST_KBASE_GL_DEFAULT` | `panfrost`（上游/桌面默认） / `zink`（`panvk-run` 回退） | 无 `MESA_LOADER_DRIVER_OVERRIDE` 时的 GL 兜底驱动；桌面 `panfrost` 栈与 `panfrost-run` 设为 `panfrost`，`panvk-run` 设为 `zink` |
| `PANFROST_KBASE_SYNC_FD` | `true` | P0 `sync_file` 异步导入导出 |
| `PANFROST_KBASE_KCPU_BATCH` | `true` | P1-A KCPU 双命令批量入队 |
| `PANFROST_KBASE_FAST_BATCH_4K` | `true` | P1-B 非 OOM 快路径 4K 阈值 |
| `PANFROST_KBASE_NO_HSR_DCD2` | `false` | 设为 `1` 可禁用 `DCD_FLAGS_2` HSR 编程 |
