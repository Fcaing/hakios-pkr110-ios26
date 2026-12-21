# Building

> [!NOTE]
> Paths in scripts under `scripts/wsl/` use placeholders (`<WORKSPACE_DIR>`, `<USER_HOME>`). Set up your local workspace and export paths accordingly before building.

## Prerequisites

- Ubuntu WSL2 (or Linux x86_64)
- LLVM/Clang 19 (`/usr/lib/llvm-19/bin`)
- `cctools-port` ARM64 Mach-O toolchain (`ld64-957.1`, `libtool`, `strip`, `otool`, `nm`)
- `iPhoneOS16.5.sdk` (XNU build dependencies, `libfirehose_kernel.a`, `libpthread_kext.a`)
- `libPkr110UsbCdc.a` (built via `scripts/wsl/build_usbcdc_pkr110.py`)
- `ath12k.o` (built from Linux `ath12k` with `kernel/patches/ath12k/*.peach`)
- Python 3 (for `mkstandalone.py`, `mkbootimg.py`, `avbtool.py`)
- Device-specific blobs extracted legally from your own device/firmware (never committed to this repo):
  - `pkr110.fdt`
  - `BootShim.bin` and `UEFI FD` (`pkr110Pkg`)
  - Base APFS ramdisk (`root-pkr110-m4-gpu2-*.apfs`) & `flashboot-*.apfs`
  - Userland system binaries / dylibs built against your target SDK

## 1. Build XNU 12377 Kernel

```bash
export XNU_SRC=/path/to/xnu26-pkr110
bash scripts/wsl/build_xnu26_wsl.sh build
# Output: $XNU_SRC/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837
```

## 2. Build `usbcdc` Dual-CDC Library

```bash
python3 scripts/wsl/build_usbcdc_pkr110.py
```

## 3. Build `xnuloader`

```bash
bash xnuloader/build.sh
```

## 4. Pack Standalone XNUP Container & Android Boot Image v4

Use `xnuloader/mkstandalone.py` (with `--no-lz4`, `--identity v57`, `--memsize 340000000`, and the Stage 58i cmdline from [boot-args.md](boot-args.md)), wrap `BootShim.bin + uefi_fd + container` in gzip + `pkr110.fdt`, run `mkbootimg.py --header_version 4`, and attach a 96 MiB AVB hash footer via `avbtool.py`.

See `scripts/wsl/build_boot_ios_stage57.py` as a complete packing template (verify `len(cmdline) < 934` so the loader's 89-byte prefix stays under 1024 bytes, and confirm `boot_image_is_loader -> 1` before booting).
