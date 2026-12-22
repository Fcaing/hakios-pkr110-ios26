# hakios-pkr110-ios26

**简体中文** · [English](README.en.md)

**一加 Ace 5 Pro（`pkr110` / 高通 SM8750 / 12 GB LPDDR5X）移植运行 iOS 26.6.2（23G90 / XNU 12377.121.6）完整源码仓库**

> [!NOTE]
> **维护状态（最终归档版 — Stage 58i）：** 本仓库是 `pkr110` 移植工作的完整开源源码快照与最终归档。包含全部实测可用的内核驱动、UEFI/驻留引导器、用户态插件与守护进程、一键构建/解包/备份/缩容/刷写/还原脚本以及完整中文文档。未继续修复的遗留问题（游戏移动抖动、横屏控制中心毛玻璃折射异常、竖屏↔横屏打开游戏过渡卡顿）均已如实记录在 [Documentation/known-issues.md](Documentation/known-issues.md)。

> [!IMPORTANT]
> **零第三方 GitHub 依赖 + 仅含开源组件：** 为防止上游仓库变动导致构建失效，全部构建所需的第三方开源上游依赖（`Mu-Silicium`、`xnu-12377.121.6` 基础树、`iPhoneOS16.5.sdk`、`arm64e-tools`、`apple-auth`、`mbedtls`、`gpu2-v76`、`hackios-k90-v0.2.6` 模板、`mkbootimg`/`avbtool` 与 `TWRP`）均已内置在 **`vendor/`** 目录并标明来源致谢（详见 [NOTICE.md](NOTICE.md)），无需再从他人的 GitHub 仓库下载。本仓库**不包含** Apple IPSW、iOS 系统镜像、高通/一加手机专有固件、私钥或个人序列号。

> [!CAUTION]
> **高危操作与免责声明：** 在执行 GPT 缩容、刷写或原厂还原前，请务必先阅读 [**DISCLAIMER.md**](DISCLAIMER.md) 与图文操作/报错排查指南 [**Documentation/PKR110-iOS26-Guide.pdf**](Documentation/PKR110-iOS26-Guide.pdf)。`partition-ios.cmd` 现已集成 **TWRP + `f2fs-shrink`（`F2FS_IOC_RESIZE_FS`）在线无损缩容**，正常流程**保留安卓应用与数据、无需格式化 `userdata`**；但任何 GPT 写操作仍存在断电/松线变砖风险，操作前请务必备份。

## 目标硬件

| 规格 | 一加 Ace 5 Pro (`pkr110`) |
|---|---|
| 处理器 | 高通骁龙 8 Elite（**SM8750**） |
| 内存 | 12 GB LPDDR5X（`hw.memsize=11119099904`，`10.355 GiB` 可用） |
| 屏幕 | 1264×2780 OLED 120 Hz（逻辑分辨率 `1290×2796` / `artwork-device-subtype=2796`，三槽零拷贝 DPU `QSEED3LITE` 缩放） |
| GPU | Adreno 830（Mesa Turnip Vulkan + `metal2vulkan` + `AnnibaleGPU` / `adreno8`） |
| Wi-Fi / 蓝牙 | 高通 QCC2072（Wi-Fi 7 2.4/5 GHz 20/40/80/160 MHz，`ath12k` `.peach`；蓝牙 3.2 Mbaud UART） |
| 蜂窝基带 | SM8750 MPSS 5G/LTE + IPA v5.5（`modem=3 bb=1`） |
| 存储 | UFS 4.0（原生 XNU UFS 驱动，支持写入与 auto-hibern8） |
| 电池 / 电量计 | 双电芯 BQ28Z610 + `qcom_battmgr` 遥测 |
| 音频 | 双扬声器（ADSP AudioReach）+ WCD9395 SoundWire 麦克风 |
| 相机 / 视频 | 前摄 Sony IMX471 + Iris VPU H.264/HEVC 硬解与硬编 |
| USB 调试 | SM8750 DWC3 Dual-CDC（`COM4` 串口日志，`COM5` `hotd` RPC 通道） |

## 功能状态总览

| 子系统 | 状态 | 说明 |
|---|---|---|
| 启动与双系统 | ✅ 正常 | `boot_a` 保留原厂安卓，`boot_b` 启动 iOS 26（强烈推荐先用 `ramboot.cmd` 内存无损测试） |
| CPU SMP 与调频 | ✅ 正常 | 8 核（`cpus=8`）、PSCI idle/CL5、SCMI 调频与电池温控保护 |
| 屏幕显示 | ✅ 正常 | `1290×2796` @ 120 Hz，三槽零拷贝 DPU 缩放，`display-corner-radius=55`，`libEDR` 1.0× |
| 控制中心 / 通知中心 | ⚠️ 部分正常 | 竖屏前摄挖孔中线分屏与底部 Home 条常显正常；**横屏控制中心 Liquid Glass 毛玻璃背景存在 90° 转置采样异常** |
| 触控与按键 | ✅ 正常 | Goodix S3910 多点触控、电源键、音量键 |
| GPU 与 Metal | ⚠️ 部分正常 | Adreno 830 + Turnip + 256-IB 分块提交，**98.6% GMEM**，`mean=2.30 ms`，零 DeviceLost/崩溃；部分游戏（如 `czrxd`）仍有移动抖动 |
| Wi-Fi 7 (QCC2072) | ✅ 正常 | 2.4 GHz & 5 GHz，**20/40/80/160 MHz**（`11ax-he160`，`1.20 Gbps` 握手，TX 峰值 `824.4 Mbps`，`etb_lp` 零 RDDM） |
| 蓝牙 (QCC2072) | ✅ 正常 | 3.2 Mbaud SE14 UART（`ovr=0`），A2DP 音频传输正常，AirPods 开盖弹窗含 3D 旋转动画与电量显示 |
| 蜂窝网络 (5G/LTE) | ✅ 正常 | MPSS + IPA v5.5 + QMI/QRTR（`pdp_ip0`）；Stage 58i 修复 GLINK RX `Z_NOWAIT` 静默丢包并新增缺失服务（如 DMS `0x02`）`QRTR_NEW_LOOKUP` 自动重查恢复 |
| 音频与麦克风 | ✅ 正常 | 双扬声器外放（已修 ADSP 120s 看门狗），WCD9395 SoundWire 录音 |
| 前置摄像头 | ✅ 正常 | `libannibale-camapp.dylib`（预览层尺寸修复）+ 自动生成 `camera-ov20b-front-mode4.tab` / `camera-ovx8000-wide-mode24.tab` |
| 视频硬解 / 硬编 | ✅ 正常 | Iris VPU H.264/HEVC VideoToolbox 插件 |
| 传感器与 GPS | ✅ 正常 | 环境光自动亮度、BMI26x 加速度计（`accel26-service`）、GNSS/GPS（`redwood_gnssd`） |
| 电池与充电 | ✅ 正常 | BQ28Z610 遥测、充电 UI、温控限频 |
| USB Dual-CDC 与 `hotd` | ✅ 正常 | 远程命令执行、文件推拉、`sysctl` 查询、截图与网络测速 |
| App Store / FairPlay / IPA | ⚠️ 需个人凭证 | 内置端侧 `redwood_anisetted`（`6969+8099 SAP/Mescal`）与 `libannibale-store26.dylib`，支持打开浏览与非 ADP 账号登录；**App Store 直接下载的加密 App（`cryptid=1`）须用仓库内置的 `tools/fairplay/` 工具包提取并导入本人账号 16 字节 FairPlay 凭证后才能直接打开，日常装软件推荐直接用 `install-ipa.ps1` / TrollStore 安装砸壳 IPA** |
| 拨打电话 / 基带服务 | ✅ 正常 | 已纳入并规范化 `com.apple.avconferenced.plist`，与 `CommCenter` / `callservicesd` / `AnnibaleAudio` 协同 |
| 竖屏↔横屏过渡动画 | ⚠️ 部分正常 | 打开横屏游戏时过渡动画存在卡顿/不自然 |
| Face ID / NFC / 双卡 / Apple Intelligence | ❌ 未支持 | 尚未实现 |

## 目录结构

| 路径 | 内容 |
|---|---|
| `Documentation/` | 完整中文文档（架构、编译、刷写安全、启动参数、硬件适配、已知问题、报错排查、历史归档 `history/`）及图文指南 [PKR110-iOS26-Guide.pdf](Documentation/PKR110-iOS26-Guide.pdf) |
| `kernel/` | XNU 12377.121.6 `pkr110` 定制驱动、修改文件与补丁（含 `ath12k` QCC2072 `.peach` 补丁） |
| `userland/` | 用户态守护进程、兼容插件（`metal_compat.m`、`bb_compat*`、`stage34/35/37/56`、`vt/vt_v2`）与 `etc/` 配置 |
| `uefi/` | `BootShim` 汇编源码与 `pkr110Pkg` UEFI 设备包 |
| `usbcdc/` | SM8750 DWC3 / PHY 与 Dual-CDC USB Debug 源码 |
| `xnuloader/` | 驻留引导器与 `mkstandalone.py` / `mkpayload.py` 打包工具 |
| `toolchain/host/` | 开源主机工具包装脚本（无需外部 `hakios` 目录） |
| `wifi/lx/` | LinuxKPI Wi-Fi 7 兼容胶水源码（41 个文件） |
| `scripts/` | WSL 编译/打包/GPT/IPSW/UEFI 脚本与 Windows 一键启动后端及调试工具 |
| `tools/fairplay/` | **FairPlay 一键提取与导入工具包**（Mac 端 `.command` + Windows 端拖入 `.bat`；仅用于提取你本人账号凭证以解锁 App Store 直接下载的加密 App，详见 [tools/fairplay/README.md](tools/fairplay/README.md)） |
| `vendor/` | **已内置的全部第三方开源上游依赖包**（含 `SHA256SUMS.txt` 校验，免从他人 GitHub 下载，来源与协议见 [NOTICE.md](NOTICE.md)） |

## 快速开始（集成图形向导 `.exe` + 独立还原脚本）

在 GitHub 点击 `Code -> Download ZIP` 并解压到不含中文和空格的路径（如 `C:\pkr110-ios26\`），根目录已精简为仅两个入口：

| 根目录入口 | 说明 |
|---|---|
| **`PKR110-iOS26-Tool.exe`** | **全中文 10 步图形向导（开源 C# 源码见 `tools/launcher/`）**：自动检查并征得同意后下载缺失环境（`platform-tools`/WSL2 依赖）→ 识别当前安卓槽位并只读备份 GPT → 联网下载并解密 iOS 26.6.2 (23G90) IPSW → 检索/下载匹配当前安卓版本的 TWRP → 提取手机固件与 FDT → 重启进 Fastboot 临时启动或刷入 TWRP → **TWRP 在线无损缩容 `userdata` 并创建 iOS 分区（保留安卓数据）** → 编译 BootShim/Userland/XNU 12377 与 96 MiB 镜像 → 可选 **RAM-boot** 或刷入**当前安卓系统的对侧槽位（`a↔b` 自动识别，不一定是 B 分区）**。每一步执行前都会弹窗说明操作内容与风险，须用户同意才执行。 |
| **`restore-stock.cmd`** | **独立彻底退出与还原脚本**：校验 `SHA256SUMS.txt` 与 CRC32 后写回原厂主/备 GPT，仅移除 `darwin*` 分区（保留安卓数据无需格式化）。 |

> 重新从源码编译 `.exe`：双击运行 `tools\launcher\build-exe.cmd`（调用 Windows 内置 .NET Framework 4.x `csc.exe`，零额外依赖）。

- **完整保姆级图文指南与报错排查手册**：[Documentation/PKR110-iOS26-Guide.pdf](Documentation/PKR110-iOS26-Guide.pdf)
- **在线文档入口**：[构建说明](Documentation/building.md) · [刷写与分区安全](Documentation/flashing.md) · [报错排查手册](Documentation/troubleshooting.md) · [风险与免责声明](DISCLAIMER.md)
- **一键安装解密 IPA**（连接已进入 iOS 26 的 USB `COM5`）：
  ```powershell
  powershell -ExecutionPolicy Bypass -File .\scripts\windows\install-ipa.ps1 "C:\你的目录\App.ipa"
  ```
- **（可选）解锁 App Store 直接下载应用的自动解密**：参照 [tools/fairplay/README.md](tools/fairplay/README.md) 在 Mac 端提取本人账号的 16 字节 `.cred` 后，拖入 `tools\fairplay\Windows端-一键安装\拖入Mac提取文件夹-一键安装.bat` 即可。

## 致谢与许可

本项目基于 **HakiOS** / **hackios-redmi-k90-annibale**、**ios-hyper**、**nx789j**、**Project-Silicium (Mu-Silicium)**、**Mesa Turnip**、**metal2vulkan**、**Linux `ath12k`** 与 **Apple XNU 12377** 开发。详细致谢与授权见 [NOTICE.md](NOTICE.md)。
