# Building

## Windows One-Click Build (from GitHub Source ZIP)

1. Download the source archive from GitHub (**Code → Download ZIP**) and extract it anywhere on Windows.
2. Ensure WSL2 Ubuntu is installed (if not, run `wsl --install -d Ubuntu-24.04` in an Administrator PowerShell and reboot once).
3. Double-click **`build.cmd`** in the repo root — or run it with options in PowerShell:
   ```powershell
   .\build.cmd                       # Build xnuloader + kernel + usbcdc (+ bootimg if inputs/ ready)
   .\build.cmd -Target check         # Check WSL2 tools, deps & inputs
   .\build.cmd -Target deps          # Install apt packages & clone pinned upstreams
   .\build.cmd -Target xnuloader     # Build loader.efi & loader-phone.efi only
   .\build.cmd -Target usbcdc        # Build libPkr110UsbCdc.a only
   .\build.cmd -Target kernel        # Build mach.development.bcm2837 only
   .\build.cmd -Target bootimg       # Pack 96 MiB AVB boot image (requires inputs/)
   ```

What `build.cmd` does automatically:
- Syncs the extracted Windows directory into fast WSL Linux ext4 (`<WorkDir>/repo`).
- Strips Windows CRLF (`\r\n` → `\n`) on all `.sh`, `.py`, `.patch`, and `.conf` files so ZIP downloads never fail in bash/`git apply`.
- Auto-detects existing local toolchains/deps caches (or honors overrides in `pkr110-build.conf`, copied from `pkr110-build.conf.example`).
- Compiles `xnuloader` (`loader.efi`, `loader-phone.efi`), `mach.development.bcm2837`, and `libPkr110UsbCdc.a` (relinking the kernel if `libPkr110UsbCdc.a` changes).
- Packs `standalone-payload-pkr110-stage58i.bin` and `boot-ios-pkr110-stage58i.img` automatically if your legally extracted files are present in `inputs/` (see [inputs/README.md](../inputs/README.md)).
- Copies all built artifacts and `SHA256SUMS.txt` back to **`<REPO_ROOT>\out\`**.

> [!NOTE]
> **Zero-cache cold build support:** All open-source host wrappers (`toolchain/host/`) and LinuxKPI Wi-Fi glue (`wifi/lx/`) are bundled directly in this repository — no external `hakios` checkout is required. On a fresh PC, `scripts/wsl/setup_xnu_deps.sh` automatically fetches pinned Apple open-source deps, DriverKit headers (`MacOSX13.3/26.5.sdk`), `iPhoneOS16.5.sdk`, and prebuilt Linux ARM64 Mach-O `cctools`, and `scripts/wsl/mk_ath12k_pkr110.sh` builds `ath12k.o` from Linux `7.0.14` + all 12 QCC2072 `.peach` overlays + FreeBSD `15.1` LinuxKPI.

## Manual WSL2 / Linux Build

```bash
# Optional overrides
cp pkr110-build.conf.example pkr110-build.conf

# Run orchestrator directly in WSL/Linux
bash scripts/wsl/pkr110-build.sh
```

Or invoke individual scripts:
- **XNU 12377 Kernel:** `bash scripts/wsl/build_xnu26_wsl.sh build`
- **Dual-CDC USB Library:** `python3 scripts/wsl/build_usbcdc_pkr110.py`
- **`xnuloader`:** `bash xnuloader/build.sh` (and `EXTRA_CFLAGS="-DDIRECT_PHONE_PLAT" bash xnuloader/build.sh`)
- **Stage 58i Boot Image Packer:** `python3 scripts/wsl/pack_boot_stage58i.py --help`
