# 参考项目与致谢

本项目能够跑通，绝大部分功劳属于下列公开工作。README 中的清单是简版，这里是完整的参考与致谢。

## 容器与 root 侧

| 项目 | 许可 | 用途 |
|---|---|---|
| [ravindu644/Droidspaces-OSS](https://github.com/ravindu644/Droidspaces-OSS) | GPL-3.0 | 容器运行时本体；本项目是其机型适配，非分支 |
| [collegeming/xring-o3-droidspaces-package](https://github.com/collegeming/xring-o3-droidspaces-package) | 未声明 | 同族 XRING O3 机型的复现包；参考其 Mali 栈目录布局、`budget.conf` 限额策略与 wl-gone 处理思路（未复制代码） |
| [tiann/KernelSU](https://github.com/tiann/KernelSU) | GPL-3.0 | LKM 形态 root 方案，本方案保持其 `init_boot` 不动 |
| [LyraVoid/FinaSU](https://github.com/LyraVoid/FinaSU) | GPL-3.0 | KernelSU 分支，参考其模块安装流程 |
| [shu0011/dijun-kernel-ci](https://github.com/shu0011/dijun-kernel-ci) | 未声明 | 内核 CI 构建流程参考；见 [`kernel/dijun-ci-config.md`](kernel/dijun-ci-config.md) |
| [osm0sis/AnyKernel3](https://github.com/osm0sis/AnyKernel3) | 见上游 | 内核 zip 打包模板 |
| [PECABOO/XringO1-Droidspaces-LKM](https://github.com/PECABOO/XringO1-Droidspaces-LKM)（与 `@ayyy7128` 联合维护） | GPL-2.0 | 免刷 `boot` 双档防砖 LKM 姊妹仓库（`v1.2.6-antibrick` / `stable-nouserns-v1.2.6`，支持锁 BL 临时 Root） |

## 图形栈

| 项目 | 许可 | 用途 |
|---|---|---|
| [mesa3d/mesa](https://gitlab.freedesktop.org/mesa/mesa) | MIT | 上游 Mesa |
| [Alhkxsj/mesa](https://github.com/Alhkxsj/mesa) | MIT（同上游） | 带 pan_kmod kbase 后端的 PanVK 分支，本项目补丁基于此 |
| [JimVulkan/mali-panvk](https://github.com/JimVulkan/mali-panvk) | MIT | 另一条 PanVK for Mali 移植线，用于交叉验证 |
| [SuperTurtleDev/anland](https://github.com/SuperTurtleDev/anland) | GPL-3.0 | Anland 协议（Wayland 直通 Android 显示） |
| [Smithay/Smithay](https://github.com/Smithay/Smithay) | MIT | anland 依赖的 Wayland 合成器框架 |
| [YaLTeR/niri](https://github.com/YaLTeR/niri) | 见上游 | niri 合成器本体 |
| [Supreeeme/xwayland-satellite](https://github.com/Supreeeme/xwayland-satellite) | MPL-2.0 | niri 下的 X11 支持 |
| [torvalds/linux](https://github.com/torvalds/linux) | GPL-2.0-only | 内核补丁的最终上游 |

## 兼容层

| 项目 | 许可 | 用途 |
|---|---|---|
| [FEX-Emu/FEX](https://github.com/FEX-Emu/FEX) | MIT | x86 / x86_64 用户态翻译 |
| [ptitSeb/box64](https://github.com/ptitSeb/box64) | MIT | x86_64 二进制翻译（Wine 路线） |
| [AndreRH/hangover](https://github.com/AndreRH/hangover) | LGPL-2.1 | ARM64 上的 WoW64 / Wine 支持 |
| [doitsujin/dxvk](https://github.com/doitsujin/dxvk) | Zlib | D3D9/10/11 → Vulkan |

## 说明

- 表中「未声明」指该仓库**没有** LICENSE 文件；本项目因此只参考其**功能与流程**，不分发其代码。
- 若你是表中项目的作者，希望调整署名方式、补充链接或要求移除引用，请提 Issue。
