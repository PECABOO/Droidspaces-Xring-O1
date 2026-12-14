# `DXVK v3.2.1` (`arm64ec` / `x64`) 与 `Box64` 可复现构建指南

> 基于官方上游源码与官方发布工具链在 Ubuntu 26.04 x86_64 主机交叉编译验证（目标容器 glibc `2.43` / XRING O1 ARMv9.2-A）。
> 本仓库不提交任何二进制（`.exe` / `.dll` / ELF），所有产物均可通过下方官方来源与命令完整复现。

---

## 一、上游输入与官方工具链基线

| 组件 | 版本 / Commit | 官方来源与校验（SHA-256） |
|---|---|---|
| `Box64` | `main` @ `b1a16674c2717e300e09dc3f96ae12d2f954ea54`（`v0.4.5` dev） | `https://github.com/ptitSeb/box64` |
| `DXVK`（官方预编译 `x64`/`x32`） | `v3.2.1` (`dxvk-3.2.1.tar.gz`) | `https://github.com/doitsujin/dxvk/releases/tag/v3.2.1`<br>`18798917339c189a6b310f7f72a52fb85bbffc3b2c947b7934b5d271e522405c` |
| `DXVK`（源码） | `v3.2.1` (`83247ae03db742faee609d31619a86dcdbfe0a3e`) | `git clone --recursive --depth 1 --branch v3.2.1 https://github.com/doitsujin/dxvk` |
| `llvm-mingw`（构建 `arm64ec`） | `20260908`（与 DXVK v3.2.1 CI 一致） | `https://github.com/mstorsjo/llvm-mingw/releases/tag/20260908`<br>`llvm-mingw-20260908-ucrt-ubuntu-22.04-x86_64.tar.xz` (`2258c745e3155870c80793f3e8c80b28fbde11b9ff73c4c78783635b3440b092`) |
| `glslang`（DXVK 构建期着色器编译器） | `16.7.0` (`linux-x86_64-release`) | `https://github.com/KhronosGroup/glslang/releases/tag/16.7.0`<br>`d0b5b4e5c49555481787cbe609dc1852e5b3c2c077d2ff2c1c1286f2d8697b9c` |

---

## 二、`DXVK v3.2.1`（`arm64ec` 与 `x64` 选型与构建）

### 1. 选型说明

- **官方 `dxvk-3.2.1.tar.gz`**：仅含 `x64/`（5 个 PE32+ x86-64 DLL）与 `x32/`（5 个 PE32 i386 DLL），**无 `arm64ec` 产物**。使用 `Box64` 或 `FEX` 运行 x86_64 Wine 时应使用官方 `x64` DLL（或按前缀隔离部署）。
- **自编译 `arm64ec`（`arm64x`）**：含 `.hexpthk`（ARM64EC 出口 thunk）与 `.a64xrm`（ARM64X 动态重定位表），仅用于原生 ARM64 / Hangover 11.16 ARM64EC Wine 路线，**不可与 `x64` DLL 混用**。

### 2. `DXVK v3.2.1 arm64ec` 可复现构建步骤

Ubuntu apt 默认的 `mingw-w64` 不含 `arm64ec-w64-mingw32` 目标，需从官方 Release 解压 `llvm-mingw-20260908` 与 `glslang-16.7.0` 到本地工具目录（例如 `$HOME/tools/`）：

```bash
# 1. 解压官方工具链到 $HOME/tools/
mkdir -p "$HOME/tools"
tar -xf llvm-mingw-20260908-ucrt-ubuntu-22.04-x86_64.tar.xz -C "$HOME/tools"
mkdir -p "$HOME/tools/glslang"
tar -xf glslang-16.7.0-linux-x86_64-release.tar.gz -C "$HOME/tools/glslang"

# 2. 拉取 DXVK v3.2.1 完整源码（含 5 个子模块）
git clone --recursive --depth 1 --branch v3.2.1 https://github.com/doitsujin/dxvk.git
cd dxvk

# 3. 使用与官方 CI 相同的构建脚本与 build-arm64x.txt cross file 构建
PATH="$HOME/tools/llvm-mingw-20260908-ucrt-ubuntu-22.04-x86_64/bin:$HOME/tools/glslang/bin:$PATH" \
  ./package-release.sh 3.2.1-arm64ec build --no-package --arm64x-only
```

产物位于 `build/dxvk-3.2.1-arm64ec/arm64x/`，包含：
- `d3d8.dll`、`d3d9.dll`、`d3d10core.dll`、`d3d11.dll`、`dxgi.dll`（均由 `clang 23.1.1` + `-march=armv8.2-a -mtune=cortex-x3 -marm64x` 生成，PE32+ ARM64 格式）。

> 在目标容器激活 DXVK 时建议按**单个 Wine 前缀**覆盖 `WINEDLLOVERRIDES` 并隔离目录（如 `/opt/dxvk-3.2.1-exp/`），避免覆盖系统或现役前缀中的 `dxvk-2.7.1`。

---

## 三、`Box64`（`aarch64` 交叉编译，适配 XRING O1）

### 1. 交叉编译环境要求

在 Ubuntu 26.04 x86_64 主机安装交叉编译器与目标 sysroot（与容器 `glibc 2.43` 严格匹配）：

```bash
sudo apt-get install -y gcc-aarch64-linux-gnu g++-aarch64-linux-gnu \
  binutils-aarch64-linux-gnu libc6-dev-arm64-cross cmake ninja-build python3
```

### 2. 工具链文件（`toolchain-aarch64-linux-gnu.cmake`）

XRING O1 的 Cortex-X925 与 Cortex-A725 均完整实现 ARMv8.2-A 扩展（`crc`/`crypto`/`fp16`/`rcpc`/`dotprod`），使用 `-march=armv8.2-a+crc+crypto+fp16+rcpc+dotprod -mtune=cortex-a76` 作为安全基线（不硬编 ARMv9/SVE2 专属指令，保留运行时特性探测）：

```cmake
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(CMAKE_C_COMPILER   aarch64-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER aarch64-linux-gnu-g++)
set(CMAKE_ASM_COMPILER aarch64-linux-gnu-gcc)

set(CMAKE_C_FLAGS_INIT   "-O2 -pipe -march=armv8.2-a+crc+crypto+fp16+rcpc+dotprod -mtune=cortex-a76")
set(CMAKE_ASM_FLAGS_INIT "-pipe -march=armv8.2-a+crc+crypto+fp16+rcpc+dotprod -mtune=cortex-a76")

set(CMAKE_FIND_ROOT_PATH /usr/aarch64-linux-gnu)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
set(CMAKE_SKIP_RPATH TRUE)
```

### 3. 配置与编译

```bash
git clone https://github.com/ptitSeb/box64.git
cd box64
git checkout b1a16674c2717e300e09dc3f96ae12d2f954ea54   # 或最新 main

cmake -S . -B build-cross -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=../toolchain-aarch64-linux-gnu.cmake \
  -DARM64=ON \
  -DARM_DYNAREC=ON \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DBAD_SIGNAL=ON \
  -DCMAKE_INSTALL_PREFIX=/opt/u2604-box64-exp

ninja -C build-cross -j"$(nproc)"
```

关键选项说明：
- `-DBAD_SIGNAL=ON`：上游针对 Android 混合内核（Droidspaces 宿主为 Android GKI 6.18）的推荐配置。
- `-DLIBBOX64` 默认 `OFF`；如需要 `libbox64` 供联合测试，可追加 `-DLIBBOX64=ON`。
- 目标容器运行时**硬性要求 `glibc >= 2.43`**（若部署到旧版容器需改用对应版本 sysroot 重新编译）。

### 4. 容器内隔离部署建议

- 将产物安装至独立前缀 `/opt/u2604-box64-exp/`，**勿覆盖**现役 `/usr/local/bin/box64` 或触碰 `/proc/sys/fs/binfmt_misc/`（防止与 FEX / Hangover 的 binfmt_misc 槽位冲突）。
- 显式调用测试：`/opt/u2604-box64-exp/bin/box64 --version` 或前置 `PATH=/opt/u2604-box64-exp/bin:$PATH`。
