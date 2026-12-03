# PanVK 在 Xiaomi Pad 7 Ultra (jinghu) 上的初始化失败根因、修复与基准

日期：2026-11-22 02:0x (+08:00)　设备：`jinghu` / <PRODUCT-MODEL> / adb `<DEVICE_SERIAL>`
SoC XRING O1，GPU **Mali-G925-Immortalis MC16**（`/sys/class/misc/mali0/device/gpuinfo` =
`Mali-G925-Immortalis 16 cores r0p1 0x0D080300`），Android 17，内核
`6.18.21-android17-5-g284297031c53-abogki553682993-4k`，`mali_kbase` 模块版本
**r49p1-04eac0 (UK version 1.30)**，`/vendor_dlkm/lib/modules/mali_kbase.ko`。
SELinux 当前为 **Permissive**，`/dev/mali0` = `crw-rw-rw- system graphics 10,295`（label `gpu_device`）。

---

## 1. 结论（TL;DR）

| 项 | 结果 |
|---|---|
| `vkCreateDevice` | **成功**（此前 `VK_ERROR_INITIALIZATION_FAILED` = -3） |
| 失败原因 | `kbase: CS_QUEUE_GROUP_CREATE failed (err=25)` = **ENOTTY**；fork 送的 ioctl 编号 `0xC070803A`（nr=58, size=112）在 r49p1 kbase 的 dispatch 表里不存在，内核只登记了 nr=58/size=40 (`0xC028803A`) 与 nr=58/size=120 (`0xC078803A`) |
| 修复 | 二进制补丁 1 条指令（4 字节）：`movk w1,#0xc070,lsl#16` → `movk w1,#0xc028,lsl#16`，vaddr `0x103a0f4` / 文件偏移 `0x10360f4` |
| 像素验证 | 256×256 与 1024×1024 clear+readback 全部 `64,128,191,255` ✔ |
| 真实绘制 | `panvktri`：SPIR-V 着色器编译 + 图形管线 + dynamic rendering + 三角形光栅化 **全部通过**（红像素占比 32.4% = 三角形解析面积），`PANVKTRI_OK` |
| 1024×1024 clear+4 MiB readback | 吞吐 **0.347–0.362 ms/帧（≈2760–2885 fps）**；单帧 submit+wait 延迟 **0.81–0.99 ms**；clear-only **0.068–0.089 ms/帧** |
| 对比 vendor bridge 基线 0.69 ms/帧 | 吞吐口径约 **1.9–2.0× 更快**；单帧同步口径基本持平 |
| 纯 draw 吞吐（clear+三角形，无 readback） | **0.366–0.445 ms/帧（2248–2733 fps）** |
| 是否 root 必需 | **不需要**：全部测试以 `uid=2000(shell)` 运行 |

---

## 2. 根因（证据链）

### 2.1 症状
未打补丁的 `libvulkan_panfrost.so`：
```
qfam[0] flags=0x7 count=2
CreateDevice = -3            # VK_ERROR_INITIALIZATION_FAILED
```
logcat（tag `MESA`，`__android_log_print` 走 liblog，tag 为 `MESA`——注意不是 `mesa`/`panvk`，所以之前
`logcat -s panvk:*` 抓不到）：
```
E MESA : kbase: CS_QUEUE_GROUP_CREATE failed (err=25)
```
`errno 25 = ENOTTY`，**不是** EPERM/EINVAL —— 说明该 ioctl 根本没进内核处理函数，是被
`kbase_ioctl()` 的 switch 直接以 ENOTTY 退回。

### 2.2 为什么编号对不上
`_IOWR(type, nr, struct)` 的编号把 **sizeof(struct)** 编进了高 16 位，所以结构体大小必须与内核一致，
否则就是"另一个 ioctl"。fork（`JimVulkan/mali-panvk` @ `58f2c55`，2026-11-04）里：

```c
union kbase_ioctl_cs_queue_group_create {          /* src/panfrost/lib/kmod/kbase_kmod.c:2074 */
   struct { uint64_t tiler_mask, fragment_mask, compute_mask;   /* 24 B */
            uint8_t cs_min, priority, tiler_max, fragment_max, compute_max, csi_handlers;
            uint16_t reserved; uint64_t dvs_buf;                /* +16 B = 40 B 有效部分 */
            uint64_t padding[9]; } in;                          /* +72 B  ← 多余 */
   struct { uint8_t group_handle; uint8_t padding[3]; uint32_t group_uid; } out;
};
#define KBASE_IOCTL_CS_QUEUE_GROUP_CREATE _IOWR(0x80, 58, union ...)   /* :2158 */
```
`sizeof = 112` → 实际发出 `0xC070803A`。

从内核模块 `mali_kbase.ko`（未 strip）反汇编 `kbase_ioctl()`（`0x18de0`）得到的真实 dispatch 表里，
CS 队列组相关条目（`_IOC` 解码）：
```
0xc028803a  nr=58 size=40   dir=3   -> kbasep_cs_queue_group_create        (40 B 新结构)
0xc078803a  nr=58 size=120  dir=3   -> kbasep_cs_queue_group_create_1_6    (1.6 老结构)
0xc040803b  nr=59 size=64   dir=3   -> kbasep_cs_queue_group_create_1_18   (1.18 结构)
0xc078803b? (无) ...
```
fork 的 112 字节版本恰好**落在两者之间**，于是 ENOTTY。注意 40 B 版本的前 40 字节与 fork 的 `in`
前缀**逐字段完全相同**（tiler/fragment/compute mask、cs_min、priority、tiler_max、fragment_max、
compute_max、csi_handlers、reserved、dvs_buf），`out` 也一致（`group_handle` 在 off 0，`group_uid` off 4）。

### 2.3 排他性验证
同一个 fork 里其它 CS ioctl 编号与 r49p1 内核**全部吻合**，所以只有这一个 bug：
```
0xc0048000 VERSION_CHECK        ✓   (nr0,4)
0xc0048034 CSF_VERSION_CHECK    ✓   (nr52,4)
0x40048001 SET_FLAGS            ✓   (nr1,4)
0x40108003 GET_GPUPROPS         ✓   (nr3,16)
0xc0208005 MEM_ALLOC            ✓   (nr5,32)
0x40088007 MEM_FREE             ✓   (nr7,8)
0x40088026 MEM_EXEC_INIT        ✓   (nr38,8)
0xc0108027 CS_QUEUE_BIND        ✓   (nr39,16)
0x40108024 CS_QUEUE_REGISTER    ✓   (nr36,16)
0x40088025 CS_QUEUE_KICK        ✓   (nr37,8)
0x40088029 CS_QUEUE_TERMINATE   ✓   (nr41,8)
0x4008802b CS_GROUP_TERMINATE   ✓   (nr43,8)
0xc0188030 CS_TILER_HEAP_INIT   ✓   (nr48,24)
0x40088031 CS_TILER_HEAP_TERM   ✓   (nr49,8)
0xc0188033 CS_GET_GLB_IFACE     ✓   (nr51,24)
0xc070803a CS_QUEUE_GROUP_CREATE ✗   ← 唯一不匹配
```
附带证据：用 LD_PRELOAD 的 `ioctl()` 拦截层把 `0xc070803a` 重写成 `0xc028803a`，**不改任何文件**
即可让 `CreateDevice` 从 -3 变成 0，像素全对；随后把同一改动落到 `.so` 本体，脱离 preload 也成立。

### 2.4 被逐条排除的其它假设

| 假设 | 结果 |
|---|---|
| 队列数量（1 vs 2） | 两种都 `CreateDevice = 0`，不是 queue count |
| feature/extension 协商（VkPhysicalDeviceVulkan12Features、robustness2.nullDescriptor、synchronization2+dynamicRendering、timelineSemaphore） | 5 种组合全 `= 0`，不是特性缺失 |
| tiler heap / fault handler / timestamp / pan_kmod group 创建 | 这些都在 `CS_QUEUE_GROUP_CREATE` **之后**才走；失败点就在第一个 CS ioctl，后面根本没执行到 |
| SELinux 策略 | `getenforce` = **Permissive**，`dmesg`/`logcat` 无 `avc: denied`；`setenforce 0` 不需要也未执行 |
| root 上下文 / `u:r:su:s0` 被拒 | **反证**：`uid=2000(shell)` 与 `su`(uid 0) 两种上下文**都成功**（`icdprobe2` 出 `ICDPROBE2_OK`、`panvktri` 出 `PANVKTRI_OK`），root 不是必需也不是障碍 |
| 设备被占用 / 驱动独占 | vendor `vulkan.mali.so` 通过 Android loader 正常在用，PanVK 同时跑也没冲突（不同 kbase context） |
| 驱动日志"看不见" | 不是没打日志，而是 tag 是 **`MESA`**（`logcat -s MESA:*`），`MESA_LOG`/`PANVK_DEBUG` 在 Android build 上不落文件 |
| 环境变量/链接 | 必须 `LD_LIBRARY_PATH=/system/lib64:/vendor/lib64`；Android platform loader 忽略 `VK_DRIVER_FILES`/`VK_ICD_FILENAMES`，只能直连 ICD（`vk_icdGetInstanceProcAddr` + `vk_icdNegotiateLoaderICDInterfaceVersion` → 5） |

---

## 3. 修复

### 3.1 已就位
```
/data/local/tmp/panvk/libvulkan_panfrost.so        patched, md5 b6f01d28f174103018e21c8e6345e729
/data/local/tmp/panvk/libvulkan_panfrost.so.orig   原件,   md5 5d633f4d5c4533a80ac9cb8d493a98b3
```
补丁只有 4 字节，位于 `.text` 文件偏移 `0x10360f4`（vaddr `0x103a0f4`，即
`pan_kmod_kbase_csf_group_create()` 里 CSG create 的调用点前）：
```
- 72 b8 0e 01   movk w1, #0xc070, lsl #16      ; _IOWR(0x80,58,112)
+ 72 b8 05 01   movk w1, #0xc028, lsl #16      ; _IOWR(0x80,58, 40)
```
（`mov w1,#0x803a` 在 `0x103a0e8` 未动，`stp x8,x28,[sp,#32]` 等结构体填充也未动——多出的 72 字节
padding 依旧被写，内核只读前 40 字节，无副作用。）

复现补丁的方法（若需重建）：
```bash
cp libvulkan_panfrost.so libvulkan_panfrost.so.orig
python3 - <<'EOF'
import struct
p='libvulkan_panfrost.so'; d=bytearray(open(p,'rb').read()); fo=0x10360f4
assert struct.unpack_from('<I',d,fo)[0]==0x72b80e01
struct.pack_into('<I',d,fo,0x72b80501); open(p,'wb').write(d)
EOF
```
或运行时无侵入方案：`LD_PRELOAD` 一个把 `0xc070803a→0xc028803a` 重写的 `ioctl()` 包装
（本次诊断用的就是它，源码在 `/tmp/panvk/ioctlspy.c`，产物 `/data/local/tmp/panvk/libioctlspy.so`）。

### 3.2 调用注意
* Android 平台 loader 仍然忽略 `VK_DRIVER_FILES`/`VK_ICD_FILENAMES`（此结论复验成立），必须
  `dlopen()` + `vk_icdGetInstanceProcAddr` 直连，或者把 ICD 塞进 loader 能认的命名空间/路径。
* Mesa 日志 tag 是 **`MESA`**（`logcat -d | grep MESA`），`PANVK_DEBUG`/`MESA_LOG` 在本 build 里没有
  输出文件，别指望。
* 需要 `LD_LIBRARY_PATH=/system/lib64:/vendor/lib64`。

---

## 4. 功能验证

`icdprobe3`（256×256，clear 0.25/0.5/0.75/1.0）：
```
CreateDevice = 0
CreateImage = 0 / AllocateMemory = 0 (270336 B) / BindImageMemory = 0
QueueSubmit = 0 / QueueWaitIdle = 0 / MapMemory = 0
PIXEL0 = 64,128,191,255   (expect 同样值)   → ICDPROBE3_OK
```
1024×1024 同样正确（`panvkbench` 每轮都打印 `pixel0 = 64,128,191,255`）。
连续多轮运行后 `dmesg` 无 GPU fault/reset 记录。
非 root（`uid=2000(shell)`）即可，kbase CSF queue 建立不依赖 root 上下文。

### 4.1 真实光栅化（不只是 clear/copy）

`panvktri`（源码 `/tmp/panvk/panvktri.c`，着色器 `tri.vert`/`tri.frag` 由主机侧 glslang 15.3.0
`-V` 编成 SPIR-V）：1024×1024 RGBA8，`VK_KHR_dynamic_rendering`（无 render pass / 无 framebuffer）、
无顶点输入、3 顶点 `vkCmdDraw` 出红色三角形（NDC (-0.8,-0.8)/(0.8,-0.8)/(0,0.8)），清屏黑色后读回：

```
CreateShaderModule(vs) = 0 / CreateShaderModule(fs) = 0     # SPIR-V → Mali ISA 编译成功
CreatePipelineLayout = 0 / CreateGraphicsPipelines = 0       # 图形管线创建成功
vkCmdBeginRendering = 0x...  vkCmdEndRendering = 0x...       # 函数指针都非空
QueueSubmit = 0 / QueueWaitIdle = 0
center pixel = 255,0,0,255   (expect 255,0,0,255)
corner pixel = 0,0,0,255     (expect 0,0,0,255)
sampled: red=5305 black=11079 of 16384                        # 红占 32.4%
PANVKTRI_OK
```
红像素占比 32.4% 与三角形解析面积完全吻合（NDC 面积 1.6×1.6/2 = 1.28，占 4.0 的 32%），
说明不是"整屏涂红"的假成功，**裁剪/光栅化/像素输出链路都正确**。
`logcat -s MESA` 只剩 gralloc/IMapper 的启动信息，无报错。
所以 zink / DXVK 需要的"着色器编译 + 图形管线 + 动态渲染 + 真实 draw"这条主干在 PanVK 上是通的。

设备创建变体（全部成功，说明不是特性/扩展协商问题）：
```
1 queue, no features                          -> 0
2 queues, no features                         -> 0
1 queue + timelineSemaphore(12)               -> 0
1 queue + robustness2.nullDescriptor          -> 0
1 queue + synchronization2+dynamicRendering   -> 0
```

---

## 5. Caps（完整列表见 `/data/local/tmp/panvk/panvk-caps.txt`）

```
driver        PanVK-G925-Immortalis MC16   driverVersion 0x06863063   apiVersion 1.4.363   type=1
vendorID      0x13b5 (Arm)   deviceID 0xd8300010
queue family  [0] GRAPHICS|COMPUTE|TRANSFER, count=2, timestampValidBits=64
memory        1 heap 11688 MiB DEVICE_LOCAL; 3 types (flags 0x1 / 0x7 / 0xb)
limits        maxImage2D 65536, maxStorageBufferRange 4 GiB-1,
              maxPerStageDescriptorStorageBuffers 1048576, subgroupSize 16
device exts   182
instance exts 8  (含 VK_EXT_headless_surface, VK_EXT_debug_utils)
```

### 关心的条目（逐条回答）

| 扩展 / 特性 | 结果 |
|---|---|
| `VK_KHR_dynamic_rendering` | **YES**（`Vk13.dynamicRendering` = YES） |
| `VK_KHR_synchronization2` | **YES**（`Vk13.synchronization2` = YES） |
| `VK_EXT_robustness2` | **YES**（同时advertise `VK_KHR_robustness2` 别名）；`nullDescriptor` = **YES**，`robustBufferAccess2` = YES，`robustImageAccess2` = YES |
| `VK_KHR_push_descriptor` | **YES** |
| `VK_EXT_descriptor_heap` | **YES**（rev 1） |
| `VK_KHR_copy_commands2` | **YES** |
| `VK_KHR_create_renderpass2` | **YES** |
| `VK_KHR_incremental_present` | **no** |
| `VK_EXT_external_memory_dma_buf` | **YES** |
| `VK_ANDROID_external_memory_android_hardware_buffer` | **YES**（rev 5；另有 `VK_ANDROID_native_buffer` rev 8、`VK_ANDROID_external_format_resolve`） |

### 对 DXVK / zink 判断有用的其它项
`VK_KHR_maintenance1..11` 全 YES、`VK_EXT_descriptor_indexing`、`VK_KHR_buffer_device_address`、
`VK_EXT_extended_dynamic_state(1/2/3)`、`VK_EXT_vertex_input_dynamic_state`、
`VK_EXT_color_write_enable`、`VK_EXT_transform_feedback`、`VK_EXT_conditional_rendering`、
`VK_EXT_index_type_uint8`、`VK_EXT_line_rasterization`、`VK_KHR_imageless_framebuffer`、
`VK_EXT_custom_border_color`、`VK_KHR_shader_float16_int8`、`VK_KHR_shader_float_controls2`、
`VK_EXT_memory_budget`、`VK_KHR_pipeline_library`、`VK_KHR_cooperative_matrix`。
**没有**：`VK_KHR_swapchain`、`VK_EXT_multi_draw`、`VK_KHR_incremental_present`。

→ 也就是说 PanVK 本体是 **headless** 的（只有 `VK_EXT_headless_surface`），present 这一环得靠
`VK_ANDROID_native_buffer` + `AHardwareBuffer`（有 `VK_EXT_external_memory_dma_buf` 支撑）自己搭 WSI，
或者继续走现有 vkbridge 的 present 通道；DXVK 侧需要的 feature 集合（dynamic rendering、sync2、
nullDescriptor、descriptor_heap、push_descriptor、BDA、descriptor indexing）**基本齐了**，缺
`VK_EXT_multi_draw`（DXVK 只是可选加速）和 swapchain（由外层解决）。

---

## 6. 基准（1024×1024 RGBA8 clear + 4 MiB readback，200 帧）

`panvkbench`（源码 `/tmp/panvk/panvkbench.c`），三轮独立运行：

| 轮次 | 吞吐（200 次 submit + 一次 QueueWaitIdle） | 单帧延迟（submit+fence wait，200 帧） | clear-only 吞吐 |
|---|---|---|---|
| 1 | 70.19 ms 总 → **0.351 ms/帧（2849 fps）** | avg 0.995 ms（min 0.638 / max 2.761） | 0.089 ms/帧 |
| 2 | 72.42 ms → **0.362 ms/帧（2762 fps）** | avg 0.949 ms（min 0.649 / max 2.748） | 0.086 ms/帧 |
| 3 | 69.34 ms → **0.347 ms/帧（2885 fps）** | avg 0.812 ms（min 0.518 / max 2.779） | 0.068 ms/帧 |

对比 vendor bridge 基线 **0.69 ms/帧（≈1447 fps）**：
* 批次吞吐口径：PanVK **快 ≈1.9–2.0×**；
* 单帧 submit+wait 口径（含一次 CPU 提交/驱动的往返等待，最接近"每帧同步"的老测法）：
  0.81–0.99 ms，与 0.69 ms **同量级**，稍慢。两者口径不同，不能直接说"变慢"。

每条命令流都是 1× `vkCmdClearColorImage`(1024×1024 RGBA8) + 1× `vkCmdCopyImageToBuffer`(4 MiB)，
带完整 layout transition + host-read barrier；每帧一个独立 command buffer（没有重复提交作弊）。

补充（真实 draw，无 readback，`panvktri ... <N>`，1024×1024 clear + 三角形）：
200 次 submit：88.98 ms → **0.445 ms/帧（2248 fps）**；复测 81.29 ms → 0.406 ms/帧（2460 fps）；
500 次 submit：182.97 ms → 0.366 ms/帧（2733 fps）。即纯绘制吞吐与 clear+readback 同一量级。

---

## 7. 环境 / 限制 / 未做项

* 未重启设备，未写任何分区，未动 `/data/adb/modules/**`、`/data/vendor/rootfs/opt/vkbridge*/`、
  presenter 与 `:3` 上的 X server，未做任何音频测试，屏幕保持关闭状态，未改网络。
* 所有产物：
  * `/data/local/tmp/panvk/libvulkan_panfrost.so`（已修补）+ `.orig`（原件）
  * `/data/local/tmp/panvk/libioctlspy.so`（ioctl 追踪/重写 preload，`IOCTLSPY=1` 打开日志）
  * `/data/local/tmp/panvk/icdprobe{,2,3}`、`panvkbench`、`panvktri`、`tri.vert.spv`、`tri.frag.spv`、`panvk-caps.txt`
  * 主机侧源码：`/tmp/panvk/{probe.c,probe2.c,probe3.c,ioctlspy.c,panvkbench.c,panvktri.c,tri.vert,tri.frag}`
  * 主机侧 glslang 15.3.0（源码编译）：`/tmp/panvk/glslang-src/build/StandAlone/glslangValidator`
* 内核侧参考：`/tmp/panvk/kbase/mali_kbase.ko` + `kbase_ioctl.asm`（`kbase_ioctl` 反汇编，用于提取真实
  ioctl 编号表）。
* 未做（可选后续）：把 PanVK 接进 Android loader 命名空间（`android_dlopen_ext` + `sphal`/
  `com.android.vulkan` namespace）；AHardwareBuffer/ImageReader WSI（PanVK 无 `VK_KHR_swapchain`，
  只有 `VK_EXT_headless_surface`，呈现必须走 `VK_ANDROID_native_buffer` + dma_buf 导入）；
  DXVK/VKD3D 实机跑分；多线程/多 queue 并发负载。

---

## 8. 复现命令

```bash
adb -s <DEVICE_SERIAL> shell
export LD_LIBRARY_PATH=/system/lib64:/vendor/lib64
logcat -c
/data/local/tmp/panvk/icdprobe3                                  # 256x256 像素验证
/data/local/tmp/panvk/panvkbench caps                            # 只出 caps，写 panvk-caps.txt
/data/local/tmp/panvk/panvkbench                                 # caps + 1024x1024 基准
logcat -d | grep MESA                                            # 驱动日志（tag 是 MESA）
```
