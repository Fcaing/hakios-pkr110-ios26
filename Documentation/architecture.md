# 系统架构说明

```text
+-----------------------------------------------------------------------+
| 一加 Ace 5 Pro (pkr110 / 高通 SM8750 / 12 GB LPDDR5X)                 |
|                                                                       |
|  ABL (Slot B 启动槽位；Slot A 永久保留原厂安卓)                        |
|    └── Android Boot Image v4 (gzip[BootShim + UEFI FD + XNUP] + DTB)  |
|          └── Mu-Silicium UEFI (pkr110Pkg)                             |
|                └── xnuloader (loader.efi, 支持 fastboot 回退)         |
|                      └── XNU 12377.121.6 (mach.development.bcm2837)   |
+-----------------------------------------------------------------------+
        │
        ├── 存储子系统: 原生 UFS 4.0 (auto-hibern8) + APFS 系统/数据卷
        ├── 调试通道:   DWC3 Dual-CDC USB (COM4 串口日志, COM5 hotd RPC)
        ├── 显示管线:   MiniIOMobileFramebuffer -> DPU QSEED3LITE
        │              逻辑 1290×2796 @ 120 Hz，三槽零拷贝扫描输出
        ├── 图形/Metal: Adreno 830 (adreno8 + HFI) -> AnnibaleGPU
        │              -> Turnip Vulkan -> metal2vulkan -> Metal/UI
        ├── Wi-Fi 7:   QCC2072 PCIe/MHI -> ath12k (.peach, etb_lp)
        ├── 蓝牙:       QCC2072 SE14 PERI UART @ 3.2 Mbaud -> AnnibaleBT
        ├── 蜂窝基带:   MPSS (PAS 4/38) + SMEM GLINK + QRTR + QMI
        │              + IPA v5.5 (PAS 15) -> pdp_ip0..3
        │              + AnnibaleBaseband -> CommCenter
        ├── 音频:       ADSP AudioReach 双扬声器 + WCD9395 SWire 麦克风
        ├── 媒体/视频:  Iris VPU H.264/HEVC VideoToolbox (硬解/硬编)
        ├── 传感器:     Goodix S3910 触控、环境光、BMI26x、QMI_LOC GPS
        └── 电源/温控:  双电芯 BQ28Z610 + qcom_battmgr + SCMI 调频
```

## 核心设计要点

- **双系统安全隔离：** `boot_a` 永久保留未经修改的原厂安卓内核；仅 `boot_b` 存放 `xnuloader` + XNU 镜像。开发与测试阶段优先通过 `ramboot.cmd`（`fastboot boot`）内存启动。
- **XNUP 载荷容器：** `mkstandalone.py` 将 `loader.efi`、`kernel`、`ramdisk`（APFS 覆盖层）、`rdimage`（`flashboot` 恢复镜像）、`cmdline`、`memsize` 与 `identity`（`v57`）打包为一个容器，由 `BootShim.bin`（`256 B`）搬运至 `0xf0000000`。
- **蜂窝基带桥接：** 开启 `modem=3 bb=1` 后，内核启动 MPSS 与 IPA v5.5，暴露 `pdp_ip0..3` 并运行 QRTR/GLINK，向 `CommCenter` 发布 22 个 AppleBaseband / QMUX 服务。Stage 58i 在 `annibale_modem.c` 与 `annibale_qrtr.c` 中消除了 `Z_NOWAIT` 静默丢包，并新增针对缺失服务（如 `DMS 0x02`）的自动重查恢复机制。
