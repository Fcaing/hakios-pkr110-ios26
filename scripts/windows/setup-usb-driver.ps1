param(
    [switch]$CheckOnly,
    [switch]$DryRun
)

[Console]::InputEncoding  = [System.Text.Encoding]::UTF8
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding           = [System.Text.Encoding]::UTF8
$ErrorActionPreference    = "Continue"

function Test-IsAdmin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    $p = New-Object Security.Principal.WindowsPrincipal($id)
    return $p.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Test-AndroidWinUsbDriver {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $raw = & pnputil.exe /enum-drivers 2>&1
        $txt = (@($raw) | ForEach-Object { "$_" }) -join "`n"
        return ($txt -match '(?i)android_winusb\.inf')
    } catch {
        return $false
    } finally {
        $ErrorActionPreference = $prev
    }
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$DrvDir   = Join-Path $RepoRoot "tools\usb_driver"
$ZipUrl   = "https://dl.google.com/android/repository/usb_driver_r13-windows.zip"
$ZipPath  = Join-Path $DrvDir "usb_driver_r13-windows.zip"

Write-Host "=== hakios-pkr110-ios26 Google USB / Fastboot 驱动工具 ===" -ForegroundColor Cyan
$hasDrv = Test-AndroidWinUsbDriver
Write-Host ("当前驱动状态 (android_winusb.inf): {0}" -f $(if ($hasDrv) { "已安装" } else { "未安装" }))

if ($CheckOnly -or $DryRun) {
    if ($DryRun) {
        Write-Host "=== 干跑预览模式（不会下载或安装驱动） ===" -ForegroundColor Yellow
        if (-not $hasDrv) {
            Write-Host "  # 将下载: $ZipUrl"
            Write-Host "  # 将解压至: $DrvDir"
            Write-Host "  # 将执行: pnputil.exe /add-driver <android_winusb.inf> /install"
            Write-Host "  # 将执行: pnputil.exe /scan-devices"
        }
    }
    if ($hasDrv) {
        Write-Host "[DRIVER_OK] 已检测到 Google Android WinUSB / Fastboot 驱动。" -ForegroundColor Green
    } else {
        Write-Host "[DRIVER_MISSING] 未检测到 android_winusb.inf，Fastboot 模式下可能出现黄色感叹号。" -ForegroundColor Yellow
    }
    exit 0
}

if ($hasDrv) {
    Write-Host "[DRIVER_OK] 已检测到 Google Android WinUSB / Fastboot 驱动，无需重复安装。" -ForegroundColor Green
    exit 0
}

if (-not (Test-IsAdmin)) {
    Write-Host "[错误] 安装 Google USB / Fastboot 驱动需要管理员权限！" -ForegroundColor Red
    Write-Host "[排查] 请在弹出的 UAC 提权窗口中点击「是」，或右键以管理员身份运行本脚本。" -ForegroundColor Yellow
    exit 5
}

New-Item -ItemType Directory -Force -Path $DrvDir | Out-Null
Write-Host "=== 正在下载 Google USB Driver (usb_driver_r13-windows.zip) ===" -ForegroundColor Cyan
try {
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    Invoke-WebRequest -Uri $ZipUrl -OutFile $ZipPath -UseBasicParsing
} catch {
    Write-Host "[错误] 下载 Google USB Driver 失败: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}

Write-Host "=== 正在解压并安装 android_winusb.inf ===" -ForegroundColor Cyan
try {
    Expand-Archive -LiteralPath $ZipPath -DestinationPath $DrvDir -Force
} catch {
    Write-Host "[错误] 解压驱动包失败: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
} finally {
    Remove-Item -LiteralPath $ZipPath -Force -ErrorAction SilentlyContinue
}

$inf = Get-ChildItem -LiteralPath $DrvDir -Recurse -Filter "android_winusb.inf" -File -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $inf) {
    Write-Host "[错误] 解压后未找到 android_winusb.inf！" -ForegroundColor Red
    exit 1
}

& pnputil.exe /add-driver $inf.FullName /install | Out-Host
$pnpRc = [int]$LASTEXITCODE
if ($pnpRc -notin @(0, 259, 3010)) {
    Write-Host "[错误] pnputil 安装驱动返回退出码 $pnpRc！" -ForegroundColor Red
    exit $pnpRc
}
& pnputil.exe /scan-devices | Out-Host

if (Test-AndroidWinUsbDriver) {
    Write-Host "[DRIVER_OK] Google Android WinUSB / Fastboot 驱动安装成功！" -ForegroundColor Green
    exit 0
}
Write-Host "[警告] 已调用 pnputil 安装，但暂未枚举到 android_winusb.inf，请在设备管理器中核实。" -ForegroundColor Yellow
exit 0
