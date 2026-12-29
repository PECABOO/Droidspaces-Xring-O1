<!-- SPDX-License-Identifier: LicenseRef-MITNC-1.0 -->
# `host/ksu-module/xring_o1_ftun_fix/` — 独立 `ftun.ko` 防崩 KernelSU 模块源码

面向任意 XRING O1 设备与容器发行版的独立零刷机 `ftun.ko` 崩溃防护模块（`id=xring_o1_ftun_fix`，v1.0）。

- **永久 KernelSU**：`post-fs-data.sh` 在 Android 启动前调用 6 道 fail-closed 门控卸载 Xiaomi 厂商 `ftun.ko`（规避 `pernet_operations` 全局 `ftun_statistics` UAF / `XR_AP_PANIC`）。
- **锁 BL 临时 root**：`service.sh` 同步执行同样门控；若已有动态 `net_namespace` 则安全拒绝热卸载。
- **日志路径**：`/data/adb/xring-o1-ftun-fix/ftun-guard.log`。

## 打包方法

核心门控脚本复用 [`../u2604_mali_host/persist/u2604-ftun-guard.sh`](../u2604_mali_host/persist/u2604-ftun-guard.sh)，不再在本目录重复保存第二份：

```sh
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
cp host/ksu-module/xring_o1_ftun_fix/module.prop \
   host/ksu-module/xring_o1_ftun_fix/customize.sh \
   host/ksu-module/xring_o1_ftun_fix/post-fs-data.sh \
   host/ksu-module/xring_o1_ftun_fix/service.sh \
   host/ksu-module/u2604_mali_host/persist/u2604-ftun-guard.sh \
   "$TMP/"
(cd "$TMP" && zip -9 -r /path/to/xring-o1-ftun-fix-ksu-v1.0.zip .)
```

> 说明：`v1.0` 发布包内的 `u2604-ftun-guard.sh` 与 `../u2604_mali_host/persist/u2604-ftun-guard.sh` 逻辑完全一致，仅第 2 行 SPDX 标识符存在历史差异（发布包为 `GPL-3.0-or-later`，仓库现为 `LicenseRef-MITNC-1.0`）。
