#!/usr/bin/env bash
set -euo pipefail

WORK="/root/k90-port/darwin-var-fmt"
rm -rf "$WORK"
mkdir -p "$WORK/empty"

python3 /root/k90-port/release-v026/hackios-k90-v0.2.6/hackios-xnu-userland/tools/apfs/mkapfs.py \
    -o "$WORK/darwin_var.img" \
    --blocks 4186112 \
    "Data=$WORK/empty,role=data"

python3 - << 'PY'
import os
p = "/root/k90-port/darwin-var-fmt/darwin_var.img"
sz = os.path.getsize(p)
print("Total sparse size:", sz, f"({sz // 4096} blocks)")
last_nz = 0
with open(p, "rb") as f:
    off = 0
    while off < sz:
        try:
            d = os.lseek(f.fileno(), off, os.SEEK_DATA)
        except OSError:
            break
        try:
            h = os.lseek(f.fileno(), d, os.SEEK_HOLE)
        except OSError:
            h = sz
        print(f"  data extent: {d:#x}..{h:#x} ({(h-d)//1024} KiB)")
        if h > last_nz:
            last_nz = h
        off = h
print(f"Highest written byte: {last_nz:#x} ({last_nz / (1024*1024):.2f} MiB)")
# Write prefix rounded up to 4 MiB (min 16 MiB)
prefix = max(16 * 1024 * 1024, ((last_nz + 4*1024*1024 - 1) // (4*1024*1024)) * (4*1024*1024))
out_p = "/mnt/c/Users/Administrator/Documents/deepseek-harness/default-workspace/hakios-pkr110-handoff/out/rebuilt-20261130/darwin_var-head.img"
with open(p, "rb") as src, open(out_p, "wb") as dst:
    rem = prefix
    while rem > 0:
        chunk = src.read(min(4*1024*1024, rem))
        dst.write(chunk)
        rem -= len(chunk)
print(f"Wrote {out_p}: {prefix} bytes ({prefix // (1024*1024)} MiB)")
PY
sha256sum /mnt/c/Users/Administrator/Documents/deepseek-harness/default-workspace/hakios-pkr110-handoff/out/rebuilt-20261130/darwin_var-head.img
