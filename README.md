# hakios-pkr110-ios26

OnePlus Ace 5 Pro (**PKR110**, Qualcomm **SM8750** / Snapdragon 8 Elite) 移植运行 **iOS 26.6.2 (23G90)** 的内核驱动、驻留引导器（`xnuloader`）、用户态兼容层、编译脚本与一键安装工具源码仓库（进展至 `Stage 55`）。

> 本仓库仅包含开源代码、内核驱动、补丁、构建脚本与文档；不包含 Apple 专有系统镜像、IPSW、固件二进制或私钥/设备序列号等敏感信息。

## 目录结构

- `kernel/` — XNU 12377 (`xnu26`) PKR110 自定义驱动源码与补丁：
  - `kernel/bsd/dev/annibale/` — 音频 (`audio` / `mic` / `WCD9395`)、Iris VPU 视频硬解、前摄 Sony IMX471 驱动、Goodix 触控、CPU SCMI 调频 (`annibale_cpufreq.c`)、蓝牙 HCI、S3910 UFS、ADSP SSC 传感器 (`ambient_light_rear` / `accel` / `proximity`)、电池充电与 `qcom_battmgr` 遥测 (`annibale_battery.c`)
  - `kernel/bsd/dev/adreno8/` — Adreno 830 GPU / GMU / HFI 调频与温控 (`adreno8_hfi.c`)
  - `kernel/bsd/dev/mhi/` — Qualcomm MHI PCIe 传输与固件加载
  - `kernel/iokit/Kernel/` — `AnnibaleGPU`、`MiniIOMobileFramebuffer` (120Hz / DPU `QSEED3LITE` / YUV 合成)、`MiniIOSurface`
  - `kernel/patches/` — 基于上游 XNU 与 `hackios-xnu-kernel` 的完整差异补丁及 `ath12k` 补丁
- `userland/` — 用户态插件与服务源码：
  - `audio_plugin.c` (`AnnibaleAudio.driver` CoreAudio HAL 插件与麦克风/触觉支持)
  - `metal_compat.m` (`libannibale-metal-compat.dylib`，修复 WebKit `setOwnerWithIdentity:` 崩溃)
  - `accel26.c` (`accel26-service` 虚拟 HID 加速度计服务，含启动重试)
  - `openurl.m` (`openurl` URL 启动测试工具)
  - `etc/` (`inject.conf`、`rc`、`rc.jobs`)
- `xnuloader/` — UEFI / Android Fastboot 驻留引导器与 `mkpayload.py` 打包工具
- `scripts/` — WSL 内核编译/打包与相机固件解析脚本 (`scripts/wsl/`)、Windows 一键引导 (`boot-ios26.ps1`) 与一键装 IPA 脚本 (`install-ipa.ps1`)
- `docs/` — 完整移植日志与各阶段调试报告（最新至 [16-Stage45-55-WiFi7-QCC2072-5GHz-40-80-160MHz完整修复.md](docs/16-Stage45-55-WiFi7-QCC2072-5GHz-40-80-160MHz完整修复.md)）

## 当前实测进展（Run31b–Stage 55）

- **可用功能**：
  - 120 Hz 显示与 DPU 缩放（无撕裂）、Goodix 触控、双扬声器外放、WCD9395 麦克风录音、**Wi-Fi 7 (QCC2072) 2.4 GHz + 5 GHz（20/40/80/160 MHz 零 RDDM，TX 峰值 `824.4 Mbps`）**、蓝牙 BLE 扫描（`bluetoothd` / `bluetool` 就绪）、Iris VPU (`H.264/HEVC`) 硬解、Adreno 830 GPU + BO 复用池优化、TrollStore IPA 安装/卸载、优化后的 CPU/GPU 温控。
  - **充电显示与电源遥测（Run31b–Run32）**：iOS 系统正常显示充电图标与 `AC Power`（14W / `4740 mV` / `3000 mA`），`qcom_battmgr` 24B 遥测实时可读（`VBUS`/`ICL`/`CHGR`）。注：一加原厂 100W SuperVOOC 为双电芯加密握手协议，出于电池与温控安全暂不强写快充寄存器。
  - **环境光自动亮度 & 加速度计（Run31b–Run33）**：ADSP SSC `ambient_light_rear`、`accel` (BMI26x 25 Hz)、`proximity` 在 `fastrpc` 分发后自动发现并接入 `input26-service`（ALS 已打开）；`accel26-service` 随 `rc.jobs` 自启并接入 `backboardd`。
  - **前置摄像头 Sony IMX471（Run32–Run33）**：已通过 `SE9 I2C (0x10)` 匹配 `chip_id=0x0471`，`camera_test native`（`2304x1728` RAW10 零错误采集）与 `camera_test stream 2` 连续流均实测通过，AVFoundation 已识别前摄 **52 种格式**。
  - **Wi-Fi 7 40/80/160 MHz 完整修复（Stage 45–55）**：定位并修复 `sink:etb_np` 关闭 `0xe1001000` (`WCSS_DBG`) 导致频宽切换 `cause=101` RDDM 的根因，改为内置默认 `etb_lp` 并补全 `VHT160`/`HE160` 协商；实测 20/40/80/160 MHz 全频宽零 RDDM、`boot_b` 冷启动 160 MHz TX 峰值 **`822.97 Mbps`**（RAM-boot **`824.40 Mbps`**），`hw.memsize=10.355 GiB`（`alloc 7500 MiB` 通过）。详见 [16-Stage45-55-WiFi7-QCC2072-5GHz-40-80-160MHz完整修复.md](docs/16-Stage45-55-WiFi7-QCC2072-5GHz-40-80-160MHz完整修复.md)。
  - **Safari HTML5 视频（Run33）**：单路标准 `<video>`（H.264 + AAC，含静音自动播与点击非静音播）在 Safari 下已实测全程流畅播放至结束。
- **待继续完善**：
  - 后置主摄 `IMX906`（CSIPHY5 3-trio C-PHY）待带起（原生《相机》默认打开后摄会因 0 formats 退出）；
  - 多并发/短视频流切换时 Iris VPU 偶发 `session error type=0x4000003` -> `close retained slot error=5` 卡槽，需完善并发会话恢复；
  - `backboardd` `OrientationDevice` 仍提示缺少方向阈值插件，需进一步完善自动旋转策略。

## 一键安装解密后的 IPA 到 iOS 26（Windows PowerShell）

手机已通过 `xnuloader` 引导进入 iOS 26 桌面并连接 USB 后，可直接使用仓库中的 [install-ipa.ps1](scripts/windows/install-ipa.ps1)（支持 **15 MiB 以上大体积 IPA 自动分块上传**、进度显示与临时文件清理）：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\windows\install-ipa.ps1 "C:\你的软件\App.ipa"
```

若 IPA 小于 15 MiB，也可在已配置 `fastboot` 的 PowerShell 中执行免脚本单行命令（将 `C:\path\App.ipa` 替换为实际路径）：

```powershell
fastboot -s xnuloader oem push; fastboot -s xnuloader stage "C:\App.ipa"; fastboot -s xnuloader oem "sh pull /private/var/tmp/app.ipa"; Start-Sleep 2; fastboot -s xnuloader oem "sh /annibale/bin/trollstorehelper install /private/var/tmp/app.ipa"; Start-Sleep 5; fastboot -s xnuloader oem "sh rm /private/var/tmp/app.ipa"; fastboot -s xnuloader oem log; fastboot -s xnuloader get_staged "$env:TEMP\ipa.log"; Select-String "trollstorehelper:|annsh .* exit" "$env:TEMP\ipa.log" | Select-Object -Last 10
```

## 直接下载实测可用成品（GitHub Release）与一键启动

如需直接在 **OnePlus Ace 5 Pro (PKR110 / SM8750)** 真机运行当前已验证的 iOS 26.6.2，可前往 [Releases](https://github.com/Fcaing/hakios-pkr110-ios26/releases) 下载对应资产并放入同一目录（源码仓库包含最新 `run33` 驱动与用户态代码，Release 当前包含 `v0.30-run30` 基础镜像包）：

- `pkr110-boot-k90loader-v6.img` — 驻留 Fastboot 引导镜像
- `flashboot-k90-v026.apfs` — flashboot APFS 启动盘
- `handoff-pkr110-ios26-m4-audio.bin` — 完整 XNUP 载荷
- `boot-ios26.ps1` — Windows 一键引导脚本
- `install-ipa.ps1` — Windows 一键安装解密 IPA 脚本

手机连上 USB（Android 已开 USB 调试或已进入 Fastboot）后，在下载目录运行：

```powershell
powershell -ExecutionPolicy Bypass -File .\boot-ios26.ps1 -ImageDir .
```
