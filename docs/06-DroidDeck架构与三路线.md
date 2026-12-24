# DroidDeck × XRING O1（jinghu）GPU 适配 · 开局简报

> 给「新会话」用。目标：**让 DroidDeck 在小米平板 7 Ultra（jinghu / XRING O1 / Mali-G925）上真正跑通 GPU 加速**。
> 本文件只写与本目标有关的事实、已验证结论、可动手的杠杆与红线；更广的项目背景见 `docs/07-五条硬墙与运维坑.md`。

---

## 1. 设备与硬墙（一句话版）

| 项 | 值 |
|---|---|
| 机器 | jinghu = 小米平板 7 Ultra，25032RP42C，Android 17，kernel `6.18.21android…ogki5536829934k`（4K 页，VA_BITS=39） |
| GPU | **Mali-G925-Immortalis MC16 r0p1**，Vulkan **1.3.278**（vendor 驱动），`/dev/mali0`（kbase **r49p1-04eac0**，CSF） |
| 内存 | 15.9 GB + 8 GB swap + 16 GB zram（跑 DroidDeck 桌面会话时 free 常剩 1–2 GB） |
| 面板 | 3200×2136 @ 120 Hz |
| Root | KernelSU 可用（`setenforce 0` 可），DroidDeck **自身免 root** |

**四条硬墙（任何方案都必须绕过，别重复试）**

1. **Mali 的 dma-buf 只能 import，不能 export**（`VK_EXT_external_memory_dma_buf` features = `0x4` = dedicated_only）→ 跨进程共享帧必须由**消费方**分配（`AHardwareBuffer` 或 `/dev/dma_heap/system`）。
2. **Android EGL 没有 `EGL_EXT_image_dma_buf_import`**（只有 `EGL_ANDROID_image_native_buffer`）→ 上屏只能走 **AHB handle**。
3. **平台 Vulkan loader 忽略 `VK_DRIVER_FILES` / `VK_ICD_FILENAMES`**（只认 `/vendor/etc/vulkan/icd.d/*.json`）→ 自定义 ICD 必须**直连**（`dlopen` + `vk_icdNegotiateLoaderICDInterfaceVersion`）。**注意：这条只约束 Android 侧进程；guest（proot/Debian）里的 loader 是 Mesa 自己的，照常认 env。**
4. **Xvnc/软件 GLX 没有 DRI3** → `glXBindTexImageEXT` SIGSEGV（这条只影响我们旧的 X11 路线，与 DroidDeck 无关）。

---

## 2. DroidDeck 现状（已在本机实测）

### 2.1 装了什么

| 包 | 版本 | 说明 |
|---|---|---|
| `com.antutu.benchmark.full` | **0.7.1 / vc19 / targetSdk 34** | 「antutu 跑分变体」，**只是改包名伪装，功能与 standard 完全一致**；用户日常用这个 |
| `com.droiddeck.launcher` | 0.7.1 / vc19 / targetSdk 28 | standard 变体 |
| `com.droiddeck.launcher.mali` | 0.5.5.3 | 旧的 MaliBridge 专版，已淘汰，可忽略 |
| `com.droiddeck.shortcuts` | — | 快捷方式辅助 |

变体定义在源码 `tools/release/variants.txt`：standard → `com.droiddeck.launcher`；pubg → `com.tencent.ig`；antutu → `com.antutu.benchmark.full`；ludashi → `com.ludashi.benchmark`。

### 2.2 架构（关键）

- **guest**：`/data/user/0/<pkg>/files/linuxfs`（Debian 系，**Plasma 6 / KWin 6 / Qt6**），用 **proot** 起（`libproot.so -i 10344:10344 -r …/linuxfs`），bind 大量宿主目录，其中 **`/dev/mali0 → /dev/dri/renderD295`**（所以 guest 里能看到 GPU 节点！）。
- **会话入口**：`am start -n <pkg>/com.droiddeck.launcher.SessionActivity`（侧栏图标会失效，用这个最稳）。起来后：
  - `kwin_wayland_wrapper` → `kwin_wayland --wayland-display wayland-0 --socket wayland-1 --width 3200 --height 2136 --no-lockscreen --xwayland`
  - `plasmashell`、proot 进程组
- **合成器就在 app 进程里**：`libdroiddeckwayland.so`（闭源），socket 在 `files/.wayland-rt/wayland-0`；客户端 buffer 走 **AHardwareBuffer/dma-buf**，上屏用 **`ASurfaceControl` + `ASurfaceTransaction`** → 每窗口一个 Surface → HWC 硬件合成。→ 这是它「桌面丝滑」的真机制，**闭源、不可复用**。
- **guest 里已有全套运行时组件**（`files/linuxfs/root/.local/share/droiddeck-components/store/`）：
  - `DD-FEXCore-2611+74-nightly`
  - **`DD-dxvk-arm64ec-3.1.1+240-nightly`**（DXVK **3.1.1** arm64ec！）
  - **`DD-vkd3d-proton-arm64ec-3.1+83-nightly`**
- **guest Mesa 是 DroidDeck 自建分支**：`Mesa 26.0.8-1ubuntu0.3+droiddeck1`，ICD 清单齐全（`virtio`（Venus）/`panfrost`（PanVK）/`lvp`/`gfxstream`/`asahi`/…）。
  - **`libvulkan_panfrost.so` 15,248,064 B 就在 guest 里**（`panfrost_icd.json`，api 1.4.335）。

### 2.3 GPU 路由逻辑（0.7.x 自动选择）

源码位置：`app/src/main/java/com/droiddeck/launcher/session/MaliAutoRoute.kt`、`…/VenusComponent.kt`、`…/gpu/SystemVulkanDriver.kt`。

三态：**BRIDGE / VENUS / NONE**

```
VenusComponent.wanted() =
    !DeviceSupport.adreno()
 && !SystemVulkanDriver.isAvailable()      // 非「系统驱动直通设备」(PowerVR/Xclipse)
 && SessionPrefs.venus(context)
 && available(context)                     // APK 有 assets/venus/libvulkan_virtio.so
                                           // 且 nativeLibraryDir 有 libvirgl_test_server.so
 && hostVulkanTooOld(context) == null      // 宿主 Vulkan ≥ 1.2
```

jinghu：Mali（非 Adreno）、宿主 Vulkan 1.3.278 → **满足 Venus 的全部条件** → 默认应走 **VENUS**，BRIDGE 是备选。
（本机 APK 实测确实带齐 Venus 组件：`assets/venus/libvulkan_virtio.so` 1,846,368 B + `lib/arm64-v8a/{libvirgl_test_server.so, libvirgl_render_server.so, libvirglrenderer.so}`。）

### 2.4 三条 GPU 路线的实际含义

| 路线 | 机制 | 代价 | 备注 |
|---|---|---|---|
| **VENUS** | guest 加载 Mesa Venus ICD `libvulkan_virtio.so`（`VN_DEBUG=vtest`）→ unix socket `files/venus/vtest.sock` → app 内 `libvirgl_test_server.so --venus --no-virgl` fork `libvirgl_render_server.so` per client → **replay 到 Mali 系统驱动（真 GPU 直通）** | 每条命令跨 socket 序列化 + WSI 走软件（`MESA_VK_WSI_DEBUG=sw`：blit→memcpy wl_shm→gamescope 上传→合成） | 上游实测 Pixel 9 Pro/G715：Silksong 720p **47–52 fps**；我们这台未测 |
| **BRIDGE**（MaliBridge） | guest 用 `usr/local/lib/vkbridge/libvulkan_droidbridge.so`（**855,688 B，md5 `dee78c92…`**）→ app 内 `libvkbridge_jni/server.so` → Mali | 每条命令过 unix socket + 帧回读 | 他们合并的是 **MaliBridge v0.5.4.2**；**我们自编的版本功能更多**（见 §3） |
| **GUEST PanVK**（尚未被它的自动路由使用，但组件已就位） | guest 直接 `VK_ICD_FILENAMES=…/panfrost_icd.json`，用 guest 里那份 **Mesa 26 的 `libvulkan_panfrost.so`**，走 proot bind 进来的 `/dev/dri/renderD295`（= `/dev/mali0`） | 无 socket、无回读（同一进程内），Vulkan **1.4** 原生 | ⚠️ 需要 `PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1`（G925 未被上游列为受支持，二进制里就是那句警告）；**这是我们最大的未探索红利** |

### 2.5 Mali 兼容层（它自己带的）

- 隐式层：`assets/linuxfs/usr/local/share/vulkan/implicit_layer.d/VkLayer_droiddeck_mali_compat.json`
  → `library_path=/usr/local/lib/droiddeck-mali/libVkLayer_droiddeck_mali_compat.so`（133,392 B），`api_version 1.4.357`，描述 **"Features DXVK requires and Mali lacks, made up for"**，关闭开关 `DROIDDECK_MALI_COMPAT_DISABLE=1`。
- 补的东西（上游 PR #2157 一类）：`fillModeNonSolid`→实心、`multiViewport`→只留第一个、`robustBufferAccess2`→降 v1、`shaderClipDistance/CullDistance`→varying+`OpKill` 模拟、`textureCompressionBC`→`bcdec` CPU 解码到 RGBA8、`dualSrcBlend`→`SRC_ALPHA`；另做 **SPIR-V 1.6→1.3 降级**（老 Mali 编译器在 SPIR-V 1.4 接口处崩）。
- 推论：**如果改走 GUEST PanVK（Vulkan 1.4，特性齐全），这层兼容层可能整层都不需要** —— 打开它的显式关断开关做 A/B 即可验证。

---

## 3. 我们手上可迁移的资产（本会话做出来的，直接用）

| 资产 | 位置 | 为什么有用 |
|---|---|---|
| **自编 MaliBridge（v9，8 补丁）** | `docs/present/*.patch` + `tools/merge-icd.sh`；产物 md5 `96a08dc262d125b9913d596be8986858`（1,098,384 B） | 相比它内置的 855,688 B 版：**cached readback（2× 读带宽）**、MIT-SHM/零拷贝/damage、**sink 协议 v2 + offered 零拷贝**、sink 重连、core-gate 修复（修「core 名字跳地址 0」，**很可能就是 DXVK 2.x/3.x 崩溃的根因**） |
| **panvk（修好的）** | `container/panvk/`、`/data/local/tmp/panvk/libvulkan_panfrost.so`（md5 `b6f01d28…`） | `JimVulkan/mali-panvk` r10；**kbase ioctl 4 字节 bug 已修**（`CS_QUEUE_GROUP_CREATE` 号算错成 `0xC070803A`，内核白名单只认 `0xC028803A`；脚本 `container/panvk/kbase-ioctl-fix.py`）。修好后 **PanVK-G925-Immortalis、Vulkan 1.4.363、clear/draw 正确、1024² clear+readback 0.35 ms/帧（≈2850 fps，比 vendor bridge ~2×）** |
| **panvk caps 事实** | `container/panvk/panvk-caps.txt` | dynamic_rendering / sync2 / **robustness2（nullDescriptor 等全 YES）** / push_descriptor / descriptor_heap / copy_commands2 / create_renderpass2 全有；`KHR_swapchain` 无；`incremental_present` 无；`EXT_external_memory_dma_buf` 有；`ANDROID AHB` rev 5 |
| **DXVK 1.10.3 + zink 结论** | `container/DXVK-GPU.md`、`ZINK.md` | 我们侧：DXVK **1.10.3** 可用（离屏 740 fps、present 190 fps），**2.3.1 在 wine 6.0.3 下必崩**（winevulkan 只到 1.2.170，没有 1.3 core thunk）。DroidDeck 用 **DXVK 3.1.1 arm64ec + Proton/FEX**，因此必须让它走 **Vulkan 1.4 的 ICD（Venus 或 panvk）**，不能降级 |
| **AHB 直上屏 presenter** | `presenter/`（APK md5 `872b3975…`） | 我们自己的 Android 端显示端，**120 Hz 钉帧 + AHB 零拷贝 + 输入转发**；如果哪天要把我们自己容器接到它合成器上，这是现成零件 |
| **wlcomp 最小 Wayland 合成器** | `wlcomp/`（容器二进制 md5 `85af93f3…`） | 含 damage 裁剪、剪贴板、相对指针、全屏快路径；可作为「我们自己的 DroidDeck 替代前端」 |

---

## 4. 本机已经看到的 DroidDeck 行为（实测基线）

- 会话能起：`kwin_wayland` scene 实测 **3200×2136**（`screen fit, center: 3200x2136 scene shown 3200x2136`），`plasmashell` 正常，桌面可用。
- 性能：`DroidDeckWayland [pacing]` 里 tick 迟到 1.7–2.0 ms 常态（600 tick 中 ~200 次 >2 ms），未见明显掉帧；具体 fps 未在本机量化（新会话第一件事就是量化）。
- 输入：进会话后 Android 切 `pointer capture: RELATIVE`，但 DroidDeck 的 evdev 原始鼠标通道默认关 → KDE 内走绝对坐标映射，**系统 `touchpad_pointer_speed` 与 KWin `PointerAcceleration` 双双不生效**（用户体感「KDE 内怎么调都没反应」）。开关键名 = prefs **`drawer_evdev_mouse`**。
- 触控板相关配置已被用户要求**全部回滚到出厂**（guest `kwinoutputconfig.json` = 1280×720 scale 2；无 `kcminputrc`；`drawer_evdev_mouse` 删除；系统 `pointer_speed=0`、`touchpad_pointer_speed=-1`）。新会话若再动，先征得同意。

---

## 5. 新会话建议的推进顺序（按性价比）

**第 0 步：先量化，别猜。**

1. 起会话，记录**实际生效的 GPU 路线**：
   ```bash
   adb logcat -c
   adb shell "am start -n com.antutu.benchmark.full/com.droiddeck.launcher.SessionActivity"
   adb logcat -d | grep -iE "MaliAutoRoute|venus|virgl|vkbridge|GPU|ICD|VK_|panvk" | head -60
   ```
   同时在 guest 内看：`echo $VK_ICD_FILENAMES`、`ls /proc/*/environ` 里带 `virtio_icd.json` 的进程、`ps | grep virgl`。
2. 量 fps：guest 内 `vkcube`（有则用）/`glxgears`（Xwayland）+ **presenter/app 侧 `DroidDeckWayland [pacing]` 数字**，记下「桌面静止 / 拖动窗口 / 全屏 GL」三档。

**第 1 步（最高红利，最可能成功）：试 GUEST PanVK 直连。**
- 在 guest 会话 shell 里：
  ```sh
  export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/panfrost_icd.json
  export PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1
  vulkaninfo --summary   # 期望看到 PanVK-... 而不是 virtio/venus
  ```
- 若建 device 失败：`MESA_DEBUG=1`、`PANVK_DEBUG=startup`、`dmesg | tail`（kbase 报错会在这里）。
- **若成功** → 直接给 DXVK 3.1.1 一条 Vulkan 1.4 通路，且**不再需要 Venus 的 socket 序列化**；再开 `DROIDDECK_MALI_COMPAT_DISABLE=1` 做 A/B，看兼容层是否可省。
- 已知风险：guest 里那份 Mesa 26 panvk 若同样踩 CSF ioctl 大小问题，会报 `CS_QUEUE_GROUP_CREATE failed (err=25)`（**logcat 标签是 `MESA`**）；解法就是我们的 `kbase-ioctl-fix.py`（改 4 字节）。

**第 2 步：若 Venus 才是可用路线 → 优化 Venus。**
- 确认 `VN_DEBUG=vtest` 日志、量 socket 往返占比；参照上游结论（readback 走 Mali 隐藏 cached 内存类型 + `DMA_BUF_IOCTL_SYNC`，memcpy 7–10 ms → 1.3 ms）——**我们在 `VKBRIDGE_CACHED_READBACK` 上得到过同构结果（2×）**。
- WSI：Android 无 `EGL_EXT_image_dma_buf_import`，`MESA_VK_WSI_DEBUG=sw` 是必需的（它已经这么设）。

**第 3 步：若走 BRIDGE → 直接把我们自编的 ICD 换掉它那份。**
- 把 `assets/linuxfs/usr/local/lib/vkbridge/libvulkan_droidbridge.so`（855,688 B）替换成我们的 **v9（1,098,384 B，8 补丁）**，协议需与服务端匹配（我们把 sink/offer 协议改过，**服务端也要换成我们的 `vkbridge-server`**，或者先只上 `core-gate + cached readback` 两个纯客户端侧补丁做最小验证）。
- 预期收益：cached readback 2×、core-gate 修 DXVK「跳地址 0」、damage 裁剪。
- 注意：`third_party/` 不在仓库里以子模块形式存在，**补丁链就是唯一真相**（`tools/merge-icd.sh --profile full` 可一键重建）。

**第 4 步：DXVK 侧验证。**
- guest 组件里是 `DD-dxvk-arm64ec-3.1.1+240-nightly` + `DD-vkd3d-proton-arm64ec-3.1+83-nightly`。
- 判据：`DXVK_HUD=fps,devinfo` 出现数字且 `devinfo` 显示的是 **PanVK** 或 **virtio(Venus)**，不是 lvp；`vkd3d` 侧看 `VKD3D_DEBUG=warn`。

---

## 6. 红线（用户明示，长期有效）

1. **DroidDeck 相关只做本地**：不向上游提 issue/PR/评论、不提交补丁。
2. **不刷分区、不重启设备**（远程操作，卡重启要等人到现场）。
3. **只 kill 自己记下的 pid**：禁 `pkill -f` / `pkill -x` / `killall`（曾 `pkill -x Xvnc` 误杀生产桌面）。
4. **禁发声测试**（音量不动）。
5. 屏幕不用时熄灭；任务结束挂起本电脑。
6. 改动 guest 配置文件前**先备份**（`.bak-<原因>`），用户可能要求一键回滚。
7. 会话必须**完全退出并 force-stop** 才会重读配置（app 内存缓存）。

---

## 7. 常用命令速查

```bash
export PATH="$HOME/opt/android/android-14:$PATH"

# APK 与资产
APK=$(adb shell "su -c 'ls /data/app/*/com.antutu.benchmark.full-*/base.apk'" | tr -d '\r')
adb shell "su -c 'cp $APK /data/local/tmp/dd.apk && chmod 644 /data/local/tmp/dd.apk'"
adb pull /data/local/tmp/dd.apk /tmp/dd.apk

# 会话
adb shell "am start -n com.antutu.benchmark.full/com.droiddeck.launcher.SessionActivity"
adb shell "su -c 'ps -A -o PID,ARGS | grep -E \"kwin_wayland|libproot|virgl|vkbridge\" | grep -v grep'"
adb shell "su -c 'am force-stop com.antutu.benchmark.full'"     # 退会话

# guest 里的文件（注意：guest 就是宿主目录树）
R=/data/user/0/com.antutu.benchmark.full/files/linuxfs
# 内核侧证据
adb shell "su -c 'dmesg | tail -40'"
adb shell "su -c 'cat /proc/$(pidof kwin_wayland)/environ | tr \"\\0\" \"\\n\" | grep -i -E \"VK_|VTEST|MESA|PAN\""'
```

---

## 8. 参考（仓库内）

- [`07-五条硬墙与运维坑.md`](07-五条硬墙与运维坑.md) —— 早期阶段（WinPlay + 容器 GPU 全链路）的历史会话记录。
- `container/PANVK.md`、`container/PANVK-AHB.md` —— panvk 4 字节修复、caps、AHB 直出与 GPU_SHAREABILITY_FAULT 现象。
- `container/ICD-MERGE.md`、`docs/present/INDEX.md` —— 我们 8 个补丁各解决什么、收益、开关。
- `container/VKBRIDGE-AUDIT.md` —— core 名字跳地址 0 的根因（GIPA/GDPA 门控不对称）。
- `container/READBACK-CACHED.md` —— cached readback 2×（与上游 Venus 的 `DMA_BUF_IOCTL_SYNC` 发现同构）。
- `droiddeck_ref/` —— 从它 APK 里抽出来的会话脚本、`VkLayer_droiddeck_mali_compat.json`、`VkLayer_droiddeck_vramcap.json`、`droiddeck-game-gpu.sh` 等。
