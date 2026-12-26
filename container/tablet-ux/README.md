# container/tablet-ux — 小米平板 Ubuntu 26.04 / GNOME 50 桌面 UX 润色

[`u2604-tablet-ux-polish.sh`](u2604-tablet-ux-polish.sh) 是面向 `ubuntu2604` 容器的可回滚 UX 润色脚本，聚合小米平板 5 / 6 / 6S Pro / 7 / 8 Pro 社区 Ubuntu 桌面经验（仅借鉴思路与事实，未复制第三方代码；完整署名见 [`../../ACKNOWLEDGEMENTS.md`](../../ACKNOWLEDGEMENTS.md)），并已与三指触控板重构对账，避免遗留 `SWIPE_SCALE_*` 与桥接几何缩放叠加造成双重放大。

## 管理的文件（全部可回滚）

| 路径 | 作用 |
|---|---|
| `/etc/fonts/conf.d/99-u2604-tablet-fonts.conf` | 非 GTK 应用同样使用灰阶抗锯齿 + `hintslight`；补齐通用 `zh` / `zh-hans` 的简体中文字体优先级 |
| `/etc/chromium.d/60-u2604-tablet-ux` | 仅追加 `--disable-lcd-text`，不修改现有 `u2604-wayland`（ANGLE/Vulkan/PanVK）配置 |
| `/etc/ubuntu2604-touchpad.conf`（仅已存在时） | 移除遗留 `SWIPE_SCALE_X/Y`，固定 `SENSITIVITY_X/Y=1.0`，与几何缩放的三指桥接对账 |
| `/etc/dconf/db/local.d/90-u2604-tablet-ux` + `/etc/dconf/profile/user` | `snappy-swipe@u2604` 校准默认值：`touchpad-speed=0.4`、`velocity-multiplier=1.15`、`cancel-threshold=0.12`、`flick-threshold=0.0012`、`settle-ms=300`，以及 `org.gnome.desktop.interface enable-animations=true` |
| `/home/ubuntu/.config/gtk-3.0/bookmarks`（仅 `/home/ubuntu/sdcard` 存在时） | 添加 Android 共享存储书签 |

## 用法

```bash
# 容器内 root 执行；默认 dry-run 不写任何文件
sudo bash container/tablet-ux/u2604-tablet-ux-polish.sh --dry-run
sudo bash container/tablet-ux/u2604-tablet-ux-polish.sh --apply
sudo bash container/tablet-ux/u2604-tablet-ux-polish.sh --status
sudo bash container/tablet-ux/u2604-tablet-ux-polish.sh --rollback   # 恢复原文件/移除新增文件
```

- `--root DIR` 可指向临时根目录做 PC 侧离线演练；此时不会调用 `dconf update`。
- 备份与清单位于 `/var/lib/u2604-tablet-ux/`（`manifest.tsv` + `backup/`），`--apply` 幂等，`--rollback` 按清单原样恢复或删除。
- 字体/Chromium/dconf 变更在重新登录或新开应用后生效；触控板配置在下次 `u2604-touchpad-bridge` 启动后生效。
- 不触碰宿主/ADB/内核/GPU 栈、PipeWire（T20）、powersave（T22）、sudo/polkit、apt 源（T27/T28）、perf-trim（T35）与 Electron 包装（T38）；保持 `GTK_IM_MODULE` 未设置以维持 Wayland 文本输入。

相关源码：[`../input-bridges/u2604-touchpad-bridge.c`](../input-bridges/u2604-touchpad-bridge.c) · [`../gnome-extensions/snappy-swipe@u2604/extension.js`](../gnome-extensions/snappy-swipe@u2604/extension.js)。脚本以 MIT + NO CLAUDE License（MITNC-1.0，`LicenseRef-MITNC-1.0`；source-available，排除 Anthropic / Claude）发布。
