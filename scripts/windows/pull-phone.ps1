param(
    [string]$OutDir = "",
    [string]$Serial = "",
    [switch]$DryRun,
    [switch]$AutoDownloadPlatformTools,
    [switch]$SkipFirmware,
    [switch]$Force,
    [switch]$Help
)

try {
    if (-not [Console]::IsOutputRedirected) { & "$env:SystemRoot\System32\chcp.com" 65001 > $null }
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [Console]::InputEncoding  = $utf8NoBom
    [Console]::OutputEncoding = $utf8NoBom
    $OutputEncoding           = $utf8NoBom
} catch {}
$env:WSL_UTF8             = "1"
$env:PYTHONUTF8           = "1"
$env:PYTHONIOENCODING     = "utf-8"
$ErrorActionPreference    = "Stop"

if ($Help) {
    Write-Host "一加 Ace 5 Pro (pkr110) 只读 Root-ADB 固件 / 设备树（FDT）拉取工具"
    Write-Host ""
    Write-Host "常用用法："
    Write-Host "  .\pull-phone.cmd                          # 若本地已有完整缓存则直接复用，否则只读拉取"
    Write-Host "  .\pull-phone.cmd -Force                   # 忽略本地缓存，强制重新从手机提取"
    Write-Host "  .\pull-phone.cmd -DryRun                  # 仅预览只读命令，不连接手机"
    Write-Host "  .\pull-phone.cmd -AutoDownloadPlatformTools"
    Write-Host ""
    Write-Host "安全保障："
    Write-Host "  - 100% 只读操作，绝不向手机任何分区写入数据。"
    Write-Host "  - 拉取的文件归属一加/高通及你本人设备，严禁上传或公开分享！"
    exit 0
}

$RepoRoot  = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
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
        Write-Host "[提示] 本地未检测到 adb.exe（DryRun 干跑模式使用占位符继续）。" -ForegroundColor Yellow
    } else {
        $doDl = $AutoDownloadPlatformTools.IsPresent
        if (-not $doDl) {
            $ans = Read-Host "未检测到 adb.exe，是否自动下载官方 Google platform-tools 到 tools\platform-tools？(Y/N)"
            $doDl = ($ans -match '^[Yy]')
        }
        if (-not $doDl) {
            Write-Host "[错误] 缺少 adb.exe。请安装 Android platform-tools 或加参数 -AutoDownloadPlatformTools。" -ForegroundColor Red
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

Write-Host "=== hakios-pkr110-ios26 手机只读拉取工具 ==="
Write-Host "ADB 工具 : $Adb"
Write-Host "输出目录 : $OutDir"
Write-Host "安全原则 : 100% 只读，绝不向手机任何分区写入数据。" -ForegroundColor Cyan

if ($DryRun) {
    Write-Host ""
    Write-Host "=== 干跑预览模式（不会向手机发送任何真实命令） ===" -ForegroundColor Yellow
    Write-Host "  $Adb $($SelArgs -join ' ') get-state"
    Write-Host "  $Adb $($SelArgs -join ' ') shell getprop ro.product.device"
    Write-Host "  $Adb $($SelArgs -join ' ') shell su -c 'id -u'"
    Write-Host "  # 只读拉取设备树: /sys/firmware/fdt -> inputs\pkr110.fdt"
    Write-Host "  # 只读拉取当前活动槽位分区: boot_<slot>、uefi_<slot>、xbl_<slot>"
    if (-not $SkipFirmware) {
        Write-Host "  # 只读打包拉取固件目录:"
        Write-Host "  #   /vendor/firmware_mnt/image、/vendor/firmware、/odm/firmware、"
        Write-Host "  #   /vendor/bt_firmware/image、/vendor/modem_firmware/image、"
        Write-Host "  #   /odm/etc/sensors/config、/mnt/vendor/persist/wlan、/odm/etc/acdbdata"
        Write-Host "  #   相机传感器标定: /odm/lib64/camera/com.qti.sensormodule.hummerFront.bin (或 /vendor/lib64/camera/)"
    }
    Write-Host "  # 若未加 -Force 且本地已有完整的 pkr110.fdt / SOURCE.txt / boot_*.img / uefi_*.img / firmware tar，将直接复用缓存"
    Write-Host "  # 后续可选: 使用 scripts\windows\extract-uefi-drivers.py 从 uefi_*.img 提取 DXE 驱动"
    exit 0
}

if (-not $Force) {
    $fdtPath = Join-Path $InputsDir "pkr110.fdt"
    $srcFile = Join-Path $OutDir "SOURCE.txt"
    $partDir = Join-Path $OutDir "partitions"
    $hasFdt  = (Test-Path $fdtPath) -and ((Get-Item $fdtPath).Length -ge 65536)
    $hasSrc  = (Test-Path $srcFile)
    $bootImgs = if (Test-Path $partDir) { @(Get-ChildItem -Path $partDir -Filter "boot_*.img" -File -ErrorAction SilentlyContinue | Where-Object { $_.Length -gt 0 }) } else { @() }
    $uefiImgs = if (Test-Path $partDir) { @(Get-ChildItem -Path $partDir -Filter "uefi_*.img" -File -ErrorAction SilentlyContinue | Where-Object { $_.Length -gt 0 }) } else { @() }
    $tars     = if (Test-Path $OutDir) { @(Get-ChildItem -Path $OutDir -Filter "*.tar" -File -ErrorAction SilentlyContinue | Where-Object { $_.Length -gt 0 }) } else { @() }
    $fwOk     = $SkipFirmware.IsPresent -or ($tars.Count -ge 3)
    if ($hasFdt -and $hasSrc -and ($bootImgs.Count -gt 0) -and ($uefiImgs.Count -gt 0) -and $fwOk) {
        $srcInfo = (Get-Content $srcFile -ErrorAction SilentlyContinue | Out-String).Trim() -replace "`r?`n", ", "
        Write-Host "[沿用缓存] 已检测到之前从手机提取的完整 FDT、分区与固件包（如需重新提取请加 -Force），直接复用！" -ForegroundColor Green
        Write-Host "  来源记录: $srcInfo"
        Write-Host "  FDT 大小: $((Get-Item $fdtPath).Length) 字节 | 固件包数量: $($tars.Count)"
        exit 0
    }
}

$state = (& $Adb @SelArgs get-state 2>&1 | Out-String).Trim()
if ($state -ne "device") {
    throw "未检测到在线安卓设备（状态='$state'）。请开启 USB 调试并在手机弹窗中点击允许。"
}
$uid = (& $Adb @SelArgs shell "su -c 'id -u'" 2>&1 | Out-String).Trim()
if ($uid -ne "0") {
    throw "未获得 Root ADB 权限（返回 '$uid'）。请在 Magisk/KernelSU/APatch 中为 Shell 授予 Root 权限。"
}

$dev = (& $Adb @SelArgs shell "getprop ro.product.device" 2>&1 | Out-String).Trim()
$slot = (& $Adb @SelArgs shell "getprop ro.boot.slot_suffix" 2>&1 | Out-String).Trim()
if ($slot -notin @("_a", "_b")) { throw "检测到异常活动槽位后缀: '$slot'" }
Write-Host "目标设备 : $dev（当前活动槽位: $slot）"

New-Item -ItemType Directory -Force -Path $InputsDir | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $OutDir "partitions") | Out-Null

function Pull-RootFile([string]$RemoteExpr, [string]$DestPath) {
    $tmp = "/data/local/tmp/pkr110_pull_tmp.bin"
    & $Adb @SelArgs shell "su -c '$RemoteExpr > $tmp && chmod 644 $tmp'" | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "手机端只读读取失败: $RemoteExpr" }
    & $Adb @SelArgs pull $tmp $DestPath | Out-Host
    $rc = $LASTEXITCODE
    & $Adb @SelArgs shell "rm -f $tmp" | Out-Null
    if ($rc -ne 0) { throw "adb pull 拉取失败: $DestPath" }
}

Write-Host "=== 正在拉取 /sys/firmware/fdt -> inputs\pkr110.fdt ==="
Pull-RootFile "cat /sys/firmware/fdt" (Join-Path $InputsDir "pkr110.fdt")

Write-Host "=== 正在只读拉取当前活动槽位关键分区 ==="
foreach ($base in @("boot", "uefi", "xbl")) {
    $part = "$base$slot"
    $exists = (& $Adb @SelArgs shell "su -c 'test -e /dev/block/by-name/$part && echo OK || echo NO'" | Out-String).Trim()
    if ($exists -eq "OK") {
        Write-Host "  正在导出 $part ..."
        Pull-RootFile "cat /dev/block/by-name/$part" (Join-Path $OutDir "partitions\$part.img")
    } else {
        Write-Host "  [跳过] 不存在 /dev/block/by-name/$part"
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
    Write-Host "=== 正在只读打包拉取固件目录 ==="
    foreach ($d in $fwDirs) {
        $rel = $d.TrimStart("/")
        $exists = (& $Adb @SelArgs shell "su -c 'test -d $d && echo OK || echo NO'" | Out-String).Trim()
        if ($exists -ne "OK") {
            Write-Host "  [跳过] $d"
            continue
        }
        $tag = ($rel -replace '/', '_') + ".tar"
        $destTar = Join-Path $OutDir $tag
        Write-Host "  正在打包 $d -> $tag"
        Pull-RootFile "tar -cf - -C / $rel" $destTar
    }
    $camDir = Join-Path $OutDir "camera"
    $camFile = "com.qti.sensormodule.hummerFront.bin"
    $camSrc = ""
    foreach ($cand in @("/odm/lib64/camera/$camFile", "/vendor/lib64/camera/$camFile")) {
        $exists = (& $Adb @SelArgs shell "su -c 'test -f $cand && echo OK || echo NO'" | Out-String).Trim()
        if ($exists -eq "OK") { $camSrc = $cand; break }
    }
    if ($camSrc) {
        New-Item -ItemType Directory -Force -Path $camDir | Out-Null
        Write-Host "  正在拉取相机传感器模块 $camSrc -> camera\$camFile"
        Pull-RootFile "cat $camSrc" (Join-Path $camDir $camFile)
    } else {
        Write-Host "  [跳过] 未在 /odm/lib64/camera 或 /vendor/lib64/camera 找到 $camFile"
    }
}

"device=$dev`nslot=$slot`npulled=$(Get-Date -Format o)" | Set-Content -Path (Join-Path $OutDir "SOURCE.txt") -Encoding ASCII
Write-Host "[完成] 只读拉取结束: $OutDir" -ForegroundColor Green
Write-Host "[重要提醒] 严禁提交或外传 inputs\phone-pull\ 与 inputs\pkr110.fdt！" -ForegroundColor Yellow
exit 0
