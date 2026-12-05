#!/usr/bin/env bash
# 装新版 WSL 3.0.5（inbox wsl.exe 在这台机器上不认旧 MSI），然后导入 Ubuntu 24.04
set -u
cd "$(dirname "${BASH_SOURCE[0]}")/.."
DISTRO=env/wsl/distro
MSI=$DISTRO/wsl.3.0.5.0.x64.msi
URL=https://github.com/microsoft/WSL/releases/download/3.0.5/wsl.3.0.5.0.x64.msi
ROOTFS=$DISTRO/ubuntu-noble-wsl-amd64-wsl.rootfs.tar.gz

say(){ printf '\n=== %s ===\n' "$*"; }

say "1 下载 WSL 3.0.5 x64 MSI"
if [ -s "$MSI" ]; then echo "已存在 $(ls -l "$MSI" | awk '{print $5}') B"; else
  curl -L --retry 3 --retry-delay 3 -o "$MSI" "$URL" || { echo "下载失败"; exit 1; }
fi

say "2 安装"
msiexec.exe /i "$(cygpath -w "$MSI")" /qn /norestart
echo "msi rc=$?"
sleep 8

say "3 wsl --version"
wsl.exe --version 2>&1 | tr -d '\000' | head -8

say "4 默认版本 2"
wsl.exe --set-default-version 2 2>&1 | tr -d '\000' | head -3

say "5 导入 Ubuntu 24.04"
mkdir -p /c/WSL
HAVE=$(wsl.exe --list --quiet 2>/dev/null | tr -d '\000\r' | grep -c 'Ubuntu-24.04' || true)
if [ "${HAVE:-0}" -ge 1 ]; then
  echo "已存在，跳过"
else
  wsl.exe --import Ubuntu-24.04 'C:\WSL\Ubuntu-24.04' "$(cygpath -w "$ROOTFS")" --version 2 2>&1 | tr -d '\000' | head -6
fi

say "6 结果"
wsl.exe --list --verbose 2>&1 | tr -d '\000' | head -8
