#!/usr/bin/env python3
"""Convert xnuloader raw BGRA framebuffer dump to PNG (using PIL or pure-Python zlib)."""
import struct, sys, zlib

if len(sys.argv) < 5:
    sys.exit("usage: raw2png.py IN.raw OUT.png WIDTH HEIGHT [STRIDE_BYTES]")

inp, outp = sys.argv[1], sys.argv[2]
w, h = int(sys.argv[3]), int(sys.argv[4])
stride = int(sys.argv[5]) if len(sys.argv) > 5 else w * 4

data = open(inp, "rb").read()
need = h * stride
if len(data) < need:
    sys.exit(f"short raw file: {len(data)} < {need}")

# Downscale 2x for fast viewing if full-size PNG is slow, or write full resolution
try:
    from PIL import Image
    img = Image.frombytes("RGBA", (w, h), data[:need], "raw", "BGRA", stride, 1)
    img.convert("RGB").save(outp)
    print(f"Saved {outp} ({w}x{h}) via PIL")
except ImportError:
    rows = []
    for y in range(h):
        row = bytearray(1 + w * 3)
        base = y * stride
        for x in range(w):
            p = base + x * 4
            row[1 + x*3]     = data[p + 2]
            row[1 + x*3 + 1] = data[p + 1]
            row[1 + x*3 + 2] = data[p]
        rows.append(bytes(row))
    raw_z = zlib.compress(b"".join(rows), 3)
    def chunk(tag, body):
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body) & 0xffffffff)
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", raw_z) + chunk(b"IEND", b"")
    open(outp, "wb").write(png)
    print(f"Saved {outp} ({w}x{h}) via pure-python PNG")
