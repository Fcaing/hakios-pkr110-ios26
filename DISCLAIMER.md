# 免责声明与风险告知 / Disclaimer & Risk Notice

**简体中文** · [English](#english-disclaimer--risk-notice)

> **在执行任何分区、刷写或启动脚本前，请务必完整阅读本声明。**
>
> 在 **一加 Ace 5 Pro（`pkr110` / 高通 SM8750）** 上修改 GPT 分区表、刷写引导分区或运行非官方移植系统（`iOS 26` / `XNU`）具有**不可逆的硬件、数据与法律风险**。下载、编译、修改或运行本仓库中的任何代码或脚本，即表示您已充分理解并自愿承担以下全部后果。

## 风险与后果清单

| 风险类别 | 严重等级 | 可能后果 |
|---|---|---|
| **安卓用户数据损坏风险** | 中-高（正常无损） | 正常流程通过 **TWRP + `f2fs-shrink`（`F2FS_IOC_RESIZE_FS`）** 在线无损缩容 `userdata`，**保留安卓应用、照片与数据、无需格式化**；还原原厂 GPT 同样保留安卓数据。但若中途断电、松线、跳过 F2FS 缩容直接改 GPT 或 TWRP 内核不兼容，仍可能导致数据损坏甚至无法开机，**操作前仍强烈建议提前备份！** |
| **UFS / GPT 损坏（变砖）** | 极高 | 写入 GPT 期间若发生断电、数据线松动、选错设备或命令中断，可能导致手机无法进入安卓、Fastboot 或 Recovery，需通过高通 **EDL 9008** 模式救砖（SM8750 新机型通常需售后或付费授权账号）。 |
| **基带校准 / TEE / DRM 永久损坏** | 高 | 若误操作覆盖或损坏 `persist`、`modemst1`、`modemst2`、`fsg`、`fsc` 或 RPMB，可能导致 IMEI 丢失、无蜂窝信号、Widevine L1 永久降级、指纹/TEE 校验失效或 Wi-Fi/蓝牙地址异常。 |
| **OTA 失效与回锁变砖** | 高 | 解锁 Bootloader 并修改分区表后无法正常接收官方系统 OTA 更新。**切勿在存在 `darwin*` 分区或非原厂 `boot_b` 时强行重新上锁 Bootloader**，否则将直接无法开机。 |
| **失去官方保修** | 高 | 解锁 BL、Root、改动 GPT 分区表或运行第三方操作系统可能导致一加/OPPO 官方保修及延保服务失效。 |
| **运营商 / VoLTE / 紧急呼叫风险** | 高 | 本移植系统为实验性质，**未经过任何电信与安全认证**。通话、VoLTE、短信、漫游及紧急呼叫号码（**110 / 119 / 120 / 911 / 112**）可能随时失效或中断。**严禁将其作为主力机或紧急通讯设备使用。** |
| **电池、发热与硬件损耗** | 中 | 实验性调频、温控与充电驱动在高负载游戏或快充时可能导致异常发热、意外关机、续航下降或加速电池老化。 |
| **账户与隐私安全风险** | 中 | 移植环境缺乏完整 Secure Enclave 与生产级沙盒保护，存在凭证泄露风险。**请勿登录主力银行、支付或高敏感个人账号。** |

## 正式法律免责声明

1. **按“原样”提供（AS IS）：** 本仓库中的所有源码、补丁、脚本、文档及 PDF 说明均按“原样”和“可用状态”提供，作者及贡献者不对适销性、特定用途适用性、稳定性或无缺陷作任何明示或默示保证。
2. **责任限制：** 在适用法律允许的最大范围内，作者、维护者及贡献者不对因使用或无法使用本项目而引起的任何直接、间接、附带、特殊或后果性损失承担责任，包括但不限于设备变砖、数据永久丢失、IMEI/校准损坏、紧急呼叫失败、通信费用、保修失效、硬件损坏或财产损失。
3. **不含任何专有商业固件：** 本仓库**仅包含开源代码、补丁、脚本与文档**，不包含 Apple IPSW、iOS 系统镜像、dyld 缓存、高通/一加闭源固件或个人设备备份数据。使用者应自行合法获取相关文件并遵守所在地区法律法规及软件许可协议。
4. **严格安全准则：** 请始终先备份原厂 GPT 与校准分区（`backup-gpt.cmd`）；优先使用 **`ramboot.cmd`** 进行无损 RAM 启动测试；**永远不要**修改或覆盖原厂 **`boot_a`** 分区。
5. **商标声明：** Apple、iOS、macOS、XNU、APFS、AirPods、Metal 为 Apple Inc. 的商标；OnePlus、ColorOS 为一加科技商标；Qualcomm、Snapdragon、Adreno、QCC2072 为高通公司商标；Android 为 Google LLC 商标。本项目为独立研究项目，与上述任何公司无隶属或背书关系。

---

## English Disclaimer & Risk Notice

> **STOP AND READ CAREFULLY BEFORE RUNNING ANY PARTITIONING, FLASHING, OR BOOT SCRIPT.**
>
> Modifying bootloaders, GPT partition tables, UFS storage, or running an unofficial operating system (`iOS 26` / `XNU`) on a **OnePlus Ace 5 Pro (`pkr110` / SM8750)** carries **irreversible hardware, data, and legal risks**.

- **Android Data Risk (Non-Destructive via TWRP):** The normal `partition-ios.cmd` flow uses **TWRP + `f2fs-shrink` (`F2FS_IOC_RESIZE_FS`)** to shrink F2FS online and **preserves Android apps and data without formatting**; `restore-stock.cmd` also keeps Android data. However, power loss, cable disconnect, or skipping F2FS shrink can still corrupt data — always back up first.
- **UFS / GPT Brick Risk:** Power loss or cable disconnect during GPT writes can brick the device into Qualcomm **EDL 9008** mode.
- **Calibration / TEE / DRM:** Overwriting `persist`, `modemst1`, `modemst2`, `fsg`, `fsc`, or RPMB may permanently damage IMEI, cellular, Widevine L1, or TEE attestation.
- **OTA / Relock Warning:** Never relock the bootloader while `darwin*` partitions or custom `boot_b` exist.
- **Emergency Calls:** Experimental OS — voice, VoLTE, and emergency numbers (**110 / 119 / 120 / 911 / 112**) may fail. Do NOT use as a primary phone.
- **AS IS Warranty Waiver:** Provided **"AS IS"** without warranty of any kind. Authors and contributors accept no liability for bricked devices, data loss, hardware damage, or financial loss.
- **No Proprietary Redistribution:** Contains source code, scripts, patches, and documentation only — no Apple IPSW, dyld caches, or Qualcomm/OnePlus firmware blobs.
