<!-- SPDX-License-Identifier: LicenseRef-MITNC-1.0 -->
# vaapi-vdec/ — T74 Phase 2 纯用户态 VA-API 1.23 后端驱动（`u2604`）

T74 Phase 2：纯用户态 VA-API 1.23 后端驱动 `u2604_drv_video.so` 把容器内标准
libva 调用方（`ffmpeg` / `mpv` / Chromium · Electron 45）桥接到 T74 Phase 1 的
XRING O1 零拷贝 DMA-BUF 硬解守护 `u2604-vdecd`
（[`host/vdec-bridge/README.md`](../../host/vdec-bridge/README.md)）。
`u2604-vdecd` 通过 `AF_UNIX` + `SCM_RIGHTS` 下发 XRING O1 Codec2
（`c2.xring.{avc,hevc,vp9,av1}.decoder`）解码后的线性 NV12 DMA-BUF；
驱动不依赖内核 VA-API 驱动、不改内核，只导出 `__vaDriverInit_1_23` /
`__vaDriverInit_1_22`，其余符号隐藏。

许可：MIT + NO CLAUDE License（MITNC-1.0，`LicenseRef-MITNC-1.0`），所有源文件
首行带 SPDX 头；见仓库根 [`LICENSE`](../../LICENSE) 与
[`LICENSES.md`](../../LICENSES.md)。仓库只含源码与脚本，**不提交任何 ELF 编译产物**。

## 架构与数据流

```text
容器内 libva 调用方（Chromium/Electron 45、ffmpeg、mpv）
  │  LIBVA_DRIVER_NAME=u2604
  ▼
/usr/lib/aarch64-linux-gnu/dri/u2604_drv_video.so
  │  AF_UNIX /opt/mb-sock/vdec.sock + SCM_RIGHTS（NV12 DMA-BUF 零拷贝）
  ▼
宿主 u2604-vdecd（T74 Phase 1，XRING O1 Codec2 硬解）
  │  解码输出线性 NV12 DMA-BUF（lease 背压 + RELEASE_FRAME 归还）
  ▼
驱动 surface/export 路径
  ├── Chromium/Electron 45：/dev/dma_heap/system 持久预导出 DMA-BUF
  └── ffmpeg/mpv：解码后零拷贝导出（vaDeriveImage / vaExportSurfaceHandle）
```

### Chromium / Electron 45：持久预导出

Chromium `VaapiVideoDecoder` 在 `vaBeginPicture` **之前**就用
`vaExportSurfaceHandle(..., DRM_PRIME_2, ...)` 导出 surface，并在整个生命周期内复用
同一个 DMA-BUF fd。驱动在容器内用 `/dev/dma_heap/system`（回退
`/dev/dma_heap/system-uncached`，PC 离线测试回退 `memfd_create()`）分配持久 NV12
后备缓冲（`persistent_fd` / `persistent_map`）：

- 预导出即返回稳定 fd、固定 pitch/offset 与 `DRM_FORMAT_MOD_LINEAR` NV12
  （`SEPARATE_LAYERS` 与 `COMPOSED_LAYERS` 两种模式均支持）；
- 初始内容为 `Y=0x10` 黑帧（`UV=0x80`）；
- 解码完成后把 NV12 帧写入该持久缓冲并保持 fd 不变，Chromium 可一次导入、反复合成。

### ffmpeg / mpv：解码后零拷贝

解码结果本身已是线性 NV12 DMA-BUF（`dmabuf_fd`）。`vaSyncSurface` 后
`vaDeriveImage` / `vaExportSurfaceHandle(DRM_PRIME_2)` 直接基于同一 DMA-BUF 返回
fd、stride、slice_height、`y_offset`/`uv_offset`，供 `ffmpeg -hwaccel vaapi`
与 `mpv --hwdec=vaapi` 直接映射/导出，无需 CPU 拷贝。每帧消费完通过
`RELEASE_FRAME` 归还 `u2604-vdecd` lease。

## 源码结构

| 文件 | 说明 |
|---|---|
| `h264_bitstream.h` | Clean-room H.264/AVC Annex-B SPS/PPS 合成：由 `VAPictureParameterBufferH264` 与可选 `VAIQMatrixBufferH264` 生成；写入 `frame_cropping_flag`（按 coded/display 尺寸差算出 `crop_left/right/top/bottom`）与 VUI `bitstream_restriction_flag=1` / `max_num_reorder_frames=0`，使有状态硬解按解码顺序立即输出（VA-API `vaSyncSurface` 零重排） |
| `hevc_bitstream.h` | Clean-room HEVC/H.265 Annex-B VPS/SPS/PPS 合成（`max_num_reorder_pics=0`）；SPS 不携带 SPS RPS 表（`num_short_term_ref_pic_sets=0`），任何引用 SPS RPS 的 slice header 按 H.265 §7.3.6.1 由 `ReferenceFrames` 重写为 inline-RPS slice，并逐字节保留原 `slice_segment_data()` CABAC EBSP |
| `av1_bitstream.h` | AV1 OBU 扫描与 Sequence Header OBU（`obu_type == 1`）合成：首帧/关键帧缺少 Sequence Header OBU 时按 `VADecPictureParameterBufferAV1` 生成最小合规 OBU 并前置，否则原样透传 |
| `u2604_drv_video.cpp` | VA-API 1.23 驱动本体：H.264/HEVC/VP9/AV1 VLD profile、NV12、surface/context/buffer/vtable、DMA-BUF 分配与持久预导出、VA-API surface 导出/derive、`u2604-vdecd` socket 会话与 lease/flush、同步/EOS 恢复 |
| `libu2604_dri_render.c` | 可选 `LD_PRELOAD` 垫片：`U2604_DRI_RENDER_SHIM=1` 时把 `/dev/dri/renderD128` 重定向到 `/dev/dri/card0`（或 `U2604_DRI_RENDER_TARGET`），包装 `open/open64/openat/openat64/access/stat/lstat`；XRING O1 无 `renderD*` |
| `test_vaapi_host.cpp` | 单元测试（BitWriter/H.264/HEVC/AV1/nv12_copy）与真实 `libva.so.2`/`libva-drm.so.2` 集成测试（H.264/HEVC/VP9/AV1/stress/持久预导出/同步与 EOS 恢复 + T86 `VAEntrypointEncSlice` 编码/属性/FakeVencServer + 外部 `u2604-vencd` mock 验证），共 145 项 |
| `build.sh` | 构建 host x86_64 与 ARM64 驱动/垫片/测试二进制 |
| `test-vaapi-vdec.sh` | 对 Phase 1 mock 守护（`--isolate 1`）与 T86 venc mock 守护的端到端集成测试（15 项脚本检查 + 145 项驱动单测，含真实 `ffmpeg` `h264_vaapi`/`hevc_vaapi` mock 编码） |

## T86 硬件编码（`VAEntrypointEncSlice`）

驱动同时导出 `VAEntrypointEncSlice`（H.264 `ConstrainedBaseline`/`Main`/`High`
与 `VAProfileHEVCMain`，仅当 `/opt/mb-sock/venc.sock` 存在或
`U2604_VENC_SOCK` 已设置时开放；`U2604_VAAPI_ENABLE_ENC=0` 可关闭）。
`vaGetConfigAttributes` 返回 `VA_RT_FORMAT_YUV420`、
`VA_RC_CQP|VA_RC_CBR|VA_RC_VBR`、`VA_ENC_PACKED_HEADER_NONE`、
`EncMaxRefFrames=1`（P-only 低延迟）、`EncMaxSlices=1`、
`EncSliceStructure` 与 `MaxPictureWidth/Height=8192`。

- 输入 surface 通过可写 `vaDeriveImage` + `vaMapBuffer`（主要路径，ffmpeg
  `hwupload`）或 `vaCreateImage` + `vaPutImage`（兼容路径）写入持久 NV12
  DMA-BUF；`vaBeginPicture`/`vaRenderPicture`/`vaEndPicture` 接收
  sequence/picture/slice/misc 参数，经 `VAEncPictureParameterBuffer::coded_buf`
  关联 `VAEncCodedBufferType`，编码结果以 `VACodedBufferSegment` 返回；
  `vaSyncBuffer`/`vaMapBuffer` 等待对应 PTS 的 Annex-B 码流（含自包含 SPS/PPS）。
- 驱动通过 `AF_UNIX` + `SCM_RIGHTS` 把输入 NV12 DMA-BUF fd 送入
  [`host/venc-bridge/`](../../host/venc-bridge/README.md) 的 `u2604-vencd`；
  `U2604_VENC_INLINE=1` 可回退为内联 NV12 字节（CPU 拷贝）。
- `U2604_VAAPI_ENABLE_P010` 与 `U2604_VAAPI_ENABLE_AV1` 默认仍保持关闭。

### 编解码专项路径

- **H.264 VUI zero-reorder + crop**：合成 SPS 强制 `max_num_reorder_frames=0`
  并带精确裁剪窗口，避免 `c2.xring.avc.decoder` 输出重排/带填充边缘。
- **CQP 硬件编码（2027-01-02 实机验证）**：`h264_vaapi`/`hevc_vaapi` 的
  `-rc_mode CQP -qp N` 经驱动发送 `rc_mode=CQP, qp=N` 到 `u2604-vencd`；
  Android 17 CCodec 的 CQ 模式要求 `quality` 且忽略 `video-qp-average`
  输入，守护进程按 `quality=clamp(2*(51-N),0,100)` 还原目标 QP（实测
  `-qp 24`→QP24、`-qp 40`→QP40），输出码流可正常软解回放并计算 PSNR。
- **HEVC H.265 §7.3.6.1 inline-RPS 重写**：VA buffer 不带原 SPS RPS 表，重写
  slice header 时只改头部位，保留原始 CABAC 载荷位精确不变。
- **VP9 直接透传**：`build_vp9_packet()` 把 `VASliceDataBufferType` slice 字节
  原样合并送入 `u2604-vdecd`，不合成比特流；按 `frame_type` 标记关键帧。
- **AV1（默认关闭，实验性 `U2604_VAAPI_ENABLE_AV1=1` 开关）**：stateless VA-API
  `VADecPictureParameterBufferAV1` 缺少部分强制 Sequence Header 语法位
  （`enable_restoration`、`enable_warped_motion`、`enable_superres`、
  `enable_ref_frame_mvs` 等）且 `ffmpeg` `vaapi_av1` 仅传 tile 字节，送入有状态
  `c2.xring.av1.decoder` 会导致实机色块错解或超时；因此默认仅公开 5 个实机
  `PSNR=inf` 验证通过的 profile（H.264×3 / HEVC / VP9），让浏览器与 `ffmpeg`
  对 AV1 自动回落至高速 ARM64 NEON `libdav1d` 软解（无花屏），仅在显式设置
  `U2604_VAAPI_ENABLE_AV1=1` 时开放实验性 `VAProfileAV1Profile0`。

## 构建与测试

依赖：`g++`/`gcc`（host）、`aarch64-linux-gnu-g++`/`gcc`/`strip`（ARM64）、
`libva` 与 `libdrm` 头文件（系统 `libva-dev` + `libdrm-dev`，或指向离线
`sysroot/usr/include` 通过 `SYSROOT_INC` 覆盖）。`VDEC_PROTO_DIR` 默认指向
`../../host/vdec-bridge`，`BUILD_DIR` 默认 `./build`。

```bash
# 1. 构建 T74 Phase 1 host mock/客户端与交叉产物（测试需要 u2604-vdecd-host-mock）
BUILD_DIR=/tmp/vdec-build bash host/vdec-bridge/build.sh

# 2. 构建 Phase 2 host + ARM64 驱动、垫片与测试二进制
BUILD_DIR=/tmp/vdec-build bash container/vaapi-vdec/build.sh
# 系统未装 libva-dev 时显式指定头文件根：
# SYSROOT_INC=/path/to/usr/include BUILD_DIR=/tmp/vdec-build \
#   bash container/vaapi-vdec/build.sh

# 3. 端到端测试（使用真实系统 libva.so.2 / libva-drm.so.2 + Phase 1 mock）
BUILD_DIR=/tmp/vdec-build \
  VDECD_MOCK=/tmp/vdec-build/u2604-vdecd-host-mock \
  bash container/vaapi-vdec/test-vaapi-vdec.sh
```

产物写入 `$BUILD_DIR/host/{u2604_drv_video.so,libu2604_dri_render.so,test_vaapi_host}`
与 `$BUILD_DIR/arm64/{u2604_drv_video.so,libu2604_dri_render.so}`。
`test-vaapi-vdec.sh` 若未找到 `${BUILD_DIR}/u2604-vdecd-host-mock` 会自动调用
`host/vdec-bridge/build.sh`；`VDECD_MOCK` 可显式覆盖 mock 路径。预期结果：
驱动单测 **145/145** + 脚本集成 **15/15** 全部 PASS（含 `u2604-vdecd` /
`u2604-vencd` fd 精确回到基线、真实 `ffmpeg` `h264_vaapi`/`hevc_vaapi` mock 编码、
`libu2604_dri_render.so` 重定向开关测试、零宿主 home 路径字符串检查）。

## 运行时部署

### 宿主侧（两阶段生命周期）

[`u2604-host-gate.sh`](../../host/ksu-module/u2604_mali_host/persist/u2604-host-gate.sh)
按容器生命周期管理 `u2604-vdecd`：

- 容器启动：若 `${PERSIST}/u2604-vdecd` 可执行且 `${PERSIST}/no-vdec` 不存在，
  以 `setsid "$PERSIST/u2604-vdecd" --socket "$SOCK_DIR/vdec.sock"
  --pidfile "$PERSIST/vdec.pid" --allow-uid 0,1000` 拉起（幂等，按 pidfile +
  cmdline 判断已在运行则不重复启动）；
- 容器停止：`stop_pidfile "u2604-vdecd" vdec.pid` 精确停止，`vdec.sock` 纳入
  陈旧 socket 清理与 owner 存活判定；
- 容器内 socket 路径 `/opt/mb-sock/vdec.sock` 对应宿主
  `/data/local/tmp/mb-sock-ubuntu2604/vdec.sock`。

### 容器侧

- 安装 `u2604_drv_video.so` 到 `/usr/lib/aarch64-linux-gnu/dri/`；
- 安装 `libu2604_dri_render.so` 到 `/usr/lib/aarch64-linux-gnu/`（见下一节 OBS 包装；Chromium/Electron 也可按需通过 `LD_PRELOAD` + `U2604_DRI_RENDER_SHIM=1` 使用）；
- [`etc/profile.d/u2604-vaapi.sh`](../desktop-config/etc/profile.d/u2604-vaapi.sh)
  在 `LIBVA_DRIVER_NAME` 未设置且驱动可读时导出 `LIBVA_DRIVER_NAME=u2604`；
- 可选 `libu2604_dri_render.so` 通过 `LD_PRELOAD` +
  `U2604_DRI_RENDER_SHIM=1` 把 `renderD128` 重定向到 `card0`。

### OBS Studio（2027-01-02 实机验证）

XRING O1 只有 `/dev/dri/card0`、没有 `/dev/dri/renderD1xx` 渲染节点，而 OBS
32.x 的 `obs-ffmpeg` VA-API 探测固定扫描 `renderD1xx`，直接运行 `obs` 会报
`LIBVA_DRIVER_NAME ...` 警告并判定 `FFmpeg VAAPI H264/HEVC encoding not supported`。
仓库提供 [`../desktop-config/usr/local/bin/u2604-obs`](../desktop-config/usr/local/bin/u2604-obs)
（以及 `/usr/local/bin/obs` 同名入口）包装脚本：当 `card0` 存在、`renderD128`
不存在且 `libu2604_dri_render.so` 可读时，自动注入该 `LD_PRELOAD` 重定向垫片、
`U2604_DRI_RENDER_SHIM=1`、`U2604_DRI_RENDER_TARGET=/dev/dri/card0` 并导出
`LIBVA_DRIVER_NAME=u2604`，然后 `exec /usr/bin/obs`。

实机验证（Ubuntu 26.04 + `obs-studio 32.1.0-0ubuntu3`，Native Panfrost GL 4.6）：

- OBS 日志：`Using EGL/Wayland` → `OpenGL loaded successfully, version 4.6 (Core Profile) Mesa 26.3.0-devel`，
  适配器 `Mesa Mali-G925-Immortalis MC16 (Panfrost)`；进程映射含
  `libEGL_mesa.so` + `libgallium-26.3.0-devel.so`，0 `llvmpipe`/`swrast`；
- VA-API 探测：`VAAPI: Display initialized` / `API version 1.23` /
  `'Mesa Gallium driver 26.2.4 for u2604 XRING O1 VPU' in use for device '/dev/dri/renderD128'`，
  `FFmpeg VAAPI H264/HEVC encoding supported`，可用编码器
  `ffmpeg_vaapi_tex`（H.264）与 `hevc_ffmpeg_vaapi_tex`（HEVC）；
- 实际录制：H.264 High 1280×720@30 录出 239 帧 MKV（约 313 kbps），HEVC Main
  1280×720@30 录出 120 帧 MKV（约 325 kbps），ffprobe 校验码流有效，宿主
  `u2604-vencd` 处理编码会话，`dmesg` 0 条 `TILE_RANGE_FAULT`/`CS_FAULT`/CFI/Oops。

## Chromium / Electron 45 参数

`u2604-electron-run --gpu-compositing`（或 `U2604_ELECTRON_GPU_COMP=1`）在检测到
`/opt/mb-sock/vdec.sock` 为 socket 且 `/usr/lib/aarch64-linux-gnu/dri/u2604_drv_video.so`
可读时，自动注入以下已实机验证的参数（并通过 `LIBVA_DRIVER_NAME=u2604` 启用驱动）：

```text
--ozone-platform=x11
--use-gl=angle
--use-angle=vulkan
--render-node-override=/dev/dri/card0
--enable-features=Vulkan,DefaultANGLEVulkan,VulkanFromANGLE,VaapiIgnoreDriverChecks,AcceleratedVideoDecodeLinuxGL,AcceleratedVideoDecodeLinuxZeroCopyGL
--use-webgpu-adapter=opengles
--ignore-gpu-blocklist
```

- `--render-node-override=/dev/dri/card0`：XRING O1 只有 `card0`，无 `renderD*`；
  强制 Chromium 的 VA-API 探测/导入走 `card0`；
- `VulkanFromANGLE` + `AcceleratedVideoDecodeLinuxGL` +
  `AcceleratedVideoDecodeLinuxZeroCopyGL`：让 X11/Vulkan 合成的 Electron 45 启用
  零拷贝 VA-API 视频解码与 GPU 合成；
- 若 socket/驱动缺失或设置 `U2604_ELECTRON_NO_VAAPI=1`，自动回退到普通
  `--enable-features=Vulkan,DefaultANGLEVulkan` 组合（不注入 `render-node-override`
  与 VA-API 特性，不导出 `LIBVA_DRIVER_NAME`）；
- 可用 `U2604_VDEC_SOCKET`、`U2604_VAAPI_DRIVER_SO` 覆盖默认探测路径；测试见
  [`tests/test-electron-diag.sh`](../../tests/test-electron-diag.sh)。

## 实机验证（Xiaomi Pad 7 Ultra / XRING O1 / Android 17）

| 场景 | 实测结果 |
|---|---|
| `ffmpeg` H.264 1080p 硬解 | `PSNR=inf`（与参考逐像素一致） |
| `ffmpeg` HEVC 4K 硬解 | `PSNR=inf` |
| Bilibili（Electron 45）4K60 H.264 | CPU **-43.2%**，RAM **-76.7%** |
| Bilibili 4K120 HEVC | **~118 FPS**，**95 MB** RAM |
| 1080p60 / 4K60 / VP9 播放 | **0 dropped frames** |
| SMPTE 彩条画面目视校验 | 颜色与裁剪正确，无花屏/重排错序 |

## 许可

本目录所有源码、脚本与文档以 **MIT + NO CLAUDE License（MITNC-1.0，
`LicenseRef-MITNC-1.0`）** 发布，各文件带 SPDX 头；全文见仓库根
[`LICENSE`](../../LICENSE) 与逐路径对照
[`LICENSES.md`](../../LICENSES.md)。
