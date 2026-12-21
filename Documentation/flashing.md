# Flashing & Safe Dual-Boot

> [!CAUTION]
> **NEVER flash, erase, or modify `boot_a` (stock Android) or Android `userdata`.**
> Always test new builds with `ramboot.cmd` (`fastboot boot`) first. Only flash `boot_b` once the image is verified on hardware.

## One-Click Windows Launchers

All three launchers sit in the repository root, auto-locate `fastboot.exe` (or offer to download official Google `platform-tools`), auto-reboot from `xnuloader` fastboot to ABL fastboot when needed, and verify that boot images are exactly **96 MiB (`100,663,296` bytes)**.

| Script | Action | Partition Safety |
|---|---|---|
| **`ramboot.cmd`** | RAM-boot iOS 26 (`fastboot boot`), wait 28 s, passive `COM5` ping | `boot_a` & `boot_b` **untouched** |
| **`flash-bootb.cmd`** | Flash `boot_b`, set active slot `b`, reboot (prompts `YES`) | **`boot_a` never touched** |
| **`switch-android.cmd`** | Set active slot `a`, reboot to stock Android | No flashing performed |

You can **double-click** any launcher (uses `out\boot-ios-pkr110-stage58i.img` by default), **drag-and-drop** any `.img` file onto `ramboot.cmd` / `flash-bootb.cmd`, or run from PowerShell:

```powershell
.\ramboot.cmd -DryRun                               # Preview without touching phone
.\ramboot.cmd -Image out\boot-ios-pkr110-stage58i.img
.\ramboot.cmd -FromAdb                              # Auto 'adb reboot bootloader' first
.\flash-bootb.cmd -Image out\boot-ios-pkr110-stage58i.img
.\switch-android.cmd
```

Pass `-AutoDownloadPlatformTools` to download official Google `platform-tools` automatically into `tools\platform-tools\`.

## Installing Decrypted IPAs

With iOS 26 booted and USB CDC connected (`COM5`):
```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\windows\install-ipa.ps1 "C:\path\to\App.ipa"
```
