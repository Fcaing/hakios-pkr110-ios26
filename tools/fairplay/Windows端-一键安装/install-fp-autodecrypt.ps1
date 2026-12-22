<#
.SYNOPSIS
    PKR110 一键安装 App Store 自动解密（读取 Mac 提取文件夹内的 <selector>.cred，推送并导入到手机）。

.DESCRIPTION
    只写 /private/var 上的状态，不动系统卷、/annibale、/private/preboot 和内核：
      1) /private/var/hakios_sapd/anisette_url.txt               <- pkr_store_ctl anisette local
      2) /private/var/hakios/fairplay/<user>_<key>.cred          <- redwood_fpdec --import
      3) /private/var/containers/Bundle/Application/.rw_fpdec_armed <- watcher 自动生成并扫描
    前置：手机已启动进 iOS，hotd 在 USB 数据口可达（hot.py 自动探测 COM 口）。

.EXAMPLE
    .\install-fp-autodecrypt.ps1 -InputPath "C:\Users\me\Desktop\PKR110自动解密-01234567_00000001-20261222-224000"
    .\install-fp-autodecrypt.ps1 -InputPath "C:\Users\me\Desktop\PKR110自动解密-...\01234567_00000001.cred" -Port COM5
#>
param(
    [string]$InputPath = "",
    [string]$Port = "",
    [string]$Selector = ""
)

$ErrorActionPreference = "Stop"
try { [Console]::OutputEncoding = [Text.Encoding]::UTF8 } catch {}

function Resolve-HotPy {
    $cands = @(
        (Join-Path $PSScriptRoot "tools\hot.py"),
        (Join-Path $PSScriptRoot "..\..\..\scripts\windows\hot.py")
    )
    foreach ($c in $cands) {
        if ($c -and (Test-Path -LiteralPath $c)) { return $c }
    }
    throw "找不到 tools\hot.py（请确认整个「Windows端-一键安装」文件夹完整解压）"
}

$HotPy = Resolve-HotPy

$PyExe = $null
foreach ($cand in @("python", "py")) {
    if (Get-Command $cand -ErrorAction SilentlyContinue) { $PyExe = $cand; break }
}
if (-not $PyExe) { throw "找不到 python，请先安装 Python 3（安装时勾选 Add to PATH）" }
$PyPrefix = @()
if ($PyExe -eq "py") { $PyPrefix = @("-3") }

function Invoke-Phone {
    param([string[]]$PhoneArgs)
    $all = @()
    if ($Port -ne "") { $all += @("--port", $Port) }
    $all += $PhoneArgs
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $out = & $PyExe @PyPrefix $HotPy @all 2>&1 | Out-String
        return $out
    } finally {
        $ErrorActionPreference = $prevEap
    }
}

function Get-Sha256Hex([string]$path) {
    $sha = [Security.Cryptography.SHA256]::Create()
    $fs = [IO.File]::OpenRead($path)
    try { $hashBytes = $sha.ComputeHash($fs) }
    finally { $fs.Close(); $sha.Dispose() }
    return ([BitConverter]::ToString($hashBytes) -replace '-', '').ToLowerInvariant()
}

function Normalize-InputPath([string]$s) {
    if ($null -eq $s) { return "" }
    $s = $s.Trim()
    if ($s.Length -ge 2 -and $s.StartsWith('"') -and $s.EndsWith('"')) {
        $s = $s.Substring(1, $s.Length - 2).Trim()
    }
    return $s
}

function Find-CredFile([string]$path) {
    $item = Get-Item -LiteralPath $path -ErrorAction SilentlyContinue
    if ($null -eq $item) { return $null }
    if (-not $item.PSIsContainer) {
        if ($item.Name -like "*.cred") { return $item }
        return $null
    }
    $creds = @(Get-ChildItem -LiteralPath $item.FullName -File -Filter "*.cred" -ErrorAction SilentlyContinue)
    if ($creds.Count -eq 0) {
        $creds = @(Get-ChildItem -LiteralPath $item.FullName -Recurse -File -Filter "*.cred" -ErrorAction SilentlyContinue)
    }
    if ($creds.Count -eq 0) { return $null }
    return ($creds | Sort-Object LastWriteTime -Descending | Select-Object -First 1)
}

function Get-SelectorFromManifest([string]$dir, [System.IO.FileInfo]$credFile) {
    $dirs = @()
    if ($credFile) { $dirs += $credFile.Directory.FullName }
    if ($dir) { $dirs += $dir }
    foreach ($d in ($dirs | Select-Object -Unique)) {
        $mp = Join-Path $d "manifest.json"
        if (Test-Path -LiteralPath $mp) {
            try {
                $m = Get-Content -LiteralPath $mp -Raw -Encoding UTF8 | ConvertFrom-Json
                if ($m.selector) { return [string]$m.selector }
            } catch {}
        }
    }
    return ""
}

Write-Host "=============================================================="
Write-Host " PKR110 一键安装 App Store 自动解密"
Write-Host "=============================================================="
Write-Host "hot.py  : $HotPy"

# ---------- 查找 Mac 提取出来的 cred ----------
$resolved = Normalize-InputPath $InputPath
$credFile = $null
$inputDir = ""

if ($resolved -ne "") {
    if (-not (Test-Path -LiteralPath $resolved)) { throw "路径不存在：$resolved" }
    $credFile = Find-CredFile $resolved
    if (-not $credFile) { throw "在 $resolved 中没有找到 *.cred（应使用 Mac 一键提取生成的「PKR110自动解密-...」文件夹）" }
    $inputDir = $credFile.Directory.FullName
} else {
    # 1) 本工具目录里有没有 cred
    $credFile = Find-CredFile $PSScriptRoot
    if ($credFile) { $inputDir = $credFile.Directory.FullName }
}

if (-not $credFile) {
    # 2) 桌面上的 Mac 提取目录：PKR110自动解密-*
    $desktop = [Environment]::GetFolderPath("Desktop")
    $deskDirs = @(Get-ChildItem -Path (Join-Path $desktop "PKR110自动解密-*") -Directory -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending)
    foreach ($d in $deskDirs) {
        $credFile = Find-CredFile $d.FullName
        if ($credFile) { $inputDir = $credFile.Directory.FullName; break }
    }
}

if (-not $credFile) {
    Write-Host ""
    Write-Host "没有自动找到凭证文件。请把 Mac 桌面上的「PKR110自动解密-...」文件夹"
    Write-Host "（或其中的 *.cred 文件）拖到本窗口，然后按回车："
    $pasted = Normalize-InputPath (Read-Host "路径")
    if ($pasted -eq "") { throw "未提供路径" }
    if (-not (Test-Path -LiteralPath $pasted)) { throw "路径不存在：$pasted" }
    $credFile = Find-CredFile $pasted
    if (-not $credFile) { throw "在 $pasted 中没有找到 *.cred" }
    $inputDir = $credFile.Directory.FullName
}

# ---------- 解析 selector 并校验 cred ----------
if ($Selector -ne "") {
    $Selector = $Selector.Trim().ToLowerInvariant()
} else {
    if ($credFile.Name -match '^([0-9a-fA-F]{8})[_-]([0-9a-fA-F]{8})\.cred$') {
        $Selector = (($Matches[1] + ":" + $Matches[2]).ToLowerInvariant())
    } else {
        $fromManifest = Get-SelectorFromManifest $inputDir $credFile
        if ($fromManifest -ne "") { $Selector = $fromManifest.Trim().ToLowerInvariant() }
    }
}
if ($Selector -notmatch '^[0-9a-f]{8}:[0-9a-f]{8}$') {
    throw "无法确定 selector（期望 8位hex:8位hex，文件名应形如 01234567_00000001.cred）。可用 -Selector xxxxxxxx:xxxxxxxx 指定。"
}

$credBytes = [IO.File]::ReadAllBytes($credFile.FullName)
if ($credBytes.Length -ne 16) { throw "cred 文件必须是 16 字节，实际 $($credBytes.Length) 字节：$($credFile.FullName)" }
$credSha8 = (Get-Sha256Hex $credFile.FullName).Substring(0, 8)

Write-Host "凭证文件: $($credFile.FullName)"
Write-Host "Selector: $Selector  (cred sha256 前8位: $credSha8)"
Write-Host ""

# ---------- 1) 可达性 ----------
$p = Invoke-Phone @("ping")
Write-Host "[1/6] ping: $($p.Trim())"
if ($p -notmatch "status=0") {
    throw "手机不可达。请确认：手机已启动进 iOS；USB 数据线插在 hotd 数据口；驱动正常。也可用参数指定串口：-Port COM5"
}

# ---------- 2) 预检 ----------
$d0 = Invoke-Phone @("run", "/annibale/bin/pkr_store_ctl", "doctor")
Write-Host "[2/6] doctor (before):"
Write-Host $d0

# ---------- 3) anisette relay ----------
$r = Invoke-Phone @("run", "/annibale/bin/pkr_store_ctl", "anisette", "local")
Write-Host "[3/6] anisette local: $($r.Trim())"
if ($r -notmatch "ANISETTE_RELAY_SET=http://127\.0\.0\.1:6969") {
    throw "pkr_store_ctl anisette local 失败（未看到 ANISETTE_RELAY_SET=http://127.0.0.1:6969）"
}

# ---------- 4) 推送 cred ----------
$tmp = Join-Path $env:TEMP ("fp_cred_" + [guid]::NewGuid().ToString("N") + ".bin")
[IO.File]::WriteAllBytes($tmp, $credBytes)
try {
    $pu = Invoke-Phone @("push", $tmp, "/private/var/tmp/fp_cred.bin", "--mode", "0600")
    Write-Host "[4/6] push cred: $($pu.Trim())"
    if ($pu -notmatch "status=0") { throw "推送 cred 失败" }
} finally {
    Remove-Item -Force -LiteralPath $tmp -ErrorAction SilentlyContinue
}

# ---------- 5) 导入凭证目录 ----------
$imp = Invoke-Phone @("run", "/annibale/bin/redwood_fpdec", "--import", "/private/var/tmp/fp_cred.bin",
                      "--dir", "/private/var/hakios/fairplay", "--selector", $Selector, "--json")
Write-Host "[5/6] redwood_fpdec --import:"
Write-Host $imp
if ($imp -notmatch '"status"\s*:\s*"ok"') { throw "credential 导入失败" }

# 覆盖手机临时明文（全零）
$zero = Join-Path $env:TEMP ("fp_zero_" + [guid]::NewGuid().ToString("N") + ".bin")
[IO.File]::WriteAllBytes($zero, (New-Object byte[] 16))
try { $null = Invoke-Phone @("push", $zero, "/private/var/tmp/fp_cred.bin", "--mode", "0600") }
finally { Remove-Item -Force -LiteralPath $zero -ErrorAction SilentlyContinue }

# ---------- 6) 等待 watcher 扫描并校验 ----------
$d1 = ""
$ok = $false
for ($i = 1; $i -le 3; $i++) {
    Start-Sleep -Seconds 3
    $d1 = Invoke-Phone @("run", "/annibale/bin/pkr_store_ctl", "doctor")
    $hasDoctorPass = ($d1 -match "PKR_STORE_DOCTOR_PASS")
    $hasSelector = ($d1 -match [regex]::Escape('"' + $Selector + '"'))
    if ($hasDoctorPass -and $hasSelector) { $ok = $true; break }
}

if ($i -eq 1) {
    Write-Host "[6/6] fp-status:"
    $fs = Invoke-Phone @("run", "/annibale/bin/pkr_store_ctl", "fp-status")
    Write-Host $fs
}
Write-Host "doctor (after):"
Write-Host $d1

if ($ok) {
    Write-Host ""
    Write-Host "AUTO_DECRYPT_OK selector=$Selector"
    Write-Host "现在可直接打开 App Store 下载应用；装完即可打开，无需再手动解密。"
    exit 0
} else {
    Write-Host ""
    Write-Host "AUTO_DECRYPT_INCOMPLETE - 凭证已导入，但 doctor 尚未确认 PKR_STORE_DOCTOR_PASS 且包含 selector $Selector。"
    Write-Host "可等 5-10 秒后再运行一次本工具，或把上面的 doctor 输出发回来排查。"
    exit 1
}