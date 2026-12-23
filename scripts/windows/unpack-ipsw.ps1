param(
    [string]$Ipsw = "",
    [string]$OutDir = "",
    [string]$Distro = "",
    [switch]$MakeApfs,
    [switch]$UnpackTree,
    [switch]$Force,
    [switch]$DryRun,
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
    Write-Host "一加 Ace 5 Pro (pkr110) iOS 26 IPSW 解密解包与 APFS 组装工具"
    Write-Host ""
    Write-Host "常用用法："
    Write-Host "  .\unpack-ipsw.cmd                            # 自动查找 inputs\*.ipsw 并解密解包"
    Write-Host "  .\unpack-ipsw.cmd C:\路径\iOS26.ipsw         # 支持直接拖放 .ipsw 到图标上或指定路径"
    Write-Host "  .\unpack-ipsw.cmd -MakeApfs [-DryRun]        # 同时调用 mkapfs.py 组装 root-pkr110.apfs"
    exit 0
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $RepoRoot "out\ipsw-unpacked"
}

$UseLocalCacheOnly = $false
if ([string]::IsNullOrWhiteSpace($Ipsw)) {
    $found = Get-ChildItem -Path (Join-Path $RepoRoot "inputs") -Filter "*.ipsw" -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($found) {
        $Ipsw = $found.FullName
    } elseif ($DryRun) {
        $Ipsw = Join-Path $RepoRoot "inputs\iOS26.ipsw"
    } elseif (-not $Force) {
        $prevEap = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        $wslCheck = (& wsl.exe -u root -- bash -lc "D=`\"`$HOME/pkr110-oneclick/ipsw-unpacked`\"; if [ -s `\"`$D/dmgs/os.dmg`\" ] && [ -s `\"`$D/dmgs/systemos.dmg`\" ] && [ -s `\"`$D/dmgs/appos.dmg`\" ] && [ -f `\"`$D/BuildManifest.plist`\" ]; then echo CACHE_OK; elif [ -f `\"`$D/.done-rootfs`\" ] && [ -f `\"`$D/.done-cryptex_os`\" ] && [ -f `\"`$D/.done-cryptex_app`\" ]; then echo CACHE_OK; fi" 2>$null | Out-String).Trim()
        $ErrorActionPreference = $prevEap
        if ($wslCheck -match "CACHE_OK" -or (Test-Path (Join-Path $OutDir "UNPACK_LOCATION.txt"))) {
            Write-Host "[沿用] 未指定新 .ipsw，检测到本地已有解密解包缓存，直接沿用。" -ForegroundColor Cyan
            $UseLocalCacheOnly = $true
        } else {
            Write-Host "[错误] 在 inputs\ 中未找到任何 .ipsw 文件，且本地无已解包缓存。" -ForegroundColor Red
            Write-Host "[排查] 请将合法获取的 iOS 26.6.2 (23G90) .ipsw 放入 inputs\，或直接拖放到 unpack-ipsw.cmd 上。"
            exit 2
        }
    } else {
        Write-Host "[错误] 在 inputs\ 中未找到任何 .ipsw 文件（已启用 -Force，不能沿用缓存）。" -ForegroundColor Red
        exit 2
    }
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

$wslScript = Convert-ToWslPath (Join-Path $RepoRoot "scripts\wsl\unpack_ipsw_pkr110.sh")
$wslOut    = Convert-ToWslPath $OutDir
$ipswArg   = ""
if (-not $UseLocalCacheOnly -and -not [string]::IsNullOrWhiteSpace($Ipsw)) {
    $wslIpsw = Convert-ToWslPath $Ipsw
    $ipswArg = "--ipsw '$wslIpsw' "
}
$extraArgs = ""
if ($MakeApfs)   { $extraArgs += " --make-apfs" }
if ($UnpackTree) { $extraArgs += " --unpack-tree" }
if ($Force)      { $extraArgs += " --force" }
if ($DryRun)     { $extraArgs += " --dry-run" }

Write-Host "=== hakios-pkr110-ios26 IPSW 解密解包工具 ==="
Write-Host "IPSW 文件 : $(if ($UseLocalCacheOnly) { '（沿用本地缓存）' } else { $Ipsw })"
Write-Host "输出目录  : $OutDir"

$rc = Invoke-Wsl "export PYTHONUNBUFFERED=1; sed -i 's/\x0d$//' '$wslScript' '$($wslScript -replace 'unpack_ipsw_pkr110\.sh$','fast_aea_decrypt.py')' '$($wslScript -replace 'unpack_ipsw_pkr110\.sh$','mkapfs.py')' 2>/dev/null || true; chmod +x '$wslScript' '$($wslScript -replace 'unpack_ipsw_pkr110\.sh$','fast_aea_decrypt.py')' 2>/dev/null || true; bash '$wslScript' $ipswArg--out '$wslOut'$extraArgs"
if ($rc -ne 0) {
    Write-Host "[错误] IPSW 解密/解包失败（退出码 $rc）。" -ForegroundColor Red
    Write-Host "[排查] 1) 请确认 WSL 中 7z 版本 ≥23（支持 APFS）；"
    Write-Host "       2) 若 .aea 解密报错，请检查是否可访问 wkms-public.apple.com；"
    Write-Host "       3) 详情见 Documentation\PKR110-iOS26-Guide.pdf 第 4.4 节。"
    exit $rc
}
exit 0
