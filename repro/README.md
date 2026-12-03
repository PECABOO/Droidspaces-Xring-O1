# repro/ — 可复现实验源码

两个互相独立的实验，都是**只读复现**：源码 + 脚本，无任何二进制。

```
repro/
├── dmabuf-test/          # dma-buf → 容器 VkImage 导入判定实验
│   ├── android-dmabuf-sender.c     # 宿主侧：/dev/dma_heap 分配 + SCM_RIGHTS 传 fd
│   ├── container-dmabuf-import.c   # 容器侧：vkCreateImage + 导入 + 采样比对（~90 KB）
│   ├── vkdb_proto.h                # 两侧共享的最小协议
│   ├── build-in-ct.sh              # 容器内编译 importer + 3 个 shader
│   ├── run.sh                      # 端到端编排（build → push → run → 判据）
│   └── shaders/
│       ├── fullscreen.vert
│       ├── fs_sample.frag
│       └── fs_texelfetch.frag
└── panvk/                # PanVK 路线（备选 GPU 路径）
    ├── kbase-ioctl-fix.py          # 修补 mali-panvk 的 kbase ioctl 号
    ├── panvk_icd.json              # PanVK 的 Vulkan ICD
    └── panvk-caps.txt              # 实测 caps 全量转储
```

## 1. dmabuf-test — 合成器能否走 GPU 缓冲

### 问题

容器里的合成器（niri/KWin）如果能把宿主 GPU 已渲染的 buffer **零拷贝**拿过来，
就不需要每帧 `glReadPixels` + 走 socket 回传。这决定了整个上屏架构。

Mali 的硬约束（`docs/07-五条硬墙与运维坑.md` 第 1 条）：
`VK_EXT_external_memory_dma_buf` 的 features = `0x4` = `dedicated_only`，
即 **只能 import，不能 export**。所以任何「GPU 导出 buffer 给别的进程」的方案都不成立，
必须由**使用方**分配。

### 方法

```
Android (root)                            container
--------------                            ---------
/dev/dma_heap alloc  ──┐
BGRA 图案填充          │
SCM_RIGHTS 传 fd ──────┴──>  socket  ──>  vkCreateImage
                                          vkGetMemoryFdPropertiesKHR
                                          VkImportMemoryFdInfoKHR
                                          vkBindImageMemory
                                          copy + sample（pipeline）
                                          逐像素比对
```

两侧通过容器 bind mount 的 `/opt/mb-sock` 交换 socket 路径，不依赖 chroot 目录布局。

### 跑法

前置：容器已起（`enable_gpu_mode=1` + `bind_mounts=…:/opt/mb-sock,/dev/dma_heap:/dev/dma_heap`），
宿主 `vkbridge-server` 在跑，本机有 Android NDK。

```bash
# 默认 64x64、system-uncached heap
bash repro/dmabuf-test/run.sh

# 换尺寸
W=256 H=128 bash repro/dmabuf-test/run.sh

# 换 heap / 导入模式
HEAP=system VKDB_MODE=explicit VKDB_IMPORT=dedicated bash repro/dmabuf-test/run.sh

# 多设备时指定序列号
ADB="adb -s <SERIAL>" bash repro/dmabuf-test/run.sh
```

环境变量：`ADB`、`NDK`、`CTR`（容器名，默认 `ubuntu2604`）、`DS`（droidspaces 路径）、
`W`/`H`/`STRIDE`/`BYTES`、`HEAP`、`TIMEOUT`、`RETRIES`、`VKDB_MODE`、`VKDB_OLDL`、
`VKDB_IMPORT`、`VKDB_GPUCLEAR`。

`run.sh` 会自动处理 `##RESTRIDE` 重试：如果驱动要求特定 stride/字节数，脚本会按
import 侧报告的数值重跑 sender，最多 `RETRIES` 次。

### 判据

成功时 import 侧打印：

```
import: == RESULT: PASS
import: --- content: 4096/4096 pixels match
```

失败会明确区分阶段：`vkCreateImage` / `vkGetMemoryFdPropertiesKHR` /
`vkAllocateMemory` / `vkBindImageMemory` / 采样不符。

### 结论（详见 `docs/03-DMABUF导入实验.md`）

- `VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT` **导入成功**，`LINEAR` modifier 可用
- 内容逐像素一致 → 零拷贝路径**成立**
- 唯一限制：本设备转写后 `texture()` 落后一代（与 dma-buf 无关，是 bridge 的
  format-capacity 补丁范围）

## 2. panvk — PanVK 备选路线

`panvk/` 是**另一条** GPU 路径：不走 MaliBridge，而是直接用开源的 PanVK
（Mesa panfrost Vulkan 驱动）访问 kbase。

### 2.1 `kbase-ioctl-fix.py`

`JimVulkan/mali-panvk` 的 fork 自己手写了 kbase 后端，给
`union kbase_ioctl_cs_queue_group_create` 多加了 `uint64_t padding[9]`，
于是 `sizeof = 112`，`_IOWR(0x80, 58, ...)` 变成 `0xC070803A`。

但本机 kbase（r49p1-04eac0）只白名单三个号：

| ioctl | 值 | 含义 |
|---|---|---|
| `0xC028803A` | size 40 | 当前版本 |
| `0xC078803A` | size 120 | 1.6 legacy |
| `0xC040803B` | nr 59 | 另一个 CSF 命令 |

所以第一个 CSF ioctl 就被 `ENOTTY(25)` 拒掉，`vkCreateDevice` 返回
`VK_ERROR_INITIALIZATION_FAILED`，logcat 里是：

```
E MESA : kbase: CS_QUEUE_GROUP_CREATE failed (err=25)
```

脚本改的是构造 ioctl 号的那条 `movk` 立即数：

```
movk w1,#0xc070,lsl#16   ->   72 b8 0e 01     (0xC070803A)
movk w1,#0xc028,lsl#16   ->   72 b8 05 01     (0xC028803A)
```

```bash
# 只检查，不改
python3 repro/panvk/kbase-ioctl-fix.py libvulkan_panfrost.so --check

# 就地修补（会先备份）
python3 repro/panvk/kbase-ioctl-fix.py libvulkan_panfrost.so
```

### 2.2 `panvk_icd.json`

```json
{
  "file_format_version": "1.0.0",
  "ICD": {
    "library_path": "/data/local/tmp/panvk/libvulkan_panfrost.so",
    "api_version": "1.4.0"
  }
}
```

> 注意 `library_path` 是**绝对路径**，理由同 `container/setup-mali-stack.sh`：
> Vulkan loader 解析相对路径是相对进程 CWD，不是相对 JSON 所在目录。

### 2.3 `panvk-caps.txt`

`vulkaninfo` 对 PanVK 设备的全量 caps 转储（12 KB）。关心的条目：

| 项 | 值 | 对 DXVK / zink 的意义 |
|---|---|---|
| `apiVersion` | 1.4.0（Mesa 27.0.0-devel） | 满足 DXVK 2.7.1 的 1.3 要求 |
| `deviceName` | Mali-G925-Immortalis | 与 vendor 驱动同芯片 |
| `VK_EXT_external_memory_dma_buf` | 支持（import only） | 与 vendor 一致 |
| geometryShader / tessellationShader | 见文件 | D3D11 feature level 判定的关键 |

### 2.4 为什么最终没走 PanVK

PanVK 能跑通真实光栅化与基准（见 `docs/04-PanVK报告.md` 第 4、6 节），
但它**不提供 WSI 到 Android surface 的路径** —— 上屏仍要自己解决。
MaliBridge（`libvulkan_droidbridge.so`）已经内建了 WSI sink + presenter，
所以主线走 MaliBridge，PanVK 作为对照与 fallback 保留。

## 3. 两个实验都不含二进制

本目录只有 `.c` / `.h` / `.sh` / `.frag` / `.vert` / `.py` / `.json` / `.txt`。
原始素材里的 `build/`（含 `sender`、`import` ELF）与 `panvk/libvulkan_panfrost-patched.so`、
`panvk/icdprobe3`、`panvk/caps-run.txt` 均已剔除：

| 剔除项 | 原因 |
|---|---|
| `dmabuf-test/build/*` | 编译产物（ELF + 日志），不可入库 |
| `panvk/libvulkan_panfrost-patched.so` | 1 MB+ 共享库 |
| `panvk/icdprobe3` | aarch64 ELF 探测工具 |
| `panvk/caps-run.txt` | 与 `panvk-caps.txt` 冗余（前者是原始运行输出） |

需要 `.so` 时请按 `docs/04-PanVK报告.md` 的链接自行构建并跑
`kbase-ioctl-fix.py` 修补。
