# Architecture

```text
+-----------------------------------------------------------------------+
| OnePlus Ace 5 Pro (pkr110 / SM8750 / 12 GB LPDDR5X)                   |
|                                                                       |
|  ABL (slot b)                                                         |
|    └── Android Boot Image v4 (gzip[BootShim + UEFI FD + XNUP] + DTB)  |
|          └── Mu-Silicium UEFI (pkr110Pkg)                             |
|                └── xnuloader (loader.efi, fastboot fallback)          |
|                      └── XNU 12377.121.6 (mach.development.bcm2837)   |
+-----------------------------------------------------------------------+
        │
        ├── Storage:   Native UFS 4.0 (auto-hibern8) + APFS root/data
        ├── Debug:     DWC3 Dual-CDC USB (COM4 log, COM5 hotd RPC)
        ├── Display:   MiniIOMobileFramebuffer -> DPU QSEED3LITE
        │              1290×2796 @ 120 Hz, 3-slot zero-copy scanout
        ├── Graphics:  Adreno 830 (adreno8 + HFI) -> AnnibaleGPU
        │              -> Turnip Vulkan -> metal2vulkan -> Metal/UI
        ├── Wi-Fi 7:   QCC2072 PCIe/MHI -> ath12k (.peach, etb_lp)
        ├── Bluetooth: QCC2072 SE14 PERI UART @ 3.2 Mbaud -> AnnibaleBT
        ├── Cellular:  MPSS (PAS 4/38) + SMEM GLINK + QRTR + QMI
        │              + IPA v5.5 (PAS 15) -> pdp_ip0..3
        │              + AnnibaleBaseband -> CommCenter
        ├── Audio:     ADSP AudioReach dual speakers + WCD9395 SWire mic
        ├── Media:     Iris VPU H.264/HEVC VideoToolbox (decode/encode)
        ├── Sensors:   Goodix S3910, ALS, BMI26x, QMI_LOC GNSS/GPS
        └── Power:     Dual-cell BQ28Z610 + qcom_battmgr + SCMI cpufreq
```

## Key Design Points

- **Dual-boot safety:** `boot_a` always remains stock Android. Only `boot_b` holds the `xnuloader`+XNU image. During development, images are tested exclusively via RAM-boot (`fastboot boot`).
- **XNUP container:** `mkstandalone.py` packs `loader.efi`, `kernel`, `ramdisk` (APFS root overlay), `rdimage` (`flashboot` recovery image), `cmdline`, `memsize`, and `identity` (`v57`).
- **Baseband bridge:** With `modem=3 bb=1`, the kernel boots MPSS & IPA v5.5, exposes `pdp_ip0..3`, runs QRTR/GLINK, and publishes 22 AppleBaseband/QMUX services for `CommCenter`. In Stage 58i, `annibale_modem.c` and `annibale_qrtr.c` guarantee `QRTR_NEW_SERVER` packets are never silently dropped and automatically re-query missing services (such as `DMS 0x02`).
