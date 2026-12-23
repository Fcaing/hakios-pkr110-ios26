param(
    [ValidateSet("full", "all", "check", "deps", "xnuloader", "ath12k", "usbcdc", "kernel", "userland", "ramdisk", "uefi", "ipsw", "bootimg")]
    [string]$Target = "all",
    [string]$Distro = "",
    [string]$WorkDir = "/root/pkr110-oneclick",
    [string]$OutDir = "",
    [int]$Jobs = 0,
    [switch]$NoApt,
    [switch]$ForceFresh,
    [switch]$Help
)

try {
    if (-not [Console]::IsOutputRedirected) { & "$env:SystemRoot\System32\chcp.com" 65001 > $null }
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [Console]::InputEncoding  = $utf8NoBom
    [Console]::OutputEncoding = $utf8NoBom
    $OutputEncoding           = $utf8NoBom
} catch {}
$env:WSL_UTF8             = "1"
$env:PYTHONUTF8           = "1"
$env:PYTHONIOENCODING     = "utf-8"
$ErrorActionPreference    = "Stop"

if (-not ("Pkr110SmartIo" -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Threading;
public static class Pkr110SmartIo {
    public static string Decode(byte[] raw, int count) { return Decode(raw, count, false); }
    public static string Decode(byte[] raw, int count, bool forceU16) {
        if (raw == null || count <= 0) return "";
        int off = 0;
        if (count >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) return Encoding.Unicode.GetString(raw, 2, count - 2).Replace("\0", "").TrimEnd('\r');
        if (count >= 2 && raw[0] == 0xFE && raw[1] == 0xFF) return Encoding.BigEndianUnicode.GetString(raw, 2, count - 2).Replace("\0", "").TrimEnd('\r');
        if (forceU16) {
            int uo = 0, ul = count; if (ul > 0 && raw[0] == 0) { uo = 1; ul--; }
            if (ul > 0 && (ul & 1) == 1) { byte[] pad = new byte[ul + 1]; Buffer.BlockCopy(raw, uo, pad, 0, ul); return Encoding.Unicode.GetString(pad).Replace("\0", "").TrimEnd('\r'); }
            return Encoding.Unicode.GetString(raw, uo, ul).Replace("\0", "").TrimEnd('\r');
        }
        if (count >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) off = 3;
        int len = count - off; if (len <= 0) return "";
        if (len >= 2 && (len & 1) == 0 && raw[off + len - 2] == 0x0D && raw[off + len - 1] == 0x00) return Encoding.Unicode.GetString(raw, off, len).Replace("\0", "").TrimEnd('\r');
        int z = 0, oz = 0, ez = 0;
        for (int i = 0; i < len; i++) { if (raw[off + i] == 0) { z++; if ((i & 1) == 1) oz++; else ez++; } }
        if (z > 0 && (oz * 5 >= len || ez * 5 >= len)) {
            int uo = off, ul = len;
            if (ez > oz && raw[uo] == 0) { uo++; ul--; }
            if (ul > 0 && (ul & 1) == 1) { byte[] pad = new byte[ul + 1]; Buffer.BlockCopy(raw, uo, pad, 0, ul); return Encoding.Unicode.GetString(pad).Replace("\0", "").TrimEnd('\r'); }
            return Encoding.Unicode.GetString(raw, uo, ul).Replace("\0", "").TrimEnd('\r');
        }
        try { return new UTF8Encoding(false, true).GetString(raw, off, len).TrimEnd('\r'); }
        catch { return Encoding.Default.GetString(raw, off, len).TrimEnd('\r'); }
    }
    private static bool IsU16Line(byte[] raw, int count) {
        if (raw == null || count < 2) return false;
        if (raw[0] == 0xFF && raw[1] == 0xFE) return true;
        if ((count & 1) == 0 && raw[count - 2] == 0x0D && raw[count - 1] == 0x00) return true;
        int oz = 0, ez = 0; for (int i = 0; i < count; i++) { if (raw[i] == 0) { if ((i & 1) == 1) oz++; else ez++; } }
        return (oz * 5 >= count || ez * 5 >= count);
    }
    private static void Pump(Stream s, Action<string> emit) {
        byte[] buf = new byte[4096]; MemoryStream ms = new MemoryStream(256); bool skip0 = false, u16 = false; int n;
        while ((n = s.Read(buf, 0, buf.Length)) > 0) {
            for (int i = 0; i < n; i++) {
                byte b = buf[i];
                if (skip0) { skip0 = false; if (b == 0) { u16 = true; continue; } }
                if (b == 0x0A) { byte[] arr = ms.ToArray(); if (!u16 && IsU16Line(arr, arr.Length)) u16 = true; emit(Decode(arr, arr.Length, u16)); ms.SetLength(0); skip0 = true; }
                else ms.WriteByte(b);
            }
        }
        if (ms.Length > 0) { byte[] arr = ms.ToArray(); emit(Decode(arr, arr.Length, u16)); }
    }
    public static int Run(string exe, string args, bool stream, out string output) {
        var psi = new ProcessStartInfo(exe, args) { UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true };
        try { psi.EnvironmentVariables["WSL_UTF8"] = "1"; psi.EnvironmentVariables["PYTHONUTF8"] = "1"; psi.EnvironmentVariables["PYTHONIOENCODING"] = "utf-8"; } catch {}
        var lines = new List<string>(); object lk = new object();
        Action<string> emit = ln => { if (stream) { Console.Out.WriteLine(ln); Console.Out.Flush(); } lock (lk) { lines.Add(ln); } };
        using (var p = Process.Start(psi)) {
            var t1 = new Thread(() => Pump(p.StandardOutput.BaseStream, emit)) { IsBackground = true };
            var t2 = new Thread(() => Pump(p.StandardError.BaseStream, emit)) { IsBackground = true };
            t1.Start(); t2.Start(); p.WaitForExit(); t1.Join(3000); t2.Join(3000);
            output = string.Join("\n", lines.ToArray()); return p.ExitCode;
        }
    }
}
'@
}

function Quote-Arg([string]$a) {
    if ($null -eq $a -or $a.Length -eq 0) { return '""' }
    if ($a -notmatch '[\s"]') { return $a }
    return '"' + ($a -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"'
}

if ($Help) {
    Write-Host "一加 Ace 5 Pro (pkr110) iOS 26 Windows 一键构建工具（基于 WSL2）"
    Write-Host ""
    Write-Host "常用用法："
    Write-Host "  .\build.cmd -Target full             # 完整一键构建（UEFI + 用户态 + Ramdisk + 内核 + usbcdc + 96 MiB 镜像，单次同步）"
    Write-Host "  .\build.cmd                          # 全量构建 xnuloader + 内核 + usbcdc（inputs\ 齐全时自动打包 bootimg）"
    Write-Host "  .\build.cmd -Target check            # 检查 WSL2 工具链、依赖缓存与 inputs\ 文件状态"
    Write-Host "  .\build.cmd -Target deps             # 安装 Ubuntu 编译依赖并拉取固定版本上游仓库"
    Write-Host "  .\build.cmd -Target xnuloader        # 仅编译 loader.efi 与 loader-phone.efi"
    Write-Host "  .\build.cmd -Target ath12k           # 仅编译 QCC2072 Wi-Fi 7 驱动 ath12k.o"
    Write-Host "  .\build.cmd -Target usbcdc           # 仅编译 Dual-CDC 静态库 libPkr110UsbCdc.a"
    Write-Host "  .\build.cmd -Target kernel           # 仅编译 XNU 12377.121.6 内核"
    Write-Host "  .\build.cmd -Target userland         # 编译 11 个核心 ARM64 iOS 用户态工具与 libmetal_compat.dylib"
    Write-Host "  .\build.cmd -Target ramdisk          # 自动组装 32 MiB 启动 ramdisk-pkr110.apfs 与获取 flashboot.apfs"
    Write-Host "  .\build.cmd -Target uefi             # 编译 BootShim.bin（256 字节）；有 DXE 驱动时同时编 uefi_fd.bin"
    Write-Host "  .\build.cmd -Target ipsw             # 解密并解包 inputs\*.ipsw"
    Write-Host "  .\build.cmd -Target bootimg          # 打包 96 MiB AVB 启动镜像（需先准备好 inputs\）"
    Write-Host ""
    Write-Host "可选参数："
    Write-Host "  -Distro <名称>     指定 WSL 发行版名称（默认使用系统默认发行版）"
    Write-Host "  -WorkDir <路径>    指定 WSL ext4 编译工作目录（默认 /root/pkr110-oneclick）"
    Write-Host "  -OutDir <路径>     指定 Windows 产物输出目录（默认 <仓库根目录>\out）"
    Write-Host "  -Jobs <N>          并行编译线程数（默认 nproc）"
    Write-Host "  -NoApt             跳过 apt-get 安装步骤（离线/已安装依赖时使用）"
    Write-Host "  -ForceFresh        忽略已有缓存强制重新拉取与构建"
    exit 0
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $RepoRoot "out"
}

function Invoke-Wsl {
    param([string]$Command)
    $Command = ($Command -replace "`r`n", "`n") -replace "`r", ""
    $wslArgs = @()
    if (-not [string]::IsNullOrWhiteSpace($Distro)) {
        $wslArgs += @("-d", $Distro)
    }
    if ($WorkDir -match '^/root(/|$)') {
        $wslArgs += @("-u", "root")
    }
    $wslArgs += @("--", "bash", "-lc", $Command)
    $argStr = (@($wslArgs) | ForEach-Object { Quote-Arg "$_" }) -join ' '
    $outTxt = ""
    $rc = [Pkr110SmartIo]::Run("wsl.exe", $argStr, $true, [ref]$outTxt)
    return [int]$rc
}

function Convert-ToWslPath {
    param([string]$WinPath)
    $full = [System.IO.Path]::GetFullPath($WinPath)
    if ($full -match '^([A-Za-z]):\\(.*)$') {
        $drive = $Matches[1].ToLower()
        $rest = $Matches[2] -replace '\\', '/'
        return "/mnt/$drive/$rest"
    }
    throw "无法将 Windows 路径转换为 WSL 路径: $WinPath"
}

Write-Host "=== hakios-pkr110-ios26 Windows 一键构建工具 ==="
Write-Host "仓库目录 : $RepoRoot"
Write-Host "构建目标 : $Target"
Write-Host "WSL 目录 : $WorkDir"
Write-Host "输出目录 : $OutDir"

$wslExe = Get-Command wsl.exe -ErrorAction SilentlyContinue
if (-not $wslExe) {
    Write-Host "[错误] 未检测到 WSL2。请以管理员身份打开 PowerShell 执行：" -ForegroundColor Red
    Write-Host "       wsl --install -d Ubuntu-24.04"
    Write-Host "[排查] 安装完成后重启电脑一次，再重新运行 .\build.cmd。"
    exit 2
}

$rc = Invoke-Wsl "echo WSL_OK >/dev/null"
if ($rc -ne 0) {
    Write-Host "[错误] 无法启动 WSL 发行版（退出码 $rc）。" -ForegroundColor Red
    Write-Host "[排查] 请运行 'wsl -l -v' 检查是否已安装 Ubuntu-24.04 且 VERSION 为 2。"
    exit 3
}

$WslRepoSrc = Convert-ToWslPath $RepoRoot
$WslOutDir  = Convert-ToWslPath $OutDir
$NoAptVal = if ($NoApt) { "1" } else { "0" }
$FreshVal = if ($ForceFresh) { "1" } else { "0" }
$JobsVal = if ($Jobs -gt 0) { "$Jobs" } else { "" }

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

Write-Host "[PROGRESS] 2 | 正在同步源码到 WSL2 高速 ext4 目录..."
Write-Host "=== 正在同步源码到 WSL 高速 ext4 目录（$WorkDir/repo）并规范换行符 ==="
$IpswExclRsync = if ($Target -ne "ipsw") { " --exclude '*.ipsw'" } else { "" }
$IpswCleanCp   = if ($Target -ne "ipsw") { "find '$WorkDir/repo' -maxdepth 3 -name '*.ipsw' -delete 2>/dev/null || true" } else { "" }
$syncCmd = @"
set -euo pipefail
mkdir -p '$WorkDir/repo' '$WorkDir/out'
if command -v rsync >/dev/null 2>&1; then
    rsync -a --delete --exclude '.git' --exclude 'out/' --exclude 'backups/' --exclude 'tools/platform-tools/' --exclude 'tools/python/' --exclude 'tools/usb_driver/' --exclude '*.part' --exclude '*.pkrpart.meta'$IpswExclRsync '$WslRepoSrc/' '$WorkDir/repo/'
else
    rm -rf '$WorkDir/repo'
    mkdir -p '$WorkDir/repo'
    cp -a '$WslRepoSrc/.' '$WorkDir/repo/'
    rm -rf '$WorkDir/repo/.git' '$WorkDir/repo/out' '$WorkDir/repo/backups' '$WorkDir/repo/tools/platform-tools' '$WorkDir/repo/tools/python' '$WorkDir/repo/tools/usb_driver'
    find '$WorkDir/repo' -maxdepth 4 \( -name '*.part' -o -name '*.pkrpart.meta' \) -delete 2>/dev/null || true
    $IpswCleanCp
fi
find '$WorkDir/repo' -not -path '$WorkDir/repo/vendor/*' -type f \( -name '*.sh' -o -name '*.py' -o -name '*.patch' -o -name '*.conf' -o -name '*.conf.example' \) -exec sed -i 's/\x0d$//' {} +
chmod +x '$WorkDir/repo/scripts/wsl/'*.sh '$WorkDir/repo/xnuloader/build.sh' 2>/dev/null || true
"@
$rc = Invoke-Wsl $syncCmd
if ($rc -ne 0) {
    Write-Host "[错误] 同步源码到 WSL 失败（退出码 $rc）。" -ForegroundColor Red
    Write-Host "[排查] 请检查磁盘剩余空间（建议 ≥40 GB）以及仓库路径是否包含特殊字符。"
    exit $rc
}

Write-Host "=== 正在执行 WSL 构建编排脚本 scripts/wsl/pkr110-build.sh（TARGET=$Target）==="
$runCmd = "set -euo pipefail; export REPO='$WorkDir/repo' WORK='$WorkDir' OUT_DIR='$WorkDir/out' TARGET='$Target' NO_APT='$NoAptVal' FORCE_FRESH='$FreshVal' WIN_OUT_DIR='$WslOutDir'; "
if (-not [string]::IsNullOrWhiteSpace($JobsVal)) {
    $runCmd += "export JOBS='$JobsVal'; "
}
$runCmd += "bash '$WorkDir/repo/scripts/wsl/pkr110-build.sh'"

$rc = Invoke-Wsl $runCmd
if ($rc -ne 0) {
    Write-Host "[错误] WSL 构建失败（退出码 $rc）。" -ForegroundColor Red
    Write-Host "[排查] 1) 若提示网络/下载超时，请配置代理后重跑；"
    Write-Host "       2) 若提示缺少 clang-19/cctools，请先执行 .\build.cmd -Target deps；"
    Write-Host "       3) 完整排查步骤见 Documentation\PKR110-iOS26-Guide.pdf 第 4.1 节。"
    exit $rc
}

Write-Host "=== 构建已全部完成！输出文件列表： ===" -ForegroundColor Green
Get-ChildItem -Path $OutDir | Format-Table Name, Length, LastWriteTime -AutoSize
exit 0
