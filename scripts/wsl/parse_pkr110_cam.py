#!/usr/bin/env python3
import hashlib
import json
import math
import struct
import sys
from pathlib import Path

sys.path.insert(0, '/root/k90-port/hackios-xnu-kernel/tools')
src = open('/root/k90-port/hackios-xnu-kernel/tools/camsensor_v5.py').read()
ns = {}
exec(src.replace(
    "label = b'Parameter Parser V5.2.1 (2408261003)\\0'\n        require(data[0x28:0x28 + len(label)] == label, 'unsupported V5 parser version')",
    "require(data[0x28:0x28+19] == b'Parameter Parser V5', 'unsupported V5 parser version')"
), ns)
Module = ns['Module']
require = ns['require']


def parse_v56(data):
    m = Module(data)
    ref, size = m.named['sensorDriverData']
    require(size == 724, f'unexpected SensorDriverData size {size}')
    drv = m.data[m.pool + ref : m.pool + ref + size]
    length, sid = m.words(drv, 12, 2)
    name = m.value(sid, length)[:-1].decode('ascii')

    id_fields = ('slaveAddress', 'regAddrType', 'regDataType', 'sensorIdRegAddr',
                 'sensorId', 'sensorIdMask', 'i2cFrequencyMode')
    identity = dict(zip(id_fields, m.words(drv, 52, 7)))

    powers = {}
    for label, off in (('powerUpSequence', 116), ('powerDownSequence', 124)):
        powers[label] = [dict(zip(('configType', 'configValue', 'delayMs'), m.words(p, 0, 3)))
                         for p in m.array(drv, off, 12)]

    init = []
    for raw in m.array(drv, 564, 20):
        extra = m.optional(raw, 4)
        init.append({
            'sensorVersion': m.words(raw, 0, 1)[0],
            'initSetting': m.settings(raw, 12),
        })

    resolutions = []
    for info in m.array(drv, 348, 16):
        modes = []
        for raw in m.array(info, 8, 416):
            w = m.words(raw, 0, 104)
            streams = []
            for st in m.array(raw, 32, 84):
                sf = m.words(st, 0, 21)
                streams.append({
                    'virtualChannel': [m.words(v, 0, 1)[0] for v in m.array(st, 0, 4)],
                    'dataType': sf[2], 'xStart': sf[3], 'yStart': sf[4],
                    'width': sf[5], 'height': sf[6], 'bitWidth': sf[7], 'streamType': sf[8],
                })
            rate = struct.unpack_from('<d', raw, 84)[0]
            mipi_flags = []
            modes.append({
                'colorFilterArrangement': w[7], 'streams': streams,
                'lineLengthPixelClock': w[14], 'frameLengthLines': w[15],
                'minHorizontalBlanking': w[16], 'minVerticalBlanking': w[17],
                'outputPixelClock': w[18], 'horizontalBinning': w[19], 'verticalBinning': w[20],
                'frameRate': rate, 'laneCount': w[25], 'settleTimeNs': w[32], 'is3Phase': w[33],
                'mipiFlags': mipi_flags,
                'resSettings': m.settings(raw, 144),
            })
        resolutions.append({
            'sensorVersion': m.optional_u32(info, 0),
            'resolutionData': modes,
        })

    # Extract laneAssign from cameraModuleData
    cref, csz = m.named['cameraModuleData']
    cam = m.data[m.pool + cref : m.pool + cref + csz]
    cnt, sid = m.words(cam, 12, 2)
    _, tsz, _ = m.numeric[sid]
    stride = tsz // cnt if cnt else 0
    configs = m.array(cam, 12, stride) if cnt and tsz % cnt == 0 else []
    lane_assign = None
    combo_mode = None
    if configs:
        for off in range(0x70, min(len(configs[0]) - 8, 0x90), 2):
            p_flag, p_sid = m.words(configs[0], off, 2) if off % 4 == 0 else (99, 0)
            if p_flag == 1 and p_sid in m.numeric and m.numeric[p_sid][1] == 2:
                lane_assign = struct.unpack('<H', m.value(p_sid, 2))[0]
        cm = m.optional(configs[0], 0x7e, 1) if len(configs[0]) >= 0x86 else None
        combo_mode = None

    return {
        'source_sha256': hashlib.sha256(data).hexdigest(),
        'sensorName': name,
        'identity': identity,
        'laneAssign': lane_assign,
        'comboMode': combo_mode,
        **powers,
        'initSettings': init,
        'streamOnSettings': m.settings(drv, 500),
        'streamOffSettings': m.settings(drv, 508),
        'groupHoldOnSettings': m.settings(drv, 516),
        'groupHoldOffSettings': m.settings(drv, 524),
        'resolutionInfo': resolutions,
    }


if __name__ == '__main__':
    base = Path('/mnt/c/Users/Administrator/.gemini/antigravity/brain/885926d2-9498-4f53-8206-30a2251bf423/scratch/pkr110-android-dump/camera')
    for fn in ('com.qti.sensormodule.hummerFront.bin', 'com.qti.sensormodule.hummerMain.bin'):
        rep = parse_v56((base / fn).read_bytes())
        print(f"=== {fn} ({rep['sensorName']}) sha256={rep['source_sha256'][:16]} ===")
        print("  identity:", {k: hex(v) for k, v in rep['identity'].items()})
        print("  laneAssign:", hex(rep['laneAssign']) if rep['laneAssign'] is not None else None, "comboMode:", rep['comboMode'])
        print("  powerUp:", rep['powerUpSequence'])
        print("  initCount:", [len(x['initSetting']) for x in rep['initSettings']],
              "streamOn:", len(rep['streamOnSettings']),
              "streamOff:", len(rep['streamOffSettings']))
        modes = rep['resolutionInfo'][0]['resolutionData']
        print(f"  modes ({len(modes)}):")
        for idx, md in enumerate(modes):
            if idx < 8 or any(s['width'] in (1920, 2320, 2560, 2592, 4096) for s in md['streams']):
                st_str = [(s['width'], s['height'], hex(s['dataType']), s['bitWidth'], s['virtualChannel']) for s in md['streams']]
                print(f"    [{idx:2d}] cfa={md['colorFilterArrangement']} fps={md['frameRate']:.2f} "
                      f"ll={md['lineLengthPixelClock']} fl={md['frameLengthLines']} "
                      f"pclk={md['outputPixelClock']} lanes={md['laneCount']} 3ph={md['is3Phase']} "
                      f"settle={md['settleTimeNs']} nregs={len(md['resSettings'])} streams={st_str}")
