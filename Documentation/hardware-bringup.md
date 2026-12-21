# 硬件子系统适配总结

## 显示（`MiniIOMobileFramebuffer`）
- 逻辑分辨率 `1290×2796`（`artwork-device-subtype=2796`、`large-format-phone=1`、`display-corner-radius=55`），由高通 DPU `QSEED3LITE` 硬件缩放至物理 `1264×2780` @ 120 Hz。
- 三槽紧凑型零拷贝扫描输出（`dadascan_zc=1`、`zc_slots=3`），`zc reaper` 优先级 92，TE 锁定 VSync 相位调整。
- `userland/etc/preferences/com.apple.libEDR.plist` 锁定 `MinEDRScalingFactorLimit = 1.0`，消除桌面与应用切换时的亮度跳变。

## GPU 与 Metal（`adreno8` / `AnnibaleGPU`）
- 动态提交数组配合 **256-IB 多块拆分提交**，彻底消除拉出控制中心时的 GPU 注销崩溃。
- 缓冲保留池扩容至 **640 MiB / 60 s**，并加入后台备用预分配器（`gSpares`：192 MiB 上限，8 个尺寸档位 × 3 个 BO，`gpu_spare=1`）。
- Stage 58h 遥测（`m2v-dyn-fb=1 tu-autotune=4 fb_beat=0 fb_queue=1`）：**98.6% GMEM**（`3281 / 11798M` vs `185 / 167M`），**`mean=2.30 ms`，`max=15 ms`**，**0 DeviceLost / 0 GPU fault / 0 panic**。

## Wi-Fi 7（`QCC2072` / `ath12k` `.peach`）
- 修复切换频宽时 `sink:etb_np` 关闭 `WCSS_DBG`（`0xe1001000`）导致的 `cause=101` RDDM 崩溃，默认使用 `sink:etb_lp,0x1,0x1000;` 与 `sw_pwr_mask:0x35;`。
- 实测 2.4 GHz 与 5 GHz 全频宽 **20/40/80/160 MHz** 稳定连接（`11ax-he160`，`1.20 Gbps` 握手，TX 峰值 `824.4 Mbps`，零 RDDM）。

## 蓝牙（`QCC2072` SE14 PERI UART）
- 稳定 `3.2 Mbaud` HCI UART（`ovr=0 rx_lost=0 h4_drop=0 tx_err=0`）。
- A2DP 蓝牙音频传输实测正常。
- AirPods 开盖弹窗全链路打通（`userland/stage56/sharing_ff_compat.c` + `iris_vt_decoder` 拦截带 Alpha 的 HEVC + 原生 `AVPlayerLayer` 3D 旋转动画与电量显示 + 放宽 RSSI 阈值 `-54/-68 dBm`）。

## 蜂窝网络（`MPSS` / `IPA v5.5` / `QMI` / `QRTR`）
- 完整实现 MPSS PAS 4/38 启动、IPA v5.5 PAS 15 初始化、SMEM GLINK IPCRTR、`rmtfs` NV 分区、`QMI_IPA` 握手与 `AnnibaleBaseband` 发布 22 个 QMUX 服务供 `CommCenter` 使用。
- **Stage 58i 关键修复（无信号 / `dms=0`）：**
  - 根因：Stage 58h 中 `QMI service 0x02`（DMS）未出现在 `qrtr_servers`（`dms=0(0:0)`、`dms_mode=255`），导致 `CommCenter` 分配 DMS CID 全部失败、`pdp_ip0` 无法拉起。
  - 修复：`annibale_qrtr.c` 将 `qrtr_servers` 从 128 扩至 256，增加表满告警与 `annibale_qrtr_query_node()`（`QRTR_NEW_LOOKUP`）；`annibale_modem.c` 将 `MPSS_RX_PEND_MAX` 从 64 扩至 256，加入 `Z_WAITOK` 回退与 GLINK RX 丢包/重同步日志，并对缺失核心服务进行有界自动重查。
  - 实机 RAM-boot 验证：全部 10 个 QMI 服务上线（`dms=1(0:111)`），`dms_mode=0`，`pdp_ip0` 双栈 IPv4 + IPv6 `UP,RUNNING`，`panic.log = 0 B`。

## 音频、相机、传感器、GPS 与电源
- **音频 / 麦克风：** ADSP AudioReach 双扬声器（已修 120 s 看门狗）与 WCD9395 SoundWire 录音。
- **相机 / 视频：** 前摄 Sony IMX471（52 种格式，`frontcamrot=270`），Iris VPU H.264/HEVC VideoToolbox 硬解与硬编。
- **传感器 / GPS：** 环境光自动亮度、BMI26x 加速度计（`accel26-service`）、`QMI_LOC` + `redwood_gnssd` EKF 融合。
- **电源 / 温控：** 双电芯 BQ28Z610 电量遥测、充电 UI、超大核上限锁定 `3514 MHz`（`CEILING_MHZ_D1`）以抑制 4.09 GHz 瞬时过热。
