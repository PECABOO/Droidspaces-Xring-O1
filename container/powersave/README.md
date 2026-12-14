# `container/powersave/` — T22 亮熄屏省电闭环（容器侧）

与宿主侧 `u2604-powersave-watch.sh` 通过共享绑定目录 `/opt/mb-sock`（`powersave.state`、`powersave.poke`、`powersave.disabled`）联动：宿主熄屏或退后台超过阈值后发布 `saver`，容器侧自动切换省电档位并执行 `devfreq` 限频；亮屏回前台、触发旁路开关或宿主心跳超时后自动恢复原档位。

## 文件清单

| 文件 | 部署路径 | 说明 |
|---|---|---|
| [`u2604-powersave-agent.sh`](u2604-powersave-agent.sh) | `/usr/local/bin/u2604-powersave-agent.sh` | 事件驱动容器守护进程（阻塞读 FIFO，空闲零唤醒；含退出恢复、心跳超时、防锁死保护） |
| [`u2604-powersave-ctl`](u2604-powersave-ctl) | `/usr/local/bin/u2604-powersave-ctl` | 控制 CLI：`status` / `on` / `off` / `toggle` |
| [`u2604-powersave-devfreq`](u2604-powersave-devfreq) | `/usr/local/bin/u2604-powersave-devfreq` | 真机 `devfreq` 动作后端（调节 `/sys/class/devfreq/gpufreq/max_freq` 至 441.6 MHz 与 `thermal_message/balance_mode`，退出时恢复采集的原值） |
| [`u2604-powersave-agent.service`](u2604-powersave-agent.service) | `/etc/systemd/system/u2604-powersave-agent.service` | systemd 服务单元（`Nice=10`、`OOMPolicy=stop`，不阻塞桌面启动链） |
| [`hooks/idle.d/10-devfreq.sh`](hooks/idle.d/10-devfreq.sh) | `/etc/u2604-powersave/idle.d/10-devfreq.sh` | 进入 `saver` 时触发 `u2604-powersave-devfreq idle` |
| [`hooks/active.d/10-devfreq.sh`](hooks/active.d/10-devfreq.sh) | `/etc/u2604-powersave/active.d/10-devfreq.sh` | 回到 `active` 时触发 `u2604-powersave-devfreq active` |
| [`tests/t_agent.sh`](tests/t_agent.sh) | — | PC 侧离线单元测试（模拟 `powerprofilesctl`，覆盖状态切换、旁路、`TERM`/崩溃恢复、心跳超时、单例守卫等 36 项断言） |

## 部署与使用

```bash
# 安装脚本与 hooks
install -m 0755 u2604-powersave-agent.sh u2604-powersave-ctl u2604-powersave-devfreq /usr/local/bin/
mkdir -p /etc/u2604-powersave/idle.d /etc/u2604-powersave/active.d
install -m 0755 hooks/idle.d/10-devfreq.sh /etc/u2604-powersave/idle.d/
install -m 0755 hooks/active.d/10-devfreq.sh /etc/u2604-powersave/active.d/
install -m 0644 u2604-powersave-agent.service /etc/systemd/system/
systemctl daemon-reload
systemctl enable --now u2604-powersave-agent.service

# 日常控制（编译、下载或跑分前可临时关闭自动省电）
u2604-powersave-ctl status
u2604-powersave-ctl off
u2604-powersave-ctl on
```

## 离线测试

```bash
sh tests/t_agent.sh
# 预期输出：agent: pass=36 fail=0
```
