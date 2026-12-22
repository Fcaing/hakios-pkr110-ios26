#!/usr/bin/env python3
"""Idempotent pkr110 Mu-Silicium source patcher and overlay installer.

Applies the minimal verified patches from the working OnePlus Ace 5 Pro (pkr110)
UEFI build tree onto a freshly cloned upstream Project-Silicium/Mu-Silicium:
  1. Copy overlay files (XnuLoader.h / XnuLoader.c).
  2. CpuExceptionHandlerLib.c: skip ASSERT(FALSE)/CpuDeadLoop() on SPMI slave 2
     synchronous external abort (ELR += 4; mRecursiveException = FALSE; return;)
     and guard recursive exception dumping.
  3. ArmGicV3Dxe.c: disable unhandled/spurious GIC interrupt sources instead of
     looping on DEBUG prints.
  4. SiliciumPkg.dsc.inc: PcdDebugPropertyMask 0x2F -> 0x07 (print ASSERT only).
  5. SiliciumPkg.dec: add gSiliciumEntryArgHobGuid.
  6. Sec/AArch64/Helper.S: add SecCleanInvalidateDataCacheAll.
  7. Sec/AArch64/ModuleEntryPoint.S: set SPSel=1, clean+invalidate D-caches,
     save x0 to gSecEntryArg0.
  8. Sec/Sec.c & Sec/Sec.inf: clean+invalidate D-caches, switch stack/FD cache
     ops to WriteBackInvalidateDataCacheRange, emit gSiliciumEntryArgHobGuid HOB.
  9. BootManagerLib/BootManager.c & .inf: call XnuLoaderMain() after
     PostGopSetup() and on PlatformBootManagerUnableToBoot().
"""
from __future__ import annotations

import argparse
import shutil
from pathlib import Path


def read_text_lf(path: Path) -> tuple[str, str]:
    raw = path.read_bytes()
    eol = "\r\n" if b"\r\n" in raw else "\n"
    return raw.decode("utf-8").replace("\r\n", "\n"), eol


def write_text_eol(path: Path, text: str, eol: str) -> None:
    if eol == "\r\n":
        text = text.replace("\n", "\r\n")
    path.write_bytes(text.encode("utf-8"))


def patch_file(path: Path, label: str, marker: str, transform) -> None:
    if not path.is_file():
        raise SystemExit(f"ERROR [{label}]: missing file {path}")
    text, eol = read_text_lf(path)
    if marker in text:
        print(f"  [SKIP] {label} (already patched)")
        return
    new_text = transform(text)
    if new_text == text:
        raise SystemExit(f"ERROR [{label}]: transform made no changes in {path}")
    write_text_eol(path, new_text, eol)
    print(f"  [OK]   {label}")


def replace_once(text: str, old: str, new: str, label: str) -> str:
    cnt = text.count(old)
    if cnt != 1:
        raise SystemExit(f"ERROR [{label}]: expected 1 match for anchor, found {cnt}:\n{old!r}")
    return text.replace(old, new, 1)


def copy_overlay(overlay_dir: Path, mu_dir: Path) -> None:
    if not overlay_dir.is_dir():
        raise SystemExit(f"ERROR: overlay directory not found: {overlay_dir}")
    copied = 0
    for src in sorted(overlay_dir.rglob("*")):
        if not src.is_file():
            continue
        rel = src.relative_to(overlay_dir)
        dst = mu_dir / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dst)
        print(f"  [COPY] {rel.as_posix()} ({src.stat().st_size} B)")
        copied += 1
    if copied == 0:
        raise SystemExit(f"ERROR: overlay directory is empty: {overlay_dir}")


HELPER_CLEAN_DCACHE = """
//
// Cleans and invalidates every data cache level up to the Level of Coherence by set/way.
//
ASM_FUNC (SecCleanInvalidateDataCacheAll)
  dmb   sy
  mrs   x0, clidr_el1
  and   x3, x0, #0x7000000          // LoC, shifted
  lsr   x3, x3, #23                 // LoC * 2
  cbz   x3, 5f
  mrs   x1, id_aa64mmfr2_el1
  ubfx  x8, x1, #20, #4             // CCIDX
  mov   x10, #0                     // level * 2
1:
  add   x2, x10, x10, lsr #1
  lsr   x1, x0, x2
  and   x1, x1, #7                  // cache type of this level
  cmp   x1, #2
  b.lt  4f                          // no data cache here
  msr   csselr_el1, x10
  isb
  mrs   x1, ccsidr_el1
  and   x2, x1, #7
  add   x2, x2, #4                  // log2 (line bytes)
  cbz   x8, 6f
  ubfx  x4, x1, #3, #21             // CCIDX: associativity - 1
  ubfx  x7, x1, #32, #24            // CCIDX: sets - 1
  b     7f
6:
  ubfx  x4, x1, #3, #10             // associativity - 1
  ubfx  x7, x1, #13, #15            // sets - 1
7:
  clz   w5, w4                      // bit position of the way field
2:
  mov   x9, x4
3:
  lsl   x6, x9, x5
  orr   x11, x10, x6                // way and level
  lsl   x6, x7, x2
  orr   x11, x11, x6                // set
  dc    cisw, x11
  subs  x9, x9, #1
  b.ge  3b
  subs  x7, x7, #1
  b.ge  2b
4:
  add   x10, x10, #2
  cmp   x3, x10
  b.gt  1b
5:
  mov   x10, #0
  msr   csselr_el1, x10
  dsb   sy
  isb
  ret

ASM_FUNCTION_REMOVE_IF_UNREFERENCED"""


def apply_patches(mu_dir: Path, overlay_dir: Path) -> None:
    print("=== Applying pkr110 Mu-Silicium overlay & source patches ===")
    copy_overlay(overlay_dir, mu_dir)

    # 1. CpuExceptionHandlerLib.c
    def patch_cpu_exc(t: str) -> str:
        t = replace_once(
            t,
            '    SerialPortWrite ((UINT8 *)Message, sizeof Message - 1);\n    CpuDeadLoop ();',
            '    SerialPortWrite ((UINT8 *)Message, sizeof Message - 1);\n'
            '    // [PKR110] Recover from recursive exception instead of hanging forever\n'
            '    mRecursiveException = FALSE;\n'
            '    SystemContext.SystemContextAArch64->ELR += 4;\n'
            '    return;',
            "CpuExceptionHandlerLib.c (recursive)",
        )
        t = replace_once(
            t,
            '  LogToConsole (UnicodeBuffer);\n\n  ASSERT (FALSE);\n  CpuDeadLoop ();',
            '  LogToConsole (UnicodeBuffer);\n\n'
            '  // [PKR110] Skip faulting instruction (SPMI slave 2 absent on pkr110) and continue\n'
            '  SystemContext.SystemContextAArch64->ELR += 4;\n'
            '  mRecursiveException = FALSE;\n'
            '  return;',
            "CpuExceptionHandlerLib.c (non-fatal abort)",
        )
        return t

    patch_file(
        mu_dir / "Mu_Basecore/UefiCpuPkg/Library/CpuExceptionHandlerLib/AArch64/CpuExceptionHandlerLib.c",
        "CpuExceptionHandlerLib.c",
        "[PKR110] Skip faulting instruction",
        patch_cpu_exc,
    )

    # 2. ArmGicV3Dxe.c
    patch_file(
        mu_dir / "Mu_Basecore/ArmPkg/Drivers/ArmGicDxe/GicV3/ArmGicV3Dxe.c",
        "ArmGicV3Dxe.c",
        "GicV3DisableInterruptSource (&gHardwareInterruptV3Protocol, GicInterrupt);",
        lambda t: replace_once(
            t,
            '    DEBUG ((DEBUG_ERROR, "Spurious GIC interrupt: 0x%x\\n", (UINT32)GicInterrupt));\n'
            '    GicV3EndOfInterrupt (&gHardwareInterruptV3Protocol, GicInterrupt);',
            '    GicV3DisableInterruptSource (&gHardwareInterruptV3Protocol, GicInterrupt);\n'
            '    GicV3EndOfInterrupt (&gHardwareInterruptV3Protocol, GicInterrupt);',
            "ArmGicV3Dxe.c",
        ),
    )

    # 3. SiliciumPkg.dsc.inc
    patch_file(
        mu_dir / "Silicon/Silicium/SiliciumPkg/SiliciumPkg.dsc.inc",
        "SiliciumPkg.dsc.inc",
        "gEfiMdePkgTokenSpaceGuid.PcdDebugPropertyMask|0x07",
        lambda t: replace_once(
            t,
            "gEfiMdePkgTokenSpaceGuid.PcdDebugPropertyMask|0x2F",
            "gEfiMdePkgTokenSpaceGuid.PcdDebugPropertyMask|0x07   # [PKR110] print ASSERT without halting",
            "SiliciumPkg.dsc.inc",
        ),
    )

    # 4. SiliciumPkg.dec (keep all upstream GUIDs intact!)
    patch_file(
        mu_dir / "Silicon/Silicium/SiliciumPkg/SiliciumPkg.dec",
        "SiliciumPkg.dec",
        "gSiliciumEntryArgHobGuid",
        lambda t: replace_once(
            t,
            "  gSiliciumPkgTokenSpaceGuid          = { 0x055720A6, 0xA739, 0x0047, { 0xBE, 0xC1, 0x67, 0xFC, 0x38, 0x34, 0x54, 0x53 } }",
            "  gSiliciumPkgTokenSpaceGuid          = { 0x055720A6, 0xA739, 0x0047, { 0xBE, 0xC1, 0x67, 0xFC, 0x38, 0x34, 0x54, 0x53 } }\n"
            "  gSiliciumEntryArgHobGuid            = { 0xDAEE82E6, 0x8090, 0x4E72, { 0xBF, 0xB9, 0x78, 0xC1, 0x3C, 0xD4, 0xE3, 0x59 } }",
            "SiliciumPkg.dec",
        ),
    )

    # 5. Sec/AArch64/Helper.S
    patch_file(
        mu_dir / "Silicon/Silicium/SiliciumPkg/Sec/AArch64/Helper.S",
        "Sec/AArch64/Helper.S",
        "SecCleanInvalidateDataCacheAll",
        lambda t: replace_once(t, "\nASM_FUNCTION_REMOVE_IF_UNREFERENCED", HELPER_CLEAN_DCACHE, "Helper.S"),
    )

    # 6. Sec/AArch64/ModuleEntryPoint.S
    def patch_entry_s(t: str) -> str:
        t = replace_once(
            t,
            "ASM_FUNC (_ModuleEntryPoint)\n",
            "ASM_FUNC (_ModuleEntryPoint)\n"
            "  msr   SPSel, #1\n"
            "  isb\n"
            "  mov   x20, x0\n"
            "  bl    ASM_PFX (SecCleanInvalidateDataCacheAll)\n"
            "  mov   x0, x20\n"
            "  adr   x1, ASM_PFX (gSecEntryArg0)\n"
            "  str   x0, [x1]\n\n",
            "ModuleEntryPoint.S (head)",
        )
        t = t.rstrip("\n") + (
            "\n\n"
            "  .align 3\n"
            "  .global ASM_PFX (gSecEntryArg0)\n"
            "ASM_PFX (gSecEntryArg0):\n"
            "  .quad 0\n"
        )
        return t

    patch_file(
        mu_dir / "Silicon/Silicium/SiliciumPkg/Sec/AArch64/ModuleEntryPoint.S",
        "Sec/AArch64/ModuleEntryPoint.S",
        "gSecEntryArg0",
        patch_entry_s,
    )

    # 7. Sec/Sec.c & Sec/Sec.inf
    def patch_sec_c(t: str) -> str:
        t = replace_once(
            t,
            '#include "Sec.h"\n',
            '#include "Sec.h"\n\n'
            'extern UINT64 gSecEntryArg0;\n'
            'extern VOID SecCleanInvalidateDataCacheAll (VOID);\n',
            "Sec.c (externs)",
        )
        t = replace_once(
            t,
            "  // Initialize Platform HOBs\n  Status = PlatformPeim ();\n  if (EFI_ERROR (Status)) {\n    return;\n  }\n",
            "  // Initialize Platform HOBs\n  Status = PlatformPeim ();\n  if (EFI_ERROR (Status)) {\n    return;\n  }\n\n"
            "  {\n"
            "    UINT64 EntryArg = gSecEntryArg0;\n"
            "    BuildGuidDataHob (&gSiliciumEntryArgHobGuid, &EntryArg, sizeof (EntryArg));\n"
            "  }\n",
            "Sec.c (entry arg HOB)",
        )
        t = replace_once(
            t,
            "SecEntry (VOID)\n{\n  // Disable Data Cache\n",
            "SecEntry (VOID)\n{\n  SecCleanInvalidateDataCacheAll ();\n\n  // Disable Data Cache\n",
            "Sec.c (clean dcache)",
        )
        t = replace_once(
            t,
            "  InvalidateDataCacheRange ((VOID *)FixedPcdGet64 (PcdCPUCoresStackBase), FixedPcdGet32 (PcdCPUCorePrimaryStackSize));\n"
            "  InvalidateDataCacheRange ((VOID *)FixedPcdGet64 (PcdFdBaseAddress),     FixedPcdGet32 (PcdFdSize));",
            "  WriteBackInvalidateDataCacheRange ((VOID *)FixedPcdGet64 (PcdCPUCoresStackBase), FixedPcdGet32 (PcdCPUCorePrimaryStackSize));\n"
            "  WriteBackInvalidateDataCacheRange ((VOID *)FixedPcdGet64 (PcdFdBaseAddress),     FixedPcdGet32 (PcdFdSize));",
            "Sec.c (wbinvd stack/fd)",
        )
        return t

    patch_file(
        mu_dir / "Silicon/Silicium/SiliciumPkg/Sec/Sec.c",
        "Sec/Sec.c",
        "gSiliciumEntryArgHobGuid",
        patch_sec_c,
    )

    patch_file(
        mu_dir / "Silicon/Silicium/SiliciumPkg/Sec/Sec.inf",
        "Sec/Sec.inf",
        "gSiliciumEntryArgHobGuid",
        lambda t: replace_once(
            t,
            "[Guids]\n  gArmMpCoreInfoGuid\n",
            "[Guids]\n  gArmMpCoreInfoGuid\n  gSiliciumEntryArgHobGuid\n",
            "Sec.inf",
        ),
    )

    # 8. BootManagerLib/BootManager.c & BootManagerLib.inf
    def patch_bm_c(t: str) -> str:
        t = replace_once(
            t,
            '#include "BootManager.h"\n',
            '#include "BootManager.h"\n#include "XnuLoader.h"\n',
            "BootManager.c (include)",
        )
        t = replace_once(
            t,
            "  // Post Setup GOP\n  PostGopSetup (&GopProtocol);\n",
            "  // Post Setup GOP\n  PostGopSetup (&GopProtocol);\n\n"
            "  // [PKR110] Hand off to XnuLoader immediately after GOP is ready\n"
            "  XnuLoaderMain ();\n",
            "BootManager.c (after GOP)",
        )
        t = replace_once(
            t,
            "PlatformBootManagerUnableToBoot ()\n{\n  EFI_STATUS Status;\n",
            "PlatformBootManagerUnableToBoot ()\n{\n  XnuLoaderMain ();\n\n  EFI_STATUS Status;\n",
            "BootManager.c (unable to boot)",
        )
        return t

    patch_file(
        mu_dir / "Silicon/Silicium/SiliciumPkg/Library/BootManagerLib/BootManager.c",
        "BootManagerLib/BootManager.c",
        "XnuLoaderMain ();",
        patch_bm_c,
    )

    def patch_bm_inf(t: str) -> str:
        t = replace_once(
            t,
            "  BootManager.c\n  KeyCallback.c\n",
            "  BootManager.c\n  KeyCallback.c\n  XnuLoader.c\n",
            "BootManagerLib.inf (Sources)",
        )
        t = replace_once(
            t,
            "  DevicePathLib\n  PrintLib\n",
            "  DevicePathLib\n  PrintLib\n  FdtLib\n  HobLib\n  CacheMaintenanceLib\n  BaseMemoryLib\n  SerialPortLib\n",
            "BootManagerLib.inf (LibraryClasses)",
        )
        t = replace_once(
            t,
            "  gEfiEndOfDxeEventGroupGuid\n",
            "  gEfiEndOfDxeEventGroupGuid\n  gSiliciumEntryArgHobGuid\n",
            "BootManagerLib.inf (Guids)",
        )
        t = replace_once(
            t,
            "  gEfiSimpleTextInputExProtocolGuid\n",
            "  gEfiSimpleTextInputExProtocolGuid\n  gEfiBlockIoProtocolGuid\n  gEfiPartitionInfoProtocolGuid\n",
            "BootManagerLib.inf (Protocols)",
        )
        return t

    patch_file(
        mu_dir / "Silicon/Silicium/SiliciumPkg/Library/BootManagerLib/BootManagerLib.inf",
        "BootManagerLib/BootManagerLib.inf",
        "XnuLoader.c",
        patch_bm_inf,
    )

    print("=== Mu-Silicium pkr110 patching complete ===")


def main() -> int:
    ap = argparse.ArgumentParser(description="Patch Mu-Silicium for OnePlus Ace 5 Pro (pkr110)")
    ap.add_argument("--mu-dir", type=Path, required=True)
    ap.add_argument("--overlay", type=Path, required=True)
    args = ap.parse_args()
    apply_patches(args.mu_dir.resolve(), args.overlay.resolve())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
