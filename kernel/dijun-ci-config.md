# 内核 CI 配置说明（noksu-ds 变体）

> 本文件用**我们自己的语言**描述「如何把 dijunkernel 的 CI 改造成能产出本方案所需内核」，
> 不包含对方仓库代码的逐行拷贝。原仓库
> [shu0011/dijun-kernel-ci](https://github.com/shu0011/dijun-kernel-ci) **未声明开源许可**，
> 因此本仓库不分发对其文件的 diff；请按下面描述自行在**你自己的 fork** 上落地。

## 目标产物

两个变体，**都不含任何 KernelSU / SUSFS 实现**（`noksu` = no KSU）：

| 变体 | 内容 | 用途 |
|---|---|---|
| `noksu-ds` | 原厂 parity + Droidspaces sysvipc kABI 补丁 + 11 项 IPC/NS/netfilter 开关 | 实际刷入的版本 |
| `noksu-ctrl` | 原厂 parity + VA=39，**不碰任何 IPC 开关** | 对照组，用于证明差异只来自 namespace 能力 |

## 改造要点

1. **变体分流**：在 CI 矩阵里引入 `KSU_VARIANT`，取值 `noksu-ds` / `noksu-ctrl`；两者都走 `NO_KSU=1` 分支，
   跳过全部 KSU / FinaSU / SUSFS 集成步骤与镜像命名中的 KSU 字样。
2. **kABI 稳定**：`KBUILD_GENDWARFKSYMS_STABLE=1`。这样把新增字段搬进 `task_struct` 已有空洞之后，
   2,786 个导出符号的 CRC 仍然零漂移，286 个厂商预编译模块照常加载。
3. **Droidspaces 所需的 11 项 `=y`**（`noksu-ds` 专用，`noksu-ctrl` 全留空）：
   `SYSVIPC`、`POSIX_MQUEUE`、`IPC_NS`、`PID_NS`、`USER_NS`、`TMPFS_XATTR`、`TMPFS_POSIX_ACL`、
   `NETFILTER_XT_MATCH_ADDRTYPE`、`MACVLAN`、`IP6_NF_NAT`、`IP6_NF_TARGET_MASQUERADE`。
4. **kABI 补丁注入**：把 [`patches/001.GKI-6.12-or-above-fix_sysvipc_kabi.patch`](patches/001.GKI-6.12-or-above-fix_sysvipc_kabi.patch)
   追加到内核源码后，再改 defconfig。
5. **defconfig 写入必须幂等**：原实现只处理 `# CONFIG_X is not set` 与 `CONFIG_X=...` 两种形态，
   当符号**整行缺失**时会追加出重复行。我们的写法是：先删掉该符号的所有既有行（不论哪种形态），
   再统一追加一条 `CONFIG_X=y`，保证多次执行结果一致。
6. **构建后自检**：构建结束把 `out/config.built` 里的 `CONFIG_ARM64_VA_BITS*`、`CONFIG_MODVERSIONS`、
   `CONFIG_KSU*`、上面 11 项与 `SYSVIPC` 等一起打印出来核对；并在 `build.log` 里确认
   `KBUILD_GENDWARFKSYMS_STABLE` 真的生效。
7. **AK3 产物命名**：`ak3-xring-o1-6.18-noksu-droidspaces-va39-gki553682993.zip` /
   `ak3-xring-o1-6.18-noksu-ctrl-va39-gki553682993.zip`；`kernel.string` 同样不含 KSU/SUSFS 字样；
   `ak3/anykernel.sh` 的设备白名单需要加入 `jinghu`。
8. **触发方式**：workflow 只保留 `workflow_dispatch`。保留 `push` 触发会让一次推送跑两轮，
   单轮 350 分钟超时，占满 runner。

## 验收

- `sha256sum -c` 通过 Release 里的 `SHA256SUMS`；
- 刷入后 `uname -a` 显示 `6.18.21-android17-5-g284297031c53-abogki553682993-4k`；
- `ls /proc/self/ns` 出现 `pid`、`ipc`；
- 厂商模块（wlan、camera、display、gpu 等）全部加载，无 CRC 报错。
