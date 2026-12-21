param(
    [ValidateSet("backup", "partition", "restore")]
    [string]$Mode = "backup",
    [string]$BackupDir = "",
    [int]$IosGib = 0,
    [int]$DarwinGib = 16,
    [int]$NvramMib = 32,
    [int]$MinAndroidGib = 32,
    [string]$Serial = "",
    [string]$Distro = "",
    [switch]$DryRun,
    [switch]$AutoDownloadPlatformTools,
    [switch]$Help
)

$ErrorActionPreference = "Stop"

if ($Help) {
    Write-Host "OnePlus Ace 5 Pro (pkr110) GPT Backup, userdata Shrink & Stock Restore Tool"
    Write-Host ""
    Write-Host "Usage:"
    Write-Host "  .\backup-gpt.cmd                                  # Read-only backup of sda GPT + critical partitions"
    Write-Host "  .\partition-ios.cmd [-IosGib 64] [-DryRun]        # Carve darwin/darwin_var/darwin_nvram from userdata"
    Write-Host "  .\restore-stock.cmd -BackupDir <dir> [-DryRun]    # Restore stock GPT backup & switch slot to a"
    Write-Host ""
    Write-Host "Safety Guarantees:"
    Write-Host "  - backup mode is 100% READ-ONLY."
    Write-Host "  - boot_a (stock Android) is NEVER modified by this script."
    Write-Host "  - partition mode requires typing: I UNDERSTAND DATA LOSS RISK"
    Write-Host "  - restore mode requires typing  : RESTORE STOCK"
    exit 0
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$ToolsPt  = Join-Path $RepoRoot "tools\platform-tools"
$GptTool  = Join-Path $RepoRoot "scripts\wsl\pkr110_gpt_tool.py"

if ([string]::IsNullOrWhiteSpace($BackupDir)) {
    $stamp = Get-Date -Format "yyyyMMdd-HHmmss"
    $BackupDir = Join-Path $RepoRoot "backups\gpt-$stamp"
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

function Ensure-PlatformTools {
    $adb = Find-Tool "adb"
    $fb  = Find-Tool "fastboot"
    if ($adb -and $fb) { return @($adb, $fb) }
    if ($DryRun) {
        Write-Host "[INFO] adb/fastboot not found locally (DryRun continues with placeholders)." -ForegroundColor Yellow
        return @("<adb.exe>", "<fastboot.exe>")
    }
    $doDl = $AutoDownloadPlatformTools.IsPresent
    if (-not $doDl) {
        $ans = Read-Host "adb/fastboot not found. Download official Google platform-tools into tools\platform-tools? (Y/N)"
        $doDl = ($ans -match '^[Yy]')
    }
    if (-not $doDl) {
        throw "adb.exe and fastboot.exe are required. Install Android platform-tools or pass -AutoDownloadPlatformTools."
    }
    New-Item -ItemType Directory -Force -Path $ToolsPt | Out-Null
    $zip = Join-Path $RepoRoot "tools\platform-tools-latest-windows.zip"
    Invoke-WebRequest -Uri "https://dl.google.com/android/repository/platform-tools-latest-windows.zip" -OutFile $zip
    Expand-Archive -Path $zip -DestinationPath (Join-Path $RepoRoot "tools") -Force
    Remove-Item -Force $zip
    return @((Find-Tool "adb"), (Find-Tool "fastboot"))
}

$pair = Ensure-PlatformTools
$Adb      = $pair[0]
$Fastboot = $pair[1]
$SelArgs  = @()
if (-not [string]::IsNullOrWhiteSpace($Serial)) { $SelArgs = @("-s", $Serial) }

Write-Host "=== hakios-pkr110-ios26 GPT & Restore Tool ==="
Write-Host "Mode      : $Mode"
Write-Host "BackupDir : $BackupDir"
Write-Host "SAFETY    : boot_a (stock Android) is NEVER touched by this script." -ForegroundColor Cyan

if ($DryRun) {
    Write-Host ""
    Write-Host "=== DRY RUN (no commands sent to phone, no partitions modified) ===" -ForegroundColor Yellow
    switch ($Mode) {
        "backup" {
            Write-Host "  $Adb $($SelArgs -join ' ') shell su -c 'id -u'   # verify Root ADB"
            Write-Host "  $Adb $($SelArgs -join ' ') shell su -c 'blockdev --getsz /dev/block/sda'"
            Write-Host "  # Dump gpt-primary.live (first 6 x 4 KiB blocks = 24 KiB)"
            Write-Host "  # Dump gpt-backup.live  (last  5 x 4 KiB blocks = 20 KiB)"
            Write-Host "  # Dump critical partitions (read-only): persist, modemst1, modemst2, fsg, fsc"
            Write-Host "  # Compute SHA256SUMS.txt & verify via pkr110_gpt_tool.py verify-backup"
        }
        "partition" {
            Write-Host "  # 1. Verify existing backup in $BackupDir (or create fresh read-only backup)"
            Write-Host "  # 2. Run WSL: python3 scripts/wsl/pkr110_gpt_tool.py carve --ios-gib $IosGib --darwin-gib $DarwinGib --nvram-mib $NvramMib --min-android-gib $MinAndroidGib"
            Write-Host "  # 3. Verify pre-userdata partitions are byte-identical & CRCs valid"
            Write-Host "  # 4. Require user to type EXACT phrase: I UNDERSTAND DATA LOSS RISK"
            Write-Host "  # 5. Write ONLY gpt-primary.new and gpt-backup.new to /dev/block/sda via Root ADB (never boot_a)"
            Write-Host "  # 6. Remind user to format shrunk Android userdata in Recovery (fastboot -w / Format Data)"
        }
        "restore" {
            Write-Host "  # 1. Verify SHA256SUMS.txt + pkr110_gpt_tool.py verify-backup in $BackupDir"
            Write-Host "  # 2. Require user to type EXACT phrase: RESTORE STOCK"
            Write-Host "  # 3. Write original gpt-primary.live and gpt-backup.live back to /dev/block/sda"
            Write-Host "  # 4. $Fastboot $($SelArgs -join ' ') set_active a  (switch back to stock Android)"
            Write-Host "  # 5. Remind user to format Android userdata in Recovery to reclaim full disk size"
        }
    }
    exit 0
}

function Ensure-RootAdb {
    $state = (& $Adb @SelArgs get-state 2>&1 | Out-String).Trim()
    if ($state -ne "device") {
        throw "No Android device online via adb (state='$state'). Enable USB debugging in Android first."
    }
    $uid = (& $Adb @SelArgs shell "su -c 'id -u'" 2>&1 | Out-String).Trim()
    if ($uid -ne "0") {
        throw "Root ADB not granted (su id -u returned '$uid'). Grant Shell root in Magisk/KernelSU/APatch."
    }
}

function Save-FileFromAdb([string]$RemoteCmd, [string]$OutPath) {
    $tmpRemote = "/data/local/tmp/pkr110_gpt_tmp.bin"
    & $Adb @SelArgs shell "su -c '$RemoteCmd > $tmpRemote && chmod 644 $tmpRemote'" | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "Remote dump failed: $RemoteCmd" }
    & $Adb @SelArgs pull $tmpRemote $OutPath | Out-Host
    $pullRc = $LASTEXITCODE
    & $Adb @SelArgs shell "rm -f $tmpRemote" | Out-Null
    if ($pullRc -ne 0) { throw "adb pull failed for $OutPath" }
}

function Backup-PhoneGpt([string]$TargetDir) {
    Ensure-RootAdb
    New-Item -ItemType Directory -Force -Path $TargetDir | Out-Null

    $bs = 4096L
    $sz512 = (& $Adb @SelArgs shell "su -c 'blockdev --getsz /dev/block/sda'" 2>&1 | Out-String).Trim()
    if ($sz512 -notmatch '^\d+$') { throw "Failed to query /dev/block/sda sector count: $sz512" }
    $totalBytes = [int64]$sz512 * 512L
    $totalBlocks4k = [int64]($totalBytes / $bs)
    $backSkip = $totalBlocks4k - 5L

    Write-Host "=== Backing up /dev/block/sda GPT ($totalBlocks4k x 4 KiB blocks) ==="
    Save-FileFromAdb "dd if=/dev/block/sda bs=4096 count=6" (Join-Path $TargetDir "gpt-primary.live")
    Save-FileFromAdb "dd if=/dev/block/sda bs=4096 skip=$backSkip count=5" (Join-Path $TargetDir "gpt-backup.live")
    "$totalBlocks4k" | Set-Content -Path (Join-Path $TargetDir "sda-blocks-4k.txt") -Encoding ASCII

    Write-Host "=== Backing up critical calibration partitions (read-only) ==="
    foreach ($p in @("persist", "modemst1", "modemst2", "fsg", "fsc")) {
        $check = (& $Adb @SelArgs shell "su -c 'test -e /dev/block/by-name/$p && echo OK || echo NO'" | Out-String).Trim()
        if ($check -eq "OK") {
            Write-Host "  Dumping $p..."
            Save-FileFromAdb "cat /dev/block/by-name/$p" (Join-Path $TargetDir "$p.img")
        }
    }

    Write-Host "=== Writing SHA256SUMS.txt ==="
    $lines = Get-ChildItem -Path $TargetDir -File | Where-Object { $_.Name -ne "SHA256SUMS.txt" } | Sort-Object Name | ForEach-Object {
        $h = (Get-FileHash -Algorithm SHA256 -Path $_.FullName).Hash.ToLower()
        "$h  $($_.Name)"
    }
    $lines | Set-Content -Path (Join-Path $TargetDir "SHA256SUMS.txt") -Encoding ASCII

    $wslTool = Convert-ToWslPath $GptTool
    $wslPrim = Convert-ToWslPath (Join-Path $TargetDir "gpt-primary.live")
    $wslBack = Convert-ToWslPath (Join-Path $TargetDir "gpt-backup.live")
    $rc = Invoke-Wsl "python3 '$wslTool' verify-backup --primary '$wslPrim' --backup '$wslBack' --disk-blocks $totalBlocks4k"
    if ($rc -ne 0) { throw "GPT backup verification failed!" }
    Write-Host "[OK] Verified read-only backup saved to: $TargetDir" -ForegroundColor Green
}

switch ($Mode) {
    "backup" {
        Backup-PhoneGpt $BackupDir
    }
    "partition" {
        $primFile = Join-Path $BackupDir "gpt-primary.live"
        $backFile = Join-Path $BackupDir "gpt-backup.live"
        if (-not (Test-Path $primFile) -or -not (Test-Path $backFile)) {
            Write-Host "[INFO] No existing backup in $BackupDir; creating a fresh verified read-only backup first." -ForegroundColor Yellow
            Backup-PhoneGpt $BackupDir
        }
        $totalBlocks4k = [int64]((Get-Content (Join-Path $BackupDir "sda-blocks-4k.txt")).Trim())
        $planDir = Join-Path $BackupDir "plan"
        New-Item -ItemType Directory -Force -Path $planDir | Out-Null

        $wslTool = Convert-ToWslPath $GptTool
        $wslPrim = Convert-ToWslPath $primFile
        $wslBack = Convert-ToWslPath $backFile
        $wslPlan = Convert-ToWslPath $planDir
        $rc = Invoke-Wsl "python3 '$wslTool' carve --primary '$wslPrim' --backup '$wslBack' --out-dir '$wslPlan' --ios-gib $IosGib --darwin-gib $DarwinGib --nvram-mib $NvramMib --min-android-gib $MinAndroidGib --disk-blocks $totalBlocks4k"
        if ($rc -ne 0) { throw "GPT carve failed (aborting safely; phone untouched)." }

        Write-Host ""
        Write-Host "=================================================================" -ForegroundColor Red
        Write-Host "  HIGH RISK: WRITING NEW GPT TO /dev/block/sda" -ForegroundColor Red
        Write-Host "  1. ALL ANDROID USERDATA WILL BE LOST (must wipe/format after)." -ForegroundColor Red
        Write-Host "  2. Power loss or cable disconnect during GPT write can brick UFS." -ForegroundColor Red
        Write-Host "  3. Keep backup safe: $BackupDir" -ForegroundColor Yellow
        Write-Host "=================================================================" -ForegroundColor Red
        $phrase = Read-Host "Type EXACTLY 'I UNDERSTAND DATA LOSS RISK' to write GPT"
        if ($phrase -cne "I UNDERSTAND DATA LOSS RISK") {
            Write-Host "Aborted safely. Phone was NOT modified." -ForegroundColor Green
            exit 0
        }

        Ensure-RootAdb
        $planJson = Get-Content (Join-Path $planDir "gpt-plan.json") -Raw | ConvertFrom-Json
        $backSeek = [int64]$planJson.backup_start_lba
        $backCnt  = [int64]$planJson.backup_blocks
        $primCnt  = [int64]$planJson.primary_blocks

        & $Adb @SelArgs push (Join-Path $planDir "gpt-primary.new") "/data/local/tmp/gpt-primary.new" | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "Failed to push gpt-primary.new" }
        & $Adb @SelArgs push (Join-Path $planDir "gpt-backup.new") "/data/local/tmp/gpt-backup.new" | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "Failed to push gpt-backup.new" }

        Write-Host "=== Writing primary & backup GPT (boot_a untouched) ===" -ForegroundColor Yellow
        & $Adb @SelArgs shell "su -c 'dd if=/data/local/tmp/gpt-primary.new of=/dev/block/sda bs=4096 count=$primCnt conv=notrunc && dd if=/data/local/tmp/gpt-backup.new of=/dev/block/sda bs=4096 seek=$backSeek count=$backCnt conv=notrunc && sync && rm -f /data/local/tmp/gpt-primary.new /data/local/tmp/gpt-backup.new'" | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "GPT write failed! DO NOT REBOOT; restore backup immediately." }

        Write-Host "[OK] New GPT written and synced." -ForegroundColor Green
        Write-Host "NEXT: Reboot into Recovery and Format Data (or fastboot -w) so Android uses the shrunk userdata." -ForegroundColor Cyan
    }
    "restore" {
        $primFile = Join-Path $BackupDir "gpt-primary.live"
        $backFile = Join-Path $BackupDir "gpt-backup.live"
        $sumsFile = Join-Path $BackupDir "SHA256SUMS.txt"
        if (-not (Test-Path $primFile) -or -not (Test-Path $backFile)) {
            throw "Backup files missing in $BackupDir. Pass -BackupDir <path-to-gpt-backup>."
        }
        if (Test-Path $sumsFile) {
            Write-Host "=== Verifying SHA256SUMS.txt ==="
            foreach ($line in Get-Content $sumsFile) {
                if ($line -match '^([0-9a-fA-F]{64})\s+(.+)$') {
                    $want = $Matches[1].ToLower()
                    $f = Join-Path $BackupDir $Matches[2]
                    if (-not (Test-Path $f)) { throw "Missing backup file: $f" }
                    $got = (Get-FileHash -Algorithm SHA256 -Path $f).Hash.ToLower()
                    if ($got -ne $want) { throw "SHA256 mismatch for $($Matches[2]): got=$got want=$want" }
                }
            }
        }
        $wslTool = Convert-ToWslPath $GptTool
        $wslPrim = Convert-ToWslPath $primFile
        $wslBack = Convert-ToWslPath $backFile
        $rc = Invoke-Wsl "python3 '$wslTool' verify-backup --primary '$wslPrim' --backup '$wslBack'"
        if ($rc -ne 0) { throw "Backup GPT verification failed; refusing to restore." }

        Write-Host ""
        Write-Host "WARNING: Restoring stock GPT removes darwin/darwin_var/darwin_nvram." -ForegroundColor Yellow
        Write-Host "         Android userdata will need to be formatted in Recovery afterwards." -ForegroundColor Yellow
        $phrase = Read-Host "Type EXACTLY 'RESTORE STOCK' to restore original GPT"
        if ($phrase -cne "RESTORE STOCK") {
            Write-Host "Aborted safely." -ForegroundColor Green
            exit 0
        }

        Ensure-RootAdb
        $totalBlocks4k = [int64]((Get-Content (Join-Path $BackupDir "sda-blocks-4k.txt")).Trim())
        $primCnt = [int64]((Get-Item $primFile).Length / 4096L)
        $backCnt = [int64]((Get-Item $backFile).Length / 4096L)
        $backSeek = $totalBlocks4k - $backCnt

        & $Adb @SelArgs push $primFile "/data/local/tmp/gpt-primary.restore" | Out-Host
        & $Adb @SelArgs push $backFile "/data/local/tmp/gpt-backup.restore" | Out-Host
        & $Adb @SelArgs shell "su -c 'dd if=/data/local/tmp/gpt-primary.restore of=/dev/block/sda bs=4096 count=$primCnt conv=notrunc && dd if=/data/local/tmp/gpt-backup.restore of=/dev/block/sda bs=4096 seek=$backSeek count=$backCnt conv=notrunc && sync && rm -f /data/local/tmp/gpt-primary.restore /data/local/tmp/gpt-backup.restore'" | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "GPT restore write failed!" }
        Write-Host "[OK] Original GPT restored. Reboot to fastboot and run switch-android.cmd (slot a), then Format Data in Recovery." -ForegroundColor Green
    }
}
exit 0
