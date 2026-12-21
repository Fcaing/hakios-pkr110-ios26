param(
    [string]$Ipsw = "",
    [string]$OutDir = "",
    [string]$Distro = "",
    [switch]$MakeApfs,
    [switch]$DryRun,
    [switch]$Help
)

$ErrorActionPreference = "Stop"

if ($Help) {
    Write-Host "OnePlus Ace 5 Pro (pkr110) iOS 26 IPSW Decrypt / Unpack Tool"
    Write-Host ""
    Write-Host "Usage:"
    Write-Host "  .\unpack-ipsw.cmd                            # Auto-find inputs\*.ipsw"
    Write-Host "  .\unpack-ipsw.cmd C:\path\to\iOS26.ipsw      # Drag-and-drop or explicit path"
    Write-Host "  .\unpack-ipsw.cmd -MakeApfs [-DryRun]        # Also assemble root-pkr110.apfs"
    exit 0
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if ([string]::IsNullOrWhiteSpace($Ipsw)) {
    $found = Get-ChildItem -Path (Join-Path $RepoRoot "inputs") -Filter "*.ipsw" -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($found) {
        $Ipsw = $found.FullName
    } elseif ($DryRun) {
        $Ipsw = Join-Path $RepoRoot "inputs\iOS26.ipsw"
    } else {
        Write-Host "[ERROR] No .ipsw found in inputs\. Pass a path or drag-and-drop an .ipsw onto unpack-ipsw.cmd." -ForegroundColor Red
        exit 2
    }
}

if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $RepoRoot "out\ipsw-unpacked"
}

function Convert-ToWslPath([string]$WinPath) {
    $full = [System.IO.Path]::GetFullPath($WinPath)
    if ($full -match '^([A-Za-z]):\\(.*)$') {
        return "/mnt/$($Matches[1].ToLower())/$($Matches[2] -replace '\\', '/')"
    }
    throw "Cannot convert path to WSL format: $WinPath"
}

function Invoke-Wsl([string]$Command) {
    $Command = ($Command -replace "`r`n", "`n") -replace "`r", ""
    $wslArgs = @()
    if (-not [string]::IsNullOrWhiteSpace($Distro)) { $wslArgs += @("-d", $Distro) }
    $wslArgs += @("--", "bash", "-lc", $Command)
    & wsl.exe @wslArgs | Out-Host
    return [int]$LASTEXITCODE
}

$wslScript = Convert-ToWslPath (Join-Path $RepoRoot "scripts\wsl\unpack_ipsw_pkr110.sh")
$wslIpsw   = Convert-ToWslPath $Ipsw
$wslOut    = Convert-ToWslPath $OutDir
$extraArgs = ""
if ($MakeApfs) { $extraArgs += " --make-apfs" }
if ($DryRun)   { $extraArgs += " --dry-run" }

Write-Host "=== hakios-pkr110-ios26 IPSW Unpack ==="
Write-Host "IPSW   : $Ipsw"
Write-Host "OutDir : $OutDir"

$rc = Invoke-Wsl "sed -i 's/\r$//' '$wslScript' 2>/dev/null || true; chmod +x '$wslScript' 2>/dev/null || true; bash '$wslScript' --ipsw '$wslIpsw' --out '$wslOut'$extraArgs"
if ($rc -ne 0) {
    Write-Host "[ERROR] IPSW unpack failed (exit $rc)." -ForegroundColor Red
    exit $rc
}
exit 0
