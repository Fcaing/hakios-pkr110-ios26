# Disclaimer & Risk Notice / 免责声明与风险告知

**English** · [简体中文](#简体中文免责声明与风险告知)

> **STOP AND READ CAREFULLY BEFORE RUNNING ANY PARTITIONING, FLASHING, OR BOOT SCRIPT.**
>
> Modifying bootloaders, GPT partition tables, UFS storage, or running an unofficial operating system (`iOS 26` / `XNU`) on a **OnePlus Ace 5 Pro (`pkr110` / SM8750)** carries **irreversible hardware, data, and legal risks**. By downloading, building, modifying, or running any script or source code in this repository, you confirm that you understand and voluntarily accept all risks below.

## Risk & Consequence Matrix

| Risk Category | Severity | Possible Consequences |
|---|---|---|
| **Android `userdata` Loss** | Critical (Certain) | Shrinking `userdata` (`partition-ios.cmd`) or restoring stock GPT (`restore-stock.cmd`) invalidates the existing Android filesystem boundary and requires formatting `userdata`. **100% of photos, chats, app data, and files on the phone will be permanently erased.** |
| **UFS / GPT Corruption (Soft or Hard Brick)** | Critical | Power loss, USB cable disconnect, wrong device selection, or interrupted `dd` during GPT writes can render the device unbootable into Android, Fastboot, or Recovery, requiring Qualcomm **EDL 9008** recovery (often paid/authorized service center only on SM8750). |
| **Loss of TEE / Calibration / DRM** | High | Accidentally overwriting or corrupting `persist`, `modemst1`, `modemst2`, `fsg`, `fsc`, or RPMB can permanently break IMEI/cellular baseband, Widevine L1 DRM, fingerprint/TEE attestation, or Wi-Fi/BT MAC calibration. |
| **OTA & Bootloader Lock Issues** | High | Modified partitions and unlocked bootloader disable official ColorOS/OxygenOS OTA updates. **Never attempt to relock the bootloader** while custom partitions (`boot_b`, `darwin*`) or modified GPT are present. |
| **Warranty Void** | High | Unlocking the bootloader, rooting Android, modifying GPT, or running third-party OS software voids official manufacturer warranty and may void extended care plans. |
| **Emergency Calls / Carrier / VoLTE** | High | This experimental port is **NOT** a certified mobile phone OS. Cellular voice, VoLTE, SMS, roaming, and emergency numbers (**110 / 119 / 120 / 911 / 112**) may fail silently or disconnect unexpectedly. **Do NOT rely on this device as your primary phone or for emergency communications.** |
| **Battery, Thermal & Hardware Wear** | Medium | Experimental SCMI/thermal/charging drivers may cause abnormal heat, accelerated battery degradation, unexpected shutdowns, or higher power draw during gaming or fast charging. |
| **Account & Security Exposure** | Medium | Running unsigned/research iOS userland code without Secure Enclave / full sandbox guarantees exposes stored credentials and tokens to elevated risk. **Do NOT use primary banking, payment, or sensitive personal accounts.** |

## Formal "AS IS" Legal Disclaimer

1. **No Warranty:** This repository and all accompanying scripts, patches, documentation, and PDF guides are provided **"AS IS"** and **"AS AVAILABLE"**, without warranty of any kind, express or implied, including but not limited to merchantability, fitness for a particular purpose, stability, or non-infringement.
2. **Limitation of Liability:** Under no circumstances shall the authors, maintainers, or contributors be liable for any direct, indirect, incidental, special, exemplary, or consequential damages — including but not limited to bricked devices, permanent data loss, loss of IMEI/calibration, missed emergency calls, carrier charges, voided warranties, hardware damage, or financial loss — arising out of the use or inability to use this project.
3. **No Proprietary Software Distributed:** This repository contains **source code, build/automation scripts, patches, and documentation only**. It does **not** include Apple IPSW firmware, iOS system images, dyld caches, Qualcomm/OnePlus proprietary binaries, or device-specific calibration dumps. Users are solely responsible for legally obtaining any required firmware from their own devices or official sources and complying with applicable laws and licenses.
4. **Trademarks:** Apple, iOS, macOS, XNU, APFS, AirPods, and Metal are trademarks of Apple Inc. OnePlus and ColorOS are trademarks of OnePlus Technology (Shenzhen) Co., Ltd. Qualcomm, Snapdragon, Adreno, and QCC2072 are trademarks of Qualcomm Incorporated. Android is a trademark of Google LLC. This project is independent, unofficial, and not affiliated with, endorsed by, or sponsored by any of these companies.

---

# 简体中文：免责声明与风险告知

> **在执行任何分区、刷写或启动脚本前，请务必完整阅读本声明。**
>
> 在 **一加 Ace 5 Pro（`pkr110` / 高通 SM8750）** 上修改 GPT 分区表、刷写引导分区或运行非官方移植系统（`iOS 26` / `XNU`）具有**不可逆的硬件、数据与法律风险**。下载、编译、修改或运行本仓库中的任何代码或脚本，即表示您已充分理解并自愿承担以下全部后果。

## 风险与后果清单

| 风险类别 | 严重等级 | 可能后果 |
|---|---|---|
| **安卓用户数据永久丢失** | 极高（必然发生） | 执行 `userdata` 缩容（`partition-ios.cmd`）或恢复原厂 GPT（`restore-stock.cmd`）会破坏现有安卓文件系统边界，必须格式化 `userdata`。**手机上的照片、聊天记录、应用与所有本地文件将被 100% 永久清除。** |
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
