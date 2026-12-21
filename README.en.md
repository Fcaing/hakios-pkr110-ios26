# hakios-pkr110-ios26

**English** · [简体中文](README.md)

**iOS 26.6.2 (23G90 / XNU 12377.121.6) port for the OnePlus Ace 5 Pro (`pkr110` / Qualcomm SM8750)**

> [!NOTE]
> **Maintenance Status (Final Release — Stage 58i):** This repository is published as a complete, reproducible source snapshot concluding active bringup on `pkr110`. All working kernel drivers, UEFI/loader glue, userland daemons/shims, build scripts, and documentation are included. Known residual issues (game movement jitter, landscape Control Center backdrop refraction, and portrait↔landscape transition stutter) are honestly documented in [Documentation/known-issues.md](Documentation/known-issues.md).

> [!IMPORTANT]
> **Source Only — No Proprietary Blobs:** This repository contains **only** open-source drivers, patches, shims, scripts, configs, and documentation. It does **not** include Apple IPSWs, dyld shared caches, iOS system images, Qualcomm/OnePlus firmware binaries, compiled binaries, private keys, or device-identifying data.

## Device Target

| Specification | OnePlus Ace 5 Pro (`pkr110`) |
|---|---|
| SoC | Qualcomm Snapdragon 8 Elite (**SM8750**) |
| Memory | 12 GB LPDDR5X (`hw.memsize=11119099904`, `10.355 GiB` usable) |
| Display | 1264×2780 OLED, 120 Hz (`1290×2796` logical / `artwork-device-subtype=2796`, 3-slot zero-copy DPU `QSEED3LITE` scaling) |
| GPU | Adreno 830 (Mesa Turnip Vulkan + `metal2vulkan` + `AnnibaleGPU` / `adreno8`) |
| Wi-Fi / BT | Qualcomm QCC2072 (Wi-Fi 7 2.4/5 GHz 20/40/80/160 MHz via `ath12k` `.peach`; BT 3.2 Mbaud UART) |
| Cellular | SM8750 MPSS 5G/LTE + IPA v5.5 (`modem=3 bb=1`) |
| Storage | UFS 4.0 (native XNU UFS driver with write support & auto-hibern8) |
| Battery / Gauge | Dual-cell BQ28Z610 + `qcom_battmgr` telemetry |
| Audio | Dual speakers (ADSP AudioReach) + WCD9395 SoundWire mic |
| Camera / Video | Front Sony IMX471 + Iris VPU H.264/HEVC HW decode & encode |
| Debug Link | SM8750 DWC3 Dual-CDC USB (`COM4` console log, `COM5` `hotd` RPC) |

## Feature Status

| Subsystem | Status | Notes |
|---|---|---|
| Boot & Dual-Boot | ✅ Working | `boot_a` untouched stock Android, `boot_b` iOS 26 via `xnuloader` (`fastboot boot` RAM-boot supported) |
| CPU SMP & DVFS | ✅ Working | 8 cores (`cpus=8`), PSCI idle/CL5, SCMI frequency scaling, battery thermal throttling |
| Display | ✅ Working | `1290×2796` @ 120 Hz, 3-slot zero-copy DPU scanout, `display-corner-radius=55`, `libEDR` 1.0× |
| Control / Notification Center | ⚠️ Partial | Portrait cutout split & Home Indicator work; **landscape CC Liquid Glass backdrop refraction has a 90° transpose bug** |
| Touch & Buttons | ✅ Working | Goodix S3910 multitouch, power/volume keys |
| GPU & Metal | ⚠️ Partial | Adreno 830 + Turnip + 256-IB chunking, **98.6% GMEM**, `mean=2.30 ms`, 0 DeviceLost/panic; some games (`czrxd`) still exhibit movement jitter |
| Wi-Fi 7 (QCC2072) | ✅ Working | 2.4 GHz & 5 GHz, **20/40/80/160 MHz** (`11ax-he160`, `1.20 Gbps` link, TX up to `824.4 Mbps`, 0 RDDM via `etb_lp`) |
| Bluetooth (QCC2072) | ✅ Working | 3.2 Mbaud SE14 UART (`ovr=0`), A2DP audio, AirPods popup with 3D animation & battery |
| Cellular (5G/LTE) | ✅ Working | MPSS + IPA v5.5 + QMI/QRTR (`pdp_ip0`), Stage 58i adds `Z_WAITOK` GLINK RX & `QRTR_NEW_LOOKUP` auto-recovery for missing DMS (`0x02`) |
| Audio & Mic | ✅ Working | Dual speakers (ADSP watchdog fixed), WCD9395 SoundWire mic recording |
| Front Camera | ✅ Working | Sony IMX471, 52 formats, `frontcamrot=270` |
| Video Decode / Encode | ✅ Working | Iris VPU H.264/HEVC VideoToolbox plugins |
| Sensors & GPS | ✅ Working | ALS auto-brightness, BMI26x accel (`accel26-service`), GNSS/GPS (`redwood_gnssd`) |
| Battery & Charging | ✅ Working | BQ28Z610 telemetry, charging UI, thermal protection |
| USB Dual-CDC & `hotd` | ✅ Working | Remote shell/exec, push/pull, `sysctl`, screenshot, throughput benchmark |
| App Store / FairPlay / IPA | ✅ Working | Anisette/FairPlay shims, TrollStore helper, one-click `install-ipa.ps1` |
| Portrait ↔ Landscape Transitions | ⚠️ Partial | App launch transition animation stutters/lags on rotated surfaces |
| Face ID / NFC / Dual-SIM / Apple Intelligence | ❌ Not Supported | Not implemented |

## Repository Layout

```text
.
├── README.md                    # English overview (this file)
├── README.zh.md                 # Chinese overview
├── CHANGELOG.md                 # Milestone changelog through Stage 58i
├── NOTICE.md                    # Upstream credits, licenses & redistribution policy
├── Documentation/               # Structured technical documentation (ios-hyper style)
│   ├── README.md                # Documentation index
│   ├── architecture.md          # Boot chain, XNU, GPU, display, radio & userland architecture
│   ├── building.md              # Building XNU 12377, usbcdc, xnuloader & boot images
│   ├── flashing.md              # Safe RAM-boot & boot_b flashing workflow (NEVER touch boot_a)
│   ├── boot-args.md             # Recommended Stage 58i cmdline & boot-arg reference
│   ├── hardware-bringup.md      # Per-subsystem technical summary (Display, GPU, Wi-Fi, BT, Modem)
│   ├── known-issues.md          # Honest root-cause notes for unfixed issues
│   ├── troubleshooting.md       # Diagnostics via COM4/COM5, hot.py, sysctl & bb_ctl
│   └── history/                 # Archived chronological bringup notes (Stages 1–57)
├── kernel/                      # XNU 12377.121.6 pkr110 drivers, overrides & patches
│   ├── bsd/dev/annibale/        # Modem, QRTR, IPA, Wi-Fi, BT, audio, mic, Iris, cam, GPS, battery, cpufreq
│   ├── bsd/dev/adreno8/         # Adreno 830 / GMU / HFI DVFS & context handling
│   ├── bsd/dev/mhi/             # Qualcomm MHI PCIe transport
│   ├── iokit/Kernel/            # AnnibaleGPU, AnnibaleBaseband, MiniIOMobileFramebuffer, etc.
│   ├── osfmk/                   # ARM64, PSCI SMP, minicrypto, GICv3
│   └── patches/                 # Diff patches vs upstream XNU & ath12k QCC2072 `.peach` sources
├── userland/                    # Daemons, Metal/UI/baseband/AirPods shims & configs
│   ├── metal_compat.m           # Metal/BackBoard rotation & compatibility shim
│   ├── bb_compat* / cell26_*    # Baseband & CoreTelephony compatibility layer
│   ├── stage34/                 # FairPlay / Anisette / App Store support
│   ├── stage35/                 # hangwatch, locationd & wallpaper hooks
│   ├── stage37/                 # GNSS EKF daemon (`redwood_gnssd`)
│   ├── stage56/                 # AirPods BLE popup fallback & RSSI shim
│   ├── vt/ & vt_v2/             # Iris VPU VideoToolbox HW decode/encode plugins & tests
│   ├── tools/                   # `net_bench`, `var_clean`
│   └── etc/                     # `inject.conf`, `var.skel`, `rc`, `preferences/com.apple.libEDR.plist`
├── uefi/                        # BootShim & pkr110Pkg UEFI board package
├── usbcdc/                      # SM8750 DWC3 / PHY & Dual-CDC USB Debug library
├── xnuloader/                   # Resident UEFI/fastboot payload loader & packers
└── scripts/                     # WSL build/pack scripts & Windows host tools (`hot.py`, `install-ipa.ps1`)
```

> [!CAUTION]
> **Risk Notice & Disclaimer:** Read [**DISCLAIMER.md**](DISCLAIMER.md) and the illustrated guide [**Documentation/PKR110-iOS26-Guide.pdf**](Documentation/PKR110-iOS26-Guide.pdf) before running any partitioning, flashing, or restore scripts. Shrinking or restoring GPT **permanently erases Android `userdata`** and improper writes can brick the device.

## Quick Start

1. **Windows One-Click Build from Source ZIP:** Download the repository ZIP (`Code -> Download ZIP`), extract it, and double-click **`build.cmd`** (or run `.\build.cmd` in PowerShell). It automatically checks WSL2, normalizes CRLF line endings, compiles `xnuloader` (`loader.efi`, `loader-phone.efi`), `usbcdc` (`libPkr110UsbCdc.a`), and the XNU 12377.121.6 kernel (`mach.development.bcm2837`) — and packs the 96 MiB AVB boot image if optional device files are placed in `inputs/`. Outputs land in `out\` with `SHA256SUMS.txt`. See [Documentation/building.md](Documentation/building.md).
2. **One-Click RAM-Boot / Safe `boot_b` Flash:** Double-click **`ramboot.cmd`** (RAM-boot only, `boot_a` & `boot_b` untouched), **`flash-bootb.cmd`** (writes ONLY `boot_b`, requires typing `YES`), or **`switch-android.cmd`** (returns to stock Android slot `a`). Missing `fastboot.exe` can be downloaded automatically from Google. See [Documentation/flashing.md](Documentation/flashing.md).
3. **Install decrypted IPAs** (Windows PowerShell, phone booted to iOS 26 over USB):
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\scripts\windows\install-ipa.ps1 "C:\path\to\App.ipa"
   ```


- **All Windows One-Click Launchers** (Chinese CLI + full guide in [Documentation/PKR110-iOS26-Guide.pdf](Documentation/PKR110-iOS26-Guide.pdf)):
  **`PKR110-iOS26-Tool.exe`** (all-in-one Chinese WinForms 10-step wizard; source in `tools/launcher/`, dynamic opposite-slot `a↔b` flashing & user consent before every step) + standalone **`restore-stock.cmd`** (stock GPT restore).
- **Risk Notice & Disclaimer:** See [DISCLAIMER.md](DISCLAIMER.md).

## Credits & License

Built on top of **HakiOS** / **hackios-redmi-k90-annibale**, **ios-hyper**, **nx789j**, **Mesa Turnip**, **metal2vulkan**, **Linux `ath12k`**, and **Apple XNU 12377**. See [NOTICE.md](NOTICE.md) for full attribution and license terms.
