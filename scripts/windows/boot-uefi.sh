#!/usr/bin/env bash
# Load the UEFI image into RAM with `fastboot boot`: nothing is written to any partition.
#   usage: boot-uefi.sh [IMAGE]        (default: out/uefi-pkr110-debug.img)
set -u
cd "$(dirname "$0")/.." || exit 1
ROOT=$(cd .. && pwd)
ADB="$ROOT/tools/platform-tools/adb.exe"
FB="$ROOT/tools/platform-tools/fastboot.exe"
IMG="${1:-out/uefi-pkr110-debug.img}"

ls -l "$IMG" || exit 1
echo "== 1. into the bootloader =="
"$ADB" devices
"$ADB" reboot bootloader
sleep 12
"$FB" devices
"$FB" getvar unlocked 2>&1 | head -2
echo "== 2. fastboot boot $IMG =="
"$FB" boot "$IMG" 2>&1 | tail -4
echo "== 3. watch what the phone shows, then press power for 10 s to come back =="
