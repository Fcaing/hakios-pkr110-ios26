param(
    [string]$Distro = "Ubuntu-24.04",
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
    public static string Decode(byte[] raw, int count) {
        if (raw == null || count <= 0) return "";
        int off = 0;
        if (count >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) return Encoding.Unicode.GetString(raw, 2, count - 2).Replace("\0", "").TrimEnd('\r');
        if (count >= 2 && raw[0] == 0xFE && raw[1] == 0xFF) return Encoding.BigEndianUnicode.GetString(raw, 2, count - 2).Replace("\0", "").TrimEnd('\r');
        if (count >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) off = 3;
        int len = count - off; if (len <= 0) return "";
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
    private static void Pump(Stream s, Action<string> emit) {
        byte[] buf = new byte[4096]; MemoryStream ms = new MemoryStream(256); bool skip0 = false; int n;
        while ((n = s.Read(buf, 0, buf.Length)) > 0) {
            for (int i = 0; i < n; i++) {
                byte b = buf[i];
                if (skip0) { skip0 = false; if (b == 0) continue; }
                if (b == 0x0A) { emit(Decode(ms.ToArray(), (int)ms.Length)); ms.SetLength(0); skip0 = true; }
                else ms.WriteByte(b);
            }
        }
        if (ms.Length > 0) emit(Decode(ms.ToArray(), (int)ms.Length));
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

function Get-WslFeatureState([string]$FeatureName) {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $r = Invoke-NativeSmart "dism.exe" @("/online", "/Get-FeatureInfo", "/FeatureName:$FeatureName", "/English")
        $text = $r.Output
        if ($text -match 'State\s*:\s*([A-Za-z ]+)') {
            return $Matches[1].Trim()
        }
        return "Unknown"
    } catch {
        return "Error"
    } finally {
        $ErrorActionPreference = $prev
    }
}

function Get-WslDistroList {
    $result = @()
    $wslCmd = Get-Command wsl.exe -ErrorAction SilentlyContinue
    if (-not $wslCmd) { return $result }
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $r = Invoke-NativeSmart "wsl.exe" @("-l", "-v")
        $raw = $r.Output -split "`n"
    } catch {
        return $result
    } finally {
        $ErrorActionPreference = $prev
    }
    foreach ($obj in @($raw)) {
        $line = ("$obj" -replace "`0", "").Trim()
        if ([string]::IsNullOrWhiteSpace($line)) { continue }
        if ($line -match '^NAME\s+STATE\s+VERSION') { continue }
        if ($line -match 'no installed distributions|没有已安装的分发|WSL_E_NO_INSTALLED') { continue }
        $isDefault = $false
        if ($line.StartsWith("*")) {
            $isDefault = $true
            $line = $line.Substring(1).Trim()
        }
        if ($line -match '^(\S+)\s+(\S+)\s+(\d+)$') {
            $name = $Matches[1].Trim()
            $state = $Matches[2].Trim()
            $ver = [int]$Matches[3]
            if ($name -match '^(docker-desktop|rancher-desktop)') { continue }
            $result += [PSCustomObject]@{
                Name      = $name
                State     = $state
                Version   = $ver
                IsDefault = $isDefault
            }
        }
    }
    return $result
}

function Test-WslBashReady([string]$TargetDistro = "") {
    $argsList = @()
    if (-not [string]::IsNullOrWhiteSpace($TargetDistro)) {
        $argsList += @("-d", $TargetDistro)
    }
    $argsList += @("-u", "root", "--", "bash", "-lc", "echo WSL_READY")
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $r = Invoke-NativeSmart "wsl.exe" $argsList
        return @{ Code = $r.ExitCode; Text = $r.Output.Trim(); Ready = ($r.ExitCode -eq 0 -and $r.Output -match 'WSL_READY') }
    } catch {
        return @{ Code = -1; Text = $_.Exception.Message; Ready = $false }
    } finally {
        $ErrorActionPreference = $prev
    }
}

Write-Host "=== hakios-pkr110-ios26 WSL2 自动检测与安装工具 ===" -ForegroundColor Cyan
Write-Host "目标发行版 : $Distro"

$wslExe = Get-Command wsl.exe -ErrorAction SilentlyContinue
$featWsl = Get-WslFeatureState "Microsoft-Windows-Subsystem-Linux"
$featVmp = Get-WslFeatureState "VirtualMachinePlatform"
$distros = @(Get-WslDistroList)
$preferred = $null
if ($distros.Count -gt 0) {
    $preferred = $distros | Where-Object { $_.Name -eq $Distro } | Select-Object -First 1
    if (-not $preferred) {
        $preferred = $distros | Where-Object { $_.Name -match '^Ubuntu' } | Select-Object -First 1
    }
    if (-not $preferred) {
        $preferred = $distros | Where-Object { $_.IsDefault } | Select-Object -First 1
    }
    if (-not $preferred) {
        $preferred = $distros[0]
    }
}

Write-Host ("wsl.exe    : {0}" -f $(if ($wslExe) { $wslExe.Source } else { "缺失" }))
Write-Host ("WSL 功能   : {0}" -f $featWsl)
Write-Host ("虚拟化平台 : {0}" -f $featVmp)
if ($distros.Count -eq 0) {
    Write-Host "已安装发行 : 无（排除 docker-desktop/rancher-desktop 后为空）"
} else {
    foreach ($d in $distros) {
        $mark = if ($d.IsDefault) { "*" } else { " " }
        Write-Host ("已安装发行 : [{0}] {1} (VERSION={2}, STATE={3})" -f $mark, $d.Name, $d.Version, $d.State)
    }
}

if ($CheckOnly -or $DryRun) {
    Write-Host ""
    if ($DryRun) {
        Write-Host "=== 干跑预览模式（不会修改任何 Windows 功能或安装发行版） ===" -ForegroundColor Yellow
        if ($featWsl -eq "Disabled") { Write-Host "  # 将执行: dism /online /Enable-Feature /FeatureName:Microsoft-Windows-Subsystem-Linux /All /NoRestart" }
        if ($featVmp -eq "Disabled") { Write-Host "  # 将执行: dism /online /Enable-Feature /FeatureName:VirtualMachinePlatform /All /NoRestart" }
        Write-Host "  # 将执行: wsl --set-default-version 2"
        if ($preferred) {
            if ($preferred.Version -lt 2) { Write-Host "  # 将执行: wsl --set-version $($preferred.Name) 2" }
            if (-not $preferred.IsDefault) { Write-Host "  # 将执行: wsl --set-default $($preferred.Name)" }
        } else {
            Write-Host "  # 将执行: wsl --install -d $Distro --no-launch（失败回退 --web-download）"
        }
        Write-Host "  # 将执行: wsl -u root -- bash -lc 'echo WSL_READY'"
    }
    if ($preferred -and $preferred.Version -ge 2) {
        $probe = Test-WslBashReady $preferred.Name
        if ($probe.Ready) {
            Write-Host ("[WSL_READY_OK] 默认目标 {0} (VERSION={1}) 可正常启动。" -f $preferred.Name, $preferred.Version) -ForegroundColor Green
        } else {
            Write-Host ("[提示] 发行版 {0} 已安装但启动检查失败（退出码 {1}）: {2}" -f $preferred.Name, $probe.Code, $probe.Text) -ForegroundColor Yellow
        }
    }
    exit 0
}

if (-not (Test-IsAdmin)) {
    Write-Host "[错误] 安装/启用 WSL2 需要管理员权限！" -ForegroundColor Red
    Write-Host "[排查] 请在弹出的 UAC 提权窗口中点击「是」，或右键以管理员身份运行本脚本。" -ForegroundColor Yellow
    exit 5
}

$rebootPending = $false
foreach ($featName in @("Microsoft-Windows-Subsystem-Linux", "VirtualMachinePlatform")) {
    $st = Get-WslFeatureState $featName
    if ($st -match 'EnablePending') {
        Write-Host "[提示] Windows 可选功能 $featName 已处于等待重启生效状态。" -ForegroundColor Yellow
        $rebootPending = $true
        continue
    }
    if ($st -eq "Disabled") {
        Write-Host "=== 正在启用 Windows 可选功能: $featName ===" -ForegroundColor Cyan
        $dr = Invoke-NativeSmart "dism.exe" @("/online", "/Enable-Feature", "/FeatureName:$featName", "/All", "/NoRestart") -Stream
        $dRc = $dr.ExitCode
        if ($dRc -eq 3010) {
            $rebootPending = $true
        } elseif ($dRc -ne 0) {
            Write-Host "[警告] 启用 $featName 返回退出码 $dRc，继续尝试后续步骤..." -ForegroundColor Yellow
        }
    } else {
        Write-Host "[正常] Windows 可选功能 $featName 状态: $st" -ForegroundColor Green
    }
}

Write-Host "=== 正在设置 WSL 默认版本为 2 ===" -ForegroundColor Cyan
$rV = Invoke-NativeSmart "wsl.exe" @("--set-default-version", "2") -Stream
if ($rV.ExitCode -ne 0) {
    Write-Host "[提示] --set-default-version 2 失败，尝试执行 wsl --update 后重试..." -ForegroundColor Yellow
    [void](Invoke-NativeSmart "wsl.exe" @("--update") -Stream)
    [void](Invoke-NativeSmart "wsl.exe" @("--set-default-version", "2") -Stream)
}

if ($preferred) {
    Write-Host ("=== 检测到已有 Linux 发行版: {0} (VERSION={1}) ===" -f $preferred.Name, $preferred.Version) -ForegroundColor Cyan
    if ($preferred.Version -lt 2) {
        Write-Host ("正在将 {0} 从 WSL1 升级为 WSL2..." -f $preferred.Name) -ForegroundColor Cyan
        $rUp = Invoke-NativeSmart "wsl.exe" @("--set-version", $preferred.Name, "2") -Stream
        if ($rUp.ExitCode -ne 0) {
            Write-Host ("[警告] wsl --set-version {0} 2 返回退出码 {1}" -f $preferred.Name, $rUp.ExitCode) -ForegroundColor Yellow
        }
    }
    if (-not $preferred.IsDefault) {
        Write-Host ("正在将默认发行版设为 {0} ..." -f $preferred.Name) -ForegroundColor Cyan
        [void](Invoke-NativeSmart "wsl.exe" @("--set-default", $preferred.Name) -Stream)
    }
    $targetName = $preferred.Name
} else {
    Write-Host "=== 正在安装 WSL2 与 $Distro（首次下载可能耗时几分钟，请保持网络畅通） ===" -ForegroundColor Cyan
    $installAttempts = @(
        @("--install", "-d", $Distro, "--no-launch"),
        @("--install", "-d", $Distro, "--web-download", "--no-launch"),
        @("--install", "-d", $Distro, "--web-download")
    )
    $installed = $false
    foreach ($att in $installAttempts) {
        Write-Host ("  执行: wsl.exe " + ($att -join " ")) -ForegroundColor Cyan
        $rI = Invoke-NativeSmart "wsl.exe" $att -Stream
        $iRc = $rI.ExitCode
        $iText = $rI.Output
        if ($iRc -eq 3010 -or $iText -match 'restart|reboot|重新启动|3010') {
            $rebootPending = $true
        }
        if ($iRc -eq 0) {
            $installed = $true
            break
        }
        if ($iRc -eq 3010) {
            break
        }
        Write-Host "[提示] 本次尝试返回退出码 $iRc，准备切换备选参数重试..." -ForegroundColor Yellow
    }

    if (-not $installed -and -not $rebootPending) {
        Write-Host "[错误] 自动安装 $Distro 未成功。" -ForegroundColor Red
        Write-Host "[排查] 请确认网络可访问微软服务/Microsoft Store，或手动以管理员身份运行：wsl --install -d $Distro --web-download" -ForegroundColor Yellow
        exit 1
    }

    [void](Invoke-NativeSmart "wsl.exe" @("--set-default", $Distro) -Stream)
    $targetName = $Distro
}

Write-Host "=== 正在验证 WSL2 ($targetName) 启动状态 ===" -ForegroundColor Cyan
$finalProbe = Test-WslBashReady $targetName
if ($finalProbe.Ready) {
    Write-Host "[WSL_READY_OK] WSL2 ($targetName) 安装并验证成功！" -ForegroundColor Green
    exit 0
}

$needRebootMatch = ($finalProbe.Text -match '3010|0x80370102|0x800701bc|HCS_E_|restart|reboot|BIOS|重新启动|虚拟化')
if ($rebootPending -or $needRebootMatch) {
    Write-Host ""
    Write-Host "[WSL_REBOOT_REQUIRED] WSL2 组件/发行版已启用或安装，但当前系统尚需重启一次（或需在 BIOS 开启 CPU 虚拟化 VT-x/AMD-V）。" -ForegroundColor Yellow
    Write-Host "  1. 请先重启电脑一次；" -ForegroundColor Yellow
    Write-Host "  2. 若重启后仍提示 0x80370102 / HCS_E_，请进 BIOS 开启虚拟化（Intel VT-x / AMD SVM）；" -ForegroundColor Yellow
    Write-Host "  3. 重启完成后重新打开 PKR110-iOS26-Tool.exe 并再次执行第 1 步即可继续安装 Ubuntu 编译依赖。" -ForegroundColor Yellow
    if (-not [string]::IsNullOrWhiteSpace($finalProbe.Text)) {
        Write-Host ("  详细输出: " + $finalProbe.Text)
    }
    exit 3010
}

Write-Host ("[错误] WSL2 ($targetName) 启动验证失败（退出码 $($finalProbe.Code)）：$($finalProbe.Text)") -ForegroundColor Red
exit 1
