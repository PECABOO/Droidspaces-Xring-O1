# `container-recovery.md` — `ubuntu2604` 重建恢复参考

本文记录一次**从零重建 `ubuntu2604` 容器**并恢复到已验证状态的完整要点，
以及其中几条「不写下来一定会再踩」的坑。

## 一、误删止损：先确认第三方隐藏模块路径

如果 `/data/local/Droidspaces`（容器镜像与 `container.config`）被意外清空，
**先不要急着重装**。部分第三方隐藏模块（Root/KernelSU 类模块）会在开机时
扫描并清理特定目录。止损顺序：

1. **立即停用**可疑模块（写 `disable` 文件）并终止其守护进程；
2. 确认 `/data/local/Droidspaces/Containers/` 与 `/data/local/tmp/ds-u2604-stage/`
   是否还在——只要 stage 目录里的 `rootfs.tar.xz` 和官方
   `post_extract_fixes.sh` 还在，重建就是纯本地操作，不需要重新下载；
3. 再执行下面的重建流程。

> 本仓库的文档只记录**路径级**的规避提示，不包含任何设备的私有模块清单。

## 二、64 GB 稀疏镜像

`host/create-ubuntu2604.sh` 默认 32 GB，本次验证用的是 **64 GB**：

```sh
sh host/create-ubuntu2604.sh \
   --stage /data/local/tmp/ds-u2604-stage \
   --size-gb 64
```

镜像本身是**稀疏**的：`ls -lh` 显示的是 64 GB 表观大小，`du -h` 才是真实占用
（初始约 2 GB）。`container.config` 里对应两项必须同步：

```
use_sparse_image=1
sparse_image_size_gb=64
```

`mke2fs` 之后记得 `chcon u:object_r:vold_data_file:s0 <image>`，否则 `vold`
可能拒绝挂载。

## 三、容器内必做的四件事

| 顺序 | 动作 | 脚本 |
|---|---|---|
| 1 | 锁定 snapd（`nosnap.pref`） | [`container/u2604-container-localization.sh`](../container/u2604-container-localization.sh) |
| 2 | 放行 GNOME Software 的 PackageKit 授权（`50-u2604-packagekit.rules`） | 同上 |
| 3 | `zh_CN.UTF-8` + `Asia/Shanghai` | 同上 |
| 4 | 装 10 款 ARM64 非 Snap 应用 | [`container/u2604-apps-arm64.sh`](../container/u2604-apps-arm64.sh) |

### 3.1 为什么 GNOME Software 会「无权限」

容器里的图形会话**没有注册到 logind seat**：

```
loginctl show-session c1
  Seat=            <- 空
  Type=unspecified
  Class=manager
```

polkit 的 `local` / `active` 两个 subject flag 都来自 logind。seat 为空 +
`Class=manager` ⇒ 会话既不是 seat-local 也不是图形用户会话，于是
PackageKit 的动作落到 `allow_any` / `allow_inactive` 上——而它们全是
`auth_admin`，会话里又没有绑定 polkit 认证代理，gnome-software 拿到的就是
一句立即返回的 `Not Authorized`，**连密码框都不会弹**。

`50-u2604-packagekit.rules` 的做法很窄：动作 id 必须以
`org.freedesktop.packagekit.` 开头，subject 必须属于 `sudo` 组，且
`subject.remote !== true`，才直接返回 `YES`。普通用户依旧走原厂策略。

### 3.2 本地化

```sh
sed -i 's/^# *\(zh_CN.UTF-8 UTF-8\)/\1/' /etc/locale.gen
locale-gen zh_CN.UTF-8
update-locale LANG=zh_CN.UTF-8 LANGUAGE=zh_CN:zh
ln -snf /usr/share/zoneinfo/Asia/Shanghai /etc/localtime
printf 'Asia/Shanghai\n' > /etc/timezone
```

验证：`locale` 显示 `LANG=zh_CN.UTF-8`，`date` 输出 `CST`。

## 四、必须复核的三个「装完就可能被换掉」的东西

| # | 检查 | 命令 | 期望 |
|---|---|---|---|
| 1 | `xwayland` 补丁版且已 hold | `strings /usr/bin/Xwayland.real \| grep -c XWAYLAND_GBM_DEVICE` | ≥ 1，且 `apt-mark showhold` 命中 `xwayland` |
| 2 | `mutter-anland` 库已带 `--prefix=/usr` 重建 | `strings /usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0 \| grep -x /usr/libexec` | 命中 `/usr/libexec` |
| 3 | snapd 未被拉回 | `dpkg -l snapd` | 未安装 |

第 2 条如果失败，`mutter-x11-frames` 找不到，**只要出现 X11 窗口
gnome-shell 就会 `signal 11` 崩溃**——详见
[`container/mutter-anland/README.md`](../container/mutter-anland/README.md)。

## 五、Anland 侧：容器重启后必须重新挂载 consumer

容器重启后，如果 `mutter-anland` 一直卡在等 `SCREEN_INFO`，说明宿主侧的
Anland consumer 没有重新挂上。用宿主侧的 `refresh-display.sh` 重新挂载
（容器名按实际填写）：

```sh
sh <host-stage>/refresh-display.sh ubuntu2604
```

## 六、容器操作的通用红线

1. **尽量合并为单次长会话**。频繁的短生命周期 `droidspaces run` 会让宿主
   cgroup 剧烈抖动，已多次观察到触发**原厂内核 `memcg rstat` 空指针**
   （`css_rstat_flush` / `css_rstat_updated`）导致整机重启——与 Mali/PanVK
   无关，纯属调用方式问题。
2. **禁用 `pkill -f` / `killall`**。只按精确 PID 或 SID 发信号。
3. 不要在未确认的情况下覆盖系统 Mesa 或停掉热备的 MaliBridge 通道。

## 七、已验证的应用版本（10 款 ARM64 非 Snap）

| 应用 | 版本 | 来源 |
|---|---|---|
| 微信 WeChat | `4.1.13.29` | 厂商 `.deb` |
| QQ | `3.2.36-55123` | 厂商 `.deb` |
| WPS Office | `12.1.2.29183` | 厂商 `.deb` |
| VS Code | `1.149.0` | 厂商 `.deb` |
| Bilibili（移植版） | `1.21.0-2` | 第三方 `.deb` |
| Chromium | `156.0.8078.79-1~deb13u1` | Debian trixie pinning |
| GNOME Software | `50.0-1` | Ubuntu 仓库（原生 `.deb`） |
| CopyQ | `13.0.0-1.1` | Ubuntu 仓库 |
| Extension Manager | `0.6.5-1` | Ubuntu 仓库 |
| DING + Add to Desktop | `v17` | Ubuntu 仓库 |

`snapd` 全程保持卸载（`nosnap.pref` 钉死）。
