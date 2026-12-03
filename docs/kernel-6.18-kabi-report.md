# 内核调研报告：jinghu (XRING O1) / GKI 6.18.21 开启 Droidspaces 所需 namespace

> 只读调研。所有远端内容读取自 android.googlesource.com、api.github.com、以及 `<research-cache>/` 下的浅克隆（`droidspaces`、`k618`、`dijun-fork`、`dijun-up`、`ksu`）。设备侧真值取自 `03-device/kernel-config-6.18.21-jinghu.txt` 与 `dijun-fork/config/vmlinux_os4.0.4.btf`（原厂 BTF）。

**一句话结论**：官方 6.12+ kABI 补丁在 `android17-6.18-2026-06` 上**能干净应用**，24 字节空洞刚好容纳 `sysv_sem(8)+sysv_shm(16)`，编译期 `offsetof(se)`/`sizeof(task_struct)` 不变；5 个 CONFIG 里**只有 `CONFIG_SYSVIPC` 会动结构体**，其余 4 个在 6.18 是 ABI 中性的。真正的风险不在 CRC，而在「构建是否带 `KBUILD_GENDWARFKSYMS_STABLE=1`」和「是否内置 KSU」。

---

## 1. Droidspaces 上游现状

【事实】最新 release 为 **v7.2.0**（2026-11-07T12:43:55Z），资产含 `Droidspaces-universal-v7.2.0-cdadb9eb.apk`、`droidspaces-v7.2.0-cdadb9eb.tar.gz`、各架构 deb。来源：`https://api.github.com/repos/ravindu644/Droidspaces-OSS/releases/latest`。

【事实】`Documentation/Kernel-Configuration.md` 对 GKI（5.4+）的完整要求：
- **必须打补丁**（:176-188）：「These are not optional. Without the patch for your kernel version, enabling the IPC options bootloops the device.」（:180）；5.4–6.6 用 `below-kernel-6.12/`，**6.12 and newer 用 `kernel-6.12/`**（:184）。
- **必须开**（:198-215 代码块）：`CONFIG_SYSVIPC=y`、`CONFIG_POSIX_MQUEUE=y`、`CONFIG_IPC_NS=y`、`CONFIG_PID_NS=y`、`CONFIG_DEVTMPFS=y`、`CONFIG_NETFILTER_XT_MATCH_ADDRTYPE=y`。
- **可选但推荐**（:216-244）：`CONFIG_USER_NS=y`、`CONFIG_IP6_NF_NAT=y`、`CONFIG_IP6_NF_TARGET_MASQUERADE=y`、`CONFIG_MACVLAN=y`、`CONFIG_IP_NF_TARGET_REJECT/…`、`CONFIG_IP_SET*`、`CONFIG_TMPFS_POSIX_ACL/XATTR=y`。
- **必须关/不能开**（:246-255、:261-267）：`CONFIG_CFS_BANDWIDTH`、`CONFIG_CGROUP_PIDS` —— 「These two BREAK the kABI and no patch covers them」；并明确禁止关 `CONFIG_MODVERSIONS` 或强载模块（:265）。
- 检查项表在 :288-310（探针式，看运行内核不看 config）。

【事实】`Documentation/resources/kernel-patches/` 全部文件：
```
GKI/below-kernel-6.12/001.GKI-below-6.12-fix_sysvipc_kabi_1_2_3.patch
GKI/below-kernel-6.12/001.GKI-below-6.12-fix_sysvipc_kabi_3_4_5.patch
GKI/below-kernel-6.12/001.GKI-below-6.12-fix_sysvipc_kabi_6_7_8.patch
GKI/below-kernel-6.12/002.5.10_or_lower_use_android_abi_padding_for_posix_mqueue.patch
GKI/kernel-6.12/001.GKI-6.12-or-above-fix_sysvipc_kabi.patch
non-GKI/01.fix_kernel_panic_in_xt_qtaguid.patch
non-GKI/02.fix_restore cgroup file prefix handling .patch
```
【事实】**没有 6.18 专用补丁**：目录只按 `below-kernel-6.12` / `kernel-6.12` 两档切，6.12+ 全部复用同一份 `001.GKI-6.12-or-above-fix_sysvipc_kabi.patch`（33 行，自 2026-04-22 提交 `023013a9` 起未再改动；v7.2.0 tag 与 main 该目录 diff 为空）。

【事实】6.12+ sysvipc kABI 补丁全文（`Documentation/resources/kernel-patches/GKI/kernel-6.12/001.GKI-6.12-or-above-fix_sysvipc_kabi.patch`，1-33 行）：
```diff
diff --git a/include/linux/sched.h b/include/linux/sched.h
index da3984c..9fd9d38 100644
--- a/include/linux/sched.h
+++ b/include/linux/sched.h
@@ -885,6 +885,17 @@ struct task_struct {
 	int				normal_prio;
 	unsigned int			rt_priority;
 
+#ifdef CONFIG_SYSVIPC
+	union {
+		char __kabi_ignored_0;
+		struct sysv_sem			sysvsem;
+	}__attribute__((packed));
+	union {
+		char __kabi_ignored_1;
+		struct sysv_shm			sysvshm;
+	}__attribute__((packed));
+#endif
+
 	struct sched_entity		se;
 	struct sched_rt_entity		rt;
 	struct sched_dl_entity		dl;
@@ -1192,8 +1203,8 @@ struct task_struct {
 	struct nameidata		*nameidata;
 
 #ifdef CONFIG_SYSVIPC
-	struct sysv_sem			sysvsem;
-	struct sysv_shm			sysvshm;
+	// struct sysv_sem			sysvsem;
+	// struct sysv_shm			sysvshm;
 #endif
 #ifdef CONFIG_DETECT_HUNG_TASK
 	unsigned long			last_switch_count;
```

---

## 2. 补丁对 `android17-6.18-2026-06` 的适配性

【事实】目标分支 `include/linux/sched.h`（我自己 `git clone --sparse --branch android17-6.18-2026-06`，HEAD `20722089a2`，`SUBLEVEL=21`，与 dijun CI 用的快照一致）关键行：
- `:897` `unsigned int rt_priority;`
- `:899` `struct sched_entity se;`
- `:1210-1212` `#ifdef CONFIG_SYSVIPC / struct sysv_sem sysvsem; / struct sysv_shm sysvshm; / #endif`
- `:1689-1696` `ANDROID_KABI_RESERVE(1..8);`（8 个 u64，位于 `randomized_struct_fields_end` 之前）
- `:1724` `} __attribute__ ((aligned (64)));`（task_struct 结束）
- `:52` 已 `#include <linux/android_kabi.h>`（补丁无需补 include）

【事实】**补丁无需改写，可直接应用**。`patch -p1 --dry-run` 与 `git apply --check` 双验证：
```
checking file include/linux/sched.h
Hunk #1 succeeded at 896 (offset 11 lines).
Hunk #2 succeeded at 1219 (offset 16 lines).
```
主分支 `android17-6.18`（`sched-android17-6.18.h`，`:892`/`:894`）同样干净（offset 6 / 14）。

【事实】**几何上成立**。原厂 BTF（`dijun-fork/config/vmlinux_os4.0.4.btf`，`bpftool btf dump`）中 `task_struct` size=4736、239 成员：`rt_priority` byte 164、`se` byte 192 → 空洞 **24 字节**；6.18 里 `struct sysv_sem`=8（`include/linux/sem_types.h:7-11`，单指针）、`struct sysv_shm`=16（`include/linux/shm.h:13-15`，`list_head`），合计正好 24。

【事实】我用同构 C 代码（`gcc -O0`）实测三种写法，`offsetof(sysvsem)=168`、`offsetof(sysvshm)=176`、`offsetof(se)=192`、`sizeof` 不变 —— 带 `__attribute__((packed))`、不带 packed、以及 `ANDROID_KABI_IGNORE` 风格三者布局完全一致。

【事实】`packed` 不会触发 `-Werror`：`scripts/Makefile.extrawarn:20` 默认就加 `-Wno-address-of-packed-member`（「Default set of warnings, always enabled」段），即便 `CONFIG_WERROR=y`（设备 config :44）也不报。

【事实】`__kabi_ignored` 前缀只在 `--stable` 下生效：`scripts/gendwarfksyms/dwarf.c:653-664` `is_kabi_ignored()` 首行即 `if (!stable) return false;`，`:672-673` 命中则整成员跳过版本计算。`stable` 来自 `KBUILD_GENDWARFKSYMS_STABLE=1`（`Documentation/kbuild/gendwarfksyms.rst:97-98`）。dijun `ci/build.sh:104` 已显式 `export KBUILD_GENDWARFKSYMS_STABLE=1` —— 这点是成败关键。

【推测】若某条构建链漏了该变量，补丁虽然能应用，但 `__kabi_ignored` 不生效，`task_struct` 的类型串会变，凡是签名里带 `struct task_struct *` 的导出符号（如 `wake_up_process`、`task_active_pid_ns`）CRC 全漂。这解释了 WildKernels 实测「6.18 开 SYSVIPC 让 6,388 个导出符号 CRC 变化」并被其 ABI gate 拒绝的反证。

---

## 3. 逐个 CONFIG 的 ABI 影响评估

方法：在 6.18.21 树上对 5 个符号做全 `include/` + `kernel/ fs/ ipc/ security/ mm/ arch/arm64/include` 的 `#if/#ifdef/#elif` 扫描。

### 3.1 `CONFIG_SYSVIPC` —— **唯一会改布局的项，补丁已覆盖**
【事实】`include/linux/sched.h:1210-1213` 直接往 `task_struct` 里加 8+16 字节 → 必须靠补丁搬进空洞。补丁覆盖。
【事实】其它落点均为函数体或空结构体，不影响布局：`include/linux/sem_types.h:8`（`sysv_sem` 内部字段，空结构体时 C 里 size 仍为 1，但整块被 `sched.h` 的 `#ifdef` 一起裁掉）、`include/linux/shm.h:12`（同上）、`include/linux/sem.h:10`、`include/linux/ipc_namespace.h:86`（只包 extern 声明）、`kernel/kcmp.c:198`、`kernel/nsproxy.c:35`。
【事实】`init/Kconfig:454-467` 的 `SYSVIPC` **没有 `select`**，不会连带打开别的项；`SYSVIPC_COMPAT`（:475-477）`def_bool y depends on COMPAT && SYSVIPC`，设备 `CONFIG_COMPAT=y`，会跟着编 `ipc/compat.o`。

### 3.2 `CONFIG_POSIX_MQUEUE` —— **6.18 已 ABI 中性**
【事实】`init/Kconfig:479-481` 仅 `depends on NET`。全树唯一结构体级 `#ifdef` 是 `include/linux/ipc_namespace.h:92`，但它只包 `extern int mq_init_ns(...)` 声明（:92-129），`struct ipc_namespace` 本体（:31-81）里 `mq_mnt`/`mq_queues_count`/`mq_set` 等字段**无任何 #ifdef 包裹**。
【事实】`include/linux/sched/user.h:15-41` 在 6.18 **已无 `mq_bytes` 字段**（`grep mq_bytes include/` 零命中；配额改走 `inc_rlimit_ucounts(..., UCOUNT_RLIMIT_MSGQUEUE, ...)`，见 `ipc/mqueue.c:377`）。所以官方那份给 5.10 及以下的 `002...posix_mqueue.patch` 在 6.18 上 **2 个 hunk 全部 FAILED**（我实测），且**不需要**——`struct user_struct` 已不需要补丁。
【事实】`enum ucount_type`（`include/linux/user_namespace.h:45-63`）只被 `CONFIG_INOTIFY_USER`/`CONFIG_FANOTIFY` 门控；`UCOUNT_RLIMIT_MSGQUEUE` 在 `enum rlimit_type`（:65-71）里**无条件存在**。设备 `INOTIFY_USER=y`、`FANOTIFY=n`，开 MQUEUE 不改枚举。

### 3.3 `CONFIG_IPC_NS` —— ABI 中性
【事实】`init/Kconfig:1383-1386` `depends on (SYSVIPC || POSIX_MQUEUE)`、`default y`。结构体落点仅 `include/linux/ipc_namespace.h:131` 的 `to_ipc_ns()` inline（结构体本体 :31-81 无门控）。其余是 `kernel/nscommon.c:16`、`kernel/events/core.c:9159`、`kernel/nsproxy.c:285/443/521`、`fs/proc/namespaces.c:22`、`fs/nsfs.c:521`、`ipc/{msg,sem,shm,msgutil}.c` —— 全是函数体/文件级。
【事实】`ipc_namespace` 的 `ns.ops = &ipcns_operations` 是**运行期赋值**（`ipc/msgutil.c:33`、`kernel/user.c:78` 同构），不参与类型串。

### 3.4 `CONFIG_PID_NS` —— ABI 中性
【事实】`init/Kconfig:1405-1411`（`default y`）。`struct pid_namespace`（`include/linux/pid_namespace.h:29-50`）**没有任何 `CONFIG_PID_NS` 门控**——`#ifdef CONFIG_PID_NS` 出现在 `:56`，那是结构体结束后的 inline 函数区。其余落点 `kernel/pid.c:81`、`fs/proc/root.c:114/197`、`fs/pidfs.c:226` 等均为函数体。
【事实】`include/linux/nsproxy.h:32-42` 的 `struct nsproxy` 无门控（8 个指针，size 72 与原厂 BTF 一致）；`include/linux/ns_common.h:100-109` 的 `IS_ENABLED(CONFIG_PID_NS)` 在 `_Generic` 宏里选 `&pidns_operations` 或 `NULL`，只影响数据初始化，不进类型串。

### 3.5 `CONFIG_USER_NS` —— ABI 中性（但有 2 个副作用）
【事实】`init/Kconfig:1391-1403`（`default n`）。`struct user_namespace`（`include/linux/user_namespace.h:77-120`）与 `struct ucounts`（:122-130）的 `#ifdef` 只有 `CONFIG_KEYS`/`PERSISTENT_KEYRINGS`/`SYSCTL`/`BINFMT_MISC`，**与 USER_NS 无关**；`CONFIG_USER_NS` 的 `#ifdef` 在 `:172`，是结构体之后的 inline 区。
【事实】`include/linux/cred.h:139` 的 `struct cred` 里 `user_ns` 字段**无条件存在**；`:370` 的 `#ifdef CONFIG_USER_NS` 只切换 `current_user_ns()` 的实现。`include/linux/uidgid.h:113` 同理：开则 `make_kuid/from_kuid…` 变 extern（定义在 `kernel/user_namespace.c:427-610`，本就 `EXPORT_SYMBOL`），关则 static inline —— 开 USER_NS 后这些符号从 inline 变真符号，属于**新增导出**而非改动，不影响已有 CRC。
【事实】副作用：`kernel/Makefile:91` `obj-$(CONFIG_USER_NS) += user_namespace.o`，`kernel/pid.c:81` 起 `EXPORT_SYMBOL_GPL(init_pid_ns)`、`EXPORT_SYMBOL_GPL(task_active_pid_ns)` 所在文件本就编译；`CONFIG_USER_NS` 会让 `kernel/user_namespace.c` 里的 `make_kuid` 等**新增**导出符号（原厂没有）—— 对厂商模块是超集，无害。

### 3.6 汇总表
| CONFIG | 是否改结构体布局 | 源码位置 | 补丁覆盖 |
|---|---|---|---|
| `SYSVIPC` | **是**（task_struct +24B） | `include/linux/sched.h:1210-1213` | ✅ 官方 6.12+ 补丁 |
| `POSIX_MQUEUE` | 否（6.18 已无 `mq_bytes`） | `ipc_namespace.h:92`（仅声明） | 不需要（旧 002 补丁在 6.18 已失效） |
| `IPC_NS` | 否 | `ipc_namespace.h:131`（inline） | 不需要 |
| `PID_NS` | 否 | `pid_namespace.h:56`（inline 区） | 不需要 |
| `USER_NS` | 否 | `user_namespace.h:172`、`cred.h:370`（inline） | 不需要 |
| `DEVTMPFS` | 否（新 object，**零 EXPORT_SYMBOL**） | `drivers/base/devtmpfs.c`、`include/linux/device.h:1252`（仅声明） | 不需要 |

【事实】其它 Droidspaces 推荐项同样 ABI 中性：`TMPFS_XATTR`/`TMPFS_POSIX_ACL`（`mm/shmem.c` 全是函数体门控；`struct shmem_inode_info.xattrs` 在 `include/linux/shmem_fs.h:38` 无条件存在）、`MACVLAN`（`include/linux/if_macvlan.h:72` 只切 `macvlan_dev_real_dev()` inline）、`IP_SET`（走 `net_generic()` 侧表，`net/netfilter/ipset/ip_set_core.c:36-40`，不动 `struct net`）。

【事实】同类项目做法（子代理核实）：
- `cyanmint/lkm4ctr`：**LKM 模拟**，不是改 config；`AGENTS.md:10` 明说目标是 stock GKI（未开 SYSVIPC）；`docs/en/developer/VENDOR_KERNEL.md:345` 用 per-task 侧表；全仓无 `kabi_ignored`、无 patch 目录。
- `Shikochin/Droidspaces-LKM`：纯 LKM，`src/port618/ORIGIN:7` 明确 `Configuration: PID_NS=n, SYSVIPC=n, POSIX_MQUEUE=n`；`docs/port-status.md:94` 给出理由「CONFIG_SYSVIPC 保持关闭，避免改变宿主 task_struct」。
- `Dere3046/_patchHarmony`：`README.md:5-6`「without … struct layout modifications」，`src/main/ipcns/ipc_shim.c:25-29` 用 `{task_struct *task; void *undo_list; struct list_head shm_clist}` 哈希侧表。
- `ai-luo2006/droidspaces-6.12-pmb110`：6.12.69 专用，无 6.18 验证。
- **`WildKernels/GKI_KernelSU_SUSFS`**：唯一做过逐符号 CRC 对照的，`.github/actions/droidspaces/action.yml:116-122` 实测「6.18 开 SYSVIPC 让 6,388 个导出符号 CRC 变化」→ 把 IPC 三项从 6.18 构建里**跳过**；其侧表替代方案 `action.yml:94` 是 `if: false`（禁用）。
- **`xingguangcuican6666/ABK`**：`build.yml:3429-3433` 把 6.12 补丁直接套 6.18（`6.12|6.18)` 分支），`:3530-3537` 打开 5 个 config；但**全仓无 Module.symvers/CRC 校验**，只是头文件 dry-run。
- SukiSU-Ultra / SukiSU-Nova / ReSukiSU：三仓 grep `CRC|__versions|modversions` 无相关文档。

【事实】**结论：6.18 上「官方 sched.h 补丁 + 开 5 个 config」目前没有任何公开的、带 CRC gate 的通过证据**；技术上可行（补丁干净、几何吻合、`--stable` 机制正确），但缺实证。

---

## 4. dijun-kernel-ci：fork 与上游结构

【事实】目录结构（fork `PECABOO/dijun-kernel-ci` @ `fae58d9` 与上游 `shu0011/dijun-kernel-ci` @ `298abc34` 一致）：
```
.github/workflows/build-kernel.yml
ci/build.sh  ci/fetch-kernel.sh  ci/integrate.sh  ci/integrate_finasu.sh
ci/integrate_extra.py  ci/susfs_upstream.sh   (上游新增 ci/apply_official_features.sh)
config/dijun_defconfig  config/vmlinux_os4.0.4.btf
ak3/anykernel.sh
patches/{susfs_*.c,*.h, susfs-selinux.patch, upstream/...}
tools/{btf_compare.py, manager_identity.py, summary.py}
```

【事实】构建矩阵（`.github/workflows/build-kernel.yml:20-29`）：`ksu_variant: [sukisu, finasu]` —— **两个变体都内置 KSU，没有「不带内置 KSU」的变体**。`sukisu` = SukiSU-Nova built-in（`ci/integrate.sh:31-32` 走官方 `setup.sh`），`finasu` = `LyraVoid/FinaSU` 本体（`ci/integrate_finasu.sh`）。上游 `main` 另加了 `KSU_BRANCH: v3.0.0`（fork 无）。`ci/build.sh:215` 硬编码 `for k in KSU KSU_SUSFS MODULE_SCMVERSION RUST ASHMEM KALLSYMS_ALL; do enable_cfg`。

【事实】**加 CONFIG 的最合适位置**：`ci/build.sh` 的 `enable_cfg` 循环（`:215` 改 `.config`、`:265` 改 `include/config/auto.conf`）——注意必须**两处都改**，因为 `auto.conf` 优先级高于 `.config`（`build.sh:255-263` 注释）。或者更简单：直接改 `config/dijun_defconfig`（fork 现有改动就只在 :480-483 的 VA_BITS 三行）。

【事实】**打额外补丁的最合适位置**：`ci/integrate.sh` 开头、`apply_official_features.sh` 同级（上游 `ci/integrate.sh:24` 就是在这打 parity 补丁，位于 finasu 分流 `:23-27` 之前，两个变体共享）。补丁文件建议放 `patches/` 下新建子目录。

【事实】上游相对 fork 基线 `fa907f55`（= fork `fae58d9` 的父提交）**新增 11 个提交**（`https://api.github.com/repos/shu0011/dijun-kernel-ci/compare/fa907f55...298abc34`，ahead 11 / behind 0）：
```
44954161 fix(susfs): emulate vold 路径改回「只对 umounted app 隐藏」
5cb767d6 fix(susfs): app 数据 sus_path 改用 inode 属主判定
5fd83087 feat(susfs): app 数据 sus_path 改为「除属主外全隐藏」（方案 C）
35e36e18 ci(build): sukisu job 同步官方 Release tag v3.0.0
50ab8ca7 ci(build): Release 包名对齐 - sukisu 加 3.0、finasu 去 native
6d4ea47f fix(susfs): 同步 (dev,nodeid) 属主修复到 main
455f40f2 fix(susfs): 合并178与方案A - 178双路判定 + nodeid兜底
68effe11 susfs: Plan A 按名字隐藏 Android/data|media；SukiSU clone 改为多源重试
26e18083 susfs: main 版本号对齐发布管理器 35000
c5f1c4b3 fix(ci): 版本码改为按提交数现算，不再钉死
298abc34 feat(parity): main 同步原厂 f2fs/scsi/quota/pkvm 对齐补丁   ← 11 文件，+~4700 行
```
其中 `298abc34` 新增 `ci/apply_official_features.sh` + `patches/official-parity/{060-f2fs,075-scsi-fastdiscard,076-btf-parity,077-pkvm}.patch` —— 这组补丁**专门修 BTF/ABI 与原厂不一致**（`README.md` 记录 `F2FS_FS_HYBRID_UFS` 让 `f2fs_sb_info` 4880→5088、`f2fs_mount_info` 376→384，故被剔除），对我们是高价值参考。

【事实】最近一次成功 run：**run #1 / id 44567099920**，`workflow_dispatch`，`head_sha=fae58d9`，2026-11-19：
- 总时长 27m31s（16:31:43Z → 16:59:14Z）
- `build (sukisu)` 27m22s；`build (finasu)` 20m52s（finasu 先完成）
- 产物：`dijun-kernel-sukisu-1`（42,906,715 B）、`dijun-kernel-finasu-1`（42,923,485 B），内含 `out/Image`（43,858,432 B）、`out/config.built`、`out/ak3-*.zip`
- AK3 名：`ak3-xring-o1-6.18-sukisu-susfs2.4-gki553682993.zip` / `ak3-xring-o1-6.18-finasu1.6.4-native-susfs2.4-gki553682993.zip`
- 该 run 的 BTF 对比：sukisu「比较 11648 个类型：不一致 10，缺失 21」、finasu「不一致 7」；差异项是 `pkvm_*`、`trace_buffer`、`getdents_callback64`、`fsverity_info`、`f2fs_sb_info`、`mt_device`/`wacom_hdev_data` —— **`task_struct`/`ipc_namespace`/`user_namespace` 全部一致**。

---

## 5. 风险：内置 KSU + 已修补 init_boot

【事实】KernelSU LKM 的 `ksuinit`（`tiann/KernelSU` `userspace/ksuinit/src/lib.rs`）走的是 **`init_module(2)`（内存版，无 flags 参数）**：`lib.rs:416/430/451`。因此 `MODULE_INIT_IGNORE_VERMAGIC` / `IGNORE_MODVERSIONS` 完全没用上——那两个 flag 只有 `finit_module` 接受（`kernel/module/main.c:3768-3784` 白名单），且前提是 `CONFIG_MODULE_FORCE_LOAD`（`main.c:1082-1092`，设备 `# CONFIG_MODULE_FORCE_LOAD is not set`）。

【事实】它真正的机制是 **kallsyms 预绑定**：`lib.rs:319-342` 收集 `SHN_UNDEF` 符号 → `:358-378` 扫 `/proc/kallsyms` 取地址 → `:344-354` 改写为 `st_shndx=SHN_ABS; st_value=addr`。`simplify_symbols()` 对 `SHN_ABS` 是「Don't need to do anything」（`main.c:1574-1578`），**根本不进 `check_version()`**。

【事实】我下载了官方 `lkm-aarch64-android17-6.18_kernelsu.ko`（v3.3.1，375,328 B）实测：
```
[45] .gnu.linkonce.this_module  size=0x680 (1664)
[47] __versions                size=0     A
[48] __version_ext_crcs        size=0     A
[49] __version_ext_names       size=1     A
vermagic=6.18.32-4k-g47cc22554442-dirty SMP preempt mod_unload modversions aarch64
undefined symbols: 226
```
`__versions` 存在但长度 0 —— 这是构建期强制的（`kernel/tools/check_symbol.c:143-152` 报错「must have size 0」，`kernel/Makefile:20-22` 每次构建都跑）。

【事实】内核侧判定（`kernel/module/version.c`）：
- `:29-42` 扩展 CRC 路径：`remaining=0` → 循环不执行 → `pr_warn_once("no extended symbol version")` → **`return 1`（放行）**
- `:48-68` 普通路径：`versindex != 0`（节存在且 `SHF_ALLOC`，`find_sec` 要求 ALLOC，`main.c:247-248`）→ `num_versions=0` → 循环不执行 → `pr_warn_once("no symbol version for %s")` → **`return 1`（放行）**
- 只有 `versindex == 0`（**完全没有** `__versions` 节）才走 `try_to_force_load()`，那时才需要 `MODULE_FORCE_LOAD`。

【事实】vermagic 只比 flag 段：`same_magic()`（`version.c:97-105`）在 `has_crcs` 为真时 `amagic += strcspn(amagic, " ")` 跳过 UTS_RELEASE 整段；`check_modinfo` 传 `has_crcs = info->index.vers`（`main.c:2628`）。我们的 ko 是 `… SMP preempt mod_unload modversions aarch64`，与自编内核（`CONFIG_SMP=y`、`CONFIG_PREEMPT=y`、`MODULE_UNLOAD=y`、`MODVERSIONS=y`、`arch/arm64/include/asm/vermagic.h` 固定 `"aarch64"`）**逐字相同** → 直接过，连 `replace_module_vermagic` 兜底都用不上。

【事实】**结论：`kernelsu.ko`（LKM）能加载到自编内核，CRC 完全不影响**。即使 UTS_RELEASE 不同也能过（只比 flag 段）。

【事实】真正会因自编而失败的是 `.gnu.linkonce.this_module` 的 `sh_size` 必须**精确等于** `sizeof(struct module)`（`main.c:2135-2139`）。我们的 ko 是 `0x680 = 1664`，与原厂 BTF `STRUCT 'module' size=1664 vlen=73` 完全一致。`struct module` 被 `CONFIG_MODULE_UNLOAD`/`KPROBES`/`TRACEPOINTS`/`TREE_SRCU`/`BPF_EVENTS`/`JUMP_LABEL`/`TRACING`/`DYNAMIC_FTRACE`/`LIVEPATCH`/`KALLSYMS`/`SYSFS`/`DEBUG_INFO_BTF_MODULES`/`ARCH_USES_CFI_TRAPS`/`HAVE_STATIC_CALL_INLINE` 等门控（`include/linux/module.h:367-602`）—— **这 5 个 namespace config 一个都不在其列**，所以不会动 `struct module`。

【事实】内置 KSU + LKM 同时存在：`ksuinit` 先 `has_kernelsu()` 探测（`init.rs:104-113`），命中就打印「KernelSU may be already loaded in kernel, skip!」并**跳过加载**。探测走 `has_kernelsu_v2()`：`reboot(0xDEADBEEF, 0xCAFEBABE, 0, &fd)` + `ioctl(fd, KSU_IOCTL_GET_INFO)`（`lib.rs:475-546`）。内置 KSU 的 supercall 由 `__arm64_sys_reboot` 上的 kprobe 提供，是内核 initcall，早于 initramfs `/init` → 探测必成功。

【推测】只有当 kprobe 注册失败（`supercall.c` 只 `pr_err` 不 abort）或用了旧版 ksuinit 时才会真重复加载；内核侧无单例保护（`module_patient_check_exists` 只查模块链表，内置 KSU 不在链表），会二次初始化、双份 allowlist/sulog。**这是「内置 KSU + 修补 init_boot」组合的主要不确定性**，不是 CRC 问题。

---

## 推荐的内核构建方案

**分支**：`android17-6.18-2026-06`（`repo init -b common-android17-6.18-2026-06`，即 `ci/fetch-kernel.sh:16/32-33` 的路径）。**不要**用 `android17-6.18` 主分支（已漂到 6.18.33+，CRC 与厂商 `__versions` 对不上；`fetch-kernel.sh:4-13` 有实测记录：6.18.32 出现 1 次 `disagrees about version of symbol module_layout`）。

**必须保留的基线设置**（否则厂商 197 个模块全拒载）：
1. `export KBUILD_GENDWARFKSYMS_STABLE=1`（`ci/build.sh:104`）—— **最高优先级**，没有它 `__kabi_ignored` 失效，补丁等于没打。
2. `scripts/setlocalversion` 伪造成 `6.18.21-android17-5-g284297031c53-abogki553682993-4k`（`build.sh:165-170`），`CONFIG_LOCALVERSION="-4k"`、`LOCALVERSION_AUTO=y`、`MODULE_SCMVERSION=y`（`build.sh:141-155`；`:148-151` 记录过教训：关掉 `MODULE_SCMVERSION` 会让 `struct module` 少 64 字节）。
3. 工具链对齐 AOSP `clang-r596125`（`build.sh:64-66`），`CONFIG_RUST=y` + `CONFIG_ASHMEM=y`（`build.sh:215`）。
4. `CONFIG_MODVERSIONS=y` 保持（`build.sh:227-232` 说明关掉会让 `version.o` 不编、`module_layout` 消失 → 所有 ko `Exec format error`）。
5. **`CONFIG_ARM64_VA_BITS=39`**：把 fork 的 `fae58d9`（VA 39→48）**回退**。`KERNEL-48BIT.md` 记录两个 VA=48 变体均 bootloop，且从未验证过 VA=39 的同流水线对照。

**补丁列表**（按顺序，全部 `patch -p1`）：
1. `Droidspaces-OSS@v7.2.0:Documentation/resources/kernel-patches/GKI/kernel-6.12/001.GKI-6.12-or-above-fix_sysvipc_kabi.patch` —— 唯一必需，已验证在 6.18.21 上 hunk#1 @896(+11)、hunk#2 @1219(+16) 干净应用。
2. **不要**打 `002.5.10_or_lower_...posix_mqueue.patch`（6.18 已无 `user_struct.mq_bytes`，两 hunk 全 FAILED）。
3. 建议从上游 `298abc34` cherry-pick `patches/official-parity/*`（尤其 `076-btf-parity.patch`、`077-pkvm-parity.patch`），它们修的是与原厂的 BTF 残差，与本任务正交但能提高 ABI 吻合度。

**config 增量**（改 `config/dijun_defconfig`，或 `ci/build.sh:215` 的 `enable_cfg` 循环，**两处文件都要**：`.config` + `include/config/auto.conf`）：
```diff
@@ 第 51-52 行 @@
-# CONFIG_SYSVIPC is not set
-# CONFIG_POSIX_MQUEUE is not set
+CONFIG_SYSVIPC=y
+CONFIG_POSIX_MQUEUE=y
@@ 第 241-242 行 @@
-# CONFIG_USER_NS is not set
-# CONFIG_PID_NS is not set
+CONFIG_USER_NS=y
+CONFIG_PID_NS=y
+CONFIG_IPC_NS=y
@@ 第 1943 行 @@
-# CONFIG_DEVTMPFS is not set
+CONFIG_DEVTMPFS=y
```
可选（Droidspaces 文档推荐、均 ABI 中性）：`CONFIG_TMPFS_XATTR=y`、`CONFIG_TMPFS_POSIX_ACL=y`、`CONFIG_NETFILTER_XT_MATCH_ADDRTYPE=y`、`CONFIG_MACVLAN=y`、`CONFIG_IP6_NF_NAT=y`、`CONFIG_IP6_NF_TARGET_MASQUERADE=y`。**绝对不要**开 `CONFIG_CFS_BANDWIDTH`/`CONFIG_CGROUP_PIDS`（设备已 `=y`，保持即可；文档 :246-267 明确它们破坏 kABI 且无补丁覆盖）。

**变体选择**：**建议新建第三个变体 `noksu`**（`matrix.ksu_variant: [sukisu, finasu, noksu]`，`ci/build.sh` 的 `case "${KSU_VARIANT}"` 加一支，`integrate.sh` 里跳过 KSU 集成、`enable_cfg` 循环去掉 `KSU`/`KSU_SUSFS`），配合保留现有 LKM 修补 `init_boot`。理由：
- 内置 KSU 与 `ksuinit` 的探测-跳过逻辑虽有，但属未验证路径（`init.rs:104-113` 依赖 kprobe supercall 在 initramfs 前注册成功），一旦失败会双份初始化。
- 纯 `noksu` 内核 + LKM 是「变量最少」的组合，且 `kernelsu.ko` 的加载路径已证明与 CRC 无关（见 §5）。
- 若坚持要内置 root，选 `sukisu`（SukiSU-Nova 官方 built-in 路径），**不要**选 `finasu`（额外注入管理器签名，多一层变量）。

**预计风险点**（按概率排序）：
1. **`KBUILD_GENDWARFKSYMS_STABLE` 漏设** → `__kabi_ignored` 失效 → task_struct 类型串变 → 数千符号 CRC 漂 → bootloop。这是 WildKernels 实测 6,388 符号漂移的最可能解释。**验证手段**：构建后比对 `out/Module.symvers`（CI 已有 `exported_symbols=18187` 输出）与原厂 `__versions`，或至少确认 `KBUILD_GENDWARFKSYMS_STABLE=1` 出现在 build log。
2. **`CONFIG_DEVTMPFS=y` 的连带效应**：`devtmpfs.o` 无任何 `EXPORT_SYMBOL`（我核过 `drivers/base/devtmpfs.c`），但会新增 `devtmpfs` 文件系统类型与 `devtmpfs_mount()` 符号；对厂商模块是超集，理论无害，但原厂 config 是 `is not set`，属「新增能力」而非「恢复能力」——首次刷机建议单独 A/B。
3. **`CONFIG_SYSVIPC` 打开后 `ipc/compat.o`（`SYSVIPC_COMPAT`，`init/Kconfig:475-477`）编译**：`CONFIG_COMPAT=y` 时会编 32 位兼容层，新增一批 syscall 表项，不改结构体。
4. **`CONFIG_USER_NS=y` 让 `make_kuid`/`from_kuid` 等从 inline 变真符号**（`include/linux/uidgid.h:113` vs `kernel/user_namespace.c:427-610`）：纯新增导出，但会改变 `EXPORT_SYMBOL` 表规模，若厂商模块恰好引用同名 inline（不可能，inline 无符号）——实际无风险。
5. **仍缺「VA=39 同流水线对照」的实证**：`KERNEL-48BIT.md` 的三次刷机里，第 1 次用的是**上游 release 的 VA=39 包**（能开机），第 2/3 次是**自编 VA=48**（bootloop）。也就是说「自编内核在这台机器上能否开机」从未被单独验证过。**强烈建议第一个 CI 产物就是「VA=39 + 无 KSU + 无 namespace 改动」的纯对照**，先证明构建链本身可开机，再加 config。

---

只读调研完成，未修改任何项目文件。