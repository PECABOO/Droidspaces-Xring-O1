# 免责声明与风险告知 / Comprehensive Disclaimer & Risk Disclosure

> **请务必在下载、编译、刷写、安装、运行或参考本仓库任何源码、二进制、镜像、补丁、脚本、文档及外部链接之前完整阅读本免责声明。一旦您获取、使用、传播或依赖本仓库任意内容，即视为您已充分知悉全部风险并无条件接受本声明的全部条款；若不同意任何一条，请立即停止使用并删除所有相关文件。**
>
> **Please read this entire Disclaimer carefully before downloading, compiling, flashing, installing, running, or referencing any source code, binary, image, patch, script, documentation, or external link in this repository. Accessing, using, redistributing, or relying on any material herein constitutes your unconditional acceptance of every term below; if you disagree with any part, stop immediately and delete all related files.**

---

## 1. 非官方性质与无关联声明 / Unofficial Status & Non-Affiliation

本项目纯粹为非官方个人及社区技术研究与开源兼容性实验项目，**与小米（Xiaomi）、玄戒（XRING）、ARM、Google、Android、Linux 内核社区、Canonical / Ubuntu、Valve / Steam、KernelSU、Droidspaces、Anland、酷安及任何软硬件厂商、社区平台或第三方作者均无任何官方隶属、合作、授权、赞助、认证或背书关系**。所有涉及的商标、商号、产品及机型名称均归各自合法权利人所有。

This is an unofficial, independent community research project with **no official affiliation, partnership, authorization, sponsorship, certification, or endorsement from Xiaomi, XRING, ARM, Google, Android, the Linux Kernel community, Canonical / Ubuntu, Valve / Steam, KernelSU, Droidspaces, Anland, Coolapk, or any hardware/software vendor, platform, or third-party author**. All trademarks and product names belong to their respective owners.

## 2. 极高风险操作与不可逆损害警示 / Extreme Risks & Irreversible Damage

本仓库描述或涉及的操作包含但不限于：

- 自行编译并**刷写 `boot` / `init_boot` 分区**、解锁 Bootloader；
- 修改内核命名空间与 `task_struct` 布局，或在运行时动态加载第三方内核模块（`.ko` / LKM）、执行 inline hook / kprobe / kCFI 底层适配；
- 使用 **KernelSU、锁 BL 临时 Root / 越狱提权工具**、修改 SELinux 策略或设置 permissive 域；
- 在 Android 上运行高权限容器（含 `noseccomp` / `allow_sandboxing` 等选项）、替换或叠加系统级 GPU 栈（Mesa / PanVK / Panfrost / MaliBridge）。

上述任何操作均可能导致：**设备永久变砖（硬砖/黑砖/触发 AVB 校验失败/无法进入 Fastboot 或 Recovery）、无限重启（Bootloop）、内核崩溃（Kernel Panic / Oops / 冷复位）、加密分区（FBE）密钥失效、个人数据永久丢失且无法恢复、以及异常发热、电池损耗或硬件物理损坏**。即使涉及“防砖 / 预检 / 熔断”机制，也仅为工程尽力而为（best-effort）缓解措施，**绝不构成零风险或不变砖的保证**。

These operations may result in **permanent bricking (hard bricks, AVB failures, inaccessible Fastboot/Recovery), bootloops, kernel panics / Oopses / cold resets, invalidated Android FBE encryption keys, permanent unrecoverable data loss, and abnormal thermals or hardware damage**. Any "antibrick", preflight, or fuse mechanisms are **best-effort mitigations only** and never guarantee zero risk.

## 3. 保修、OTA、DRM 与风控应用影响 / Warranty, OTA, DRM & App Ecosystem Impact

操作可能导致：**厂商官方保修与售后服务作废、无法接收或安装系统 OTA 更新（OTA 失败引发变砖）、TEE / 硬件密钥证明 / Play Integrity / SafetyNet / Widevine L1 降级或失效，以及银行、支付、政务、企业 MDM 或反作弊游戏等风控类应用拒绝运行或账号封禁**。

Operations may **void warranty and service coverage, break OTA updates (or brick upon OTA), degrade or break TEE / Play Integrity / SafetyNet / Widevine L1, and cause banking, payment, government, enterprise MDM, or anti-cheat gaming apps to refuse to run or ban accounts**.

## 4. 第三方链接、提权方案与外部组件免责 / Third-Party Links, Privilege-Escalation Methods & Components

文档或流程中引用、链接或提及的第三方社区帖子（包括但不限于酷安临时 Root 提权方案链接）、第三方 APK（如 Anland 兼容版）、第三方内核、预构建二进制、容器镜像、工具链或开源仓库，均由各自第三方独立发布与维护。**本项目未对其源码、安全性、合法性或持续可用性进行审计或背书**，不对其内容变更、链接失效、恶意篡改，或由此造成的设备损坏、隐私泄露、资金损失及账号风险承担任何责任。

External community posts (including third-party temporary-root guides), third-party APKs, kernels, binaries, toolchains, and repositories are independently maintained by third parties. **This project neither audits nor endorses them** and disclaims all liability for content changes, tampering, link breakage, device damage, privacy leaks, financial loss, or account penalties.

## 5. 安全边界弱化与生产设备使用禁令 / Weakened Security & Production Device Prohibition

开启 Root / 临时 Root、修改 SELinux 策略、启用容器特权选项（如 `noseccomp`）或加载内核模块，均会**显著削弱 Android 原生安全沙箱与隔离防线**。**严禁在主力日常机、唯一通讯设备、存有未备份重要资料、绑定金融资产或涉及工作机密的生产设备上使用本项目。** 动手前请务必自行完成全盘个人数据及原厂 `boot` / `init_boot` 分区的离线备份，并确认自己具备独立救砖能力。

**Do NOT use this project on a primary/daily-driver device, sole communication device, or any device holding unbacked-up personal, financial, or confidential work data.** Always keep complete offline backups and verify your ability to unbrick independently before proceeding.

## 6. 合法合规使用与禁止规避用途 / Lawful Use & No Circumvention

本项目**不包含**任何厂商专有闭源二进制（Mali 闭源驱动、固件、厂商 HAL 等），仅用于合法的个人学习、学术研究与自有设备兼容测试，**严禁用于任何违法违规用途、未授权渗透/提权、攻击他人设备，或规避 DRM、反作弊系统、许可校验与付费机制**。Wine / DXVK / Box64 / FEX / Hangover 等兼容层仅限运行使用者拥有合法授权的软件。使用者须自行遵守所在国家/地区的法律法规及厂商用户协议。

This project ships **no** proprietary vendor binaries and **must NOT** be used for unlawful purposes, unauthorized access/escalation, or circumventing DRM, anti-cheat systems, licensing checks, or payment mechanisms. Compatibility layers are strictly for running software you legally own or are authorized to use.

## 7. 按“现状”提供、全面无担保与责任完全豁免 / "AS IS", No Warranty & Complete Limitation of Liability

在适用法律允许的最大范围内，本仓库全部源码、脚本、补丁、预构建产物、文档、校验值以及作者在 Issues / 讨论区中的任何回复，均严格按**“现状”（AS IS）**及**“现有可用状态”（AS AVAILABLE）**提供，**不附带任何明示、默示或法定担保**（包括但不限于适销性、特定用途适用性、准确性、完整性、安全性、稳定性、持续维护性及不侵权担保）。作者及贡献者无义务提供技术支持、故障修复或救砖协助。

在适用法律允许的最大范围内，无论基于合同、侵权（含过失）、严格责任、产品责任或其他任何法律理论，即便事先已被告知可能发生此类损害，**作者及所有贡献者均不对因使用、修改、误用、无法使用或依赖本仓库任何内容及所引用的第三方链接/工具所导致的任何直接、间接、附带、特殊、惩罚性或后果性损失承担任何法律或经济赔偿责任**（包括但不限于设备维修或更换费用、数据丢失或恢复费用、停机、商业利润损失、账号封禁、人身或财产损害以及任何第三方索赔）。**所有操作风险与法律后果完全由使用者本人独立承担。**

TO THE MAXIMUM EXTENT PERMITTED BY APPLICABLE LAW, ALL CONTENT IN THIS REPOSITORY IS PROVIDED **"AS IS"** AND **"AS AVAILABLE"**, WITHOUT WARRANTY OF ANY KIND, EXPRESS, IMPLIED, OR STATUTORY. IN NO EVENT SHALL THE AUTHORS OR CONTRIBUTORS BE LIABLE UNDER ANY LEGAL THEORY FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, PUNITIVE, OR CONSEQUENTIAL DAMAGES ARISING OUT OF OR IN CONNECTION WITH THE USE, MISUSE, OR INABILITY TO USE THIS REPOSITORY OR ANY REFERENCED THIRD-PARTY LINKS OR TOOLS. **YOU ASSUME 100% OF ALL RISKS AND FULL RESPONSIBILITY FOR YOUR ACTIONS.**

## 8. 知识产权与侵权下架 / Intellectual Property & Takedown

若任何权利人认为本仓库内容或引用链接侵犯其合法权益，请通过本仓库 GitHub Issues 提交明确说明，我们将在核实后第一时间配合删除或调整。

If any rights holder believes that content or external references in this repository infringe their legitimate rights, please contact us via GitHub Issues with clear details, and we will promptly remove or adjust the relevant content upon verification.

---

*最后更新：与双仓 README 同步。 / Last updated: synced with repository READMEs.*
