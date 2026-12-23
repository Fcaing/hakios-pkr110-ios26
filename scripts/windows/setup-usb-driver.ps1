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

function Test-AdbWinUsbDriver {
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

function Test-FastbootD00dDriver {
    try {
        $repoDir = Join-Path $env:SystemRoot "System32\DriverStore\FileRepository"
        if (-not [System.IO.Directory]::Exists($repoDir)) { return $false }
        foreach ($pat in @("android*", "qcadb*", "oneplus*", "oplus*", "adb*")) {
            foreach ($d in [System.IO.Directory]::GetDirectories($repoDir, $pat)) {
                foreach ($inf in [System.IO.Directory]::GetFiles($d, "*.inf")) {
                    $txt = [System.IO.File]::ReadAllText($inf)
                    if ($txt.IndexOf("VID_18D1&PID_D00D", [System.StringComparison]::OrdinalIgnoreCase) -ge 0) {
                        return $true
                    }
                }
            }
        }
    } catch {}
    return $false
}

function Install-WhqlCab([string]$Name, [string]$Url, [string]$BaseDir) {
    $cabPath = Join-Path $BaseDir ($Name + ".cab")
    $outDir  = Join-Path $BaseDir $Name
    if (Test-Path -LiteralPath $outDir) { Remove-Item -LiteralPath $outDir -Recurse -Force -ErrorAction SilentlyContinue }
    New-Item -ItemType Directory -Force -Path $outDir | Out-Null
    Write-Host "=== 正在下载微软 WHQL 签名 Fastboot 驱动 ($Name) ===" -ForegroundColor Cyan
    try {
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        Invoke-WebRequest -Uri $Url -OutFile $cabPath -UseBasicParsing -TimeoutSec 60
        $expOut = & "$env:SystemRoot\System32\expand.exe" $cabPath "-F:*" $outDir 2>&1 | Out-String
        if ($LASTEXITCODE -ne 0) {
            Write-Host "[警告] 解压 CAB 失败 ($Name): $expOut" -ForegroundColor Yellow
            return $false
        }
        $infs = Get-ChildItem -LiteralPath $outDir -Recurse -Filter "*.inf" -File -ErrorAction SilentlyContinue |
            Where-Object { [System.IO.File]::ReadAllText($_.FullName).IndexOf("VID_18D1&PID_D00D", [System.StringComparison]::OrdinalIgnoreCase) -ge 0 }
        if (-not $infs) {
            Write-Host "[警告] $Name 中未找到包含 VID_18D1&PID_D00D 的 INF。" -ForegroundColor Yellow
            return $false
        }
        foreach ($inf in $infs) {
            Write-Host "  正在安装: $($inf.FullName)" -ForegroundColor Cyan
            $rAdd = Invoke-NativeSmart "pnputil.exe" @("/add-driver", $inf.FullName, "/install") -Stream
            if ($rAdd.ExitCode -notin @(0, 259, 3010)) {
                Write-Host "[警告] pnputil 安装 $($inf.Name) 返回退出码 $($rAdd.ExitCode)" -ForegroundColor Yellow
                return $false
            }
        }
        return $true
    } catch {
        Write-Host "[警告] 下载或安装 $Name 失败: $($_.Exception.Message)" -ForegroundColor Yellow
        return $false
    } finally {
        Remove-Item -LiteralPath $cabPath -Force -ErrorAction SilentlyContinue
    }
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$DrvDir   = Join-Path $RepoRoot "tools\usb_driver"
$ZipUrl   = "https://dl.google.com/android/repository/usb_driver_r13-windows.zip"
$ZipPath  = Join-Path $DrvDir "usb_driver_r13-windows.zip"
$WhqlSources = @(
    @{ Name = "google_whql_d00d"; Url = "https://catalog.s.download.windowsupdate.com/d/msdownload/update/driver/drvs/2016/11/20957257_58efff824f4c9455498f94b08e96b26d0a632963.cab" },
    @{ Name = "telit_whql_d00d";  Url = "https://catalog.s.download.windowsupdate.com/d/msdownload/update/driver/drvs/2026/06/4cf87ddc-2e0c-4876-967b-7b62b115d037_083b8bc6a856a4bf91de109bdf1c4a540fb8940d.cab" }
)

Write-Host "=== hakios-pkr110-ios26 Google / WHQL Fastboot 驱动工具 ===" -ForegroundColor Cyan
$hasD00d = Test-FastbootD00dDriver
$hasAdb  = Test-AdbWinUsbDriver
Write-Host ("Fastboot 驱动 (VID_18D1&PID_D00D): {0}" -f $(if ($hasD00d) { "已安装" } else { "未安装" }))
Write-Host ("ADB 驱动 (android_winusb.inf)     : {0}" -f $(if ($hasAdb) { "已安装" } else { "未安装" }))

if ($CheckOnly -or $DryRun) {
    if ($DryRun) {
        Write-Host "=== 干跑预览模式（不会下载或安装驱动） ===" -ForegroundColor Yellow
        if (-not $hasD00d) {
            Write-Host "  # 将下载并安装 Microsoft Update Catalog WHQL 签名 Fastboot 驱动 (VID_18D1&PID_D00D)"
            Write-Host "  # 主源: $($WhqlSources[0].Url)"
            Write-Host "  # 备源: $($WhqlSources[1].Url)"
            Write-Host "  # 将执行: pnputil.exe /add-driver <inf> /install && pnputil.exe /scan-devices"
        }
        if (-not $hasAdb) {
            Write-Host "  # 同时将补充安装 Google ADB 驱动: $ZipUrl"
        }
    }
    if ($hasD00d) {
        Write-Host "[DRIVER_OK] 已检测到支持 VID_18D1&PID_D00D 的 Fastboot 驱动。" -ForegroundColor Green
    } else {
        Write-Host "[DRIVER_MISSING] 未检测到支持 VID_18D1&PID_D00D 的 Fastboot 驱动，一加 Ace 5 Pro 进入 Fastboot 后将无法被 fastboot.exe 识别！" -ForegroundColor Yellow
    }
    exit 0
}

if ($hasD00d) {
    Write-Host "[DRIVER_OK] 已检测到支持 VID_18D1&PID_D00D 的 Fastboot 驱动，无需重复安装。" -ForegroundColor Green
    exit 0
}

if (-not (Test-IsAdmin)) {
    Write-Host "[错误] 安装 WHQL Fastboot 驱动需要管理员权限！" -ForegroundColor Red
    Write-Host "[排查] 请在弹出的 UAC 提权窗口中点击「是」，或右键以管理员身份运行本脚本。" -ForegroundColor Yellow
    exit 5
}

New-Item -ItemType Directory -Force -Path $DrvDir | Out-Null
$installedD00d = $false
foreach ($src in $WhqlSources) {
    if (Install-WhqlCab -Name $src.Name -Url $src.Url -BaseDir $DrvDir) {
        if (Test-FastbootD00dDriver) {
            $installedD00d = $true
            break
        }
    }
}

if (-not $hasAdb) {
    Write-Host "=== 补充下载 Google USB Driver (用于 ADB VID_18D1&PID_4EE7) ===" -ForegroundColor Cyan
    try {
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        Invoke-WebRequest -Uri $ZipUrl -OutFile $ZipPath -UseBasicParsing -TimeoutSec 60
        Expand-Archive -LiteralPath $ZipPath -DestinationPath $DrvDir -Force
        $inf = Get-ChildItem -LiteralPath $DrvDir -Recurse -Filter "android_winusb.inf" -File -ErrorAction SilentlyContinue |
            Where-Object { $_.FullName -notmatch 'whql_d00d' } | Select-Object -First 1
        if ($inf) {
            [void](Invoke-NativeSmart "pnputil.exe" @("/add-driver", $inf.FullName, "/install") -Stream)
        }
    } catch {
        Write-Host "[提示] 补充安装 Google ADB 驱动跳过: $($_.Exception.Message)" -ForegroundColor Yellow
    } finally {
        Remove-Item -LiteralPath $ZipPath -Force -ErrorAction SilentlyContinue
    }
}

Write-Host "=== 正在重新扫描硬件改动以绑定已连接的 Fastboot 设备 ===" -ForegroundColor Cyan
[void](Invoke-NativeSmart "pnputil.exe" @("/scan-devices") -Stream)

if ($installedD00d -or (Test-FastbootD00dDriver)) {
    Write-Host "[DRIVER_OK] WHQL Fastboot 驱动 (VID_18D1&PID_D00D) 安装成功！" -ForegroundColor Green
    exit 0
}
Write-Host "[错误] 未能安装支持 VID_18D1&PID_D00D 的 Fastboot 驱动，请检查网络或在设备管理器手动安装 OnePlus/OPLUS USB 驱动。" -ForegroundColor Red
exit 1
