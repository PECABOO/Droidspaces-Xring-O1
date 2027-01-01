<!-- SPDX-License-Identifier: LicenseRef-MITNC-1.0 -->
# container/ — 容器内（Ubuntu 26.04）GPU / 桌面 / 键鼠 / 功耗 / 性能 / Wine 栈

容器内核心技术栈：**Mali 图形**（Mesa `main@cf5d55b6f4` 7 个 MIT 补丁 / 历史 `kbase-20261208` + `xwayland-kbase v1.2.0` 及加固补丁 + `libgbm` shim）、**GNOME 50 + `mutter-anland` 主线桌面**（及早期 `niri-anland` 对比路线）、**键鼠桥接**（`input-bridges`，含三指手势重构）、**T22 省电闭环**（`powersave`）、**T35 性能裁剪**（`perf-trim`）、**T26 本地内核模块编译**（`kbuild-tools`）、**T74/T86 VA-API 硬解与硬件编码**（`vaapi-vdec`）、**桌面系统配置与自研 `@u2604` 扩展**（`desktop-config`、`gnome-extensions`）、**平板 UX 润色**（`tablet-ux`）以及 **Wine + DXVK + 原生 ARM64 Steam**。

```text
container/
├── setup-mali-stack.sh                     # O3 Mali 栈 + libgbm 垫片 + 绝对路径 ICD + card0
├── u2604-container-localization.sh         # nosnap 钉死 + PackageKit polkit + zh_CN/Asia-Shanghai
├── u2604-apps-arm64.sh                     # 10 款 ARM64 非 Snap 应用
├── u2604-v760-preflight.sh                 # 容器内只读 v7.4.0/v7.6.0 预检
├── libgbm-shim/shim.c                      # 38 个 gbm 符号转发垫片（可重编）
├── panvk/                                  # 新基线 patches-kbase-20261218/ + 历史 20261208/patches（见 panvk/README.md）
├── mutter-anland/                          # GNOME 50 主线：7 个源码补丁（6 个随发布二进制，第 7 个 A/B 可选）+ 重建脚本（见 mutter-anland/README.md）
├── xwayland/                               # GNOME 包装 + xwayland-kbase v1.2.0 包装 + patches-hardening/（见 xwayland/README.md）
├── input-bridges/                          # 触控板/磁吸键盘桥接守护、CLI、systemd unit 与单测（见其 README.md）
├── powersave/                              # T22 亮熄屏省电闭环守护、CLI、devfreq 钩子与单测（见 powersave/README.md）
├── perf-trim/                              # T35 RAM/CPU/GPU 裁剪套件与只读采样器（见 perf-trim/README.md）
├── kbuild-tools/                           # T26 平板本地 ARM64 模块编译与 kCFI 审计（见 kbuild-tools/README.md）
├── vaapi-vdec/                             # T74 Phase 2 纯用户态 VA-API 1.23 驱动 + render-node 垫片（见 vaapi-vdec/README.md）
├── desktop-config/                         # 会话入口、PipeWire 48kHz、PAM、udev、Chromium、fstrim、音量同步、electron-run、gpu-diag
├── gnome-extensions/                       # 自研 GNOME Shell 50 扩展（android-brightness / clock-left / snappy-swipe / caps-lock LED）
├── tablet-ux/                              # 小米平板 5/6/6S Pro/7/8 Pro 可回滚 UX 润色脚本（见其 README.md）
├── upgrade/                                # v1.1.0 / v1.2.0 … v1.2.8 → v1.2.9 无损原地升级脚本、离线测试与双语指南（见 README-UPGRADE.md）
├── niri-anland/                            # legacy 对比路线：niri 构建脚本与会话包装
├── wine/                                   # setup-wine-dxvk.sh、BUILD-DXVK-BOX64.md、t14-polish/、bin/ 包装、dxvk_probe.c
└── steam/                                  # 原生 ARM64 Steam 在线安装器 + PanVK 兼容层（见 steam/README.md）
```

## 0. 组件速览

- **GPU / Xwayland**：[`panvk/README.md`](panvk/README.md)（`main@cf5d55b6f4` + `patches-kbase-20261218/` 7 个 MIT 补丁，含 v1.2.9 新增 `0007` 防 `TILE_RANGE_FAULT` 加固，原 `0007`/`0008` 已合入上游退休；`u2604-gpu-stack`）、[`xwayland/README.md`](xwayland/README.md)（`xwayland-kbase v1.2.0` + 2 个审计加固补丁 + GNOME `/usr/bin/Xwayland` 智能包装）以及 [`mutter-anland/README.md`](mutter-anland/README.md)。
- **VA-API 硬解与硬件编码**：[`vaapi-vdec/README.md`](vaapi-vdec/README.md)（T74 Phase 2 + T86 Part 4 纯用户态 VA-API 1.23 驱动、`/dev/dma_heap/system` 持久预导出、DRM render-node `LD_PRELOAD` 垫片与 OBS `u2604-obs` 包装；含构建/测试与实机数据）。
- **输入 / 功耗 / 性能 / 系统配置 / 升级**：[`input-bridges/README.md`](input-bridges/README.md)、[`powersave/README.md`](powersave/README.md)、[`perf-trim/README.md`](perf-trim/README.md)、[`desktop-config/README.md`](desktop-config/README.md)、[`gnome-extensions/README.md`](gnome-extensions/README.md)、[`tablet-ux/README.md`](tablet-ux/README.md) 与 [`upgrade/README-UPGRADE.md`](upgrade/README-UPGRADE.md)。
- **外设构建与 Wine**：[`kbuild-tools/README.md`](kbuild-tools/README.md)、[`wine/BUILD-DXVK-BOX64.md`](wine/BUILD-DXVK-BOX64.md) 与 [`wine/t14-polish/README.md`](wine/t14-polish/README.md)（72 项离线测试）。

## 1. Mali 图形栈与 Xwayland

**v1.2.7–v1.2.9 新基线**：`Alhkxsj/mesa` `main@cf5d55b6f4` + [`panvk/patches-kbase-20261218/`](panvk/README.md) 7 个 MIT 补丁（3 个重基 + 3 个 clean-room PanVK + v1.2.9 `0007` 防 `TILE_RANGE_FAULT` 加固；原 `0007`/`0008` 与旧 `kbase-20261208` 12 补丁中 9 个已合入上游退休；合并 `dimensity-9300-fullstack`，同包内置 PanVK+Zink GL 4.6 与 Native Panfrost GL 4.6）。离屏 Zink `glmark2-es2-wayland` **3,082 → 10,685（+246.7%，3.47×）**，`vkmark` +3.2%。统一前缀 `/opt/u2604-panvk` 同时承载 Native Panfrost GL 4.6 与 PanVK Vulkan 1.4，旧 `/opt/u2604-panfrost-exp` 保留作回退，不覆盖系统 Mesa；v1.2.9 桌面默认 `GPU_STACK=panfrost`（`MESA_LOADER_DRIVER_OVERRIDE=panfrost` + `GALLIUM_DRIVER=panfrost` + `GSK_RENDERER=gl`），`u2604-gpu-stack panvk` / `panvk-run` 可即时切回 PanVK+Zink；竖屏 `2136×3200` 因 Anland 分配 `stride=8544` 未 64 B 对齐仍仅支持 `panvk` / 横屏 `3200×2136`。

```bash
adb shell su -c 'cp /sdcard/xring-o3-mali-stack-2026.11.12-v1.tar.zst /data/local/tmp/mb-sock-ubuntu2604/'
adb push container/libgbm-shim/shim.c /data/local/tmp/
DS=/data/local/Droidspaces/bin/droidspaces
adb shell su -c "$DS -n ubuntu2604 run -- bash /opt/mb-sock/setup-mali-stack.sh --stage /opt/mb-sock"
adb shell su -c "$DS -n ubuntu2604 run -- u2604-gpu-stack status"
# 切换：u2604-gpu-stack panvk | panfrost | bridge（需重启桌面会话）
```

- **`card0` 自建**：XRING O1 只有 `/dev/dri/card0`（226:0），无 `renderD*`；Droidspaces `--gpu` 只按 `renderD` 前缀扫描（`src/hw/gpu.c:34-41`），所以容器内由 `xring-card0.service` / `xring-card0.sh` 执行 `mknod /dev/dri/card0 c 226 0 && chmod 0666`；`devtmpfs=0` 时同时补建 `/dev/mali0`（10:295），`mknod` 被拒时软失败。
- **`libgbm.so.1` 垫片**：O3 栈自带库硬编码 Arch 构建路径 `/opt/mesa-kopper-retire-42194036783/candidate/usr/lib/libgbm.so.1.0.0`，Ubuntu 26.04 不存在 → `gbm_create_device()` 返回 NULL。`libgbm-shim/shim.c` 纯转发 **38/38** 符号，编译期传入真实库路径：
  ```bash
  gcc -shared -fPIC -O2 -Wl,-soname,libgbm.so.1 \
      -DGBM_REAL_LIB='"/usr/lib/aarch64-linux-gnu/libgbm.so.1"' \
      -o libgbm.so.1 shim.c -ldl -lpthread
  ```
- **Vulkan ICD 必须绝对路径**：栈内自带的相对路径 `library_path` 按进程 CWD 解析，换目录即 `VK_ERROR_INCOMPATIBLE_DRIVER`；系统目录装 `/usr/share/vulkan/icd.d/90-droidbridge.json`，`library_path` 指向 `/opt/mali-stack/current/vkbridge/libvulkan_droidbridge.so`（或 PanVK 前缀）。
- **Xwayland**：GNOME 会话使用 Anland `xwayland.patch`（`XWAYLAND_GBM_DEVICE=/dev/dri/card0` 回退 glamor），装后必须 `apt-mark hold xwayland`；独立直通版 `xwayland-kbase v1.2.0`（`5be94cc4`）部署于 `/opt/u2604-xwayland-kbase/`，v1.2.1 叠加 `patches-hardening/` 2 个 MIT 补丁（`CloseScreen` 清理、AFBC `devKind` pitch 越界、`wl_registry_bind` 保护），默认 copy 路径（`XWL_KBASE_NO_FLIP=1`），`XWL_KBASE_ALLOW_FLIP=1` 可测 flip。两个包装脚本固定 `unset DISPLAY`、`export NODEVICE_SELECT=1`、`exec -a Xwayland`（防 `VK_LAYER_MESA_device_select` 死锁）。
- **复核命令**：
  ```bash
  vulkaninfo --summary   # 期望 deviceName Mali-G925-Immortalis，driverInfo r49p1 / panvk
  eglinfo -B             # 期望 OpenGL 4.6 Core / GLES 3.2（zink）
  strings /usr/bin/Xwayland.real | grep -c XWAYLAND_GBM_DEVICE   # 必须 >= 1
  dpkg-query -W -f='${Version} ${Status}\n' xwayland             # 2:24.1.10-1 hold ok installed
  apt-mark showhold | grep -c '^xwayland$'                       # 必须 = 1
  /opt/u2604-xwayland-kbase/bin/Xwayland -version                # 期望 1.2.0-5be94cc
  ```

## 2. 桌面（GNOME 50 主线 / legacy niri-anland）

**主线 GNOME 50 + `mutter-anland` 50.1** 已内建于 `v1.2.0` rootfs，开箱即用：Ubuntu `mutter 50.1-0ubuntu2.5` + `anland@3e7eb52` + 本仓库 5 个 `u2604-*` 干净补丁（按需呈帧 v2、水平滚动反向、触控板 seat 包装与 bridge client、键盘 bridge client），`apt-mark hold` 防升级覆盖；重建步骤与 `--prefix=/usr` 要点见 [`mutter-anland/README.md`](mutter-anland/README.md)。

legacy `niri-anland` 对比路线（可选）：以桌面用户（非 root）运行 [`niri-anland/build-niri-ubuntu2604.sh`](niri-anland/build-niri-ubuntu2604.sh) 产出 3 个 `.deb`（`niri-anland 26.4.0`、`xwayland-satellite 0.8.3`、`xwayland 24.1.10`）。脚本已处理 `sd-notify 0.5` 的 API 变更（0.4 的 `notify(true, &[...])` → 单参数 `notify(&[...])`）并断言 O3 的 touch-seat / AFBC linear-size 补丁存在；会话环境见 [`niri-anland/ubuntu2604-desktop-session`](niri-anland/ubuntu2604-desktop-session)（`kopper` 的 `LD_LIBRARY_PATH` 必须排最前，否则 Zink 静默退化 llvmpipe）。

## 3. 性能裁剪、Electron 加固与 v7.6.0 预检

- **T35 `perf-trim`**（[`perf-trim/README.md`](perf-trim/README.md)）：可快照回滚的 RAM/CPU/GPU 裁剪；真机空闲 10 s 采样 PSS **816.16 → 451.88 MiB（-44.6%）**、空闲 CPU **89.49% → 2.50%（-97.2%）**、wakeups **-93.0%**、进程数 103 → 69，保留 Polkit/sudo、PipeWire 48 kHz、键鼠桥、USB 直通与 `fstrim.timer`。配套只读采样器 `u2604-perf-profile.sh`。
  ```bash
  sudo u2604-perf-profile.sh --label before --sample-sec 10
  sudo u2604-perf-trim.sh --dry-run
  sudo u2604-perf-trim.sh --apply --restart-desktop
  sudo u2604-perf-trim.sh --status
  sudo u2604-perf-trim.sh --rollback --restart-desktop   # 可选 --disable-animations / --keep-eager-xwayland（默认保留动画）
  ```
- **Electron / 诊断**（[`desktop-config/README.md`](desktop-config/README.md)）：`u2604-electron-run` 注入纯 ANGLE → Vulkan → PanVK 参数（`U2604_ELECTRON_SAFE=1` 追加保守开关；`--print-command` 仅预览；`--wrap-desktop`/`--rollback-desktop` 带 `.u2604-bak` 幂等包装 `.desktop`）；`u2604-gpu-diag -o /tmp/u2604-gpu-diag.tar.gz` 输出 `0600` 只读脱敏诊断包。详见 [`../docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.md`](../docs/KNOWN-ISSUES-AND-TROUBLESHOOTING.md)。
- **T74/T86 VA-API 硬解与 T86 Part 4 硬件编码**（[`vaapi-vdec/README.md`](vaapi-vdec/README.md)）：`u2604_drv_video.so` 经宿主 `u2604-vdecd`（由 `u2604-host-gate.sh` 随容器启停）零拷贝下发 NV12 DMA-BUF；`/dev/dma_heap/system` 持久预导出适配 Chromium/Electron 45，`ffmpeg`/`mpv` 走解码后零拷贝；覆盖 H.264 VUI zero-reorder + crop、HEVC H.265 §7.3.6.1 inline-RPS 重写、VP9 透传与 AV1 Sequence Header OBU 合成。v1.2.9 新增宿主 `u2604-vencd` 与容器 `u2604_drv_video.so`（`VAEntrypointEncSlice` + HEVC surface 尺寸）支持 `h264_vaapi`/`hevc_vaapi` 硬件编码，Android 17 CQP 经 `quality` 映射还原 QP；`libu2604_dri_render.so` 同时安装到 `/usr/lib/aarch64-linux-gnu/` 与 `/usr/local/lib/`，新 `/usr/local/bin/u2604-obs` + `/usr/local/bin/obs` 自动注入 `renderD128→card0` 重定向与 `LIBVA_DRIVER_NAME=u2604`，OBS 32.x 的 `ffmpeg_vaapi_tex`/`hevc_ffmpeg_vaapi_tex` 可直接硬件录制。`u2604-electron-run --gpu-compositing` 在 `/opt/mb-sock/vdec.sock` 与驱动就绪时注入 `--render-node-override=/dev/dri/card0`、`VulkanFromANGLE`、`AcceleratedVideoDecodeLinuxGL`、`AcceleratedVideoDecodeLinuxZeroCopyGL`（`U2604_ELECTRON_NO_VAAPI=1` 回退普通 GPU 合成；`/etc/profile.d/u2604-vaapi.sh` 导出 `LIBVA_DRIVER_NAME=u2604`）。真机实测：`ffmpeg` H.264 1080p / HEVC 4K `PSNR=inf`，Bilibili Electron 45 4K60 H.264 CPU -43.2% / RAM -76.7%，4K120 HEVC ~118 FPS / 95 MB RAM，1080p60/4K60/VP9 0 dropped frames，SMPTE 彩条目视正确；编码 CQP `-qp 24`/`40` H.264 PSNR 49.79/36.68 dB、HEVC 49.36/36.99 dB，OBS 录出 H.264 239 帧（313 kbps）/ HEVC 120 帧（325 kbps）。
- **三指触控板与平板 UX（Wave B2）**：宿主 `u2604-touchpad-grabd.c` 经协议头 `u2604_tp_{proto,raw,mt,3fg,xlate}.h` 向容器桥 `u2604-touchpad-bridge.c` 发送原始 MT 槽位质心帧，抓取/接入使用私有探针 fd、≤300 ms 中性态门控与 drain（修复 Stop→Start 后轻点变右键及 1/2 指失效），桥在移除 libinput 设备前先恢复 absinfo 分辨率；桥接按几何推导 GNOME 手势单位（默认 `GAIN=2.5`、`SENSITIVITY_X/Y=1.0`），`snappy-swipe@u2604` 扩展/schema 以 `touchpad-speed=0.4` 抵消增益得到 1:1 全行程进度，默认 `settle-ms=300` + `enable-animations=true`；`u2604-tablet-ux-polish.sh` 负责字体/Chromium/触控板与动画配置对账/dconf/书签并支持 `--rollback`。键鼠桥同时提供 Xiaomi Keyboard 物理 Caps Lock LED 双向同步（`/dev/nanodev0` 66 字节 Nanosic 帧 + `capslock-led@u2604` 扩展）。`ubuntu2604-desktop-session` 与 `panvk-run` / `panfrost-run` 默认设置 `PANVK_KBASE_MTK_PROFILE=off` 等 MTK-only 探测关闭开关。
- **Droidspaces v7.6.0 容器侧**：运行 `u2604-v760-preflight.sh` 只读检查；`xring-card0.sh` 软失败并在 `devtmpfs=0` 时补建设备节点；宿主侧迁移/预检见 [`../host/README.md`](../host/README.md)，保持 `unprivileged=0`、`bind_mounts` 无选项、`enable_pulseaudio=0`。

## 4. Wine + DXVK 三架构与 Steam

```bash
adb shell su -c "$DS -n ubuntu2604 run -- bash /opt/mb-sock/setup-wine-dxvk.sh --stage /opt/mb-sock"
# 探针复验（32-bit / 64-bit）
HODLL=wowbox64.dll wine-mali 'Z:\tmp\dxvk_probe_x86.exe'
wine64-box 'Z:\tmp\dxvk_probe_x64.exe'
# 原生 ARM64 Steam（在线拉取校验，零 Valve 二进制分发）
sudo bash container/steam/deploy-steam-installer.sh && u2604-install-steam
```

| 架构 | 入口 | 执行方式 | DXVK | 实测 |
|---|---|---|---|---|
| ARM64 原生 | `wine-mali` | 直接跑 ARM64 PE（Hangover 11.16） | `arm64ec/` | **PASS** |
| x86 32-bit | `wine-mali` + `HODLL=wowbox64.dll` | Hangover WoW64 thunk（Box64 进程内跑 x86） | `x32/` | **D3D11 硬件 PASS** |
| x86_64 | `wine64-box` | Box64 v0.4.5 + x86_64 Wine 11.23 + `wineserver-box` | `x64/` | **D3D11 硬件 PASS**（VRAM 15327 MB，FL 11_0） |

三个必须知道的坑：① Hangover 的 `libarm64ecfex.dll` 遇到 x86_64 指令流会执行 `HLT #1`，64 位 Windows 程序必须走真 x86_64 Wine + Box64；② apt 的 Box64 0.3.8 假定 48 位 VA，在 XRING O1 `VA_BITS=39` 上 SIGSEGV/SIGILL，必须自编 v0.4.5（`-DARM_DYNAREC=ON -DBOX32=ON`）；③ 便携版 `wineserver` 本身是 x86_64，需 `WINESERVER=/opt/wine-x64/bin/wineserver-box`。另外首次 `wineboot --init` 必须带 `WINEDLLOVERRIDES="mscoree,mshtml="`，否则 Mono/Gecko 安装器在无头容器里永久挂起。`dxvk_probe.c` 用 `D3D_DRIVER_TYPE_UNKNOWN` + 显式 adapter 建 D3D11 设备并回读像素，退出码 `0` 硬件 PASS / `1` 建设备失败 / `2` 回读不符 / `3` 无 adapter；判据见 [`wine/BUILD-DXVK-BOX64.md`](wine/BUILD-DXVK-BOX64.md)。

## 5. 依赖顺序与排错

顺序：`setup-mali-stack.sh`（ICD、垫片、card0）→ 桌面会话（GNOME 已内建 / legacy niri）→ `setup-wine-dxvk.sh` / Steam；反序会报 `ERROR_INCOMPATIBLE_DRIVER` 或 Wine prefix 初始化失败。

| 症状 | 根因 | 处置 |
|---|---|---|
| `failed to create gbm device` | 垫片没重编，仍用 Arch 路径 | 重跑 `setup-mali-stack.sh` |
| `ERROR_INCOMPATIBLE_DRIVER` | ICD 使用相对路径 | 检查 `/usr/share/vulkan/icd.d/90-droidbridge.json` |
| Zink 掉到 llvmpipe | `LD_LIBRARY_PATH` 顺序错 | `kopper` 路径必须最前 |
| 桌面无显示 / 黑屏 | `/run/display.sock` 缺失 | 确认 `enable_anland=1` 且 `droidspacesd` 在跑；宿主 `refresh-display.sh` |
| `wine` 无限挂住 / `Exec format error` | `WINESERVER` 未指向 `wineserver-box` | 用 `wine64-box`，勿直接调 `/opt/wine-x64/bin/wine` |
| x86_64 SIGILL | apt 的 box64 0.3.8 | 自编 Box64 v0.4.5 |
| `HLT #1` | 拿 Hangover 跑 x86_64 | 改用 `wine64-box` |
| `wineboot` 卡住 | Mono/Gecko 安装器 | `WINEDLLOVERRIDES="mscoree,mshtml="` |
| `sd-notify` E0061 | 0.5 API 变更 | 构建脚本的 sed 已处理 |
| Xwayland glamor 成软渲染 | 补丁版被 apt 换回 / 包装失效 | `apt-mark hold xwayland`，复核 `XWAYLAND_GBM_DEVICE` |
| 空闲 CPU / 内存偏高 | 默认 GNOME 组件与空闲服务 | 运行 `u2604-perf-trim.sh --dry-run` 评估 |
