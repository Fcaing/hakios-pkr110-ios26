param(
    [string]$OutDir = "",
    [string]$Serial = "",
    [switch]$DryRun,
    [switch]$AutoDownloadPlatformTools,
    [switch]$SkipFirmware,
    [switch]$Help
)

[Console]::InputEncoding  = [System.Text.Encoding]::UTF8
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding           = [System.Text.Encoding]::UTF8
$ErrorActionPreference    = "Stop"

if ($Help) {
    Write-Host "一加 Ace 5 Pro (pkr110) 只读 Root-ADB 固件 / 设备树（FDT）拉取工具"
    Write-Host ""
    Write-Host "常用用法："
    Write-Host "  .\pull-phone.cmd                          # 只读拉取到 inputs\phone-pull\ 与 inputs\pkr110.fdt"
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
    }
    Write-Host "  # 后续可选: 使用 scripts\windows\extract-uefi-drivers.py 从 uefi_*.img 提取 DXE 驱动"
    exit 0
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
}

"device=$dev`nslot=$slot`npulled=$(Get-Date -Format o)" | Set-Content -Path (Join-Path $OutDir "SOURCE.txt") -Encoding ASCII
Write-Host "[完成] 只读拉取结束: $OutDir" -ForegroundColor Green
Write-Host "[重要提醒] 严禁提交或外传 inputs\phone-pull\ 与 inputs\pkr110.fdt！" -ForegroundColor Yellow
exit 0
