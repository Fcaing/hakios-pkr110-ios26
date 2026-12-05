#!/usr/bin/env bash
set -euo pipefail

OUT_DIR="/mnt/c/Users/Administrator/Documents/deepseek-harness/default-workspace/hakios-pkr110-handoff/out/rebuilt-20261130"
KERNEL="/root/k90-port/xnu26-pkr110/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837"
RAMDISK="$OUT_DIR/root-pkr110.apfs"
MKPAYLOAD="/root/k90-port/hackios-xnu-kernel/xnuloader/mkpayload.py"

BASE_CMDLINE="debug=0x10e rootdev=md0 root_apfs=ufs_darwin ufs=2 ufs_native=1 ufs_write=1 launchd_unsecure_cache=1 cpus=2 bootcpu=7 small_cores_after=0 adreno8=23 adreno8_pause=0 adreno8_fine=0 adreno8_watch=0 adreno8_keep=1 adreno8_return=0 adreno8_speed=3 adreno8_secure_preflight=4 gpu_log=1 metal=1 cpufreq=1 fb_threads=2 gpu_coherent=1 autounlock=1 fb_flip=2 fb_beat=0 fb_hz=120 fb_ca_hz=120 dl_max=1 fbwidth=1206 fbheight=2622 fbpitch=460 touchscreen=3 buttons=2 battery=2"

python3 "$MKPAYLOAD" \
    -o "$OUT_DIR/handoff-pkr110-ios26-m4.bin" \
    "kernel=$KERNEL" \
    "ramdisk=$RAMDISK" \
    --cmdline "$BASE_CMDLINE pcie=6 pcie_power=1 pcie_peach=1" \
    --memsize 300000000 \
    --identity v57

python3 "$MKPAYLOAD" \
    -o "$OUT_DIR/handoff-pkr110-ios26-m4-batt.bin" \
    "kernel=$KERNEL" \
    "ramdisk=$RAMDISK" \
    --cmdline "$BASE_CMDLINE" \
    --memsize 300000000 \
    --identity v57

sha256sum "$OUT_DIR/handoff-pkr110-ios26-m4.bin" "$OUT_DIR/handoff-pkr110-ios26-m4-batt.bin"
