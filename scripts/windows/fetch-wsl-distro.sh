#!/usr/bin/env bash
# 离线备好 WSL2 内核 + Ubuntu 24.04 rootfs（重启后直接 import）
set -u
D=/c/Users/Administrator/Documents/deepseek-harness/default-workspace/hakios-pkr110-handoff/env/wsl/distro
mkdir -p "$D"
cd "$D" || exit 1
say(){ printf '\n[%s] %s\n' "$(date +%H:%M:%S)" "$*"; }

ROOTFS=ubuntu-noble-wsl-amd64-wsl.rootfs.tar.gz
URL=https://cloud-images.ubuntu.com/wsl/releases/noble/current/$ROOTFS

say "rootfs 大小"
curl -sS -I --max-time 30 "$URL" | grep -i content-length

if [ ! -s "$ROOTFS" ]; then
  say "下载 rootfs"
  curl -L --retry 3 --retry-delay 3 -o "$ROOTFS" "$URL" || exit 1
fi
say "rootfs: $(ls -l "$ROOTFS" | awk '{print $5}') B"

if [ ! -s wsl_update_x64.msi ]; then
  say "下载 wsl 内核 msi"
  curl -L --retry 3 -o wsl_update_x64.msi https://wslstorestorage.blob.core.windows.net/wslblob/wsl_update_x64.msi || exit 1
fi
say "msi: $(ls -l wsl_update_x64.msi | awk '{print $5}') B"

say "校验 sha256（对照官方 SHA256SUMS）"
curl -sS --max-time 30 https://cloud-images.ubuntu.com/wsl/releases/noble/current/SHA256SUMS | grep "$ROOTFS"
sha256sum "$ROOTFS"

say "DONE"
ls -l
