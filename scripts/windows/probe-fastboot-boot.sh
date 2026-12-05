#!/usr/bin/env bash
# Prove that this phone's bootloader accepts `fastboot boot` with an unsigned-for-it image:
# it loads Android's own boot_a into RAM (nothing is written to any partition) and starts it.
set -u
cd "$(dirname "$0")/.." || exit 1
ROOT=$(cd .. && pwd)
ADB="$ROOT/tools/platform-tools/adb.exe"
FB="$ROOT/tools/platform-tools/fastboot.exe"

echo "== 1. reading boot_a (a read, no partition is written) =="
"$ADB" exec-out su -c 'dd if=/dev/block/by-name/boot_a bs=1M 2>/dev/null' | cat > phone/boot_a.img
ls -l phone/boot_a.img || exit 1
echo "phone: $("$ADB" exec-out su -c 'md5sum /dev/block/by-name/boot_a' | tr -d '\r')"
echo "host : $(md5sum phone/boot_a.img | cut -d' ' -f1)"

echo "== 2. bootloader =="
"$ADB" reboot bootloader
sleep 15
"$FB" devices
"$FB" getvar unlocked 2>&1 | head -2

echo "== 3. fastboot boot (RAM only) =="
"$FB" boot phone/boot_a.img 2>&1 | tail -6

echo "== 4. did it come back up? =="
sleep 45
"$ADB" wait-for-device
"$ADB" exec-out su -c 'getprop sys.boot_completed' | tr -d '\r'
"$ADB" exec-out su -c 'getprop ro.boot.verifiedbootstate' | tr -d '\r'
"$ADB" kill-server
echo "== done =="
