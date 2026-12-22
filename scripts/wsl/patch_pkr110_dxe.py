#!/usr/bin/env python3
"""Idempotent, context-anchored binary patcher for OnePlus Ace 5 Pro (pkr110) DXE drivers.

Applies the 8 required Qualcomm DXE patches extracted from the user's own phone
(`Binaries/pkr110/QcomPkg/Drivers/...`) in place so a clean-machine cold build
produces a working Mu-Silicium `uefi_fd.bin` without distributing proprietary blobs.
"""
from __future__ import annotations

import argparse
import hashlib
from pathlib import Path


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def apply_context_edit(data: bytearray, label: str, pre_hex: str, before_hex: str, after_hex: str, post_hex: str) -> str:
    pre = bytes.fromhex(pre_hex)
    before = bytes.fromhex(before_hex)
    after = bytes.fromhex(after_hex)
    post = bytes.fromhex(post_hex)
    assert len(before) == len(after), f"{label}: length mismatch"

    pat_before = pre + before + post
    pat_after = pre + after + post

    if data.count(pat_after) == 1:
        return "already"
    cnt = data.count(pat_before)
    if cnt != 1:
        raise SystemExit(f"ERROR [{label}]: expected 1 unique context match, found {cnt} (after_cnt={data.count(pat_after)})")
    idx = data.index(pat_before) + len(pre)
    data[idx : idx + len(before)] = after
    return f"patched@0x{idx:x}"


def patch_tz(path: Path) -> None:
    raw = bytearray(path.read_bytes())
    h = sha256_hex(bytes(raw))
    expected_src = "d24462dff8a41c00f93894b6fed8d67cac717e3c30c40963683af8b630ff1af2"
    expected_pat = "eeb415698bd4e6774d0b7ae831c35f849e68d132b8fe4cbeeb5850cbc4b55fd6"
    if h == expected_pat:
        print(f"  [SKIP] {path.name} (already patched)")
        return
    if h == expected_src:
        assert raw[0xF5B0:0xF5B4] == b"\x00\x00\x00\x00"
        raw[0xF5B0:0xF5B4] = b"\x01\x00\x00\x00"
        path.write_bytes(bytes(raw))
        print(f"  [OK]   {path.name}: tz_applet_init_flag@0xf5b0")
        return
    if len(raw) == 69632 and raw[0xF5AC:0xF5B8] == b"\x00" * 12:
        raw[0xF5B0:0xF5B4] = b"\x01\x00\x00\x00"
        path.write_bytes(bytes(raw))
        print(f"  [OK]   {path.name}: tz_applet_init_flag@0xf5b0 (fallback size match; sha={h[:16]})")
        return
    if len(raw) == 69632 and raw[0xF5B0:0xF5B4] == b"\x01\x00\x00\x00":
        print(f"  [SKIP] {path.name} (flag already 1)")
        return
    raise SystemExit(f"ERROR [{path.name}]: unexpected SHA-256 {h} (len={len(raw)})")


def patch_ufs(path: Path) -> None:
    raw = bytearray(path.read_bytes())
    trampoline = bytes.fromhex(
        "e9031f2a09a41239e1031f2ab1adff9780000035e00313aa9bb0ff9741b2ff17f603002ae108805277b2ff17"
    )
    sec_hdr_before = bytes.fromhex(
        "00000000000000000000000000000000000000000000000000000000000000000000000000000000"
    )
    sec_hdr_after = bytes.fromhex(
        "2e657874726100000010000000500200001000000050020000000000000000000000000020000060"
    )
    if b".extra\x00\x00" in raw[:0x1200] and len(raw) == 155648:
        print(f"  [SKIP] {path.name} (already patched)")
        return

    assert len(raw) == 151552, f"UFSDxe unexpected length {len(raw)} (expected 151552)"
    assert raw[0x0E5E:0x0E60] == bytes.fromhex("0300"), f"UFSDxe NumberOfSections mismatch: {raw[0x0E5E:0x0E60].hex()}"
    assert raw[0x0EA8:0x0EAC] == bytes.fromhex("00500200"), f"UFSDxe SizeOfImage mismatch: {raw[0x0EA8:0x0EAC].hex()}"
    assert raw[0x0FD8:0x1000] == sec_hdr_before, "UFSDxe .extra header slot not empty"

    r1 = apply_context_edit(
        raw,
        "UFSDxe:sleep_to_wakeup",
        "20feff35e00313aa9f420371a1030054",
        "8305009480fdff35",
        "21008052cd050094",
        "e00313aa3c0a009420fdff35e00313aa",
    )
    r2 = apply_context_edit(
        raw,
        "UFSDxe:wake_before_gear_check",
        "610000547fa2123907000014e00313aa",
        "5afeff97",
        "b94d0014",
        "80000034f603002aa10a805236000014",
    )
    raw[0x0E5E:0x0E60] = bytes.fromhex("0400")
    raw[0x0EA8:0x0EAC] = bytes.fromhex("00600200")
    raw[0x0FD8:0x1000] = sec_hdr_after
    raw.extend(trampoline + b"\x00" * (4096 - len(trampoline)))
    assert len(raw) == 155648
    path.write_bytes(bytes(raw))
    print(f"  [OK]   {path.name}: {r1}, {r2}, +.extra(4096B)")


def patch_generic(path: Path, edits: list[tuple[str, str, str, str, str]]) -> None:
    raw = bytearray(path.read_bytes())
    results = []
    for label, pre, bef, aft, post in edits:
        results.append(f"{label}={apply_context_edit(raw, f'{path.name}:{label}', pre, bef, aft, post)}")
    if any(not r.endswith("=already") for r in results):
        path.write_bytes(bytes(raw))
        print(f"  [OK]   {path.name}: " + ", ".join(results))
    else:
        print(f"  [SKIP] {path.name} (already patched)")


def main() -> int:
    ap = argparse.ArgumentParser(description="Patch phone-extracted pkr110 DXE drivers in place")
    ap.add_argument("--binaries", type=Path, required=True, help="Path to Mu-Silicium/Binaries/pkr110")
    args = ap.parse_args()
    drv = args.binaries.resolve() / "QcomPkg/Drivers"
    if not drv.is_dir():
        raise SystemExit(f"ERROR: drivers directory not found: {drv}")

    print("=== Patching 8 pkr110 QcomPkg DXE drivers ===")

    patch_generic(drv / "ButtonsDxe/ButtonsDxe.efi", [
        ("pwr_to_enter", "8802003906000014ff05007161000054", "48208052d6ffff17", "a8018052edffff17", "bf2214397f1e007241000054"),
    ])

    patch_generic(drv / "SPMIDxe/SPMIDxe.efi", [
        ("skip_second_pic_init", "f30b40f980018052fd7bc2a8c0035fd6", "fd7bbda9f65701a9", "e0031f2ac0035fd6", "f44f02a9fd030091160040f9f30300aa"),
    ])

    patch_tz(drv / "TzDxe/TzDxeLA.efi")

    patch_generic(drv / "PmicDxe/PmicDxeLa.efi", [
        ("skip_init_1", "f30b00f9fd030091b35e0094f303002a", "b45f0094", "1f2003d5", "1300132aff5800947302002a655f0094"),
        ("skip_init_2", "b35e0094f303002a1f2003d51300132a", "ff580094", "1f2003d5", "7302002a655f00946902002af30b40f9"),
        ("skip_batt_pres", "f31340f9fd7b41a9ffc30091c0035fd6", "fd7bbea9f30b00f9", "e0031f2ac0035fd6", "fd030091a80100f0bf730039bf630039"),
        ("skip_oem_batt", "f44f42a9fd7b41a9ffc30091c0035fd6", "ffc300d1fd7b01a9", "e0031f2ac0035fd6", "f44f02a9fd43009101898452e0008052"),
        ("skip_spmi_misc", "081540f9e2031f2a0801158b01814129", "b2a9ff97", "e0031f2a", "c0f8ff35681240f9d6060091b5620091"),
    ])

    patch_generic(drv / "QcomChargerDxe/QcomChargerDxeLA.efi", [
        ("nop_call_1", "090c40f90109402904154129061140b9", "20013fd6", "1f2003d5", "e83b40f9a10000b0e703002a0000b052"),
        ("nop_call_2", "04000014e0031f2ae1031f2ae2031f2a", "00013fd6", "1f2003d5", "130013aab4000090a95a45f994822a91"),
        ("nop_call_3", "880240391f010071283d41f9e0079f1a", "00013fd6", "1f2003d5", "a85a45f9130013aa89064039084141f9"),
        ("nop_call_4", "690000342000805202000014e0031f2a", "00013fd6", "1f2003d5", "130013aa4cffff17fd7bbda9f50b00f9"),
        ("skip_charger_fn", "f44f42a9fd7b41a9ffc30091c0035fd6", "fd7bbea9f44f01a9", "e0031f2ac0035fd6", "fd030091880000b0089948b91f050071"),
    ])

    patch_ufs(drv / "UFSDxe/UFSDxe.efi")

    patch_generic(drv / "UsbConfigDxe/UsbConfigDxe.efi", [
        ("keep_usb_on_ebs", "08b95139880100348800009008315e39", "28010034", "09000014", "88be43f9410000f060c243f9218c2791"),
    ])

    patch_generic(drv / "UsbMsdDxe/UsbMsdDxe.efi", [
        ("non_removable", "e00314aa08b540f900013fd6220000d0", "08108052", "08008052", "890080524a008052eb03805280220091"),
    ])

    print("=== All 8 pkr110 DXE drivers patched cleanly ===")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
