# 补丁来源与许可

| 文件 | 许可 | 来源 |
|---|---|---|
| `001.GKI-6.12-or-above-fix_sysvipc_kabi.patch` | GPL-3.0-only | 由 [ravindu644/Droidspaces-OSS](https://github.com/ravindu644/Droidspaces-OSS) 发布的 GKI kABI 补丁；作用是把 `sysvipc` 新字段安置进 `task_struct` 的空洞，避免 CRC 漂移 |

CI 侧的改造不再以 diff 形式分发（对方仓库未声明许可），改为在
[`../dijun-ci-config.md`](../dijun-ci-config.md) 中用文字描述所需的配置变更。
