# Flashing & Safe Dual-Boot

> [!CAUTION]
> **NEVER flash, erase, or modify `boot_a` (stock Android) or Android `userdata`.**
> Always test new builds with `fastboot boot` (RAM-boot) first. Only flash `boot_b` once the image is verified on hardware.

## Safe RAM-Boot Workflow (Recommended for Testing)

1. Boot the device into ABL fastboot mode (`adb reboot bootloader`, or from iOS via `halt_fb` → `xnuloader` → `fastboot reboot-bootloader`).
2. Verify the image SHA-256 and confirm `fastboot devices` lists your device.
3. RAM-boot (leaves both `boot_a` and `boot_b` untouched):
   ```powershell
   fastboot -s <DEVICE_SERIAL> boot boot-ios-pkr110-stage58i.img
   ```
4. Wait **at least 28 seconds** after `fastboot boot` before polling USB CDC `COM5` (`hotd`).

## Persisting to `boot_b`

Only after confirming the RAM-booted build works properly:

```powershell
fastboot -s <DEVICE_SERIAL> flash boot_b boot-ios-pkr110-stage58i.img
fastboot -s <DEVICE_SERIAL> set_active b
fastboot -s <DEVICE_SERIAL> reboot
```

## Returning to Stock Android (`boot_a`)

From ABL fastboot:
```powershell
fastboot -s <DEVICE_SERIAL> set_active a
fastboot -s <DEVICE_SERIAL> reboot
```

## Installing Decrypted IPAs

With iOS 26 booted and USB CDC connected (`COM5`):
```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\windows\install-ipa.ps1 "C:\path\to\App.ipa"
```
