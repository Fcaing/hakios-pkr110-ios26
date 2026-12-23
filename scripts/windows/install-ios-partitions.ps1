param(
    [string]$Ipsw = "",
    [string]$Serial = "",
    [string]$Distro = "",
    [switch]$Force,
    [switch]$DryRun,
    [switch]$AutoDownloadPlatformTools,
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
    public static int RunWithInput(string exe, string args, string stdinText, bool stream) {
        var psi = new ProcessStartInfo(exe, args) { UseShellExecute = false, CreateNoWindow = true, RedirectStandardInput = true, RedirectStandardOutput = true, RedirectStandardError = true };
        try { psi.EnvironmentVariables["WSL_UTF8"] = "1"; psi.EnvironmentVariables["PYTHONUTF8"] = "1"; psi.EnvironmentVariables["PYTHONIOENCODING"] = "utf-8"; } catch {}
        Action<string> emit = ln => { if (stream) { Console.Out.WriteLine(ln); Console.Out.Flush(); } };
        using (var p = Process.Start(psi)) {
            var t1 = new Thread(() => Pump(p.StandardOutput.BaseStream, emit)) { IsBackground = true };
            var t2 = new Thread(() => Pump(p.StandardError.BaseStream, emit)) { IsBackground = true };
            t1.Start(); t2.Start();
            if (!string.IsNullOrEmpty(stdinText)) { byte[] b = new UTF8Encoding(false).GetBytes(stdinText); p.StandardInput.BaseStream.Write(b, 0, b.Length); }
            p.StandardInput.Close(); p.WaitForExit(); t1.Join(3000); t2.Join(3000); return p.ExitCode;
        }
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
    Write-Host "一加 Ace 5 Pro (pkr110) iOS 26 系统盘 / 数据卷 / NVRAM 自动写入工具"
    Write-Host ""
    Write-Host "常用用法："
    Write-Host "  .\install-ios-partitions.ps1                       # 自动检测已有 APFS（有则跳过保护数据），无则流式写入"
    Write-Host "  .\install-ios-partitions.ps1 -Ipsw <路径> -Force   # 忽略现有数据，强制重写 darwin / darwin_var / darwin_nvram"
    Write-Host "  .\install-ios-partitions.ps1 -DryRun               # 仅预览操作步骤，不接触手机"
    Write-Host ""
    Write-Host "安全保障："
    Write-Host "  - 仅操作新建的 darwin / darwin_var / darwin_nvram 分区，绝不触碰安卓 userdata 与 boot_a。"
    Write-Host "  - 采用流式分块管道写入，零手机 /tmp 与 /data 临时空间占用。"
    exit 0
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$ToolsPt  = Join-Path $RepoRoot "tools\platform-tools"
$WorkDir  = "/root/pkr110-oneclick"

function Convert-ToWslPath([string]$WinPath) {
    $full = [System.IO.Path]::GetFullPath($WinPath)
    if ($full -match '^([A-Za-z]):\\(.*)$') {
        return "/mnt/$($Matches[1].ToLower())/$($Matches[2] -replace '\\', '/')"
    }
    throw "无法转换路径为 WSL 格式: $WinPath"
}

function Find-Tool([string]$Name) {
    $cmd = Get-Command "$Name.exe" -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    foreach ($c in @(
        (Join-Path $ToolsPt "$Name.exe"),
        (Join-Path $env:LOCALAPPDATA "Android\Sdk\platform-tools\$Name.exe"),
        "C:\platform-tools\$Name.exe"
    )) {
        if ($c -and (Test-Path $c)) { return $c }
    }
    return $null
}

function Invoke-NativeQuiet([string]$Exe, [string[]]$ArgList) {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $raw = & $Exe @ArgList 2>&1
        $lines = @($raw | ForEach-Object { "$_" } | Where-Object { $_ -notmatch '^\*\s*daemon\s' })
        return ($lines -join "`n").Trim()
    } finally {
        $ErrorActionPreference = $prev
    }
}

function Invoke-WslStream([string]$BashScript) {
    $wslArgs = @()
    if (-not [string]::IsNullOrWhiteSpace($Distro)) { $wslArgs += @("-d", $Distro) }
    $wslArgs += @("-u", "root", "--", "bash", "-c", "tr -d '\r' | bash -s")
    $argStr = (@($wslArgs) | ForEach-Object { Quote-Arg "$_" }) -join ' '
    $clean = ($BashScript -replace "`r`n", "`n").TrimStart([char]0xFEFF) + "`n"
    return [int][Pkr110SmartIo]::RunWithInput("wsl.exe", $argStr, $clean, $true)
}

function Get-WslFileSize([string]$WslPath) {
    $wslArgs = @()
    if (-not [string]::IsNullOrWhiteSpace($Distro)) { $wslArgs += @("-d", $Distro) }
    $esc = $WslPath -replace "'", "'\''"
    $wslArgs += @("-u", "root", "--", "bash", "-c", "stat -c %s '$esc'")
    $argStr = (@($wslArgs) | ForEach-Object { Quote-Arg "$_" }) -join ' '
    $outTxt = ""
    $rc = [Pkr110SmartIo]::Run("wsl.exe", $argStr, $false, [ref]$outTxt)
    if ($rc -ne 0) { throw "无法获取 WSL 文件大小（退出码 $rc）: $WslPath`n$outTxt" }
    $matches = [regex]::Matches($outTxt, '(?m)^\s*(\d+)\s*$')
    if ($matches.Count -eq 0) { throw "无法解析 WSL 文件大小: $WslPath`n$outTxt" }
    $val = [int64]$matches[$matches.Count - 1].Groups[1].Value
    if ($val -le 0) { throw "WSL 文件为空或无效（$val 字节）: $WslPath" }
    return $val
}

$Adb = Find-Tool "adb"
if (-not $Adb) {
    if ($DryRun) {
        $Adb = "<adb.exe>"
    } elseif ($AutoDownloadPlatformTools) {
        New-Item -ItemType Directory -Force -Path $ToolsPt | Out-Null
        $zip = Join-Path $RepoRoot "tools\platform-tools-latest-windows.zip"
        Invoke-WebRequest -Uri "https://dl.google.com/android/repository/platform-tools-latest-windows.zip" -OutFile $zip
        Expand-Archive -Path $zip -DestinationPath (Join-Path $RepoRoot "tools") -Force
        Remove-Item -Force $zip
        $Adb = Find-Tool "adb"
    } else {
        throw "缺少 adb.exe，请先安装 platform-tools 或加参数 -AutoDownloadPlatformTools。"
    }
}

$SelArgs = @()
if (-not [string]::IsNullOrWhiteSpace($Serial)) { $SelArgs = @("-s", $Serial) }

Write-Host "=== hakios-pkr110-ios26 iOS 26 系统与数据分区自动写入工具 ==="
Write-Host "ADB 工具 : $Adb"
Write-Host "强制重写 : $Force"
Write-Host "安全原则 : 仅操作 darwin / darwin_var / darwin_nvram，绝不触碰安卓 userdata 与 boot_a。" -ForegroundColor Cyan

if ($DryRun) {
    Write-Host ""
    Write-Host "=== 干跑预览模式（不会向手机写入任何数据） ===" -ForegroundColor Yellow
    Write-Host "  1. 检测 ADB Root（支持 TWRP uid=0 或 Root 安卓 su -c）"
    Write-Host "  2. 解析 darwin / darwin_var / darwin_nvram 的设备节点或 /dev/block/sda 起始 LBA 与块数"
    Write-Host "  3. 若未加 -Force 且 darwin 与 darwin_var 均含 APFS NXSB 容器头，直接跳过保护现有数据"
    Write-Host "  4. 若缺失 WSL 解密 DMG，自动从 IPSW 使用 fast_aea_decrypt.py 解密 os/systemos/appos.dmg"
    Write-Host "  5. 通过 4 MiB 分块管道流式写入 darwin（零手机 /tmp 与 /data 占用）并复验三份 NXSB"
    Write-Host "  6. 在 WSL 调用 mkapfs.py 初始化空 APFS 数据卷写入 darwin_var，并清零 darwin_nvram 前 1 MiB"
    exit 0
}

# 1. ADB Root 校验
$state = Invoke-NativeQuiet $Adb ($SelArgs + @("get-state"))
if ($state -notin @("device", "recovery")) {
    throw "未检测到在线 ADB 设备（状态='$state'）。请保持手机在 TWRP Recovery 或已授权 Root ADB 的安卓系统中。"
}
$directUid = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "id -u"))
$script:IsTwrpMode   = ($state -eq "recovery")
$script:IsDirectRoot = ($directUid -eq "0")
if (-not $script:IsDirectRoot) {
    $suUid = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "su -c 'id -u'"))
    if ($suUid -ne "0") {
        throw "ADB 未获得 Root 权限（uid='$directUid', su='$suUid'）。请进入 TWRP Recovery 或授予 Shell Root 权限。"
    }
}

function Invoke-RootCmd([string]$Cmd) {
    if ($script:IsDirectRoot) {
        return Invoke-NativeQuiet $Adb ($SelArgs + @("shell", $Cmd))
    }
    return Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "su -c '$Cmd'"))
}

# 2. 解析 darwin / darwin_var / darwin_nvram 起始 LBA 与块数
function Get-PartLayout {
    $layout = @{}
    $sgOut = Invoke-RootCmd "sgdisk --print /dev/block/sda"
    foreach ($line in ($sgOut -split "`r?`n")) {
        if ($line -match '^\s*(\d+)\s+(\d+)\s+(\d+)\s+[\d\.]+\s+\S+\s+[0-9A-Fa-f]+\s+(darwin(?:_var|_nvram)?)\s*$') {
            $name = $Matches[4]
            $start = [int64]$Matches[2]
            $end   = [int64]$Matches[3]
            $layout[$name] = @{ FirstLba = $start; Blocks = ($end - $start + 1L) }
        }
    }
    if (-not $layout.ContainsKey("darwin") -or -not $layout.ContainsKey("darwin_var")) {
        $bkRoot = Join-Path $RepoRoot "backups"
        $planFile = Get-ChildItem -Path $bkRoot -Filter "gpt-plan.json" -Recurse -ErrorAction SilentlyContinue |
                    Sort-Object LastWriteTime -Descending | Select-Object -First 1
        if ($planFile) {
            $pj = [System.IO.File]::ReadAllText($planFile.FullName, [System.Text.Encoding]::UTF8) | ConvertFrom-Json
            foreach ($n in @("darwin", "darwin_var", "darwin_nvram")) {
                $p = $pj.partitions.$n
                if ($p) {
                    $s = [int64]$p.first_lba
                    $e = [int64]$p.last_lba
                    $layout[$n] = @{ FirstLba = $s; Blocks = ($e - $s + 1L) }
                }
            }
        }
    }
    return $layout
}

$layout = Get-PartLayout
if (-not $layout.ContainsKey("darwin") -or -not $layout.ContainsKey("darwin_var")) {
    throw "未检测到 darwin / darwin_var 分区！请先完成步骤 8（无损缩容并写入新 GPT）。"
}
$dLba   = [int64]$layout["darwin"].FirstLba
$dBlks  = [int64]$layout["darwin"].Blocks
$vLba   = [int64]$layout["darwin_var"].FirstLba
$vBlks  = [int64]$layout["darwin_var"].Blocks
$nLba   = if ($layout.ContainsKey("darwin_nvram")) { [int64]$layout["darwin_nvram"].FirstLba } else { 0L }
$nBlks  = if ($layout.ContainsKey("darwin_nvram")) { [int64]$layout["darwin_nvram"].Blocks } else { 0L }

Write-Host ("分区布局 : darwin LBA={0} ({1:0.00} GiB) | darwin_var LBA={2} ({3:0.00} GiB) | darwin_nvram LBA={4} ({5} MiB)" -f `
    $dLba, ($dBlks * 4096.0 / 1073741824.0), $vLba, ($vBlks * 4096.0 / 1073741824.0), $nLba, [Math]::Round($nBlks * 4096.0 / 1048576.0)) -ForegroundColor Cyan

# 3. 检查是否已包含有效 APFS（默认保护已有数据）
function Test-NxsbAtLba([int64]$Lba) {
    $hex = Invoke-RootCmd "dd if=/dev/block/sda bs=4096 skip=$Lba count=1 2>/dev/null | od -An -tx1 -j 32 -N 4 | tr -d ' \r\n\t'"
    return ($hex -eq "4e585342")
}

$hasDarwin = Test-NxsbAtLba $dLba
$hasVar    = Test-NxsbAtLba $vLba
Write-Host ("APFS 探测: darwin={0} | darwin_var={1}" -f $(if ($hasDarwin) { "NXSB 有效" } else { "空/无效" }), $(if ($hasVar) { "NXSB 有效" } else { "空/无效" }))

if (-not $Force -and $hasDarwin -and $hasVar) {
    Write-Host "[PROGRESS] 100 | 检测到 darwin 与 darwin_var 已有有效 APFS，跳过重写（保护现有 iOS 数据）"
    Write-Host "[沿用现有分区] 检测到 darwin 与 darwin_var 已包含有效 APFS 系统/数据卷，已跳过重写以保护现有 iOS 数据（如需重装请勾选「强制重写 iOS 分区」或加 -Force）。" -ForegroundColor Green
    exit 0
}

# 4. 确保 WSL 侧有三个解密 DMG（os.dmg / systemos.dmg / appos.dmg）
if ([string]::IsNullOrWhiteSpace($Ipsw)) {
    $found = Get-ChildItem -Path (Join-Path $RepoRoot "inputs") -Filter "*.ipsw" -File -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($found) { $Ipsw = $found.FullName }
}
$wslRepo = Convert-ToWslPath $RepoRoot
$wslIpsw = if (-not [string]::IsNullOrWhiteSpace($Ipsw) -and (Test-Path $Ipsw)) { Convert-ToWslPath $Ipsw } else { "" }

Write-Host "[PROGRESS] 5 | 正在检查或准备解密后的 iOS 26 三容器镜像 (os/systemos/appos.dmg)..."
$prepDmgSh = @"
set -euo pipefail
sed -i 's/\x0d$//' "$wslRepo/scripts/wsl/fast_aea_decrypt.py" "$wslRepo/scripts/wsl/mkapfs.py" 2>/dev/null || true
DMGS_DIR="$WorkDir/ipsw-unpacked/dmgs"
mkdir -p "`$DMGS_DIR"
if [ -s "`$DMGS_DIR/os.dmg" ] && [ -s "`$DMGS_DIR/systemos.dmg" ] && [ -s "`$DMGS_DIR/appos.dmg" ]; then
    echo "DMGS_READY=1"
    exit 0
fi
IPSW_WIN="$wslIpsw"
if [ -z "`$IPSW_WIN" ] || [ ! -f "`$IPSW_WIN" ]; then
    echo "ERROR: 缺少解密 DMG（`$DMGS_DIR/*.dmg），且未找到本地 .ipsw 供自动解密。请在步骤 3 下载或在选项中选择 .ipsw。" >&2
    exit 2
fi
TMPW="$WorkDir/tmp-dmgs"
mkdir -p "`$TMPW"
unzip -o -q -j "`$IPSW_WIN" BuildManifest.plist -d "`$TMPW"
python3 - "`$TMPW/BuildManifest.plist" > "`$TMPW/parts" <<'PY'
import plistlib, sys
with open(sys.argv[1], "rb") as f:
    m = plistlib.load(f)
ident = m["BuildIdentities"][0]["Manifest"]
for key, name in (
    ("OS", "rootfs"),
    ("Cryptex1,SystemOS", "cryptex/os"),
    ("Cryptex1,AppOS", "cryptex/app"),
):
    if key in ident and "Info" in ident[key] and "Path" in ident[key]["Info"]:
        print(name, ident[key]["Info"]["Path"])
PY
while read -r name path; do
    case "`$name" in
        rootfs)
            if [ ! -s "`$DMGS_DIR/os.dmg" ]; then
                python3 -u "$wslRepo/scripts/wsl/fast_aea_decrypt.py" decrypt --ipsw "`$IPSW_WIN" --member "`$path" -o "`$DMGS_DIR/os.dmg" --progress-start 6 --progress-end 25 --label "解密 os.dmg"
            fi
            ;;
        cryptex/os)
            if [ ! -s "`$DMGS_DIR/systemos.dmg" ]; then
                python3 -u "$wslRepo/scripts/wsl/fast_aea_decrypt.py" decrypt --ipsw "`$IPSW_WIN" --member "`$path" -o "`$DMGS_DIR/systemos.dmg" --progress-start 25 --progress-end 38 --label "解密 systemos.dmg"
            fi
            ;;
        cryptex/app)
            if [ ! -s "`$DMGS_DIR/appos.dmg" ]; then
                if [[ "`$path" == *.aea ]]; then
                    python3 -u "$wslRepo/scripts/wsl/fast_aea_decrypt.py" decrypt --ipsw "`$IPSW_WIN" --member "`$path" -o "`$DMGS_DIR/appos.dmg" --progress-start 38 --progress-end 40 --label "解密 appos.dmg"
                else
                    unzip -o -q -j "`$IPSW_WIN" "`$path" -d "`$TMPW"
                    mv -f "`$TMPW/`$(basename "`$path")" "`$DMGS_DIR/appos.dmg"
                fi
            fi
            ;;
    esac
done < "`$TMPW/parts"
rm -rf "`$TMPW"
test -s "`$DMGS_DIR/os.dmg" && test -s "`$DMGS_DIR/systemos.dmg" && test -s "`$DMGS_DIR/appos.dmg"
echo "DMGS_READY=1"
"@
$rc = Invoke-WslStream $prepDmgSh
if ($rc -ne 0) { throw "准备 iOS 26 三容器 DMG 失败（退出码 $rc）。" }

# 5. 分块 adb push 写入 darwin（三容器 APFS，100% 比特精确，手机仅需 256 MiB 临时空间）
$chunkWin = Join-Path $RepoRoot "out\.ios-chunk.tmp"
$chunkWsl = Convert-ToWslPath $chunkWin
$remoteChunk = if ($script:IsTwrpMode) { "/tmp/pkr110_chunk.bin" } else { "/data/local/tmp/pkr110_chunk.bin" }
New-Item -ItemType Directory -Force -Path (Join-Path $RepoRoot "out") | Out-Null

$osBytes  = Get-WslFileSize "$WorkDir/ipsw-unpacked/dmgs/os.dmg"
$sysBytes = Get-WslFileSize "$WorkDir/ipsw-unpacked/dmgs/systemos.dmg"
$appBytes = Get-WslFileSize "$WorkDir/ipsw-unpacked/dmgs/appos.dmg"
$osBlks   = [int64][Math]::Ceiling($osBytes / 4096.0)
$sysBlks  = [int64][Math]::Ceiling($sysBytes / 4096.0)
$appBlks  = [int64][Math]::Ceiling($appBytes / 4096.0)
$totBytes = $osBytes + $sysBytes + $appBytes
$totBlks  = $osBlks + $sysBlks + $appBlks
if ($totBlks -gt $dBlks) {
    throw "三容器总块数 $totBlks 超过 darwin 分区容量 $dBlks！"
}

$dmgPlan = @(
    @{ Name = "os.dmg";       WslPath = "$WorkDir/ipsw-unpacked/dmgs/os.dmg";       Size = $osBytes;  Blks = $osBlks },
    @{ Name = "systemos.dmg"; WslPath = "$WorkDir/ipsw-unpacked/dmgs/systemos.dmg"; Size = $sysBytes; Blks = $sysBlks },
    @{ Name = "appos.dmg";    WslPath = "$WorkDir/ipsw-unpacked/dmgs/appos.dmg";    Size = $appBytes; Blks = $appBlks }
)

$chunkSize = 268435456L # 256 MiB
$curLba = $dLba
$writtenAll = 0L
$sw = [System.Diagnostics.Stopwatch]::StartNew()
try {
    foreach ($item in $dmgPlan) {
        $name = $item.Name
        $sz   = [int64]$item.Size
        $wSrc = $item.WslPath
        $sent = 0L
        $off  = 0L
        Write-Host ("=== 正在分块写入 {0} ({1:0.0} MiB) -> sda LBA {2} ===" -f $name, ($sz / 1048576.0), $curLba) -ForegroundColor Cyan
        while ($off -lt $sz) {
            $take = [Math]::Min($chunkSize, $sz - $off)
            $padTake = [int64]([Math]::Ceiling($take / 4096.0) * 4096L)
            $slicePy = "import os,sys; s,d,o,t=sys.argv[1],sys.argv[2],int(sys.argv[3]),int(sys.argv[4]); fi=open(s,'rb'); fi.seek(o); b=fi.read(t); fi.close(); rem=len(b)%4096; b=(b+b'\0'*(4096-rem)) if rem else b; fo=open(d,'wb'); fo.write(b); fo.close()"
            $prevEap = $ErrorActionPreference
            $ErrorActionPreference = "Continue"
            & wsl.exe -u root -- python3 -c $slicePy $wSrc $chunkWsl $off $take 2>$null | Out-Null
            $sliceRc = $LASTEXITCODE
            $ErrorActionPreference = $prevEap
            if ($sliceRc -ne 0 -or -not (Test-Path $chunkWin)) { throw "切片读取 $name 偏移 $off 失败（退出码 $sliceRc）！" }

            $pushOk = $false
            $pushOut = ""
            $pushRc = -1
            for ($pa = 1; $pa -le 3; $pa++) {
                $prevEap = $ErrorActionPreference
                $ErrorActionPreference = "Continue"
                $pushOut = (& $Adb @SelArgs push $chunkWin $remoteChunk 2>&1 | Out-String).Trim()
                $pushRc = $LASTEXITCODE
                $ErrorActionPreference = $prevEap
                if ($pushRc -eq 0) { $pushOk = $true; break }
                if ($pa -lt 3) {
                    Write-Host ("  [重试 {0}/3] adb push 分块失败（{1} 偏移 {2}，退出码 {3}: {4}），等待 ADB 恢复..." -f $pa, $name, $off, $pushRc, $pushOut) -ForegroundColor Yellow
                    $wEnd = (Get-Date).AddSeconds(30)
                    while ((Get-Date) -lt $wEnd) {
                        $wst = Invoke-NativeQuiet $Adb ($SelArgs + @("get-state"))
                        if ($wst -in @("device", "recovery")) { break }
                        Start-Sleep -Seconds 2
                    }
                    Start-Sleep -Seconds 2
                }
            }
            if (-not $pushOk) { throw "adb push 分块失败（$name 偏移 $off，退出码 $pushRc）: $pushOut" }

            $seekLba = $curLba + [int64]($off / 4096L)
            $ddCmd = "dd if=$remoteChunk of=/dev/block/sda bs=4096 seek=$seekLba conv=notrunc,fsync && rm -f $remoteChunk"
            $prevEap = $ErrorActionPreference
            $ErrorActionPreference = "Continue"
            if ($script:IsDirectRoot) {
                $ddOut = (& $Adb @SelArgs shell $ddCmd 2>&1 | Out-String).Trim()
            } else {
                $ddOut = (& $Adb @SelArgs shell "su -c '$ddCmd'" 2>&1 | Out-String).Trim()
            }
            $ddRc = $LASTEXITCODE
            $ErrorActionPreference = $prevEap
            if ($ddRc -ne 0) { throw "手机端 dd 写入失败（$name LBA $seekLba）: $ddOut" }

            $off += $take
            $sent += $padTake
            $writtenAll += $take
            $pct = 40 + [int]([Math]::Min(1.0, $writtenAll / [double]$totBytes) * 48)
            $rate = ($writtenAll / 1048576.0) / [Math]::Max(0.001, $sw.Elapsed.TotalSeconds)
            Write-Host ("[PROGRESS] {0} | 写入 {1}: {2:0}/{3:0} MiB ({4:0.0} MB/s)" -f $pct, $name, ($off / 1048576.0), ($sz / 1048576.0), $rate)
        }
        $curLba += [int64]$item.Blks
    }
} finally {
    Remove-Item $chunkWin -Force -ErrorAction SilentlyContinue
}

if (-not (Test-NxsbAtLba $dLba)) {
    throw "写后校验失败：darwin 容器 1 (os.dmg) LBA $dLba 未检测到 APFS NXSB 魔数！"
}
if (-not (Test-NxsbAtLba ($dLba + $osBlks))) {
    throw "写后校验失败：darwin 容器 2 (systemos.dmg) LBA $($dLba + $osBlks) 未检测到 APFS NXSB 魔数！"
}
if (-not (Test-NxsbAtLba ($dLba + $osBlks + $sysBlks))) {
    throw "写后校验失败：darwin 容器 3 (appos.dmg) LBA $($dLba + $osBlks + $sysBlks) 未检测到 APFS NXSB 魔数！"
}
Write-Host "[OK] darwin 三容器系统盘（os/systemos/appos）全部写入并通过 3 处 NXSB 魔数校验！" -ForegroundColor Green

# 6. 初始化空 APFS 数据卷写入 darwin_var，并清零 darwin_nvram 前 1 MiB
Write-Host "[PROGRESS] 90 | 正在生成并写入空的 APFS 数据卷 -> darwin_var (LBA $vLba)..."
$varTmpWin = Join-Path $RepoRoot "out\darwin_var-head.img"
$varWslOut = Convert-ToWslPath $varTmpWin
$mkVarSh = @"
set -euo pipefail
WORKV="$WorkDir/darwin-var-fmt"
rm -rf "`$WORKV"
mkdir -p "`$WORKV/empty"
python3 "$wslRepo/scripts/wsl/mkapfs.py" -o "`$WORKV/darwin_var.img" --blocks $vBlks "Data=`$WORKV/empty,role=data"
python3 - "`$WORKV/darwin_var.img" "$varWslOut" <<'PY'
import os, sys
src_p, out_p = sys.argv[1], sys.argv[2]
sz = os.path.getsize(src_p)
last_nz = 0
with open(src_p, "rb") as f:
    off = 0
    while off < sz:
        try:
            d = os.lseek(f.fileno(), off, os.SEEK_DATA)
        except OSError:
            break
        try:
            h = os.lseek(f.fileno(), d, os.SEEK_HOLE)
        except OSError:
            h = sz
        if h > last_nz:
            last_nz = h
        off = h
prefix = max(16 * 1024 * 1024, ((last_nz + 4 * 1024 * 1024 - 1) // (4 * 1024 * 1024)) * (4 * 1024 * 1024))
os.makedirs(os.path.dirname(out_p), exist_ok=True)
with open(src_p, "rb") as src, open(out_p, "wb") as dst:
    rem = prefix
    while rem > 0:
        chunk = src.read(min(4 * 1024 * 1024, rem))
        if not chunk:
            break
        dst.write(chunk)
        rem -= len(chunk)
print(f"WROTE_VAR_HEAD={out_p} ({prefix} B)")
PY
rm -rf "`$WORKV"
"@
$rc = Invoke-WslStream $mkVarSh
if ($rc -ne 0 -or -not (Test-Path $varTmpWin)) { throw "生成 darwin_var 空 APFS 容器失败！" }

try {
    $remoteVar = if ($script:IsTwrpMode) { "/tmp/darwin_var-head.img" } else { "/data/local/tmp/darwin_var-head.img" }
    [void](Invoke-NativeQuiet $Adb ($SelArgs + @("push", $varTmpWin, $remoteVar)))
    [void](Invoke-RootCmd "dd if=$remoteVar of=/dev/block/sda bs=4096 seek=$vLba conv=notrunc,fsync && rm -f $remoteVar")
} finally {
    Remove-Item $varTmpWin -Force -ErrorAction SilentlyContinue
}
if (-not (Test-NxsbAtLba $vLba)) {
    throw "写后校验失败：darwin_var 起始 LBA $vLba 未检测到 APFS NXSB 魔数！"
}
Write-Host "[OK] darwin_var 空 APFS 数据卷写入并校验通过！" -ForegroundColor Green

if ($nLba -gt 0 -and $nBlks -ge 256) {
    Write-Host "[PROGRESS] 97 | 正在初始化 darwin_nvram（清零前 1 MiB）..."
    [void](Invoke-RootCmd "dd if=/dev/zero of=/dev/block/sda bs=4096 seek=$nLba count=256 conv=notrunc,fsync")
    Write-Host "[OK] darwin_nvram 初始化完成！" -ForegroundColor Green
}

Write-Host "[PROGRESS] 100 | iOS 26 系统盘 / 数据卷 / NVRAM 全部写入完成！"
Write-Host "[完成] darwin、darwin_var、darwin_nvram 均已就绪并校验通过，请继续下一步编译并启动 iOS 26！" -ForegroundColor Green
exit 0
