param(
    [string]$Ipsw = "",
    [string]$OutDir = "",
    [string]$Distro = "",
    [switch]$MakeApfs,
    [switch]$Force,
    [switch]$DryRun,
    [switch]$Help
)

[Console]::InputEncoding  = [System.Text.Encoding]::UTF8
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding           = [System.Text.Encoding]::UTF8
$env:WSL_UTF8             = "1"
$ErrorActionPreference    = "Stop"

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
        $wslCheck = (& wsl.exe -u root -- bash -lc "test -f `\"`$HOME/pkr110-oneclick/ipsw-unpacked/.done-rootfs`\" && test -f `\"`$HOME/pkr110-oneclick/ipsw-unpacked/.done-cryptex_os`\" && test -f `\"`$HOME/pkr110-oneclick/ipsw-unpacked/.done-cryptex_app`\" && echo CACHE_OK" 2>$null | Out-String).Trim()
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
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        & wsl.exe @wslArgs | ForEach-Object {
            [Console]::Out.WriteLine("$_")
            [Console]::Out.Flush()
        }
        return [int]$LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prevEap
    }
}

$wslScript = Convert-ToWslPath (Join-Path $RepoRoot "scripts\wsl\unpack_ipsw_pkr110.sh")
$wslOut    = Convert-ToWslPath $OutDir
$ipswArg   = ""
if (-not $UseLocalCacheOnly -and -not [string]::IsNullOrWhiteSpace($Ipsw)) {
    $wslIpsw = Convert-ToWslPath $Ipsw
    $ipswArg = "--ipsw '$wslIpsw' "
}
$extraArgs = ""
if ($MakeApfs) { $extraArgs += " --make-apfs" }
if ($Force)    { $extraArgs += " --force" }
if ($DryRun)   { $extraArgs += " --dry-run" }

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
