# Notice & Upstream Credits

This repository is a source-only community research port of Darwin/XNU 12377 (`xnu26`) for the OnePlus Ace 5 Pro (`pkr110` / Qualcomm SM8750).

## Upstream Projects

- **HakiOS / `hackios-redmi-k90-annibale`** — Core SM8750 XNU bringup, modem/IPA/baseband bridge, `annibale_*` drivers, and userland shims.
- **ios-hyper** (Xiaomi 17 Pro Max port) — GPU buffer spare pre-allocator design (`BoardGPU.cpp`), documentation layout reference, and Metal/display tuning comparisons.
- **nx789j** (RedMagic 10 Pro port) — Comparative SM8750 display/baseband references.
- **Apple XNU** — APSL-2.0 kernel base (modified files & diffs provided; full Apple proprietary OS/userspace not distributed).
- **Mesa Turnip & `metal2vulkan`** — Vulkan/Metal translation layer for Adreno 830.
- **Linux `ath12k` / Project Silicium (Mu-Silicium)** — QCC2072 Wi-Fi 7 driver patches and UEFI board package foundation.

## Licenses

- Individual subcomponents retain their original licenses (see `usbcdc/LICENSE`, `usbcdc/usb/LICENSE.m1n1`, and source file headers).
- Original `pkr110` glue, scripts, and documentation are shared for educational/research use without warranty.

## No Proprietary Redistribution

- No Apple IPSWs, iOS rootfs images, dyld shared caches, or proprietary binaries.
- No Qualcomm/OnePlus baseband, Wi-Fi, Bluetooth, GPU, or DSP firmware binaries (`.mbn`, `.bin`, `.elf`).
- No device-specific serial numbers, keys, tokens, or network credentials.
