# MaliBridge 运行时三问分析：pNext sType 47 / memory type 0x4 / vksink 挂住

- 分析对象：`third_party/MaliBridge`（GPL-3.0，自编 Vulkan 桥），源码树 mtime 以 `client/wsi.c` 2026-11-22 01:12:43 为准
- 设备：`<DEVICE_SERIAL>`（`Mali-G925-Immortalis`，Vulkan 1.3.278），服务端 `pidof vkbridge-server` = 10199
- 约束遵守：**未改动** `third_party/MaliBridge/**` 任何 C 源码、未重新生成 codegen、未覆盖 `/data/vendor/rootfs/opt/vkbridge*/`、未重启/未杀 `vkbridge-server`、未动 `vkpresent`、未点亮屏幕
- 证据来源：源码逐行（文件:行号）、`/data/local/tmp/vkbridge-server.log`（只读 tail/grep）、`logcat -s vkpresent:V`（只读）、`third_party/Vulkan-Headers-1.4.341`（`vk.xml` / `vulkan_core.h` / `vk_layer.h`）
- 时间基准：设备本地时间 2026-11-22 01:1x–01:2x

## 0. 三个结论速览

| # | 现象 | 根因（一句话） | 危害 | 处置 |
|---|---|---|---|---|
| 1 | `pNext: structure type 47 is not bridged; dropped` | sType 47 是 Khronos loader 在调用 ICD 的 `vkCreateInstance` 前塞进来的私有结构 `VkLayerInstanceCreateInfo`，`vk.xml` 里只有枚举、没有 struct，codegen 结构上无法收录，运行时按设计丢弃 | **无**（不带任何 feature 信息；1.1/1.2/1.3/1.4 features 都在桥内，日志已证） | 只把这条告警降噪（白名单 47/48），协议哈希不变 |
| 2 | `memory: a resource allowing server types 0x4 gets no client type (not shareable; …5:0xf/s2S)` | 服务端只有 type 2（`0xb` = DL\|HV\|HOST_CACHED，dmaheap）可共享，客户端把它仅作为 **shared** client type 5 提供；未标 external 句柄的资源 `allow_shared=0` 被过滤成空集 | **对当前用法无害**：`vkb_ep_vkGetMemoryFdPropertiesKHR` 有 DEVICE_LOCAL 兜底（memory.c:639-646），实际导入落服务端 type 1，帧与回读都正常 | 降噪或保持；要真"可共享"须让资源走 external 句柄（wsi 的 scanout 图本来就是另一条路） |
| 3 | `vksink 1600 1000 6` 6 秒不退出，`timeout -s KILL` 才死 | present 成功后 `busy` 永远为 1（旧版 `hl_present` 不释放），3 张图各 present 一次后第 4 次 `vkAcquireNextImageKHR` 在 `acquire()` 里对 `UINT64_MAX` 空转 | 挂死 + 一帧都没上屏 | **树里已修**（`client/wsi.c:1598-1606`，mtime 01:12:43；lib 重建于 01:13:11），实测已自行退出且 120 fps 上屏 |

---

## 1. `pNext: structure type 47 is not bridged; dropped (logged once)`

### 1.1 现象

容器里跑 `vksink` 时客户端 stderr 打两条 warning，第一条即此。`VKB_ONCE` 语义：同一**源码行**只打一次（`common/vkb_log.h:23` 每行一个 `static int`），所以整机一生只出现一次。

### 1.2 根因

**sType 47 = `VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO`**，48 = `VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO`：

- `third_party/Vulkan-Headers-1.4.341/include/vulkan/vulkan_core.h:254` `VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO = 47`
- `…/vulkan_core.h:255` `VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO = 48`
- `…/registry/vk.xml:11972-11973` 两者都带脚注 `comment="Reserved for internal use by the loader, layers, and ICDs"`

它的真实定义在 `vk_layer.h`（不在 `vk.xml` 里）：

- `…/include/vulkan/vk_layer.h:103-116` `VkLayerInstanceCreateInfo { VkStructureType sType; const void *pNext; VkLayerFunction function; union { VkLayerInstanceLink *pLayerInfo; PFN_vkSetInstanceLoaderData pfnSetInstanceLoaderData; … } u; }`
- `…/include/vulkan/vk_layer.h:124-132` `VkLayerDeviceCreateInfo { … union { VkLayerDeviceLink *pLayerInfo; PFN_vkSetDeviceLoaderData pfnSetDeviceLoaderData; } u; }`

MaliBridge 客户端是**真 ICD**（`client/icd.c:109` `vk_icdNegotiateLoaderICDInterfaceVersion`、`client/icd.c:115` `vk_icdGetInstanceProcAddr`），所以 `libvulkan.so` 在调 `vkCreateInstance` 之前必然把 47 挂到 `pCreateInfo->pNext` 上（`VkLayerInstanceLink` 是 `pNext` 串起来的链表，链上每个节点对应一个 47）。设备侧同款用法可见 `layer/tests/test_support.h:102`、`host/devprofile/devclamp_layer.c:95`。

**为什么 codegen 收不进去**：`vkb_struct_size()` 表由 `vk.xml` 的 `<type category="struct">` 生成；`vk.xml` 里 47/48 **只有 `<enum>`、没有对应 struct**（`grep -c VkLayerInstanceCreateInfo vk.xml` = 0），`common/gen/vkb_gen_structs.c` 里也确实没有任何 `case 47/48`。即便强行收录也不能过桥：`u.pLayerInfo` 是**宿主地址空间**的链表指针、`u.pfnSetInstanceLoaderData` 是函数指针，跨 unix socket 传过去毫无意义且会泄漏客户端地址布局。

识别逻辑（真正决定"丢弃"的地方）：

- `common/vkb_wire.c:258` `next_known(const void *p)`：`.sType` → `vkb_struct_size()` 未命中 → `client_side()`（`common/vkb_wire.c:242`，白名单只有 present_id/present_wait 系列）也未命中 → 落到 `common/vkb_wire.c:267`
  ```c
  VKB_ONCE(VKB_LOG_WARN, "pNext: structure type %d is not bridged; dropped (logged once)", (int)b->sType);
  ```
  然后 `b = b->pNext; continue;` —— 链上其余元素照常编码，`vkb_enc_chain()`（`common/vkb_wire.c:273`）只发 `next_known` 命中的元素，`VKB_CHAIN_END` 收尾。
- 输出方向对称：`next_known_out()`（`common/vkb_wire.c:317`）在 `common/vkb_wire.c:326` 打 `output pNext: structure type %d is not bridged; left unfilled`。
- codegen 侧的既定策略，写在 `codegen/gen_vkbridge.py:18-19`：「pNext chains are sent element by element (u32 sType + struct), structs this generator does not know are skipped (logged once by the runtime)」。

**为什么它排在最前面**：loader 把 47 插在链头，于是 47 是**第一个**未收录元素，日志看起来像是"链被截断"，实际只是跳过一个 loader 私有节点。

### 1.3 影响：会不会让 DXVK/zink 拿到错误的 feature 集？

**不会。** 47 不携带任何 feature 字段，跳过它只影响 47 自己。

反证（同一份日志）：

```
vkCreateDevice: pEnabledFeatures set, chain: 1000066000 1000207000 1000335000
```

这三个数就是过桥的 sType：`1000066000` = `VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXTURE_COMPRESSION_ASTC_HDR_FEATURES`（`vulkan_core.h:392`）、`1000207000` = `…TIMELINE_SEMAPHORE_FEATURES`（`:329`）、`1000335000` = `…IMAGE_ROBUSTNESS_FEATURES`（`:403`）——feature 链确实逐元素到达服务端。

核心 1.1/1.2/1.3/1.4 features 也在桥内：`common/gen/vkb_gen_structs.c:14573`（Vulkan12Features）、`:14575`（Vulkan13Features）、`:14577`（Vulkan14Features）的 `vkb_struct_size` 分支，编码/解码实现分别在 `common/gen/vkb_gen_structs.c:15068` / `:15561`。`VkPhysicalDeviceVulkan13Features` 枚举值 = **53**（`vulkan_core.h:371`），与 47 无关。

真正会"丢 feature"的只有：应用把 feature 挂在**未收录扩展结构**上（`codegen/gen_vkbridge.py:43` `EXT_BLOCK_SUBSTR` 黑名单：video/ray_tracing/descriptor_buffer/shader_object/mesh_shader/portability/… 及 `codegen/gen_vkbridge.py:63` `STRUCT_BLOCK`）。要判断某个 sType 属于哪类，直接查 `vkb_struct_size` 表里有没有它即可。

### 1.4 建议补丁（不改 C 行为，只降噪）

**方案 A（推荐，零重新生成、协议不变）** —— 在 `common/vkb_wire.c` 加一个判定，两处 `VKB_ONCE` 前置守卫：

```c
/* Loader/layer plumbing: the loader puts these in front of vkCreateInstance/vkCreateDevice;
 * they carry host pointers (VkLayerInstanceLink), are local by nature, and vk.xml has the
 * enum only (no struct), so the generator cannot and should not know them. */
static int loader_internal(VkStructureType t)
{
    return t == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO || /* 47 */
           t == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO;     /* 48 */
}
```

- `common/vkb_wire.c:266-268` → `if (!loader_internal(b->sType)) VKB_ONCE(…);`（保留 `b = b->pNext; continue;`）
- `common/vkb_wire.c:325-327` 同样处理（输出方向）
- 可选：降为 `VKB_LOG_INFO` / 加 `VKB_LOG_DEBUG` 级别，方便下一代 loader 再插新 sType 时仍能查。

**方案 B（要"表驱动"就改 codegen，需重新生成）** —— 在 `codegen/gen_vkbridge.py:63` `STRUCT_BLOCK` 旁边加：

```python
# Loader-internal sTypes: enum only in vk.xml, host pointers inside; never bridged, never warned.
STYPE_DROP = {'VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO',
              'VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO'}
```

生成 `vkb_stype_is_loader_internal()` 到 `common/gen/vkb_gen_structs.c`（挨着 `vkb_struct_size`，`common/gen/vkb_gen_structs.c:14205` 附近），`common/vkb_wire.c` 两处改调它。

**协议哈希约束（两侧同步）**：

- 宏名是 `VKB_PROTOCOL_HASH`（**不是** `VKB_PROTO_HASH`），定义 `common/gen/vkb_gen.h:15`：`#define VKB_PROTOCOL_HASH 0x339e552905c4871cULL`
- 算法 `codegen/gen_vkbridge.py:929`：`hashlib.sha256(('\n'.join(cmd_ids) + '\n'.join(STRUCTS)))` 取前 16 位十六进制；`:945` 写出
- 校验两端：客户端 `client/conn.c:458` 发送、`:484` 报错 `the bridge server speaks protocol …; update the client ICD`；服务端 `server/server_conn.c:1365-1372` 比对，不匹配 `VKB_ERR("client %d (%s) speaks protocol %016llx, this server %016llx: refusing", …)` 后 `vkb_enc_u32(&c->r, 0)`
- 结论：**A、B 两案都不改 `STRUCTS` 与命令表，哈希不变，client/server 可各自单独重建**。任何"真把某个结构加进 `STRUCTS`"的改动都会改哈希 → 必须用同一份 `common/gen/` 重建两侧（旧的会直接被服务端拒绝，症状是全设备连不上，不是静默错数据）。
- 校验方法：`grep VKB_PROTOCOL_HASH common/gen/vkb_gen.h` 与两侧二进制里 `strings` 出来的值对齐。

---

## 2. `memory: a resource allowing server types 0x4 gets no client type (...)`

### 2.1 现象

```
memory: a resource allowing server types 0x4 gets no client type (not shareable; client types 0:0x1/s1 1:0x1/s0 2:0x11/s3 3:0x11/s4 4:0x21/s5 5:0xf/s2S)
```

### 2.2 根因（数据流全链）

**出处不是 `server/server_memory.c`，而是客户端映射函数**：

- `client/physdev.c:283` `uint32_t vkb_mem_bits_to_client(vkb_physdev *pd, uint32_t server_bits, int allow_shared)`
- `client/physdev.c:287-288` 两道过滤：`if (!(server_bits & (1u << pd->type_map[i].server_type))) continue;` / `if (pd->type_map[i].shared && !allow_shared) continue;`
- `client/physdev.c:291-300` `if (!bits && server_bits)` 才打这条 warning，`client/physdev.c:298` 是字符串，`:296-297` 拼出 `" %u:0x%x/s%u%s"`（client 序号:client flags/server 序号，`S` = shared）

**映射表是怎么建的**：`vkb_mem_setup`（`client/physdev.c:110` 起）

- `client/physdev.c:183`（HV 类型的准入条件，逐字）：
  ```c
  if (!(share & (1u << t))) continue; /* host-visible but not shareable: not offered */
  ```
  即：host-visible 的 server 类型只有在 `shareable_types` 里才给 client 类型，且标记 `shared=1`；其余 HV 类型干脆不提供。
- 服务端能力（日志逐字）：`device 990: driver memory types (type:flags/heap) 0:0x1/h0 1:0x7/h0 2:0xb/h0 3:0x11/h0 4:0x11/h0 5:0x21/h1; shared types 0x4`

| server type | flags | 含义 | 可共享 |
|---|---|---|---|
| 0 | `0x1` | DEVICE_LOCAL | 否 |
| 1 | `0x7` | DL\|HOST_VISIBLE\|HOST_COHERENT | 否 |
| 2 | `0xb` | DL\|HOST_VISIBLE\|**HOST_CACHED**（dmaheap） | **是**（`shared types 0x4` = bit2） |
| 3,4 | `0x11` | DL\|LAZILY_ALLOCATED | 否 |
| 5 | `0x21` | DL\|PROTECTED | 否 |

- 客户端因此只把 server 2 暴露成**一个 shared** 类型 → warning 里 `5:0xf/s2S`（client 5，flags `0xf`=DL\|HV\|COHERENT\|CACHED，来自 server 2，`S`=shared）。而 `0x4` 恰好只命中这个 shared 类型。

**`allow_shared` 为什么是 0**：

- 调用点 `client/memory.c:467` `fix_reqs(dev, r, allow_shared)` → `client/memory.c:469` 调映射
- `allow_shared` = `image_shareable()` / `buffer_shareable()`（`client/memory.c:479`、`:484`）= `can_share(dev) && vkb_map_get(&dev->shared_images, …) != NULL`
- 只有走 `vkb_ep_vkCreateImage` 且 `tiling==LINEAR`、非 sparse、`can_share` 时才会注入 `VkExternalMemoryImageCreateInfo` 并登记 `dev->shared_images`（`client/memory.c:426-443`（注入 `VkExternalMemoryImageCreateInfo`，成功后在 `:438` 登记 `shared_images`））
- **本次的 3 张 scanout 图不走那条路**：`client/wsi.c:455` 直接用 `vkb_wire_vkCreateImage(device, &ici, NULL, &img->image)` 发 wire（绕开 `vkb_ep_vkCreateImage`），所以永远不在 `shared_images` 里 → `allow_shared=0`
- 第三方路径更直接：`client/memory.c:624-631` `vkb_ep_vkGetMemoryFdPropertiesKHR` 把服务端 `fp.memoryTypeBits`(=0x4) 过一遍映射，**硬编码 `allow_shared=0`**（`client/memory.c:631` `vkb_mem_bits_to_client(pd, server_bits, 0)`）→ 对 dma-buf fd 属性这条路径，只要可共享类型只有一个，"not shareable" 必然出现

### 2.3 影响：会不会贴图失败 / 回读失败？

**不会，纯提示性。** 因为紧随其后有兜底（`client/memory.c:632-646`，注释本身就写明了这个 case）：

```c
/* Mali puts a dma-buf only in its host-visible cached type, which the client offers only as a
 * shared type (refused for imports): the bits came out 0, and an app that imports in a type
 * both the fd and the resource allow … had none. The device-local types without host
 * access (where images go) take an importable fd too: the server imports an fd with a
 * dedicated image or buffer in a type the fd and the resource both allow */
if (server_bits)
    for (uint32_t i = 0; i < pd->client_mem.memoryTypeCount; i++) {
        …
        if (!pd->type_map[i].shared && (f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) && !(f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) &&
            !((f | sf) & (VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT | VK_MEMORY_PROPERTY_PROTECTED_BIT)))
            pProps->memoryTypeBits |= 1u << i;   /* client/memory.c:645 */
    }
```

于是 `fp.memoryTypeBits` 从 0 补成 `0x3`（client 0/1，服务端类型 1/0），与 image 的 `req.memoryTypeBits` 相交非空 → `pick_type()`（`client/wsi.c:317-325`，先挑"含 `want` 属性"的最低位，否则挑最低可用位）选中 **client type 0 → server type 1（`0x7`）**，服务端 `fit_import_type()`（`server/server_memory.c:2221` 起）若发现 fd 不在该类型里会改挑一个双方都允许的类型。

实测印证（服务端日志，三次 scanout 图各一）：

```
dma-buf image b4000079dfb396b0 (pid 19627): format 44 1600x1000 tiling 1000158000 usage 0x12 flags 0x0
device 1004: first allocation in memory type 1 (flags 0x7, heap 0): 6402048 bytes, dma-buf import
```

即：**图形落在 server type 1**（不是 dmaheap type 2），`mem:` 行 `types 1:18M/3 2:0M/1` 也一致（3 张 6.25 MB 的图全在 type 1）。同一次运行里 1737 帧、presenter `readback: center px = 128,128,128,255`、`render: 120.0 fps` —— 清屏颜色被采样到，说明 `vkCmdClearColorImage` 写进 AHB 的字节被 presenter 正确读到（LINEAR 布局 + stride 1600 px 一致）。

**真会出错的情形**（都不属于当前用法）：

1. 应用要求"这个资源必须落在可导出/可共享的 dmaheap 类型"（例如自己 `vkGetMemoryFdKHR` 导出给别的进程，或要 `AHardwareBuffer` 语义的可 map 内存）。此时兜底只补 **非 HOST_VISIBLE 的 DEVICE_LOCAL 类型**，导出的 `VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT` 请求会落空 → 服务端 `vkAllocateMemory`/`vkGetMemoryFdKHR` 失败（`VK_ERROR_INVALID_EXTERNAL_HANDLE` 或 `OUT_OF_DEVICE_MEMORY`），表现为"贴图/导出失败"而不是回读错数据。
2. 应用把 `pNext` 链上的 `VkMemoryDedicatedAllocateInfo` 与 external 混用、又只接受 `0x4` 掩码做严格判断（自己 `& req.bits` 得 0）→ 应用侧报 "no compatible memory type"。
3. 驱动不再允许把 dma-buf 导入非 dmaheap 类型（Mali 目前允许；若某天 `fit_import_type` 兜不住）→ `vkAllocateMemory` 直接失败，swapchain 建图时报错。

**对 `gralloc AHardwareBuffer 的 LINEAR 图像 + vkCmdClearColorImage` 这个用法：无害，可忽略。** 现有 6 秒测试 1737 帧、120 Hz 上屏、readback 正确即为证。

### 2.4 建议修法（按收益排序，都不必现在动）

1. **什么都不做**：这条 warning 是"设计已知并已兜底"的说明，不是错误。若要静音，把它从 `VKB_LOG_WARN` 降为 `VKB_LOG_INFO`（`client/physdev.c:298`），或加一句"falling back to device-local types (see vkGetMemoryFdPropertiesKHR)"让读日志的人不误会。
2. **让 dma-buf fd 属性路径"至少给出可行的 bits"**：在 `client/memory.c:631` 之后已经这么做了；可把兜底抽成 `vkb_mem_bits_add_local(pd, bits)`，让 `fix_reqs`（`client/memory.c:469`）在"只是 import fd 属性"的场景也能复用，避免 warning（warning 本身来自 `bits==0` 的中间态）。
3. **真要"可共享"就明确意图**：给 scanout 图走 `vkb_ep_vkCreateImage`（或补一个"预登记 shared_images"的小入口），让 `image_shareable()` 返回 1；但注意 wsi 的 scanout 图是"服务端分配 AHB、客户端导入 dmabuf"反方向流程，**不需要**导出，改了反而多一层 external 协商。

---

## 3. `vksink 1600 1000 6` 6 秒不退出（挂死）

### 3.1 现象（用户描述的那一版）

- 容器里 `VK_ICD_FILENAMES=/opt/vkbridge-sink/vkbridge_icd.json … timeout -s KILL 25 /root/vksink 1600 1000 6`
- presenter 侧收到 **3 个 AHB handle** + index 更新；客户端此后不再前进，6 秒 deadline 多次过去也不退出，直到外壳 `timeout -s KILL`
- 测试体本身：`container/test/vksink.c` —— headless surface + `VKBRIDGE_PRESENT_SOCKET/INDEX` → `vkAcquireNextImageKHR(UINT64_MAX)` → 每帧 `vkCmdClearColorImage` → `vkQueueSubmit` → `vkQueuePresentKHR` → `vkQueueWaitIdle`；**没有** `vkDestroySwapchainKHR` / `vkDeviceWaitIdle`

### 3.2 根因：`busy` 永不释放 → 第 4 次 acquire 无限自旋

状态机（headless + AHB sink 路径，`sc->dmabuf != 0`、`copy_present == 0`）：

- 帧 0..2（3 张图各一次）：
  1. `acquire()`（`client/wsi.c:1129`）扫 `!busy && !acquired` 命中，置 `acquired=1`
  2. `vkQueuePresentKHR` 走同步分支：`client/wsi.c:1324` `vkb_wsi_wait_rendering(...)`（submit + `vkb_sm_wait_fences`，hold 500 ms）
  3. `client/wsi.c:1333-1338` 置 `acquired=0; busy = sc->dmabuf && !sc->copy_present;` → **busy=1**
  4. `client/wsi.c:1341` `sc->backend->present(sc, index, …)` → `hl_present` 写 1 字节 index 给 presenter
  5. **旧版 `hl_present` 到此结束，没有任何地方把 `busy` 清 0**（全仓唯一的其他清零点只有 `client/wsi.c:765` 的 late_thread 收尾和 `client/wsi.c:1351` 的 present 错误路径）
- 帧 3：三张图 `busy` 全为 1 → `acquire()` 循环里
  - `timeout == UINT64_MAX` → 不触发 `VK_NOT_READY` 分支
  - `now >= deadline`（`deadline = start + UINT64_MAX`）永不成立
  - `late_wait(sc, deadline)`（`client/wsi.c:779-794`，等 `sc->late_pending` 条件变量）在没有 late 帧时立即返回
  - `sc->backend->wait_free(...)`（`client/wsi.c:1156`）→ `hl_wait` 恒 `return VK_TIMEOUT`（`client/wsi.c:1609-1615`），`VK_TIMEOUT == 0` 不满足 `r < 0`，**不置 `sc->status`、不返回**
  - → `while` 再扫一遍，永远如此。**vksink 的 6 秒 deadline 写在 acquire 返回之后**，所以连检查的机会都没有。

一句话：**`busy` 是"这张图正在被显示方占用"的标记，headless sink 没有 `wl_buffer.release` 之类的回执通道（presenter 只读 socket、不回 ack，`server/server_memory.c:2214` 写完 handle 就 `close(sock)`；presenter 侧 `presenter/README.md:22` 亦写明"两条 socket … 单向，无握手 / 无 ack"），所以必须由 `hl_present` 自己释放；旧版没释放，就有第 3 帧之后必挂。**

### 3.3 证据（文件:行号）

- 置位：`client/wsi.c:1336` `sc->images[index].busy = sc->dmabuf && !sc->copy_present;`（async 分支是 `client/wsi.c:1301-1302`）
- 清零点只有两处：`client/wsi.c:1351`（仅 `r < 0` 错误路径）、`client/wsi.c:765`（仅 late 帧收尾）；`client/wsi.c:1604` 的清零是**补丁新增**
- `hl_wait` 恒 TIMEOUT、backend 表无 `present_async`/`wait_queue`：`client/wsi.c:1609-1622`
  ```c
  static VkResult hl_wait(vkb_swapchain *sc, uint64_t t) { … return VK_TIMEOUT; }
  const vkb_wsi_backend vkb_wsi_headless_backend = {hl_init, hl_present, hl_wait, hl_destroy};
  ```
  （结构体字段顺序见 `client/wsi.h` 的 `vkb_wsi_backend`：`init, present, wait_free, destroy, present_async, wait_queue` → 后两者为 NULL，所以 `client/wsi.c:1296` 的 async 分支对 headless 永不成立）
- `acquire()` 的循环与 deadline 判断：`client/wsi.c:1129` 起（`timeout==0` → `VK_NOT_READY`；`now >= deadline` → `VK_TIMEOUT`；`wait_free` 返回值只在 `r < 0` 时视为致命）
- presenter 侧协议是单向的：`alloc_scanout()` 把 `present_fd` 的副本交给服务端（`client/wsi.c:348-392`），服务端 `scanout_alloc()` 用 `AHardwareBuffer_sendHandleToUnixSocket` 写 handle（`server/server_memory.c:2111`）后立即 `close(sock)`（`server/server_memory.c:2214`）
- 服务端日志侧"挂住 vs 正常退出"的判别依据：挂住的那两次（pid 23602、29364）**没有** `frames: pid=…` 统计行，只有
  `01:10:05.923 process 29364 exited without destroying device 992; cleaning up`（启动 01:09:40.928，25 s = 外壳 KILL）；期间无 hitch、无 `frame is taking more than 10 s`，说明**不是 GPU/慢帧卡住，而是客户端状态机卡住**
- 旧版代码（快照 `/data/local/tmp/wsi-sink.tgz`，01:00:37，解到 `/tmp/wsi_hist/wsi.c`）：`hl_present` 写 `present_fd` 后直接返回、无 `busy` 清零；`hl_wait` 无 `usleep`

### 3.4 现状：树里已经修好，并已实测通过

`client/wsi.c`（mtime 01:12:43）已含修复，`/data/vendor/rootfs/opt/vkbridge-sink/libvulkan_droidbridge.so`（01:13:11）是修复后构建：

```c
/* client/wsi.c:1598-1606 */
/* The headless+sink path is synchronous: present() runs after the rendering is complete, so the
 * image is free for the app again as soon as its index has been handed to the sink. Without this
 * the image stays busy (set in vkQueuePresentKHR) and the app blocks in vkAcquireNextImageKHR
 * once every image has been presented -- a sink has no wl_buffer.release to clear it. */
if (sc->dmabuf && !sc->copy_present) {
    pthread_mutex_lock(&sc->lock);
    if (i < sc->count) sc->images[i].busy = 0;
    pthread_mutex_unlock(&sc->lock);
}
```

同时 `hl_wait` 加了 `usleep(200)`（`client/wsi.c:1613`），把"无图可取"从纯自旋变成 200 µs 轮询；index 通道拆成 `VKBRIDGE_PRESENT_INDEX`（`client/wsi.c:1006`、`hl_present` 写 `present_idx_fd`，`client/wsi.c:1593-1597`）。

**实测（只读日志，未启动任何测试）：**

| pid | 起 | 止 | 结局 | 服务端帧统计 |
|---|---|---|---|---|
| 19627 | 01:17:23.568 | 01:17:29.6 | **自己退出** | `frames: pid=19627 comm=vksink s=5.0 windows=5 n=1737 fps=346.6 worst_ms=15 over=0 hitches=none wait_ms=1551 … present_ms=3372` |
| 25117 | 01:19:22.610 | 01:19:28.7 | **自己退出** | `frames: pid=25117 comm=vksink n=1434 fps=286.5 present_ms=3280` |

同期 presenter logcat：`ahb: client connected` / `idx: client connected` / `slot 0,1,2: 1600x1000 format 5` / `render: 120.0 fps, slots=3 cur=0, presents=1009 renders=240, swap=0.93 ms/frame` / `readback: center px = 128,128,128,255` —— index 字节持续到达、合成线程 120 Hz 在跑、清屏颜色被采样到。

**所以用户描述的"挂住"属于 01:12:43 之前的二进制；当前树上该现象已不复现。** 依据：`frames:` 统计行只在客户端正常断开时打印，pid 23602/29364 没有、pid 19627/25117 有。

### 3.5 残余问题与建议（都不必改 C 源码也能做）

1. **测试体不留尾**：`vksink.c` 既无 `vkDestroySwapchainKHR` 也无 `vkDeviceWaitIdle`，退出后服务端仍打
   `process 19627 exited without destroying device 1004; cleaning up` / `left alive by its process, destroyed before the device: 2 command pool(s)`。
   建议在测试结束加：`vkDeviceWaitIdle(dev)` → `vkDestroySwapchainKHR` → `vkDestroyDevice` → `vkDestroyInstance`。这样 presenter 的槽位与 socket 也能在有生之年回收一次。
2. **presenter 槽位只追加、不回收**（`MAX_SLOTS=8`，`presenter/jni/present.cpp:38`；`presenter/README.md:29` 亦记）。当前这代 app（pid 24539，01:19:19 起）在 01:19:22 那次运行里已用掉槽 0/1/2（logcat 实证），下一次运行占 3/4/5，**再下一次只剩 6/7**：第三个 handle 走到 `presenter/jni/present.cpp:121` 打 `more than 8 swapchain images, dropping` 被直接丢弃，而该图的 index 字节又被 `presenter/jni/present.cpp:166` 的 `if (b < MAX_SLOTS)` 忽略 → 那一张图**永远不上屏**，测试表现为周期性黑帧/只显示两张图的图案，而不是报错。跑测试前先看 logcat 的 `slot N:` 计数，到 8 就只能重启 presenter app（本报告未重启任何进程）。
3. **120 Hz 是上限、346 fps 是余量**：`present_ms=3372` 是 5 s 里 present 路径的开销（每帧约 1.9 ms，主要是 `vkb_wsi_wait_rendering` 的 submit + `vkb_sm_wait_fences` 同步往返），`wait_ms=1551` 是 acquire 侧等待。sink 需要"渲染完成后才发 index"，所以这个顺序不能省；若以后要拉高帧率，方向是给 headless 加 `present_async`（写完 index 立刻返回、把 fence 结果延迟到下一次 acquire 检查），或把 `VKBRIDGE_PRESENT_HOLD_MS`（默认 500 ms，`client/wsi.c:696-697` 注释、`:716-721` 解析）按 sink 场景调小 —— 注意 hold 超时会走 `late` 分支（`client/wsi.c:1325-1329`）：**该帧跳过 `backend->present`，index 不发**，即静默丢帧，调小 hold 会更容易丢帧。
4. **无跨进程 fence → 撕裂**：presenter 采样时不看生产方的 dma-fence（`presenter/README.md` 记录），AFBC/LINEAR 都是这样。要消除撕裂只能在协议里加 fence fd（`VK_EXTERNAL_MEMORY_HANDLE_TYPE`/`VK_EXPORT_SEMAPHORE` 或 sync_file），属于新功能，不在本次范围。
5. **熄屏时 presenter 是死转**：`eglSwapBuffers` 在不可见 SurfaceView 上立即返回，`render: 120.0 fps` 才是真上屏。做性能判定时用 presenter 的 `render:` 行，不要用客户端 `RESULT … fps`（客户端可跑到 900+ fps 而没有一帧上屏）。

---

## 附录 A 现场定位方法（只读，可复现）

```bash
# 1) 服务端：谁在跑、跑没跑完
adb -s <DEVICE_SERIAL> shell su -c 'tail -40 /data/local/tmp/vkbridge-server.log'
adb -s <DEVICE_SERIAL> shell su -c 'grep -n "frames: pid=" /data/local/tmp/vkbridge-server.log | tail'
#   有 frames: 行 = 客户端正常断开；只有 "exited without destroying device" = 被 KILL（挂住/超时）

# 2) presenter：槽位、索引、真实上屏帧率
adb -s <DEVICE_SERIAL> shell su -c 'logcat -d -s vkpresent:V | tail -40'
#   期望：slot 0..2 / render: 60 或 120 fps / presents 增长；presents 不涨 = 客户端没发 index

# 3) 客户端挂在哪：容器内看进程还在不在、栈顶（不改任何状态）
adb -s <DEVICE_SERIAL> shell su -c 'ps -A -o pid,stat,wchan:20,args | grep [v]ksink'
#   R 状态 + 高 CPU = acquire 自旋；D/S 状态 + 无 CPU = 卡在 RPC 往返

# 4) 判断是"present 路径"还是"acquire 路径"
adb -s <DEVICE_SERIAL> shell su -c 'grep -c "dma-buf image .* ($PID)" /data/local/tmp/vkbridge-server.log'   # 3 = 3 张图已建好
adb -s <DEVICE_SERIAL> shell su -c 'grep -n "hitches over 100 ms in process $PID" /data/local/tmp/vkbridge-server.log'
#   有 hitch = GPU/驱动慢；没有 = 客户端状态机问题（本次就是这种情况）
```

## 附录 B 术语与代码索引

| 概念 | 位置 |
|---|---|
| `busy` / `acquired` 语义 | `client/wsi.h` `vkb_swap_image`；置位 `client/wsi.c:1336`，释放 `client/wsi.c:1604`（补丁）/ `:765`（late）/ `:1351`（错误） |
| 同步 present 路径 | `client/wsi.c:1324-1347` |
| async present 路径 | `client/wsi.c:1296-1312`（headless 无 `present_async`，不适用） |
| headless backend | `client/wsi.c:1589-1622` |
| acquire 状态机 | `client/wsi.c:1129-1163` |
| scanout AHB 分配（服务端写 handle 到 socket） | `server/server_memory.c:2111`、`:2189-2216`、`:2214`（写完即 close） |
| `fit_import_type` 兜底 | `server/server_memory.c:2221` 起 |
| 内存类型映射 | `client/physdev.c:110`（建表）、`:183`（HV 准入）、`:283-301`（映射 + 告警） |
| dma-buf fd 属性 + DEVICE_LOCAL 兜底 | `client/memory.c:624-648` |
| pNext 链编解码 | `common/vkb_wire.c:242/258/267/273/317/326/514` |
| 结构表 / 大小表 | `common/gen/vkb_gen_structs.c:14205`（`vkb_struct_size`）、`:14573-14577`（1.2/1.3/1.4 features） |
| 协议哈希 | `common/gen/vkb_gen.h:15`、`codegen/gen_vkbridge.py:929/945`、`client/conn.c:458/484`、`server/server_conn.c:1365-1372` |
| codegen 收录策略 | `codegen/gen_vkbridge.py:18-19`（pNext 逐元素）、`:39`（CORE_FEATURES）、`:43`（EXT_BLOCK_SUBSTR）、`:63`（STRUCT_BLOCK）、`:639-640`（STRUCTS/CHAIN_STRUCTS） |
