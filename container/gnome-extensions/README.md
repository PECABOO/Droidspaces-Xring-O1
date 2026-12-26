# `container/gnome-extensions/` — 自研 GNOME Shell 50 扩展（`@u2604`）

本目录仅收录项目自研的 `@u2604` GNOME Shell 扩展源码（**GPL-3.0**，不转为 MITNC-1.0）。
这些 JS 扩展导入 GNOME Shell 内部 GPL-2.0+ 模块/API（`resource:///org/gnome/shell/...`），
因此保留 GPL 兼容性，继续按 GPL-3.0 分类（与 GPL-2.0-or-later 兼容）。

| 扩展 UUID | 说明 |
|---|---|
| [`android-brightness@u2604/`](android-brightness@u2604/) | 顶栏/快捷设置面板亮度条联动 HyperOS `u2604-brightnessd` |
| [`clock-left@u2604/`](clock-left@u2604/) | 将顶栏时间/日期控件移至左上角工作区按钮右侧，避开 Xiaomi Pad 7 Ultra 屏幕居中挖孔/刘海区 |
| [`snappy-swipe@u2604/`](snappy-swipe@u2604/) | 缩短三指触控板切换工作区后的减速收尾动画并允许连续手势打断 |
| [`capslock-led@u2604/`](capslock-led@u2604/) | 读取 GNOME Shell 真实 Caps Lock 状态，经 `u2604-kbd-bridge` 同步 Xiaomi Keyboard 物理 Caps Lock LED（`/dev/nanodev0`） |

## 安装说明

将目标扩展目录复制到 `~/.local/share/gnome-shell/extensions/<uuid>/`。对于包含 GSettings schema 的 [`snappy-swipe@u2604/`](snappy-swipe@u2604/)，可直接在容器内执行其安装脚本（自动编译 `schemas/gschemas.compiled` 并启用）：

```bash
sudo sh snappy-swipe@u2604/enable-ext.sh "$(pwd)/snappy-swipe@u2604"
```

[`capslock-led@u2604/`](capslock-led@u2604/) 无 GSettings schema，直接复制目录后启用即可：

```bash
cp -r capslock-led@u2604 ~/.local/share/gnome-shell/extensions/
gnome-extensions enable capslock-led@u2604
```
