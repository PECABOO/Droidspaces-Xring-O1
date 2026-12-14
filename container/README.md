# container/ — 容器内（Ubuntu 26.04）GPU / 桌面 / 键鼠 / 功耗 / Wine 栈

容器内核心技术栈包括：**Mali 图形**（PanVK `kbase-20261208` + `xwayland-kbase v1.2.0` + `libgbm` shim）、**GNOME 50 + `mutter-anland` 主线桌面**（及早期 `niri-anland` 对比路线）、**键鼠桥接**（`input-bridges`）、**T22 省电闭环**（`powersave`）、**T26 平板本地内核模块编译**（`kbuild-tools`）、**桌面系统配置与自研 `@u2604` 扩展**（`desktop-config`、`gnome-extensions`）以及 **Wine + DXVK + 原生 ARM64 Steam**。

```
container/
├── setup-mali-stack.sh                     # O3 Mali 栈 + libgbm 垫片 + ICD + card0
├── u2604-container-localization.sh         # nosnap 钉死 + PackageKit polkit + zh_CN/Asia-Shanghai
├── u2604-apps-arm64.sh                     # 10 款 ARM64 非 Snap 应用
├── libgbm-shim/shim.c                      # 38 个 gbm 符号的转发垫片（可重编）
├── panvk/                                  # PanVK + Native Panfrost kbase-20261208（见 panvk/README.md）
│   ├── patches-kbase-20261208/             # 12 个 MIT 补丁（Alhkxsj/mesa kbase-20261208 P0+P1）
│   ├── patches/                            # 5 个 v1.1.0 早期参考 MIT 补丁
│   ├── u2604-gpu-stack                     # GPU 栈切换命令（status / panvk / panfrost / bridge）
│   ├── panvk-run                           # PanVK + Zink/kopper 隔离运行包装
│   └── panfrost-run                        # Native Gallium Panfrost + PanVK 隔离运行包装
├── mutter-anland/                          # GNOME 50 主线：4 个干净源码补丁 + 重建脚本（见 mutter-anland/README.md）
├── xwayland/                               # GNOME Xwayland 智能包装 + xwayland-kbase v1.2.0 包装 + 验证（见 xwayland/README.md）
│   ├── Xwayland                            # GNOME/Mutter 会话包装（auto glamor / -shm）
│   ├── Xwayland-kbase                      # eMoonT/xwayland-kbase v1.2.0 启动包装
│   └── xwayland-glamor-verify.sh           # XWayland glamor 一次性验证脚本
├── input-bridges/                          # 容器侧触控板 & 磁吸键盘桥接守护、CLI、systemd unit 与单测（见 input-bridges/README.md）
├── powersave/                              # T22 亮熄屏省电闭环守护、CLI、devfreq 钩子与单测（见 powersave/README.md）
├── kbuild-tools/                           # T26 平板本地 ARM64 模块编译（u2604-build-ko）与 kCFI 审计（见 kbuild-tools/README.md）
├── desktop-config/                         # 会话入口、PipeWire 48kHz、PAM、udev、Chromium、fstrim 与音量同步（见 desktop-config/README.md）
├── gnome-extensions/                       # 自研 GNOME Shell 50 扩展（android-brightness@u2604、clock-left@u2604、snappy-swipe@u2604）
├── niri-anland/                            # legacy 对比路线：niri 构建脚本与会话包装
│   ├── build-niri-ubuntu2604.sh            # 出 3 个 .deb（含 sd-notify 0.5 修复）
│   ├── config.kdl                          # niri 配置（3200x2136 scale 2.0）
│   ├── ubuntu2604-desktop-session          # 会话启动包装（环境变量全在这）
│   └── desktop-session.service             # systemd unit
├── wine/
│   ├── setup-wine-dxvk.sh                  # Hangover + DXVK + Box64 v0.4.5 + Wine 11.23
│   ├── BUILD-DXVK-BOX64.md                 # DXVK v3.2.1 (arm64ec / x64) 与 Box64 可复现构建指南
│   ├── t14-polish/                         # T14 Hangover/Wine CJK/HiDPI/音频完善包与 72 项离线测试（见 wine/t14-polish/README.md）
│   ├── bin/wine-mali                       # ARM64 原生 + x86 32-bit（WoW64）
│   ├── bin/wine64-box                      # x86_64（Box64 + Wine 11.23）
│   ├── bin/wineserver-box                  # x86_64 wineserver 的 Box64 包装
│   └── dxvk_probe.c                        # D3D11 硬件探针（x86 / x64 通用）
└── steam/                                  # 原生 ARM64 Steam 一键安装器 + PanVK 兼容层（见 steam/README.md）
    ├── u2604-install-steam                 # 在线从 Valve 官方 CDN 拉取校验并一键复现完整环境
    ├── u2604-install-steam.desktop         # 桌面/菜单一键安装入口（标准脚本图标 Icon=text-x-script）
    ├── steam-panvk                         # Steam 桌面启动器（X11/CEF + -nobigpicture）
    ├── steam-panvk.desktop                 # 安装后生成的 Steam 启动入口（Icon=steam-panvk）
    ├── deploy-steam-installer.sh           # rootfs 打包辅助：把一键脚本部署到系统与桌面
    └── compat-hangover/                    # Hangover 11.16 + DXVK 2.7.1 (arm64ec) Steam Play 注册模板
```

## 0. `v1.2.0` 新增源码组件速览

- **GPU 与 Xwayland**：[`panvk/README.md`](panvk/README.md)（`kbase-20261208` 12 个 P0/P1 MIT 补丁 + `u2604-gpu-stack`）、[`xwayland/README.md`](xwayland/README.md)（`eMoonT/xwayland-kbase v1.2.0` 与 GNOME `Xwayland` 包装）以及 [`mutter-anland/README.md`](mutter-anland/README.md)。
- **输入、功耗与桌面系统配置**：[`input-bridges/README.md`](input-bridges/README.md)（触控板/键盘桥与 `touchpad-grab` / `kbd-grab`）、[`powersave/README.md`](powersave/README.md)（T22 省电闭环）、[`desktop-config/README.md`](desktop-config/README.md)（PipeWire / PAM / udev / `u2604-volume-sync` / `fstrim`）与 [`gnome-extensions/README.md`](gnome-extensions/README.md)。
- **外设驱动构建与 Wine 完善**：[`kbuild-tools/README.md`](kbuild-tools/README.md)（T26 `u2604-build-ko` + `audit-ko.py`）、[`wine/BUILD-DXVK-BOX64.md`](wine/BUILD-DXVK-BOX64.md) 与 [`wine/t14-polish/README.md`](wine/t14-polish/README.md)（72 项离线测试）。

## 1. Mali 图形栈

```bash
# 把 stack bundle 和垫片源码放到 bind mount 点
adb shell su -c 'cp /sdcard/xring-o3-mali-stack-2026.11.12-v1.tar.zst /data/local/tmp/mb-sock-ubuntu2604/'
adb push container/libgbm-shim/shim.c /data/local/tmp/

# 容器内
DS=/data/local/Droidspaces/bin/droidspaces
adb shell su -c "$DS -n ubuntu2604 run -- bash /opt/mb-sock/setup-mali-stack.sh --stage /opt/mb-sock"
```

七步：`card0` 节点 → 桌面用户 → apt 依赖 → 解包栈 → **重编 libgbm** →
**绝对路径 ICD** → `vulkaninfo` / `eglinfo` 验证。

### 1.1 `xring-card0.service`：为什么必须自己 `mknod`

XRING O1 **只有** `/dev/dri/card0`（226:0），没有 `renderD*`。而 Droidspaces 的
`--gpu` 镜像表（`src/hw/gpu.c:34-41`）扫 `/dev/dri` 时**只按 `renderD` 前缀匹配**，
`card0` 永远不会被镜像进容器。所以容器内必须自建：

```sh
mknod /dev/dri/card0 c 226 0 && chmod 0666 /dev/dri/card0
```

放进 `xring-card0.service`（`DefaultDependencies=no`、`After=local-fs.target`、
`Before=graphical.target`），每次启动重建一次。

### 1.2 `libgbm.so.1` 垫片：为什么必须重编

O3 栈自带的 `lib/libgbm.so.1` 是 Arch 上编的，运行时 `dlopen()` 一个硬编码路径：

```
/opt/mesa-kopper-retire-42194036783/candidate/usr/lib/libgbm.so.1.0.0
```

Ubuntu 26.04 上这个路径不存在 → 第一次 `gbm_create_device()` 返回 NULL →
zink / niri / Xwayland 全部报「failed to create gbm device」。

`libgbm-shim/shim.c` 是一个**纯转发**垫片：38 个 gbm 入口点全部 tail-call 到真正的
libgbm，路径是编译期常量（`-DGBM_REAL_LIB=...`），首次调用时 `dlopen` 一次
（`pthread_once` 保证线程安全）。真实库加载失败时**直接 abort 并打印路径**，
而不是让每个函数返回 NULL —— 后者会在合成器深处变成难以定位的「no DRM device」。

符号对齐已验证：与官方垫片 **38 / 38 完全一致**，无缺失、无多余。

```bash
gcc -shared -fPIC -O2 -Wl,-soname,libgbm.so.1 \
    -DGBM_REAL_LIB='"/usr/lib/aarch64-linux-gnu/libgbm.so.1"' \
    -o libgbm.so.1 shim.c -ldl -lpthread
```

### 1.3 Vulkan ICD 必须用绝对路径

栈里自带的 `share/vulkan/icd.d/droidbridge_icd.json` 用的是**相对路径**：

```json
{ "ICD": { "library_path": "../../../vkbridge/libvulkan_droidbridge.so" } }
```

Vulkan loader 解析相对路径是**相对进程 CWD**，不是相对 JSON 所在目录。
所以从 `/opt/mali-stack/current` 里跑能过，从别处跑就 `ERROR_INCOMPATIBLE_DRIVER`。
修法：装一份绝对路径的 ICD 到系统目录。

```json
// /usr/share/vulkan/icd.d/90-droidbridge.json
{
  "file_format_version": "1.0.0",
  "ICD": {
    "library_path": "/opt/mali-stack/current/vkbridge/libvulkan_droidbridge.so",
    "api_version": "1.4.341"
  }
}
```

### 1.4 验证输出

```
vulkaninfo --summary
  deviceName  = Mali-G925-Immortalis
  apiVersion  = 1.3.278
  driverInfo  = r49p1

eglinfo -B
  OpenGL core profile version string: 4.6 (Core Profile) Mesa 26.3.0-devel (zink)
  OpenGL ES profile version string:   3.2 Mesa 26.3.0-devel (zink)
```

## 2. niri-anland 桌面

```bash
# 以桌面用户（非 root！上游 build.sh 硬性拒绝 uid 0）运行
DS=/data/local/Droidspaces/bin/droidspaces
adb shell su -c "$DS -n ubuntu2604 run -- su - ubuntu -c \
    'bash /opt/mb-sock/build-niri-ubuntu2604.sh --src /opt/mb-sock/anland-patched.tar.gz'"
```

产出三个 `.deb`（就是 Release `v1.0.0` 附带的三个）：

| 包 | 版本 |
|---|---|
| `niri-anland` | `26.4.0+anland5-1` |
| `xwayland-satellite` | `0.8.3+anland5-1` |
| `xwayland` | `24.1.10-1` |

### 2.1 为什么必须 `su - ubuntu` 而不能 root

上游 `producers/niri/Ubuntu2604_v5/build.sh` 开头就有 `ubuntu_preflight()`：
要求 `ID=ubuntu`、`VERSION_ID=26.04`、`dpkg --print-architecture=arm64`，
且 `id -u != 0`。cargo/rustc 以 root 跑会污染 `target/` 属主，后续 `dpkg-deb` 失败。

### 2.2 `sd-notify 0.5` API 变更

`xwayland-satellite` 调的是 0.4 的 API：

```rust
sd_notify::notify(true, &[b"READY=1"])   // 0.4：第一个参数是 unset_environment
```

`sd-notify 0.5` 删掉了这个 `bool`：

```rust
sd_notify::notify(&[b"READY=1"])         // 0.5
```

Ubuntu 26.04 装的是 0.5，所以直接编会 E0061（参数个数不对）。构建脚本用一条
幂等的 `sed` 把两参数形式改成单参数形式（0.5 总是 unset，语义等价）：

```bash
sed -i -E 's|sd_notify::notify\([[:space:]]*(true|false)[[:space:]]*,[[:space:]]*&|sd_notify::notify(\&|g' "$SAT_LIB"
```

### 2.3 O3 的两个补丁

「patched」tarball 里已含，构建脚本只做**断言**（`sources.json` 里必须有
`smithay.patch` 条目），不会静默产出未打补丁的包：

| 补丁 | 作用 |
|---|---|
| touch-seat | 把 Anland 转发的绝对触摸设备正确 seat 到 niri 的 input seat |
| AFBC linear-size | Smithay 的 AFBC modifier 线性尺寸检查（否则部分 buffer 分配失败） |

### 2.4 会话环境

`ubuntu2604-desktop-session` 里那串环境变量是整个方案的关节：niri、zink、
Vulkan、Xwayland 必须对**同一个 GPU 栈、同一个 socket、同一个 DRM 节点**达成一致，
否则就是一个黑窗口、日志里什么都没有。

```bash
export LD_LIBRARY_PATH="/opt/mali-stack/current/mesa/kopper/usr/lib:..."
export LIBGL_DRIVERS_PATH="/opt/mali-stack/current/mesa/kopper/usr/lib/dri"
export GALLIUM_DRIVER=zink
export MESA_LOADER_DRIVER_OVERRIDE=zink
export VK_DRIVER_FILES=/usr/share/vulkan/icd.d/90-droidbridge.json
export VKBRIDGE_SOCKET=/opt/mb-sock/mali.sock
export ANLAND=1
export ANLAND_START_NIRI=YES
export ANLAND_SOCKET=/run/display.sock
export ANLAND_DRM_DEVICE=/dev/dri/card0
export XWAYLAND_GBM_DEVICE=/dev/dri/card0
exec dbus-run-session -- /usr/bin/niri-anland-start
```

`kopper` 那层 `LD_LIBRARY_PATH` 必须排在最前，否则发行版自带的 `libgallium`
会抢先，zink 静默退化成 llvmpipe（CPU 软渲染，帧率个位数）。

### 2.5 安装并启动

```bash
install -m 755 container/niri-anland/ubuntu2604-desktop-session /usr/local/bin/
install -m 644 container/niri-anland/desktop-session.service /etc/systemd/system/
install -m 644 container/niri-anland/config.kdl /home/ubuntu/.config/niri/config.kdl
chown -R ubuntu:ubuntu /home/ubuntu/.config
mkdir -p /run/user/1000 && chown ubuntu:ubuntu /run/user/1000 && chmod 700 /run/user/1000
systemctl daemon-reload
systemctl enable --now desktop-session.service
systemctl status desktop-session.service --no-pager -l
journalctl -u desktop-session.service -n 40 --no-pager
```

期望：`Active: active (running)`，且 `ANLAND_DRM_DEVICE=/dev/dri/card0`。

## 3. Wine + DXVK 三架构

```bash
adb shell su -c "$DS -n ubuntu2604 run -- bash /opt/mb-sock/setup-wine-dxvk.sh --stage /opt/mb-sock"
```

### 3.1 三条路径

| 架构 | 入口 | 执行方式 | DXVK | 实测 |
|---|---|---|---|---|
| ARM64 原生 | `wine-mali` | 直接跑 ARM64 PE | `arm64ec/` | **PASS** |
| x86 32-bit | `wine-mali` + `HODLL=wowbox64.dll` | Hangover WoW64 thunk（Box64 在进程内跑 x86） | `x32/` | **D3D11 硬件 PASS** |
| x86_64 | `wine64-box` | Box64 v0.4.5 + 真 x86_64 Wine 11.23 + `wineserver-box` | `x64/` | **D3D11 硬件 PASS**（VRAM 15327 MB，`D3D_FEATURE_LEVEL_11_0`） |

### 3.2 三个必须知道的坑

**① `libarm64ecfex.dll` 的 `HLT #1`**

Hangover 的 ARM64EC 模拟层**不是**通用 x86_64 CPU。给它一段 x86_64 指令流，
它会执行 `HLT #1` 直接终止。所以 64 位 Windows 程序**不能**走 Hangover，
必须用真 x86_64 Wine + Box64。

**② apt 的 Box64 0.3.8 在 39 位 VA 上崩**

XRING O1 是 `VA_BITS=39`（用户空间 512 GB）。Ubuntu 26.04 仓库里的 box64 是
**0.3.8**，硬假设 48 位 VA —— 客户机一旦映射到 512 GB 以上就立刻 SIGSEGV/SIGILL。
必须自编 **v0.4.5**（VA 感知）：

```bash
cmake -S box64 -B box64/build -G Ninja \
    -DARM_DYNAREC=ON -DBOX32=ON -DBOX32_BINFMT=OFF -DCMAKE_BUILD_TYPE=RelWithDebInfo
```

**③ `wineserver` 自己也是 x86_64**

便携版 Wine 的 `bin/wineserver` 是 x86_64 ELF。Wine 直接 exec 它会
`Exec format error`（或更糟：静默挂住），之后每次 `wine` 调用都无限等待一个
永远起不来的 server。所以 `WINESERVER=/opt/wine-x64/bin/wineserver-box`，
让 server 也过一遍 Box64。

### 3.3 `WINEDLLOVERRIDES` 为什么要带 `mscoree,mshtml=`

容器里第一次 `wineboot --init` 会尝试下载并安装 Mono / Gecko 安装器。无网或
无 GUI 时这个安装器会把 prefix 卡死（`wineboot` 永不返回）。`mscoree,mshtml=`
直接禁掉这两个组件，D3D 应用完全不需要它们。

### 3.4 `dxvk_probe.c` 判据

同一个 C 源，两个 mingw 工具链各编一份：

```bash
i686-w64-mingw32-gcc   -O2 -o dxvk_probe_x86.exe dxvk_probe.c -ld3d11 -ldxgi -ldxguid
x86_64-w64-mingw32-gcc -O2 -o dxvk_probe_x64.exe dxvk_probe.c -ld3d11 -ldxgi -ldxguid
```

它做四件事：枚举 DXGI adapter（打印名字 / VRAM）、用
`D3D_DRIVER_TYPE_UNKNOWN` + 显式 adapter 建 D3D11 设备、打印 feature level、
把 64×64 目标清成 `(0.25, 0.50, 0.75, 1.0)` 后 staging 回读比对。

退出码：`0` 硬件 PASS / `1` 建设备失败 / `2` 回读不符 / `3` 没有 adapter。
这套判据能干净区分「真的上了 GPU」和「悄悄退化到软件光栅」。

### 3.5 手工验证

```bash
# 32-bit
HODLL=wowbox64.dll wine-mali Z:\\tmp\\dxvk_probe_x86.exe

# 64-bit
wine64-box Z:\\tmp\\dxvk_probe_x64.exe
```

期望两边都打印：

```
dxvk_probe: adapter       = Mali-G925-Immortalis
dxvk_probe: feature level = D3D_FEATURE_LEVEL_11_0
dxvk_probe: RESULT: PASS (hardware D3D11 on this adapter)
```

## 4. 依赖顺序

```
xring-card0.service  ──┐
                       ├──> desktop-session.service ──> niri-anland
MaliBridge socket   ───┤
Anland /run/display.sock ┘

setup-mali-stack.sh  ──> build-niri-ubuntu2604.sh  ──> desktop-session
                     └─> setup-wine-dxvk.sh
```

先 `setup-mali-stack.sh`（提供 ICD、垫片、card0），再装桌面和 Wine。
反过来的话 `vulkaninfo` 会报 `ERROR_INCOMPATIBLE_DRIVER`，而 `wine64-box`
会在 prefix 初始化阶段就失败。

## 5. 排错

| 症状 | 根因 | 处置 |
|---|---|---|
| `failed to create gbm device` | 垫片没重编，还在用 Arch 路径 | 重跑 `setup-mali-stack.sh`（会重编） |
| `ERROR_INCOMPATIBLE_DRIVER` | ICD 用了相对路径 | 检查 `/usr/share/vulkan/icd.d/90-droidbridge.json` 是否绝对路径 |
| zink 掉到 llvmpipe | `LD_LIBRARY_PATH` 顺序错 | kopper 路径必须最前 |
| `niri` 黑屏无日志 | `/run/display.sock` 缺失 | 确认 `enable_anland=1` 且 `droidspacesd` 在跑 |
| `wine` 无限挂住 | `WINESERVER` 没指向 `wineserver-box` | 用 `wine64-box`，别直接调 `/opt/wine-x64/bin/wine` |
| x86_64 SIGILL | apt 的 box64 0.3.8 | 自编 v0.4.5 |
| `HLT #1` | 拿 Hangover 跑 x86_64 | 改用 `wine64-box` |
| `wineboot` 卡住 | Mono/Gecko 安装器 | `WINEDLLOVERRIDES="mscoree,mshtml="` |
| `sd-notify` E0061 | 0.5 API 变更 | 构建脚本的 sed 已处理；手工编时照抄 |
