# vdec-bridge/ — XRING O1 跨容器零拷贝 DMA-BUF 硬件视频解码桥

T74 Phase 1：Android 宿主守护进程 `u2604-vdecd` 使用 XRING O1 Codec2 硬件解码器
（`c2.xring.{avc,hevc,av1,vp9}.decoder`）解码，经 `AImageReader` 导出线性 NV12
DMA-BUF，再通过 `AF_UNIX` + `SCM_RIGHTS` 把 fd 零拷贝传给 Droidspaces 容器内客户端
`u2604-vdec-client`。客户端 `mmap` 消费并立即归还 lease。

许可：MIT + NO CLAUDE License（MITNC-1.0，`LicenseRef-MITNC-1.0`，基于 MIT 的
source-available 许可，排除 Anthropic / Claude 及其关联方；各源文件带 SPDX 头；见仓库根
[`LICENSE`](../../LICENSE) 与 [`LICENSES.md`](../../LICENSES.md)）。仓库只含源码与脚本，
**不提交任何 ELF 编译产物**。

## 架构

```text
host/vdec-bridge/
├── u2604_vdec_proto.h      # 共享协议头：帧格式、结构体、SCM_RIGHTS 收发辅助
├── u2604-vdecd.cpp         # 宿主守护：Android Codec2 后端 + host x86_64 mock 后端
├── u2604-vdec-client.cpp   # 容器客户端：Annex-B/IVF 解复用、mmap 校验、NV12 导出
├── test_vdec_raw.py        # 合成码流生成器 + 原始协议/背压/flush/鉴权测试
├── build.sh                # 交叉编译与二进制元数据校验
└── test-vdec-bridge.sh     # 152 项端到端集成测试（isolate 0 与 isolate 1）
```

数据流：

```text
容器内 client ──OPEN/PACKET──▶ u2604-vdecd (Android 宿主)
                                  │ AMediaCodec / Codec2 c2.xring.*.decoder
                                  │ 异步回调仅入有界队列；feeder/output 专职线程
                                  │ 调用 AMediaCodec_* / AImageReader_* API
                                  ▼
                                AImageReader (YUV_420_888, GPU_SAMPLED_IMAGE
                                  | CPU_READ_OFTEN, maxImages=10)
                                  ▼
                                线性 NV12 DMA-BUF
                                  │ FRAME + SCM_RIGHTS fd (AF_UNIX SOCK_STREAM)
                                  ▼
容器内 client ──mmap(PROT_READ)+DMA_BUF_IOCTL_SYNC+抽样 luma 校验──▶ RELEASE_FRAME
```

- 背压：`VDEC_MAX_IN_FLIGHT=6`。宿主在调用 `AMediaCodec_releaseOutputBuffer(render=true)`
  之前等待空闲 lease 槽位，保证 10-image `AImageReader` 不会因客户端停顿而丢帧；
  客户端并发 sender/receiver，避免 6 帧在途时双向阻塞。
- 解码器输出格式以 `AMediaCodec_getOutputFormat()` 实际返回的
  `width/height/stride/slice_height` 为准，在 `OPEN_OK` 中回传。
- host 构建（`U2604_VDEC_MOCK_BACKEND=1`）用 `memfd_create()` 模拟解码器输出，
  复用完全相同的 socket / `SO_PEERCRED` / 帧协议 / lease / 背压 / flush 状态机，
  供 PC 侧离线测试。

## 线协议

传输为 `AF_UNIX SOCK_STREAM`：固定 16 字节小端头（`magic=0x43454456` 即 `"VDEC"`、
`version=1`、`type`、`payload_len`、`flags`）后跟负载。选择 `SOCK_STREAM` 是因为
4K 关键帧可超过 64 KiB 的 `SOCK_SEQPACKET` 单消息上限。单包上限 16 MiB，`OPEN`
内联 CSD 上限 1 MiB。

| 类型 | 方向 | 负载与语义 |
|---|---|---|
| `OPEN` (1) | client → host | `codec_id`（AVC/HEVC/AV1/VP9）、`width`、`height`、`low_latency`、`csd_len` + 内联 Annex-B CSD；AVC 拆 SPS/PPS 为 csd-0/csd-1，HEVC 拆 VPS/SPS/PPS 为 csd-0 |
| `OPEN_OK` (2) | host → client | 实际 `width`、`height`、`stride`、`slice_height`、`fourcc=NV12`、`max_in_flight` |
| `PACKET` (3) | client → host | `pts_us`、`pkt_flags`（KEYFRAME/CONFIG/EOS）+ 压缩码流字节 |
| `FRAME` (4) | host → client | 56 字节元数据（`frame_id`、`pts_us`、几何、`y_offset`、`uv_offset`、`dmabuf_size`、`frame_flags`）+ **恰好 1 个 `SCM_RIGHTS` DMA-BUF fd** |
| `RELEASE_FRAME` (5) | client → host | `frame_id`，归还 lease 槽位 |
| `FLUSH` (6) / `FLUSH_OK` (7) | 双向配对 | `flush_id`；宿主异步执行 `AMediaCodec_flush()` + `start()` |
| `EOS` (8) | host → client | 可选统计（`frames_sent` / `frames_released`） |
| `ERROR` (9) | host → client | `err_code` + 120 字节 NUL 结尾 ASCII 消息 |

鉴权：连接建立后用 `SO_PEERCRED` 检查 UID 白名单（`--allow-uid`，默认 `0,1000`），
未授权返回 `VDEC_ERR_UNAUTHORIZED (2)` 并关闭；超过 `--max-sessions` 返回
`VDEC_ERR_BUSY (7)`。`--socket-mode` 默认 `0666`（可用 `--world-rw` 显式指定）。

## 每会话 `--isolate 1` worker 隔离

Android 17 上 libmediandk/Codec2 在 `AMediaCodec_delete()` /
`AImageReader_delete()` 之后，解码进程内创建的 ashmem 等 fd 并不总能随会话释放
回内核；若长驻多会话 daemon 在同进程内反复创建/销毁解码器，fd 与关联内存会持续
滞留累积。

`--isolate 1`（Android 构建默认开启；host mock 默认 0，测试两种模式都跑）：

- 父进程是单线程 `poll` 事件循环（监听 socket + 信号 pipe），只做 `accept4()`、
  `SO_PEERCRED` 鉴权、`max_sessions` 限制（含先 reap 再判忙）和 worker 管理。
- 每个通过鉴权的连接 `fork()` + `execv("/proc/self/exe", {"--worker-fd","3",...})`
  （回退 `argv[0]`）派生独立 worker 进程。子进程把 client fd `dup2` 到 3、清除
  `FD_CLOEXEC`、用 `close_range`（回退循环 `close()`）关闭所有 `fd >= 4`，
  只继承 stdio + client fd（4 个 fd），单独服务一个会话。
- worker 结束即退出，内核一次性回收该会话的 Codec2/ashmem/DMA-BUF 全部 fd；
  父进程 reap worker，fd 基线不增长。
- 父进程收到 `SIGTERM`/`SIGINT` 时先对全部 worker 发 `SIGTERM`，等待 500 ms 后
  对残留者 `SIGKILL` 并 reap，再清理 socket 与 pidfile。

`--isolate 0` 为原有进程内多线程模式，保留用于 host 对照测试。

## 构建

依赖：`g++`、`aarch64-linux-gnu-g++`、`aarch64-linux-gnu-strip`、Android NDK
r27c（`aarch64-linux-android35-clang++`、`llvm-strip`）、`file`、`readelf`、
`strings`、`sha256sum`。

NDK 根目录探测顺序：`ANDROID_NDK_HOME` → `NDK_ROOT` →
`${HOME}/opt/android/android-ndk-r27c`。`BUILD_DIR` 默认 `./build`，可覆盖：

```bash
bash host/vdec-bridge/build.sh
BUILD_DIR=/tmp/vdec-build bash host/vdec-bridge/build.sh
```

产物全部写入 `BUILD_DIR`：

| 二进制 | 目标 | 用途 |
|---|---|---|
| `u2604-vdecd-host-mock` | x86_64 host | mock 后端守护，PC 集成测试 |
| `u2604-vdec-client-host` | x86_64 host | 客户端，PC 集成测试 |
| `u2604-vdecd-aarch64` | Android ARM64 API 35 | 宿主硬解守护（stripped，动态链接 libmediandk/libandroid/libnativewindow，静态 libstdc++） |
| `u2604-vdec-client-linux-aarch64` | Linux ARM64 glibc | 容器客户端（stripped，静态 libstdc++/libgcc） |

构建脚本会校验架构、strip 状态、`NEEDED` 库，并检查产物不含构建机 home 路径。
这些二进制不进入 git。

## 测试

```bash
BUILD_DIR=/tmp/vdec-build bash host/vdec-bridge/test-vdec-bridge.sh
```

需要 `python3`。测试共 152 项检查，覆盖：

- `--isolate 0` 与 `--isolate 1` 两套完整套件：合成 AVC/HEVC Annex-B 与
  AV1/VP9 IVF；客户端 mmap、非零帧、背压窗口、lease 归还、fd 泄漏、NV12 导出
  （文件 / stdout）。
- 原始协议：超大包、背压上限、flush、客户端突然断开、`max_sessions` 忙拒绝、
  `SO_PEERCRED` 未授权拒绝、错误负载。
- 隔离模式：父进程单线程（`Threads=1`）、父进程 fd 精确回到基线、worker 仅
  4 个 fd、子进程清理、父进程带活跃 worker 的 `SIGTERM` 干净退出。

## 实机验证（XRING O1）

Android 17（Xiaomi Pad 7 Ultra / XRING O1 / GKI 6.18.21）实测：

| 场景 | 实测结果 |
|---|---|
| 1080p60 AVC | **434.8 FPS** |
| 4K120 HEVC | **167–173 FPS**，单核综合 CPU 约 **41%** |
| 720p60 VP9 | **491.9 FPS** |
| 隔离模式连续 12 轮 | parent **6 fds / 1 thread / 0 增长** |
