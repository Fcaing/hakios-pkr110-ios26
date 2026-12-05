<#
.SYNOPSIS
    One-click decrypted IPA installer for PKR110 (SM8750) running iOS 26 via xnuloader + trollstorehelper.

.DESCRIPTION
    Transfers a decrypted .ipa (of any size, automatically chunked in 15 MiB pieces to fit the
    kernel's 16 MiB loader inbox) over USB fastboot (`xnuloader` oem push -> `annsh` pull),
    installs it via `/annibale/bin/trollstorehelper install`, prints the installation result,
    and cleans up the temporary IPA file on the device.

.EXAMPLE
    .\install-ipa.ps1 C:\path\to\App.ipa
    .\install-ipa.ps1 -Uninstall com.example.app
#>
param(
    [Parameter(Position = 0)]
    [string]$IpaPath,

    [string]$Uninstall,

    [string]$FastbootPath,

    [ValidateRange(1, 15)]
    [int]$ChunkMB = 15
)

$ErrorActionPreference = "Stop"

function Resolve-Fastboot {
    param([string]$Explicit)
    if ($Explicit) {
        if (-not (Test-Path -LiteralPath $Explicit)) {
            throw "Fastboot not found at: $Explicit"
        }
        return (Resolve-Path -LiteralPath $Explicit).Path
    }
    $scriptDir = $PSScriptRoot
    $candidates = @(
        (Join-Path (Split-Path -Parent $scriptDir) "env\windows\platform-tools\fastboot.exe"),
        "C:\Users\Administrator\Documents\deepseek-harness\default-workspace\hakios-pkr110-handoff\env\windows\platform-tools\fastboot.exe",
        (Join-Path $scriptDir "platform-tools\fastboot.exe")
    )
    foreach ($c in $candidates) {
        if (Test-Path -LiteralPath $c) {
            return $c
        }
    }
    $cmd = Get-Command fastboot.exe -ErrorAction SilentlyContinue
    if ($cmd) {
        return $cmd.Source
    }
    $cmd2 = Get-Command fastboot -ErrorAction SilentlyContinue
    if ($cmd2) {
        return $cmd2.Source
    }
    throw "fastboot.exe not found. Pass -FastbootPath or add platform-tools to PATH."
}

$fb = Resolve-Fastboot -Explicit $FastbootPath
$logFile = Join-Path $env:TEMP ("pkr110_annsh_{0}.log" -f $PID)
$chunkFile = Join-Path $env:TEMP ("pkr110_ipa_chunk_{0}.bin" -f $PID)
$remoteIpa = "/private/var/tmp/install_app.ipa"

function Invoke-Fastboot {
    param([string[]]$FbArgs)
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $out = & $fb @FbArgs 2>&1
        $code = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prev
    }
    $text = ($out | ForEach-Object { $_.ToString() }) -join "`n"
    return @{ Code = $code; Text = $text }
}

function Invoke-Annsh {
    param(
        [string]$Cmd,
        [int]$TimeoutSec = 60,
        [switch]$IgnoreExitCode
    )
    $oemArg = "sh $Cmd"
    if ($oemArg.Length -ge 119) {
        throw "annsh command exceeds 119-byte limit ($($oemArg.Length) bytes): $oemArg"
    }
    $res = Invoke-Fastboot @("-s", "xnuloader", "oem", $oemArg)
    if ($res.Code -ne 0) {
        throw "fastboot oem 'sh ...' failed ($($res.Code)): $($res.Text)"
    }
    $jobId = $null
    if ($res.Text -match '\(bootloader\)\s*(\d+)') {
        $jobId = $Matches[1]
    } elseif ($res.Text -match '(?m)^\s*(\d+)\s*$') {
        $jobId = $Matches[1]
    }
    if (-not $jobId) {
        throw "Failed to parse annsh job ID from output: $($res.Text)"
    }

    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 350
        $l1 = Invoke-Fastboot @("-s", "xnuloader", "oem", "log")
        if ($l1.Code -ne 0) {
            throw "fastboot oem log failed: $($l1.Text)"
        }
        $l2 = Invoke-Fastboot @("-s", "xnuloader", "get_staged", $logFile)
        if ($l2.Code -ne 0) {
            throw "fastboot get_staged failed: $($l2.Text)"
        }
        $raw = [System.IO.File]::ReadAllText($logFile, [System.Text.Encoding]::UTF8)
        $lines = $raw -split "`r?`n"
        $exitLine = $lines | Where-Object { $_ -match "^annsh\s+$jobId\s+exit\s+(-?\d+)" } | Select-Object -Last 1
        if ($exitLine) {
            $exitLine -match "^annsh\s+$jobId\s+exit\s+(-?\d+)" | Out-Null
            $exitCode = [int]$Matches[1]
            $jobLines = $lines | Where-Object { $_ -match "^annsh\s+$jobId\|" }
            if ($exitCode -ne 0 -and -not $IgnoreExitCode) {
                $detail = ($jobLines -join "`n")
                throw "Remote command '$Cmd' exited with code $exitCode`n$detail"
            }
            return @{ JobId = $jobId; ExitCode = $exitCode; Lines = $jobLines }
        }
    }
    throw "Timed out after ${TimeoutSec}s waiting for annsh job $jobId ($Cmd)"
}

function Push-ToInbox {
    param([string]$LocalFile)
    $p1 = Invoke-Fastboot @("-s", "xnuloader", "oem", "push")
    if ($p1.Code -ne 0) {
        throw "fastboot oem push failed: $($p1.Text)"
    }
    $p2 = Invoke-Fastboot @("-s", "xnuloader", "stage", $LocalFile)
    if ($p2.Code -ne 0) {
        throw "fastboot stage failed: $($p2.Text)"
    }
}

try {
    $resCheck = Invoke-Fastboot @("-s", "xnuloader", "getvar", "result")
    if ($resCheck.Code -ne 0 -or $resCheck.Text -notmatch "running\s+0\s+0") {
        throw "Phone is not running iOS via xnuloader (getvar result did not return 'running 0 0'). Output:`n$($resCheck.Text)"
    }

    if ($Uninstall) {
        Write-Host "[1/1] Uninstalling bundle ID: $Uninstall ..."
        $u = Invoke-Annsh -Cmd "/annibale/bin/trollstorehelper uninstall $Uninstall" -TimeoutSec 60
        $u.Lines | ForEach-Object { Write-Host $_ }
        Write-Host "Uninstall finished (exit=$($u.ExitCode))."
        exit 0
    }

    if (-not $IpaPath) {
        throw "Usage: .\install-ipa.ps1 <PathToDecrypted.ipa>  OR  .\install-ipa.ps1 -Uninstall <BundleID>"
    }
    if (-not (Test-Path -LiteralPath $IpaPath)) {
        throw "IPA file not found: $IpaPath"
    }
    $ipaFull = (Resolve-Path -LiteralPath $IpaPath).Path
    $ipaLen = (Get-Item -LiteralPath $ipaFull).Length
    if ($ipaLen -le 0) {
        throw "IPA file is empty: $ipaFull"
    }

    $chunkBytes = $ChunkMB * 1024 * 1024
    Write-Host ("Uploading IPA: {0} ({1:N2} MiB) -> {2}" -f $ipaFull, ($ipaLen / 1MB), $remoteIpa)

    if ($ipaLen -le $chunkBytes) {
        Push-ToInbox -LocalFile $ipaFull
        $pullRes = Invoke-Annsh -Cmd "pull $remoteIpa" -TimeoutSec 60
        $pullRes.Lines | ForEach-Object { Write-Host "  $_" }
    } else {
        $null = Invoke-Annsh -Cmd "rm $remoteIpa" -TimeoutSec 15 -IgnoreExitCode
        $fs = [System.IO.File]::OpenRead($ipaFull)
        try {
            $buf = New-Object byte[] $chunkBytes
            [int64]$offset = 0
            $totalChunks = [int][Math]::Ceiling($ipaLen / [double]$chunkBytes)
            $chunkIdx = 0
            while ($offset -lt $ipaLen) {
                $toRead = [int][Math]::Min($chunkBytes, $ipaLen - $offset)
                $readSoFar = 0
                while ($readSoFar -lt $toRead) {
                    $n = $fs.Read($buf, $readSoFar, $toRead - $readSoFar)
                    if ($n -le 0) { break }
                    $readSoFar += $n
                }
                if ($readSoFar -le 0) { break }

                $outStream = [System.IO.File]::Create($chunkFile)
                try {
                    $outStream.Write($buf, 0, $readSoFar)
                } finally {
                    $outStream.Dispose()
                }

                $chunkIdx++
                Write-Host ("  [{0}/{1}] pushing offset={2} ({3:N2} MiB)..." -f $chunkIdx, $totalChunks, $offset, ($readSoFar / 1MB))
                Push-ToInbox -LocalFile $chunkFile
                $pullRes = Invoke-Annsh -Cmd "pull $remoteIpa $offset" -TimeoutSec 60
                $offset += $readSoFar
            }
        } finally {
            $fs.Dispose()
        }
    }

    Write-Host "Installing IPA via /annibale/bin/trollstorehelper ..."
    $instRes = Invoke-Annsh -Cmd "/annibale/bin/trollstorehelper install $remoteIpa" -TimeoutSec 120
    $instRes.Lines | ForEach-Object { Write-Host $_ }
    Write-Host "Cleaning up remote temporary IPA ..."
    $null = Invoke-Annsh -Cmd "rm $remoteIpa" -TimeoutSec 15 -IgnoreExitCode
    Write-Host "SUCCESS: IPA installed cleanly."
} finally {
    Remove-Item -LiteralPath $logFile -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $chunkFile -ErrorAction SilentlyContinue
}
