# hakios-pkr110-ios26

[English](README.md) · **简体中文**

**一加 Ace 5 Pro（`pkr110` / 高通 SM8750 / 12 GB LPDDR5X）移植运行 iOS 26.6.2（23G90 / XNU 12377.121.6）完整源码仓库**

> [!NOTE]
> **维护状态（最终归档版 — Stage 58i）：** 本仓库是 `pkr110` 移植工作的完整开源源码快照与最终归档。包含全部实测可用的内核驱动、UEFI/驻留引导器、用户态插件与守护进程、构建打包脚本以及完整说明文档。未继续修复的遗留问题（游戏移动抖动、横屏控制中心毛玻璃折射异常、竖屏↔横屏打开游戏过渡卡顿）均已如实记录在 [Documentation/known-issues.md](Documentation/known-issues.md)。

> [!IMPORTANT]
> **仅含源码 — 不包含任何专有固件或系统镜像：** 本仓库仅发布开源驱动、补丁、兼容层、脚本、配置与文档，**不包含** Apple IPSW、dyld 缓存、iOS 系统镜像、高通/一加固件二进制、编译产物、私钥或设备序列号等敏感信息。

> [!CAUTION]
> **高危操作与免责声明：** 执行 GPT 缩容、刷写或原厂还原前，请先阅读 [**DISCLAIMER.md**](DISCLAIMER.md) 与图文操作指南 [**Documentation/PKR110-iOS26-Guide.pdf**](Documentation/PKR110-iOS26-Guide.pdf)。分区修改会**永久清除安卓 `userdata`**，不当操作可能导致变砖。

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
| 启动与双系统 | ✅ 正常 | `boot_a` 保留原厂安卓，`boot_b` 启动 iOS 26（支持 `fastboot boot` RAM-boot 测试） |
| CPU SMP 与调频 | ✅ 正常 | 8 核（`cpus=8`）、PSCI idle/CL5、SCMI 调频与电池温控保护 |
| 屏幕显示 | ✅ 正常 | `1290×2796` @ 120 Hz，三槽零拷贝 DPU 缩放，`display-corner-radius=55`，`libEDR` 1.0× |
| 控制中心 / 通知中心 | ⚠️ 部分正常 | 竖屏前摄挖孔中线分屏与底部 Home 条常显正常；**横屏控制中心 Liquid Glass 毛玻璃背景存在 90° 转置采样异常** |
| 触控与按键 | ✅ 正常 | Goodix S3910 多点触控、电源键、音量键 |
| GPU 与 Metal | ⚠️ 部分正常 | Adreno 830 + Turnip + 256-IB 分块提交，**98.6% GMEM**，`mean=2.30 ms`，零 DeviceLost/崩溃；部分游戏（如 `czrxd`）仍有移动抖动 |
| Wi-Fi 7 (QCC2072) | ✅ 正常 | 2.4 GHz & 5 GHz，**20/40/80/160 MHz**（`11ax-he160`，`1.20 Gbps` 握手，TX 峰值 `824.4 Mbps`，`etb_lp` 零 RDDM） |
| 蓝牙 (QCC2072) | ✅ 正常 | 3.2 Mbaud SE14 UART（`ovr=0`），A2DP 音频传输正常，AirPods 开盖弹窗含 3D 旋转动画与电量显示 |
| 蜂窝网络 (5G/LTE) | ✅ 正常 | MPSS + IPA v5.5 + QMI/QRTR（`pdp_ip0`）；Stage 58i 修复 GLINK RX `Z_NOWAIT` 静默丢包并新增缺失服务（如 DMS `0x02`）`QRTR_NEW_LOOKUP` 自动重查恢复 |
| 音频与麦克风 | ✅ 正常 | 双扬声器外放（已修 ADSP 120s 看门狗），WCD9395 SoundWire 录音 |
| 前置摄像头 | ✅ 正常 | Sony IMX471，52 种格式，`frontcamrot=270` |
| 视频硬解 / 硬编 | ✅ 正常 | Iris VPU H.264/HEVC VideoToolbox 插件 |
| 传感器与 GPS | ✅ 正常 | 环境光自动亮度、BMI26x 加速度计（`accel26-service`）、GNSS/GPS（`redwood_gnssd`） |
| 电池与充电 | ✅ 正常 | BQ28Z610 遥测、充电 UI、温控限频 |
| USB Dual-CDC 与 `hotd` | ✅ 正常 | 远程命令执行、文件推拉、`sysctl` 查询、截图与网络测速 |
| App Store / FairPlay / IPA | ✅ 正常 | Anisette/FairPlay 兼容层、TrollStore 辅助、一键脚本 `install-ipa.ps1` |
| 竖屏↔横屏过渡动画 | ⚠️ 部分正常 | 打开横屏游戏时过渡动画存在卡顿/不自然 |
| Face ID / NFC / 双卡 / Apple Intelligence | ❌ 未支持 | 尚未实现 |

## 目录结构

| 路径 | 内容 |
|---|---|
| `Documentation/` | 完整结构化文档（架构、编译、刷写安全、启动参数、硬件适配、已知问题、排障与历史归档 `history/`） |
| `kernel/` | XNU 12377.121.6 `pkr110` 定制驱动、修改文件与补丁（含 `ath12k` QCC2072 `.peach` 补丁） |
| `userland/` | 用户态守护进程、兼容插件（`metal_compat.m`、`bb_compat*`、`stage34/35/37/56`、`vt/vt_v2`）与 `etc/` 配置 |
| `uefi/` | BootShim 与 `pkr110Pkg` UEFI 设备包 |
| `usbcdc/` | SM8750 DWC3 / PHY 与 Dual-CDC USB Debug 源码 |
| `xnuloader/` | 驻留引导器与 `mkstandalone.py` / `mkpayload.py` 打包工具 |
| `scripts/` | WSL 编译打包脚本与 Windows 主机辅助工具（`hot.py`、`install-ipa.ps1`、`run_wifi_bench.py`） |

## 快速开始

- **Windows 下载源码 ZIP 一键构建**：在 GitHub 点击 `Code -> Download ZIP` 解压后，直接双击根目录的 **`build.cmd`**（或在 PowerShell 执行 `.\build.cmd`）。脚本会自动校验 WSL2、转换 CRLF 换行符，一键编译 `xnuloader`（`loader.efi`、`loader-phone.efi`）、`usbcdc`（`libPkr110UsbCdc.a`）与 XNU 12377.121.6 内核（`mach.development.bcm2837`），若 `inputs/` 中放有设备专有文件还会自动打包 96 MiB AVB 启动镜像，产物输出至 `out\` 并附带 `SHA256SUMS.txt`。详见 [Documentation/building.md](Documentation/building.md)。
- **一键 RAM-boot 测试 / 安全刷入 `boot_b`**：双击 **`ramboot.cmd`**（仅 RAM 启动，不改任何分区）、**`flash-bootb.cmd`**（仅刷入 `boot_b`，需输入 `YES` 确认，永不动 `boot_a` 原厂安卓）或 **`switch-android.cmd`**（切回原厂安卓 `a` 槽位）；支持拖放 `.img` 与自动下载官方 `platform-tools`。详见 [Documentation/flashing.md](Documentation/flashing.md)
- **手机固件拉取与 GPT 备份 / 缩容 / 还原原厂**（Root 安卓 · 含多重安全确认）：
  - **`pull-phone.cmd`**：100% 只读拉取 `/sys/firmware/fdt`、当前槽位 `boot/uefi/xbl` 与固件至 `inputs\`（**严禁外传**）
  - **`backup-gpt.cmd`**：100% 只读备份 `sda` 主/备 GPT 与 `persist`/`modemst1`/`modemst2`/`fsg`/`fsc`（附 `SHA256SUMS.txt`）
  - **`partition-ios.cmd`**：缩容 `userdata` 创建 `darwin` / `darwin_var` / `darwin_nvram`（保留 ≥32 GiB 安卓空间，须输入 `I UNDERSTAND DATA LOSS RISK`）
  - **`restore-stock.cmd`**：校验备份后写回原厂 GPT 并引导切回安卓（须输入 `RESTORE STOCK`）
- **IPSW 解密解包 / Userland / UEFI 构建**：
  - **`unpack-ipsw.cmd`**：支持拖放 `.ipsw`，自动解析 `BuildManifest.plist`、解密 `.aea`（`ipsw` / `aea-key.py`）、7z 解包并可选 `-MakeApfs` 调用 `mkapfs.py`
  - **`build.cmd -Target userland`**（编译 11 个核心 ARM64 iOS 工具与 `libmetal_compat.dylib`）、**`-Target uefi`**（编译 256 B `BootShim.bin` 及可选 `uefi_fd.bin`）
- **图文 PDF 指南与免责声明**：[Documentation/PKR110-iOS26-Guide.pdf](Documentation/PKR110-iOS26-Guide.pdf) · [DISCLAIMER.md](DISCLAIMER.md)
- **一键安装解密 IPA**（Windows PowerShell，连接 iOS 26 USB）：
  ```powershell
  powershell -ExecutionPolicy Bypass -File .\scripts\windows\install-ipa.ps1 "C:\你的目录\App.ipa"
  ```

## 致谢与许可

本项目基于 **HakiOS** / **hackios-redmi-k90-annibale**、**ios-hyper**、**nx789j**、**Mesa Turnip**、**metal2vulkan**、**Linux `ath12k`** 与 **Apple XNU 12377** 开发。详细致谢与授权见 [NOTICE.md](NOTICE.md)。
