# Changelog

## Complete End-to-End Windows Tooling, Illustrated PDF Guide & Disclaimer (Stage 58i)

- **Module A — GPT Backup, `userdata` Shrink & Stock Restore:**
  - Added `scripts/wsl/pkr110_gpt_tool.py` (generic 4 KiB-sector `sda` 256 GB / 512 GB / 1 TB `inspect`, `verify-backup`, `carve` with 32 GiB Android floor, 1 MiB alignment, byte-identical pre-`userdata` assertion, CRC32 sealing & re-parse verification).
  - Added `scripts/windows/partition-pkr110.ps1` and root launchers `backup-gpt.cmd`, `partition-ios.cmd`, `restore-stock.cmd` (strict confirmation phrases `I UNDERSTAND DATA LOSS RISK` and `RESTORE STOCK`, never touches `boot_a`).
- **Module B — IPSW Decrypt/Unpack, Userland Build & APFS Assembly:**
  - Bundled `scripts/wsl/aea-key.py` (RFC 9180 HPKE key unwrap) and `scripts/wsl/mkapfs.py` (pure-Python APFS builder).
  - Added `scripts/wsl/unpack_ipsw_pkr110.sh`, `scripts/windows/unpack-ipsw.ps1`, `unpack-ipsw.cmd` (drag-and-drop, `BuildManifest.plist`, `.aea` decrypt, `7z` extract, optional `-MakeApfs`).
  - Added `scripts/wsl/build_userland_pkr110.sh` (compiles 11/11 core ARM64 iOS binaries & `libmetal_compat.dylib` cleanly with zero failures).
  - Wired `-Target userland` and `-Target ipsw` into `pkr110-build.sh` and `build-pkr110.ps1`.
- **Module C — Phone Firmware/DTB Pull & UEFI/BootShim Auto-Build:**
  - Added read-only `scripts/windows/pull-phone.ps1` and `pull-phone.cmd`.
  - Added `scripts/wsl/build_uefi_pkr110.sh` (builds exact 256 B `BootShim.bin` matching reference byte-for-byte; supports optional `Mu-Silicium` 3 MiB `uefi_fd.bin` build when phone DXE drivers are present).
  - Wired `-Target uefi` into `pkr110-build.sh` and `build-pkr110.ps1`.
- **Risk Matrix, Legal Disclaimer & Illustrated PDF Guide:**
  - Added bilingual `DISCLAIMER.md`, `Documentation/generate_guide_pdf.py`, and rendered `Documentation/PKR110-iOS26-Guide.pdf` (5-page A4 with inline vector SVG diagrams, `Microsoft YaHei` CJK typography).

## Stage 58i+ (Zero-Cache Cold Build & One-Click Flash/RAM-Boot)
- Bundled self-contained `toolchain/host/` wrappers (`iig`, `xnu-clang`, `hostinc/`, `pthread_inc/`, `iig-impl/`) and clean `wifi/lx/` LinuxKPI glue (removed external `/root/hakios` dependency).
- Added `scripts/wsl/setup_xnu_deps.sh` (auto-fetches pinned `AvailabilityVersions`, `libdispatch`, `libpthread`, builds `mig`/`tcsh`/`unifdef`, fetches `MacOSX13.3/26.5.sdk` headers, `iPhoneOS16.5.sdk`, and prebuilt Linux `cctools`) and `scripts/wsl/mk_ath12k_pkr110.sh` (builds `ath12k.o` from Linux `7.0.14` + 12 QCC2072 `.peach` overlays + FreeBSD `15.1` LinuxKPI).
- Added one-click Windows launchers: `ramboot.cmd`, `flash-bootb.cmd`, `switch-android.cmd`, and `scripts/windows/flash-pkr110.ps1` (supports drag-and-drop `.img`, `-DryRun`, `-FromAdb`, `-AutoDownloadPlatformTools`, hard-locked against touching `boot_a`).
- Fixed `pack_boot_stage58i.py` `mkstandalone.py` invocation (drop `-l`, sync `loader-phone.efi` in place).
- Verified end-to-end: ZIP + `inputs/` built `boot-ios-pkr110-stage58i.img` (`100,663,296 B`, `boot_image_is_loader -> 1`), kernel `SHA256=93753eab...cff1` (bit-for-bit identical); `mk_ath12k_pkr110.sh` built `ath12k.o` (`892,792 B`, 4 exports); all 3 flash `.cmd -DryRun` tests passed.

## Stage 58i+ (Windows One-Click ZIP Build)
- Added root **`build.cmd`**, **`scripts/windows/build-pkr110.ps1`**, **`scripts/wsl/pkr110-build.sh`**, and portable **`scripts/wsl/pack_boot_stage58i.py`**.
- Parameterized `scripts/wsl/build_xnu26_wsl.sh` and `scripts/wsl/build_usbcdc_pkr110.py` via environment variables (`pkr110-build.conf.example` + `inputs/README.md`).
- Handles GitHub ZIP extracts (no `.git`, Windows CRLF normalization, `Invoke-Wsl` CRLF stripping, ext4 sync, `SHA256SUMS.txt` export to `out\`).

## Stage 58i (Final Release — Cellular DMS/QRTR Reliability Fix)
- **`bsd/dev/annibale/annibale_qrtr.c`**:
  - Raised `qrtr_servers` table from 128 to 256 entries and added table-full diagnostic logging.
  - Added `annibale_qrtr_query_node()` sending `QRTR_NEW_LOOKUP` to peer control ports.
- **`bsd/dev/annibale/annibale_modem.c`**:
  - Raised `MPSS_RX_PEND_MAX` from 64 to 256 to absorb MPSS boot-time `QRTR_NEW_SERVER` bursts.
  - Fixed silent `kalloc_data(pkt_len, Z_NOWAIT)` drops in `mpss_glink_drain_locked()` with `Z_WAITOK` fallback plus explicit logging on allocation failures, `reasm_drop`, and `tail=head` resyncs (`OPEN`/`INTENT`/`TX_DATA`).
  - Added bounded periodic `QRTR_NEW_LOOKUP` re-queries for any missing core QMI service (including `DMS 0x02`) after GLINK comes up.

## Stage 58e–58h (Display, GPU Memory Pool & Telemetry Tuning)
- **`AnnibaleGPUSubmit.inc` / `AnnibaleGPUMemory.inc` / `AnnibaleGPU.cpp`**:
  - Dynamic command-buffer arrays for large submits (256-IB chunking, eliminating Control Center GPU resprings).
  - Expanded kept GPU buffer pool to 640 MiB / 60 s and added background pre-allocator (`gSpares`, 192 MiB cap, `gpu_spare=1`).
- **`MiniIOMobileFramebuffer.cpp` / `MiniFramebufferFlip.inc` / `MiniFramebufferUserClient.inc`**:
  - Published `/product` `large-format-phone=1` and `display-corner-radius=55` alongside `artwork-device-subtype=2796`.
  - Added TE-based VSync phase-lock slewing and raised `zc reaper` thread priority to 92.
- **`adreno8_hfi.c` / `adreno8_context.c` / `annibale_cpufreq.c`**:
  - Adjusted GPU DVFS tick (`16 ms`), down-hysteresis (`2.5 s`), and max batch tracking.
  - Capped Prime ceiling at ~3.51 GHz (`CEILING_MHZ_D1=3514`) and tuned battery/junction thermal hysteresis.
- **Userland config**:
  - Added `MinEDRScalingFactorLimit = 1.0` (`userland/etc/preferences/com.apple.libEDR.plist`) to eliminate EDR brightness jumps.
  - Restored `m2v-dyn-fb=1`, `tu-autotune=4` (`prefer_gmem`), `fb_beat=0`, `fb_queue=1`, dropping `CA_DISABLE_FILTER_MERGING` / `CA_DISABLE_INLINE_SDFS` (**98.6% GMEM**, `mean=2.30 ms`, `max=15 ms`, 0 DeviceLost).
  - Documented unfixed `metal_compat.m` landscape CC backdrop 90° transpose, transition stutter, and `czrxd` jitter in `Documentation/known-issues.md`.

## Stage 57
- Native `1290×2796` @ 120 Hz 3-slot compact zero-copy DPU `QSEED3LITE` scanout (`zc_slots=3`).
- Portrait front-camera cutout split & landscape left/right split for Notification Center vs Control Center.
- Persistent Home Indicator in third-party apps.

## Stage 56
- QCC2072 SE14 UART Bluetooth at `3.2 Mbaud` (`ovr=0`, `rx_lost=0`, A2DP audio verified).
- Full AirPods lid-open popup chain: BLE `SFProximityEstimator` fallback, `mobileassetd` assets, dual-layer HEVC-with-Alpha rejection in `iris_vt_decoder`, native `AVPlayerLayer` bridge with 3D rotation animation & battery readout, relaxed RSSI thresholds.

## Stage 45–55
- QCC2072 Wi-Fi 7 (`ath12k` `.peach`): fixed `sink:etb_np` killing `WCSS_DBG` (`cause=101` RDDM) by defaulting to `sink:etb_lp`.
- Stable 2.4 GHz & 5 GHz across `20/40/80/160 MHz` (`11ax-he160`, `1.20 Gbps` link, TX peak `824.4 Mbps`).

## Run 30–38
- 12 GB LPDDR5X full bringup, UFS 4.0 native writes + auto-hibern8, Dual-CDC USB `hotd`.
- ADSP 120 s watchdog fix, WCD9395 SoundWire mic, IMX471 front camera (`frontcamrot=270`), Iris VPU HW decode/encode, GNSS/GPS (`redwood_gnssd`), BQ28Z610 charging telemetry, FairPlay/Anisette & `install-ipa.ps1`.
