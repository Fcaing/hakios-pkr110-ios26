#!/usr/bin/env python3
"""
pkr110_gpt_tool.py — 一加 Ace 5 Pro (pkr110 / SM8750, 256 GB / 512 GB / 1 TB)
通用 4 KiB 扇区 UFS GPT 检查、备份校验与 userdata 缩容工具。

子命令：
  inspect        解析并校验主/备 GPT 备份，打印完整分区表。
  verify-backup  严格校验 GPT 文件头、分区项表、CRC32 与主备一致性。
  carve          缩容安卓 userdata 并创建 1 MiB 对齐的 darwin / darwin_var / darwin_nvram
                 分区，输出 gpt-primary.new、gpt-backup.new 与 gpt-plan.json
                 （绝不直接修改任何真实块设备）。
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
MIB_BLOCKS = (1024 * 1024) // BS   # 每 1 MiB = 256 个 4 KiB 块
GIB_BLOCKS = (1024 ** 3) // BS     # 每 1 GiB = 262144 个 4 KiB 块

APFS_GUID = uuid.UUID("7c3457ef-0000-11aa-aa11-00306543ecac")
NVRAM_GUID = uuid.UUID("7bf9472d-0d95-5e78-921b-9dcd5f9c61fa")
ZERO_GUID = uuid.UUID(int=0)


def crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def parse_header(buf: bytes, off: int, label: str) -> dict:
    if off + 92 > len(buf):
        raise ValueError(f"{label}: 缓冲区过短，无法在偏移 {off} 读取 GPT 头")
    (
        sig, rev, hsz, hcrc, reserved,
        cur_lba, alt_lba, first_u, last_u,
        disk_g_raw, ent_lba, nent, esz, ecrc,
    ) = struct.unpack_from("<8sIIIIQQQQ16sQIII", buf, off)
    if sig != b"EFI PART":
        raise ValueError(f"{label}: 非法 GPT 签名 {sig!r}（预期 b'EFI PART'）")
    if hsz < 92 or off + hsz > len(buf):
        raise ValueError(f"{label}: 非法 GPT 头长度 {hsz}")
    if esz != 128:
        raise ValueError(f"{label}: 不支持的分区项大小 {esz}（预期 128 字节）")
    if nent == 0 or nent > 512:
        raise ValueError(f"{label}: 异常的分区项数量 {nent}")

    hcopy = bytearray(buf[off : off + hsz])
    struct.pack_into("<I", hcopy, 16, 0)
    calc_hcrc = crc32(hcopy)
    if calc_hcrc != hcrc:
        raise ValueError(f"{label}: GPT 头 CRC32 校验不匹配 (计算={calc_hcrc:#x}, 存储={hcrc:#x})")

    return {
        "rev": rev, "hsz": hsz, "hcrc": hcrc, "reserved": reserved,
        "cur_lba": cur_lba, "alt_lba": alt_lba, "first_u": first_u, "last_u": last_u,
        "disk_guid": uuid.UUID(bytes_le=disk_g_raw), "ent_lba": ent_lba,
        "nent": nent, "esz": esz, "ecrc": ecrc,
        "table_bytes": nent * esz,
        "table_blocks": (nent * esz + BS - 1) // BS,
    }


def load_gpt(prim_path: Path, back_path: Path, disk_blocks: int = 0) -> dict:
    prim = bytearray(prim_path.read_bytes())
    back = bytearray(back_path.read_bytes())

    if len(prim) % BS != 0 or len(prim) < 3 * BS:
        raise ValueError(f"主 GPT 文件大小 {len(prim)} 不是合法的 {BS} 字节倍数（至少 {3*BS}）")
    if len(back) % BS != 0 or len(back) < 2 * BS:
        raise ValueError(f"备 GPT 文件大小 {len(back)} 不是合法的 {BS} 字节倍数（至少 {2*BS}）")

    ph = parse_header(prim, BS, "主 GPT")
    bh_off = len(back) - BS
    bh = parse_header(back, bh_off, "备 GPT")

    if ph["cur_lba"] != 1:
        raise ValueError(f"主 GPT cur_lba={ph['cur_lba']}（预期 1）")
    if ph["ent_lba"] != 2:
        raise ValueError(f"主 GPT ent_lba={ph['ent_lba']}（预期 2）")
    if ph["nent"] != bh["nent"] or ph["esz"] != bh["esz"]:
        raise ValueError("主/备 GPT 分区项数量或大小不一致")
    if ph["disk_guid"] != bh["disk_guid"]:
        raise ValueError("主/备 GPT 磁盘 GUID 不一致")

    total_lbas = ph["alt_lba"] + 1
    if disk_blocks and total_lbas != disk_blocks:
        raise ValueError(f"GPT 总块数 ({total_lbas}) 与 --disk-blocks ({disk_blocks}) 不匹配")
    if bh["cur_lba"] != ph["alt_lba"] or bh["alt_lba"] != ph["cur_lba"]:
        raise ValueError(
            f"主/备 GPT 互相指向的 LBA 无效: "
            f"主=({ph['cur_lba']},{ph['alt_lba']}) 备=({bh['cur_lba']},{bh['alt_lba']})"
        )

    p_ent_off = ph["ent_lba"] * BS
    p_ent_end = p_ent_off + ph["table_bytes"]
    if p_ent_end > len(prim):
        raise ValueError(f"主 GPT 文件过短（{len(prim)} B），无法容纳结束于 {p_ent_end} B 的分区项表")

    back_start_lba = total_lbas - (len(back) // BS)
    if bh["ent_lba"] < back_start_lba:
        raise ValueError(
            f"备 GPT 起始于 LBA {back_start_lba}，缺少位于 LBA {bh['ent_lba']} 的备份分区项表"
        )
    b_ent_off = (bh["ent_lba"] - back_start_lba) * BS
    b_ent_end = b_ent_off + bh["table_bytes"]
    if b_ent_end > bh_off:
        raise ValueError("备 GPT 分区项表与备 GPT 头发生重叠")

    p_ents = bytes(prim[p_ent_off:p_ent_end])
    b_ents = bytes(back[b_ent_off:b_ent_end])

    if crc32(p_ents) != ph["ecrc"]:
        raise ValueError(f"主 GPT 分区项表 CRC32 不匹配 (计算={crc32(p_ents):#x}, 存储={ph['ecrc']:#x})")
    if crc32(b_ents) != bh["ecrc"]:
        raise ValueError(f"备 GPT 分区项表 CRC32 不匹配 (计算={crc32(b_ents):#x}, 存储={bh['ecrc']:#x})")
    if p_ents != b_ents:
        raise ValueError("主 GPT 与备 GPT 的分区项表内容不一致！")

    return {
        "prim": prim, "back": back, "ph": ph, "bh": bh,
        "bh_off": bh_off, "p_ent_off": p_ent_off, "b_ent_off": b_ent_off,
        "p_ents": p_ents, "back_start_lba": back_start_lba, "total_lbas": total_lbas,
    }


def unpack_entry(ents: bytes, idx: int) -> dict:
    off = idx * 128
    tg_raw, ug_raw, fl, ll, attr, name_raw = struct.unpack_from("<16s16sQQQ72s", ents, off)
    name = name_raw.decode("utf-16-le", errors="replace").rstrip("\x00")
    tg = uuid.UUID(bytes_le=tg_raw)
    ug = uuid.UUID(bytes_le=ug_raw)
    return {
        "index": idx, "part_num": idx + 1, "type_guid": tg, "unique_guid": ug,
        "first_lba": fl, "last_lba": ll, "attr": attr, "name": name,
        "empty": tg == ZERO_GUID,
    }


def pack_entry(buf: bytearray, idx: int, tg: uuid.UUID, ug: uuid.UUID, fl: int, ll: int, attr: int, name: str) -> None:
    off = idx * 128
    nb = name.encode("utf-16-le")
    if len(nb) > 72:
        raise ValueError(f"分区名称过长（超出 GPT UTF-16LE 72 字节限制）: {name!r}")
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
    print(f"磁盘 GUID   : {ph['disk_guid']}")
    print(f"扇区大小    : {BS} B  |  总 LBA 数: {g['total_lbas']} ({total_gib:.2f} GiB)")
    print(f"可用 LBA    : {ph['first_u']} .. {ph['last_u']}  |  分区项: {ph['nent']} x {ph['esz']} B")
    print(f"主 GPT CRC  : 头={ph['hcrc']:#010x} 表={ph['ecrc']:#010x}  |  备 GPT CRC: 头={g['bh']['hcrc']:#010x} 表={g['bh']['ecrc']:#010x}")
    print("-" * 78)
    print(f"{'分区':<7} {'名称':<20} {'起始 LBA':>11} {'结束 LBA':>11} {'容量 (GiB)':>11}  {'类型'}")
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
        raise ValueError("校验通过的 GPT 中未找到 'userdata' 分区")
    if getattr(args, "require_stock", False):
        darwin_hits = [n for n in names if n in ("darwin", "darwin_var", "darwin_nvram")]
        if darwin_hits:
            raise ValueError(f"该 GPT 仍包含 iOS 分区 {darwin_hits}，不是原厂 GPT！")
    print(f"OK: GPT 备份校验通过（共 {g['total_lbas']} 个 LBA，{len(names)} 个分区）")
    print(f"  主 GPT SHA-256: {sha256_bytes(bytes(g['prim']))} ({len(g['prim'])} B)")
    print(f"  备 GPT SHA-256: {sha256_bytes(bytes(g['back']))} ({len(g['back'])} B)")
    return 0


def cmd_uncarve(args: argparse.Namespace) -> int:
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
        raise ValueError(f"预期恰好存在 1 个 'userdata' 分区，实际找到 {len(ud_matches)} 个")
    ud = ud_matches[0]
    ud_idx = ud["index"]

    darwin_names = {"darwin", "darwin_var", "darwin_nvram"}
    darwin_entries = [e for e in used if e["name"].lower() in darwin_names]
    darwin_indices = {e["index"] for e in darwin_entries}

    for e in used:
        if e["index"] == ud_idx or e["index"] in darwin_indices:
            continue
        if e["index"] > ud_idx or e["first_lba"] > ud["last_lba"]:
            raise ValueError(
                f"检测到 userdata 之后存在非 iOS 分区 '{e['name']}' (sda{e['part_num']}, "
                f"LBA {e['first_lba']}..{e['last_lba']})，已安全拒绝自动 uncarve！"
            )

    for d in darwin_entries:
        if d["index"] <= ud_idx or d["first_lba"] <= ud["last_lba"]:
            raise ValueError(
                f"iOS 分区 '{d['name']}' (sda{d['part_num']}, LBA {d['first_lba']}..{d['last_lba']}) "
                f"未位于 userdata (sda{ud['part_num']}, last={ud['last_lba']}) 之后，已安全拒绝！"
            )

    old_ud_end = ud["last_lba"]
    new_ud_end = ph["last_u"]
    out_plan = out_dir / "gpt-restore-plan.json"

    if not darwin_entries and old_ud_end == new_ud_end:
        plan = {
            "already_stock": True,
            "sector_size": BS,
            "disk_guid": str(ph["disk_guid"]),
            "total_lbas": g["total_lbas"],
            "removed_partitions": [],
            "userdata": {
                "part": f"sda{ud_idx + 1}",
                "old_last_lba": old_ud_end,
                "new_last_lba": new_ud_end,
            },
        }
        out_plan.write_text(json.dumps(plan, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        print("OK: 当前 GPT 已是原厂状态（无 darwin* 分区且 userdata 已达末尾），无需写入。")
        return 0

    new_ents = bytearray(g["p_ents"])
    pre_ud_orig = bytes(new_ents[: ud_idx * 128])

    pack_entry(new_ents, ud_idx, ud["type_guid"], ud["unique_guid"], ud["first_lba"], new_ud_end, ud["attr"], ud["name"])
    for d in darwin_entries:
        off = d["index"] * 128
        new_ents[off : off + 128] = b"\x00" * 128

    if bytes(new_ents[: ud_idx * 128]) != pre_ud_orig:
        raise RuntimeError("内部错误：userdata 之前的受保护分区字节被意外修改！")

    new_prim = bytearray(g["prim"])
    new_back = bytearray(g["back"])
    new_prim[g["p_ent_off"] : g["p_ent_off"] + len(new_ents)] = new_ents
    new_back[g["b_ent_off"] : g["b_ent_off"] + len(new_ents)] = new_ents
    seal_header(new_prim, BS, ph["hsz"], bytes(new_ents))
    seal_header(new_back, g["bh_off"], g["bh"]["hsz"], bytes(new_ents))

    out_prim = out_dir / "gpt-primary.stock"
    out_back = out_dir / "gpt-backup.stock"
    out_prim.write_bytes(new_prim)
    out_back.write_bytes(new_back)

    vg = load_gpt(out_prim, out_back, g["total_lbas"])
    assert vg["p_ents"][: ud_idx * 128] == pre_ud_orig
    allowed = {ud_idx} | darwin_indices
    changed = {
        i for i in range(nent)
        if g["p_ents"][i * 128 : (i + 1) * 128] != vg["p_ents"][i * 128 : (i + 1) * 128]
    }
    if changed != allowed:
        raise RuntimeError(f"检测到预期外的改动槽位: {sorted(changed)} vs {sorted(allowed)}")

    plan = {
        "already_stock": False,
        "sector_size": BS,
        "disk_guid": str(ph["disk_guid"]),
        "total_lbas": g["total_lbas"],
        "primary_blocks": len(new_prim) // BS,
        "backup_start_lba": g["back_start_lba"],
        "backup_blocks": len(new_back) // BS,
        "changed_slots": sorted(i + 1 for i in changed),
        "pre_userdata_byte_identical": True,
        "removed_partitions": [d["name"] for d in darwin_entries],
        "userdata": {
            "part": f"sda{ud_idx + 1}",
            "first_lba": ud["first_lba"],
            "old_last_lba": old_ud_end,
            "new_last_lba": new_ud_end,
            "old_gib": round((old_ud_end - ud["first_lba"] + 1) * BS / (1024 ** 3), 3),
            "new_gib": round((new_ud_end - ud["first_lba"] + 1) * BS / (1024 ** 3), 3),
        },
        "new_primary_sha256": sha256_bytes(bytes(new_prim)),
        "new_backup_sha256": sha256_bytes(bytes(new_back)),
    }
    out_plan.write_text(json.dumps(plan, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    print("=== 原厂 GPT（uncarve 方案）已生成并复验通过 ===")
    print(f"  移除 iOS 分区 : {', '.join(d['name'] for d in darwin_entries) or '无'}")
    print(f"  userdata 扩展 : {plan['userdata']['old_gib']} GiB -> {plan['userdata']['new_gib']} GiB（保留数据，起始 LBA 不变）")
    print_table(vg)
    print(f"\n已写入: {out_prim} ({len(new_prim)} B)")
    print(f"已写入: {out_back} ({len(new_back)} B)")
    print(f"已写入: {out_plan}")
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
        raise ValueError(f"预期恰好存在 1 个 'userdata' 分区，实际找到 {len(ud_matches)} 个")
    ud = ud_matches[0]
    ud_idx = ud["index"]

    existing_names = {e["name"].lower() for e in used}
    for conflict in ("darwin", "darwin_var", "darwin_nvram"):
        if conflict in existing_names:
            raise ValueError(f"GPT 中已存在分区 '{conflict}'！请先恢复原厂 GPT 或使用 inspect 检查。")

    max_other_last = max((e["last_lba"] for e in used if e["index"] != ud_idx), default=0)
    if ud["first_lba"] <= max_other_last:
        raise ValueError(
            f"'userdata' (起始 LBA={ud['first_lba']}) 不在所有其他分区之后 (其他最大结束 LBA={max_other_last})，拒绝操作以防覆盖"
        )

    free_slots = [e["index"] for e in entries if e["empty"] and e["index"] > ud_idx]
    if len(free_slots) < 3:
        raise ValueError(f"userdata 之后至少需要 3 个空闲 GPT 槽位，当前仅剩 {len(free_slots)} 个")
    idx_darwin, idx_var, idx_nvram = free_slots[:3]

    ud_start = ud["first_lba"]
    ud_end = ud["last_lba"]
    total_ud_blocks = ud_end - ud_start + 1

    darwin_blocks = args.darwin_gib * GIB_BLOCKS
    nvram_blocks = args.nvram_mib * (1024 * 1024 // BS)
    min_android_blocks = args.min_android_gib * GIB_BLOCKS
    min_var_blocks = 8 * GIB_BLOCKS

    if args.ios_gib <= 0:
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
            f"请求的 iOS 空间 ({ios_blocks * BS / 1024**3:.2f} GiB) 过小；"
            f"最小需要 {min_ios_blocks * BS / 1024**3:.2f} GiB（darwin={args.darwin_gib} + var≥8 + nvram={args.nvram_mib} MiB）"
        )

    ios_end = align_down(ud_end + 1, MIB_BLOCKS) - 1
    ios_start = align_up(ios_end + 1 - ios_blocks, MIB_BLOCKS)
    new_ud_end = ios_start - 1

    new_ud_blocks = new_ud_end - ud_start + 1
    if new_ud_blocks < min_android_blocks:
        raise ValueError(
            f"缩容后剩余安卓 userdata ({new_ud_blocks * BS / 1024**3:.2f} GiB) "
            f"低于安全下限 ({args.min_android_gib} GiB)，已拦截！"
        )

    darwin_fl = ios_start
    darwin_ll = darwin_fl + darwin_blocks - 1
    nvram_ll = ios_end
    nvram_fl = nvram_ll - nvram_blocks + 1
    var_fl = darwin_ll + 1
    var_ll = nvram_fl - 1

    if var_ll - var_fl + 1 < min_var_blocks:
        raise ValueError("计算得到的 darwin_var 小于最小 8 GiB 要求")

    assert darwin_fl % MIB_BLOCKS == 0
    assert var_fl % MIB_BLOCKS == 0
    assert nvram_fl % MIB_BLOCKS == 0
    assert (nvram_ll + 1) % MIB_BLOCKS == 0
    assert new_ud_end + 1 == darwin_fl
    assert darwin_ll + 1 == var_fl
    assert var_ll + 1 == nvram_fl
    assert nvram_ll <= ph["last_u"]

    new_ents = bytearray(g["p_ents"])
    pre_ud_orig = bytes(new_ents[: ud_idx * 128])

    pack_entry(new_ents, ud_idx, ud["type_guid"], ud["unique_guid"], ud_start, new_ud_end, ud["attr"], ud["name"])
    u_darwin = uuid.uuid5(ph["disk_guid"], "pkr110-darwin")
    u_var = uuid.uuid5(ph["disk_guid"], "pkr110-darwin_var")
    u_nvram = uuid.uuid5(ph["disk_guid"], "pkr110-darwin_nvram")
    pack_entry(new_ents, idx_darwin, APFS_GUID, u_darwin, darwin_fl, darwin_ll, 0, "darwin")
    pack_entry(new_ents, idx_var, APFS_GUID, u_var, var_fl, var_ll, 0, "darwin_var")
    pack_entry(new_ents, idx_nvram, NVRAM_GUID, u_nvram, nvram_fl, nvram_ll, 0, "darwin_nvram")

    if bytes(new_ents[: ud_idx * 128]) != pre_ud_orig:
        raise RuntimeError("内部错误：userdata 之前的受保护分区字节被意外修改！")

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

    vg = load_gpt(out_prim, out_back, g["total_lbas"])
    assert vg["p_ents"][: ud_idx * 128] == pre_ud_orig

    allowed = {ud_idx, idx_darwin, idx_var, idx_nvram}
    changed = {
        i for i in range(nent)
        if g["p_ents"][i * 128 : (i + 1) * 128] != vg["p_ents"][i * 128 : (i + 1) * 128]
    }
    if changed != allowed:
        raise RuntimeError(f"检测到预期外的改动槽位: {sorted(changed)} vs {sorted(allowed)}")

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
                "old_first_lba": ud_start, "old_last_lba": ud_end,
                "new_first_lba": ud_start, "new_last_lba": new_ud_end,
                "new_blocks": new_ud_blocks,
                "new_gib": round(new_ud_blocks * BS / (1024 ** 3), 3),
            },
            "darwin": {
                "part": f"sda{idx_darwin + 1}",
                "first_lba": darwin_fl, "last_lba": darwin_ll,
                "gib": round((darwin_ll - darwin_fl + 1) * BS / (1024 ** 3), 3),
                "type_guid": str(APFS_GUID), "unique_guid": str(u_darwin),
            },
            "darwin_var": {
                "part": f"sda{idx_var + 1}",
                "first_lba": var_fl, "last_lba": var_ll,
                "gib": round((var_ll - var_fl + 1) * BS / (1024 ** 3), 3),
                "type_guid": str(APFS_GUID), "unique_guid": str(u_var),
            },
            "darwin_nvram": {
                "part": f"sda{idx_nvram + 1}",
                "first_lba": nvram_fl, "last_lba": nvram_ll,
                "mib": round((nvram_ll - nvram_fl + 1) * BS / (1024 ** 2), 3),
                "type_guid": str(NVRAM_GUID), "unique_guid": str(u_nvram),
            },
        },
        "warnings": [
            "无损缩容必须在已解密且关闭 MTP 的 TWRP 中先运行 f2fs-shrink（F2FS_IOC_RESIZE_FS）并干净卸载 /data，再写入新 GPT。",
            "按 TWRP 流程先缩 F2FS 再改 GPT 可保留安卓应用与数据，无需格式化 userdata；写入 GPT 前切勿重启以免 fs_mgr 自动扩回。",
            "严禁修改 boot_a 或任何 userdata 之前的校准分区（persist/modemst1/modemst2/fsg/fsc）。",
        ],
    }
    out_plan = out_dir / "gpt-plan.json"
    out_plan.write_text(json.dumps(plan, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    print("=== 缩容 GPT 已生成并复验通过 ===")
    print_table(vg)
    print(f"\n已写入: {out_prim} ({len(new_prim)} B)")
    print(f"已写入: {out_back} ({len(new_back)} B)")
    print(f"已写入: {out_plan}")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="pkr110 4 KiB 扇区 UFS GPT 备份/校验/缩容工具")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_ins = sub.add_parser("inspect", help="解析并打印 GPT 分区表")
    p_ins.add_argument("--primary", required=True)
    p_ins.add_argument("--backup", required=True)
    p_ins.add_argument("--disk-blocks", type=int, default=0)
    p_ins.set_defaults(func=cmd_inspect)

    p_ver = sub.add_parser("verify-backup", help="严格校验主/备 GPT 备份")
    p_ver.add_argument("--primary", required=True)
    p_ver.add_argument("--backup", required=True)
    p_ver.add_argument("--disk-blocks", type=int, default=0)
    p_ver.add_argument("--require-stock", action="store_true", help="要求不包含 darwin / darwin_var / darwin_nvram 分区")
    p_ver.set_defaults(func=cmd_verify_backup)

    p_unc = sub.add_parser("uncarve", help="安全移除 darwin* 分区并将 userdata 扩回末尾（保留数据）")
    p_unc.add_argument("--primary", required=True)
    p_unc.add_argument("--backup", required=True)
    p_unc.add_argument("--out-dir", required=True)
    p_unc.add_argument("--disk-blocks", type=int, default=0)
    p_unc.set_defaults(func=cmd_uncarve)

    p_car = sub.add_parser("carve", help="缩容 userdata 并添加 darwin / darwin_var / darwin_nvram")
    p_car.add_argument("--primary", required=True)
    p_car.add_argument("--backup", required=True)
    p_car.add_argument("--out-dir", required=True)
    p_car.add_argument("--ios-gib", type=int, default=0, help="划给 iOS 的总容量 GiB（0=自动约 45%%）")
    p_car.add_argument("--darwin-gib", type=int, default=16, help="darwin APFS 系统分区容量 GiB")
    p_car.add_argument("--nvram-mib", type=int, default=32, help="darwin_nvram 分区容量 MiB")
    p_car.add_argument("--min-android-gib", type=int, default=32, help="安卓 userdata 安全保底容量 GiB")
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
