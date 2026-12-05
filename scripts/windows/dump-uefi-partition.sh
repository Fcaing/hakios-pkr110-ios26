#!/usr/bin/env bash
# Read the phone's own UEFI firmware partition (a read: nothing is written to it).
set -u
cd "$(dirname "$0")/.." || exit 1
ROOT=$(cd .. && pwd)
ADB="$ROOT/tools/platform-tools/adb.exe"

echo "== size =="
"$ADB" exec-out su -c 'blockdev --getsize64 /dev/block/by-name/uefi_a' | tr -d '\r'
"$ADB" exec-out su -c 'blockdev --getsize64 /dev/block/by-name/uefi_b' | tr -d '\r'

echo "== dump =="
"$ADB" exec-out su -c 'cat /dev/block/by-name/uefi_a' > phone/uefi_a.img
ls -l phone/uefi_a.img
echo "phone: $("$ADB" exec-out su -c 'md5sum /dev/block/by-name/uefi_a' | tr -d '\r')"
echo "host : $(md5sum phone/uefi_a.img | cut -d' ' -f1)"
"$ADB" kill-server
echo "== done =="
