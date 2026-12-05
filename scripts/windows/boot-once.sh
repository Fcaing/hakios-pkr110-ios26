#!/usr/bin/env bash
# 一轮完整的 fastboot boot 尝试：进 bootloader -> 等设备 -> boot 指定镜像
set -o pipefail
PT=/c/Users/Administrator/Documents/deepseek-harness/default-workspace/hakios-pkr110-handoff/env/windows/platform-tools
IMG="${1:?usage: boot-once.sh IMAGE}"
ADB=$PT/adb.exe
FB=$PT/fastboot.exe

echo "[1] adb reboot bootloader"
timeout 25 "$ADB" reboot bootloader 2>&1
sleep 12

echo "[2] wait for fastboot device"
for i in $(seq 1 20); do
  OUT=$(timeout 10 "$FB" devices 2>&1)
  echo "  try $i: ${OUT:-<empty>}"
  if echo "$OUT" | grep -qi 'fastboot'; then break; fi
  sleep 2
done

echo "[3] getvar unlocked"
timeout 15 "$FB" getvar unlocked 2>&1

echo "[4] fastboot boot $IMG"
timeout 120 "$FB" boot "$IMG" 2>&1
RC=$?
echo "[4] rc=$RC"
exit $RC
