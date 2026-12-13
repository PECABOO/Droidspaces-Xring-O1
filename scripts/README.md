# scripts/ — PC 侧离线门禁

本目录只放**纯 PC 侧**工具：不调用 adb、不访问设备、不刷写分区、不联网。

## 索引

| 文件 | 作用 |
|---|---|
| [`verify-repo.sh`](verify-repo.sh) | 统一离线门禁：5 项检查一次跑完，0 error / 0 warning 才 PASS |

## `verify-repo.sh`

```bash
# 在仓库任意位置执行（脚本自动定位仓库根）
sh scripts/verify-repo.sh

# 检查另一个工作树
sh scripts/verify-repo.sh --root /path/to/repo

# shellcheck 不在 PATH 时
SHELLCHECK=/path/to/shellcheck sh scripts/verify-repo.sh
```

五项检查：

| # | 检查 | 判定 |
|---|---|---|
| 1 | 全仓 shell 脚本 `shellcheck -S warning` | 任何 warning / error 即 FAIL |
| 2 | 全仓 `.md` 相对链接与 `#anchor` | 目标文件或锚点不存在即 FAIL |
| 3 | `.md` / `.sh` 尾随空格与 CRLF | 任意一处即 FAIL |
| 4 | 隐私与追踪参数 | 宿主 home 路径、序列号样式 token、交接文档名 / 链接、云访问密钥 ID、GitHub PAT 前缀、私钥块、QQ / UTM 参数 |
| 5 | 全仓 `.patch` 结构 | `---` / `+++` 配对、hunk 行数、路径一致性 |

只读取 `git ls-files` 列出的**已跟踪文件**：未跟踪的草稿、私有笔记与交接文档不会被读取、哈希或列出。依赖 `git`、`python3`、`shellcheck`；退出码 `0` 表示 5/5 PASS。

> 门禁自身也会被扫描。敏感模式在脚本里由字符串片段拼接而成，避免源码自我命中；命中项只打印文件名、行号和类别，不回显具体内容。

## 新增检查时的约定

1. 保持 POSIX `sh`，并通过 `shellcheck -S warning`。
2. 不读取未跟踪文件，不调用 adb，不访问网络。
3. 失败信息使用仓库相对路径，避免泄露本机绝对路径。
