#!/usr/bin/env python3
import argparse
import hashlib
import struct
import sys
from pathlib import Path

_HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(_HERE))
import parse_pkr110_cam as p

HEADER = struct.Struct('<8s22I32s')
POWER = struct.Struct('<3I')
REGISTER = struct.Struct('<HHBBBBI')

ap = argparse.ArgumentParser(description='Export pkr110 front camera sensor module to RWCTAB03 .tab')
ap.add_argument('--input', type=Path, required=True, help='Path to com.qti.sensormodule.hummerFront.bin')
ap.add_argument('--output', type=Path, required=True, help='Output path for camera-ov20b-front-mode4.tab')
args = ap.parse_args()

FRONT_BIN = args.input
OUT_TAB = args.output

TARGET_BYTES = 6440  # Required by camera_test & libannibale-media.dylib (ANNIBALE_CAMERA_FRONT_PROFILE_BYTES)
MODE_IDX = 1         # 2304x1728 @ 30fps RAW10 4-lane D-PHY

data = FRONT_BIN.read_bytes()
rep = p.parse_v56(data)
mode = rep['resolutionInfo'][0]['resolutionData'][MODE_IDX]
stream = mode['streams'][0]

init_regs = rep['initSettings'][0]['initSetting']
mode_regs = mode['resSettings']
on_regs = rep['streamOnSettings']
off_regs = rep['streamOffSettings']

powers_up = rep['powerUpSequence']
powers_dn = rep['powerDownSequence']

def pack_regs(tbl):
    buf = bytearray()
    for s in tbl:
        buf += REGISTER.pack(s['registerAddr'], s['registerData'][0], 2, 1, 0, 0, s['delayUs'] or 0)
    return buf

payload = bytearray()
for seq in (powers_up, powers_dn):
    for e in seq:
        payload += POWER.pack(e['configType'], e['configValue'], e['delayMs'])

payload += pack_regs(init_regs)
payload += pack_regs(mode_regs)
payload += pack_regs(on_regs)
off_buf = pack_regs(off_regs)

# Calculate how many NOP (operation=0xff) entries to append to off_regs to match TARGET_BYTES=6440
cur_bytes = HEADER.size + len(payload) + len(off_buf)
assert cur_bytes <= TARGET_BYTES and (TARGET_BYTES - cur_bytes) % REGISTER.size == 0, f"bad size {cur_bytes}"
nop_count = (TARGET_BYTES - cur_bytes) // REGISTER.size
for _ in range(nop_count):
    off_buf += REGISTER.pack(0, 0, 0, 0, 0xff, 0, 0)
payload += off_buf

row_bytes = stream['width'] * 5 // 4
stride = (row_bytes + 15) & ~15
bayer = {1: 3, 2: 2, 3: 1, 4: 0}[mode['colorFilterArrangement']]

fields = (
    TARGET_BYTES,
    2,                          # sensor: 2 = front
    4,                          # mode: 4 (expected by libannibale-media & camera_test)
    stream['width'],
    stream['height'],
    stride,
    bayer,
    0x3210,                     # laneAssign from hummerFront cameraModuleData
    mode['laneCount'],
    mode['settleTimeNs'],
    stream['virtualChannel'][0],
    stream['dataType'],
    mode['outputPixelClock'],
    mode['lineLengthPixelClock'],
    mode['frameLengthLines'],
    round(mode['frameRate'] * 1000),
    len(init_regs),
    len(mode_regs),
    len(on_regs),
    len(off_regs) + nop_count,
    len(powers_up),
    len(powers_dn),
)

blob = HEADER.pack(b'RWCTAB03', *fields, bytes.fromhex(rep['source_sha256'])) + payload
assert len(blob) == TARGET_BYTES
OUT_TAB.parent.mkdir(parents=True, exist_ok=True)
OUT_TAB.write_bytes(blob)
digest = hashlib.sha256(blob).hexdigest()
print(f"Wrote {OUT_TAB} ({len(blob)} bytes, nops={nop_count})")
print(f"width={stream['width']} height={stream['height']} stride={stride} bayer={bayer} fps_milli={round(mode['frameRate']*1000)}")
print(f"settle={mode['settleTimeNs']} lanes={mode['laneCount']} pclk={mode['outputPixelClock']} ll={mode['lineLengthPixelClock']} fl={mode['frameLengthLines']}")
print(f"SHA256={digest}")
print("C bytes:", ", ".join(f"0x{bytes.fromhex(digest)[i]:02x}" for i in range(32)))
