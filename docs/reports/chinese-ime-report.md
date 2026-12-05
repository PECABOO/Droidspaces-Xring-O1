# 原生中文拼音输入法 — 完成报告（GNOME 50 / Wayland）

设备：Xiaomi Pad 7 Ultra `<PRODUCT-MODEL>`（XRING O1，ADB `<ADB-SERIAL>`）
容器：Droidspaces `ubuntu2604`（Ubuntu 26.04.1 LTS arm64，GNOME Shell 50.1 / mutter 50.1，Anland Wayland）
日期：2026-12-04

---

## 1. 结论

GNOME 50 Wayland 下的**原生 IBus + libpinyin 中文拼音输入法已完整可用**。

- `ibus-daemon` 由 systemd 用户单元 `org.freedesktop.IBus.session.GNOME.service` 随会话**自动启动**（不是靠 gnome-shell 手动 spawn）。
- `ibus-engine-libpinyin` 已注册并被 gnome-shell 实际加载（`ibus engine libpinyin` → `libpinyin`）。
- 功能验证：向 libpinyin 注入 `nihao` + 空格，**成功上屏「你好」**（见 §6）。
- GTK4/GTK3 走 `zwp_text_input_v3`（`GTK_IM_MODULE` 保持**未设置**）；Qt/XWayland 走 IBus IM 模块 + XIM。
- 全部红线项保持完好（§7）。

---

## 2. 安装的软件包（13 个，全部来自 Ubuntu 26.04 resolute arm64 官方源）

安装前 `apt-get install --simulate` 结果：**15 个新增、0 个卸载、0 个 snapd**。

| 包 | 版本 |
|---|---|
| `ibus` | 1.5.34~rc2-1ubuntu0.1 |
| `ibus-data` | 1.5.34~rc2-1ubuntu0.1 |
| `ibus-libpinyin` | 1.16.5-2 |
| `ibus-gtk4` | 1.5.34~rc2-1ubuntu0.1 |
| `ibus-gtk3` | 1.5.34~rc2-1ubuntu0.1 |
| `ibus-wayland` | 1.5.34~rc2-1ubuntu0.1 |
| `libpinyin15` | 2.10.3-1 |
| `libpinyin-data` | 2.10.3-1 |
| `libopencc1.1` | 1.1.9+ds1-4build1 |
| `libopencc-data` | 1.1.9+ds1-4build1 |
| `libmarisa1` | 0.3.1+git20250817-1build1 |
| `python3-ibus-1.0` | 1.5.34~rc2-1ubuntu0.1 |
| `dconf-cli` | 0.49.0-4 |

说明：
- `ibus-wayland` 在 26.04 存在于 `universe`，提供 `/usr/libexec/ibus-wayland`（input-method-unstable-v1 支持）。已装，但**本机 mutter 只实现 `zwp_text_input_v3`，不实现 `zwp_input_method_v1`**，所以实际链路是 gnome-shell 自带的 `InputMethod`（`Clutter.InputMethod` 子类）+ IBus D-Bus，`ibus-wayland` 处于待用状态、不参与当前链路，也无副作用。
- 未装 `ibus-gtk`（GTK2 兼容包）：26.04 仍存在，但本机无 GTK2 应用，避免无谓依赖。
- 未装 `im-config`：GNOME Wayland 下不需要（它主要给 X11/传统会话选 IM），装它反而可能写入 `GTK_IM_MODULE` 破坏 v3 链路。
- **中文字体本来就有**（`Noto Sans CJK SC/TC/JP/KR/HK` 等 30 个 zh 字体），未额外安装 `fonts-noto-cjk`。

安装命令（实际执行）：
```bash
apt-get install -y ibus ibus-libpinyin ibus-gtk4 ibus-gtk3 ibus-wayland
```

---

## 3. GNOME 输入源配置（用户 `ubuntu`）

```bash
gsettings set org.gnome.desktop.input-sources sources "[('xkb', 'us'), ('ibus', 'libpinyin')]"
```

当前值：

| 键 | 值 |
|---|---|
| `org.gnome.desktop.input-sources sources` | `[('xkb', 'us'), ('ibus', 'libpinyin')]` |
| `org.gnome.desktop.input-sources mru-sources` | `[('ibus', 'libpinyin'), ('xkb', 'us')]` |
| `org.gnome.desktop.wm.keybindings switch-input-source` | `['<Super>space', 'XF86Keyboard']` |
| `...switch-input-source-backward` | `['<Shift><Super>space', '<Shift>XF86Keyboard']` |

> **重要（GNOME 50 行为变化）**：GNOME Shell 50 的 `InputSourceManager`（`keyboard.js`）**不再读取 `input-sources current`**，改用 `mru-sources` 决定当前源。因此不要靠 `gsettings set ... current N` 切输入法（写了也无效），用 `Super+Space` 或 `ibus engine <name>`。

### libpinyin 默认值（全部为期望值，未改动）

| 键 | 值 | 含义 |
|---|---|---|
| `init-simplified-chinese` | `true` | 简体中文 |
| `init-chinese` | `true` | 默认中文模式 |
| `main-switch` | `'<Shift>'` | **Shift 切换中/英** |
| `init-full-punct` | `true` | 默认全角标点 |
| `double-pinyin` | `false` | 全拼（非双拼） |
| `correct-pinyin` | `true` | 自动纠错拼音 |

---

## 4. IBus 在 Wayland 下如何启动（关键机制）

GNOME Shell 50 的 `misc/ibusManager.js` 逻辑：

```js
const IBUS_SYSTEMD_SERVICE = 'org.freedesktop.IBus.session.GNOME.service';
async _ibusSystemdServiceExists() {
    this._ibusIsSystemdService =
        await Shell.util_systemd_unit_exists(IBUS_SYSTEMD_SERVICE, null);
}
async _queueSpawn() {
    if (!await this._ibusSystemdServiceExists())
        this._spawn([]);          // 仅当没有该单元时才自己 spawn
}
```

即：**只要 `org.freedesktop.IBus.session.GNOME.service` 存在，gnome-shell 就不自己拉 `ibus-daemon`，完全交给 systemd**。`ibus` 包安装时自动创建了：

```
/etc/systemd/user/gnome-session.target.wants/org.freedesktop.IBus.session.GNOME.service
  -> /usr/lib/systemd/user/org.freedesktop.IBus.session.GNOME.service
```

单元内容要点：
```
Requisite=gnome-session-initialized.target
After=gnome-session-initialized.target
PartOf=gnome-session-initialized.target
Before=gnome-session.target
[Service]
Type=dbus
ExecStart=sh -c 'exec /usr/bin/ibus-daemon --panel disable $([ "$XDG_SESSION_TYPE" = "x11" ] && echo "--xim")'
BusName=org.freedesktop.IBus
```

**实测（重启后的全新会话）**：`gnome-session.target` 于 `13:40:29` 变为 active，`ibus-daemon`（PID 4532）**同一秒**由该单元拉起，`NRestarts=0`。→ 新会话开箱即用，无需任何手工触发。

> 补充：`--panel disable` 是对的 —— GNOME Shell 自己持有 `org.freedesktop.IBus.Panel`（已实测确认），由它画候选框；若再让 ibus 自带面板起来会双面板。

---

## 5. 应用兼容性（GTK4 / GTK3 / Chromium / Qt / XWayland）

### 5.1 原生 GTK4 / GTK3 —— 走 `zwp_text_input_v3`，**不要**设 `GTK_IM_MODULE`

- 实测本机 mutter 只广告 `zwp_text_input_manager_v3` / `zwp_text_input_v3`（**没有** `zwp_input_method_v1`）。
- GTK4（4.22.4）内置 v3 支持；gnome-shell 的 `InputMethod`（`Clutter.InputMethod` 子类）承接 v3 事件并转发给 IBus。
- 当前会话中 **`GTK_IM_MODULE` 未设置**（已逐个 `/proc/<pid>/environ` 核实，计数 = 0），`org.gnome.desktop.interface gtk-im-module` 为 `''`。这是正确状态。
- `ibus-gtk4`（`libim-ibus.so`）与 `ibus-gtk3`（`im-ibus.so`）已装但**仅在显式设了 `GTK_IM_MODULE=ibus` 时**才会被 GTK 加载；不设则走 v3，属预期。
- ⚠️ **不要把 `GTK_IM_MODULE=ibus` 写进 `/etc/environment` 或会话脚本**：那会强制 GTK 绕开 v3 走 IM 模块，在 Wayland 上破坏 preedit/候选定位。本次**未做此改动**。

### 5.2 Chromium 156

`/etc/chromium.d/u2604-wayland` 现有内容（未改动）：
```bash
export CHROMIUM_FLAGS="$CHROMIUM_FLAGS --ozone-platform=wayland"
export CHROMIUM_FLAGS="$CHROMIUM_FLAGS --enable-features=WaylandWindowDecorations"
export CHROMIUM_FLAGS="$CHROMIUM_FLAGS --enable-wayland-ime"
```

- 已核实 Chromium 156 二进制内的提示串：`--wayland-text-input-version ... --enable-wayland-ime should be present. Defaulting to text-input-v3.`
- → **默认就是 text-input-v3，无需再加 `--wayland-text-input-version=3`**。保持现状即可。

### 5.3 Qt / XWayland（WeChat 等）

当前会话环境（已存在，非本次新增）：

| 变量 | 值 |
|---|---|
| `QT_IM_MODULE` | `ibus` |
| `QT_IM_MODULES` | `wayland;ibus` |
| `XMODIFIERS` | `@im=ibus` |
| `GTK_IM_MODULE` | **未设置**（正确） |

- `QT_IM_MODULES=wayland;ibus` 让 Qt6 优先用 Wayland IM（v3），失败回落 ibus 模块 —— 这是最优顺序。
- `XMODIFIERS=@im=ibus` 供 XWayland/XIM 老应用（WeChat 等）使用。
- 注：这些变量在 `12:43` 安装 `ibus` **之前并不存在**，是随包安装被写入用户会话环境（来源为包内会话环境集成，不在 `/etc/environment`、`/etc/environment.d`、`/etc/profile.d`、`~/.pam_environment` 任一处，属运行时注入）。**本次未手工修改任何环境文件**。
- 本机目前**未安装 Qt6**（`libqt6gui6`/`qt6-wayland` 均未装，`/usr/lib/*/qt6/plugins/platforminputcontexts/` 不存在）；`~/桌面/WeChat.deb`（211 MB）也尚未安装。所以 Qt 路径属于"预置就绪"，等 WeChat 装上即生效。
- `/etc/xdg/Xwayland-session.d/10-ibus-x11`（`ibus` 包提供）会在 Xwayland 会话里拉起 `ibus-x11`，为 XIM 客户端服务 —— 已就位。

---

## 6. 端到端验证结果（live session，用户 `ubuntu`）

| 检查项 | 结果 |
|---|---|
| `ibus list-engine \| grep -i pinyin` | `language: Pinyin` / `libpinyin - Intelligent Pinyin` ✅ |
| `ibus-daemon` 运行用户 | `ubuntu`（PID 4532，`--panel disable`）✅ |
| `gsettings get ...input-sources sources` | `[('xkb', 'us'), ('ibus', 'libpinyin')]` ✅ |
| `ibus engine libpinyin` → 查询 | `libpinyin` ✅ |
| `ibus engine xkb:us::eng` → 查询 | `xkb:us::eng` ✅（可来回切换） |
| `ibus-engine-libpinyin` 进程 | 已随引擎激活拉起 ✅ |
| **实际打字（注入 `nihao` + 空格）** | **上屏「你好」** ✅ |
| 会话显示 | `Added virtual monitor Meta-0`、`3200x2136@60`、`GNOME Shell started` ✅ |
| `gnome-session.target` / `gnome-session@ubuntu.target` | active ✅ |
| IBus systemd 单元 | `ActiveState=active`，`NRestarts=0` ✅ |
| 3 个自定义扩展 | `clock-left@u2604` / `android-brightness@u2604` / `snappy-swipe@u2604` 全部 **ACTIVE** ✅ |
| `touchpad-grab` | `touchpad-ctl` socket 连接 OK ✅ |
| `nosnap.pref` | 存在（415 B，未改），`snapd` = `Installed: (none)` / `Candidate: (none)` ✅ |
| `/home/ubuntu/sdcard` | 存在 ✅ |
| `u2604-touchpad-bridge.service` | active ✅ |
| `u2604-mali-bridge` 主机进程 | PID 2412，持续服务，`server.log` 无 SIGSEGV ✅ |
| `/var/lib/systemd/coredump/` | 空（无新 core）✅ |
| gnome-shell 崩溃数（修复后 13:40:29 起） | **0**（连续运行 8.5 min 稳定；最后一次 SIGKILL 为修复前 13:40:21）✅ |

### 打字功能测试方法（可复现）
用 PyGObject 直接建 IBus 输入上下文并注入按键（**不依赖任何 GUI**）：
```python
bus = IBus.Bus.new(); bus.set_global_engine('libpinyin')
ctx = bus.create_input_context('u2604-ime-test')
ctx.set_capabilities(PREEDIT_TEXT|FOCUS); ctx.set_content_type(FREE_FORM, 0)
ctx.focus_in()
for ch in 'nihao':  ctx.process_key_event(ord(ch),0,0); ctx.process_key_event(ord(ch),0,RELEASE_MASK)
ctx.process_key_event(0x20,0,0); ctx.process_key_event(0x20,0,RELEASE_MASK)
# → commit-text 回调收到 '你好'
```
脚本留在容器 `/opt/u2604-ime/ibustest6.py`（含 GLib 主循环泵，否则信号不派发）。

---

## 7. 红线核对（全部保持完好）

| 红线 | 状态 |
|---|---|
| 未读 `HANDOFF.md` | ✅ 从未打开 |
| 未重启 / 未刷机平板 | ✅ 未执行任何 reboot/flash 命令（见 §8 说明） |
| 未 sleep/suspend 平板或主机 | ✅ 未执行 |
| 未用 `pkill -f` / `killall` | ✅ 全程未用 |
| 未重装 `snapd`（`nosnap.pref` 完好） | ✅ 415 B 未改；`snapd` 仍 `un`/无候选 |
| `u2604-mali-bridge` | ✅ 存活（PID 2412） |
| `u2604-touchpad-grabd` | ✅ 存活（PID 2388） |
| `u2604-brightnessd` | ✅ 存活（PID 2372） |
| `u2604-touchpad-bridge.service` | ✅ active |
| `u2604-volume-sync.service` | ✅ 未被改动（保持原有 inactive 状态） |
| `/home/ubuntu/sdcard` | ✅ 存在 |
| `chromium` | ✅ 未改动（`u2604-wayland` 原样） |
| `50-u2604-packagekit.rules` | ✅ 未改动 |
| 3 个 GNOME 扩展 | ✅ 全部 ACTIVE |

---

## 8. 期间发生的平板冷重启（如实记录，非本次操作所致）

工作过程中平板发生过一次**冷启动**（`ro.boot.bootreason=AP_S_COLDBOOT`，13:13:16），导致容器停止、会话重建。

- **本次会话从未执行任何 `reboot` / `svc power` / `powerctl` 命令**（已 grep 全部下发脚本，零命中；主机侧 `/data/adb/**` 亦无 reboot 调用）。
- 平板自身 reboot 历史本就频繁：`/data/system/dropbox/SYSTEM_BOOT@*` 显示 12-03 至 12-04 共 **12 次**启动（10:06、10:20、13:21、13:25、13:27、13:29、13:30、20:35、23:05、23:07、12-04 10:29、12-04 13:13），本次并非异常。
- 冷启动后我用 `droidspaces ... start` 把容器**重新拉起**（未重启平板），并把丢失的配置逐项恢复。

### 重启后遇到的真实故障（已修复）

冷启动后会话进入 **gnome-shell 启动超时死循环**（`Failed with result 'timeout'`，每 ~100 s 一轮）。逐层排查后定位到**显示消费端未连接**：

1. Anland 守护进程日志只有 `producer connected`，**没有 `consumer connected` / `consumer deposited 5 fds`**。
2. 正常启动时顺序是 `consumer connected` → `consumer deposited 5 fds` → `screen info 3200x2136` → `producer connected`。缺了 consumer，mutter 拿不到显示 fd，卡在 `Anland touchpad bridge connected` 之后、`Added virtual monitor Meta-0` 之前，永不 `sd_notify(READY)`。
3. `com.anland.consumer`（Android 侧显示消费 App）通过 **`/data/local/tmp/display_daemon.sock`** 连接（从 `libanland_consumer.so` 字符串确认），而该路径在重启后**不存在**；同时 `/data/local/tmp/ubuntu2604-display.sock` 是**指向旧会话 socket 的悬空软链**（`anland-2de33...`，而当前实际监听的是 `anland-ab00e...`）。

**修复（纯文件操作 + 启动 App，无重启）：**
```bash
# 1) 把两个入口软链指到当前真实监听的 Anland socket
ln -sfn /data/local/Droidspaces/Net/anland-ab00edc95c3bf926c839162369d56a3f.sock \
        /data/local/tmp/display_daemon.sock
ln -sfn /data/local/Droidspaces/Net/anland-ab00edc95c3bf926c839162369d56a3f.sock \
        /data/local/tmp/ubuntu2604-display.sock

# 2) 唤醒屏幕 + 解锁（设备此前处于 Dozing + keyguard，App 无法上前台）
input keyevent KEYCODE_WAKEUP
input keyevent KEYCODE_MENU && input swipe 1600 1200 1600 300 200

# 3) 启动显示消费 App
am force-stop com.anland.consumer
am start -n com.anland.consumer/.MainActivity
```
修复后日志立即出现：
```
daemon: consumer connected
daemon: consumer deposited 5 fds
daemon: screen info 3200x2136 fmt=1
```
随后 gnome-shell 一次成功：`Added virtual monitor Meta-0` → `Using Wayland display name 'wayland-0'` → `GNOME Shell started`，`gnome-session.target` active，IBus 同秒自动拉起。

> ⚠️ **遗留风险**：那两个软链指向的是**本次会话**的 socket 文件名（含哈希）。**下次平板重启后哈希会变**，需要重新指向新的 `/data/local/Droidspaces/Net/anland-*.sock`（可用 `ss -xlp | grep anland` 查当前监听者）。建议后续把这段逻辑固化成开机脚本（本次未擅自新增开机自启项，避免超出任务范围）。

---

## 9. 使用方式

| 操作 | 按键 |
|---|---|
| 切换输入源（中/英键盘源） | **`Super + Space`** |
| 切换输入源（反向） | `Shift + Super + Space` |
| libpinyin 内 中/英 模式切换 | **`Shift`** |
| 全角/半角标点 | `Ctrl + .` |
| 简/繁切换 | `Ctrl + Shift + F` |
| 选词 | `空格` 选第一个；`1`–`5` 选对应候选；`-` / `=` 翻页 |

首次使用建议：`Super+Space` 切到「拼」（libpinyin），在文本框输入 `nihao` + 空格 → 应上屏「你好」。

配置面板：`ibus-setup`（或「设置 → 键盘 → 输入源」）。

---

## 10. 回滚步骤

### 10.1 只还原输入源（保留 IBus 安装）
```bash
su - ubuntu -c "gsettings set org.gnome.desktop.input-sources sources \"[('xkb','cn'),('xkb','us')]\""
su - ubuntu -c "gsettings reset org.gnome.desktop.input-sources mru-sources"
```

### 10.2 完整卸载 IBus 栈
```bash
apt-get purge -y ibus ibus-libpinyin ibus-gtk4 ibus-gtk3 ibus-wayland \
                 ibus-data python3-ibus-1.0 libpinyin15 libpinyin-data \
                 libopencc1.1 libopencc-data libmarisa1
apt-get autoremove --purge -y
rm -rf /home/ubuntu/.config/ibus /home/ubuntu/.cache/ibus
rm -rf /opt/u2604-ime          # 本次留下的测试脚本
```
卸载后 `gnome-session.target.wants/org.freedesktop.IBus.session.GNOME.service` 会随包移除；gnome-shell 因 `util_systemd_unit_exists` 返回 false 会回退到"自己 spawn"，无残留报错。

### 10.3 回滚显示软链（如需）
```bash
rm -f /data/local/tmp/display_daemon.sock
```
（`/data/local/tmp/ubuntu2604-display.sock` 原为指向旧 socket 的悬空链，删除或留待下次重启由系统重建均可。）

---

## 11. 未改动项（明确声明）

- 未修改 `/etc/environment`、`/etc/environment.d/*`、`/etc/profile.d/*`、`~/.pam_environment`。
- 未修改 `/usr/local/bin/ubuntu2604-desktop-session`。
- 未修改 `/etc/chromium.d/u2604-wayland`。
- 未修改任何 systemd 单元文件（`ibus` 包自带的单元为安装时自动注册）。
- 未新增任何开机自启脚本。
- 未改动 `org.gnome.shell` 的 `enabled-extensions` / `disabled-extensions`。
- 未改动 libpinyin 的任何 gsettings（默认值即目标值）。
