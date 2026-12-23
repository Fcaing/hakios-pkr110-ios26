<#
.SYNOPSIS
    One-click IPA installer for OnePlus Ace 5 Pro (pkr110) running iOS 26 via Dual-CDC COM5 hot.py.

.DESCRIPTION
    Transfers a user-supplied .ipa over USB Dual-CDC (`hot.py push` -> `/private/var/tmp/install_app.ipa`),
    installs it via `/annibale/bin/trollstorehelper install`, prints the result, and clears the temp file.

.EXAMPLE
    .\install-ipa.ps1 C:\path\to\App.ipa
    .\install-ipa.ps1 -Uninstall com.example.app
    .\install-ipa.ps1 C:\path\to\App.ipa -Port COM5
#>
param(
    [Parameter(Position = 0)]
    [string]$IpaPath = "",

    [string]$Uninstall = "",

    [string]$Port = ""
)

$ErrorActionPreference = "Stop"
try {
    if (-not [Console]::IsOutputRedirected) { & "$env:SystemRoot\System32\chcp.com" 65001 > $null }
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [Console]::InputEncoding  = $utf8NoBom
    [Console]::OutputEncoding = $utf8NoBom
    $OutputEncoding           = $utf8NoBom
} catch {}
$env:PYTHONUTF8       = "1"
$env:PYTHONIOENCODING = "utf-8"

$HotPy = Join-Path $PSScriptRoot "hot.py"
if (-not (Test-Path -LiteralPath $HotPy)) {
    throw "未找到 hot.py: $HotPy"
}

$PyExe = $null
$PyPrefix = @()
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$LocalPy = Join-Path $RepoRoot "tools\python\python.exe"
if ((Test-Path -LiteralPath $LocalPy) -and ((Get-Item -LiteralPath $LocalPy).Length -gt 0)) {
    $PyExe = $LocalPy
} else {
    foreach ($cand in @("python", "py")) {
        $cmd = Get-Command $cand -ErrorAction SilentlyContinue
        if ($cmd -and $cmd.Source) {
            $fi = Get-Item -LiteralPath $cmd.Source -ErrorAction SilentlyContinue
            if ($fi -and $fi.Length -gt 0) {
                $PyExe = $cmd.Source
                if ($cand -eq "py") { $PyPrefix = @("-3") }
                break
            }
        }
    }
}
if (-not $PyExe) {
    throw "未找到 Python 3（请先运行 PKR110-iOS26-Tool.exe 第 1 步自动下载免安装 Python 3，或手动安装并勾选 Add to PATH）"
}

function Invoke-Hot {
    param([string[]]$HotArgs)
    $all = @()
    if (-not [string]::IsNullOrWhiteSpace($Port)) { $all += @("--port", $Port) }
    $all += $HotArgs
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $out = & $PyExe @PyPrefix $HotPy @all 2>&1
        $code = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prev
    }
    $text = ($out | ForEach-Object { $_.ToString() }) -join "`n"
    return @{ Code = $code; Text = $text }
}

Write-Host "[PROGRESS] 10 | 正在连接 iOS 26 (hotd Dual-CDC)..."
$ping = Invoke-Hot @("ping")
if ($ping.Code -ne 0 -or $ping.Text -notmatch "status=0") {
    throw "无法连接 iOS 26 hotd（COM5）。请确认手机已启动进入 iOS 桌面且数据线连接正常。`n详情: $($ping.Text)"
}
Write-Host "[PROGRESS] 20 | 已连接 iOS 26 hotd，准备执行操作..."
Write-Host "[连接] $($ping.Text.Trim())"

if (-not [string]::IsNullOrWhiteSpace($Uninstall)) {
    Write-Host "[卸载] 正在卸载 $Uninstall ..."
    $u = Invoke-Hot @("run", "/annibale/bin/trollstorehelper", "uninstall", $Uninstall)
    Write-Host $u.Text
    if ($u.Code -ne 0 -or $u.Text -match "\[exit=([1-9]\d*)\]") {
        throw "卸载失败: $Uninstall"
    }
    Write-Host "[完成] 卸载成功: $Uninstall"
    exit 0
}

if ([string]::IsNullOrWhiteSpace($IpaPath)) {
    throw "用法: .\install-ipa.ps1 <IPA路径> [-Port COM5]  或  .\install-ipa.ps1 -Uninstall <BundleID>"
}
if (-not (Test-Path -LiteralPath $IpaPath)) {
    throw "找不到 IPA 文件: $IpaPath"
}

$ipaFull = (Resolve-Path -LiteralPath $IpaPath).Path
$ipaLen = (Get-Item -LiteralPath $ipaFull).Length
if ($ipaLen -le 0) {
    throw "IPA 文件为空: $ipaFull"
}

$remoteIpa = "/private/var/tmp/install_app.ipa"
$ipaName = Split-Path -Leaf $ipaFull
Write-Host ("[PROGRESS] 30 | 正在推送 {0} ({1:N2} MiB) 到手机..." -f $ipaName, ($ipaLen / 1MB))
Write-Host ("[上传] {0} ({1:N2} MiB) -> {2}" -f $ipaFull, ($ipaLen / 1MB), $remoteIpa)
$pu = Invoke-Hot @("push", $ipaFull, $remoteIpa, "--mode", "0644")
Write-Host $pu.Text
if ($pu.Code -ne 0 -or $pu.Text -notmatch "status=0") {
    throw "上传 IPA 到手机失败！"
}

Write-Host "[PROGRESS] 70 | 推送完成，正在调用 trollstorehelper 安装..."
Write-Host "[安装] 正在调用 /annibale/bin/trollstorehelper install ..."
$inst = Invoke-Hot @("run", "/annibale/bin/trollstorehelper", "install", $remoteIpa)
Write-Host $inst.Text
$instFailed = ($inst.Code -ne 0 -or $inst.Text -match "\[exit=([1-9]\d*)\]")

# Clean up temporary file on device by overwriting with empty payload
Write-Host "[PROGRESS] 92 | 安装命令已返回，正在清理手机临时文件..."
$emptyTmp = Join-Path $env:TEMP ("pkr110_empty_{0}.bin" -f $PID)
try {
    [System.IO.File]::WriteAllBytes($emptyTmp, (New-Object byte[] 0))
    $null = Invoke-Hot @("push", $emptyTmp, $remoteIpa, "--mode", "0644")
} finally {
    Remove-Item -LiteralPath $emptyTmp -Force -ErrorAction SilentlyContinue
}

if ($instFailed) {
    throw "IPA 安装失败，请查看上方 trollstorehelper 输出。"
}
Write-Host ("[PROGRESS] 100 | 已安装成功: {0}" -f $ipaName)
Write-Host "[完成] IPA 安装成功: $ipaFull"
exit 0
