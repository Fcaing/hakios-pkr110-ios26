param(
    [ValidateSet("ramboot", "flash-b", "switch-android")]
    [string]$Mode = "ramboot",
    [string]$Image = "",
    [string]$Serial = "",
    [switch]$FromAdb,
    [switch]$Force,
    [switch]$DryRun,
    [switch]$AutoDownloadPlatformTools,
    [switch]$Help
)

$ErrorActionPreference = "Stop"

if ($Help) {
    Write-Host "OnePlus Ace 5 Pro (pkr110) iOS 26 Safe RAM-Boot / boot_b Flash Tool"
    Write-Host ""
    Write-Host "Usage:"
    Write-Host "  .\ramboot.cmd [image.img]             # RAM-boot iOS 26 (boot_a and boot_b UNTOUCHED)"
    Write-Host "  .\flash-bootb.cmd [image.img]         # Flash ONLY boot_b and set active slot b"
    Write-Host "  .\switch-android.cmd                  # Switch active slot back to a (stock Android)"
    Write-Host ""
    Write-Host "Options:"
    Write-Host "  -Image <path>                 Boot image path (default: out\boot-ios-pkr110-stage58i.img)"
    Write-Host "  -Serial <id>                  Fastboot device serial (optional)"
    Write-Host "  -FromAdb                      Reboot from Android via 'adb reboot bootloader' first"
    Write-Host "  -Force                        Skip YES confirmation for flash-b"
    Write-Host "  -DryRun                       Validate and print exact commands without touching phone"
    Write-Host "  -AutoDownloadPlatformTools    Auto-download Google platform-tools if missing"
    exit 0
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$ToolsPt  = Join-Path $RepoRoot "tools\platform-tools"
$ExpectedBytes = 100663296L # 96 MiB

if ([string]::IsNullOrWhiteSpace($Image)) {
    $Image = Join-Path $RepoRoot "out\boot-ios-pkr110-stage58i.img"
}

function Find-Tool([string]$Name) {
    $cmd = Get-Command "$Name.exe" -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $cands = @(
        (Join-Path $ToolsPt "$Name.exe"),
        (Join-Path $env:LOCALAPPDATA "Android\Sdk\platform-tools\$Name.exe"),
        "C:\platform-tools\$Name.exe"
    )
    foreach ($c in $cands) {
        if ($c -and (Test-Path $c)) { return $c }
    }
    return $null
}

$Fastboot = Find-Tool "fastboot"
$Adb      = Find-Tool "adb"

if (-not $Fastboot) {
    if ($DryRun) {
        $Fastboot = "<fastboot.exe>"
        Write-Host "[INFO] fastboot.exe not found locally (DryRun continues with placeholder)." -ForegroundColor Yellow
    } else {
        $doDl = $AutoDownloadPlatformTools.IsPresent
        if (-not $doDl) {
            $ans = Read-Host "fastboot.exe not found. Download official Google platform-tools into tools\platform-tools? (Y/N)"
            $doDl = ($ans -match '^[Yy]')
        }
        if (-not $doDl) {
            Write-Host "[ERROR] fastboot.exe is required. Install Android platform-tools or re-run with -AutoDownloadPlatformTools." -ForegroundColor Red
            exit 2
        }
        New-Item -ItemType Directory -Force -Path $ToolsPt | Out-Null
        $zip = Join-Path $RepoRoot "tools\platform-tools-latest-windows.zip"
        Write-Host "=== Downloading Google platform-tools... ==="
        Invoke-WebRequest -Uri "https://dl.google.com/android/repository/platform-tools-latest-windows.zip" -OutFile $zip
        Expand-Archive -Path $zip -DestinationPath (Join-Path $RepoRoot "tools") -Force
        Remove-Item -Force $zip
        $Fastboot = Find-Tool "fastboot"
        $Adb = Find-Tool "adb"
        if (-not $Fastboot) {
            Write-Host "[ERROR] Download succeeded but fastboot.exe not found." -ForegroundColor Red
            exit 3
        }
    }
}

$SelArgs = @()
if (-not [string]::IsNullOrWhiteSpace($Serial)) {
    $SelArgs = @("-s", $Serial)
}

Write-Host "=== hakios-pkr110-ios26 Flash Tool ==="
Write-Host "Mode     : $Mode"
Write-Host "Fastboot : $Fastboot"
Write-Host "SAFETY   : boot_a (stock Android) is NEVER touched by this script." -ForegroundColor Cyan

if ($Mode -ne "switch-android") {
    if (-not (Test-Path $Image)) {
        Write-Host "[ERROR] Boot image not found: $Image" -ForegroundColor Red
        Write-Host "        Build it first with build.cmd (with inputs/) or pass -Image <path>."
        exit 4
    }
    $imgItem = Get-Item $Image
    $sha = (Get-FileHash -Algorithm SHA256 -Path $imgItem.FullName).Hash
    Write-Host "Image    : $($imgItem.FullName)"
    Write-Host "Size     : $($imgItem.Length) bytes"
    Write-Host "SHA256   : $sha"
    if ($imgItem.Length -ne $ExpectedBytes) {
        Write-Host "[ERROR] Expected 96 MiB ($ExpectedBytes bytes) AVB boot image, got $($imgItem.Length) bytes!" -ForegroundColor Red
        exit 5
    }
}

if ($DryRun) {
    Write-Host ""
    Write-Host "=== DRY RUN (no commands sent to phone) ===" -ForegroundColor Yellow
    if ($FromAdb) {
        Write-Host "  adb reboot bootloader"
    }
    switch ($Mode) {
        "ramboot" {
            Write-Host "  $Fastboot $($SelArgs -join ' ') boot `"$Image`""
            Write-Host "  # Wait 28s before polling USB CDC COM5 (hot.py ping)"
        }
        "flash-b" {
            Write-Host "  $Fastboot $($SelArgs -join ' ') flash boot_b `"$Image`""
            Write-Host "  $Fastboot $($SelArgs -join ' ') set_active b"
            Write-Host "  $Fastboot $($SelArgs -join ' ') reboot"
        }
        "switch-android" {
            Write-Host "  $Fastboot $($SelArgs -join ' ') set_active a"
            Write-Host "  $Fastboot $($SelArgs -join ' ') reboot"
        }
    }
    exit 0
}

if ($FromAdb -and $Adb) {
    Write-Host "=== Rebooting from Android to bootloader via adb ==="
    & $Adb reboot bootloader
    Start-Sleep -Seconds 5
}

$devs = (& $Fastboot devices 2>&1 | Out-String)
Write-Host "fastboot devices:`n$devs"
if ($devs -match 'xnuloader') {
    Write-Host "=== Detected xnuloader fastboot; rebooting to ABL fastboot... ==="
    & $Fastboot -s xnuloader reboot-bootloader
    Start-Sleep -Seconds 4
    $devs = (& $Fastboot devices 2>&1 | Out-String)
}
if ([string]::IsNullOrWhiteSpace($devs.Trim())) {
    Write-Host "[ERROR] No fastboot device detected. Boot phone into fastboot (VolDown+Power) or use -FromAdb." -ForegroundColor Red
    exit 6
}

switch ($Mode) {
    "ramboot" {
        Write-Host "=== RAM-booting iOS 26 (boot_a and boot_b UNTOUCHED) ===" -ForegroundColor Green
        & $Fastboot @SelArgs boot $Image
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        Write-Host "=== Waiting 28s for XNU USB Dual-CDC enumeration (do not poll fastboot)... ==="
        Start-Sleep -Seconds 28
        $hot = Join-Path $RepoRoot "scripts\windows\hot.py"
        if (Test-Path $hot) {
            Write-Host "=== Checking COM5 hotd ping (passive) ==="
            & python $hot --port COM5 ping
        }
        Write-Host "[OK] RAM-boot initiated." -ForegroundColor Green
    }
    "flash-b" {
        if (-not $Force) {
            Write-Host ""
            Write-Host "WARNING: This will flash ONLY boot_b and switch active slot to b." -ForegroundColor Yellow
            Write-Host "         boot_a (stock Android) will NOT be modified." -ForegroundColor Yellow
            $confirm = Read-Host "Type YES to continue"
            if ($confirm -ne "YES") {
                Write-Host "Aborted."
                exit 0
            }
        }
        & $Fastboot @SelArgs flash boot_b $Image
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        & $Fastboot @SelArgs set_active b
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        & $Fastboot @SelArgs reboot
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        Write-Host "[OK] Flashed boot_b, activated slot b, and rebooted." -ForegroundColor Green
    }
    "switch-android" {
        & $Fastboot @SelArgs set_active a
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        & $Fastboot @SelArgs reboot
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        Write-Host "[OK] Switched active slot to a (stock Android) and rebooted." -ForegroundColor Green
    }
}
exit 0
