#!/usr/bin/env bash
set -euo pipefail

echo "=== mkstandalone.py DEFAULT_CMDLINE ==="
grep -En -C 6 "DEFAULT_CMDLINE|launchd_unsecure_cache" /root/k90-port/hackios-xnu-kernel/xnuloader/mkstandalone.py || true

OUT_DIR="/mnt/c/Users/Administrator/Documents/deepseek-harness/default-workspace/hakios-pkr110-handoff/out/rebuilt-20261130"
KERNEL="/root/k90-port/release-v026/hackios-k90-v0.2.6/payload/kernel.bin"
RAMDISK="$OUT_DIR/root-pkr110.apfs"
OUT="$OUT_DIR/handoff-pkr110-ios26-v1.bin"

# Ace 5 Pro first full iOS 26.6.2 (23G90) desktop bootargs:
# - SM8750 common: UFS native+write, Adreno 830 stage 23 + Metal + Ace 5 Pro ZAP, 120Hz MDP/DSI0, cpufreq, autounlock
# - Omitted (K90-specific): touchscreen=2 (Goodix), battery=1 (BQ27Z561), pcie=10/wifi/bt=4 (WCN7850), cam=5 (OV50E)
CMDLINE="debug=0x10e rootdev=md0 root_apfs=ufs_darwin ufs=2 ufs_native=1 ufs_write=1 launchd_unsecure_cache=1 cpus=2 bootcpu=7 small_cores_after=0 adreno8=23 adreno8_pause=0 adreno8_fine=0 adreno8_watch=0 adreno8_keep=1 adreno8_return=0 adreno8_speed=3 adreno8_secure_preflight=4 gpu_log=1 metal=1 cpufreq=1 fb_threads=2 gpu_coherent=1 autounlock=1 fb_flip=2 fb_beat=0 fb_hz=120 fb_ca_hz=120 dl_max=1 fbwidth=1206 fbheight=2622 fbpitch=460"

python3 /root/k90-port/hackios-xnu-kernel/xnuloader/mkpayload.py \
    -o "$OUT" \
    "kernel=$KERNEL" \
    "ramdisk=$RAMDISK" \
    --cmdline "$CMDLINE" \
    --memsize 300000000 \
    --identity v57

ls -la "$OUT"
sha256sum "$OUT"
