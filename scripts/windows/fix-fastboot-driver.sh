#!/usr/bin/env bash
# 恢复 fastboot 通道：装 Google USB Driver（含 USB\VID_18D1&PID_D00D = fastboot 接口）
set -u
DEST=/c/Users/Administrator/Documents/deepseek-harness/default-workspace/hakios-pkr110-handoff/env/windows/usb_driver
mkdir -p "$DEST"
cd "$DEST" || exit 1

if [ ! -f usb_driver_r13-windows.zip ]; then
  echo "[1] download Google USB Driver"
  curl -L --max-time 180 -o usb_driver_r13-windows.zip \
    https://dl.google.com/android/repository/usb_driver_r13-windows.zip || exit 1
fi
ls -l usb_driver_r13-windows.zip
echo "md5: $(md5sum usb_driver_r13-windows.zip | cut -d' ' -f1)"

echo "[2] extract"
/c/Users/Administrator/Documents/deepseek-harness/default-workspace/hakios-pkr110-handoff/env/windows/python/python.exe -m zipfile -e usb_driver_r13-windows.zip . || exit 1
ls -l usb_driver/

INF="$DEST/usb_driver/android_winusb.inf"
echo "[3] inf has D00D? $(grep -c 'PID_D00D' "$INF" 2>/dev/null)"
grep -n 'PID_D00D' "$INF" | head -5

echo "[4] pnputil add-driver"
pnputil.exe /add-driver "$(cygpath -w "$INF")" /install 2>&1 | iconv -f gbk -t utf-8 2>/dev/null || pnputil.exe /add-driver "$(cygpath -w "$INF")" /install 2>&1

echo "[5] rescan"
pnputil.exe /scan-devices 2>&1 | iconv -f gbk -t utf-8 2>/dev/null || pnputil.exe /scan-devices 2>&1
sleep 5

echo "[6] device state"
powershell -NoProfile -Command "Get-PnpDevice -InstanceId 'USB\VID_18D1&PID_D00D\2FA1D46C' | Select-Object Status,Problem,FriendlyName | Format-List" 2>&1

echo "[7] fastboot devices"
timeout 25 /c/Users/Administrator/Documents/deepseek-harness/default-workspace/hakios-pkr110-handoff/env/windows/platform-tools/fastboot.exe devices 2>&1
