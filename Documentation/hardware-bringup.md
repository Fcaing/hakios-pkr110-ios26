# Hardware Bringup Summary

## Display (`MiniIOMobileFramebuffer`)
- Logical resolution `1290×2796` (`artwork-device-subtype=2796`, `large-format-phone=1`, `display-corner-radius=55`), scaled by Qualcomm DPU `QSEED3LITE` to physical `1264×2780` @ 120 Hz.
- 3-slot compact zero-copy scanout (`dadascan_zc=1`, `zc_slots=3`), `zc reaper` priority 92, TE-locked VSync slewing.
- `userland/etc/preferences/com.apple.libEDR.plist` sets `MinEDRScalingFactorLimit = 1.0` to prevent home/app brightness jumps.

## GPU & Metal (`adreno8` / `AnnibaleGPU`)
- Dynamic submit arrays with **256-IB multi-chunking**, eliminating Control Center GPU resprings.
- Expanded buffer keep pool: **640 MiB / 60 s** plus background spare pre-allocator (`gSpares`: 192 MiB cap, 8 size classes × 3 BOs, `gpu_spare=1`).
- Stage 58h telemetry with `m2v-dyn-fb=1 tu-autotune=4 fb_beat=0 fb_queue=1`: **98.6% GMEM** (`3281 / 11798M` vs `185 / 167M`), **`mean=2.30 ms`, `max=15 ms`**, **0 DeviceLost, 0 GPU fault, 0 panic**.

## Wi-Fi 7 (`QCC2072` / `ath12k` `.peach`)
- Fixed `cause=101` RDDM during bandwidth switching caused by `sink:etb_np` powering down `WCSS_DBG` (`0xe1001000`). Defaulted to `sink:etb_lp,0x1,0x1000;` with `sw_pwr_mask:0x35;`.
- Verified 2.4 GHz and 5 GHz across `20/40/80/160 MHz` (`11ax-he160`, `1.20 Gbps` link, TX peak `824.4 Mbps`, 0 RDDM).

## Bluetooth (`QCC2072` SE14 PERI UART)
- Stable `3.2 Mbaud` HCI UART (`ovr=0 rx_lost=0 h4_drop=0 tx_err=0`).
- A2DP audio streaming verified working.
- AirPods lid-open popup fixed end-to-end (`userland/stage56/sharing_ff_compat.c` + `iris_vt_decoder` HEVC-with-Alpha rejection + native `AVPlayerLayer` 3D rotation + relaxed RSSI `-54/-68 dBm`).

## Cellular (`MPSS` / `IPA v5.5` / `QMI` / `QRTR`)
- Full modem PAS 4/38 boot, IPA v5.5 PAS 15 bringup, SMEM GLINK IPCRTR, `rmtfs` NV partitions, `QMI_IPA` handshake, and `AnnibaleBaseband` publishing 22 QMUX services for `CommCenter`.
- **Stage 58i fix (No Service / `dms=0`):**
  - Root cause: On Stage 58h, `QMI service 0x02` (DMS) was missing from `qrtr_servers` (`dms=0(0:0)` in `kern.annibale.modem_qmi_slots`, `dms_mode=255`), causing `CommCenter` to fail every `QMI_CTL_ALLOCATE_CID` for `svc 0x02` and leaving `pdp_ip0` down.
  - Verified on Stage 58i RAM-boot: all 10 QMI services online (`dms=1(0:111)`), `dms_mode=0`, `wds=9 dms=5 nas=21`, `pdp_ip0` `UP,RUNNING` with dual-stack cellular IPv4 + IPv6, `panic.log = 0 B`.
  - Fix: `annibale_qrtr.c` bumped `qrtr_servers` 128→256, logs table-full, and adds `annibale_qrtr_query_node()` (`QRTR_NEW_LOOKUP`). `annibale_modem.c` bumped `MPSS_RX_PEND_MAX` 64→256, adds `Z_WAITOK` fallback + drop/resync logging on GLINK RX (eliminating silent `Z_NOWAIT` packet loss after `RX_DONE_REUSE`), and runs bounded `QRTR_NEW_LOOKUP` retries for any missing core QMI service.

## Audio, Camera, Sensors, GPS & Power
- **Audio/Mic:** ADSP AudioReach dual speakers (120 s watchdog fixed) and WCD9395 SoundWire microphone recording.
- **Camera/Video:** Front Sony IMX471 (52 formats, `frontcamrot=270`), Iris VPU H.264/HEVC VideoToolbox decode & encode.
- **Sensors/GPS:** ALS auto-brightness, BMI26x accel (`accel26-service`), `QMI_LOC` + `redwood_gnssd` EKF fusion.
- **Power/Thermal:** Dual-cell BQ28Z610 telemetry, charging UI, Prime ceiling capped at `3514 MHz` (`CEILING_MHZ_D1`) to avoid 4.09 GHz thermal spikes, junction/battery hysteresis.
