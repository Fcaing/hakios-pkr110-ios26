param(
    [switch]$CheckOnly,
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

function Test-AndroidWinUsbDriver {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $r = Invoke-NativeSmart "pnputil.exe" @("/enum-drivers")
        return ($r.Output -match '(?i)android_winusb\.inf')
    } catch {
        return $false
    } finally {
        $ErrorActionPreference = $prev
    }
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$DrvDir   = Join-Path $RepoRoot "tools\usb_driver"
$ZipUrl   = "https://dl.google.com/android/repository/usb_driver_r13-windows.zip"
$ZipPath  = Join-Path $DrvDir "usb_driver_r13-windows.zip"

Write-Host "=== hakios-pkr110-ios26 Google USB / Fastboot 驱动工具 ===" -ForegroundColor Cyan
$hasDrv = Test-AndroidWinUsbDriver
Write-Host ("当前驱动状态 (android_winusb.inf): {0}" -f $(if ($hasDrv) { "已安装" } else { "未安装" }))

if ($CheckOnly -or $DryRun) {
    if ($DryRun) {
        Write-Host "=== 干跑预览模式（不会下载或安装驱动） ===" -ForegroundColor Yellow
        if (-not $hasDrv) {
            Write-Host "  # 将下载: $ZipUrl"
            Write-Host "  # 将解压至: $DrvDir"
            Write-Host "  # 将执行: pnputil.exe /add-driver <android_winusb.inf> /install"
            Write-Host "  # 将执行: pnputil.exe /scan-devices"
        }
    }
    if ($hasDrv) {
        Write-Host "[DRIVER_OK] 已检测到 Google Android WinUSB / Fastboot 驱动。" -ForegroundColor Green
    } else {
        Write-Host "[DRIVER_MISSING] 未检测到 android_winusb.inf，Fastboot 模式下可能出现黄色感叹号。" -ForegroundColor Yellow
    }
    exit 0
}

if ($hasDrv) {
    Write-Host "[DRIVER_OK] 已检测到 Google Android WinUSB / Fastboot 驱动，无需重复安装。" -ForegroundColor Green
    exit 0
}

if (-not (Test-IsAdmin)) {
    Write-Host "[错误] 安装 Google USB / Fastboot 驱动需要管理员权限！" -ForegroundColor Red
    Write-Host "[排查] 请在弹出的 UAC 提权窗口中点击「是」，或右键以管理员身份运行本脚本。" -ForegroundColor Yellow
    exit 5
}

New-Item -ItemType Directory -Force -Path $DrvDir | Out-Null
Write-Host "=== 正在下载 Google USB Driver (usb_driver_r13-windows.zip) ===" -ForegroundColor Cyan
try {
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    Invoke-WebRequest -Uri $ZipUrl -OutFile $ZipPath -UseBasicParsing
} catch {
    Write-Host "[错误] 下载 Google USB Driver 失败: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}

Write-Host "=== 正在解压并安装 android_winusb.inf ===" -ForegroundColor Cyan
try {
    Expand-Archive -LiteralPath $ZipPath -DestinationPath $DrvDir -Force
} catch {
    Write-Host "[错误] 解压驱动包失败: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
} finally {
    Remove-Item -LiteralPath $ZipPath -Force -ErrorAction SilentlyContinue
}

$inf = Get-ChildItem -LiteralPath $DrvDir -Recurse -Filter "android_winusb.inf" -File -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $inf) {
    Write-Host "[错误] 解压后未找到 android_winusb.inf！" -ForegroundColor Red
    exit 1
}

$rAdd = Invoke-NativeSmart "pnputil.exe" @("/add-driver", $inf.FullName, "/install") -Stream
$pnpRc = $rAdd.ExitCode
if ($pnpRc -notin @(0, 259, 3010)) {
    Write-Host "[错误] pnputil 安装驱动返回退出码 $pnpRc！" -ForegroundColor Red
    exit $pnpRc
}
[void](Invoke-NativeSmart "pnputil.exe" @("/scan-devices") -Stream)

if (Test-AndroidWinUsbDriver) {
    Write-Host "[DRIVER_OK] Google Android WinUSB / Fastboot 驱动安装成功！" -ForegroundColor Green
    exit 0
}
Write-Host "[警告] 已调用 pnputil 安装，但暂未枚举到 android_winusb.inf，请在设备管理器中核实。" -ForegroundColor Yellow
exit 0
