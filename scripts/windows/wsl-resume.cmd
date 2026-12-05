@echo off
chcp 65001 >nul
setlocal
set HANDOFF=C:\Users\Administrator\Documents\deepseek-harness\default-workspace\hakios-pkr110-handoff
set DISTRO=%HANDOFF%\env\wsl\distro

net session >nul 2>&1
if errorlevel 1 (
  echo 请求管理员权限...
  powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
  exit /b
)

echo ============================================
echo  1/4  安装 WSL2 内核
echo ============================================
msiexec /i "%DISTRO%\wsl_update_x64.msi" /qn /norestart
echo rc=%errorlevel%

echo ============================================
echo  2/4  默认版本设为 2
echo ============================================
wsl --set-default-version 2

echo ============================================
echo  3/4  导入 Ubuntu 24.04（约 1 GB，要几分钟）
echo ============================================
if not exist C:\WSL mkdir C:\WSL
wsl --import Ubuntu-24.04 C:\WSL\Ubuntu-24.04 "%DISTRO%\ubuntu-noble-wsl-amd64-wsl.rootfs.tar.gz" --version 2
wsl --list --verbose

echo ============================================
echo  4/4  换清华源 + 还原环境（要联网，10-30 分钟）
echo ============================================
wsl -d Ubuntu-24.04 -u root bash -lc "sed -i 's|http://archive.ubuntu.com/ubuntu|https://mirrors.tuna.tsinghua.edu.cn/ubuntu|g; s|http://security.ubuntu.com/ubuntu|https://mirrors.tuna.tsinghua.edu.cn/ubuntu|g; s|http://ports.ubuntu.com/ubuntu-ports|https://mirrors.tuna.tsinghua.edu.cn/ubuntu-ports|g' /etc/apt/sources.list.d/ubuntu.sources 2>/dev/null; grep -h URIs /etc/apt/sources.list.d/ubuntu.sources | head -4; bash /mnt/c/Users/Administrator/Documents/deepseek-harness/default-workspace/hakios-pkr110-handoff/env/install/install-wsl.sh"

echo ============================================
echo  DONE
echo ============================================
pause
