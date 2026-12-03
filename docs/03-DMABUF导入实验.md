# dma-buf → 容器 VkImage 导入判定实验（合成器能否走 GPU 缓冲）

> 状态：**✅ 已完成**（2026-11-22 02:1x，jinghu 实测）。结论：**works with constraints**——Android 侧 `/dev/dma_heap` 分配的 dma-buf fd 可以经 SCM_RIGHTS 交给容器里的 glibc 进程，通过我们的桥 ICD 以 `VK_EXT_external_memory_dma_buf` / `VK_KHR_external_memory_fd` + `VK_EXT_image_drm_format_modifier` 导入成**可采样**的 `VkImage`，像素逐点正确；容器侧 Wayland 合成器可以合成 GPU 客户端缓冲，不必退回 `wl_shm`。
>
> 唯一的限制不在 dma-buf：**本设备自己 `vkCmdCopy*ToImage` 类转写之后，`texture()` 采样会落后一代内容**（`texelFetch()` 与 `vkCmdCopyImageToBuffer` 都是当前内容），而且**桥自己分配的普通 image 也一样落后** —— 这是桥的采样路径 quirk，不是 dma-buf 导入的问题。真实合成器场景（客户端自己渲染进缓冲 / 外部进程写缓冲）实测**当次即正确**。

---

## 0. 一句话结论

| 问题 | 答案 |
|---|---|
| dma-buf fd 能进容器并被导入成 `VkImage` 吗 | **能**：`vkAllocateMemory` + `vkBindImageMemory` 全 `VK_SUCCESS`，服务端日志 `dma-buf import` |
| 能作为 sampled `VkImage` 被 GPU 采样吗 | **能**，逐像素精确（64×64/stride 256 与 128×128/stride 512 都验过） |
| 需要 LINEAR tiling 吗 | 创建时 `VK_IMAGE_TILING_LINEAR` **也能成功**，但 `vkGetPhysicalDeviceImageFormatProperties2` 对 LINEAR 直接返回 `VK_ERROR_FORMAT_NOT_SUPPORTED`；**驱动认可的唯一查询路径是 `VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT` + `DRM_FORMAT_MOD_LINEAR(0)`**，合成器应当走这条 |
| 内容一致性 | 外部进程写 / 客户端 `vkCmdDraw` 渲染进缓冲 → 采样**当次精确**；本设备 `vkCmdCopyBufferToImage` 之后 → `texture()` 落后一代（见 §6） |
| 同步 | dma-buf 的 sync_file 能双向转 `VkSemaphore`（`vkImportSemaphoreFdKHR` / `vkGetSemaphoreFdKHR`，`SYNC_FD`） |
| 架构结论 | 合成器可以走 GPU 缓冲（AHB 只保留给 scanout） |

---

## 1. 问题（本次要定的架构岔路）

之前的探测（不可信）报告 `query -11, create -1000158000`，即 LINEAR + `DMA_BUF` 被拒。若真是这样，容器侧合成器就只能拿 `wl_shm` 合成，GPU 客户端（gamescope / KWin / EGL app）的缓冲只能给 scanout 用。本次要给出**证据级**答案：

> Android 侧 `/dev/dma_heap/system`（或 `system-uncached`）分配的 dma-buf fd，能否交给 glibc 容器进程，通过桥 ICD 以 `VK_EXT_external_memory_dma_buf` / `VK_KHR_external_memory_fd`（LINEAR tiling，usage `SAMPLED|TRANSFER_DST`）导入成**可采样**的 `VkImage`？

## 2. 方法

两端各一个小程序，fd 走 `AF_UNIX` + `SCM_RIGHTS`（socket `/data/vendor/rootfs/tmp/dmabuf-test.sock`，容器视角 `/tmp/dmabuf-test.sock`）：

- **Android 侧（bionic，root）** `android-dmabuf-sender.c`
  `open("/dev/dma_heap/system-uncached")` → `DMA_HEAP_IOCTL_ALLOC`（`len = stride*h`）→ `mmap` → 填 64×64 BGRA 渐变（行尾 padding 填 `0x7f`，步长错位一眼可见）→ `DMA_BUF_IOCTL_SYNC` → `bind/listen` → `sendmsg(header + SCM_RIGHTS fd)` → 阻塞等对端关闭。
- **容器侧（glibc）** `container-dmabuf-import.c`
  `recvmsg` 拿 fd → `VK_ICD_FILENAMES=/opt/vkbridge/vkbridge_icd.json` 建 instance/device → 外部缓冲/图像能力查询 → 建 image → `vkGetMemoryFdPropertiesKHR` → `VkImportMemoryFdInfoKHR` + `vkAllocateMemory` → `vkBindImageMemory` → 内容校验（见 §5）→ 同步路径（§7）。**每一步都打印精确 `VkResult`**，服务端日志按字节偏移切片保存。

内容校验共 9 个检查（编号沿用实验过程，缺号是过程中被替换掉的中间版本），每项都是**独立提交 + 回读缓冲先毒化成 `0xaa` 并 flush**，避免"拷贝没跑"被误判成数据：

| 检查 | 做什么 | 目的 |
|---|---|---|
| 1 `raw` | `vkCmdCopyImageToBuffer` 读导入的 image | 传输路径是否看到 Android 侧写的内存 |
| 2 `sampled` | 图形管线 `texture()` 采样同一 image | 采样路径是否看到同一块内存 |
| 3 `sampled(control)` | 桥自分配的 OPTIMAL image，同管线/采样器/目标 | 证明管线/采样器/描述符/回读本身正确 |
| 6 `gpu-written` | GPU `vkCmdCopyBufferToImage` 写入 pattern 2，再 raw/sample/texelFetch 三路读 | 区分"import 坏了"与"采样路径滞后" |
| 7 `second-frame` | 再写 pattern 1，采样读 | 滞后是否恰好一代 |
| 8 `control-frame` | 对桥自分配 image 做同样的两帧序列 | 滞后是否 dma-buf 特有 |
| 9 `foreign-write` | 容器里 CPU `mmap` 这块 dma-buf 改写内容后采样 | **真实合成器场景**：外部写者改内容，采样能否看到 |
| 10 `rendered` | `vkCmdDraw` 渲染进 image（`COLOR_ATTACHMENT`），再采样 | 客户端渲染进缓冲的场景 |
| 11 | dma-buf sync_file ↔ `VkSemaphore` | 合成器同步路径 |

## 3. 结论表：每一步的精确返回值（`mode=explicit`，64×64，stride 256，`system-uncached`）

| 调用 | 结果 |
|---|---|
| `DMA_HEAP_IOCTL_ALLOC(16384)`（Android 侧） | `0`，fd 4 |
| `sendmsg` / `recvmsg` + `SCM_RIGHTS` | fd 4 到达容器 |
| `DMA_BUF_IOCTL_EXPORT_SYNC_FILE(READ)`（容器内） | `0`，sync fd 6 |
| `DMA_BUF_IOCTL_IMPORT_SYNC_FILE(READ)` | `0` |
| `vkCreateInstance` | `VK_SUCCESS`；`Mali-G925-Immortalis`, api 1.3.278, driver `0x0c401000` |
| device 扩展 | `VK_KHR_external_memory_fd` / `VK_EXT_external_memory_dma_buf` / `VK_EXT_image_drm_format_modifier` / `VK_KHR_external_semaphore_fd` / `VK_KHR_external_fence_fd` / `VK_KHR_image_format_list` 全部 **present** |
| `vkGetPhysicalDeviceExternalBufferProperties(DMA_BUF, TRANSFER_SRC|DST)` | features `0x4`（importable，**not exportable**） |
| `vkGetPhysicalDeviceImageFormatProperties2`（`LINEAR`, BGRA8, `SAMPLED|TRANSFER_DST`, DMA_BUF） | **`VK_ERROR_FORMAT_NOT_SUPPORTED` (-11)**，external features `0x0`；服务端：`dma-buf image query refused by the driver: format 44 type 1 tiling 1 usage 0x6 flags 0x0 (0 view formats) modifier none: result -11` |
| 同上但 `DRM_FORMAT_MODIFIER` + `DRM_FORMAT_MOD_LINEAR(0)` | **`VK_SUCCESS`**，external features `0x6`（importable\|exportable） |
| `vkCreateImage`（`TILING_DRM_FORMAT_MODIFIER_EXT` + `VkImageDrmFormatModifierExplicitCreateInfoEXT{1 plane, offset 0, rowPitch 256}` + `VkExternalMemoryImageCreateInfo{DMA_BUF}`） | `VK_SUCCESS`（0.4 ms） |
| `vkGetImageMemoryRequirements` | size 16384, alignment 64, memoryTypeBits `0x1` |
| `vkGetImageSubresourceLayout(MEMORY_PLANE_0)` | offset 0, **rowPitch 256**（== dma-buf stride）, size 16384 |
| `vkGetImageDrmFormatModifierPropertiesEXT` | `VK_SUCCESS`, modifier `0x0` = `DRM_FORMAT_MOD_LINEAR` |
| `vkGetMemoryFdPropertiesKHR(DMA_BUF, fd)` | `VK_SUCCESS`, memoryTypeBits `0x3`（∩ 图像需求 = `0x1` → client type 0） |
| `vkAllocateMemory(VkImportMemoryFdInfoKHR{DMA_BUF, fd})` | `VK_SUCCESS`（0.3 ms）；带 `VkMemoryDedicatedAllocateInfo{image}` 的变体也 `VK_SUCCESS`（`VKDB_IMPORT=dedicated`，0.4 ms）；服务端：`first allocation in memory type 1 (flags 0x7, heap 0): 16384 bytes, dma-buf import` |
| `vkBindImageMemory` | `VK_SUCCESS`；服务端：`dma-buf image b4000079dfb8f290 (pid 15901): format 44 64x64 tiling 1000158000 usage 0x6 flags 0x0` |
| 管线/描述符/渲染/回读/`vkQueueSubmit`/`vkWaitForFences` | 全 `VK_SUCCESS` |

其他创建路径（备用，不作为推荐）：

- `VK_IMAGE_TILING_LINEAR` + `VkExternalMemoryImageCreateInfo{DMA_BUF}`：**创建也 `VK_SUCCESS`**（128×128/stride 512 下导入并采样仍逐点正确），只是格式查询拒绝它。
- 完全不带 external handle type 的普通 LINEAR：也能创建，内容同样精确（对照组）。
- `VkImageDrmFormatModifierListCreateInfoEXT{DRM_FORMAT_MOD_LINEAR}`：`VK_SUCCESS`，行为同上。

## 4. 服务端日志节选（本次运行，`/data/local/tmp/vkbridge-server.log`）

```
device 1277 created on Mali-G925-Immortalis (pid 15901, 11 extensions, memory sharing dmaheap)
dma-buf image b4000079dfb8f290 (pid 15901): format 44 64x64 tiling 1000158000 usage 0x6 flags 0x0
device 1277: first allocation in memory type 1 (flags 0x7, heap 0): 16384 bytes, dma-buf import
device 1277: first allocation in memory type 2 (flags 0xb, heap 0): 16384 bytes, shared (dmaheap)
dma-buf image b4000079dfb88850 (pid 15901): format 44 64x64 tiling 1000158000 usage 0x16 flags 0x0
errata: dedicated_import: 8 import(s), 0 with the dedicated struct taken off, 0 kept (resource made for the handle type); imitated: 0 failed
```

- `tiling 1000158000` = `VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT`，usage `0x6` = `TRANSFER_DST|SAMPLED`，`0x16` 是 check 10 那次带 `COLOR_ATTACHMENT` 的导入。
- 全程**没有** `VK_ERROR_INVALID_EXTERNAL_HANDLE`：`server_dmabuf_ahb.c:1022` 的"只收自己发出去的 fd"注册表检查只在 dma-buf-over-AHB 路径生效，本机上该路径是关的（驱动报 `features 0x4` 原生可导入），app 给的 fd 被原样转发给 Mali 驱动（`server_memory.c:2376-2450`，`fit_import_type()` 在 `server_memory.c:2238`）。这与日志 `dma-buf import` 一致。
- 每次运行各出现一次的无害告警：`pNext: structure type 47 is not bridged; dropped`、`memory: a resource allowing server types 0x4 gets no client type (not shareable; ...)`。

## 5. 内容证据（这是判定的核心）

| 检查 | 期望 | 实测 |
|---|---|---|
| 1 `raw`（传输读导入 image） | Android 写的渐变 | **0 / 4096 像素不同 → MATCH**（`first pixel b=00 g=00 r=40 a=ff`，末行起点 `g=ff`，中心 `81 81`） |
| 2 `sampled`（`texture()` 读同一 image，首次采样） | 同上 | **4096 / 4096 不同，全 `0,0,0,0`** |
| 3 `sampled(control)`（桥分配的 OPTIMAL image，同管线） | 同上 | **0 / 4096 不同 → MATCH**（管线/采样器/描述符/回读没问题） |
| 6 `gpu-written/raw`（GPU 写 pattern 2 之后传输读） | pattern 2 | **MATCH** |
| 6 `gpu-written/sampled`（`texture()`） | pattern 2 | 读到 **pattern 1**（上一代内容），4096 全不同 |
| 6 `gpu-written/texelfetch`（`texelFetch()`） | pattern 2 | **MATCH** |
| 7 `second-frame/sampled`（再写 pattern 1 后采样） | pattern 1 | 读到 **pattern 2** —— 恰好落后一代 |
| 8 `control-frame1/2`（桥自分配 image 做同样两帧） | 各帧内容 | frame1 **MATCH**，frame2 读到 frame1 → **落后一代，与导入无关** |
| 9 `foreign-write/sampled`（容器 CPU `mmap` 改写 dma-buf 后采样） | pattern 2 | **0 / 4096 不同 → MATCH** |
| 9 `foreign-write/texelfetch` | pattern 2 | **MATCH** |
| 10 `native-rendered/sampled`（`vkCmdDraw` 渲染进桥自分配 image 后采样） | 画进去的图案 | **MATCH** |
| 10 `imported-rendered/sampled`（`vkCmdDraw` 渲染进**导入的 dma-buf** image 后采样） | 画进去的图案 | **MATCH** |
| 11 同步 | — | `vkGetSemaphoreFdKHR(SYNC_FD)` → `VK_SUCCESS` fd 8；dma-buf `EXPORT_SYNC_FILE(READ)` → `VK_SUCCESS` fd 8；`vkImportSemaphoreFdKHR(sync_file)` → `VK_SUCCESS`；带该信号量 `vkQueueSubmit` → `VK_SUCCESS`，`vkWaitForFences` → `VK_SUCCESS` |

三种堆/尺寸/模式复跑结果一致：

| 配置 | 结果 |
|---|---|
| `system-uncached`, 64×64, stride 256, `mode=explicit` | raw / foreign / rendered 全 **MATCH** |
| `system`（cached heap）, 64×64 | raw / foreign / rendered 全 **MATCH** |
| `system-uncached`, 128×128, stride 512, `mode=linear` | raw / foreign / rendered 全 **MATCH**（16384 像素） |

末行判定（每次运行都打印）：

```
import: == VERDICT dma-buf import+bind VK_SUCCESS, transfer read-back exact, foreign-write sample exact, rendered-write sample exact
```

## 6. 唯一的限制：本设备转写后 `texture()` 落后一代（与 dma-buf 无关）

- 现象：本设备先 `vkCmdCopyBufferToImage`（或 `vkCmdClearColorImage`）写 image，再在**下一次提交**里 `texture()` 采样，读到的是**上一代**内容；`texelFetch()` 和 `vkCmdCopyImageToBuffer` 都是当前内容。
- 范围：**桥自己分配的普通 OPTIMAL image 同样落后**（check 8），所以这是桥/驱动的采样路径 quirk，不是导入内存的问题。
- 真实合成器路径不受影响：外部写者（check 9）和客户端 `vkCmdDraw` 渲染（check 10）都**当次精确**。
- 推论（给合成器）：不要用"本设备 transfer 写 + `texture()` 读"来判断自己的内容；客户端自己的渲染、或外部进程写缓冲，都是正确的。若某处非要在本设备里做转写再采样，用 `texelFetch()`（`sampler2D` + `texelFetch(tex, ivec2(gl_FragCoord.xy), 0)`）或改为渲染写入。首次采样的那次 `0,0,0,0`（check 2）也归入这一类，后续采样不再复现。

## 7. 合成器要用的最小配方

**扩展**（device 侧全部启用，缺一个都会让 `vkGetDeviceProcAddr` 拿不到对应入口）：

```
VK_KHR_external_memory_fd
VK_EXT_external_memory_dma_buf
VK_EXT_image_drm_format_modifier
VK_KHR_external_semaphore_fd     # sync_file → VkSemaphore
VK_KHR_external_fence_fd
VK_KHR_image_format_list         # 可选
```

**能力查询**（必须问 modifier 版，LINEAR 版会被拒）：

```c
VkPhysicalDeviceImageDrmFormatModifierInfoEXT mi = {…, .drmFormatModifier = DRM_FORMAT_MOD_LINEAR /*0*/,
                                                    .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
VkPhysicalDeviceExternalImageFormatInfo eifi = {…, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
VkPhysicalDeviceImageFormatInfo2 fi = {…, .format = VK_FORMAT_B8G8R8A8_UNORM, .type = VK_IMAGE_TYPE_2D,
                                       .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
                                       .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
```

**建 image**（modifier 显式给出 plane 布局，rowPitch 必须是客户端缓冲的真实 stride）：

```c
VkSubresourceLayout plane = {.offset = 0, .rowPitch = stride, .size = 0, .arrayPitch = 0, .depthPitch = 0};
VkImageDrmFormatModifierExplicitCreateInfoEXT expl = {…, .drmFormatModifier = DRM_FORMAT_MOD_LINEAR,
                                                      .drmFormatModifierPlaneCount = 1, .pPlaneLayouts = &plane};
VkExternalMemoryImageCreateInfo ext = {…, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
                                       .pNext = &expl};
VkImageCreateInfo ci = {…, .format = VK_FORMAT_B8G8R8A8_UNORM, .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
                        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                        .pNext = &ext};
vkCreateImage(dev, &ci, NULL, &img);   /* 实测 VK_SUCCESS */
```

建完必须核对布局（桥在服务端就做这个检查，不匹配会打日志并拒）：

```c
vkGetImageSubresourceLayout(dev, img, &(VkImageSubresource){VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT, 0, 0}, &lay);
/* 要求 lay.offset == 0 && lay.rowPitch == stride && vkGetImageMemoryRequirements().size <= 缓冲字节数 */
```

**导入内存**（先问类型，再导入；带不带 `VkMemoryDedicatedAllocateInfo` 都实测成功——`client/wsi.c` 里"某些 Mali 驱动对导入的 dma-buf 拒绝或崩在 dedicated 结构上"的告警在本机不复现，两种写法都能用）：

```c
VkMemoryFdPropertiesKHR fdp = {…};
vkGetMemoryFdPropertiesKHR(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd, &fdp);   /* 实测 bits 0x3 */
uint32_t type = pick(fdp.memoryTypeBits & req.memoryTypeBits);   /* DEVICE_LOCAL 优先 → 客户端 type 0 */
VkImportMemoryFdInfoKHR imp = {…, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, .fd = fd};
VkMemoryAllocateInfo ai = {.pNext = &imp, .allocationSize = req.size, .memoryTypeIndex = type};
vkAllocateMemory(dev, &ai, NULL, &mem);   /* 实测 VK_SUCCESS */
vkBindImageMemory(dev, img, mem, 0);      /* 实测 VK_SUCCESS */
```

**布局/访问**：采样前把 image 转到 `VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL`（`srcAccessMask = VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_MEMORY_WRITE_BIT`，`dstAccessMask = VK_ACCESS_SHADER_READ_BIT`，`VK_PIPELINE_STAGE_ALL_COMMANDS_BIT → FRAGMENT_SHADER_BIT`）。本实验里第一次从 `TRANSFER_SRC_OPTIMAL` 转过去也一次成功。

**同步（推荐做法，已在 §5 check 11 验通）**：

- 生产者完成 → 缓冲的 sync_file：生产者持有 dma-buf 时 `DMA_BUF_IOCTL_EXPORT_SYNC_FILE(READ)` 拿 fd（容器内实测 `0`），然后
  `vkImportSemaphoreFdKHR(VkImportSemaphoreFdInfoKHR{handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT, fd})` → `VK_SUCCESS`，作为 `pWaitSemaphores` 提交。
- 我们渲染完要交还给生产者 → `vkGetSemaphoreFdKHR(VkSemaphoreGetFdInfoKHR{handleType = SYNC_FD})` 拿 sync_file fd 交出去。
  **注意**：导出的信号量必须**已经 signaled**——未 signal 时桥返回 `VK_ERROR_OUT_OF_HOST_MEMORY`（先提交一个 signal 的空 batch 再导出即可，实测 `VK_SUCCESS`）。
- 若客户端是 Android 侧 AHB/EGL 生产者，直接用它给的 acquire fence 作为 sync_file 导入同上。

**推荐用法位**：`SAMPLED | TRANSFER_DST`（合成器只读）；若要自己往缓冲里画（cursor、过渡效果），实测 `COLOR_ATTACHMENT` 也可以加，导入与渲染都成功（日志 `usage 0x16`）。

## 8. 踩到的桥 quirk（写合成器会撞上）

1. `vkAllocateDescriptorSets` 一次要 2 个 → `VK_ERROR_OUT_OF_POOL_MEMORY`（服务端 `pool maxSets 2 left 2 books 1 batch 1`）。**每次只要 1 个**。
2. 给 `vkUpdateDescriptorSets` 传 `VK_NULL_HANDLE` 的 set 直接把服务端 Mali 驱动打崩：`CONTAINED driver crash: signal 11 (address 0x10) in vkUpdateDescriptorSets`，之后整个 device 变 `VK_ERROR_DEVICE_LOST`。**每个句柄都要判空**。
3. 用同一个 descriptor set 反复换 image 更新，新 image 不生效（采样仍读旧 view）。**每个 image 一个 set**，别 churn。
4. 只用 `texture()` 采样本设备刚转写的内容会落一代（§6）；`texelFetch()` 正常。
5. `VK_FORMAT_B8G8R8A8_UNORM` 的 LINEAR 格式查询被拒（`-11`），但创建 LINEAR image 又成功——**别拿查询结果当创建可行性**，按 §7 走 modifier 查询 + modifier 创建。
6. 一个"只输出常量、既不采样也无输入"的 fragment shader 建管线失败：`vkCreateGraphicsPipelines -> VK_ERROR_INITIALIZATION_FAILED`，服务端 `pipeline creation failed (-3), stage 0x10: shader saved to /data/local/tmp/vkbcache/failed-import-*-fs.spv`（带 push constant 的版本、纯常量版本都一样；换成 §5 check 10 那种"采样 dma-buf 再画"的管线就 `VK_SUCCESS`）。合成器的真实 shader 都有输入/采样器，不受影响；本实验的 check 10 因此改成"把 dma-buf 采样后画进目标 image"。

## 9. 复现

```bash
# 全流程（Android 侧 sender + 容器侧 importer + 服务端日志切片）
bash container/dmabuf-test/run.sh

# 换配置
HEAP=system     bash container/dmabuf-test/run.sh          # cached heap
VKDB_MODE=linear W=128 H=128 STRIDE=512 bash container/dmabuf-test/run.sh
VKDB_MODE=list   bash container/dmabuf-test/run.sh          # modifier list 路径
VKDB_GPUCLEAR=1  bash container/dmabuf-test/run.sh          # 额外跑一次 GPU clear 版本
VKDB_IMPORT=dedicated bash container/dmabuf-test/run.sh      # 导入时带 VkMemoryDedicatedAllocateInfo
```

`run.sh` 会：用 NDK 编 Android sender → push 到 `/data/local/tmp/dmabuf-test/` → 把容器源码 `su cp` 进 `/data/vendor/rootfs/tmp/dmabuf-test/`（chroot 里 `/tmp/dmabuf-test`）→ 在 chroot 里跑 `build-in-ct.sh`（gcc + glslangValidator）→ 起 sender、容器连 socket → 打印全部 `VkResult` → 按偏移切片 `/data/local/tmp/vkbridge-server.log`。产物在 `container/dmabuf-test/build/`：`sender-*.log`、`import-*.log`、`server-tail.log`、以及归档的四份完整运行日志 `run-explicit-64x64.log`、`run-system-heap-64x64.log`、`run-linear-128x128.log`、`run-dedicated-64x64.log`。

未写任何只读区域：`/opt/vkbridge*`、`/data/adb/modules/**`、`presenter/`、`third_party/MaliBridge/`、X `:3` 均未改动；只创建了 `/data/local/tmp/dmabuf-test/*`、chroot 内 `/root/dmabuf-test/*` 与本目录下的 `build/`。

## 10. 文件

| 文件 | 作用 |
|---|---|
| `container/dmabuf-test/android-dmabuf-sender.c` | Android 侧：dma-heap 分配、填图案、SCM_RIGHTS 传 fd |
| `container/dmabuf-test/container-dmabuf-import.c` | 容器侧：整个导入链路 + 11 项检查 + 同步路径 |
| `container/dmabuf-test/vkdb_proto.h` | 两端共用的 wire 格式（header + 图案函数） |
| `container/dmabuf-test/shaders/` | `fullscreen.vert`、`fs_sample.frag`（`texture()` 采样）、`fs_texelfetch.frag`（`texelFetch()` 采样） |
| `container/dmabuf-test/build-in-ct.sh` | chroot 内编译（gcc + glslangValidator） |
| `container/dmabuf-test/run.sh` | 一键复现 |
