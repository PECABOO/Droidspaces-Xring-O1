# `container/wine/t14-polish/` — Hangover / Wine 桌面体验完善包（T14）

> 面向 Ubuntu 26.04 arm64 容器 + Hangover 11.16（ARM64 Wine + FEX/ARM64EC + DXVK + PanVK Vulkan 1.4 + Native Panfrost GL 4.6）：
> 一键配置 CJK 字体回退、HiDPI（默认 144 DPI）、PulseAudio 音频后端、干净环境启动器与只读探针验证。
> 设计保证：可备份、可幂等重跑、可一键回滚、绝不触碰现役 Steam 登录态。

## 文件清单

| 文件 | 说明 |
|---|---|
| [`u2604-wine-polish.sh`](u2604-wine-polish.sh) | 主配置脚本（`--check` / `--apply` / `--rollback` / `--render-reg`） |
| [`wine-u2604`](wine-u2604) | 桌面环境变量隔离启动器（注入 Fcitx5/Wayland/Native Panfrost GL/PanVK Vulkan/DXVK，不泄漏到宿主桌面 shell） |
| [`u2604-wine-smoke.sh`](u2604-wine-smoke.sh) | 容器内真机冒烟验证套件（校验注册表与探针输出） |
| [`u2604-probe.c`](u2604-probe.c) | 无外部依赖的 Windows PE 综合探针源码（DPI / CJK 字形 / 剪贴板 / DirectSound & WASAPI 枚举 / D3D11 DXVK 链路） |
| [`cjk-fonts.reg`](cjk-fonts.reg) | CJK 字体替换模板（Noto Sans/Serif CJK SC/TC/JP/KR） |
| [`hidpi.reg`](hidpi.reg) | HiDPI 注册表模板（`LogPixels` 与窗口度量缩放） |
| [`audio-pulse.reg`](audio-pulse.reg) | Wine PulseAudio 驱动模板 |
| [`tools/check-reg.py`](tools/check-reg.py) | 离线 `.reg` 语法与编码校验器 |
| [`tests/test-t14.sh`](tests/test-t14.sh) | PC 侧离线单元测试套件（72 项全检：`sh -n`、`shellcheck`、`.reg` 渲染、`CRLF` 回归等） |

---

## 一、编译 `u2604-probe.exe`

本仓库不提交 `.exe` 二进制，请按需在 PC 或容器内从 [`u2604-probe.c`](u2604-probe.c) 编译：

### 方式 A：标准 x86_64 `mingw-w64`（FEX/Box64/Hangover 通用）

```bash
x86_64-w64-mingw32-gcc -O2 -Wall -Wextra -o u2604-probe.exe u2604-probe.c \
  -ldsound -ld3d11 -ldxgi -lole32 -lgdi32 -luser32
```

### 方式 B：`llvm-mingw`（支持 `x86_64` 与 `arm64ec` 目标）

```bash
# x86_64 PE（供 FEX / Box64 / Hangover FEX-ARM64EC 模拟加载）
x86_64-w64-mingw32-clang -O2 -Wall -Wextra -o u2604-probe.exe u2604-probe.c \
  -ldsound -ld3d11 -ldxgi -lole32 -lgdi32 -luser32

# 原生 ARM64EC PE（供 Hangover ARM64EC 实验测试）
arm64ec-w64-mingw32-clang -O2 -Wall -Wextra -o u2604-probe-arm64ec.exe u2604-probe.c \
  -ldsound -ld3d11 -ldxgi -lole32 -lgdi32 -luser32
```

---

## 二、运行离线测试套件

需要 `shellcheck`、`python3` 与 `x86_64-w64-mingw32-gcc`（包 `mingw-w64`）：

```bash
./tests/test-t14.sh
# 预期结果：== test-t14 汇总: PASS=72 FAIL=0 ==
```

---

## 三、容器内部署与回滚示例

```bash
# 1. 只读预检
./u2604-wine-polish.sh --check

# 2. 应用到独立测试前缀（不触碰现役 Steam 前缀）
./u2604-wine-polish.sh --apply --prefix "$HOME/.wine-u2604-test"

# 3. 使用隔离启动器运行程序与探针
wine-u2604 ./u2604-probe.exe --d3d11-offscreen
./u2604-wine-smoke.sh --prefix "$HOME/.wine-u2604-test" --probe ./u2604-probe.exe

# 4. 一键回滚
./u2604-wine-polish.sh --rollback --prefix "$HOME/.wine-u2604-test" --restore-reg
```
