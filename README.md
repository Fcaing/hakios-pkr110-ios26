# hakios-pkr110-ios26

OnePlus Ace 5 Pro (**PKR110**, Qualcomm **SM8750** / Snapdragon 8 Elite, **12 GB LPDDR5X**) 移植运行 **iOS 26.6.2 (23G90)** 的完整开源快照（进展至 **Stage 56**），包含全部实测可用的内核驱动、Dual-CDC USB 调试层（`usbcdc`）、驻留引导器（`xnuloader`）、用户态插件与守护服务（`userland`）、构建/测速/热更新脚本与技术文档。

> 本仓库仅包含开源代码、内核驱动、补丁、构建脚本、配置与文档；不包含 Apple 专有系统镜像、IPSW、固件二进制、编译产物或私钥/密码/设备序列号等敏感信息。

## 目录结构

- `kernel/` — XNU 12377.121.6 (`xnu26`) PKR110 自定义驱动与核心子系统源码及补丁：
  - `kernel/bsd/dev/annibale/` — 音频 (`audio` / `mic` / `WCD9395`)、Iris VPU 视频硬解与硬编 (`annibale_iris_enc*.inc`)、前摄 Sony IMX471、Goodix 触控、CPU SCMI 调频、蓝牙 HCI、S3910 UFS、ADSP SSC 传感器、GNSS/GPS (`annibale_gps.c` / `redwood_gps.{c,h}`)、电池充电与 `qcom_battmgr` 遥测
  - `kernel/bsd/dev/adreno8/` — Adreno 830 GPU / GMU / HFI 调频与温控
  - `kernel/bsd/dev/mhi/` — Qualcomm MHI PCIe 传输与固件加载
  - `kernel/bsd/dev/{hakios_fairplay.c,HakiosFairPlayCore.h,redwood_usb_data.c}` — FairPlay 内核支撑与 USB 数据通道
  - `kernel/bsd/miscfs/{apfs,ramfs}/`、`kernel/bsd/kern/`、`kernel/libkern/amfi/`、`kernel/osfmk/{arm64,minicrypto}/`、`kernel/pexpert/` — APFS/ramfs、MiniMAC/沙盒、MiniAMFI、PSCI SMP、ARM64 硬加密、GICv3、`loader_return` 与 `qcom_usb_debug.h`
  - `kernel/iokit/Kernel/` — `AnnibaleGPU`、`AnnibaleBaseband*`、`AnnibaleBT/Battery/NVRAM/SMC/WLAN`、`MiniIOMobileFramebuffer` (120Hz / DPU `QSEED3LITE` / YUV 合成)、`MiniIOSurface`、`MiniM2Scaler`、`MiniAppleARMBacklight`、`MiniAppleKeyStore`
  - `kernel/patches/` — 基于上游 XNU 与 `hackios-xnu-kernel` 的完整差异补丁，以及 `ath12k` QCC2072 `.peach` 补丁源码（12 文件）
- `usbcdc/` — SM8750 DWC3 / PHY 与 Dual-CDC USB Debug 传输层源码（配合 `hotd` 提供高速控制与传输通道）
- `userland/` — 完整用户态组件源码与配置：
  - `hotd.c`、`loggrep.c`、`cpu_top.c`、`pandora_sink.c`、`redwood_metal_primer.mm`、`audio_plugin.c`、`metal_compat.m`、`camcap_compat.m`、`accel26.c`、`openurl.m`、`screen_diag.m`、`set_inject.c`、`set_pref.c`、`trn_air_test.m`
  - `bb_*` / `cell26_service.m` / `ct_diag.*` — 基带与蜂窝服务兼容层
  - `stage34/` — FairPlay / Anisette / App Store 安装与解密辅助（`redwood_anisetted.mm`、`redwood_fpdec.{c,h}`、`pkr_store_ctl.c`、`inject_fp26_pkr110.c`）
  - `stage35/` — 系统守护与增强（`hangwatch_pkr110.c`、`inject_locationd_pkr110.c`、`inject_wallpaper_pkr110.m`）
  - `stage37/` — GNSS / 定位融合守护进程（`redwood_gnssd.c`、`redwood_gnss_ekf.h`、`redwood_sensors.h`）
  - `stage56/` — AirPods 弹窗纯 BLE 回退与 RSSI 距离优化插件（`sharing_ff_compat.c`、`CoreUtils.tbd`）
  - `vt/` & `vt_v2/` — Iris VPU VideoToolbox 硬解与硬编插件及测试工具（`iris_vt_decoder.c`、`iris_vt_encoder.c`、`iris_dec_test.c`、`iris_enc_test.c`、`gles3_smoke.mm`）
  - `tools/` — 吞吐与内存压测工具 `net_bench.c`、磁盘清理审计工具 `var_clean.c`
  - `etc/` — `inject.conf`、`rc`、`rc.jobs`、`metal-primer-ui.list`、`weights.list`、`var.skel` 等运行配置
- `xnuloader/` — UEFI / Android Fastboot 驻留引导器与 `mkstandalone.py` / `mkpayload.py` 打包工具
- `scripts/` —
  - `scripts/wsl/` — `build_xnu26_wsl.sh`、`build_usbcdc_pkr110.py`、`build_boot_ios_stage55.py`、`build_boot_ios_stage56.py`、`build_boot_ios_stage57.py`、相机固件解析与打包脚本
  - `scripts/windows/` — `hot.py`（Dual-CDC 热更新/执行/传输客户端）、`usb_cdc_terminal_v2.py`、`pkr110_cdc_screenshot.py`、`run_wifi_bench.py`、`boot-ios26.ps1`、`install-ipa.ps1`
- `docs/` — 完整移植日志与各阶段调试报告（最新至 [18-Stage57-显示分辨率1290x2796零拷贝与控制通知中心修复.md](docs/18-Stage57-显示分辨率1290x2796零拷贝与控制通知中心修复.md)）

## 当前已实测可用能力（截至 Stage 57）

- **12 GB 内存完整可用**：`hw.memsize=11119099904`（`10.355 GiB`），`net_bench alloc 7500` 实测 `1.73 s` 通过，`/private/var/db/panic.log = 0 B`。
- **Wi-Fi 7（QCC2072）2.4 GHz + 5 GHz（20/40/80/160 MHz 全频宽零 RDDM）**：
  - 修复 `sink:etb_np` 关闭 `0xe1001000` (`WCSS_DBG`) 导致频宽切换 `cause=101` RDDM 的根因，内置默认使用 `amss20.bin` 的 `sink:etb_lp,0x1,0x1000;
sw_pwr_mask:0x35;
`；
  - 实测 `20/40/80/160 MHz` 全频宽稳定连接（`BLOCK ACK 256`、`11ax-he160`、`boot_b` 冷启动 `1.20 Gbps`），TX 峰值 **`824.40 Mbps`**（冷启动 **`822.97 Mbps`** / `102.87 MB/s`），详见 [16-Stage45-55-WiFi7-QCC2072-5GHz-40-80-160MHz完整修复.md](docs/16-Stage45-55-WiFi7-QCC2072-5GHz-40-80-160MHz完整修复.md)。
- **Dual-CDC USB 调试与 `hotd` 高速通道**：支持热更新文件推送/拉取、远程命令执行、`sysctl` 读取、屏幕截图与网络测速。
- **显示、GPU 与媒体（Stage 57）**：`1290×2796`（`artwork-device-subtype=2796`）120 Hz 三槽紧凑零拷贝 DPU 硬件缩放（`zc_slots=3, boot=0`，3/3 `backboardd` 表面零拷贝、无闪烁/无撕裂、无黑边）；竖屏按前摄挖孔中线分屏、横屏左右平分下拉通知/控制中心；第三方 App 底部 Home 条常显；Adreno 830 GPU + Metal Primer、Iris VPU H.264/HEVC 硬解与硬编（VideoToolbox 插件）。详见 [18-Stage57-显示分辨率1290x2796零拷贝与控制通知中心修复.md](docs/18-Stage57-显示分辨率1290x2796零拷贝与控制通知中心修复.md)。
- **蓝牙 3.2 Mbaud A2DP 音频与 AirPods 完整弹窗（Stage 56）**：QCC2072 SE14 PERI UART `3.2 Mbaud` 稳定运行（`ovr=0 rx_lost=0 h4_drop=0 tx_err=0`），A2DP 音频传输实测正常；打通 AirPods 开盖弹窗五层修复链（纯 BLE `SFProximityEstimator` 回退、`mobileassetd` 设备资源加载、`iris_vt_decoder` 拒绝双层 HEVC-with-Alpha、`AVPlayerLayer` 原生桥接并暂停隐藏冗余 `SCNView`、`CFPrefs_GetInt64` 放宽至 `-54/-68 dBm`），约 `10-20 cm` 正常触发，流畅 3D 旋转动画与电量显示实测通过，详见 [17-Stage56-蓝牙3.2Mbaud音频与AirPods弹窗完整修复.md](docs/17-Stage56-蓝牙3.2Mbaud音频与AirPods弹窗完整修复.md)。
- **音频、触控、传感器与外设**：双扬声器外放、WCD9395 SoundWire 麦克风录音、Goodix 触控、环境光自动亮度、BMI26x 加速度计与 `accel26-service`、GNSS/定位融合服务 (`redwood_gnssd`)、前摄 Sony IMX471（52 种格式，`frontcamrot=270`）。
- **基带、充电、应用生态与双系统**：蜂窝基带兼容层、充电图标与 `qcom_battmgr` 24B 遥测、FairPlay/Anisette 与 TrollStore 一键装 IPA、Android (`boot_a`) + iOS (`boot_b`) 安全双启动。

## 一键安装解密后的 IPA 到 iOS 26（Windows PowerShell）

手机进入 iOS 26 桌面并连接 USB 后，可直接使用仓库中的 [install-ipa.ps1](scripts/windows/install-ipa.ps1)（支持 **15 MiB 以上大体积 IPA 自动分块上传**、进度显示与临时文件清理）：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\windows\install-ipa.ps1 "C:\你的软件\App.ipa"
```

## Wi-Fi 吞吐测速示例（Windows PowerShell）

```powershell
python .\scripts\windows\run_wifi_bench.py --host-ip <主机LAN_IP> --serial-port COM5 --net-bench <net_bench路径> --trials 3
```
