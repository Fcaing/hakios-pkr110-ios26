#!/usr/bin/env python3
import argparse
import hashlib
import struct
from pathlib import Path

ap = argparse.ArgumentParser(description='Derive back camera alias .tab from front .tab')
ap.add_argument('--front', type=Path, required=True, help='Input camera-ov20b-front-mode4.tab')
ap.add_argument('--output', type=Path, required=True, help='Output camera-ovx8000-wide-mode24.tab')
args = ap.parse_args()

FRONT_TAB = args.front
BACK_TAB = args.output
BACK_BYTES = 16136  # ANNIBALE_CAMERA_BACK_PROFILE_BYTES

raw = bytearray(FRONT_TAB.read_bytes())
assert raw[:8] == b'RWCTAB03', f'unexpected magic {raw[:8]!r}'
assert len(raw) == 6440, f'unexpected front tab size {len(raw)}'

# Update bytes=16136, sensor=1, mode=24 in struct annibale_camera_profile header
struct.pack_into('<3I', raw, 8, BACK_BYTES, 1, 24)
raw.extend(b'\x00' * (BACK_BYTES - len(raw)))
assert len(raw) == BACK_BYTES

BACK_TAB.write_bytes(raw)
digest = hashlib.sha256(raw).digest()
print(f'Wrote {BACK_TAB} ({len(raw)} bytes)')
print('SHA-256:', digest.hex())
for i in range(0, 32, 8):
    print('\t\t' + ', '.join(f'0x{b:02x}' for b in digest[i:i+8]) + ',')
