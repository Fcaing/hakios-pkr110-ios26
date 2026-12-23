<#
.SYNOPSIS
    One-click boot script for OnePlus Ace 5 Pro (PKR110 / SM8750) running iOS 26 via xnuloader.

.DESCRIPTION
    Works both inside the local handoff workspace (..\out\rebuilt-20261130) and when placed
    in the same folder as downloaded GitHub Release (v0.30-run30) assets.
    Handles Android (adb) -> Fastboot -> k90loader-v6 -> xnuloader -> XNU iOS 26 (oem run).

.EXAMPLE
    .\boot-ios26.ps1
    .\boot-ios26.ps1 -ImageDir D:\pkr110-ios26 -Serial <DEVICE_SERIAL>
    .\boot-ios26.ps1 -FromRunningXnu
#>
param(
    [string]$ImageDir,

    [string]$Serial = "<DEVICE_SERIAL>",

    [string]$PlatformToolsDir,

    [switch]$FromRunningXnu
)

$ErrorActionPreference = "Stop"

function Resolve-Tool {
    param([string]$ToolName, [string]$ExplicitDir)
    if ($ExplicitDir) {
        $p = Join-Path $ExplicitDir $ToolName
        if (Test-Path -LiteralPath $p) { return $p }
        throw "Tool '$ToolName' not found in: $ExplicitDir"
    }
    $scriptDir = $PSScriptRoot
    $candidates = @(
        (Join-Path (Split-Path -Parent $scriptDir) "env\windows\platform-tools\$ToolName"),
        "<WORKSPACE_DIR>\env\windows\platform-tools\$ToolName",
        (Join-Path $scriptDir "platform-tools\$ToolName"),
        (Join-Path $scriptDir $ToolName)
    )
    foreach ($c in $candidates) {
        if (Test-Path -LiteralPath $c) { return $c }
    }
    $cmd = Get-Command $ToolName -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    return $null
}

function Resolve-ImageDir {
    param([string]$ExplicitDir)
    $scriptDir = $PSScriptRoot
    $candidates = @()
    if ($ExplicitDir) {
        $candidates += $ExplicitDir
    } else {
        $candidates += (Join-Path (Split-Path -Parent $scriptDir) "out\rebuilt-20261130")
        $candidates += $scriptDir
        $candidates += (Get-Location).Path
    }
    foreach ($dir in $candidates) {
        if ($dir -and
            (Test-Path -LiteralPath (Join-Path $dir "pkr110-boot-k90loader-v6.img")) -and
            (Test-Path -LiteralPath (Join-Path $dir "flashboot-k90-v026.apfs")) -and
            (Test-Path -LiteralPath (Join-Path $dir "handoff-pkr110-ios26-m4-audio.bin"))) {
            return (Resolve-Path -LiteralPath $dir).Path
        }
    }
    throw "Could not find required boot images (pkr110-boot-k90loader-v6.img, flashboot-k90-v026.apfs, handoff-pkr110-ios26-m4-audio.bin). Pass -ImageDir."
}

$fb = Resolve-Tool -ToolName "fastboot.exe" -ExplicitDir $PlatformToolsDir
if (-not $fb) { $fb = Resolve-Tool -ToolName "fastboot" -ExplicitDir $PlatformToolsDir }
if (-not $fb) { throw "fastboot.exe not found. Pass -PlatformToolsDir or add platform-tools to PATH." }

$adb = Resolve-Tool -ToolName "adb.exe" -ExplicitDir $PlatformToolsDir
if (-not $adb) { $adb = Resolve-Tool -ToolName "adb" -ExplicitDir $PlatformToolsDir }

$resolvedImgDir = Resolve-ImageDir -ExplicitDir $ImageDir
$bootImg = Join-Path $resolvedImgDir "pkr110-boot-k90loader-v6.img"
$flashbootImg = Join-Path $resolvedImgDir "flashboot-k90-v026.apfs"
$handoffBin = Join-Path $resolvedImgDir "handoff-pkr110-ios26-m4-audio.bin"

function Run-Exe {
    param([string]$Exe, [string[]]$ExeArgs)
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $out = & $Exe @ExeArgs 2>&1
        $code = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prev
    }
    $text = ($out | ForEach-Object { $_.ToString() }) -join "`n"
    return @{ Code = $code; Text = $text }
}

function Get-FastbootTargets {
    $r = Run-Exe $fb @("devices")
    $list = @()
    foreach ($line in ($r.Text -split "`r?`n")) {
        if ($line -match '^\s*(\S+)\s+fastboot') {
            $list += $Matches[1]
        }
    }
    return $list
}

function Get-AdbTargets {
    if (-not $adb) { return @() }
    $r = Run-Exe $adb @("devices")
    $list = @()
    foreach ($line in ($r.Text -split "`r?`n")) {
        if ($line -match '^\s*(\S+)\s+device\s*$') {
            $list += $Matches[1]
        }
    }
    return $list
}

Write-Host "Using images from: $resolvedImgDir"
$fbTargets = Get-FastbootTargets
$needBootLoader = $true

if ($fbTargets -contains "xnuloader") {
    $resVar = Run-Exe $fb @("-s", "xnuloader", "getvar", "result")
    if ($resVar.Text -match "running\s+0\s+0") {
        if (-not $FromRunningXnu) {
            Write-Host "iOS 26 is already running on xnuloader ($($resVar.Text.Trim())). Use -FromRunningXnu to cold-reset and reboot."
            exit 0
        }
        Write-Host "Cold-resetting running iOS via 'fastboot -s xnuloader reboot' ..."
        $null = Run-Exe $fb @("-s", "xnuloader", "reboot")
        Start-Sleep -Seconds 3
    } else {
        Write-Host "xnuloader already active and idle; skipping k90loader boot."
        $needBootLoader = $false
    }
}

if ($needBootLoader) {
    $fbTargets = Get-FastbootTargets
    $blSerial = $null
    if ($fbTargets -contains $Serial) {
        $blSerial = $Serial
    } else {
        $nonXnu = $fbTargets | Where-Object { $_ -ne "xnuloader" } | Select-Object -First 1
        if ($nonXnu) { $blSerial = $nonXnu }
    }

    if (-not $blSerial) {
        if (-not $adb) { throw "No fastboot device found and adb.exe is unavailable." }
        Write-Host "Waiting for Android adb device ($Serial)..."
        $adbTargets = Get-AdbTargets
        if ($adbTargets -contains $Serial) {
            $null = Run-Exe $adb @("-s", $Serial, "reboot", "bootloader")
        } else {
            $null = Run-Exe $adb @("wait-for-device")
            $adbTargets = Get-AdbTargets
            $adbTarget = if ($adbTargets -contains $Serial) { $Serial } else { $adbTargets | Select-Object -First 1 }
            if (-not $adbTarget) { throw "No adb device detected." }
            $null = Run-Exe $adb @("-s", $adbTarget, "reboot", "bootloader")
        }
        for ($i = 0; $i -lt 30; $i++) {
            Start-Sleep -Seconds 1
            $fbTargets = Get-FastbootTargets
            if ($fbTargets -contains $Serial) { $blSerial = $Serial; break }
            $nonXnu = $fbTargets | Where-Object { $_ -ne "xnuloader" } | Select-Object -First 1
            if ($nonXnu) { $blSerial = $nonXnu; break }
        }
        if (-not $blSerial) { throw "Timed out waiting for Android bootloader fastboot device." }
    }

    Write-Host "Booting $bootImg on fastboot device '$blSerial' ..."
    $bootRes = Run-Exe $fb @("-s", $blSerial, "boot", $bootImg)
    if ($bootRes.Code -ne 0) { throw "fastboot boot failed ($($bootRes.Code)):`n$($bootRes.Text)" }

    Write-Host "Waiting for xnuloader ..."
    $xnuUp = $false
    for ($i = 0; $i -lt 30; $i++) {
        Start-Sleep -Seconds 1
        if ((Get-FastbootTargets) -contains "xnuloader") { $xnuUp = $true; break }
    }
    if (-not $xnuUp) { throw "Timed out waiting for xnuloader fastboot interface." }
}

Write-Host "[1/4] fastboot -s xnuloader oem ramdisk"
$r1 = Run-Exe $fb @("-s", "xnuloader", "oem", "ramdisk")
if ($r1.Code -ne 0) { throw "oem ramdisk failed:`n$($r1.Text)" }

Write-Host "[2/4] fastboot -s xnuloader stage flashboot-k90-v026.apfs"
$r2 = Run-Exe $fb @("-s", "xnuloader", "stage", $flashbootImg)
if ($r2.Code -ne 0) { throw "stage flashboot failed:`n$($r2.Text)" }

Write-Host "[3/4] fastboot -s xnuloader stage handoff-pkr110-ios26-m4-audio.bin"
$r3 = Run-Exe $fb @("-s", "xnuloader", "stage", $handoffBin)
if ($r3.Code -ne 0) { throw "stage handoff failed:`n$($r3.Text)" }

Write-Host "[4/4] fastboot -s xnuloader oem run"
$r4 = Run-Exe $fb @("-s", "xnuloader", "oem", "run")
if ($r4.Code -ne 0) { throw "oem run failed:`n$($r4.Text)" }

Write-Host "Waiting 20s for iOS 26 boot ..."
Start-Sleep -Seconds 20
$ver = Run-Exe $fb @("-s", "xnuloader", "getvar", "result")
Write-Host $ver.Text.Trim()
if ($ver.Code -ne 0 -or $ver.Text -notmatch "running\s+0\s+0") {
    throw "Boot verification failed: expected 'running 0 0'."
}
Write-Host "SUCCESS: PKR110 iOS 26 is running!"
