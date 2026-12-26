#!/usr/bin/env python3
"""Export factory Qualcomm Chromatix V5.x ISP tuning files (RWCISP02) for all 4 PKR110 cameras.

Reads com.qti.tuned.hummer{Main,Wide,Front,Micro}.bin (+ matching sensormodule .bin for LSC windowing)
and writes camera-{imx906,imx355,imx471,ov02b10}.isp in RWCISP02 format expected by isp_load_tuning().
"""
from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

_HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(_HERE))

import parse_pkr110_cam  # noqa: E402

GRID = 17 * 13
REFERENCE_CCTS = (10000, 7500, 6500, 5000, 4150, 4000, 3800, 2850, 2300, 1900)

CAMERA_MAP = (
    ("com.qti.tuned.hummerMain.bin",  "com.qti.sensormodule.hummerMain.bin",  1, "camera-imx906.isp"),
    ("com.qti.tuned.hummerWide.bin",  "com.qti.sensormodule.hummerWide.bin",  0, "camera-imx355.isp"),
    ("com.qti.tuned.hummerFront.bin", "com.qti.sensormodule.hummerFront.bin", 1, "camera-imx471.isp"),
    ("com.qti.tuned.hummerMicro.bin", "com.qti.sensormodule.hummerMicro.bin", 0, "camera-ov02b10.isp"),
)

# Unit-calibrated AWB scales vs generic refPtV1 template (from Android oplusAWBWarmStartCamera_Qcom_cam*.txt)
AWB_SCALES = {
    "camera-imx906.isp":  (0.7563, 1.0779),
    "camera-imx355.isp":  (1.0240, 1.0886),
    "camera-imx471.isp":  (1.0970, 1.1156),
    "camera-ov02b10.isp": (1.0000, 1.0000),
}

# Soft LSC corner luma compression for 10-bit single-frame ISP (preserves R/G and B/G ratios)
LSC_LUMA_SLOPE = 0.42
LSC_LUMA_MAX = 2.35
LSC_SCALE_MIN = 0.85


def extract_references(ref_bytes: bytes | None) -> list[tuple[float, float, float]]:
    if not ref_bytes or len(ref_bytes) < 4:
        return []
    f = struct.unpack("<%df" % (len(ref_bytes) // 4), ref_bytes[: (len(ref_bytes) // 4) * 4])
    points = [
        (f[i], f[i + 1])
        for i in range(6, len(f) - 1, 2)
        if 0.05 < f[i] < 10.0 and 0.05 < f[i + 1] < 10.0
    ]
    if len(points) == len(REFERENCE_CCTS):
        return [(rg, bg, float(cct)) for (rg, bg), cct in zip(points, REFERENCE_CCTS)]
    if points:
        ccts = REFERENCE_CCTS + tuple(1900.0 for _ in range(max(0, len(points) - len(REFERENCE_CCTS))))
        return [(rg, bg, float(cct)) for (rg, bg), cct in zip(points[:16], ccts[:16])]
    return []


def is_identity_ccm(m) -> bool:
    return all(abs(m[k] - (1.0 if k % 4 == 0 else 0.0)) <= 0.015 for k in range(9))


def v5_tables(data: bytes, label: str):
    words = lambda at, n: struct.unpack_from("<%dI" % n, data, at)
    sec_count = words(0xa4, 1)[0]
    sections = {kind: (at, size) for kind, at, size in (words(0xa8 + 12 * i, 3) for i in range(sec_count))}
    pool = sections[1][0]
    at, size = sections[3]
    value = {
        sid: data[pool + ref : pool + ref + n]
        for sid, ref, n, _ in (words(a, 4) for a in range(at, at + size, 16))
    }
    at, size = sections[0]
    named = [
        (data[a + 4 : a + 36].split(b"\0")[0].decode("latin1"), words(a + 36, 6))
        for a in range(at, at + size, 60)
    ]

    def first(name: str) -> bytes | None:
        for n, f in named:
            if n == name:
                return data[pool + f[3] : pool + f[3] + f[4]]
        return None

    def children(node):
        return [struct.unpack_from("<2f4I", value[node[3]], 24 * i) for i in range(node[2])]

    def depth(node) -> int:
        return 0 if node[2] == 0 else 1 + depth(children(node)[0])

    def parse_tree_header(header: bytes, floats: int):
        if len(header) < 4:
            return []
        root_sid = struct.unpack_from("<I", header, len(header) - 4)[0]
        if root_sid not in value:
            return []
        node = struct.unpack("<2f4I", value[root_sid])
        d = depth(node)
        while d > 2:
            nodes = children(node)
            if not nodes:
                return []
            node = next(
                (n for n in nodes if n[0] <= 1.0 <= n[1]),
                next((n for n in nodes if n[0] <= 0.0 <= n[1]), nodes[0]),
            )
            d -= 1
        out = []
        for lux in children(node):
            ranges = []
            for c in children(lux):
                leaf = value.get(c[5], b"")
                if len(leaf) < floats * 4:
                    continue
                vals = struct.unpack_from("<%df" % floats, leaf, 0)
                ranges.append((c[0], c[1], vals))
            if ranges:
                out.append((lux[0], lux[1], ranges))
        return out

    # Pick FIRST non-identity CCM tree (OnePlus stores real matrices in cc14_ipe_v2 use-case slots
    # after slot 0, or cc13_ofe_v2 for hummerMicro).
    ccm = []
    ccm_src = "none"
    for mod_name in ("cc14_ipe_v2", "cc13_ofe_v2"):
        for idx, (n, f) in enumerate(named):
            if n != mod_name:
                continue
            cand = parse_tree_header(data[pool + f[3] : pool + f[3] + f[4]], 9)
            if not cand:
                continue
            non_id = sum(
                1 for _, _, ranges in cand for _, _, m in ranges if not is_identity_ccm(m)
            )
            if non_id > 0:
                ccm = cand
                ccm_src = f"{mod_name}[{idx}]"
                break
        if ccm:
            break
    if not ccm:
        raise RuntimeError(f"{label}: no non-identity CCM found in cc14_ipe_v2/cc13_ofe_v2")

    # Normalize each row slightly only if warning
    bad_ccm = 0
    for _, _, ranges in ccm:
        for _, _, m in ranges:
            if any(abs(sum(m[3 * r : 3 * r + 3]) - 1.0) > 0.03 for r in range(3)):
                bad_ccm += 1
    if bad_ccm:
        print(f"  [warn] {label}: {bad_ccm} CCM entries have row sum deviation > 0.03")

    # Pick first valid LSC tree with center gain near 1.0 and corner gain > 1.05
    lsc = []
    lsc_src = "none"
    for mod_name in ("lsc502_tfe_v2", "lsc502_ofe_v2"):
        for idx, (n, f) in enumerate(named):
            if n != mod_name:
                continue
            cand = parse_tree_header(data[pool + f[3] : pool + f[3] + f[4]], 4 * GRID)
            if not cand:
                continue
            valid = all(
                0.85 <= grids[c * GRID + GRID // 2] <= 1.15
                for _, _, ranges in cand
                for _, _, grids in ranges
                for c in range(4)
            )
            if not valid:
                continue
            lsc = cand
            lsc_src = f"{mod_name}[{idx}]"
            break
        if lsc:
            break
    if not lsc:
        print(f"  [warn] {label}: no valid LSC tree found; exporting empty LSC")

    refs = extract_references(first("refPtV1"))
    return ccm, ccm_src, lsc, lsc_src, refs


def sensor_window(module_path: Path, mode_index: int):
    info = parse_pkr110_cam.parse_v56(module_path.read_bytes())
    modes = info["resolutionInfo"][0]["resolutionData"]
    whole, mode = modes[0], modes[mode_index]
    a, s = whole["streams"][0], mode["streams"][0]
    if whole["horizontalBinning"] != 1 or whole["verticalBinning"] != 1 or a["xStart"] or a["yStart"]:
        return None, "mode 0 is not unbinned full sensor"
    h, v = mode["horizontalBinning"], mode["verticalBinning"]
    part = (
        s["xStart"] * h / a["width"],
        s["yStart"] * v / a["height"],
        s["width"] * h / a["width"],
        s["height"] * v / a["height"],
    )
    if part[0] < -1e-4 or part[1] < -1e-4 or part[0] + part[2] > 1.0001 or part[1] + part[3] > 1.0001:
        return None, f"mode {mode_index} window out of bounds: {part}"
    return part, None


def on_window(grids, part):
    left, top, width, height = part
    out = []
    for c in range(4):
        g = grids[c * GRID : (c + 1) * GRID]
        for j in range(13):
            y = (top + height * j / 12.0) * 12.0
            y0 = min(max(int(y), 0), 11)
            fy = y - y0
            for i in range(17):
                x = (left + width * i / 16.0) * 16.0
                x0 = min(max(int(x), 0), 15)
                fx = x - x0
                at = y0 * 17 + x0
                val = (g[at] * (1.0 - fx) + g[at + 1] * fx) * (1.0 - fy) + (
                    g[at + 17] * (1.0 - fx) + g[at + 18] * fx
                ) * fy
                out.append(val)
    return out


def compress_lsc_luma(grids):
    """Compress LSC luma gain softly while keeping R/G and B/G color-shading ratios intact."""
    out = list(grids)
    max_g = 0.0
    for idx in range(GRID):
        r = grids[idx]
        gr = grids[GRID + idx]
        gb = grids[2 * GRID + idx]
        b = grids[3 * GRID + idx]
        g_mid = 0.5 * (gr + gb)
        if g_mid > 1.0:
            g_new = min(LSC_LUMA_MAX, 1.0 + (g_mid - 1.0) * LSC_LUMA_SLOPE)
            s = g_new / g_mid
            out[idx] = max(LSC_SCALE_MIN, r * s)
            out[GRID + idx] = max(LSC_SCALE_MIN, gr * s)
            out[2 * GRID + idx] = max(LSC_SCALE_MIN, gb * s)
            out[3 * GRID + idx] = max(LSC_SCALE_MIN, b * s)
        g_out = 0.5 * (out[GRID + idx] + out[2 * GRID + idx])
        if g_out > max_g:
            max_g = g_out
    return out, max_g


def scale_refs(refs, rg_scale: float, bg_scale: float):
    if rg_scale == 1.0 and bg_scale == 1.0:
        return refs
    return [(rg * rg_scale, bg * bg_scale, cct) for rg, bg, cct in refs]


def pack_rwcisp02(ccm, lsc, refs) -> bytes:
    out = bytearray(b"RWCISP02")
    for tree in (ccm, lsc):
        out += struct.pack("<I", len(tree))
        for lux_from, lux_to, ranges in tree:
            out += struct.pack("<2fI", lux_from, lux_to, len(ranges))
            for cct_from, cct_to, v in ranges:
                out += struct.pack("<2f%df" % len(v), cct_from, cct_to, *v)
    out += struct.pack("<I", len(refs))
    for ref in refs:
        out += struct.pack("<3f", *ref)
    return bytes(out)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--cam-dir", type=Path, required=True)
    ap.add_argument("--out-dir", type=Path, required=True)
    args = ap.parse_args()

    args.out_dir.mkdir(parents=True, exist_ok=True)
    max_lights = 0
    max_ccts = 0
    max_refs = 0
    exported = 0

    for tuned_name, mod_name, mode_idx, out_name in CAMERA_MAP:
        tuned_path = args.cam_dir / tuned_name
        mod_path = args.cam_dir / mod_name
        if not tuned_path.is_file():
            print(f"[isp-export] skip {out_name}: missing {tuned_path}")
            continue
        data = tuned_path.read_bytes()
        if not (data.startswith(b"QTI Chromatix Header") and b"Parameter Parser V5." in data[:0x60]):
            raise RuntimeError(f"{tuned_name}: unsupported header (expected QTI Chromatix V5.x)")
        ccm, ccm_src, lsc, lsc_src, refs = v5_tables(data, tuned_name)

        win_msg = "full-sensor"
        if lsc and mod_path.is_file():
            part, err = sensor_window(mod_path, mode_idx)
            if part is not None:
                lsc = [
                    (lf, lt, [(cf, ct, on_window(v, part)) for cf, ct, v in ranges])
                    for lf, lt, ranges in lsc
                ]
                win_msg = f"mode[{mode_idx}] win=({part[0]:.3f},{part[1]:.3f},{part[2]:.3f}x{part[3]:.3f})"
            else:
                win_msg = f"full-sensor ({err})"

        rg_scale, bg_scale = AWB_SCALES.get(out_name, (1.0, 1.0))
        refs = scale_refs(refs, rg_scale, bg_scale)

        lsc_raw_max = 0.0
        lsc_cmp_max = 0.0
        if lsc:
            new_lsc = []
            for lf, lt, ranges in lsc:
                new_ranges = []
                for cf, ct, v in ranges:
                    for idx in range(GRID):
                        g_mid = 0.5 * (v[GRID + idx] + v[2 * GRID + idx])
                        if g_mid > lsc_raw_max:
                            lsc_raw_max = g_mid
                    cv, cm = compress_lsc_luma(v)
                    if cm > lsc_cmp_max:
                        lsc_cmp_max = cm
                    new_ranges.append((cf, ct, cv))
                new_lsc.append((lf, lt, new_ranges))
            lsc = new_lsc

        blob = pack_rwcisp02(ccm, lsc, refs)
        out_path = args.out_dir / out_name
        out_path.write_bytes(blob)

        ccm_ccts = max((len(r) for _, _, r in ccm), default=0)
        lsc_ccts = max((len(r) for _, _, r in lsc), default=0)
        max_lights = max(max_lights, len(ccm), len(lsc))
        max_ccts = max(max_ccts, ccm_ccts, lsc_ccts)
        max_refs = max(max_refs, len(refs))
        exported += 1
        s0 = ccm[0][2][0][2]
        r5k = next((r for r in refs if abs(r[2] - 5000.0) < 1.0), refs[len(refs) // 2] if refs else (0, 0, 0))
        wb_r = (1.0 / r5k[0]) if r5k[0] > 0 else 0.0
        wb_b = (1.0 / r5k[1]) if r5k[1] > 0 else 0.0
        print(
            f"[isp-export] {out_name:18s} bytes={len(blob):6d} "
            f"ccm={len(ccm)}x{ccm_ccts}({ccm_src}) lsc={len(lsc)}x{lsc_ccts}({lsc_src}) "
            f"lsc_max={lsc_raw_max:.2f}->{lsc_cmp_max:.2f} "
            f"refs={len(refs)} awb_s=({rg_scale:.4f},{bg_scale:.4f}) "
            f"5k=({r5k[0]:.4f},{r5k[1]:.4f},wb=[{wb_r:.2f},{wb_b:.2f}]) "
            f"m0=({s0[0]:+.2f},{s0[1]:+.2f},{s0[2]:+.2f}) {win_msg}"
        )

    print(
        f"[isp-export] DONE exported={exported} max_lights={max_lights} max_ccts={max_ccts} max_refs={max_refs}"
    )
    return 0 if exported > 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
