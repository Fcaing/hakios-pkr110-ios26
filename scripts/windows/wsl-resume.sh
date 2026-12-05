#!/usr/bin/env bash
# 重启之后跑这个（Windows 侧 bash，管理员）：
#   bash /c/Users/Administrator/Documents/deepseek-harness/default-workspace/hakios-pkr110-handoff/scripts/wsl-resume.sh
# 做四件事：装 WSL2 内核 → 设默认版本 2 → 导入 Ubuntu 24.04 → 换 apt 源并跑 install-wsl.sh
set -u
HANDOFF=/c/Users/Administrator/Documents/deepseek-harness/default-workspace/hakios-pkr110-handoff
DISTRO_DIR="$HANDOFF/env/wsl/distro"
ROOTFS="$DISTRO_DIR/ubuntu-noble-wsl-amd64-wsl.rootfs.tar.gz"
MSI="$DISTRO_DIR/wsl_update_x64.msi"
INSTALL_ROOT='C:\WSL\Ubuntu-24.04'
say(){ printf '\n=== %s ===\n' "$*"; }

say "0 检查两个 Windows 功能"
powershell -NoProfile -Command "foreach(\$f in 'VirtualMachinePlatform','Microsoft-Windows-Subsystem-Linux'){ \$x=Get-WindowsOptionalFeature -Online -FeatureName \$f; '{0} = {1}' -f \$x.FeatureName,\$x.State }"

say "1 安装 WSL2 内核"
if [ -s "$MSI" ]; then
  MSI_WIN=$(cygpath -w "$MSI")
  msiexec.exe /i "$MSI_WIN" /qn /norestart && echo "msi rc=0" || echo "msi rc=$?"
else
  echo "缺少 $MSI"
fi

say "2 默认版本 2"
wsl.exe --set-default-version 2 2>&1 | tr -d '\000' | head -3

say "3 导入 Ubuntu 24.04"
HAVE=$(wsl.exe --list --quiet 2>/dev/null | tr -d '\000\r' | grep -c '^Ubuntu-24.04$' || true)
if [ "${HAVE:-0}" -ge 1 ]; then
  echo "已存在 Ubuntu-24.04，跳过导入"
else
  if [ ! -s "$ROOTFS" ]; then echo "缺少 $ROOTFS"; exit 1; fi
  mkdir -p /c/WSL
  wsl.exe --import Ubuntu-24.04 "$INSTALL_ROOT" "$(cygpath -w "$ROOTFS")" --version 2 2>&1 | tr -d '\000' | head -5
fi
wsl.exe --list --verbose 2>&1 | tr -d '\000' | head -6

say "4 换清华源 + 跑 install-wsl.sh"
wsl.exe -d Ubuntu-24.04 -u root -- bash -lc '
set -e
if [ -f /etc/apt/sources.list.d/ubuntu.sources ]; then
  sed -i "s|http://archive.ubuntu.com/ubuntu|https://mirrors.tuna.tsinghua.edu.cn/ubuntu|g; s|http://security.ubuntu.com/ubuntu|https://mirrors.tuna.tsinghua.edu.cn/ubuntu|g; s|http://ports.ubuntu.com/ubuntu-ports|https://mirrors.tuna.tsinghua.edu.cn/ubuntu-ports|g" /etc/apt/sources.list.d/ubuntu.sources
fi
grep -h URIs /etc/apt/sources.list.d/ubuntu.sources 2>/dev/null | head -4
bash /mnt/c/Users/Administrator/Documents/deepseek-harness/default-workspace/hakios-pkr110-handoff/env/install/install-wsl.sh
' 2>&1 | tr -d '\000' | tail -60

say "DONE"
