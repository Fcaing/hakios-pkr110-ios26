#!/usr/bin/env bash
set -euo pipefail

OUT_DIR="/mnt/c/Users/Administrator/Documents/deepseek-harness/default-workspace/hakios-pkr110-handoff/out/rebuilt-20261130"
KERNEL="/root/k90-port/release-v026/hackios-k90-v0.2.6/payload/kernel.bin"
RAMDISK="$OUT_DIR/root-pkr110.apfs"
OUT="$OUT_DIR/handoff-pkr110-gpu1.bin"

CMDLINE="debug=0x10e rootdev=md0 ufs=2 ufs_native=1 cpus=2 bootcpu=7 small_cores_after=0 adreno8=23 adreno8_pause=0 adreno8_fine=0 adreno8_watch=0 adreno8_keep=1 adreno8_return=0 adreno8_speed=3 adreno8_secure_preflight=4 gpu_log=1 gpu_coherent=1 -v"

python3 /root/k90-port/hackios-xnu-kernel/xnuloader/mkpayload.py \
    -o "$OUT" \
    "kernel=$KERNEL" \
    "ramdisk=$RAMDISK" \
    --cmdline "$CMDLINE" \
    --memsize 300000000 \
    --identity v57

ls -la "$OUT"
sha256sum "$OUT"
md5sum "$OUT"
