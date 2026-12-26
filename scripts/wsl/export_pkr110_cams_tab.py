#!/usr/bin/env python3
"""Export all 4 OnePlus Ace 5 Pro (pkr110 / hummer) camera sensor modules to RWCTAB03 .tab files."""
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

# (sensor_id, mode_id_label, bin_name, mode_idx, out_name, legacy_copy, force_front_6440)
CAM_SPECS = [
    (2, 4,  'com.qti.sensormodule.hummerFront.bin', 1, 'camera-front-imx471.tab',    'camera-ov20b-front-mode4.tab', 6440),
    (1, 24, 'com.qti.sensormodule.hummerMain.bin',  1, 'camera-main-imx906.tab',     None, 0),
    (3, 0,  'com.qti.sensormodule.hummerWide.bin',  0, 'camera-wide-imx355.tab',     None, 0),
    (0, 0,  'com.qti.sensormodule.hummerMicro.bin', 0, 'camera-macro-ov02b10.tab',   None, 0),
]

BAYER_MAP = {1: 3, 2: 2, 3: 1, 4: 0}


def pack_regs(tbl):
    buf = bytearray()
    for s in tbl:
        ab = int(s.get('regAddrType') or 2)
        db = int(s.get('regDataType') or 1)
        data = s.get('registerData') or [0]
        val = int(data[0]) if data else 0
        delay = int(s.get('delayUs') or 0)
        buf += REGISTER.pack(int(s['registerAddr']), val, ab, db, 0, 0, delay)
    return buf


def export_one(cam_dir: Path, out_dir: Path, spec) -> dict:
    sensor_id, mode_label, bin_name, mode_idx, out_name, legacy_copy, pad_to = spec
    src = cam_dir / bin_name
    if not src.is_file():
        raise FileNotFoundError(f'Missing sensor module: {src}')
    rep = p.parse_v56(src.read_bytes())
    res_list = rep['resolutionInfo'][0]['resolutionData']
    if mode_idx >= len(res_list):
        raise IndexError(f'{bin_name}: mode_idx {mode_idx} >= {len(res_list)}')
    mode = res_list[mode_idx]
    stream = mode['streams'][0]

    init_regs = rep['initSettings'][0]['initSetting']
    mode_regs = mode['resSettings']
    on_regs = rep['streamOnSettings']
    off_regs = rep['streamOffSettings']
    powers_up = rep['powerUpSequence']
    powers_dn = rep['powerDownSequence']

    payload = bytearray()
    for seq in (powers_up, powers_dn):
        for e in seq:
            payload += POWER.pack(int(e['configType']), int(e['configValue']), int(e['delayMs']))

    payload += pack_regs(init_regs)
    payload += pack_regs(mode_regs)
    payload += pack_regs(on_regs)
    off_buf = pack_regs(off_regs)

    nop_count = 0
    if pad_to > 0:
        cur_bytes = HEADER.size + len(payload) + len(off_buf)
        if cur_bytes <= pad_to and (pad_to - cur_bytes) % REGISTER.size == 0:
            nop_count = (pad_to - cur_bytes) // REGISTER.size
            for _ in range(nop_count):
                off_buf += REGISTER.pack(0, 0, 0, 0, 0xff, 0, 0)
    payload += off_buf
    total_bytes = HEADER.size + len(payload)

    row_bytes = int(stream['width']) * 5 // 4
    stride = (row_bytes + 15) & ~15
    bayer = BAYER_MAP.get(int(mode['colorFilterArrangement']), 0)

    fields = (
        total_bytes,
        sensor_id,
        mode_label,
        int(stream['width']),
        int(stream['height']),
        stride,
        bayer,
        0x3210,
        int(mode['laneCount']),
        int(mode['settleTimeNs']),
        int(stream['virtualChannel'][0]),
        int(stream['dataType']),
        int(mode['outputPixelClock']),
        int(mode['lineLengthPixelClock']),
        int(mode['frameLengthLines']),
        round(float(mode['frameRate']) * 1000.0),
        len(init_regs),
        len(mode_regs),
        len(on_regs),
        len(off_regs) + nop_count,
        len(powers_up),
        len(powers_dn),
    )

    blob = HEADER.pack(b'RWCTAB03', *fields, bytes.fromhex(rep['source_sha256'])) + payload
    assert len(blob) == total_bytes
    out_dir.mkdir(parents=True, exist_ok=True)
    out_path = out_dir / out_name
    out_path.write_bytes(blob)
    if legacy_copy:
        (out_dir / legacy_copy).write_bytes(blob)
    digest = hashlib.sha256(blob).hexdigest()
    info = {
        'sensor': sensor_id,
        'name': out_name,
        'bytes': total_bytes,
        'width': int(stream['width']),
        'height': int(stream['height']),
        'stride': stride,
        'bayer': bayer,
        'lanes': int(mode['laneCount']),
        'is3Phase': int(mode.get('is3Phase') or 0),
        'settle': int(mode['settleTimeNs']),
        'fps': round(float(mode['frameRate']), 2),
        'init': len(init_regs),
        'mode': len(mode_regs),
        'on': len(on_regs),
        'off': len(off_regs),
        'sha256': digest[:16],
    }
    print(f"[cam-tab] sensor={sensor_id} {out_name}: {info['width']}x{info['height']}@{info['fps']} "
          f"stride={stride} bayer={bayer} lanes={info['lanes']} cphy={info['is3Phase']} "
          f"settle={info['settle']} regs={info['init']}+{info['mode']}+{info['on']}+{info['off']} "
          f"bytes={total_bytes} sha256={digest[:16]}")
    return info


def main() -> int:
    ap = argparse.ArgumentParser(description='Export all 4 pkr110 camera sensor modules to RWCTAB03 .tab files')
    ap.add_argument('--cam-dir', type=Path, required=True, help='Directory containing com.qti.sensormodule.hummer*.bin')
    ap.add_argument('--out-dir', type=Path, required=True, help='Output directory for .tab files')
    args = ap.parse_args()

    for spec in CAM_SPECS:
        export_one(args.cam_dir, args.out_dir, spec)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
