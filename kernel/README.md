# kernel/ — GKI 6.18.21 `noksu-ds` 内核构建与验证

本目录收录在 Xiaomi Pad 7 Ultra（`jinghu` / `<PRODUCT-MODEL>` / XRING O1）上，
为 Droidspaces 补齐 namespace 支持而产出的 GKI 6.18.21 内核的**构建补丁**与
**离线验证门禁**。所有二进制（`Image`、`vmlinux*`、`ak3` zip）都不进 git，
通过 GitHub Release `v1.0.0` 分发。

## 1. 目标与约束

| 项 | 值 | 说明 |
|---|---|---|
| 基线分支 | `android17-6.18-2026-06`（`repo init -b common-android17-6.18-2026-06`） | **不要**用 `android17-6.18` 主干，已漂到 6.18.33+，CRC 与厂商 `__versions` 对不上 |
| 上游 CI | `shu0011/dijun-kernel-ci` @ `298abc34` | 本仓库的补丁以其为基线 |
| 本仓库提交 | `b348ee1`（分支 `droidspaces-6.18`） | 见 `patches/dijun-kernel-ci-noksu-ds.patch` |
| UTS release | `6.18.21-android17-5-g284297031c53-abogki553682993-4k` | 必须与厂商逐字一致 |
| 页大小 | 4K | `CONFIG_ARM64_4K_PAGES=y` |
| VA bits | **39** | `CONFIG_ARM64_VA_BITS=39`；改 48 会 bootloop（已两次实测） |
| KSU | **不内置**（`CONFIG_KSU` 关闭） | 复用现成的 KernelSU LKM `init_boot` |
| 变体 | `noksu-ds`（目标）、`noksu-ctrl`（对照） | 对照变体用来证明流水线本身 CRC 中性 |

## 2. 两个补丁

### 2.1 `patches/001.GKI-6.12-or-above-fix_sysvipc_kabi.patch`

Droidspaces 官方 `Documentation/resources/kernel-patches/GKI/kernel-6.12/` 下的
kABI 修补补丁（33 行，自上游 `023013a9` 起未再改动）。作用是把
`struct sysv_sem` / `struct sysv_shm` 从 `task_struct` 尾部搬到
`rt_priority` 与 `sched_entity se` 之间的 **24 字节空洞**里：

- 原厂 BTF：`rt_priority` @ byte 164，`se` @ byte 192 → 空洞 24 B
- 6.18 中 `struct sysv_sem` = 8 B（单指针）、`struct sysv_shm` = 16 B（`list_head`）→ 合计正好 24 B
- 因此 `offsetof(se)` / `sizeof(task_struct)` **完全不变**，`task_struct` 仍是 4736 B

在 6.18.21 上的应用结果（`patch -p1 --dry-run` 与 `git apply --check` 双验证）：

```
Hunk #1 succeeded at 896 (offset 11 lines).
Hunk #2 succeeded at 1219 (offset 16 lines).
```

> **不要**再打 `002.5.10_or_lower_...posix_mqueue.patch`。6.18 的
> `struct user_struct` 已无 `mq_bytes` 字段（配额改走 `inc_rlimit_ucounts(...,
> UCOUNT_RLIMIT_MSGQUEUE, ...)`），该补丁在 6.18 上两个 hunk 全部 FAILED，且不需要。

### 2.2 `patches/dijun-kernel-ci-noksu-ds.patch`

`git -C dijun-kernel-ci diff 298abc34 b348ee1` 的完整导出，共 7 个文件、+510/−128 行：

| 文件 | 作用 |
|---|---|
| `.github/workflows/build-kernel.yml` | 只保留 `workflow_dispatch`；新增 `noksu-ds` / `noksu-ctrl` 两个变体 job |
| `ci/build.sh` | 变体化的 config 注入（`enable_cfg` 两处：`.config` + `include/config/auto.conf`）、`KBUILD_GENDWARFKSYMS_STABLE=1`、VA=39、关闭 `CONFIG_KSU` |
| `ci/integrate.sh` | 在 finasu 分流之前插入 Droidspaces kABI 补丁应用点 |
| `patches/droidspaces/001.GKI-6.12-or-above-fix_sysvipc_kabi.patch` | 上文 2.1 的补丁本体 |
| `tools/summary.py` | 输出 `summary.txt`：`source_commit`、`va_bits`、`kbuild_gendwarfksyms_stable`、`image_sha256`、`exported_symbols` 等 |
| `ak3/anykernel.sh` | `kernel.string` 改为 noksu 标识 |
| `.gitignore` | 忽略构建产物 |

应用方式（在 dijun-kernel-ci 检出目录内）：

```bash
git checkout 298abc34
git apply /path/to/repo/kernel/patches/dijun-kernel-ci-noksu-ds.patch
```

## 3. 四个决定成败的构建开关

1. **`export KBUILD_GENDWARFKSYMS_STABLE=1`** — 最高优先级。
   `scripts/gendwarfksyms/dwarf.c:653-664` 的 `is_kabi_ignored()` 首行即
   `if (!stable) return false;`。没有这个变量，补丁里的 `__kabi_ignored_*`
   成员**不会**被跳过，`task_struct` 类型串改变，凡是签名含
   `struct task_struct *` 的导出符号 CRC 全漂（WildKernels 实测 6,388 个符号漂移）。

2. **`CONFIG_MODVERSIONS=y` 必须保留** — 关掉会让 `version.o` 不编译、
   `module_layout` 消失，所有厂商 `.ko` 报 `Exec format error`。

3. **`CONFIG_MODULE_SCMVERSION=y` 必须保留** — 关掉会让 `struct module`
   少 64 字节（`1664 → 1600`），而 KernelSU LKM 的
   `.gnu.linkonce.this_module` 节 `sh_size` 必须精确等于 `sizeof(struct module)`。

4. **`scripts/setlocalversion` 伪造 UTS release** — 必须产出
   `6.18.21-android17-5-g284297031c53-abogki553682993-4k`，与厂商 vermagic 逐字一致。

## 4. 验证门禁：`verify-kernel-artifact.py`

离线、确定性、无网络。三项断言全过才算 PASS。

```bash
# 依赖：bpftool（读 BTF）、nm（binutils，解析 stock .ko 导出符号）
python3 kernel/verify-kernel-artifact.py \
    ci-out/noksu-ds/out \
    --variant noksu-ds \
    --stock-dir stock \
    --json-out /tmp/gate.json
```

输入（全部在 `OUT_DIR` 内）：`vmlinux.symvers`、`vmlinux.btf`、`config.built`、`build.log`。
`--stock-dir` 需含 `required_crcs.txt`，以及可选的
`ds-stock/{vendor_dlkm,system_dlkm}`（用于解析「由厂商模块导出、不在 vmlinux 里」的符号，
否则会被误报为 MISSING）。

断言：

| 组 | 断言 |
|---|---|
| CRC | `required_crcs.txt` 里每个能在 `vmlinux.symvers` 中找到的符号，CRC 必须完全相等；**`MISMATCHED` 必须为 0**（唯一无条件致命项） |
| BTF | `task_struct` size = 4736、`se` 偏移 = byte 192、`module` size = 1664 |
| Config | `CONFIG_ARM64_VA_BITS=39` 且 `CONFIG_ARM64_VA_BITS_39=y`；`CONFIG_KSU=y` 不存在；`CONFIG_MODVERSIONS=y` |
| 变体 | `noksu-ds`：11 个 Droidspaces config 全 `=y`；`noksu-ctrl`：`PID_NS`/`IPC_NS` 必须**不**为 `y` |
| 日志 | `build.log` 中出现 `KBUILD_GENDWARFKSYMS_STABLE=1` |

退出码：`0` PASS / `1` FAIL / `2` 用法或输入缺失。

### 符号的三种归宿，以及为什么只有一种算硬门禁

`required_crcs.txt` 收录的是**所有厂商模块 import 过的符号**及其在设备内核上的 CRC。
每个符号只会落到三类之一：

| 类别 | 含义 | 是否致命 |
|---|---|---|
| **vmlinux exact** | 自编 `vmlinux.symvers` 导出它且 CRC 相同 | 这才是 kABI 对齐的证明 |
| **inter-ko** | 由另一个厂商模块导出，从不出现在 vmlinux | 正常，不致命 |
| **unresolved** | `vmlinux.symvers` 没有，磁盘上任何 `.ko` 也没导出 | **默认不致命**，见下 |

`unresolved` 默认不致命，是因为**本地 stock 模块树常常是不完整的**：`/proc/modules`
里加载了 295 个模块，而解包出来的 `ds-stock/` 只有 297 个 `.ko`，其中 **85 个加载中
的模块根本没有对应 `.ko`**（`xring_drm`、`xring_usb`、`apb_timer`、`can_*` …）。
这些模块导出的符号自然查不到 —— 那是**工具链的缺口，不是内核的问题**。

所以脚本会打印 `=== Stock Module Tree Coverage ===` 段，明确告诉你树是否完整：

- 树**不完整** → `unresolved` 只报告，不影响 PASS；
- 树**完整**（`loaded w/o .ko = 0`）→ `unresolved` 自动升级为致命；
- 任何时候都可以用 `--strict-missing` 强制把 `unresolved` 当致命项。

**唯一无条件致命的是 `MISMATCHED`**：符号两边都存在但 CRC 不同，这正是让厂商模块
拒载的那个条件。本项目实测 `MISMATCHED = 0`。

### 实测结果（`noksu-ds`，2026-12 实测）

```
=== CRC Check (noksu-ds) ===
Required total : 3965
vmlinux exact  : 2786
inter-ko syms  : 1019
MISMATCHED     : 0          <- the only fatal class
unresolved     : 160

=== Stock Module Tree Coverage ===
  .ko on disk        = 297
  modules loaded     = 295
  loaded w/o .ko     = 85
  tree complete      = False
  NOTE: the local stock module tree is INCOMPLETE, so unresolved symbols
        are most likely exported by modules that were never extracted.

=== BTF Layout Check ===
  task_struct_size = 4736
  task_struct_se_byte = 192
  module_size = 1664
  BTF_OK = True

=== Config & Log Check ===
  VA39=True KSU_OFF=True MODVERSIONS=True VARIANT_CFG=True STABLE_LOG=True

=== FINAL GATE: PASS ===
```

`vmlinux exact = 2786` 就是「2,786/2,786 stock vmlinux CRC 精确匹配、0 漂移」这句话的
出处：`required_crcs.txt` 中所有能在 `vmlinux` 侧对上的符号（2,786 个）**全部** CRC 相等，
`MISMATCHED = 0`。另外 1,019 个是模块间依赖，160 个因模块树不完整而未解析（见上）。

## 5. 打包 boot：`repack-boot.sh`

```bash
./kernel/repack-boot.sh \
    --stock boot_b.stock.img \
    --kernel ci-out/noksu-ds/out/Image \
    --out new-boot.img \
    --expect-sha256 721e206940f962c3cb9c04dacd06100943801462251be8da62618ee315f8bb39
```

脚本做的事：

1. `magiskboot unpack` 到临时 workdir；
2. **`rm -f kernel_dtb`** —— 关键一步（见下）；
3. 用新 `Image` 覆盖 `kernel`，可选校验 SHA256；
4. `magiskboot repack`；
5. **回环验证**：把 `new-boot.img` 再 unpack 一次，把 magiskboot 重新切出的
   `kernel` + `kernel_dtb` **拼接**后算 SHA256，必须等于新 `Image` 的 SHA256；
6. 打印 `size` / `sha256` / `kernel sha256` 与后续刷机命令。

实测：用本脚本处理 `stock-boot.img` + `ci-out/noksu-ds/out/Image`，产出的
`new-boot.img` 与已知可用的参考镜像 **SHA256 完全一致**（`b816785a…`）。

### 为什么必须「删 `kernel_dtb` **并且** 整体替换 `kernel`」

GKI 6.18 的 boot 镜像里，kernel 载荷是**一整块**未压缩的 arm64 `Image`
（内核正文 + 追加的 FDT，本机 43731456 B）。`magiskboot unpack` 不会原样保留它，
而是靠 DTB 扫描**启发式地劈成两半**：

```
kernel      = 22482816 B
kernel_dtb  = 21248640 B      # KERNEL_SZ = 两者之和
```

这两半**都是必需的**，劈分点只是 magiskboot 扫描的产物，不是真实边界。
正因为如此，有两条各自独立的「刷完就 bootloop」路径：

| 错误做法 | 结果 |
|---|---|
| `rm kernel_dtb`，但 repack 时用的还是**原来的** `kernel` | `KERNEL_SZ` 塌成 22482816，`Image` 被**截断** → bootloop |
| 把新 `Image` 写进 `kernel`，但**保留** `kernel_dtb` | `KERNEL_SZ` 变成 43731456 + 21248640，载荷**重复** → 损坏 |

**唯一正确的组合是两者都做**：删掉 `kernel_dtb`，同时把完整 `Image` 作为
`kernel` 装进去。magiskboot 之后会自己重新劈分新 `Image`，`KERNEL_SZ` 随之正确。

因为劈分是无损的，repack 之后必须成立的不变量是：

```
sha256(cat kernel kernel_dtb) == sha256(Image)
```

脚本正是校验这一条才允许输出镜像 —— 只比 `kernel` 会误判（那只是一段碎片），
只比大小会漏掉内容损坏。

上表的两种错误组合都已实测复现：截断路径的拼接 SHA256 是 `b5b58f0b…`，
与正确结果 `721e2069…` 不同，脚本会直接拒绝输出。

## 6. 刷机与回滚

```bash
# 0) 先备份 boot_b（必做，且确认备份可读）
adb shell su -c 'dd if=/dev/block/by-name/boot_b of=/sdcard/boot_b.stock.img'
adb pull /sdcard/boot_b.stock.img

# 1) 刷入
adb reboot bootloader
fastboot flash boot_b new-boot.img
fastboot reboot

# 2) 回滚（任何异常）
fastboot flash boot_b boot_b.stock.img
fastboot reboot
```

> `boot_a` 保持原样不动 —— 这是最后的安全网。KernelSU LKM 的 `init_boot`
> 也完全不碰：本次只换 `boot` 分区里的 kernel，ramdisk 与 KSU 修补都在 `init_boot`。

## 7. 实测结论（`noksu-ds`）

| 项 | 结果 |
|---|---|
| stock `vmlinux` CRC 精确匹配 | **2,786 / 2,786**（0 drift） |
| C 符号 CRC 变化 | **0** |
| `task_struct` / `module` | 4736 / 1664 |
| `VA_BITS` | 39 |
| `droidspaces check` | 10/10 `[MUST HAVE]` + 13/13 `[OPTIONAL]`（含 `USER_NS`） |
| 厂商模块加载 | 286 个全部干净加载 |
| 现有 KernelSU LKM | 开箱即用（`ksuinit` 走 kallsyms 预绑定，CRC 完全不影响） |

## 8. 已知残余 BTF 残差（与本任务正交）

`ci-out/noksu-ds/out/btf-report.json` 记录 11,669 个类型里 6 个不一致：
`task_struct`（仅 `problems: []`，即**布局一致**，差异在类型 id）、`trace_buffer`、
`fsverity_info`、`getdents_callback64`、`pkvm_*`、`f2fs_sb_info`。这些源自上游
`298abc34` 的 `patches/official-parity/*` 与本任务的 config 增量无交集，
不影响模块加载（模块只依赖 CRC，不依赖 BTF）。
