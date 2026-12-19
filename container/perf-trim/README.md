# `container/perf-trim/` — T35 容器 RAM / CPU / GPU 裁剪套件

面向 `ubuntu2604`（Ubuntu 26.04.1 LTS arm64，GNOME 50.1 + `mutter-anland` 120 Hz，
`GPU_STACK=panvk`）的**只读采样 + 可回滚**性能优化工具。所有改动均先快照到
`/var/lib/u2604-perf-trim/`，支持 `--dry-run` / `--apply` / `--rollback` / `--status`。

## 文件清单

| 文件 | 部署路径 | 说明 |
|---|---|---|
| [`u2604-perf-profile.sh`](u2604-perf-profile.sh) | `/usr/local/bin/u2604-perf-profile.sh` | 只读采样器：PSS/RSS、空闲 CPU%、上下文切换（wakeups）、GPU devfreq/util、systemd 单元；输出 `.txt` + `.json` |
| [`u2604-perf-trim.sh`](u2604-perf-trim.sh) | `/usr/local/bin/u2604-perf-trim.sh` | 幂等、快照可回滚的 RAM/CPU/GPU 裁剪套件（`--dry-run` / `--apply` / `--rollback` / `--status`） |

## 真机实测结果（2026-12-19）

同一容器、同一 `GPU_STACK=panvk` 桌面，10 s 空闲采样窗口，BEFORE → AFTER：

| 指标 | BEFORE | AFTER | 变化 |
|---|---:|---:|---:|
| 容器总 **PSS** | 816.16 MiB | 451.88 MiB | **-364.28 MiB（-44.6%）** |
| 容器总 **RSS** | 1852.02 MiB | 1290.84 MiB | -561.18 MiB（-30.3%） |
| 进程数 | 103 | 69 | -34（-33.0%） |
| 容器空闲窗口 **CPU%** | 89.49% | 2.50% | **-86.99 pp（-97.2%）** |
| 容器上下文切换 / 秒（wakeups） | 327.9/s | 22.8/s | **-305.1/s（-93.0%）** |
| `bloat_candidates` 组 PSS | 318.41 MiB | 0.00 MiB | -318.41 MiB |
| Xwayland 空闲常驻 | 22.27 MiB | 0.00 MiB | 纯 Wayland 按需启动 |
| GPU `dynamic/util` 中位数 | 23.0% | 11.0% | -12.0 pp |
| 息屏 GPU `max_freq`（T22 saver） | 960 MHz | 208.9 MHz | -751.1 MHz |
| 系统运行服务 / 活动 timer | 24 / 11 | 19 / 2 | -5 / -9 |

保持不变的回归不变量：GNOME 50 + `mutter-anland` 120 Hz `GPU_STACK=panvk`、
`accounts-daemon` / `polkit` / `seatd` / `systemd-logind` / `sudo`、容器内 PipeWire
48 kHz 音频、键鼠/触控板桥、亮度同步、Steam/Wine/Chromium、`/usr/bin/Xwayland`
（`glamor` + `XWAYLAND_GBM_DEVICE`）与 `apt-mark hold xwayland`、USB 直通、
`udisks2`/`gvfs-udisks2`/`gvfs-mtp`、`systemd-resolved`/`networkd`、`fstrim.timer`
与 `systemd-tmpfiles-clean.timer` 全部保留。

> 完整逐项改动、快照清单与回滚验证说明见阶段报告；脚本本身不含任何设备路径、
> 序列号或本地用户名。

## 用法

```bash
# 只读采样（before/after 对比）
sudo u2604-perf-profile.sh --label before --sample-sec 10
sudo u2604-perf-profile.sh --label after  --sample-sec 10

# 预演 → 应用 → 查看状态 → 回滚
sudo u2604-perf-trim.sh --dry-run
sudo u2604-perf-trim.sh --apply --restart-desktop
sudo u2604-perf-trim.sh --status
sudo u2604-perf-trim.sh --rollback --restart-desktop
```

默认保留 GNOME 动画（`KEEP_ANIMATIONS=1`，匹配 x86 GNOME 50 桌面节奏）；
可选 `--disable-animations` 才关闭动画（`--keep-animations` 为显式默认别名）、
`--keep-eager-xwayland`（保留登录即启动 Xwayland）、`--purge-backup`
（回滚后清理备份）。

## 安全约束

- 只做快照可回溯的文件替换与 systemd unit/timer/gsettings 调整，不修改 rootfs 镜像、
  不覆盖已映射的 `.so`、不播放音频、不调用特权提权链。
- 仅使用精确 PID / systemd stop/start；不按进程名批量查杀，不触发系统重启。
- 脚本通过 `bash -n` 与 `shellcheck -S warning`。
