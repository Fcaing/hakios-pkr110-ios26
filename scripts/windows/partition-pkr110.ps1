param(
    [ValidateSet("backup", "partition", "restore")]
    [string]$Mode = "backup",
    [string]$BackupDir = "",
    [int]$IosGib = 0,
    [int]$DarwinGib = 16,
    [int]$NvramMib = 32,
    [int]$MinAndroidGib = 32,
    [string]$Serial = "",
    [string]$Distro = "",
    [ValidateSet("", "a", "b")]
    [string]$AndroidSlot = "",
    [switch]$RestoreRecovery,
    [switch]$KeepTwrp,
    [switch]$KeepOppositeBoot,
    [switch]$SkipF2fsExpand,
    [switch]$NoReboot,
    [switch]$DryRun,
    [switch]$Force,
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
    Write-Host "一加 Ace 5 Pro (pkr110) GPT 备份、TWRP 无损缩容与原厂还原工具"
    Write-Host ""
    Write-Host "常用用法："
    Write-Host "  .\backup-gpt.cmd                                  # 只读备份 sda GPT 与校准分区（TWRP 或 Root 安卓均可）"
    Write-Host "  .\partition-ios.cmd [-IosGib 64] [-DryRun]        # TWRP 在线无损缩容 F2FS 并改 GPT（保留安卓数据！）"
    Write-Host "  .\restore-stock.cmd [-BackupDir <目录>] [-AndroidSlot a|b] [-KeepTwrp] [-KeepOppositeBoot] [-SkipF2fsExpand] [-NoReboot] [-DryRun]"
Write-Host "                                                    # 一键彻底还原（状态检测 + GPT + /data 扩容 + 对侧 boot + 原厂 recovery，保留安卓数据）"
    Write-Host ""
    Write-Host "安全保障："
    Write-Host "  - backup 模式 100% 只读，不向手机写入任何字节。"
    Write-Host "  - partition 模式走 TWRP + F2FS_IOC_RESIZE_FS 无损缩容：保留安卓应用与数据，无需格式化。"
    Write-Host "  - 本脚本永不修改原厂 boot_a（安卓）分区。"
    Write-Host "  - partition 模式须输入：yes（不区分大小写）"
    Write-Host "  - restore   模式支持自动检测状态与备份（或安全 uncarve），输入 yes（不区分大小写）或 RESTORE STOCK 确认"
    exit 0
}

$RepoRoot    = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$ToolsPt     = Join-Path $RepoRoot "tools\platform-tools"
$GptTool     = Join-Path $RepoRoot "scripts\wsl\pkr110_gpt_tool.py"
$ShrinkBuild = Join-Path $RepoRoot "scripts\wsl\build_f2fs_shrink.sh"

$HotPy       = Join-Path $RepoRoot "scripts\windows\hot.py"
$SlotRecord  = Join-Path $RepoRoot "backups\android-slot.txt"
$ExplicitBackupDir = -not [string]::IsNullOrWhiteSpace($BackupDir)

if (-not $ExplicitBackupDir -and $Mode -ne "restore") {
    $stamp = Get-Date -Format "yyyyMMdd-HHmmss"
    $BackupDir = Join-Path $RepoRoot "backups\gpt-$stamp"
}

function Convert-ToWslPath([string]$WinPath) {
    $full = [System.IO.Path]::GetFullPath($WinPath)
    if ($full -match '^([A-Za-z]):\\(.*)$') {
        return "/mnt/$($Matches[1].ToLower())/$($Matches[2] -replace '\\', '/')"
    }
    throw "无法转换路径为 WSL 格式: $WinPath"
}

function Invoke-Wsl([string]$Command) {
    $Command = ($Command -replace "`r`n", "`n") -replace "`r", ""
    $wslArgs = @()
    if (-not [string]::IsNullOrWhiteSpace($Distro)) { $wslArgs += @("-d", $Distro) }
    $wslArgs += @("-u", "root", "--", "bash", "-lc", $Command)
    $argStr = (@($wslArgs) | ForEach-Object { Quote-Arg "$_" }) -join ' '
    $outTxt = ""
    $rc = [Pkr110SmartIo]::Run("wsl.exe", $argStr, $true, [ref]$outTxt)
    return [int]$rc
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

function Ensure-PlatformTools {
    $adb = Find-Tool "adb"
    $fb  = Find-Tool "fastboot"
    if ($adb -and $fb) { return @($adb, $fb) }
    if ($DryRun) {
        Write-Host "[提示] 本地未检测到 adb/fastboot（DryRun 干跑模式使用占位符继续）。" -ForegroundColor Yellow
        return @("<adb.exe>", "<fastboot.exe>")
    }
    $doDl = $AutoDownloadPlatformTools.IsPresent
    if (-not $doDl) {
        $ans = Read-Host "未检测到 adb/fastboot，是否自动下载官方 Google platform-tools 到 tools\platform-tools？(Y/N)"
        $doDl = ($ans -match '^[Yy]')
    }
    if (-not $doDl) {
        throw "缺少 adb.exe 与 fastboot.exe。请安装 Android platform-tools 或加参数 -AutoDownloadPlatformTools。"
    }
    New-Item -ItemType Directory -Force -Path $ToolsPt | Out-Null
    $zip = Join-Path $RepoRoot "tools\platform-tools-latest-windows.zip"
    Invoke-WebRequest -Uri "https://dl.google.com/android/repository/platform-tools-latest-windows.zip" -OutFile $zip
    Expand-Archive -Path $zip -DestinationPath (Join-Path $RepoRoot "tools") -Force
    Remove-Item -Force $zip
    return @((Find-Tool "adb"), (Find-Tool "fastboot"))
}

$pair     = Ensure-PlatformTools
$Adb      = $pair[0]
$Fastboot = $pair[1]
$SelArgs  = @()
if (-not [string]::IsNullOrWhiteSpace($Serial)) { $SelArgs = @("-s", $Serial) }

Write-Host "=== hakios-pkr110-ios26 GPT 分区、TWRP 无损缩容与原厂还原工具 ==="
Write-Host "运行模式 : $Mode"
if (-not [string]::IsNullOrWhiteSpace($BackupDir)) {
    Write-Host "备份目录 : $BackupDir"
} elseif ($Mode -eq "restore") {
    Write-Host "备份目录 : 自动扫描 backups\gpt-*（无备份时自动安全 uncarve 实时 GPT）"
}
Write-Host "安全原则 : 正常流程保留安卓数据无需格式化；永不修改原厂安卓 boot 分区。" -ForegroundColor Cyan

function Find-Python {
    $localPy = Join-Path $RepoRoot "tools\python\python.exe"
    if (Test-Path -LiteralPath $localPy) {
        $lfi = Get-Item -LiteralPath $localPy -ErrorAction SilentlyContinue
        if ($lfi -and $lfi.Length -gt 0) {
            return @{ Exe = $localPy; Prefix = @() }
        }
    }
    foreach ($cand in @("python", "py")) {
        $cmd = Get-Command $cand -ErrorAction SilentlyContinue
        if ($cmd -and $cmd.Source) {
            $fi = Get-Item -LiteralPath $cmd.Source -ErrorAction SilentlyContinue
            if ($fi -and $fi.Length -gt 0) {
                if ($cand -eq "py") { return @{ Exe = $cmd.Source; Prefix = @("-3") } }
                return @{ Exe = $cmd.Source; Prefix = @() }
            }
        }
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

function Invoke-HotQuiet([string[]]$HotArgs) {
    if (-not (Test-Path -LiteralPath $HotPy)) { return @{ Code = -1; Text = "hot.py missing" } }
    $py = Find-Python
    if (-not $py) { return @{ Code = -1; Text = "python missing" } }
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $raw = & $py.Exe @($py.Prefix) $HotPy @HotArgs 2>&1
        $code = [int]$LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prev
    }
    $text = (@($raw) | ForEach-Object { "$_" }) -join "`n"
    return @{ Code = $code; Text = $text.Trim() }
}

function Get-FastbootDevicesText {
    if (-not $Fastboot -or $Fastboot -eq "<fastboot.exe>") { return "" }
    return (Invoke-NativeQuiet $Fastboot @("devices"))
}

function Get-FastbootCurrentSlot([string]$FbSerial = "") {
    if (-not $Fastboot -or $Fastboot -eq "<fastboot.exe>") { return "" }
    $argsList = @()
    if (-not [string]::IsNullOrWhiteSpace($FbSerial)) {
        $argsList += @("-s", $FbSerial)
    } elseif ($SelArgs.Count -gt 0) {
        $argsList += $SelArgs
    }
    $argsList += @("getvar", "current-slot")
    $raw = Invoke-NativeQuiet $Fastboot $argsList
    if ($raw -match 'current-slot:\s*([abAB])') {
        return $Matches[1].ToLower()
    }
    return ""
}

function Resolve-AndroidSlotInfo([string]$AdbSlotHint = "") {
    if (-not [string]::IsNullOrWhiteSpace($AndroidSlot)) {
        return @{ Slot = $AndroidSlot.ToLower(); Source = "命令行参数 -AndroidSlot" }
    }
    if (Test-Path -LiteralPath $SlotRecord) {
        $saved = (Get-Content -LiteralPath $SlotRecord -ErrorAction SilentlyContinue | Out-String).Trim().ToLower()
        if ($saved -in @("a", "b")) {
            return @{ Slot = $saved; Source = "backups\android-slot.txt" }
        }
    }
    if ($AdbSlotHint -in @("a", "b")) {
        return @{ Slot = $AdbSlotHint; Source = "当前 ADB ro.boot.slot_suffix" }
    }
    return @{ Slot = "a"; Source = "默认值（a）" }
}

function Detect-PhoneState {
    $result = @{
        State      = "none"
        Label      = "未检测到在线设备"
        AdbState   = ""
        TwrpVer    = ""
        Slot       = ""
        FbText     = ""
        IosVer     = ""
        IosReply   = ""
        SlotSource = ""
    }

    if ($Adb -and $Adb -ne "<adb.exe>") {
        $adbSt = Invoke-NativeQuiet $Adb ($SelArgs + @("get-state"))
        if ($adbSt -eq "device") {
            $sfx = (Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "getprop ro.boot.slot_suffix"))).ToLower()
            $slot = if ($sfx -in @("_a", "_b")) { $sfx.TrimStart("_") } else { "" }
            $result.State = "android"
            $result.AdbState = "device"
            $result.Slot = $slot
            $result.Label = if ($slot) { "原厂安卓系统（Slot $slot）" } else { "原厂安卓系统" }
            return $result
        }
        if ($adbSt -eq "recovery") {
            $twrpVer = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "getprop ro.twrp.version"))
            $sfx = (Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "getprop ro.boot.slot_suffix"))).ToLower()
            $slot = if ($sfx -in @("_a", "_b")) { $sfx.TrimStart("_") } else { "" }
            $result.State = "twrp"
            $result.AdbState = "recovery"
            $result.TwrpVer = $twrpVer
            $result.Slot = $slot
            $result.Label = if ($twrpVer) { "TWRP Recovery（$twrpVer）" } else { "Recovery 模式" }
            return $result
        }
    }

    $fbText = Get-FastbootDevicesText
    if (-not [string]::IsNullOrWhiteSpace($fbText)) {
        $result.FbText = $fbText
        if ($fbText -match 'xnuloader') {
            $result.State = "xnuloader_fastboot"
            $result.Label = "xnuloader Fastboot（驻留引导器）"
            return $result
        }
        $slot = Get-FastbootCurrentSlot
        $result.State = "abl_fastboot"
        $result.Slot = $slot
        $result.Label = if ($slot) { "ABL Fastboot（current-slot=$slot）" } else { "ABL Fastboot" }
        return $result
    }

    $hp = Invoke-HotQuiet @("ping")
    if ($hp.Code -eq 0 -and $hp.Text -match "status=0") {
        $iosVer = ""
        $sv = Invoke-HotQuiet @("sysctl", "kern.osversion")
        if ($sv.Code -eq 0 -and $sv.Text -match "status=0:\s*([^\r\n]+)") {
            $iosVer = $Matches[1].Trim()
        }
        $result.State = "ios_running"
        $result.IosReply = $hp.Text
        $result.IosVer = $iosVer
        $slotInfo = Resolve-AndroidSlotInfo ""
        $result.SlotSource = $slotInfo.Source
        $result.Label = if ($iosVer) {
            "iOS 26 运行中（$iosVer，Dual-CDC hotd 在线；退回 ABL Fastboot 后自动区分 RAM-boot / 对侧槽位刷入）"
        } else {
            "iOS 26 运行中（Dual-CDC hotd 在线；退回 ABL Fastboot 后自动区分 RAM-boot / 对侧槽位刷入）"
        }
        return $result
    }

    return $result
}

function Wait-AblFastboot([int]$TimeoutSec = 45, [switch]$AllowAdb) {
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    while ((Get-Date) -lt $deadline) {
        $txt = Get-FastbootDevicesText
        if (-not [string]::IsNullOrWhiteSpace($txt)) {
            if ($txt -match 'xnuloader') {
                Write-Host "[自动切换] 检测到 xnuloader fastboot，正在重启进入 ABL Fastboot..." -ForegroundColor Cyan
                [void](Invoke-NativeQuiet $Fastboot @("-s", "xnuloader", "reboot-bootloader"))
                Start-Sleep -Seconds 3
                continue
            }
            return @{ Kind = "abl_fastboot"; Text = $txt }
        }
        if ($AllowAdb -and $Adb -and $Adb -ne "<adb.exe>") {
            $st = Invoke-NativeQuiet $Adb ($SelArgs + @("get-state"))
            if ($st -eq "device") {
                return @{ Kind = "android"; Text = $st }
            }
            if ($st -eq "recovery") {
                return @{ Kind = "twrp"; Text = $st }
            }
        }
        Start-Sleep -Seconds 1
    }
    return @{ Kind = "none"; Text = "" }
}

function Wait-AdbOnline([int]$TimeoutSec = 120, [switch]$PreferDevice) {
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    while ((Get-Date) -lt $deadline) {
        $st = Invoke-NativeQuiet $Adb ($SelArgs + @("get-state"))
        if ($PreferDevice) {
            if ($st -eq "device") { return $st }
        } else {
            if ($st -in @("device", "recovery")) { return $st }
        }
        Start-Sleep -Seconds 2
    }
    return ""
}

function Verify-BackupSums([string]$Dir) {
    $sumsFile = Join-Path $Dir "SHA256SUMS.txt"
    if (-not (Test-Path -LiteralPath $sumsFile)) { return }
    foreach ($line in Get-Content -LiteralPath $sumsFile) {
        if ($line -match '^([0-9a-fA-F]{64})\s+(.+)$') {
            $want = $Matches[1].ToLower()
            $f = Join-Path $Dir $Matches[2]
            if (-not (Test-Path -LiteralPath $f)) { throw "备份文件缺失: $f" }
            $got = (Get-FileHash -Algorithm SHA256 -Path $f).Hash.ToLower()
            if ($got -ne $want) { throw "SHA-256 校验不匹配 ($($Matches[2]))，已拒绝写回！" }
        }
    }
}

function Find-StockGptBackup {
    if ($ExplicitBackupDir) {
        $prim = Join-Path $BackupDir "gpt-primary.live"
        $back = Join-Path $BackupDir "gpt-backup.live"
        if (-not (Test-Path -LiteralPath $prim) -or -not (Test-Path -LiteralPath $back)) {
            throw "在指定的备份目录 $BackupDir 中未找到 gpt-primary.live / gpt-backup.live。"
        }
        return @{ Dir = $BackupDir; Primary = $prim; Backup = $back; Source = "用户指定 -BackupDir" }
    }

    $backupsRoot = Join-Path $RepoRoot "backups"
    if (-not (Test-Path -LiteralPath $backupsRoot)) { return $null }
    $candidates = Get-ChildItem -LiteralPath $backupsRoot -Directory -Filter "gpt-*" -ErrorAction SilentlyContinue | Sort-Object Name -Descending
    $wslTool = Convert-ToWslPath $GptTool
    foreach ($d in $candidates) {
        $prim = Join-Path $d.FullName "gpt-primary.live"
        $back = Join-Path $d.FullName "gpt-backup.live"
        if (-not (Test-Path -LiteralPath $prim) -or -not (Test-Path -LiteralPath $back)) { continue }
        $wslPrim = Convert-ToWslPath $prim
        $wslBack = Convert-ToWslPath $back
        $prev = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        try {
            $null = & wsl.exe -u root -- bash -lc "python3 '$wslTool' verify-backup --primary '$wslPrim' --backup '$wslBack' --require-stock" 2>&1
            $rc = [int]$LASTEXITCODE
        } finally {
            $ErrorActionPreference = $prev
        }
        if ($rc -eq 0) {
            return @{ Dir = $d.FullName; Primary = $prim; Backup = $back; Source = "自动发现备份 $($d.Name)" }
        }
    }
    return $null
}

if ($DryRun) {
    Write-Host ""
    Write-Host "=== 干跑预览模式（不会向手机发送任何命令，也不会修改任何分区） ===" -ForegroundColor Yellow
    switch ($Mode) {
        "backup" {
            Write-Host "  # 自动适配 TWRP Root ADB 或 Android su -c Root ADB（100% 只读）"
            Write-Host "  # 只读导出 gpt-primary.live (24 KiB)、gpt-backup.live (20 KiB)"
            Write-Host "  # 只读导出关键校准分区: persist、modemst1、modemst2、fsg、fsc"
            Write-Host "  # 生成 SHA256SUMS.txt 并调用 pkr110_gpt_tool.py verify-backup 校验"
        }
        "partition" {
            Write-Host "  # 1. 校验手机处于兼容 TWRP Recovery 且 /data 已解密读写挂载、MTP 已关闭"
            Write-Host "  # 2. WSL 调用 scripts/wsl/build_f2fs_shrink.sh 编译静态 AArch64 f2fs-shrink（保留安卓数据！）"
            Write-Host "  # 3. 推送 /tmp/f2fs-shrink 并执行 probe 读取当前 F2FS 块数与可用空间"
            Write-Host "  # 4. 调用 pkr110_gpt_tool.py carve --ios-gib $IosGib --darwin-gib $DarwinGib --nvram-mib $NvramMib --min-android-gib $MinAndroidGib"
            Write-Host "  # 5. 中文提示后输入: yes（不区分大小写）"
            Write-Host "  # 6. 在线无损缩容: /tmp/f2fs-shrink shrink -> 干净卸载 /data -> /tmp/f2fs-shrink offline 复验"
            Write-Host "  # 7. 立即写回 gpt-primary.new 与 gpt-backup.new 并 sync（写前绝不重启！）"
            Write-Host "  # 8. 直接重启回安卓，原有应用与数据完好保留，无需格式化！"
        }
        "restore" {
            $det = Detect-PhoneState
            $slotInfo = Resolve-AndroidSlotInfo $det.Slot
            $bk = Find-StockGptBackup
            Write-Host ("  检测手机状态 : {0} ({1})" -f $det.Label, $det.State) -ForegroundColor Cyan
            Write-Host ("  原厂安卓槽位 : Slot {0}（来源: {1}）" -f $slotInfo.Slot, $slotInfo.Source)
            if ($bk) {
                Write-Host ("  GPT 还原来源 : {0} -> {1}" -f $bk.Source, $bk.Dir)
            } else {
                Write-Host "  GPT 还原来源 : 未找到本地原厂备份，将自动读取手机实时 GPT 并安全 uncarve（仅移除 darwin*，保留安卓数据）" -ForegroundColor Yellow
            }
            if (-not $KeepTwrp) {
                Write-Host "  Recovery 恢复: 默认自动还原原厂 recovery_$($slotInfo.Slot)（优先本地备份，无备份时检测对侧纯净 recovery 兜底；在 F2FS 扩容完成后执行）"
            } else {
                Write-Host "  Recovery 恢复: 已指定 -KeepTwrp，保留当前 recovery_$($slotInfo.Slot)"
            }
            if (-not $KeepOppositeBoot) {
                $oppPreview = if ($slotInfo.Slot -eq "a") { "b" } else { "a" }
                Write-Host "  对侧 Boot    : 默认检查并还原 boot_$oppPreview（永不修改原厂 boot_$($slotInfo.Slot)）"
            }
            if (-not $SkipF2fsExpand) {
                Write-Host "  F2FS 扩容    : 若 /data 小于 sda15 超 1 GiB，自动进入 TWRP 执行离线无损 resize.f2fs -s"
            }
            Write-Host "  计划步骤："
            switch ($det.State) {
                "ios_running" {
                    Write-Host "    1. 通过 hot.py 调用 /annibale/bin/pkr_store_ctl reboot-bootloader 退回 ABL Fastboot"
                    Write-Host "    2. 读取 fastboot current-slot 判断是 RAM-boot iOS 还是对侧槽位刷入的 iOS"
                    Write-Host ("    3. 若当前槽位 != Slot {0}，执行 fastboot set_active {0}；然后 fastboot reboot 回安卓" -f $slotInfo.Slot)
                    Write-Host "    4. 等待 Root ADB 上线 -> 只读快照实时 GPT -> 校验/uncarve -> 写回原厂 GPT -> 复验 -> 重启"
                }
                "xnuloader_fastboot" {
                    Write-Host "    1. 执行 fastboot -s xnuloader reboot-bootloader 退回 ABL Fastboot"
                    Write-Host ("    2. 切回原厂安卓 Slot {0} 并重启进安卓 -> 还原并复验原厂 GPT" -f $slotInfo.Slot)
                }
                "abl_fastboot" {
                    Write-Host ("    1. 检查并切回原厂安卓 Slot {0}（若已在 Slot {0} 则跳过 set_active）" -f $slotInfo.Slot)
                    Write-Host "    2. fastboot reboot 回安卓 -> 等待 Root ADB -> 校验/uncarve -> 写回原厂 GPT -> 复验 -> 重启"
                }
                "twrp" {
                    Write-Host "    1. 直接使用 TWRP Root ADB 只读快照实时 GPT -> 校验/uncarve -> 写回原厂 GPT -> 复验 -> 重启"
                }
                "android" {
                    Write-Host "    1. 使用安卓 Root ADB 只读快照实时 GPT -> 校验/uncarve -> 若含 darwin* 则写回原厂 GPT -> 复验 -> 重启"
                }
                default {
                    Write-Host "    [提示] 当前未检测到在线设备；正式执行时会提示连接安卓/TWRP/Fastboot/iOS 任一状态" -ForegroundColor Yellow
                }
            }
        }
    }
    exit 0
}

$script:IsRootShell = $false
$script:IsTwrpMode  = $false

function Invoke-RootShell([string]$Cmd) {
    if ($script:IsRootShell) {
        return (& $Adb @SelArgs shell $Cmd)
    }
    return (& $Adb @SelArgs shell "su -c '$Cmd'")
}

function Ensure-RootAdb([switch]$RequireTwpr) {
    $state = Invoke-NativeQuiet $Adb ($SelArgs + @("get-state"))
    if ($state -notin @("device", "recovery")) {
        throw "未检测到在线 ADB 设备（状态='$state'）。请检查数据线连接、USB 调试或 TWRP 模式。"
    }
    $script:IsTwrpMode = ($state -eq "recovery")
    $directUid = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "id -u"))
    if ($directUid -eq "0") {
        $script:IsRootShell = $true
    } else {
        $suUid = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "su -c 'id -u'"))
        if ($suUid -ne "0") {
            Write-Host ""
            Write-Host "【错误】ADB 未获得 Root 权限（直接 uid='$directUid', su 返回='$suUid'）。" -ForegroundColor Red
            Write-Host "请先开启 ADB Root 权限（Shell / UID 2000）后再重试：" -ForegroundColor Yellow
            Write-Host "  • KernelSU / SukiSU：打开管理器 → 超级用户 → 右上角勾选「显示系统应用」→ 找到 Shell (UID 2000) → 打开开关"
            Write-Host "  • Magisk：打开 Magisk → 超级用户 → 找到 Shell (UID 2000) 并打开开关（留意手机授权弹窗）"
            Write-Host "  • APatch：打开 APatch → 超级用户 → 显示系统应用 → 找到 Shell (UID 2000) 并授权"
            Write-Host "  • TWRP 备选：也可先进入已解密的 TWRP Recovery（自带直接 Root ADB，uid=0）后再运行本脚本"
            throw "ADB 未取得 Root 权限（直接 uid='$directUid', su uid='$suUid'）。请按上述步骤授予 Shell Root 权限或进入 TWRP。"
        }
        $script:IsRootShell = $false
    }
    if ($RequireTwpr) {
        $twrp = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "getprop ro.twrp.version"))
        if ($state -ne "recovery" -or [string]::IsNullOrWhiteSpace($twrp)) {
            throw "无损 F2FS 缩容必须在兼容的 TWRP Recovery 中执行（当前 ADB 状态='$state', ro.twrp.version='$twrp'）！请先重启进 TWRP、解密 /data 并关闭 MTP。"
        }
    }
}

function Invoke-AdbPullWithTimeout([string]$RemotePath, [string]$OutPath, [int]$TimeoutSec = 60) {
    $argParts = @()
    foreach ($a in @($SelArgs + @("pull", $RemotePath, $OutPath))) {
        $argParts += (Quote-Arg "$a")
    }
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Adb
    $psi.Arguments = ($argParts -join ' ')
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $p = New-Object System.Diagnostics.Process
    $p.StartInfo = $psi
    try {
        [void]$p.Start()
        $outTask = $p.StandardOutput.ReadToEndAsync()
        $errTask = $p.StandardError.ReadToEndAsync()
        if (-not $p.WaitForExit($TimeoutSec * 1000)) {
            try { $p.Kill() } catch {}
            return @{ ExitCode = -1; TimedOut = $true; Output = "adb pull timed out after ${TimeoutSec}s" }
        }
        $combined = ($outTask.GetAwaiter().GetResult() + "`n" + $errTask.GetAwaiter().GetResult()).Trim()
        if (-not [string]::IsNullOrWhiteSpace($combined)) { Write-Host $combined }
        return @{ ExitCode = [int]$p.ExitCode; TimedOut = $false; Output = $combined }
    } finally {
        $p.Dispose()
    }
}

function Save-FileFromAdb([string]$RemoteCmd, [string]$OutPath) {
    $tmpRemote = if ($script:IsTwrpMode) { "/tmp/pkr110_gpt_tmp.bin" } else { "/data/local/tmp/pkr110_gpt_tmp.bin" }
    try {
        Invoke-RootShell "$RemoteCmd > $tmpRemote && chmod 644 $tmpRemote" | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "手机端只读导出失败: $RemoteCmd" }
        $remoteSzStr = (Invoke-RootShell "stat -c %s $tmpRemote" | Out-String).Trim()
        $remoteSz = if ($remoteSzStr -match '^\d+$') { [int64]$remoteSzStr } else { -1L }

        $pullOk = $false
        $lastErr = ""
        for ($attempt = 1; $attempt -le 3; $attempt++) {
            $res = Invoke-AdbPullWithTimeout $tmpRemote $OutPath 60
            if (-not $res.TimedOut -and $res.ExitCode -eq 0 -and (Test-Path -LiteralPath $OutPath)) {
                $localSz = (Get-Item -LiteralPath $OutPath).Length
                if ($remoteSz -lt 0 -or $localSz -eq $remoteSz) {
                    $pullOk = $true
                    break
                }
                $lastErr = "本地文件大小 ($localSz) 与手机端 ($remoteSz) 不一致"
            } elseif ($res.TimedOut) {
                $lastErr = "adb pull 超时（60 秒无响应）"
            } else {
                $lastErr = "adb pull 退出码 $($res.ExitCode): $($res.Output)"
            }
            if ($attempt -lt 3) {
                Write-Host "  [重试 $attempt/3] $lastErr，正在重试拉取..." -ForegroundColor Yellow
                Start-Sleep -Seconds 2
            }
        }
        if (-not $pullOk) {
            throw "adb pull 拉取失败 ($OutPath): $lastErr"
        }
    } finally {
        Invoke-RootShell "rm -f $tmpRemote" | Out-Null
    }
}

function Backup-PhoneGpt([string]$TargetDir) {
    Ensure-RootAdb
    New-Item -ItemType Directory -Force -Path $TargetDir | Out-Null

    $bs = 4096L
    $sz512 = (Invoke-RootShell "blockdev --getsz /dev/block/sda" | Out-String).Trim()
    if ($sz512 -notmatch '^\d+$') { throw "查询 /dev/block/sda 容量失败: $sz512" }
    $totalBytes = [int64]$sz512 * 512L
    $totalBlocks4k = [int64]($totalBytes / $bs)
    $backSkip = $totalBlocks4k - 5L

    $sfx = (& $Adb @SelArgs shell "getprop ro.boot.slot_suffix" 2>$null | Out-String).Trim().ToLower()
    if ($sfx -eq "_a" -or $sfx -eq "_b") {
        $aSlot = $sfx.TrimStart("_")
        $slotFile = Join-Path $RepoRoot "backups\android-slot.txt"
        New-Item -ItemType Directory -Force -Path (Split-Path $slotFile -Parent) | Out-Null
        $aSlot | Set-Content -Path $slotFile -Encoding ASCII
        Write-Host "已记录原厂安卓槽位: Slot $aSlot -> backups\android-slot.txt"
    }
    Write-Host "[PROGRESS] 40 | 正在只读备份主/备 GPT..."
    Write-Host "=== 正在只读备份 /dev/block/sda GPT（总计 $totalBlocks4k 个 4 KiB 块） ==="
    Save-FileFromAdb "dd if=/dev/block/sda bs=4096 count=6" (Join-Path $TargetDir "gpt-primary.live")
    Save-FileFromAdb "dd if=/dev/block/sda bs=4096 skip=$backSkip count=5" (Join-Path $TargetDir "gpt-backup.live")
    "$totalBlocks4k" | Set-Content -Path (Join-Path $TargetDir "sda-blocks-4k.txt") -Encoding ASCII

    Write-Host "[PROGRESS] 55 | 正在只读备份关键校准分区 (persist / modemst1 / modemst2 / fsg / fsc)..."
    Write-Host "=== 正在只读备份关键校准分区 ==="
    foreach ($p in @("persist", "modemst1", "modemst2", "fsg", "fsc")) {
        $check = (Invoke-RootShell "test -e /dev/block/by-name/$p && echo OK || echo NO" | Out-String).Trim()
        if ($check -eq "OK") {
            Write-Host "  正在导出 $p ..."
            Save-FileFromAdb "cat /dev/block/by-name/$p" (Join-Path $TargetDir "$p.img")
        }
    }

    Write-Host "[PROGRESS] 72 | 正在生成 SHA256SUMS.txt 并校验 GPT 备份..."
    Write-Host "=== 正在生成 SHA256SUMS.txt 校验清单 ==="
    $lines = Get-ChildItem -Path $TargetDir -File | Where-Object { $_.Name -ne "SHA256SUMS.txt" } | Sort-Object Name | ForEach-Object {
        $h = (Get-FileHash -Algorithm SHA256 -Path $_.FullName).Hash.ToLower()
        "$h  $($_.Name)"
    }
    $lines | Set-Content -Path (Join-Path $TargetDir "SHA256SUMS.txt") -Encoding ASCII

    $wslTool = Convert-ToWslPath $GptTool
    $wslPrim = Convert-ToWslPath (Join-Path $TargetDir "gpt-primary.live")
    $wslBack = Convert-ToWslPath (Join-Path $TargetDir "gpt-backup.live")
    $rc = Invoke-Wsl "python3 '$wslTool' verify-backup --primary '$wslPrim' --backup '$wslBack' --disk-blocks $totalBlocks4k"
    if ($rc -ne 0) { throw "GPT 备份校验失败！请重新导出并检查数据线连接。" }

    if ($sfx -eq "_a" -or $sfx -eq "_b") {
        $aSlot = $sfx.TrimStart("_")
        $oSlot = if ($aSlot -eq "a") { "b" } else { "a" }
        $bkRoot = Join-Path $RepoRoot "backups"
        $recDst = Join-Path $bkRoot "recovery_$aSlot.stock.img"
        if (-not (Test-Path -LiteralPath $recDst)) {
            Write-Host "[PROGRESS] 82 | 正在只读备份原厂 recovery_$aSlot..."
            $recChk = (Invoke-RootShell "test -e /dev/block/by-name/recovery_$aSlot && (grep -qaE 'twrp\.modules\.|o=twrp_' /dev/block/by-name/recovery_$aSlot && echo TWRP || echo CLEAN) || echo NONE" | Out-String).Trim()
            if ($recChk -eq "CLEAN") {
                Write-Host "=== 正在只读备份原厂 recovery_$aSlot -> $recDst ===" -ForegroundColor Cyan
                Save-FileFromAdb "dd if=/dev/block/by-name/recovery_$aSlot bs=4194304" $recDst
            } elseif ($recChk -eq "TWRP") {
                Write-Host "[跳过] 当前 recovery_$aSlot 已是 TWRP，不作为原厂 Recovery 备份。" -ForegroundColor Yellow
            }
        }
        $bootDst = Join-Path $bkRoot "boot_$oSlot.stock.img"
        if (-not (Test-Path -LiteralPath $bootDst)) {
            Write-Host "[PROGRESS] 92 | 正在只读备份对侧原厂 boot_$oSlot..."
            $bChkSh = "if [ ! -e /dev/block/by-name/boot_$oSlot ]; then echo NONE; else mg=`$(dd if=/dev/block/by-name/boot_$oSlot bs=8 count=1 2>/dev/null | tr -cd 'A-Za-z0-9!'); gz=`$(dd if=/dev/block/by-name/boot_$oSlot bs=1 skip=4096 count=2 2>/dev/null | od -An -tx1 | tr -d ' \n'); if [ `"`$mg`" = `"ANDROID!`" ] && [ `"`$gz`" = `"1f8b`" ]; then echo IOS; else echo CLEAN; fi; fi"
            $bootChk = (Invoke-RootQuiet $bChkSh).Text
            if ($bootChk -eq "CLEAN") {
                Write-Host "=== 正在只读备份对侧原厂 boot_$oSlot -> $bootDst ===" -ForegroundColor Cyan
                Save-FileFromAdb "dd if=/dev/block/by-name/boot_$oSlot bs=4194304" $bootDst
            } elseif ($bootChk -eq "IOS") {
                Write-Host "[跳过] 当前 boot_$oSlot 为 iOS/xnuloader 启动镜像（ANDROID! + gzip），不作为原厂 Boot 备份。" -ForegroundColor Yellow
            }
        }
    }

    Write-Host "[PROGRESS] 100 | 原厂 GPT 与校准分区只读备份完成"
    Write-Host "[完成] 已校验的只读备份保存在: $TargetDir" -ForegroundColor Green
    Write-Host "[建议] 请立刻将此文件夹额外复制到 U 盘或网盘离线保存！" -ForegroundColor Yellow
}

function Invoke-RootQuiet([string]$Cmd) {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    $clean = (($Cmd -replace "`r`n", "`n") -replace "`r", "") + "`n"
    $b64 = [Convert]::ToBase64String([System.Text.Encoding]::UTF8.GetBytes($clean))
    try {
        if ($script:IsRootShell) {
            $raw = & $Adb @SelArgs shell "echo $b64 | base64 -d | sh" 2>&1
        } else {
            $raw = & $Adb @SelArgs shell "echo $b64 | base64 -d | su" 2>&1
        }
        $code = [int]$LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prev
    }
    $lines = @($raw | ForEach-Object { "$_" } | Where-Object { $_ -notmatch '^\*\s*daemon\s' })
    return @{ Code = $code; Text = ($lines -join "`n").Trim() }
}

function Clear-RecoveryBcbIfSet {
    if (-not $Adb -or $Adb -eq "<adb.exe>") { return }
    $st = Invoke-NativeQuiet $Adb ($SelArgs + @("get-state"))
    if ($st -ne "recovery") { return }
    $bcbSh = @'
if [ ! -e /dev/block/by-name/misc ]; then
  echo NO_MISC
  exit 0
fi
cmd=$(dd if=/dev/block/by-name/misc bs=32 count=1 2>/dev/null | tr '\0' '\n' | head -n 1)
case "$cmd" in
  boot-recovery*|bootonce-*)
    if dd if=/dev/zero of=/dev/block/by-name/misc bs=2048 count=1 conv=notrunc >/dev/null 2>&1 && sync; then
      echo "BCB_CLEARED:$cmd"
    else
      echo "BCB_ERR:$cmd"
    fi
    ;;
  *)
    echo "BCB_CLEAN"
    ;;
esac
'@
    $res = (Invoke-RootQuiet $bcbSh).Text
    if ($res -match 'BCB_CLEARED:(.+)') {
        Write-Host ("[修复] 检测到 misc BCB 残留 '{0}'，已安全清零前 2048 字节（防止重启死循环进 TWRP，保留 OPLUS 扩展数据）。" -f $Matches[1].Trim()) -ForegroundColor Green
    } elseif ($res -match 'BCB_ERR:(.+)') {
        Write-Host ("[警告] 清理 misc BCB 残留 '{0}' 失败，重启后可能再次进入 TWRP。" -f $Matches[1].Trim()) -ForegroundColor Yellow
    }
}

function Get-PartMeta([string]$PartName) {
    $cmd = @'
dev=/dev/block/by-name/__PART__
test -e "$dev" || exit 2
sz=$(blockdev --getsize64 "$dev")
sha=$(sha256sum "$dev" | cut -d' ' -f1)
mg=$(dd if="$dev" bs=8 count=1 2>/dev/null | tr -cd 'A-Za-z0-9!')
echo "$sz|$sha|$mg"
'@ -replace '__PART__', $PartName
    $r = Invoke-RootQuiet $cmd
    if ($r.Code -ne 0 -or $r.Text -notmatch '^(\d+)\|([0-9a-fA-F]{64})\|(.*)$') { return $null }
    return @{ Size = [int64]$Matches[1]; Sha256 = $Matches[2].ToLower(); Magic = $Matches[3] }
}

function Get-LocalImageMeta([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path)) { return $null }
    $item = Get-Item -LiteralPath $Path
    $fs = [System.IO.File]::OpenRead($Path)
    try {
        $buf = New-Object byte[] 8
        $n = $fs.Read($buf, 0, 8)
        $mg = if ($n -eq 8) { [System.Text.Encoding]::ASCII.GetString($buf) } else { "" }
    } finally {
        $fs.Close()
    }
    $sha = (Get-FileHash -Algorithm SHA256 -Path $Path).Hash.ToLower()
    return @{ Size = [int64]$item.Length; Sha256 = $sha; Magic = $mg }
}

function Disable-TwrpMtpIfNeeded {
    $usbCfg = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "getprop sys.usb.config"))
    $usbState = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "getprop sys.usb.state"))
    if ($usbCfg -notmatch 'mtp' -and $usbState -notmatch 'mtp') { return }
    Write-Host "  [自动准备] 检测到 TWRP MTP 开启，正在通过 ConfigFS 安全切换纯 ADB..." -ForegroundColor Cyan
    $mtpSh = @'
#!/system/bin/sh
trap '' HUP PIPE
ctrl=$(getprop sys.usb.controller)
[ -n "$ctrl" ] || ctrl=$(cat /config/usb_gadget/g1/UDC 2>/dev/null)
if [ -n "$ctrl" ] && [ "$ctrl" != "none" ] && [ -e /config/usb_gadget/g1/functions/ffs.adb ]; then
    twrp set tw_mtp_enabled 0 >/dev/null 2>&1 || true
    echo "" > /config/usb_gadget/g1/UDC
    rm -f /config/usb_gadget/g1/configs/b.1/f1 /config/usb_gadget/g1/configs/b.1/f2 /config/usb_gadget/g1/configs/b.1/f3
    echo 0x18D1 > /config/usb_gadget/g1/idVendor
    echo 0x4EE7 > /config/usb_gadget/g1/idProduct
    echo "adb" > /config/usb_gadget/g1/configs/b.1/strings/0x409/configuration
    ln -s /config/usb_gadget/g1/functions/ffs.adb /config/usb_gadget/g1/configs/b.1/f1
    echo "$ctrl" > /config/usb_gadget/g1/UDC
    setprop sys.usb.config adb
    setprop sys.usb.state adb
fi
rm -f /tmp/pkr110_disable_mtp.sh
'@
    ($mtpSh -replace "`r`n", "`n") + "`n" | & $Adb @SelArgs shell "tr -d '\r' > /tmp/pkr110_disable_mtp.sh && chmod 700 /tmp/pkr110_disable_mtp.sh" 2>&1 | Out-Null
    & $Adb @SelArgs shell "sh /tmp/pkr110_disable_mtp.sh </dev/null >/dev/null 2>&1 &" 2>&1 | Out-Null
    Start-Sleep -Seconds 2
    $deadline = (Get-Date).AddSeconds(25)
    while ((Get-Date) -lt $deadline) {
        $st = Invoke-NativeQuiet $Adb ($SelArgs + @("get-state"))
        if ($st -eq "recovery") { return }
        Start-Sleep -Milliseconds 1500
    }
    throw "关闭 TWRP MTP 后 ADB 未在 25 秒内恢复连接，请手动关闭 MTP 后重试。"
}

function Get-DataGapBytes {
    $cmd = @'
ps=$(blockdev --getsize64 /dev/block/by-name/userdata)
st=$(stat -f -c '%b %S' /data 2>/dev/null)
echo "$ps|$st"
'@
    $r = Invoke-RootQuiet $cmd
    if ($r.Code -ne 0 -or $r.Text -notmatch '^(\d+)\|(\d+)\s+(\d+)$') { return $null }
    $ps = [int64]$Matches[1]
    $fs = ([int64]$Matches[2]) * ([int64]$Matches[3])
    return @{ PartBytes = $ps; FsBytes = $fs; GapBytes = ($ps - $fs) }
}

function Ensure-LocalTwrpImage {
    $inputsDir = Join-Path $RepoRoot "inputs"
    if (Test-Path -LiteralPath $inputsDir) {
        $cands = Get-ChildItem -LiteralPath $inputsDir -File -Filter "*.img" -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -match 'twrp' -and $_.Length -ge 1048576L } |
            Sort-Object LastWriteTimeUtc -Descending
        foreach ($f in $cands) {
            $meta = Get-LocalImageMeta $f.FullName
            if ($meta -and $meta.Magic -eq "ANDROID!") {
                return $f.FullName
            }
        }
    }
    $vendorDir = Join-Path $RepoRoot "vendor\twrp"
    if (-not (Test-Path -LiteralPath $vendorDir)) { return $null }
    $gz = Get-ChildItem -LiteralPath $vendorDir -File -Filter "*.img.gz" -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $gz) { return $null }
    New-Item -ItemType Directory -Force -Path $inputsDir | Out-Null
    $outName = $gz.Name.Substring(0, $gz.Name.Length - 3)
    $outPath = Join-Path $inputsDir $outName
    $tmpPath = "$outPath.tmp"
    Write-Host "  [内置依赖] 正在解压内置 TWRP: $($gz.Name) -> $outPath ..." -ForegroundColor Cyan
    $fsIn = [System.IO.File]::OpenRead($gz.FullName)
    try {
        $gzStream = New-Object System.IO.Compression.GZipStream($fsIn, [System.IO.Compression.CompressionMode]::Decompress)
        try {
            $fsOut = [System.IO.File]::Create($tmpPath)
            try {
                $gzStream.CopyTo($fsOut)
            } finally {
                $fsOut.Dispose()
            }
        } finally {
            $gzStream.Dispose()
        }
    } finally {
        $fsIn.Dispose()
    }
    $metaOut = Get-LocalImageMeta $tmpPath
    if (-not $metaOut -or $metaOut.Magic -ne "ANDROID!") {
        Remove-Item -LiteralPath $tmpPath -Force -ErrorAction SilentlyContinue
        throw "解压内置 TWRP 后魔数校验失败（缺少 ANDROID!）！"
    }
    if (Test-Path -LiteralPath $outPath) { Remove-Item -LiteralPath $outPath -Force }
    Move-Item -LiteralPath $tmpPath -Destination $outPath -Force
    Write-Host "  [完成] 已就绪内置 TWRP 镜像: $outPath ($($metaOut.Size) B)" -ForegroundColor Green
    return $outPath
}

function Flash-TempTwrpForExpand([string]$AndroidSlotName) {
    $liveRec = Get-PartMeta "recovery_$AndroidSlotName"
    if (-not $liveRec) {
        Write-Host "  [警告] 未找到分区 recovery_$AndroidSlotName，无法临时刷入 TWRP。" -ForegroundColor Yellow
        return $false
    }
    $bkDir = Join-Path $RepoRoot "backups"
    $bkRec = Join-Path $bkDir "recovery_$AndroidSlotName.stock.img"
    if (-not (Test-Path -LiteralPath $bkRec)) {
        $recChk = (Invoke-RootQuiet "grep -qaE 'twrp\.modules\.|o=twrp_' /dev/block/by-name/recovery_$AndroidSlotName && echo TWRP || echo CLEAN").Text
        if ($recChk -eq "CLEAN" -and $liveRec.Magic -eq "ANDROID!") {
            New-Item -ItemType Directory -Force -Path $bkDir | Out-Null
            Write-Host "  [备份] 临时刷入 TWRP 前先只读备份原厂 recovery_$AndroidSlotName -> $bkRec ..." -ForegroundColor Cyan
            Save-FileFromAdb "dd if=/dev/block/by-name/recovery_$AndroidSlotName bs=4194304" $bkRec
            $bkMeta = Get-LocalImageMeta $bkRec
            if (-not $bkMeta -or $bkMeta.Size -ne $liveRec.Size -or $bkMeta.Magic -ne "ANDROID!") {
                Remove-Item -LiteralPath $bkRec -Force -ErrorAction SilentlyContinue
                throw "备份原厂 recovery_$AndroidSlotName 校验失败，已安全取消临时刷入 TWRP！"
            }
        }
    }
    $twrpPath = Ensure-LocalTwrpImage
    if (-not $twrpPath) {
        Write-Host "  [跳过] 未找到本地或内置 TWRP 镜像，无法临时刷入执行 F2FS 扩容。" -ForegroundColor Yellow
        return $false
    }
    $twrpMeta = Get-LocalImageMeta $twrpPath
    if (-not $twrpMeta -or $twrpMeta.Magic -ne "ANDROID!" -or $twrpMeta.Size -gt $liveRec.Size) {
        Write-Host "  [警告] TWRP 镜像无效或超出 recovery_$AndroidSlotName 容量，已跳过临时刷入。" -ForegroundColor Yellow
        return $false
    }
    $tmp = if ($script:IsTwrpMode) { "/tmp/pkr110_twrp_tmp.img" } else { "/data/local/tmp/pkr110_twrp_tmp.img" }
    Write-Host "  [自动准备] 正在临时刷入 TWRP 到 recovery_$AndroidSlotName（步骤 6 将自动还原原厂 Recovery）..." -ForegroundColor Cyan
    & $Adb @SelArgs push $twrpPath $tmp | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "推送 TWRP 镜像失败！" }
    $wr = Invoke-RootQuiet "dd if=$tmp of=/dev/block/by-name/recovery_$AndroidSlotName bs=4194304 conv=notrunc && sync && rm -f $tmp"
    if ($wr.Code -ne 0) { throw "临时刷入 TWRP 到 recovery_$AndroidSlotName 失败: $($wr.Text)" }
    $after = Get-PartMeta "recovery_$AndroidSlotName"
    if ($twrpMeta.Size -eq $liveRec.Size) {
        if (-not $after -or $after.Sha256 -ne $twrpMeta.Sha256) {
            throw "临时刷入 TWRP 后回读 SHA-256 校验失败！"
        }
    } else {
        $chkTwrp = (Invoke-RootQuiet "grep -qaE 'twrp\.modules\.|o=twrp_' /dev/block/by-name/recovery_$AndroidSlotName && echo TWRP || echo NO").Text
        if ($chkTwrp -ne "TWRP") {
            throw "临时刷入 TWRP 后未检测到 TWRP 特征！"
        }
    }
    Write-Host "  [完成] 已临时刷入 TWRP 到 recovery_$AndroidSlotName 并校验通过。" -ForegroundColor Green
    return $true
}

function Invoke-SafeTwrpF2fsExpand([string]$AndroidSlotName, [bool]$GptJustChanged) {
    $oneGib = 1073741824L
    $gapInfo = Get-DataGapBytes
    if ($gapInfo -and $gapInfo.GapBytes -lt $oneGib -and -not $GptJustChanged) {
        Write-Host ("  [跳过] /data 文件系统已达满容量（FS={0:N2} GiB / 分区={1:N2} GiB），无需扩容。" -f ($gapInfo.FsBytes / 1GB), ($gapInfo.PartBytes / 1GB)) -ForegroundColor Green
        return $false
    }
    if ($GptJustChanged) {
        Write-Host "  刚写回原厂 GPT，当前运行内核尚未刷新分区表，将重启进入 TWRP 读取真实分区容量并无损扩回 /data..." -ForegroundColor Cyan
    } elseif ($gapInfo) {
        Write-Host ("  检测到 /data 尚有约 {0:N2} GiB 未扩回（FS={1:N2} GiB / 分区={2:N2} GiB），准备通过 TWRP 无损扩容..." -f ($gapInfo.GapBytes / 1GB), ($gapInfo.FsBytes / 1GB), ($gapInfo.PartBytes / 1GB)) -ForegroundColor Cyan
    }

    $curSt = Invoke-NativeQuiet $Adb ($SelArgs + @("get-state"))
    $curTwrp = if ($curSt -eq "recovery") { Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "getprop ro.twrp.version")) } else { "" }
    $needEnterTwrp = ([string]::IsNullOrWhiteSpace($curTwrp) -or $GptJustChanged)
    if ($needEnterTwrp) {
        $hasTwrp = (Invoke-RootQuiet "grep -qaE 'twrp\.modules\.|o=twrp_' /dev/block/by-name/recovery_$AndroidSlotName && echo YES || echo NO").Text
        if ($hasTwrp -ne "YES") {
            $flashed = Flash-TempTwrpForExpand $AndroidSlotName
            if (-not $flashed) {
                Write-Host "  [跳过] 当前 recovery_$AndroidSlotName 非 TWRP 且未能临时刷入 TWRP，无法自动执行离线 resize.f2fs。" -ForegroundColor Yellow
                return $false
            }
        }
        Write-Host "  正在重启进入 TWRP 执行离线无损 F2FS 扩容（在还原原厂 Recovery 之前执行）..." -ForegroundColor Cyan
        [void](Invoke-NativeQuiet $Adb ($SelArgs + @("reboot", "recovery")))
        Start-Sleep -Seconds 5
        $curTwrp = ""
        $deadline = (Get-Date).AddSeconds(75)
        while ((Get-Date) -lt $deadline) {
            $st2 = Invoke-NativeQuiet $Adb ($SelArgs + @("get-state"))
            if ($st2 -eq "recovery") {
                $curTwrp = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "getprop ro.twrp.version"))
                if (-not [string]::IsNullOrWhiteSpace($curTwrp)) { break }
            }
            Start-Sleep -Seconds 2
        }
        if ([string]::IsNullOrWhiteSpace($curTwrp)) {
            throw "未能自动进入 TWRP Recovery！请检查手机屏幕（原厂 GPT 已还原，安卓数据完好）。"
        }
        $script:IsRootShell = $true
        $script:IsTwrpMode  = $true
        Write-Host "  已进入 TWRP Recovery: $curTwrp" -ForegroundColor Green
        Clear-RecoveryBcbIfSet
    }

    Start-Sleep -Seconds 3
    Disable-TwrpMtpIfNeeded

    $mntLine = ""
    for ($i = 0; $i -lt 20; $i++) {
        $mntLine = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "grep ' /data ' /proc/mounts"))
        if (-not [string]::IsNullOrWhiteSpace($mntLine)) { break }
        Start-Sleep -Seconds 3
    }
    if ([string]::IsNullOrWhiteSpace($mntLine)) {
        Write-Host "  [提示] TWRP 尚未自动解密挂载 /data，请在手机屏幕输入锁屏密码解密（等待最多 60 秒）..." -ForegroundColor Yellow
        $deadlineDec = (Get-Date).AddSeconds(60)
        while ((Get-Date) -lt $deadlineDec) {
            $mntLine = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "grep ' /data ' /proc/mounts"))
            if (-not [string]::IsNullOrWhiteSpace($mntLine)) { break }
            Start-Sleep -Seconds 3
        }
    }
    if ([string]::IsNullOrWhiteSpace($mntLine)) {
        $hasJournalBug = (Invoke-RootQuiet "test -b /dev/block/mapper/userdata && dmesg | grep -qiE 'F2FS-fs.*Wrong journal entry on segno' && echo YES || echo NO").Text
        if ($hasJournalBug -eq "YES") {
            Write-Host "  [自动修复] 检测到 GKI 6.6 F2FS SIT journal 残留导致 /data 无法挂载，正在通过 f2fs-shrink fix-sit-journal 精准清理..." -ForegroundColor Yellow
            $tmpToolsDir = Join-Path $RepoRoot "out\f2fs-fix-tools"
            New-Item -ItemType Directory -Force -Path $tmpToolsDir | Out-Null
            $wslShrinkSh2 = Convert-ToWslPath $ShrinkBuild
            $wslRepo2     = Convert-ToWslPath $RepoRoot
            $wslTools2    = Convert-ToWslPath $tmpToolsDir
            $rcFixBuild   = Invoke-Wsl "REPO='$wslRepo2' OUT_DIR='$wslTools2' bash '$wslShrinkSh2'"
            $fixBin = Join-Path $tmpToolsDir "f2fs-shrink"
            if ($rcFixBuild -eq 0 -and (Test-Path -LiteralPath $fixBin)) {
                & $Adb @SelArgs push $fixBin "/tmp/f2fs-shrink" | Out-Host
                $fxSh = @'
set -e
chmod 700 /tmp/f2fs-shrink
raw=$(readlink -f /dev/block/by-name/userdata)
dm=$(readlink -f /dev/block/mapper/userdata)
if grep -q "^$dm " /proc/mounts; then
  echo "ERR_MOUNTED"
  exit 1
fi
/tmp/f2fs-shrink fix-sit-journal "$raw" "$dm"
rm -f /tmp/f2fs-shrink
sync
mount -t f2fs -o rw,inlinecrypt "$dm" /data
'@
                $fxRes = Invoke-RootQuiet $fxSh
                if ($fxRes.Text) { Write-Host $fxRes.Text }
                if ($fxRes.Code -eq 0) {
                    $mntLine = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "grep ' /data ' /proc/mounts"))
                    if (-not [string]::IsNullOrWhiteSpace($mntLine)) {
                        Write-Host "  [完成] F2FS SIT journal 已精准清理并成功挂载 /data！" -ForegroundColor Green
                    }
                } else {
                    Write-Host "  [警告] 自动 fix-sit-journal 修复未成功（退出码 $($fxRes.Code)）。" -ForegroundColor Red
                }
            } else {
                Write-Host "  [警告] WSL 编译 f2fs-shrink 失败，无法自动清理 SIT journal。" -ForegroundColor Red
            }
        }
    }
    if ([string]::IsNullOrWhiteSpace($mntLine)) {
        throw "TWRP 中 /data 仍未解密挂载，已安全跳过 F2FS 扩容（未修改任何文件）。"
    }

    $dmDev = ($mntLine -split '\s+')[0].Trim()
    $sda15Bytes = [int64]((Invoke-RootQuiet "blockdev --getsize64 /dev/block/by-name/userdata").Text)
    $dmBytes = [int64]((Invoke-RootQuiet "blockdev --getsize64 $dmDev").Text)
    if ($dmBytes -ne $sda15Bytes) {
        throw "dm 设备容量 ($dmBytes) 与 userdata 分区 ($sda15Bytes) 不一致，已安全跳过扩容！"
    }

    $stF = (Invoke-RootQuiet "stat -f -c '%b %S' /data 2>/dev/null").Text
    if ($stF -match '^(\d+)\s+(\d+)$') {
        $f2fsBytes = ([int64]$Matches[1]) * ([int64]$Matches[2])
        $realGap = $dmBytes - $f2fsBytes
        if ($realGap -lt $oneGib) {
            Write-Host ("  [跳过] TWRP 新内核下确认 /data 已达满容量（FS={0:N2} GiB / dm={1:N2} GiB），无需扩容。" -f ($f2fsBytes / 1GB), ($dmBytes / 1GB)) -ForegroundColor Green
            return $false
        }
        Write-Host ("  [TWRP 实测] 待无损扩回空间约 {0:N2} GiB（FS={1:N2} GiB / dm={2:N2} GiB）" -f ($realGap / 1GB), ($f2fsBytes / 1GB), ($dmBytes / 1GB)) -ForegroundColor Cyan
    }

    $umountSh = @'
set -e
sync
mount --make-rprivate /data 2>/dev/null || true
for attempt in $(seq 1 30); do
  left=0
  for m in $(grep '^__DM__ ' /proc/mounts | cut -d' ' -f2 | sort -r); do
    mount --make-private "$m" 2>/dev/null || true
    if ! umount "$m" 2>/dev/null; then
      left=1
    fi
  done
  if [ "$left" = "0" ] && ! grep -q '^__DM__ ' /proc/mounts; then
    break
  fi
  if [ "$attempt" = "1" ]; then
    echo "  [等待] TWRP 后台正在扫描 /data 占用挂载点，自动等待释放（最多 90 秒，严禁强制卸载）..."
  fi
  sleep 3
done
if grep -q '^__DM__ ' /proc/mounts; then
  for m in $(grep '^__DM__ ' /proc/mounts | cut -d' ' -f2 | sort -r); do
    umount "$m" || exit 1
  done
fi
test -z "$(grep '^__DM__ ' /proc/mounts)"
'@ -replace '__DM__', $dmDev
    $umRes = Invoke-RootQuiet $umountSh
    if ($umRes.Code -ne 0) {
        throw "在 TWRP 中干净卸载 $dmDev 失败（严禁强制卸载）！请关闭占用后重试。输出: $($umRes.Text)"
    }

    Write-Host "  正在执行离线无损扩容: /tmp/resize.f2fs -s $dmDev ..." -ForegroundColor Cyan
    $rsSh = @'
ln -sf /system/bin/fsck.f2fs /tmp/resize.f2fs
/tmp/resize.f2fs -s __DM__
RC=$?
sync
rm -f /tmp/resize.f2fs
exit $RC
'@ -replace '__DM__', $dmDev
    $rsRes = Invoke-RootQuiet $rsSh
    if ($rsRes.Text) { Write-Host $rsRes.Text }
    if ($rsRes.Code -ne 0) {
        throw "resize.f2fs -s 失败（退出码 $($rsRes.Code)）！请勿格式化并查看上方输出。"
    }
    Write-Host "  [完成] /data F2FS 已无损扩回满容量（保留全部安卓数据）！" -ForegroundColor Green
    return $true
}

function Restore-OppositeBoot([string]$AndroidSlotName, [string]$OppSlotName) {
    $liveOpp = Get-PartMeta "boot_$OppSlotName"
    if (-not $liveOpp) {
        Write-Host "  [跳过] 未找到对侧分区 boot_$OppSlotName。" -ForegroundColor Yellow
        return $false
    }
    $bkBoot = Join-Path $RepoRoot "backups\boot_$OppSlotName.stock.img"
    if (Test-Path -LiteralPath $bkBoot) {
        $want = Get-LocalImageMeta $bkBoot
        if (-not $want -or $want.Size -ne $liveOpp.Size -or $want.Magic -ne "ANDROID!") {
            Write-Host "  [警告] 本地备份 $bkBoot 大小或魔数异常，已跳过写回 boot_$OppSlotName。" -ForegroundColor Yellow
            return $false
        }
        if ($want.Sha256 -eq $liveOpp.Sha256) {
            Write-Host "  [跳过] boot_$OppSlotName 已与原厂备份逐字节一致（$($want.Sha256.Substring(0,12))...）。" -ForegroundColor Green
            return $false
        }
        $tmp = if ($script:IsTwrpMode) { "/tmp/boot_$OppSlotName.restore.img" } else { "/data/local/tmp/boot_$OppSlotName.restore.img" }
        Write-Host "  正在从本地备份还原 boot_$OppSlotName <- $bkBoot ..." -ForegroundColor Cyan
        & $Adb @SelArgs push $bkBoot $tmp | Out-Host
        $wr = Invoke-RootQuiet "dd if=$tmp of=/dev/block/by-name/boot_$OppSlotName bs=4194304 conv=notrunc && sync && rm -f $tmp"
        if ($wr.Code -ne 0) { throw "写回 boot_$OppSlotName 失败: $($wr.Text)" }
        $after = Get-PartMeta "boot_$OppSlotName"
        if (-not $after -or $after.Sha256 -ne $want.Sha256) { throw "boot_$OppSlotName 回读 SHA-256 校验失败！" }
        Write-Host "  [完成] boot_$OppSlotName 已还原并校验通过（$($after.Sha256.Substring(0,12))...）！" -ForegroundColor Green
        return $true
    }

    $liveAnd = Get-PartMeta "boot_$AndroidSlotName"
    if ($liveAnd -and $liveAnd.Sha256 -eq $liveOpp.Sha256) {
        Write-Host "  [跳过] boot_$OppSlotName 与原厂 boot_$AndroidSlotName 完全一致（$($liveOpp.Sha256.Substring(0,12))...），无 iOS 残留。" -ForegroundColor Green
        return $false
    }
    $isIosSh = @'
mg=$(dd if=/dev/block/by-name/boot___SLOT__ bs=8 count=1 2>/dev/null | tr -cd 'A-Za-z0-9!')
gz=$(dd if=/dev/block/by-name/boot___SLOT__ bs=1 skip=4096 count=2 2>/dev/null | od -An -tx1 | tr -d ' \n')
if [ "$mg" = "ANDROID!" ] && [ "$gz" = "1f8b" ]; then echo IOS; else echo CLEAN; fi
'@
    $isIos = (Invoke-RootQuiet ($isIosSh -replace '__SLOT__', $OppSlotName)).Text
    if ($isIos -ne "IOS") {
        Write-Host "  [跳过] 未在 boot_$OppSlotName 检测到 iOS/xnuloader 启动镜像特征（ANDROID! + gzip），且无本地备份，保持不动。" -ForegroundColor Yellow
        return $false
    }
    $andClean = (Invoke-RootQuiet ($isIosSh -replace '__SLOT__', $AndroidSlotName)).Text
    if (-not $liveAnd -or $liveAnd.Size -ne $liveOpp.Size -or $andClean -ne "CLEAN") {
        Write-Host "  [警告] 源 boot_$AndroidSlotName 未通过纯净检查，跳过自动覆盖 boot_$OppSlotName。" -ForegroundColor Yellow
        return $false
    }
    Write-Host "  检测到 boot_$OppSlotName 含 iOS/xnuloader 残留，正在从纯净原厂 boot_$AndroidSlotName 镜像还原..." -ForegroundColor Cyan
    $wr = Invoke-RootQuiet "dd if=/dev/block/by-name/boot_$AndroidSlotName of=/dev/block/by-name/boot_$OppSlotName bs=4194304 conv=notrunc && sync"
    if ($wr.Code -ne 0) { throw "还原 boot_$OppSlotName 失败: $($wr.Text)" }
    $after = Get-PartMeta "boot_$OppSlotName"
    if (-not $after -or $after.Sha256 -ne $liveAnd.Sha256) { throw "boot_$OppSlotName 回读 SHA-256 校验失败！" }
    Write-Host "  [完成] boot_$OppSlotName 已清掉 iOS 残留并校验通过（$($after.Sha256.Substring(0,12))...）！" -ForegroundColor Green
    return $true
}

function Restore-StockRecovery([string]$AndroidSlotName, [string]$OppSlotName) {
    $liveRec = Get-PartMeta "recovery_$AndroidSlotName"
    if (-not $liveRec) {
        Write-Host "  [跳过] 未找到分区 recovery_$AndroidSlotName。" -ForegroundColor Yellow
        return $false
    }
    $bkRec = Join-Path $RepoRoot "backups\recovery_$AndroidSlotName.stock.img"
    if (Test-Path -LiteralPath $bkRec) {
        $want = Get-LocalImageMeta $bkRec
        if (-not $want -or $want.Size -ne $liveRec.Size -or $want.Magic -ne "ANDROID!") {
            Write-Host "  [警告] 本地备份 $bkRec 大小或魔数异常，已跳过写回 recovery_$AndroidSlotName。" -ForegroundColor Yellow
            return $false
        }
        if ($want.Sha256 -eq $liveRec.Sha256) {
            Write-Host "  [跳过] recovery_$AndroidSlotName 已与原厂备份逐字节一致（$($want.Sha256.Substring(0,12))...）。" -ForegroundColor Green
            return $false
        }
        $tmp = if ($script:IsTwrpMode) { "/tmp/recovery_$AndroidSlotName.restore.img" } else { "/data/local/tmp/recovery_$AndroidSlotName.restore.img" }
        Write-Host "  正在从本地备份还原原厂 recovery_$AndroidSlotName <- $bkRec ..." -ForegroundColor Cyan
        & $Adb @SelArgs push $bkRec $tmp | Out-Host
        $wr = Invoke-RootQuiet "dd if=$tmp of=/dev/block/by-name/recovery_$AndroidSlotName bs=4194304 conv=notrunc && sync && rm -f $tmp"
        if ($wr.Code -ne 0) { throw "写回 recovery_$AndroidSlotName 失败: $($wr.Text)" }
        $after = Get-PartMeta "recovery_$AndroidSlotName"
        if (-not $after -or $after.Sha256 -ne $want.Sha256) { throw "recovery_$AndroidSlotName 回读 SHA-256 校验失败！" }
        Write-Host "  [完成] recovery_$AndroidSlotName 已还原为原厂 Recovery 并校验通过（$($after.Sha256.Substring(0,12))...）！" -ForegroundColor Green
        return $true
    }

    $hasTwrp = (Invoke-RootQuiet "grep -qaE 'twrp\.modules\.|o=twrp_' /dev/block/by-name/recovery_$AndroidSlotName && echo TWRP || echo CLEAN").Text
    if ($hasTwrp -ne "TWRP") {
        Write-Host "  [跳过] recovery_$AndroidSlotName 当前未检测到 TWRP 特征（已是原厂 Recovery，$($liveRec.Sha256.Substring(0,12))...）。" -ForegroundColor Green
        return $false
    }

    $oppRec = Get-PartMeta "recovery_$OppSlotName"
    $oppClean = if ($oppRec) { (Invoke-RootQuiet "grep -qaE 'twrp\.modules\.|o=twrp_' /dev/block/by-name/recovery_$OppSlotName && echo TWRP || echo CLEAN").Text } else { "NONE" }
    if (-not $oppRec -or $oppRec.Size -ne $liveRec.Size -or $oppRec.Magic -ne "ANDROID!" -or $oppClean -ne "CLEAN") {
        Write-Host "  [警告] 本地无原厂 recovery_$AndroidSlotName.stock.img 备份，且对侧 recovery_$OppSlotName 未通过纯净原厂校验，已安全跳过。" -ForegroundColor Yellow
        return $false
    }
    Write-Host "  检测到 recovery_$AndroidSlotName 当前为 TWRP，正在从纯净对侧原厂 recovery_$OppSlotName 还原..." -ForegroundColor Cyan
    $wr = Invoke-RootQuiet "dd if=/dev/block/by-name/recovery_$OppSlotName of=/dev/block/by-name/recovery_$AndroidSlotName bs=4194304 conv=notrunc && sync"
    if ($wr.Code -ne 0) { throw "还原 recovery_$AndroidSlotName 失败: $($wr.Text)" }
    $after = Get-PartMeta "recovery_$AndroidSlotName"
    if (-not $after -or $after.Sha256 -ne $oppRec.Sha256) { throw "recovery_$AndroidSlotName 回读 SHA-256 校验失败！" }
    Write-Host "  [完成] recovery_$AndroidSlotName 已还原为原厂一加 Recovery 并校验通过（$($after.Sha256.Substring(0,12))...）！" -ForegroundColor Green
    return $true
}

switch ($Mode) {
    "backup" {
        Backup-PhoneGpt $BackupDir
    }
    "partition" {
        Ensure-RootAdb -RequireTwpr
        $usbCfg = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "getprop sys.usb.config"))
        $usbState = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "getprop sys.usb.state"))
        if ($usbCfg -match 'mtp' -or $usbState -match 'mtp') {
            Write-Host "[自动准备] 检测到 TWRP MTP 仍处于开启状态，正在通过 ConfigFS 安全切换纯 ADB（不停止 adbd）..." -ForegroundColor Cyan
            $mtpSh = @'
#!/system/bin/sh
trap '' HUP PIPE
ctrl=$(getprop sys.usb.controller)
[ -n "$ctrl" ] || ctrl=$(cat /config/usb_gadget/g1/UDC 2>/dev/null)
if [ -n "$ctrl" ] && [ "$ctrl" != "none" ] && [ -e /config/usb_gadget/g1/functions/ffs.adb ]; then
    twrp set tw_mtp_enabled 0 >/dev/null 2>&1 || true
    echo "" > /config/usb_gadget/g1/UDC
    rm -f /config/usb_gadget/g1/configs/b.1/f1 /config/usb_gadget/g1/configs/b.1/f2 /config/usb_gadget/g1/configs/b.1/f3
    echo 0x18D1 > /config/usb_gadget/g1/idVendor
    echo 0x4EE7 > /config/usb_gadget/g1/idProduct
    echo "adb" > /config/usb_gadget/g1/configs/b.1/strings/0x409/configuration
    ln -s /config/usb_gadget/g1/functions/ffs.adb /config/usb_gadget/g1/configs/b.1/f1
    echo "$ctrl" > /config/usb_gadget/g1/UDC
    setprop sys.usb.config adb
    setprop sys.usb.state adb
fi
rm -f /tmp/pkr110_disable_mtp.sh
'@
            ($mtpSh -replace "`r`n", "`n") + "`n" | & $Adb @SelArgs shell "tr -d '\r' > /tmp/pkr110_disable_mtp.sh && chmod 700 /tmp/pkr110_disable_mtp.sh" 2>&1 | Out-Null
            & $Adb @SelArgs shell "sh /tmp/pkr110_disable_mtp.sh </dev/null >/dev/null 2>&1 &" 2>&1 | Out-Null
            Start-Sleep -Seconds 2
            $deadline = (Get-Date).AddSeconds(25)
            $reconnected = $false
            while ((Get-Date) -lt $deadline) {
                $st = Invoke-NativeQuiet $Adb ($SelArgs + @("get-state"))
                if ($st -eq "recovery") { $reconnected = $true; break }
                Start-Sleep -Milliseconds 1500
            }
            if (-not $reconnected) { throw "自动关闭 MTP 后 ADB 未在 25 秒内恢复连接，请在 TWRP 手动关闭 MTP 后重试。" }
            Write-Host "[自动准备] MTP 已关闭，纯 ADB 连接已恢复。" -ForegroundColor Green
        }
        $dataMnt = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "grep ' /data ' /proc/mounts"))
        if ($dataMnt -match 'checkpoint=disable') {
            Write-Host "[自动准备] 检测到 /data 存在 checkpoint=disable，正在自动 remount 为 checkpoint=enable..." -ForegroundColor Cyan
            $prevEap = $ErrorActionPreference
            $ErrorActionPreference = "Continue"
            & $Adb @SelArgs shell "mount -o remount,rw,checkpoint=enable /data" | Out-Host
            $remountRc = $LASTEXITCODE
            $ErrorActionPreference = $prevEap
            $dataMnt2 = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "grep ' /data ' /proc/mounts"))
            if ($remountRc -ne 0 -or $dataMnt2 -match 'checkpoint=disable' -or $dataMnt2 -notmatch '\brw\b') {
                throw "自动清除 /data checkpoint=disable 失败（当前挂载: $dataMnt2），已安全中止。"
            }
            Write-Host "[自动准备] 已成功启用 checkpoint=enable。" -ForegroundColor Green
        }
        $primFile = Join-Path $BackupDir "gpt-primary.live"
        $backFile = Join-Path $BackupDir "gpt-backup.live"
        if (-not (Test-Path $primFile) -or -not (Test-Path $backFile)) {
            Write-Host "[提示] $BackupDir 尚无备份，正在先创建一份已校验的只读备份..." -ForegroundColor Yellow
            Backup-PhoneGpt $BackupDir
        }
        $totalBlocks4k = [int64]((Get-Content (Join-Path $BackupDir "sda-blocks-4k.txt")).Trim())
        $planDir = Join-Path $BackupDir "plan"
        New-Item -ItemType Directory -Force -Path $planDir | Out-Null

        Write-Host "=== 正在 WSL 中编译静态 AArch64 f2fs-shrink（TWRP 在线无损缩容工具） ==="
        $wslShrinkSh = Convert-ToWslPath $ShrinkBuild
        $wslRepo     = Convert-ToWslPath $RepoRoot
        $wslPlan     = Convert-ToWslPath $planDir
        $rc = Invoke-Wsl "REPO='$wslRepo' OUT_DIR='$wslPlan/tools' bash '$wslShrinkSh'"
        if ($rc -ne 0) { throw "编译 f2fs-shrink 失败（请确认 WSL 已安装 gcc 与 gcc-aarch64-linux-gnu）。" }

        $rawUd = (Invoke-RootShell "readlink -f /dev/block/by-name/userdata" | Out-String).Trim()
        & $Adb @SelArgs push (Join-Path $planDir "tools\f2fs-shrink") "/tmp/f2fs-shrink" | Out-Host
        Invoke-RootShell "chmod 700 /tmp/f2fs-shrink" | Out-Null
        $probeRaw = (Invoke-RootShell "/tmp/f2fs-shrink probe $rawUd" | Out-String).Trim()
        if ($LASTEXITCODE -ne 0) { throw "F2FS 探测失败（请确认 TWRP 已解密挂载 /data 且关闭 MTP）：$probeRaw" }
        $probe = $probeRaw | ConvertFrom-Json
        Write-Host "当前 F2FS: blocks=$($probe.blocks), available=$($probe.available_blocks), mapped=$($probe.mapped)"

        $wslTool = Convert-ToWslPath $GptTool
        $wslPrim = Convert-ToWslPath $primFile
        $wslBack = Convert-ToWslPath $backFile
        $rc = Invoke-Wsl "python3 '$wslTool' carve --primary '$wslPrim' --backup '$wslBack' --out-dir '$wslPlan' --ios-gib $IosGib --darwin-gib $DarwinGib --nvram-mib $NvramMib --min-android-gib $MinAndroidGib --disk-blocks $totalBlocks4k"
        if ($rc -ne 0) { throw "GPT 分区规划失败（已安全中止，手机未被修改）。" }

        $planJson = [System.IO.File]::ReadAllText((Join-Path $planDir "gpt-plan.json"), [System.Text.Encoding]::UTF8) | ConvertFrom-Json
        $limitBlocks = [int64]$planJson.partitions.userdata.new_blocks
        $partBytes   = [int64]$probe.partition_bytes
        $oldBlocks   = [int64]$probe.blocks
        $rem         = $oldBlocks % 512L
        $reqBlocks   = [int64]([Math]::Floor(($limitBlocks - $rem) / 512.0) * 512L)
        $expBlocks   = if ($oldBlocks -le $limitBlocks) { $oldBlocks } else { $oldBlocks - [int64]([Math]::Floor(($oldBlocks - $reqBlocks) / 512.0) * 512L) }
        $availGib    = [Math]::Round(([int64]$probe.available_blocks * 4096.0) / 1073741824.0, 2)
        $shrinkGib   = if ($oldBlocks -gt $reqBlocks) { [Math]::Round((($oldBlocks - $reqBlocks) * 4096.0) / 1073741824.0, 2) } else { 0 }
        Write-Host ("空间预检 : 当前 /data 可用 {0} GiB | 本次拟缩容释放 {1} GiB（iOS 总分配: {2} GiB）" -f $availGib, $shrinkGib, $IosGib) -ForegroundColor Cyan
        if ($oldBlocks -gt $limitBlocks -and ($oldBlocks - $reqBlocks) -ge [int64]$probe.available_blocks) {
            throw ("当前 /data 仅剩约 {0} GiB 可用空间，不足以无损缩容释放 {1} GiB（iOS 目标总分配 {2} GiB）！请在向导界面调小「分配给 iOS 的总容量」（建议 32–40 GiB）或先在安卓清理无用文件后重试。原分区与 GPT 未作任何修改。" -f $availGib, $shrinkGib, $IosGib)
        }

        Write-Host ""
        Write-Host "=================================================================" -ForegroundColor Yellow
        Write-Host "  【高危提示】即将在 TWRP 中无损缩容 F2FS 并写入新 GPT！" -ForegroundColor Yellow
        Write-Host "  1. 正常流程会保留安卓全部应用、照片与数据，无需格式化 userdata。" -ForegroundColor Green
        Write-Host "  2. 但中途断电、松线或内核不兼容仍可能损坏数据，请确保已备份！" -ForegroundColor Red
        Write-Host "  3. 缩容完成后会立刻写 GPT（切勿在中间重启），原厂备份: $BackupDir" -ForegroundColor Yellow
        if (-not $Force) {
            Write-Host "  4. 请先切换为【英文输入法】，再输入 yes 确认继续（不区分大小写）。" -ForegroundColor Yellow
            Write-Host "=================================================================" -ForegroundColor Yellow
            $phrase = Read-Host "请输入 yes 确认继续（不区分大小写，其他任意输入取消）"
            if (-not $phrase -or $phrase.Trim().ToLower() -ne "yes") {
                Write-Host "已安全取消，手机未被修改。" -ForegroundColor Green
                exit 0
            }
        }

        Write-Host "=== 步骤 1/3：调用内核 F2FS_IOC_RESIZE_FS 在线无损缩容（保留数据） ===" -ForegroundColor Cyan
        Invoke-RootShell "/tmp/f2fs-shrink shrink $rawUd $partBytes $oldBlocks $limitBlocks" | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "F2FS 缩容失败！原 GPT 未改动，请检查 TWRP dmesg，勿盲目重试。" }

        Write-Host "=== 步骤 2/3：干净卸载 $($probe.mapped) 所有挂载点（含子挂载）并离线校验双份超级块 ===" -ForegroundColor Cyan
        $umountPartSh = @'
set -e
sync
mount --make-rprivate /data 2>/dev/null || true
for attempt in $(seq 1 30); do
  left=0
  for m in $(grep '^__DM__ ' /proc/mounts | cut -d' ' -f2 | sort -r); do
    mount --make-private "$m" 2>/dev/null || true
    if ! umount "$m" 2>/dev/null; then
      left=1
    fi
  done
  if [ "$left" = "0" ] && ! grep -q '^__DM__ ' /proc/mounts; then
    break
  fi
  if [ "$attempt" = "1" ]; then
    echo "  [等待] TWRP 后台正在扫描 /data 占用挂载点，自动等待释放（最多 90 秒，严禁强制卸载）..."
  fi
  sleep 3
done
if grep -q '^__DM__ ' /proc/mounts; then
  for m in $(grep '^__DM__ ' /proc/mounts | cut -d' ' -f2 | sort -r); do
    echo "umount $m"
    umount "$m" || exit 1
  done
fi
test -z "$(grep '^__DM__ ' /proc/mounts)"
'@ -replace '__DM__', $probe.mapped
        $umPartRes = Invoke-RootQuiet $umountPartSh
        if ($umPartRes.Text) { Write-Host $umPartRes.Text }
        if ($umPartRes.Code -ne 0) { throw "卸载 /data 失败（严禁强制卸载）！请关闭 MTP 与占用进程后检查；原 GPT 未改动。" }
        Invoke-RootShell "/tmp/f2fs-shrink offline $rawUd $partBytes $expBlocks $limitBlocks $($probe.mapped)" | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "离线校验未通过！已拒绝写入新 GPT，请勿重启并排查 dmesg。" }

        Write-Host "=== 步骤 2.5/3：精准清理 SIT journal 越界残留并只读试挂载校验 ===" -ForegroundColor Cyan
        Invoke-RootShell "/tmp/f2fs-shrink fix-sit-journal $rawUd $($probe.mapped)" | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "SIT journal 越界残留清理失败！已拒绝写入新 GPT，请勿重启并排查 dmesg。" }
        $mntChkSh = @'
DM="__DM__"
if mount -t f2fs -o ro,inlinecrypt "$DM" /data 2>/tmp/pkr110_mnt_chk.err; then
  umount /data || exit 2
  rm -f /tmp/pkr110_mnt_chk.err
  echo "MNT_CHK_OK"
else
  echo "MNT_CHK_FAIL"
  cat /tmp/pkr110_mnt_chk.err 2>/dev/null || true
  dmesg | grep -iE 'f2fs.*(wrong journal|segment manager|error|corrupt)' | tail -n 10
fi
'@ -replace '__DM__', $probe.mapped
        $mcRes = Invoke-RootQuiet $mntChkSh
        if ($mcRes.Text) { Write-Host $mcRes.Text }
        if ($mcRes.Code -ne 0 -or $mcRes.Text -notmatch 'MNT_CHK_OK') {
            throw "只读试挂载校验未通过！已拒绝写入新 GPT，请勿重启并排查上方 dmesg 日志。"
        }
        Write-Host "[OK] 只读试挂载校验通过（无 SIT journal 残留）。" -ForegroundColor Green

        Write-Host "=== 步骤 3/3：写入主/备 GPT（boot_a 不变，写后可直接回安卓） ===" -ForegroundColor Yellow
        $backSeek = [int64]$planJson.backup_start_lba
        $backCnt  = [int64]$planJson.backup_blocks
        $primCnt  = [int64]$planJson.primary_blocks
        & $Adb @SelArgs push (Join-Path $planDir "gpt-primary.new") "/tmp/gpt-primary.new" | Out-Host
        & $Adb @SelArgs push (Join-Path $planDir "gpt-backup.new") "/tmp/gpt-backup.new" | Out-Host
        Invoke-RootShell "dd if=/tmp/gpt-primary.new of=/dev/block/sda bs=4096 count=$primCnt conv=notrunc && dd if=/tmp/gpt-backup.new of=/dev/block/sda bs=4096 seek=$backSeek count=$backCnt conv=notrunc && sync && rm -f /tmp/gpt-primary.new /tmp/gpt-backup.new /tmp/f2fs-shrink" | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "GPT 写入异常！请保持 Recovery 勿重启，立即检查主/备 GPT 或用 restore-stock.cmd 写回！" }
        Clear-RecoveryBcbIfSet

        Write-Host "[完成] TWRP 无损缩容 F2FS 与新 GPT 写入全部完成！" -ForegroundColor Green
        Write-Host "[下一步] 现在可直接重启进入原厂安卓，原有应用与数据完好保留，无需格式化！" -ForegroundColor Cyan
    }
    "restore" {
        $det = Detect-PhoneState
        $slotInfo = Resolve-AndroidSlotInfo $det.Slot
        $targetAndroidSlot = $slotInfo.Slot
        $bk = Find-StockGptBackup

        Write-Host ""
        Write-Host "=== 原厂状态自动检测结果 ===" -ForegroundColor Cyan
        Write-Host ("  当前手机状态 : {0}" -f $det.Label)
        Write-Host ("  原厂安卓槽位 : Slot {0}（来源: {1}）" -f $targetAndroidSlot, $slotInfo.Source)
        if ($bk) {
            Write-Host ("  GPT 还原来源 : {0} ({1})" -f $bk.Source, $bk.Dir)
        } else {
            Write-Host "  GPT 还原来源 : 本地无原厂备份，将从手机实时 GPT 安全 uncarve（仅移除 darwin*，保留安卓数据）" -ForegroundColor Yellow
        }

        if ($det.State -eq "none") {
            throw "未检测到在线手机！请将手机连接电脑（安卓 USB 调试、TWRP、Fastboot 或 iOS 26 桌面任一状态均可）。"
        }

        if ($bk) {
            Write-Host "=== 正在预校验本地原厂 GPT 备份 ==="
            Verify-BackupSums $bk.Dir
            $wslToolPre = Convert-ToWslPath $GptTool
            $wslPrimPre = Convert-ToWslPath $bk.Primary
            $wslBackPre = Convert-ToWslPath $bk.Backup
            $rcPre = Invoke-Wsl "python3 '$wslToolPre' verify-backup --primary '$wslPrimPre' --backup '$wslBackPre' --require-stock"
            if ($rcPre -ne 0) { throw "备份 GPT 结构/CRC 或原厂校验未通过，已拒绝写回！" }
        }

        if (-not $Force) {
            Write-Host ""
            Write-Host "【安全说明】即将自动切回原厂安卓槽位（Slot $targetAndroidSlot）并还原原厂 GPT：" -ForegroundColor Yellow
            Write-Host "  • 只移除尾部的 darwin / darwin_var / darwin_nvram 分区并将 userdata 扩回末尾。" -ForegroundColor Yellow
            Write-Host "  • 绝不格式化 userdata，安卓全部应用、照片与数据完好保留。" -ForegroundColor Green
            Write-Host "  • 永不修改原厂安卓 boot_$targetAndroidSlot 分区。" -ForegroundColor Green
            $phrase = Read-Host "请切换英文输入法输入 yes 确认继续（不区分大小写，也兼容 RESTORE STOCK；其他任意输入取消）"
            if (-not $phrase -or ($phrase.Trim().ToLower() -ne "yes" -and $phrase -cne "RESTORE STOCK")) {
                Write-Host "已安全取消，手机未被修改。" -ForegroundColor Green
                exit 0
            }
        }

        $enteredAbl = $false
        $bootOrigin = $det.State

        if ($det.State -eq "ios_running") {
            Write-Host ""
            Write-Host "=== 步骤 1：从 iOS 26 安全退出（兼容直回安卓或进入 ABL Fastboot） ===" -ForegroundColor Cyan
            $null = Invoke-HotQuiet @("run", "/annibale/bin/pkr_store_ctl", "reboot-bootloader")
            Write-Host "  已发送 reboot-bootloader 指令（USB 立即断开属正常现象），同时监听 ABL Fastboot / xnuloader / 安卓 ADB（最多 90 秒）..."
            $waitRes = Wait-AblFastboot 90 -AllowAdb
            if ($waitRes.Kind -eq "none") {
                Write-Host "[提示] 90 秒内未检测到 Fastboot 或安卓 ADB，请手动长按【音量减 + 电源键】进入 Fastboot（继续等待 60 秒）..." -ForegroundColor Yellow
                $waitRes = Wait-AblFastboot 60 -AllowAdb
            }
            if ($waitRes.Kind -eq "none") {
                throw "未检测到 ABL Fastboot 或安卓 ADB 设备！请确认手机状态后重新运行 restore-stock.cmd。"
            }
            if ($waitRes.Kind -eq "android" -or $waitRes.Kind -eq "twrp") {
                $det.State = $waitRes.Kind
                $sfx = (Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "getprop ro.boot.slot_suffix"))).ToLower()
                if ($sfx -in @("_a", "_b")) { $det.Slot = $sfx.TrimStart("_") }
                $enteredAbl = $true
                $bootOrigin = "ios_ramboot"
                Write-Host ("[识别] 从 iOS 26 重启后已直接进入 {0}（Slot {1}）→ 刚才为【RAM-boot 启动的 iOS 26】！跳过 Fastboot 步骤。" -f $(if ($waitRes.Kind -eq "twrp") { "TWRP Recovery" } else { "原厂安卓系统" }), $det.Slot) -ForegroundColor Green
            } else {
                $det.State = "abl_fastboot"
                $det.Slot = Get-FastbootCurrentSlot
                $enteredAbl = $true
                if ($det.Slot -and $det.Slot -eq $targetAndroidSlot) {
                    $bootOrigin = "ios_ramboot"
                    Write-Host ("[识别] 退回后活动槽位为 Slot {0}（与原厂安卓槽位相同）→ 刚才为【RAM-boot 启动的 iOS 26】！" -f $det.Slot) -ForegroundColor Green
                } elseif ($det.Slot) {
                    $bootOrigin = "ios_opposite_slot"
                    Write-Host ("[识别] 退回后活动槽位为 Slot {0}（原厂安卓在 Slot {1}）→ 刚才为【对侧槽位刷入的 iOS 26】！" -f $det.Slot, $targetAndroidSlot) -ForegroundColor Green
                }
            }
        } elseif ($det.State -eq "xnuloader_fastboot") {
            Write-Host ""
            Write-Host "=== 步骤 1：从 xnuloader Fastboot 退回 ABL Fastboot ===" -ForegroundColor Cyan
            $waitRes = Wait-AblFastboot 35
            if ($waitRes.Kind -eq "none") {
                throw "从 xnuloader 退回 ABL Fastboot 超时，请手动长按【音量减 + 电源键】进入 Fastboot 后重试。"
            }
            $det.State = "abl_fastboot"
            $det.Slot = Get-FastbootCurrentSlot
            $enteredAbl = $true
        }

        if ($det.State -eq "abl_fastboot") {
            Write-Host ""
            Write-Host "=== 步骤 2：在 ABL Fastboot 切回原厂安卓槽位并重启 ===" -ForegroundColor Cyan
            $curSlot = if ($det.Slot) { $det.Slot } else { Get-FastbootCurrentSlot }
            if ($curSlot -and $curSlot -ne $targetAndroidSlot) {
                Write-Host ("  当前活动槽位为 Slot {0}，正在切换至原厂安卓槽位 Slot {1}..." -f $curSlot, $targetAndroidSlot) -ForegroundColor Yellow
                & $Fastboot @SelArgs set_active $targetAndroidSlot | Out-Host
                if ($LASTEXITCODE -ne 0) { throw "fastboot set_active $targetAndroidSlot 失败！" }
            } else {
                Write-Host ("  当前活动槽位已为原厂安卓 Slot {0}，无需切换。" -f $targetAndroidSlot) -ForegroundColor Green
            }

            $recImg = Join-Path $RepoRoot ("backups\recovery_{0}.stock.img" -f $targetAndroidSlot)
            if ($RestoreRecovery -and (Test-Path -LiteralPath $recImg)) {
                Write-Host ("  正在恢复原厂 recovery_{0} <- {1} ..." -f $targetAndroidSlot, $recImg) -ForegroundColor Cyan
                & $Fastboot @SelArgs flash "recovery_$targetAndroidSlot" $recImg | Out-Host
                if ($LASTEXITCODE -ne 0) { throw "恢复原厂 recovery_$targetAndroidSlot 失败！" }
            }

            Write-Host "  正在重启进入原厂安卓系统..."
            & $Fastboot @SelArgs reboot | Out-Host
            if ($LASTEXITCODE -ne 0) { throw "fastboot reboot 失败！" }

            Write-Host "  等待原厂安卓 ADB 上线（最长 120 秒，若手机锁屏请先解锁屏幕）..."
            $adbBack = Wait-AdbOnline 120 -PreferDevice
            if ([string]::IsNullOrWhiteSpace($adbBack)) {
                throw "重启后 120 秒内未检测到安卓 ADB！请解锁手机、确认 USB 调试开启后重新运行 restore-stock.cmd。"
            }
            $det.State = if ($adbBack -eq "recovery") { "twrp" } else { "android" }
            $enteredAbl = $true
        }

        if ($det.State -eq "android" -and -not $enteredAbl) {
            if ($det.Slot -and $det.Slot -ne $targetAndroidSlot) {
                Write-Host ("[提示] 当前安卓运行在 Slot {0}（与记录的 Slot {1} 不同），以当前实际 Slot {0} 为准。" -f $det.Slot, $targetAndroidSlot) -ForegroundColor Yellow
                $targetAndroidSlot = $det.Slot
            }
        }

        Write-Host ""
        Write-Host "=== 步骤 3：校验 Root ADB 并只读快照手机当前 GPT ===" -ForegroundColor Cyan
        Ensure-RootAdb
        $bs = 4096L
        $sz512 = (Invoke-RootShell "blockdev --getsz /dev/block/sda" | Out-String).Trim()
        if ($sz512 -notmatch '^\d+$') { throw "查询 /dev/block/sda 容量失败: $sz512" }
        $totalBlocks4k = [int64](([int64]$sz512 * 512L) / $bs)
        $backSkip = $totalBlocks4k - 5L

        $snapStamp = Get-Date -Format "yyyyMMdd-HHmmss"
        $snapDir = Join-Path $RepoRoot "backups\pre-restore-$snapStamp"
        New-Item -ItemType Directory -Force -Path $snapDir | Out-Null
        $livePrim = Join-Path $snapDir "gpt-primary.live"
        $liveBack = Join-Path $snapDir "gpt-backup.live"
        Save-FileFromAdb "dd if=/dev/block/sda bs=4096 count=6" $livePrim
        Save-FileFromAdb "dd if=/dev/block/sda bs=4096 skip=$backSkip count=5" $liveBack
        "$totalBlocks4k" | Set-Content -Path (Join-Path $snapDir "sda-blocks-4k.txt") -Encoding ASCII
        Write-Host "  已保存还原前只读快照: $snapDir"

        $wslTool = Convert-ToWslPath $GptTool
        $wslLivePrim = Convert-ToWslPath $livePrim
        $wslLiveBack = Convert-ToWslPath $liveBack
        $uncarveDir = Join-Path $snapDir "uncarve"
        New-Item -ItemType Directory -Force -Path $uncarveDir | Out-Null
        $wslUncarveDir = Convert-ToWslPath $uncarveDir

        $rcUnc = Invoke-Wsl "python3 '$wslTool' uncarve --primary '$wslLivePrim' --backup '$wslLiveBack' --out-dir '$wslUncarveDir' --disk-blocks $totalBlocks4k"
        if ($rcUnc -ne 0) { throw "实时 GPT 解析或 uncarve 安全检查失败！已拒绝写入，手机未被修改。" }
        $planJson = [System.IO.File]::ReadAllText((Join-Path $uncarveDir "gpt-restore-plan.json"), [System.Text.Encoding]::UTF8) | ConvertFrom-Json

        $gptChanged = $false
        $f2fsChanged = $false
        $bootChanged = $false
        $recChanged = $false
        $oppAndroidSlot = if ($targetAndroidSlot -eq "a") { "b" } else { "a" }

        $skipGptWrite = $false
        $writePrim = ""
        $writeBack = ""
        if ($planJson.already_stock -eq $true -and -not $bk) {
            Write-Host "  [跳过] GPT 已是原厂状态（无 darwin* 分区且 userdata 已达末尾），无需写入。" -ForegroundColor Green
            $skipGptWrite = $true
        } elseif ($bk) {
            $rcMatch = Invoke-Wsl "python3 '$wslTool' verify-backup --primary '$(Convert-ToWslPath $bk.Primary)' --backup '$(Convert-ToWslPath $bk.Backup)' --disk-blocks $totalBlocks4k --require-stock"
            if ($rcMatch -ne 0) { throw "本地备份与手机当前 /dev/block/sda 总块数 ($totalBlocks4k) 不匹配，已拒绝写回！" }
            $wantPrimHash = (Get-FileHash -Algorithm SHA256 -Path $bk.Primary).Hash.ToLower()
            $livePrimHash = (Get-FileHash -Algorithm SHA256 -Path $livePrim).Hash.ToLower()
            $wantBackHash = (Get-FileHash -Algorithm SHA256 -Path $bk.Backup).Hash.ToLower()
            $liveBackHash = (Get-FileHash -Algorithm SHA256 -Path $liveBack).Hash.ToLower()
            if ($wantPrimHash -eq $livePrimHash -and $wantBackHash -eq $liveBackHash) {
                Write-Host "  [跳过] GPT 已与原厂备份逐字节一致，无需写入。" -ForegroundColor Green
                $skipGptWrite = $true
            } elseif ($planJson.already_stock -eq $true) {
                Write-Host "  [跳过] 手机当前已无 darwin* 分区且 userdata 已达末尾，跳过重复写入。" -ForegroundColor Green
                $skipGptWrite = $true
            }
            $writePrim = $bk.Primary
            $writeBack = $bk.Backup
        } else {
            $writePrim = Join-Path $uncarveDir "gpt-primary.stock"
            $writeBack = Join-Path $uncarveDir "gpt-backup.stock"
        }

        if (-not $skipGptWrite) {
            Write-Host ""
            Write-Host "=== 步骤 4：清理 iOS 分区头、写回原厂 GPT 并回读复验 ===" -ForegroundColor Yellow
            if ($planJson.pre_userdata_byte_identical -eq $true -and $planJson.removed_partitions) {
                $allowedIosParts = @("darwin", "darwin_var", "darwin_nvram")
                foreach ($rp in @($planJson.removed_partitions)) {
                    $rpName = "$rp".Trim()
                    if ($allowedIosParts -contains $rpName) {
                        $chkP = (Invoke-RootQuiet "test -e /dev/block/by-name/$rpName && echo YES || echo NO").Text
                        if ($chkP -eq "YES") {
                            Write-Host "  [清理] 正在清零 $rpName 头部 4 MiB（擦除 APFS/NVRAM 签名，绝不触碰 userdata）..." -ForegroundColor Cyan
                            $zRes = Invoke-RootQuiet "dd if=/dev/zero of=/dev/block/by-name/$rpName bs=1048576 count=4 conv=notrunc && sync"
                            if ($zRes.Code -ne 0) {
                                Write-Host "  [警告] 清零 $rpName 头部返回非零: $($zRes.Text)" -ForegroundColor Yellow
                            }
                        }
                    }
                }
            }
            $primCnt  = [int64]((Get-Item $writePrim).Length / 4096L)
            $backCnt  = [int64]((Get-Item $writeBack).Length / 4096L)
            $backSeek = $totalBlocks4k - $backCnt
            $tmpP = if ($script:IsTwrpMode) { "/tmp/gpt-primary.restore" } else { "/data/local/tmp/gpt-primary.restore" }
            $tmpB = if ($script:IsTwrpMode) { "/tmp/gpt-backup.restore" } else { "/data/local/tmp/gpt-backup.restore" }
            & $Adb @SelArgs push $writePrim $tmpP | Out-Host
            & $Adb @SelArgs push $writeBack $tmpB | Out-Host
            Invoke-RootShell "dd if=$tmpP of=/dev/block/sda bs=4096 count=$primCnt conv=notrunc && dd if=$tmpB of=/dev/block/sda bs=4096 seek=$backSeek count=$backCnt conv=notrunc && sync && rm -f $tmpP $tmpB" | Out-Host
            if ($LASTEXITCODE -ne 0) { throw "写回原厂 GPT 失败！请勿重启并检查连接。" }

            $verPrim = Join-Path $snapDir "gpt-primary.after"
            $verBack = Join-Path $snapDir "gpt-backup.after"
            Save-FileFromAdb "dd if=/dev/block/sda bs=4096 count=6" $verPrim
            Save-FileFromAdb "dd if=/dev/block/sda bs=4096 skip=$backSkip count=5" $verBack
            $rcAfter = Invoke-Wsl "python3 '$wslTool' verify-backup --primary '$(Convert-ToWslPath $verPrim)' --backup '$(Convert-ToWslPath $verBack)' --disk-blocks $totalBlocks4k --require-stock"
            if ($rcAfter -ne 0) { throw "写回后回读复验失败！请勿重启并立即检查 GPT！" }
            $gptChanged = $true
            Write-Host "  [完成] 原厂 GPT 已写回并通过回读复验（安卓数据完整保留）！" -ForegroundColor Green
        }

        Write-Host ""
        Write-Host "=== 步骤 5：自动检查并无损扩回 /data F2FS 满容量（在移除 TWRP 前执行） ===" -ForegroundColor Cyan
        if ($SkipF2fsExpand) {
            Write-Host "  [跳过] 已指定 -SkipF2fsExpand。" -ForegroundColor Yellow
        } else {
            $f2fsChanged = Invoke-SafeTwrpF2fsExpand $targetAndroidSlot $gptChanged
        }

        Write-Host ""
        Write-Host "=== 步骤 6：检查并还原对侧 boot_$oppAndroidSlot 与原厂 recovery_$targetAndroidSlot ===" -ForegroundColor Cyan
        if ($KeepOppositeBoot) {
            Write-Host "  [跳过] 已指定 -KeepOppositeBoot。" -ForegroundColor Yellow
        } else {
            $bootChanged = Restore-OppositeBoot $targetAndroidSlot $oppAndroidSlot
        }

        if ($KeepTwrp) {
            Write-Host "  [跳过] 已指定 -KeepTwrp，保留当前 recovery_$targetAndroidSlot。" -ForegroundColor Yellow
        } else {
            $recChanged = Restore-StockRecovery $targetAndroidSlot $oppAndroidSlot
        }

        $bootModeMarker = Join-Path $RepoRoot "backups\ios-boot-mode.txt"
        if (Test-Path -LiteralPath $bootModeMarker) {
            Remove-Item -LiteralPath $bootModeMarker -Force -ErrorAction SilentlyContinue
            Write-Host "  [清理] 已移除本地残留标记: $bootModeMarker" -ForegroundColor Cyan
        }

        $curStFinal = Invoke-NativeQuiet $Adb ($SelArgs + @("get-state"))
        $needReboot = ($gptChanged -or $f2fsChanged -or $bootChanged -or $recChanged -or $curStFinal -eq "recovery")
        Write-Host ""
        if ($needReboot -and -not $NoReboot) {
            if ($curStFinal -eq "recovery") { Clear-RecoveryBcbIfSet }
            Write-Host "=== 最终步骤：重启进入纯原厂安卓并复核全部状态 ===" -ForegroundColor Cyan
            [void](Invoke-NativeQuiet $Adb ($SelArgs + @("reboot")))
            Start-Sleep -Seconds 6
            $postAdb = Wait-AdbOnline 120 -PreferDevice
            if ($postAdb -eq "device") {
                $script:IsRootShell = ((Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "id -u"))) -eq "0")
                $dfOut = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "df -h /data"))
                Write-Host "  [完成] 手机已回到纯原厂安卓（来源识别: $bootOrigin，数据完整保留）！" -ForegroundColor Green
                Write-Host $dfOut
            } else {
                Write-Host "[提示] 已发送重启命令，等待安卓开机完成。" -ForegroundColor Yellow
            }
        } else {
            Write-Host ("[完成] 手机已处于彻底原厂状态（来源识别: {0} | GPT原厂 / /data满容量 / boot原厂 / recovery原厂，安卓数据完整保留）！" -f $bootOrigin) -ForegroundColor Green
        }
    }
}
exit 0
