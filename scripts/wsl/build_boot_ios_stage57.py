#!/usr/bin/env python3
# Stage 57: 1290x2796 (artwork-device-subtype=2796) 120Hz 3-slot zero-copy scanout.
# Pass --fb-width 1290 --fb-height 2796 (and --ramdisk root-pkr110-m4-gpu2-stage57.apfs).
import hashlib
import shutil
import struct
import subprocess
import tempfile
import zlib
from pathlib import Path

STAGING = Path("/root/k90-port/root-m4-gpu2-staging")
MKAPFS = Path("/root/k90-port/release-v026/hackios-k90-v0.2.6/hackios-xnu-userland/tools/apfs/mkapfs.py")
import os
OUT_DIR = Path(os.environ.get("PKR110_OUT_DIR", "/root/k90-port/out"))
PHONE_DIR = Path(os.environ.get("PKR110_PHONE_DIR", "/root/k90-port/phone"))
XL = Path("/root/k90-port/xnuloader-pkr110")
K90_KERNEL = Path("/root/refs/hackios-redmi-k90-annibale/hackios-xnu-kernel")
MKBOOTIMG = K90_KERNEL / "prebuilt/uefi/mkbootimg.py"
AVBTOOL = K90_KERNEL / "prebuilt/avb/avbtool.py"
BOOTSHIM_BIN = Path("/root/uefi-sheng/BootShim/BootShim.bin")

BUILT_KERN = Path("/root/k90-port/xnu26-pkr110/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837")
KERN = OUT_DIR / "mach.development.bcm2837.gpu2-stage45"
RAMDISK = OUT_DIR / "root-pkr110-m4-gpu2-stage57.apfs"
FLASHBOOT = OUT_DIR / "flashboot-k90-v026.apfs"
STAGE44_PAYLOAD = Path("/root/k90-port/out/standalone-payload-pkr110-stage44.bin")
V8_LOADER = OUT_DIR / "pkr110-boot-k90loader-v8-cdc-gpu2.img"
PKR_FDT = PHONE_DIR / "pkr110.fdt"
STANDALONE_OUT = Path("/root/k90-port/out/standalone-payload-pkr110-stage45.bin")
IMG_ST45 = OUT_DIR / "boot-ios-pkr110-stage57.img"

PAYLOAD_CONTAINER_MAX = 0x03700000
BOOT_PARTITION_BYTES = 96 << 20
STOCK_SALT = "94ce27d69c6f960205f14789185351af"


def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with p.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest().upper()


def parse_xnup(data: bytes) -> dict[str, bytes]:
    assert len(data) >= 32 and data[:4] == b"XNUP"
    decl = struct.unpack_from("<I", data, 4)[0]
    assert decl == len(data) - 8
    at = 8
    entries = {}
    while at + 24 <= len(data):
        hdr = data[at : at + 24]
        name_b, sz, res = struct.unpack("<16sII", hdr)
        at += 24
        if name_b[0] == 0:
            assert hdr == bytes(24) and at == len(data)
            return entries
        name = name_b.split(b"\0", 1)[0].decode("ascii")
        end = at + sz
        next_at = at + ((sz + 15) & ~15)
        entries[name] = data[at:end]
        at = next_at
    raise AssertionError("Missing XNUP terminator")


def main() -> None:
    import sys
    quiet = "1" if "--quiet" in sys.argv else "0"
    max_mhz = "2500"
    if "--mhz" in sys.argv:
        max_mhz = sys.argv[sys.argv.index("--mhz") + 1]
    extra = ""
    if "--extra" in sys.argv:
        extra = sys.argv[sys.argv.index("--extra") + 1].strip()
    ramdisk_path = RAMDISK
    if "--ramdisk" in sys.argv:
        ramdisk_path = OUT_DIR / sys.argv[sys.argv.index("--ramdisk") + 1]
    drops = [sys.argv[i + 1] for i in range(1, len(sys.argv) - 1) if sys.argv[i] == "--drop"]
    shutil.copy2(BUILT_KERN, KERN)
    assert KERN.is_file() and ramdisk_path.is_file(), f"Missing kernel or ramdisk: {ramdisk_path}"
    st44_entries = parse_xnup(STAGE44_PAYLOAD.read_bytes())
    cmdline = st44_entries["cmdline"].rstrip(b"\0 ").decode("utf-8")
    assert "wifi_max_mhz=2500" in cmdline
    if max_mhz != "2500":
        cmdline = cmdline.replace("wifi_max_mhz=2500", f"wifi_max_mhz={max_mhz}", 1)
    if "--no-mlo" in sys.argv:
        cmdline = cmdline.replace("wifi_mlo=1 ", "", 1)
    if quiet == "0":
        cmdline = cmdline.replace("wifi_quiet=1 ", "", 1)
    if drops:
        cmdline = " ".join(tok for tok in cmdline.split() if tok not in drops)
    if extra:
        cmdline = f"{cmdline} {extra}"
    assert "gpu-prime-delay=35" in cmdline and "c0off=1" in cmdline
    assert len(cmdline) < 934, f"cmdline too long ({len(cmdline)} + 89B loader prefix >= 1024)"
    print(f"cmdline ({len(cmdline)} chars, wifi_quiet={quiet}, wifi_max_mhz={max_mhz}, extra={extra!r}): {cmdline}")

    subprocess.run([
        "python3", str(XL / "mkstandalone.py"),
        "--no-lz4",
        "-k", str(KERN),
        "-r", str(ramdisk_path),
        "-b", str(FLASHBOOT),
        "--identity", "v57",
        "--memsize", "340000000",
        "--cmdline", cmdline,
        "-o", str(STANDALONE_OUT),
    ], check=True)

    container = STANDALONE_OUT.read_bytes()
    assert len(container) < PAYLOAD_CONTAINER_MAX
    c_entries = parse_xnup(container)
    for req in ("loader.efi", "kernel", "ramdisk", "rdimage", "cmdline", "memsize", "identity"):
        assert req in c_entries, f"Missing {req}"
    assert c_entries["loader.efi"] == (XL / "loader-phone.efi").read_bytes()
    print(f"Container: {len(container)} B ({len(container)/1048576:.2f} MiB), entries={ {k: len(v) for k, v in c_entries.items()} }")

    v8 = V8_LOADER.read_bytes()
    ksize = struct.unpack_from("<I", v8, 8)[0]
    dec = zlib.decompressobj(31)
    v8_blob = dec.decompress(v8[4096 : 4096 + ksize])
    uefi_fd = v8_blob[0x100:0x300100]
    dtb = dec.unused_data
    assert len(uefi_fd) == 0x300000 and uefi_fd.find(b"FVH") >= 0
    assert dtb == PKR_FDT.read_bytes()

    shim = BOOTSHIM_BIN.read_bytes()
    assert len(shim) == 256
    padded_container = container + b"\0" * (-len(container) % 16)
    raw_blob = shim + uefi_fd + padded_container
    packer = zlib.compressobj(9, zlib.DEFLATED, 31, 8)
    gz_data = packer.compress(raw_blob) + packer.flush()
    kern_img = gz_data + dtb
    print(f"Compressed BootShim+FD+XNUP: {len(gz_data)} B + DTB {len(dtb)} B = {len(kern_img)} B")

    with tempfile.TemporaryDirectory(prefix="pkr_boot_ios45_") as td:
        td_p = Path(td)
        k_p, rd_p, tmp_img = td_p / "kernel", td_p / "ramdisk", td_p / "boot-ios.img"
        k_p.write_bytes(kern_img)
        rd_p.write_bytes(b"dummy")
        subprocess.run([
            "python3", str(MKBOOTIMG),
            "--kernel", str(k_p), "--ramdisk", str(rd_p),
            "--header_version", "4", "--os_version", "15.0.0",
            "--os_patch_level", "2026-09", "-o", str(tmp_img),
        ], check=True)
        subprocess.run([
            "python3", "-I", str(AVBTOOL), "add_hash_footer",
            "--image", str(tmp_img), "--partition_size", str(BOOT_PARTITION_BYTES),
            "--partition_name", "boot", "--hash_algorithm", "sha256",
            "--salt", STOCK_SALT, "--algorithm", "NONE",
            "--rollback_index", "0", "--rollback_index_location", "0",
            "--prop", "com.android.build.boot.os_version:15",
            "--prop", "com.android.build.boot.security_patch:2026-09-01",
        ], check=True)
        assert tmp_img.stat().st_size == BOOT_PARTITION_BYTES
        shutil.copy2(tmp_img, IMG_ST45)

    with tempfile.TemporaryDirectory() as td:
        c_p, exe_p = Path(td) / "test_slot.c", Path(td) / "test_slot"
        c_p.write_text('#include <stdint.h>\n#include <stdio.h>\n#include <string.h>\n#include "slot_choice.h"\nint main(int a,char**v){uint8_t b[SLOT_HEAD_BYTES];FILE*f=fopen(v[1],"rb");size_t n=fread(b,1,sizeof(b),f);fclose(f);int r=boot_image_is_loader(b,n);printf("boot_image_is_loader -> %d\\n",r);return r==1?0:1;}\n')
        subprocess.run(["/usr/lib/llvm-19/bin/clang", "-O2", "-I", str(XL), str(c_p), "-o", str(exe_p)], check=True)
        subprocess.run([str(exe_p), str(IMG_ST45)], check=True)

    print(f"BUILT {IMG_ST45.name}: {IMG_ST45.stat().st_size} B, SHA256={sha256_file(IMG_ST45)}")
    print(f"KERN SHA256={sha256_file(KERN)}")


if __name__ == "__main__":
    main()
