#!/usr/bin/env python3
"""Portable Stage 58i XNUP payload & 96 MiB AVB boot image packer for OnePlus Ace 5 Pro (pkr110)."""
import argparse
import hashlib
import os
import shutil
import struct
import subprocess
import tempfile
import zlib
from pathlib import Path

DEFAULT_CMDLINE = (
    "rootdev=md0 root_apfs=ufs_darwin ufs=2 ufs_native=1 ufs_write=1 "
    "launchd_unsecure_cache=1 cpus=8 bootcpu=2 small_cores_after=0 "
    "adreno8=23 adreno8_pause=0 adreno8_watch=0 adreno8_keep=1 adreno8_speed=14 "
    "adreno8_secure_preflight=4 metal=1 metal_gpu2=1 cpufreq=1 "
    "fb_threads=4 fb_pri=92 fb_dpu_scale=1 dadascan_zc=1 gpu_coherent=1 "
    "autounlock=1 fb_flip=2 fb_beat=0 fb_hz=120 fb_ca_hz=120 dl_max=1 "
    "fbwidth=1290 fbheight=2796 fbpitch=460 touchscreen=3 buttons=2 battery=2 "
    "cam=5 bt=4 pcie_bt_en=1 pcie=10 pcie_power=1 pcie_peach=1 "
    "pcie_sleep_clock=board pcie_smps_hpm=1 pcie_aop_pdc=1 pcie_rddm=1 "
    "wifi_hostcap=1 wifi_mlo=1 wifi_station=1 wifi_max_mhz=5900 wifi_ba=1 "
    "wifi_quiet=1 frontcamrot=270 modem=3 bb=1 qcom-usb-debug=1 qcom-usb-ctl=1 "
    "m2v-dyn-fb=1 tu-autotune=4 tu-rt-h=0 psci_idle=1 fb_idle_probe=3 "
    "ufs_native_auto_hibern8=1 psci_cl5=1 gpu-prime-delay=35 c0off=1 fb_queue=1"
)

REQ_TOKENS = (
    "m2v-dyn-fb=1", "tu-autotune=4", "fb_beat=0", "fb_queue=1", "dadascan_zc=1",
    "fbwidth=1290", "fbheight=2796", "qcom-usb-debug=1", "cam=5",
    "frontcamrot=270", "gpu-prime-delay=35", "c0off=1",
    "bt=4", "pcie_bt_en=1", "modem=3", "bb=1",
)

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
    assert len(data) >= 32 and data[:4] == b"XNUP", "Invalid XNUP header"
    decl = struct.unpack_from("<I", data, 4)[0]
    assert decl == len(data) - 8, "XNUP length mismatch"
    at = 8
    entries = {}
    while at + 24 <= len(data):
        hdr = data[at : at + 24]
        name_b, sz, _res = struct.unpack("<16sII", hdr)
        at += 24
        if name_b[0] == 0:
            assert hdr == bytes(24) and at == len(data), "Bad XNUP terminator"
            return entries
        name = name_b.split(b"\0", 1)[0].decode("ascii")
        end = at + sz
        next_at = at + ((sz + 15) & ~15)
        entries[name] = data[at:end]
        at = next_at
    raise AssertionError("Missing XNUP terminator")


def main() -> int:
    repo = Path(__file__).resolve().parents[2]
    ap = argparse.ArgumentParser(description="Pack Stage 58i XNUP payload and boot-ios image")
    ap.add_argument("--kernel", type=Path, required=True)
    ap.add_argument("--loader-phone", type=Path, required=True)
    ap.add_argument("--ramdisk", type=Path, required=True)
    ap.add_argument("--flashboot", type=Path, required=True)
    ap.add_argument("--fdt", type=Path, required=True)
    ap.add_argument("--bootshim", type=Path, required=True)
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--uefi-fd", type=Path, help="Raw 3 MiB UEFI FD binary")
    g.add_argument("--base-loader-img", type=Path, help="Existing loader boot.img to extract UEFI FD from")
    ap.add_argument("--mkbootimg", type=Path, required=True)
    ap.add_argument("--avbtool", type=Path, required=True)
    ap.add_argument("--out-dir", type=Path, required=True)
    ap.add_argument("--extra-cmdline", default="")
    ap.add_argument("--clang", default=os.environ.get("CLANG_BIN", "/usr/lib/llvm-19/bin/clang"))
    args = ap.parse_args()

    cmdline = DEFAULT_CMDLINE if not args.extra_cmdline.strip() else f"{DEFAULT_CMDLINE} {args.extra_cmdline.strip()}"
    tokens = cmdline.split()
    for rt in REQ_TOKENS:
        assert rt in tokens, f"Missing required cmdline token: {rt}"
    assert "tu-autotune=0" not in tokens, "Forbidden tu-autotune=0 present"
    assert len(cmdline) < 934, f"cmdline too long ({len(cmdline)} >= 934)"

    args.out_dir.mkdir(parents=True, exist_ok=True)
    standalone_out = args.out_dir / "standalone-payload-pkr110-stage58i.bin"
    img_out = args.out_dir / "boot-ios-pkr110-stage58i.img"
    xl = repo / "xnuloader"

    xl_loader = xl / "loader-phone.efi"
    if args.loader_phone.resolve() != xl_loader.resolve():
        shutil.copy2(args.loader_phone, xl_loader)
    subprocess.run([
        "python3", str(xl / "mkstandalone.py"),
        "--no-lz4",
        "-k", str(args.kernel),
        "-r", str(args.ramdisk),
        "-b", str(args.flashboot),
        "--identity", "v57",
        "--memsize", "340000000",
        "--cmdline", cmdline,
        "-o", str(standalone_out),
    ], check=True)

    container = standalone_out.read_bytes()
    assert len(container) < PAYLOAD_CONTAINER_MAX, f"Container too large: {len(container)}"
    c_entries = parse_xnup(container)
    for req in ("loader.efi", "kernel", "ramdisk", "rdimage", "cmdline", "memsize", "identity"):
        assert req in c_entries, f"Missing XNUP entry: {req}"
    print(f"Container: {len(container)} B ({len(container)/1048576:.2f} MiB)")

    if args.uefi_fd:
        uefi_fd = args.uefi_fd.read_bytes()
    else:
        v8 = args.base_loader_img.read_bytes()
        ksize = struct.unpack_from("<I", v8, 8)[0]
        dec = zlib.decompressobj(31)
        v8_blob = dec.decompress(v8[4096 : 4096 + ksize])
        uefi_fd = v8_blob[0x100:0x300100]
    assert len(uefi_fd) == 0x300000 and uefi_fd.find(b"FVH") >= 0, "Invalid 3 MiB UEFI FD"

    shim = args.bootshim.read_bytes()
    assert len(shim) == 256, f"Expected 256 B BootShim, got {len(shim)}"
    dtb = args.fdt.read_bytes()
    padded_container = container + b"\0" * (-len(container) % 16)
    packer = zlib.compressobj(9, zlib.DEFLATED, 31, 8)
    gz_data = packer.compress(shim + uefi_fd + padded_container) + packer.flush()
    kern_img = gz_data + dtb
    print(f"Compressed BootShim+FD+XNUP: {len(gz_data)} B + DTB {len(dtb)} B = {len(kern_img)} B")

    with tempfile.TemporaryDirectory(prefix="pkr_boot_ios58i_") as td:
        td_p = Path(td)
        k_p, rd_p, tmp_img = td_p / "kernel", td_p / "ramdisk", td_p / "boot-ios.img"
        k_p.write_bytes(kern_img)
        rd_p.write_bytes(b"dummy")
        subprocess.run([
            "python3", str(args.mkbootimg),
            "--kernel", str(k_p), "--ramdisk", str(rd_p),
            "--header_version", "4", "--os_version", "15.0.0",
            "--os_patch_level", "2026-09", "-o", str(tmp_img),
        ], check=True)
        subprocess.run([
            "python3", "-I", str(args.avbtool), "add_hash_footer",
            "--image", str(tmp_img), "--partition_size", str(BOOT_PARTITION_BYTES),
            "--partition_name", "boot", "--hash_algorithm", "sha256",
            "--salt", STOCK_SALT, "--algorithm", "NONE",
            "--rollback_index", "0", "--rollback_index_location", "0",
            "--prop", "com.android.build.boot.os_version:15",
            "--prop", "com.android.build.boot.security_patch:2026-09-01",
        ], check=True)
        assert tmp_img.stat().st_size == BOOT_PARTITION_BYTES
        shutil.copy2(tmp_img, img_out)

    clang_bin = args.clang if Path(args.clang).is_file() else (shutil.which("clang-19") or shutil.which("clang") or "clang")
    with tempfile.TemporaryDirectory() as td:
        c_p, exe_p = Path(td) / "test_slot.c", Path(td) / "test_slot"
        c_p.write_text(
            '#include <stdint.h>\n#include <stdio.h>\n#include <string.h>\n'
            '#include "slot_choice.h"\n'
            'int main(int a,char**v){uint8_t b[SLOT_HEAD_BYTES];FILE*f=fopen(v[1],"rb");'
            'size_t n=fread(b,1,sizeof(b),f);fclose(f);int r=boot_image_is_loader(b,n);'
            'printf("boot_image_is_loader -> %d\\n",r);return r==1?0:1;}\n'
        )
        subprocess.run([clang_bin, "-O2", "-I", str(xl), str(c_p), "-o", str(exe_p)], check=True)
        subprocess.run([str(exe_p), str(img_out)], check=True)

    print(f"BUILT {img_out.name}: {img_out.stat().st_size} B, SHA256={sha256_file(img_out)}")
    print(f"PAYLOAD {standalone_out.name}: {standalone_out.stat().st_size} B, SHA256={sha256_file(standalone_out)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
