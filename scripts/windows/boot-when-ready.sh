#!/bin/bash
# Wait for the phone (Android or fastboot), reach the bootloader, and `fastboot boot` the image given.
# usage: scripts/boot-when-ready.sh [IMAGE]   (default out/pkr110-boot-v4.img)
# The bootloader takes one boot attempt per entry: after a `fastboot boot` that ended in fastboot mode
# again, `fastboot reboot bootloader` first, or every later attempt fails with "Load Error".
set -u
W=$(cd "$(dirname "$0")/../.." && pwd)          # the workspace
ADB="$W/tools/platform-tools/adb.exe"
FB="$W/tools/platform-tools/fastboot.exe"
IMG=${1:-$W/hakios-port/out/pkr110-boot-v4.img}
echo "workspace: $W"; echo "image:     $IMG"
ready=""
for i in $(seq 1 150); do
  if "$FB" devices 2>/dev/null | grep -q fastboot; then ready=fb; break; fi
  if "$ADB" devices 2>/dev/null | grep -q "device$"; then ready=adb; break; fi
  sleep 2
done
echo "phone: ready=$ready after $((i*2)) s"
if [ "$ready" = adb ]; then
  timeout 30 "$ADB" reboot bootloader >/dev/null 2>&1
  sleep 15
fi
timeout 30 "$FB" devices 2>&1 | tail -2
echo "--- fastboot boot ---"
timeout 60 "$FB" boot "$IMG" 2>&1 | tail -4
