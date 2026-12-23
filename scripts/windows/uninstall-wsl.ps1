param(
    [switch]$KeepFeatures,
    [switch]$DryRun
)

try {
    if (-not [Console]::IsOutputRedirected) { & "$env:SystemRoot\System32\chcp.com" 65001 > $null }
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [Console]::InputEncoding  = $utf8NoBom
    [Console]::OutputEncoding = $utf8NoBom
    $OutputEncoding           = $utf8NoBom
} catch {}
$ErrorActionPreference    = "Continue"
$env:WSL_UTF8             = "1"
$env:PYTHONUTF8           = "1"
$env:PYTHONIOENCODING     = "utf-8"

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

function Invoke-NativeSmart([string]$Exe, [string[]]$ArgList, [switch]$Stream) {
    $argStr = (@($ArgList) | ForEach-Object { Quote-Arg "$_" }) -join ' '
    $outTxt = ""
    $rc = [Pkr110SmartIo]::Run($Exe, $argStr, $Stream.IsPresent, [ref]$outTxt)
    return @{ ExitCode = [int]$rc; Output = $outTxt }
}

function Test-IsAdmin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    $p = New-Object Security.Principal.WindowsPrincipal($id)
    return $p.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}
function Get-TargetUbuntuDistros {
    $list = @()
    $r = Invoke-NativeSmart "wsl.exe" @("-l", "-q")
    if ($r.ExitCode -ne 0 -and [string]::IsNullOrWhiteSpace($r.Output)) { return $list }
    foreach ($raw in ($r.Output -split "`n")) {
        $name = ($raw -replace "`0", "").Trim()
        if ([string]::IsNullOrWhiteSpace($name)) { continue }
        if ($name -match 'no installed distributions|没有已安装的分发|WSL_E_NO_INSTALLED') { continue }
        if ($name -match '^(docker-desktop|rancher-desktop)') { continue }
        if ($name -match '^Ubuntu(-24\.04)?$') {
            $list += $name
        }
    }
    return $list
}

Write-Host "=== hakios-pkr110-ios26 WSL2 彻底卸载与清理工具 ===" -ForegroundColor Cyan
$wslExe = Get-Command wsl.exe -ErrorAction SilentlyContinue
$targets = @(Get-TargetUbuntuDistros)
$wslDataDir = Join-Path $env:LOCALAPPDATA "pkr110-wsl"

Write-Host ("计划注销发行版 : {0}" -f $(if ($targets.Count -gt 0) { $targets -join ", " } else { "无（未检测到 Ubuntu / Ubuntu-24.04）" }))
Write-Host ("计划删除数据目录: {0} ({1})" -f $wslDataDir, $(if (Test-Path -LiteralPath $wslDataDir) { "存在" } else { "不存在" }))
Write-Host ("同时禁用系统功能: {0}" -f $(if ($KeepFeatures) { "否 (-KeepFeatures)" } else { "是 (Microsoft-Windows-Subsystem-Linux + VirtualMachinePlatform)" }))

if ($DryRun) {
    Write-Host ""
    Write-Host "=== 干跑预览模式（不会注销发行版、删除文件或禁用任何功能） ===" -ForegroundColor Yellow
    Write-Host "  # 将执行: wsl.exe --shutdown"
    foreach ($d in $targets) { Write-Host "  # 将执行: wsl.exe --unregister $d" }
    if (Test-Path -LiteralPath $wslDataDir) { Write-Host "  # 将删除目录: $wslDataDir" }
    Write-Host "  # 将执行: wsl.exe --uninstall（若旧版 Inbox WSL 不支持则跳过）"
    Write-Host "  # 将尝试清理 Appx 包: *Ubuntu*24.04* / *WindowsSubsystemForLinux*"
    if (-not $KeepFeatures) {
        Write-Host "  # 将执行: dism.exe /online /Disable-Feature /FeatureName:Microsoft-Windows-Subsystem-Linux /NoRestart"
        Write-Host "  # 将执行: dism.exe /online /Disable-Feature /FeatureName:VirtualMachinePlatform /NoRestart"
    }
    Write-Host "[WSL_UNINSTALL_DRYRUN_OK]" -ForegroundColor Green
    exit 0
}

if (-not (Test-IsAdmin)) {
    Write-Host "[错误] 注销并卸载 WSL2 需要管理员权限！" -ForegroundColor Red
    Write-Host "[排查] 请在弹出的 UAC 提权窗口中点击「是」，或右键以管理员身份运行本脚本。" -ForegroundColor Yellow
    exit 5
}

if ($wslExe) {
    Write-Host "=== 1/5：正在关闭 WSL2 虚拟机以释放 VHDX 文件锁 ===" -ForegroundColor Cyan
    [void](Invoke-NativeSmart "wsl.exe" @("--shutdown") -Stream)
    Start-Sleep -Seconds 2

    Write-Host "=== 2/5：正在注销由本工具使用的 Ubuntu 发行版 ===" -ForegroundColor Cyan
    if ($targets.Count -eq 0) {
        Write-Host "  [跳过] 未检测到可注销的 Ubuntu / Ubuntu-24.04 分发。" -ForegroundColor Green
    } else {
        foreach ($d in $targets) {
            Write-Host "  正在注销: $d ..." -ForegroundColor Cyan
            $rUn = Invoke-NativeSmart "wsl.exe" @("--unregister", $d) -Stream
            if ($rUn.ExitCode -ne 0) {
                Write-Host "  [警告] 注销 $d 返回退出码 $($rUn.ExitCode)。" -ForegroundColor Yellow
            }
        }
    }
} else {
    Write-Host "  [跳过] 系统无 wsl.exe，直接清理本地数据目录。" -ForegroundColor Yellow
}

Write-Host "=== 3/5：正在删除 pkr110-wsl 本地导入目录 ===" -ForegroundColor Cyan
if (Test-Path -LiteralPath $wslDataDir) {
    try {
        Remove-Item -LiteralPath $wslDataDir -Recurse -Force
        Write-Host "  [已删除] $wslDataDir" -ForegroundColor Green
    } catch {
        Write-Host "  [警告] 删除 $wslDataDir 失败: $($_.Exception.Message)" -ForegroundColor Yellow
    }
} else {
    Write-Host "  [跳过] $wslDataDir 不存在。" -ForegroundColor Green
}

Write-Host "=== 4/5：正在卸载 WSL 2.x 套件与相关 Appx 包 ===" -ForegroundColor Cyan
if ($wslExe) {
    $rUninst = Invoke-NativeSmart "wsl.exe" @("--uninstall") -Stream
    if ($rUninst.Output -match 'unrecognized option|未知选项|未识别的选项') {
        Write-Host "  [跳过] 当前为旧版 Inbox WSL，不支持 --uninstall。" -ForegroundColor Yellow
    }
}
foreach ($pat in @("*Ubuntu*24.04*", "*WindowsSubsystemForLinux*")) {
    try {
        Get-AppxPackage -AllUsers $pat -ErrorAction SilentlyContinue | ForEach-Object {
            Write-Host "  正在移除 Appx: $($_.PackageFullName)" -ForegroundColor Cyan
            Remove-AppxPackage -Package $_.PackageFullName -AllUsers -ErrorAction SilentlyContinue
        }
    } catch {}
    try {
        Get-AppxPackage $pat -ErrorAction SilentlyContinue | ForEach-Object {
            Remove-AppxPackage -Package $_.PackageFullName -ErrorAction SilentlyContinue
        }
    } catch {}
}

$rebootPending = $false
if (-not $KeepFeatures) {
    Write-Host "=== 5/5：正在禁用 WSL 与虚拟机平台 Windows 可选功能 ===" -ForegroundColor Cyan
    foreach ($feat in @("Microsoft-Windows-Subsystem-Linux", "VirtualMachinePlatform")) {
        $rDis = Invoke-NativeSmart "dism.exe" @("/online", "/Disable-Feature", "/FeatureName:$feat", "/NoRestart") -Stream
        if ($rDis.ExitCode -eq 3010) {
            $rebootPending = $true
        } elseif ($rDis.ExitCode -ne 0) {
            Write-Host "  [提示] 禁用 $feat 返回退出码 $($rDis.ExitCode)（可能已处于禁用状态）。" -ForegroundColor Yellow
        }
    }
}

if ($rebootPending) {
    Write-Host "[WSL_UNINSTALLED_REBOOT] WSL2 已注销并卸载，禁用系统功能需重启电脑一次后彻底生效。" -ForegroundColor Yellow
    exit 3010
}
Write-Host "[WSL_UNINSTALLED_OK] WSL2 已彻底删除并卸载！" -ForegroundColor Green
exit 0
