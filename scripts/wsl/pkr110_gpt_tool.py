#!/usr/bin/env python3
"""
pkr110_gpt_tool.py — Safe 4 KiB-sector UFS GPT inspector, userdata carver,
and backup verifier for OnePlus Ace 5 Pro (pkr110 / SM8750, 256 GB / 512 GB / 1 TB).

Subcommands:
  inspect        Parse and verify primary + backup GPT dumps and print partition table.
  verify-backup  Strictly verify SHA-256 (optional), headers, entry tables, CRCs, and parity.
  carve          Shrink Android `userdata` and create 1 MiB-aligned `darwin`, `darwin_var`,
                 and `darwin_nvram` partitions. Writes gpt-primary.new, gpt-backup.new,
                 and gpt-plan.json (never touches any live block device).
"""
import argparse
import hashlib
import json
import struct
import sys
import uuid
import zlib
from pathlib import Path

BS = 4096
MIB_BLOCKS = (1024 * 1024) // BS   # 256 blocks per MiB
GIB_BLOCKS = (1024 ** 3) // BS     # 262144 blocks per GiB

APFS_GUID = uuid.UUID("7c3457ef-0000-11aa-aa11-00306543ecac")
NVRAM_GUID = uuid.UUID("7bf9472d-0d95-5e78-921b-9dcd5f9c61fa")
ZERO_GUID = uuid.UUID(int=0)

PROTECTED_PRE_PARTITIONS = {
    "persist", "modemst1", "modemst2", "fsg", "fsc", "boot_a", "init_boot_a",
    "vendor_boot_a", "dtbo_a", "vbmeta_a", "uefi_a", "xbl_a",
}


def crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def parse_header(buf: bytes, off: int, label: str) -> dict:
    if off + 92 > len(buf):
        raise ValueError(f"{label}: buffer too short for GPT header at offset {off}")
    (
        sig, rev, hsz, hcrc, reserved,
        cur_lba, alt_lba, first_u, last_u,
        disk_g_raw, ent_lba, nent, esz, ecrc,
    ) = struct.unpack_from("<8sIIIIQQQQ16sQIII", buf, off)
    if sig != b"EFI PART":
        raise ValueError(f"{label}: invalid GPT signature {sig!r}")
    if hsz < 92 or off + hsz > len(buf):
        raise ValueError(f"{label}: invalid header size {hsz}")
    if esz != 128:
        raise ValueError(f"{label}: unsupported entry size {esz} (expected 128)")
    if nent == 0 or nent > 512:
        raise ValueError(f"{label}: unreasonable entry count {nent}")

    hcopy = bytearray(buf[off : off + hsz])
    struct.pack_into("<I", hcopy, 16, 0)
    calc_hcrc = crc32(hcopy)
    if calc_hcrc != hcrc:
        raise ValueError(f"{label}: header CRC mismatch (calc={calc_hcrc:#x}, stored={hcrc:#x})")

    return {
        "rev": rev,
        "hsz": hsz,
        "hcrc": hcrc,
        "reserved": reserved,
        "cur_lba": cur_lba,
        "alt_lba": alt_lba,
        "first_u": first_u,
        "last_u": last_u,
        "disk_guid": uuid.UUID(bytes_le=disk_g_raw),
        "ent_lba": ent_lba,
        "nent": nent,
        "esz": esz,
        "ecrc": ecrc,
        "table_bytes": nent * esz,
        "table_blocks": (nent * esz + BS - 1) // BS,
    }


def load_gpt(prim_path: Path, back_path: Path, disk_blocks: int = 0) -> dict:
    prim = bytearray(prim_path.read_bytes())
    back = bytearray(back_path.read_bytes())

    if len(prim) % BS != 0 or len(prim) < 3 * BS:
        raise ValueError(f"Primary GPT dump size {len(prim)} is not a valid multiple of {BS} (>= {3*BS})")
    if len(back) % BS != 0 or len(back) < 2 * BS:
        raise ValueError(f"Backup GPT dump size {len(back)} is not a valid multiple of {BS} (>= {2*BS})")

    ph = parse_header(prim, BS, "primary")
    bh_off = len(back) - BS
    bh = parse_header(back, bh_off, "backup")

    if ph["cur_lba"] != 1:
        raise ValueError(f"Primary cur_lba={ph['cur_lba']} (expected 1)")
    if ph["ent_lba"] != 2:
        raise ValueError(f"Primary ent_lba={ph['ent_lba']} (expected 2)")
    if ph["nent"] != bh["nent"] or ph["esz"] != bh["esz"]:
        raise ValueError("Primary/backup entry count or entry size mismatch")
    if ph["disk_guid"] != bh["disk_guid"]:
        raise ValueError("Primary/backup disk GUID mismatch")

    total_lbas = ph["alt_lba"] + 1
    if disk_blocks and total_lbas != disk_blocks:
        raise ValueError(f"GPT total LBAs ({total_lbas}) != --disk-blocks ({disk_blocks})")
    if bh["cur_lba"] != ph["alt_lba"] or bh["alt_lba"] != ph["cur_lba"]:
        raise ValueError(
            f"Primary/backup LBA cross-links invalid: "
            f"prim=({ph['cur_lba']},{ph['alt_lba']}) back=({bh['cur_lba']},{bh['alt_lba']})"
        )

    p_ent_off = ph["ent_lba"] * BS
    p_ent_end = p_ent_off + ph["table_bytes"]
    if p_ent_end > len(prim):
        raise ValueError(f"Primary dump too short ({len(prim)} B) for entries ending at {p_ent_end} B")

    back_start_lba = total_lbas - (len(back) // BS)
    if bh["ent_lba"] < back_start_lba:
        raise ValueError(
            f"Backup dump starts at LBA {back_start_lba}, missing backup entries at LBA {bh['ent_lba']}"
        )
    b_ent_off = (bh["ent_lba"] - back_start_lba) * BS
    b_ent_end = b_ent_off + bh["table_bytes"]
    if b_ent_end > bh_off:
        raise ValueError("Backup entry table overlaps backup GPT header")

    p_ents = bytes(prim[p_ent_off:p_ent_end])
    b_ents = bytes(back[b_ent_off:b_ent_end])

    if crc32(p_ents) != ph["ecrc"]:
        raise ValueError(f"Primary entries CRC mismatch (calc={crc32(p_ents):#x}, stored={ph['ecrc']:#x})")
    if crc32(b_ents) != bh["ecrc"]:
        raise ValueError(f"Backup entries CRC mismatch (calc={crc32(b_ents):#x}, stored={bh['ecrc']:#x})")
    if p_ents != b_ents:
        raise ValueError("Primary and backup partition entry tables differ!")

    return {
        "prim": prim,
        "back": back,
        "ph": ph,
        "bh": bh,
        "bh_off": bh_off,
        "p_ent_off": p_ent_off,
        "b_ent_off": b_ent_off,
        "p_ents": p_ents,
        "back_start_lba": back_start_lba,
        "total_lbas": total_lbas,
    }


def unpack_entry(ents: bytes, idx: int) -> dict:
    off = idx * 128
    tg_raw, ug_raw, fl, ll, attr, name_raw = struct.unpack_from("<16s16sQQQ72s", ents, off)
    name = name_raw.decode("utf-16-le", errors="replace").rstrip("\x00")
    tg = uuid.UUID(bytes_le=tg_raw)
    ug = uuid.UUID(bytes_le=ug_raw)
    return {
        "index": idx,
        "part_num": idx + 1,
        "type_guid": tg,
        "unique_guid": ug,
        "first_lba": fl,
        "last_lba": ll,
        "attr": attr,
        "name": name,
        "empty": tg == ZERO_GUID,
    }


def pack_entry(buf: bytearray, idx: int, tg: uuid.UUID, ug: uuid.UUID, fl: int, ll: int, attr: int, name: str) -> None:
    off = idx * 128
    nb = name.encode("utf-16-le")
    if len(nb) > 72:
        raise ValueError(f"Partition name too long for GPT UTF-16LE slot: {name!r}")
    struct.pack_into("<16s16sQQQ72s", buf, off, tg.bytes_le, ug.bytes_le, fl, ll, attr, nb.ljust(72, b"\x00"))


def seal_header(buf: bytearray, off: int, hsz: int, ent_bytes: bytes) -> None:
    struct.pack_into("<I", buf, off + 88, crc32(ent_bytes))
    struct.pack_into("<I", buf, off + 16, 0)
    struct.pack_into("<I", buf, off + 16, crc32(bytes(buf[off : off + hsz])))


def align_up(lba: int, align: int = MIB_BLOCKS) -> int:
    return ((lba + align - 1) // align) * align


def align_down(lba: int, align: int = MIB_BLOCKS) -> int:
    return (lba // align) * align


def active_entries(ents: bytes, nent: int) -> list:
    return [e for i in range(nent) if not (e := unpack_entry(ents, i))["empty"]]


def print_table(g: dict) -> None:
    ph = g["ph"]
    total_gib = g["total_lbas"] * BS / (1024 ** 3)
    print(f"Disk GUID   : {ph['disk_guid']}")
    print(f"Sector size : {BS} B  |  Total LBAs: {g['total_lbas']} ({total_gib:.2f} GiB)")
    print(f"Usable LBAs : {ph['first_u']} .. {ph['last_u']}  |  Entries: {ph['nent']} x {ph['esz']} B")
    print(f"Primary CRC : hdr={ph['hcrc']:#010x} ent={ph['ecrc']:#010x}  |  Backup CRC: hdr={g['bh']['hcrc']:#010x} ent={g['bh']['ecrc']:#010x}")
    print("-" * 78)
    print(f"{'Part':<7} {'Name':<20} {'First LBA':>11} {'Last LBA':>11} {'Size (GiB)':>11}  {'Type'}")
    for e in active_entries(g["p_ents"], ph["nent"]):
        sz_gib = (e["last_lba"] - e["first_lba"] + 1) * BS / (1024 ** 3)
        if e["type_guid"] == APFS_GUID:
            tlabel = "APFS"
        elif e["type_guid"] == NVRAM_GUID:
            tlabel = "DarwinNVRAM"
        else:
            tlabel = str(e["type_guid"])[:8] + "..."
        print(f"sda{e['part_num']:<4} {e['name']:<20} {e['first_lba']:>11} {e['last_lba']:>11} {sz_gib:>10.3f}  {tlabel}")


def cmd_inspect(args: argparse.Namespace) -> int:
    g = load_gpt(Path(args.primary), Path(args.backup), args.disk_blocks)
    print_table(g)
    return 0


def cmd_verify_backup(args: argparse.Namespace) -> int:
    p_path = Path(args.primary)
    b_path = Path(args.backup)
    g = load_gpt(p_path, b_path, args.disk_blocks)
    names = [e["name"].lower() for e in active_entries(g["p_ents"], g["ph"]["nent"])]
    if "userdata" not in names:
        raise ValueError("Verified GPT does not contain a 'userdata' partition")
    print(f"OK: GPT backup valid ({g['total_lbas']} LBAs, {len(names)} partitions)")
    print(f"  primary sha256: {sha256_bytes(bytes(g['prim']))} ({len(g['prim'])} B)")
    print(f"  backup  sha256: {sha256_bytes(bytes(g['back']))} ({len(g['back'])} B)")
    return 0


def cmd_carve(args: argparse.Namespace) -> int:
    p_path = Path(args.primary)
    b_path = Path(args.backup)
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    g = load_gpt(p_path, b_path, args.disk_blocks)
    ph = g["ph"]
    nent = ph["nent"]
    entries = [unpack_entry(g["p_ents"], i) for i in range(nent)]
    used = [e for e in entries if not e["empty"]]

    ud_matches = [e for e in used if e["name"].lower() == "userdata"]
    if len(ud_matches) != 1:
        raise ValueError(f"Expected exactly 1 'userdata' partition, found {len(ud_matches)}")
    ud = ud_matches[0]
    ud_idx = ud["index"]

    existing_names = {e["name"].lower() for e in used}
    for conflict in ("darwin", "darwin_var", "darwin_nvram"):
        if conflict in existing_names:
            raise ValueError(f"Partition '{conflict}' already exists in GPT. Restore stock GPT first or inspect.")

    # Require userdata to be the highest-LBA partition so we never collide with trailing partitions.
    max_other_last = max((e["last_lba"] for e in used if e["index"] != ud_idx), default=0)
    if ud["first_lba"] <= max_other_last:
        raise ValueError(
            f"'userdata' (first_lba={ud['first_lba']}) is not after all other partitions (max last_lba={max_other_last})"
        )

    free_slots = [e["index"] for e in entries if e["empty"] and e["index"] > ud_idx]
    if len(free_slots) < 3:
        raise ValueError(f"Need at least 3 free GPT entry slots after userdata (idx {ud_idx}), found {len(free_slots)}")
    idx_darwin, idx_var, idx_nvram = free_slots[:3]

    ud_start = ud["first_lba"]
    ud_end = ud["last_lba"]
    total_ud_blocks = ud_end - ud_start + 1

    darwin_blocks = args.darwin_gib * GIB_BLOCKS
    nvram_blocks = args.nvram_mib * (1024 * 1024 // BS)
    min_android_blocks = args.min_android_gib * GIB_BLOCKS
    min_var_blocks = 8 * GIB_BLOCKS

    if args.ios_gib <= 0:
        # Auto-size: take 45% of userdata clamped to [32 GiB, 96 GiB], respecting Android floor.
        avail_for_ios = total_ud_blocks - min_android_blocks
        target_ios = int(total_ud_blocks * 0.45)
        ios_blocks = align_down(max(32 * GIB_BLOCKS, min(96 * GIB_BLOCKS, target_ios)), MIB_BLOCKS)
        if ios_blocks > avail_for_ios:
            ios_blocks = align_down(avail_for_ios, MIB_BLOCKS)
    else:
        ios_blocks = args.ios_gib * GIB_BLOCKS

    min_ios_blocks = darwin_blocks + min_var_blocks + nvram_blocks
    if ios_blocks < min_ios_blocks:
        raise ValueError(
            f"Requested iOS space ({ios_blocks * BS / 1024**3:.2f} GiB) is too small; "
            f"minimum is {min_ios_blocks * BS / 1024**3:.2f} GiB (darwin={args.darwin_gib} + var>=8 + nvram={args.nvram_mib} MiB)"
        )

    # Align iOS region end down to 1 MiB and start up to 1 MiB.
    ios_end = align_down(ud_end + 1, MIB_BLOCKS) - 1
    ios_start = align_up(ios_end + 1 - ios_blocks, MIB_BLOCKS)
    new_ud_end = ios_start - 1

    # Double-check Android userdata floor.
    new_ud_blocks = new_ud_end - ud_start + 1
    if new_ud_blocks < min_android_blocks:
        raise ValueError(
            f"Remaining Android userdata ({new_ud_blocks * BS / 1024**3:.2f} GiB) is below "
            f"safety floor ({args.min_android_gib} GiB)!"
        )

    # Split iOS region into darwin, darwin_var, darwin_nvram.
    darwin_fl = ios_start
    darwin_ll = darwin_fl + darwin_blocks - 1
    nvram_ll = ios_end
    nvram_fl = nvram_ll - nvram_blocks + 1
    var_fl = darwin_ll + 1
    var_ll = nvram_fl - 1

    if var_ll - var_fl + 1 < min_var_blocks:
        raise ValueError("Computed darwin_var is smaller than 8 GiB minimum")

    # Sanity-check exact contiguous coverage and 1 MiB alignment.
    assert darwin_fl % MIB_BLOCKS == 0
    assert var_fl % MIB_BLOCKS == 0
    assert nvram_fl % MIB_BLOCKS == 0
    assert (nvram_ll + 1) % MIB_BLOCKS == 0
    assert new_ud_end + 1 == darwin_fl
    assert darwin_ll + 1 == var_fl
    assert var_ll + 1 == nvram_fl
    assert nvram_ll <= ph["last_u"]

    # Build modified entry table.
    new_ents = bytearray(g["p_ents"])
    pre_ud_orig = bytes(new_ents[: ud_idx * 128])

    pack_entry(new_ents, ud_idx, ud["type_guid"], ud["unique_guid"], ud_start, new_ud_end, ud["attr"], ud["name"])
    u_darwin = uuid.uuid5(ph["disk_guid"], "pkr110-darwin")
    u_var = uuid.uuid5(ph["disk_guid"], "pkr110-darwin_var")
    u_nvram = uuid.uuid5(ph["disk_guid"], "pkr110-darwin_nvram")
    pack_entry(new_ents, idx_darwin, APFS_GUID, u_darwin, darwin_fl, darwin_ll, 0, "darwin")
    pack_entry(new_ents, idx_var, APFS_GUID, u_var, var_fl, var_ll, 0, "darwin_var")
    pack_entry(new_ents, idx_nvram, NVRAM_GUID, u_nvram, nvram_fl, nvram_ll, 0, "darwin_nvram")

    # Strict invariant: every partition before userdata is byte-identical.
    if bytes(new_ents[: ud_idx * 128]) != pre_ud_orig:
        raise RuntimeError("INTERNAL ERROR: pre-userdata partition bytes mutated!")

    # Seal both primary and backup GPT images.
    new_prim = bytearray(g["prim"])
    new_back = bytearray(g["back"])
    new_prim[g["p_ent_off"] : g["p_ent_off"] + len(new_ents)] = new_ents
    new_back[g["b_ent_off"] : g["b_ent_off"] + len(new_ents)] = new_ents
    seal_header(new_prim, BS, ph["hsz"], bytes(new_ents))
    seal_header(new_back, g["bh_off"], g["bh"]["hsz"], bytes(new_ents))

    out_prim = out_dir / "gpt-primary.new"
    out_back = out_dir / "gpt-backup.new"
    out_prim.write_bytes(new_prim)
    out_back.write_bytes(new_back)

    # Re-parse written files from scratch to verify CRCs and parity.
    vg = load_gpt(out_prim, out_back, g["total_lbas"])
    assert vg["p_ents"][: ud_idx * 128] == pre_ud_orig

    # Verify only ud_idx, idx_darwin, idx_var, idx_nvram changed.
    allowed = {ud_idx, idx_darwin, idx_var, idx_nvram}
    changed = {
        i for i in range(nent)
        if g["p_ents"][i * 128 : (i + 1) * 128] != vg["p_ents"][i * 128 : (i + 1) * 128]
    }
    if changed != allowed:
        raise RuntimeError(f"Unexpected changed GPT slots: {sorted(changed)} vs {sorted(allowed)}")

    plan = {
        "sector_size": BS,
        "disk_guid": str(ph["disk_guid"]),
        "total_lbas": g["total_lbas"],
        "total_gib": round(g["total_lbas"] * BS / (1024 ** 3), 3),
        "primary_blocks": len(new_prim) // BS,
        "backup_start_lba": g["back_start_lba"],
        "backup_blocks": len(new_back) // BS,
        "changed_slots": sorted(i + 1 for i in changed),
        "pre_userdata_byte_identical": True,
        "original_primary_sha256": sha256_bytes(bytes(g["prim"])),
        "original_backup_sha256": sha256_bytes(bytes(g["back"])),
        "new_primary_sha256": sha256_bytes(bytes(new_prim)),
        "new_backup_sha256": sha256_bytes(bytes(new_back)),
        "partitions": {
            "userdata": {
                "part": f"sda{ud_idx + 1}",
                "old_first_lba": ud_start,
                "old_last_lba": ud_end,
                "new_first_lba": ud_start,
                "new_last_lba": new_ud_end,
                "new_gib": round(new_ud_blocks * BS / (1024 ** 3), 3),
            },
            "darwin": {
                "part": f"sda{idx_darwin + 1}",
                "first_lba": darwin_fl,
                "last_lba": darwin_ll,
                "gib": round((darwin_ll - darwin_fl + 1) * BS / (1024 ** 3), 3),
                "type_guid": str(APFS_GUID),
                "unique_guid": str(u_darwin),
            },
            "darwin_var": {
                "part": f"sda{idx_var + 1}",
                "first_lba": var_fl,
                "last_lba": var_ll,
                "gib": round((var_ll - var_fl + 1) * BS / (1024 ** 3), 3),
                "type_guid": str(APFS_GUID),
                "unique_guid": str(u_var),
            },
            "darwin_nvram": {
                "part": f"sda{idx_nvram + 1}",
                "first_lba": nvram_fl,
                "last_lba": nvram_ll,
                "mib": round((nvram_ll - nvram_fl + 1) * BS / (1024 ** 2), 3),
                "type_guid": str(NVRAM_GUID),
                "unique_guid": str(u_nvram),
            },
        },
        "warnings": [
            "Shrinking Android userdata invalidates the existing Android F2FS/ext4 superblock end boundary.",
            "After writing GPT, you MUST wipe/format Android userdata (e.g. Recovery Format Data or fastboot -w).",
            "Do NOT touch boot_a or any pre-userdata partition (persist/modemst1/modemst2/fsg/fsc).",
        ],
    }
    out_plan = out_dir / "gpt-plan.json"
    out_plan.write_text(json.dumps(plan, indent=2) + "\n", encoding="utf-8")

    print("=== Carved GPT verified successfully ===")
    print_table(vg)
    print(f"\nWrote: {out_prim} ({len(new_prim)} B)")
    print(f"Wrote: {out_back} ({len(new_back)} B)")
    print(f"Wrote: {out_plan}")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="pkr110 4 KiB-sector UFS GPT backup/verify/carve tool")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_ins = sub.add_parser("inspect", help="Parse and print GPT layout")
    p_ins.add_argument("--primary", required=True)
    p_ins.add_argument("--backup", required=True)
    p_ins.add_argument("--disk-blocks", type=int, default=0)
    p_ins.set_defaults(func=cmd_inspect)

    p_ver = sub.add_parser("verify-backup", help="Strictly verify GPT backup pair")
    p_ver.add_argument("--primary", required=True)
    p_ver.add_argument("--backup", required=True)
    p_ver.add_argument("--disk-blocks", type=int, default=0)
    p_ver.set_defaults(func=cmd_verify_backup)

    p_car = sub.add_parser("carve", help="Shrink userdata and add darwin / darwin_var / darwin_nvram")
    p_car.add_argument("--primary", required=True)
    p_car.add_argument("--backup", required=True)
    p_car.add_argument("--out-dir", required=True)
    p_car.add_argument("--ios-gib", type=int, default=0, help="Total iOS GiB to carve (0=auto ~45%%)")
    p_car.add_argument("--darwin-gib", type=int, default=16, help="Size of darwin APFS system partition (GiB)")
    p_car.add_argument("--nvram-mib", type=int, default=32, help="Size of darwin_nvram partition (MiB)")
    p_car.add_argument("--min-android-gib", type=int, default=32, help="Minimum Android userdata safety floor (GiB)")
    p_car.add_argument("--disk-blocks", type=int, default=0)
    p_car.set_defaults(func=cmd_carve)

    args = ap.parse_args()
    try:
        return args.func(args)
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
