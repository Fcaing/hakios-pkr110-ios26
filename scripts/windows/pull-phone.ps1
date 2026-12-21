param(
    [string]$OutDir = "",
    [string]$Serial = "",
    [switch]$DryRun,
    [switch]$AutoDownloadPlatformTools,
    [switch]$SkipFirmware,
    [switch]$Help
)

$ErrorActionPreference = "Stop"

if ($Help) {
    Write-Host "OnePlus Ace 5 Pro (pkr110) Read-Only Root-ADB Firmware / DTB Pull Tool"
    Write-Host ""
    Write-Host "Usage:"
    Write-Host "  .\pull-phone.cmd                          # Read-only pull to inputs\phone-pull\ + inputs\pkr110.fdt"
    Write-Host "  .\pull-phone.cmd -DryRun                  # Preview exact read-only commands"
    Write-Host "  .\pull-phone.cmd -AutoDownloadPlatformTools"
    Write-Host ""
    Write-Host "Safety Guarantee:"
    Write-Host "  - 100% READ-ONLY. Never writes to any partition on your phone."
    Write-Host "  - Extracted files belong to OnePlus/Qualcomm/your device; NEVER publish them."
    exit 0
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$InputsDir = Join-Path $RepoRoot "inputs"
$ToolsPt   = Join-Path $RepoRoot "tools\platform-tools"
if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $InputsDir "phone-pull"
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

$Adb = Find-Tool "adb"
if (-not $Adb) {
    if ($DryRun) {
        $Adb = "<adb.exe>"
        Write-Host "[INFO] adb.exe not found locally (DryRun continues with placeholder)." -ForegroundColor Yellow
    } else {
        $doDl = $AutoDownloadPlatformTools.IsPresent
        if (-not $doDl) {
            $ans = Read-Host "adb.exe not found. Download official Google platform-tools into tools\platform-tools? (Y/N)"
            $doDl = ($ans -match '^[Yy]')
        }
        if (-not $doDl) {
            Write-Host "[ERROR] adb.exe is required. Install Android platform-tools or pass -AutoDownloadPlatformTools." -ForegroundColor Red
            exit 2
        }
        New-Item -ItemType Directory -Force -Path $ToolsPt | Out-Null
        $zip = Join-Path $RepoRoot "tools\platform-tools-latest-windows.zip"
        Invoke-WebRequest -Uri "https://dl.google.com/android/repository/platform-tools-latest-windows.zip" -OutFile $zip
        Expand-Archive -Path $zip -DestinationPath (Join-Path $RepoRoot "tools") -Force
        Remove-Item -Force $zip
        $Adb = Find-Tool "adb"
    }
}

$SelArgs = @()
if (-not [string]::IsNullOrWhiteSpace($Serial)) { $SelArgs = @("-s", $Serial) }

Write-Host "=== hakios-pkr110-ios26 Read-Only Phone Pull ==="
Write-Host "Adb    : $Adb"
Write-Host "OutDir : $OutDir"
Write-Host "SAFETY : 100% READ-ONLY. Nothing is written to phone partitions." -ForegroundColor Cyan

if ($DryRun) {
    Write-Host ""
    Write-Host "=== DRY RUN (no commands sent to phone) ===" -ForegroundColor Yellow
    Write-Host "  $Adb $($SelArgs -join ' ') get-state"
    Write-Host "  $Adb $($SelArgs -join ' ') shell getprop ro.product.device"
    Write-Host "  $Adb $($SelArgs -join ' ') shell su -c 'id -u'"
    Write-Host "  # Pull live device tree: /sys/firmware/fdt -> inputs\pkr110.fdt"
    Write-Host "  # Pull active-slot partitions (read-only): boot_<slot>, uefi_<slot>, xbl_<slot>"
    if (-not $SkipFirmware) {
        Write-Host "  # Pull firmware dirs (read-only tar stream):"
        Write-Host "  #   /vendor/firmware_mnt/image, /vendor/firmware, /odm/firmware,"
        Write-Host "  #   /vendor/bt_firmware/image, /vendor/modem_firmware/image,"
        Write-Host "  #   /odm/etc/sensors/config, /mnt/vendor/persist/wlan, /odm/etc/acdbdata"
    }
    Write-Host "  # Optional: extract UEFI DXE drivers using scripts\windows\extract-uefi-drivers.py"
    exit 0
}

$state = (& $Adb @SelArgs get-state 2>&1 | Out-String).Trim()
if ($state -ne "device") {
    throw "No Android device online via adb (state='$state'). Enable USB debugging in Android first."
}
$uid = (& $Adb @SelArgs shell "su -c 'id -u'" 2>&1 | Out-String).Trim()
if ($uid -ne "0") {
    throw "Root ADB not granted (su id -u returned '$uid'). Grant Shell root in Magisk/KernelSU/APatch."
}

$dev = (& $Adb @SelArgs shell "getprop ro.product.device" 2>&1 | Out-String).Trim()
$slot = (& $Adb @SelArgs shell "getprop ro.boot.slot_suffix" 2>&1 | Out-String).Trim()
if ($slot -notin @("_a", "_b")) { throw "Unexpected active slot suffix: '$slot'" }
Write-Host "Device : $dev (active slot: $slot)"

New-Item -ItemType Directory -Force -Path $InputsDir | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $OutDir "partitions") | Out-Null

function Pull-RootFile([string]$RemoteExpr, [string]$DestPath) {
    $tmp = "/data/local/tmp/pkr110_pull_tmp.bin"
    & $Adb @SelArgs shell "su -c '$RemoteExpr > $tmp && chmod 644 $tmp'" | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "Remote read failed: $RemoteExpr" }
    & $Adb @SelArgs pull $tmp $DestPath | Out-Host
    $rc = $LASTEXITCODE
    & $Adb @SelArgs shell "rm -f $tmp" | Out-Null
    if ($rc -ne 0) { throw "adb pull failed: $DestPath" }
}

Write-Host "=== Pulling /sys/firmware/fdt -> inputs\pkr110.fdt ==="
Pull-RootFile "cat /sys/firmware/fdt" (Join-Path $InputsDir "pkr110.fdt")

Write-Host "=== Pulling active-slot partitions (read-only) ==="
foreach ($base in @("boot", "uefi", "xbl")) {
    $part = "$base$slot"
    $exists = (& $Adb @SelArgs shell "su -c 'test -e /dev/block/by-name/$part && echo OK || echo NO'" | Out-String).Trim()
    if ($exists -eq "OK") {
        Write-Host "  Dumping $part..."
        Pull-RootFile "cat /dev/block/by-name/$part" (Join-Path $OutDir "partitions\$part.img")
    } else {
        Write-Host "  [SKIP] /dev/block/by-name/$part not found"
    }
}

if (-not $SkipFirmware) {
    $fwDirs = @(
        "/vendor/firmware_mnt/image",
        "/vendor/firmware",
        "/odm/firmware",
        "/vendor/bt_firmware/image",
        "/vendor/modem_firmware/image",
        "/odm/etc/sensors/config",
        "/mnt/vendor/persist/wlan",
        "/odm/etc/acdbdata"
    )
    Write-Host "=== Pulling firmware directories (read-only tar) ==="
    foreach ($d in $fwDirs) {
        $rel = $d.TrimStart("/")
        $exists = (& $Adb @SelArgs shell "su -c 'test -d $d && echo OK || echo NO'" | Out-String).Trim()
        if ($exists -ne "OK") {
            Write-Host "  [SKIP] $d"
            continue
        }
        $tag = ($rel -replace '/', '_') + ".tar"
        $destTar = Join-Path $OutDir $tag
        Write-Host "  Archiving $d -> $tag"
        Pull-RootFile "tar -cf - -C / $rel" $destTar
    }
}

"device=$dev`nslot=$slot`npulled=$(Get-Date -Format o)" | Set-Content -Path (Join-Path $OutDir "SOURCE.txt") -Encoding ASCII
Write-Host "[OK] Read-only pull completed: $OutDir" -ForegroundColor Green
Write-Host "REMINDER: Do NOT commit or share inputs\phone-pull\ or inputs\pkr110.fdt!" -ForegroundColor Yellow
exit 0
