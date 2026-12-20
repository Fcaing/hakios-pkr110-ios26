#!/usr/bin/env python3
"""Fast MI_00 SXNU1 screenshot & control helper using stop_on_reply=True."""
from __future__ import annotations

import argparse
from pathlib import Path
import struct
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import usb_cdc_terminal as u1  # noqa: E402
import usb_cdc_terminal_v2 as u2  # noqa: E402


def find_qud_port(explicit: str | None = None) -> str:
    if explicit:
        return explicit
    for p in u2.list_serial_ports():
        if p.get("match_qud"):
            return p["port"]
    raise RuntimeError(f"No QUD console port found: {u2.list_serial_ports()}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port")
    ap.add_argument("--out", type=Path, required=True)
    args = ap.parse_args()

    port = find_qud_port(args.port)
    ser = u2.open_port(port, timeout_ms=5)
    try:
        c = u2.ControlClient(ser)
        c.pump(0.25)
        sess, seq = c.hello(timeout_s=5.0)
        r_ping = c.request(sess, seq, "PING", timeout_s=5.0)
        seq += 1
        r_stat = c.request(sess, seq, "STATUS", timeout_s=5.0)
        seq += 1
        print("PING:", r_ping)
        print("STATUS:", r_stat)

        t0 = time.monotonic()
        info = c.request(sess, seq, "SCREENSHOT", timeout_s=10.0)
        seq += 1
        if info["status"] != "OK" or info["kv"].get("state") != "ready":
            raise RuntimeError(f"SCREENSHOT refused: {info}")
        width = int(info["kv"]["width"])
        height = int(info["kv"]["height"])
        expected_encoded = int(info["kv"]["encoded"])
        expected_crc = int(info["kv"]["crc32"], 16)
        encoding = info["kv"].get("encoding", "rgb")

        data = bytearray()
        chunks = 0
        while len(data) < expected_encoded:
            part = c.request(sess, seq, "SHOTNEXT", timeout_s=5.0)
            seq += 1
            chunks += 1
            if part["status"] != "OK" or part["kv"].get("state") != "data":
                if part["kv"].get("state") == "done":
                    break
                raise RuntimeError(f"SHOTNEXT failed: {part}")
            offset = int(part["kv"]["offset"])
            if offset != len(data):
                raise RuntimeError(f"SHOTNEXT offset mismatch: {offset} != {len(data)}")
            data.extend(bytes.fromhex(part["kv"]["data"]))
        t_xfer = time.monotonic() - t0

        rgb = u1.decode_screenshot_rgb(bytes(data), width, height, encoding)
        actual_crc = u1.crc32_ieee(rgb)
        if actual_crc != expected_crc:
            raise RuntimeError(f"CRC32 mismatch: {actual_crc:08x} != {expected_crc:08x}")
        png_bytes = u1.encode_png_rgb24(rgb, width, height)
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_bytes(png_bytes)
        w, h = struct.unpack(">II", png_bytes[16:24])
        print(
            f"SCREENSHOT_OK dims={w}x{h} enc={encoding} wire={len(data)} chunks={chunks} "
            f"crc={actual_crc:08x} png={len(png_bytes)}B xfer_dt={t_xfer:.3f}s"
        )
        return 0
    finally:
        ser.close()


if __name__ == "__main__":
    raise SystemExit(main())
