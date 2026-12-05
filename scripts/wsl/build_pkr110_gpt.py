#!/usr/bin/env python3
import hashlib
import os
import struct
import uuid
import zlib
from pathlib import Path

BS = 4096
APFS_GUID = uuid.UUID("7c3457ef-0000-11aa-aa11-00306543ecac")
NVRAM_GUID = uuid.UUID("7bf9472d-0d95-5e78-921b-9dcd5f9c61fa")

BK_DIR = Path("/mnt/c/Users/Administrator/Documents/deepseek-harness/default-workspace/hakios-pkr110-handoff/phone/gpt-backup-20261202")
prim_raw = bytearray((BK_DIR / "gpt-primary.live").read_bytes())
back_raw = bytearray((BK_DIR / "gpt-backup.live").read_bytes())

assert len(prim_raw) == 6 * BS, f"expected 24576 got {len(prim_raw)}"
assert len(back_raw) == 5 * BS, f"expected 20480 got {len(back_raw)}"

def parse_hdr(buf, off):
    sig, rev, hsz, hcrc, res, cur_lba, alt_lba, first_u, last_u, disk_g, ent_lba, nent, esz, ecrc = \
        struct.unpack_from("<8sIIIIQQQQ16sQIII", buf, off)
    assert sig == b"EFI PART", f"bad sig {sig!r}"
    assert hsz == 92 and esz == 128
    # Verify header CRC
    hdr_copy = bytearray(buf[off:off+hsz])
    struct.pack_into("<I", hdr_copy, 16, 0)
    calc = zlib.crc32(hdr_copy) & 0xFFFFFFFF
    assert calc == hcrc, f"header CRC mismatch: {calc:#x} != {hcrc:#x}"
    return {
        "hsz": hsz, "cur_lba": cur_lba, "alt_lba": alt_lba,
        "first_u": first_u, "last_u": last_u, "disk_g": uuid.UUID(bytes_le=disk_g),
        "ent_lba": ent_lba, "nent": nent, "esz": esz, "ecrc": ecrc,
    }

ph = parse_hdr(prim_raw, BS)
bh = parse_hdr(back_raw, 4 * BS)
print(f"Primary GPT: cur={ph['cur_lba']} alt={ph['alt_lba']} usable={ph['first_u']}..{ph['last_u']} ent_lba={ph['ent_lba']} nent={ph['nent']}")
print(f"Backup  GPT: cur={bh['cur_lba']} alt={bh['alt_lba']} usable={bh['first_u']}..{bh['last_u']} ent_lba={bh['ent_lba']} nent={bh['nent']}")

assert ph["cur_lba"] == 1 and ph["ent_lba"] == 2 and ph["nent"] == 32
assert bh["cur_lba"] == 61706239 and bh["ent_lba"] == 61706235 and bh["nent"] == 32

ent_bytes = ph["nent"] * ph["esz"]  # 32 * 128 = 4096 (1 block!)
prim_ents = bytearray(prim_raw[2 * BS : 2 * BS + ent_bytes])
back_ents = bytearray(back_raw[0 : ent_bytes])

assert (zlib.crc32(prim_ents) & 0xFFFFFFFF) == ph["ecrc"], "primary entries CRC mismatch"
assert (zlib.crc32(back_ents) & 0xFFFFFFFF) == bh["ecrc"], "backup entries CRC mismatch"

def unpack_entry(buf, idx):
    off = idx * 128
    tg, ug, fl, ll, attr, name_raw = struct.unpack_from("<16s16sQQQ72s", buf, off)
    name = name_raw.decode("utf-16-le").rstrip("\x00")
    return uuid.UUID(bytes_le=tg), uuid.UUID(bytes_le=ug), fl, ll, attr, name

def pack_entry(buf, idx, tg, ug, fl, ll, attr, name):
    off = idx * 128
    nb = name.encode("utf-16-le")
    assert len(nb) <= 72
    nb = nb.ljust(72, b"\x00")
    struct.pack_into("<16s16sQQQ72s", buf, off, tg.bytes_le, ug.bytes_le, fl, ll, attr, nb)

print("\n=== Existing partitions ===")
for i in range(ph["nent"]):
    tg, ug, fl, ll, attr, name = unpack_entry(prim_ents, i)
    if tg.int != 0:
        print(f"  sda{i+1:2d}: {name:20s} {fl:9d}..{ll:9d} ({(ll-fl+1)*BS/1024**3:7.3f} GiB)")

# Strict safety assertions on existing layout
tg15, _, fl15, ll15, _, n15 = unpack_entry(prim_ents, 14)
tg16, _, fl16, ll16, _, n16 = unpack_entry(prim_ents, 15)
assert n15 == "userdata" and fl15 == 3806241 and ll15 == 53317375, f"unexpected sda15: {n15} {fl15}..{ll15}"
assert n16 == "unixnu" and fl16 == 53317376 and ll16 == 61705983, f"unexpected sda16: {n16} {fl16}..{ll16}"
for i in range(16, ph["nent"]):
    assert prim_ents[i*128:(i+1)*128] == b"\x00" * 128, f"slot {i+1} not empty"
    assert back_ents[i*128:(i+1)*128] == b"\x00" * 128, f"backup slot {i+1} not empty"

# Save original sda1..sda15 entries for strict byte-identical check
orig_p_1_15 = bytes(prim_ents[0 : 15 * 128])
orig_b_1_15 = bytes(back_ents[0 : 15 * 128])

# Deterministic unique GUIDs derived from disk GUID + partition name
u_darwin = uuid.uuid5(ph["disk_g"], "pkr110-darwin")
u_var    = uuid.uuid5(ph["disk_g"], "pkr110-darwin_var")
u_nvram  = uuid.uuid5(ph["disk_g"], "pkr110-darwin_nvram")

new_parts = [
    (15, APFS_GUID,  u_darwin, 53317376, 57511679, 0, "darwin"),
    (16, APFS_GUID,  u_var,    57511680, 61697791, 0, "darwin_var"),
    (17, NVRAM_GUID, u_nvram,  61697792, 61705983, 0, "darwin_nvram"),
]

# Verify contiguous exact coverage of old sda16 (53317376..61705983)
assert new_parts[0][3] == 53317376
assert new_parts[0][4] + 1 == new_parts[1][3]
assert new_parts[1][4] + 1 == new_parts[2][3]
assert new_parts[2][4] == 61705983
assert (new_parts[0][4] - new_parts[0][3] + 1) == 16 * 1024**3 // BS
assert (new_parts[2][4] - new_parts[2][3] + 1) == 32 * 1024**2 // BS

for ents in (prim_ents, back_ents):
    for idx, tg, ug, fl, ll, attr, name in new_parts:
        pack_entry(ents, idx, tg, ug, fl, ll, attr, name)

# Assert sda1..sda15 untouched byte-for-byte!
assert bytes(prim_ents[0 : 15 * 128]) == orig_p_1_15
assert bytes(back_ents[0 : 15 * 128]) == orig_b_1_15

# Update entries and recompute CRCs
def update_gpt(buf, hdr_off, ent_off, ents):
    buf[ent_off : ent_off + len(ents)] = ents
    ecrc = zlib.crc32(ents) & 0xFFFFFFFF
    struct.pack_into("<I", buf, hdr_off + 88, ecrc)
    struct.pack_into("<I", buf, hdr_off + 16, 0)
    hcrc = zlib.crc32(buf[hdr_off : hdr_off + 92]) & 0xFFFFFFFF
    struct.pack_into("<I", buf, hdr_off + 16, hcrc)

prim_new = bytearray(prim_raw)
back_new = bytearray(back_raw)
update_gpt(prim_new, BS, 2 * BS, prim_ents)
update_gpt(back_new, 4 * BS, 0, back_ents)

# Re-verify headers and CRCs
ph2 = parse_hdr(prim_new, BS)
bh2 = parse_hdr(back_new, 4 * BS)
assert (zlib.crc32(prim_new[2*BS:2*BS+ent_bytes]) & 0xFFFFFFFF) == ph2["ecrc"]
assert (zlib.crc32(back_new[0:ent_bytes]) & 0xFFFFFFFF) == bh2["ecrc"]
assert prim_new[0:BS] == prim_raw[0:BS], "MBR must be byte-identical"

(BK_DIR / "gpt-primary.new").write_bytes(prim_new)
(BK_DIR / "gpt-backup.new").write_bytes(back_new)

print("\n=== New partitions 15..18 ===")
for i in range(14, 18):
    tg, ug, fl, ll, attr, name = unpack_entry(prim_new[2*BS:2*BS+ent_bytes], i)
    print(f"  sda{i+1:2d}: {name:14s} {fl:9d}..{ll:9d} blocks={ll-fl+1:7d} ({(ll-fl+1)*BS/1024**3:7.3f} GiB) type={tg}")

print("\nSHA256 gpt-primary.new:", hashlib.sha256(prim_new).hexdigest())
print("SHA256 gpt-backup.new :", hashlib.sha256(back_new).hexdigest())
print("VERIFIED: sda1..sda15 & MBR are 100% byte-identical!")
