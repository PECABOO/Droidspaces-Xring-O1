# `container/input-bridges` — 容器侧触控板 & 磁吸键盘桥接守护与控制工具

本目录包含 `ubuntu2604` 容器侧与宿主 KernelSU 模块 [`u2604_mali_host`](../../host/ksu-module/u2604_mali_host/README.md)
配合工作的输入桥接守护进程、CLI 控制工具、协议/状态机头文件、systemd unit 文件及单元测试，
仓库内仅保留纯文本源码与配置（不含预编译 ELF 二进制）。

## 1. 文件清单

| 文件 | 角色 |
|---|---|
| `u2604-touchpad-bridge.c` | 容器侧触控板桥接守护：经 `/opt/mb-sock/touchpad.sock` (`SCM_RIGHTS`) 接收宿主 `EVIOCGRAB` fd，交由 `libinput` 解析手势与滚轮后转为 `struct u2604_tp_event` 发往 mutter (`/run/u2604-touchpad-mutter.sock`) |
| `touchpad-grab.c` | 触控板控制 CLI（`touchpad-grab on\|off\|status`），经 `/opt/mb-sock/touchpad-ctl.sock` 与宿主对话 |
| `u2604_tp_proto.h` | 触控板协议头（与宿主侧及 `container/mutter-anland/` 补丁逐字节同源） |
| `u2604_tp_raw.h` / `u2604_tp_mt.h` / `u2604_tp_3fg.h` / `u2604_tp_xlate.h` | 原始 MT 解析、私有探针 fd 槽位采样（中性态门控 + 3 指手势）、3 指识别与手势单位换算头（与宿主 `persist/` 同源） |
| `u2604-touchpad-bridge.service` | systemd **系统级** unit（`/etc/systemd/system/u2604-touchpad-bridge.service`） |
| `u2604-kbd-bridge.c` | 容器侧键盘桥接守护：经 `/opt/mb-sock/kbd.sock` (`SCM_RIGHTS`) 接收 `Xiaomi Keyboard` + `Xiaomi Consumer` 双 fd，运行 T15 `Fn` / 功能键分流状态机后送往 mutter（`$XDG_RUNTIME_DIR/u2604-kbd-mutter.sock`），并将 F1/F2/F3/F5/F6 经 `HOST_KEY` 回注给宿主 `/dev/uinput` |
| `kbd-grab.c` | 键盘控制 CLI（`kbd-grab on\|off\|status`），经 `/opt/mb-sock/kbd-ctl.sock` 与宿主对话 |
| `u2604_kbd_proto.h` | 键盘桥接协议头 |
| `u2604-kbd-caps-sync-itest.py` | 宿主→容器 Caps Lock 双向同步集成测试（`SYNC_CAPSLOCK` 合成按键、去回环、LED 回传） |
| `u2604_kbd_map.h` | T15 裸功能键 / `Fn+F1..F12` 路由与 HyperOS 回注白名单表 |
| `u2604_kbd_remap.h` | 单键映射辅助头文件 |
| `u2604_kbd_state.h` | 键盘状态机与按住防卡键释放逻辑 |
| `u2604-kbd-selftest.c` | 键盘状态机与路由表单元测试（1191 checks） |
| `u2604-kbd-itest.c` | 真实双 socket 端到端集成测试（161 checks） |
| `u2604-kbd-bridge.service` | systemd **用户级** unit（`~/.config/systemd/user/u2604-kbd-bridge.service`） |
| `Makefile` | 一键编译、测试与安装脚本 |

## 2. 安全设计要点

1. **按需连接宿主**：仅当 mutter（或其他 consumer）已连上容器侧 mutter socket 时，bridge 才保持与宿主 `touchpad.sock` / `kbd.sock` 的连接；mutter 断开时 bridge 立即断开宿主连接，宿主即刻 `EVIOCREVOKE` 将设备交还 HyperOS。
2. **全量释放防卡键**：在 `UNGRAB`、`RELEASE_ALL`、consumer 断开或服务退出路径上，bridge 会对所有仍处于按下状态的按键生成释放事件，避免修饰键或功能键卡死。
3. **服务级隔离**：`u2604-touchpad-bridge.service` 以系统服务运行（监听 `/run/u2604-touchpad-mutter.sock`）；`u2604-kbd-bridge.service` 以 `uid 1000` 用户服务运行（监听 `$XDG_RUNTIME_DIR/u2604-kbd-mutter.sock` 且不强绑定 `graphical-session.target`）。

## 3. 容器内编译与测试

在 `ubuntu2604` 容器（arm64）内安装编译依赖：

```bash
sudo apt-get update
sudo apt-get install -y build-essential pkg-config libinput-dev libudev-dev
```

使用 `Makefile` 编译并运行测试：

```bash
cd container/input-bridges
make
make test
sudo make install
```

手工编译命令参考：

```bash
gcc -O2 -Wall -Wextra -Werror $(pkg-config --cflags --libs libinput libudev) -lm \
    -o u2604-touchpad-bridge u2604-touchpad-bridge.c
gcc -O2 -Wall -Wextra -Werror -static -o touchpad-grab touchpad-grab.c

gcc -O2 -Wall -Wextra -Werror -o u2604-kbd-bridge u2604-kbd-bridge.c
gcc -O2 -Wall -Wextra -Werror -static -o kbd-grab kbd-grab.c

# 单元测试 + 端到端集成测试：
gcc -O2 -Wall -Wextra -Werror -o u2604-kbd-selftest u2604-kbd-selftest.c && ./u2604-kbd-selftest
gcc -O2 -Wall -Wextra -Werror -o u2604-kbd-itest u2604-kbd-itest.c && ./u2604-kbd-itest ./u2604-kbd-bridge
```

> 交叉编译提示：若在 x86_64 主机上交叉编译 `u2604-touchpad-bridge`，需通过 `-I` / `-L` / `-Wl,-rpath-link` 指定包含 `libinput.h`、`libudev.h` 及其共享库依赖的 aarch64 sysroot。

## 4. 安装 systemd 服务

```bash
# 1. 触控板桥接（系统级服务）
sudo install -m 0644 u2604-touchpad-bridge.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now u2604-touchpad-bridge.service

# 2. 键盘桥接（ubuntu 用户级服务）
install -d ~/.config/systemd/user
install -m 0644 u2604-kbd-bridge.service ~/.config/systemd/user/
systemctl --user daemon-reload
systemctl --user enable --now u2604-kbd-bridge.service
```

## 5. 日常控制与排错

```bash
# 查看宿主侧抓取与前台/全屏状态
touchpad-grab status
kbd-grab status

# 临时释放回 HyperOS / 重新开启
touchpad-grab off && touchpad-grab on
kbd-grab off && kbd-grab on

# 查看服务日志
sudo journalctl -u u2604-touchpad-bridge -n 50 --no-pager
journalctl --user -u u2604-kbd-bridge -n 50 --no-pager
```
