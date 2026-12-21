param(
    [ValidateSet("all", "check", "deps", "xnuloader", "ath12k", "usbcdc", "kernel", "userland", "uefi", "ipsw", "bootimg")]
    [string]$Target = "all",
    [string]$Distro = "",
    [string]$WorkDir = "/root/pkr110-oneclick",
    [string]$OutDir = "",
    [int]$Jobs = 0,
    [switch]$NoApt,
    [switch]$ForceFresh,
    [switch]$Help
)

$ErrorActionPreference = "Stop"

if ($Help) {
    Write-Host "OnePlus Ace 5 Pro (pkr110) iOS 26 One-Click Windows Build (via WSL2)"
    Write-Host ""
    Write-Host "Usage:"
    Write-Host "  .\build.cmd                          # Build xnuloader + kernel + usbcdc (+ bootimg if inputs/ ready)"
    Write-Host "  .\build.cmd -Target check            # Verify WSL2 toolchain & inputs"
    Write-Host "  .\build.cmd -Target deps             # Install Ubuntu build dependencies & fetch upstream repos"
    Write-Host "  .\build.cmd -Target xnuloader        # Build loader.efi & loader-phone.efi"
    Write-Host "  .\build.cmd -Target kernel           # Build XNU 12377.121.6 kernel"
    Write-Host "  .\build.cmd -Target usbcdc           # Build libPkr110UsbCdc.a"
    Write-Host "  .\build.cmd -Target userland         # Build core ARM64 iOS userland & libmetal_compat.dylib"
    Write-Host "  .\build.cmd -Target uefi             # Build BootShim.bin (+ uefi_fd.bin if DXE drivers exist)"
    Write-Host "  .\build.cmd -Target ipsw             # Decrypt & unpack inputs\*.ipsw"
    Write-Host "  .\build.cmd -Target bootimg          # Pack 96 MiB AVB boot image (requires inputs/)"
    Write-Host ""
    Write-Host "Options:"
    Write-Host "  -Distro <name>     WSL distro name (default: system default)"
    Write-Host "  -WorkDir <path>    WSL ext4 work dir (default: /root/pkr110-oneclick)"
    Write-Host "  -OutDir <path>     Windows output dir (default: <repo>\out)"
    Write-Host "  -Jobs <N>          Parallel build jobs (default: nproc)"
    Write-Host "  -NoApt             Skip apt-get install"
    exit 0
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $RepoRoot "out"
}

function Invoke-Wsl {
    param([string]$Command)
    $Command = ($Command -replace "`r`n", "`n") -replace "`r", ""
    $wslArgs = @()
    if (-not [string]::IsNullOrWhiteSpace($Distro)) {
        $wslArgs += @("-d", $Distro)
    }
    $wslArgs += @("--", "bash", "-lc", $Command)
    & wsl.exe @wslArgs | Out-Host
    return [int]$LASTEXITCODE
}

function Convert-ToWslPath {
    param([string]$WinPath)
    $full = [System.IO.Path]::GetFullPath($WinPath)
    if ($full -match '^([A-Za-z]):\\(.*)$') {
        $drive = $Matches[1].ToLower()
        $rest = $Matches[2] -replace '\\', '/'
        return "/mnt/$drive/$rest"
    }
    throw "Cannot convert path to WSL format: $WinPath"
}

Write-Host "=== hakios-pkr110-ios26 One-Click Build ==="
Write-Host "Repo   : $RepoRoot"
Write-Host "Target : $Target"
Write-Host "WorkDir: $WorkDir (WSL)"
Write-Host "OutDir : $OutDir"

# Check WSL availability
$wslExe = Get-Command wsl.exe -ErrorAction SilentlyContinue
if (-not $wslExe) {
    Write-Host "[ERROR] WSL2 is not installed. Run in Admin PowerShell:" -ForegroundColor Red
    Write-Host "        wsl --install -d Ubuntu-24.04"
    exit 2
}

$rc = Invoke-Wsl "echo WSL_OK >/dev/null"
if ($rc -ne 0) {
    Write-Host "[ERROR] Failed to start WSL distro. Install or configure Ubuntu first:" -ForegroundColor Red
    Write-Host "        wsl --install -d Ubuntu-24.04"
    exit 3
}

$WslRepoSrc = Convert-ToWslPath $RepoRoot
$WslOutDir  = Convert-ToWslPath $OutDir
$NoAptVal = if ($NoApt) { "1" } else { "0" }
$FreshVal = if ($ForceFresh) { "1" } else { "0" }
$JobsVal = if ($Jobs -gt 0) { "$Jobs" } else { "" }

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

# Sync extracted Windows ZIP to fast Linux ext4 & normalize CRLF on scripts/patches
Write-Host "=== Syncing source tree to WSL ($WorkDir/repo) and normalizing line endings ==="
$syncCmd = @"
set -euo pipefail
mkdir -p '$WorkDir/repo' '$WorkDir/out'
if command -v rsync >/dev/null 2>&1; then
    rsync -a --delete --exclude '.git' --exclude 'out/' '$WslRepoSrc/' '$WorkDir/repo/'
else
    rm -rf '$WorkDir/repo'
    mkdir -p '$WorkDir/repo'
    cp -a '$WslRepoSrc/.' '$WorkDir/repo/'
    rm -rf '$WorkDir/repo/.git' '$WorkDir/repo/out'
fi
find '$WorkDir/repo' -type f \( -name '*.sh' -o -name '*.py' -o -name '*.patch' -o -name '*.conf' -o -name '*.conf.example' \) -exec sed -i 's/\r$//' {} +
chmod +x '$WorkDir/repo/scripts/wsl/'*.sh '$WorkDir/repo/xnuloader/build.sh' 2>/dev/null || true
"@
$rc = Invoke-Wsl $syncCmd
if ($rc -ne 0) {
    Write-Host "[ERROR] Failed to sync source tree into WSL." -ForegroundColor Red
    exit $rc
}

# Run WSL orchestrator
Write-Host "=== Running scripts/wsl/pkr110-build.sh (TARGET=$Target) ==="
$runCmd = "set -euo pipefail; export REPO='$WorkDir/repo' WORK='$WorkDir' OUT_DIR='$WorkDir/out' TARGET='$Target' NO_APT='$NoAptVal' FORCE_FRESH='$FreshVal' WIN_OUT_DIR='$WslOutDir'; "
if (-not [string]::IsNullOrWhiteSpace($JobsVal)) {
    $runCmd += "export JOBS='$JobsVal'; "
}
$runCmd += "bash '$WorkDir/repo/scripts/wsl/pkr110-build.sh'"

$rc = Invoke-Wsl $runCmd
if ($rc -ne 0) {
    Write-Host "[ERROR] WSL build failed (exit $rc)." -ForegroundColor Red
    exit $rc
}

Write-Host "=== Build completed successfully ==="
Get-ChildItem -Path $OutDir | Format-Table Name, Length, LastWriteTime -AutoSize
exit 0
