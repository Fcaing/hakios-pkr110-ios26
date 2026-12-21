# Optional Device Inputs (for `bootimg` packing)

This repository does **not** redistribute proprietary Apple, Qualcomm, or OnePlus binaries.
To compile `xnuloader` (`loader.efi`, `loader-phone.efi`), `usbcdc` (`libPkr110UsbCdc.a`), and the XNU kernel (`mach.development.bcm2837`), **no files are needed here**.

To additionally pack a flashable 96 MiB AVB boot image (`boot-ios-pkr110-stage58i.img`) via `build.cmd` / `build.cmd -Target bootimg`, place your legally extracted files in this directory:

| File | Description |
|---|---|
| `pkr110.fdt` | OnePlus Ace 5 Pro (`pkr110`) device tree blob |
| `BootShim.bin` | 256-byte ARM64 BootShim binary |
| `uefi_fd.bin` **or** `pkr110-boot-loader.img` | 3 MiB Mu-Silicium UEFI FD (or existing loader boot.img containing it) |
| `root-pkr110.apfs` | APFS root overlay ramdisk |
| `flashboot.apfs` | Recovery ramdisk image |

All binary files placed here are gitignored automatically.
