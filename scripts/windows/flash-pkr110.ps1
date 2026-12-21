param(
    [ValidateSet("ramboot", "flash-opposite", "flash-b", "switch-android", "flash-twrp")]
    [string]$Mode = "ramboot",
    [string]$Image = "",
    [string]$TwrpImage = "",
    [ValidateSet("", "a", "b")]
    [string]$AndroidSlot = "",
    [string]$Serial = "",
    [switch]$FromAdb,
    [switch]$BootOnly,
    [switch]$Force,
    [switch]$DryRun,
    [switch]$AutoDownloadPlatformTools,
    [switch]$Help
)

[Console]::InputEncoding  = [System.Text.Encoding]::UTF8
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding           = [System.Text.Encoding]::UTF8
$ErrorActionPreference    = "Stop"

if ($Help) {
    Write-Host "一加 Ace 5 Pro (pkr110) iOS 26 启动 / 动态对侧槽位刷写 / TWRP 刷入工具"
    Write-Host ""
    Write-Host "支持模式 (-Mode)："
    Write-Host "  ramboot         内存无损启动 iOS 26（不动任何槽位，首选推荐）"
    Write-Host "  flash-opposite  自动识别当前安卓槽位（a 或 b），仅刷入对侧槽位 boot_<对侧>"
    Write-Host "  switch-android  读取 backups\android-slot.txt 并切回原厂安卓真实槽位"
    Write-Host "  flash-twrp      临时启动 (-BootOnly) 或刷入 recovery_<安卓槽位> 并进 TWRP"
    Write-Host "  flash-b         兼容旧模式：等同于指定对侧槽位（若安卓在 b 会自动拒绝误覆盖）"
    exit 0
}

$RepoRoot      = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$ToolsPt       = Join-Path $RepoRoot "tools\platform-tools"
$SlotRecord    = Join-Path $RepoRoot "backups\android-slot.txt"
$ExpectedBytes = 100663296L # 96 MiB

if ([string]::IsNullOrWhiteSpace($Image)) {
    $Image = Join-Path $RepoRoot "out\boot-ios-pkr110-stage58i.img"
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

$Fastboot = Find-Tool "fastboot"
$Adb      = Find-Tool "adb"

if (-not $Fastboot) {
    if ($DryRun) {
        $Fastboot = "<fastboot.exe>"
        Write-Host "[提示] 本地未检测到 fastboot.exe（DryRun 干跑模式使用占位符继续）。" -ForegroundColor Yellow
    } else {
        $doDl = $AutoDownloadPlatformTools.IsPresent
        if (-not $doDl) {
            $ans = Read-Host "未检测到 fastboot.exe，是否自动下载官方 Google platform-tools？(Y/N)"
            $doDl = ($ans -match '^[Yy]')
        }
        if (-not $doDl) { throw "缺少 fastboot.exe，请安装 platform-tools 或加参数 -AutoDownloadPlatformTools。" }
        New-Item -ItemType Directory -Force -Path $ToolsPt | Out-Null
        $zip = Join-Path $RepoRoot "tools\platform-tools-latest-windows.zip"
        Invoke-WebRequest -Uri "https://dl.google.com/android/repository/platform-tools-latest-windows.zip" -OutFile $zip
        Expand-Archive -Path $zip -DestinationPath (Join-Path $RepoRoot "tools") -Force
        Remove-Item -Force $zip
        $Fastboot = Find-Tool "fastboot"
        $Adb = Find-Tool "adb"
    }
}

$SelArgs = @()
if (-not [string]::IsNullOrWhiteSpace($Serial)) { $SelArgs = @("-s", $Serial) }

function Resolve-AndroidSlot {
    if (-not [string]::IsNullOrWhiteSpace($AndroidSlot)) {
        return $AndroidSlot.ToLower()
    }
    if (Test-Path $SlotRecord) {
        $saved = (Get-Content $SlotRecord -ErrorAction SilentlyContinue | Out-String).Trim().ToLower()
        if ($saved -in @("a", "b")) { return $saved }
    }
    if ($Adb -and -not $DryRun) {
        $st = (& $Adb @SelArgs get-state 2>$null | Out-String).Trim()
        if ($st -eq "device") {
            $sfx = (& $Adb @SelArgs shell getprop ro.boot.slot_suffix 2>$null | Out-String).Trim().ToLower()
            if ($sfx -eq "_a" -or $sfx -eq "_b") {
                $slot = $sfx.TrimStart("_")
                New-Item -ItemType Directory -Force -Path (Split-Path $SlotRecord -Parent) | Out-Null
                $slot | Set-Content -Path $SlotRecord -Encoding ASCII
                return $slot
            }
        }
    }
    if ($Fastboot -and $Fastboot -ne "<fastboot.exe>" -and -not $DryRun) {
        $raw = (& $Fastboot @SelArgs getvar current-slot 2>&1 | Out-String)
        if ($raw -match 'current-slot:\s*([abAB])') {
            $slot = $Matches[1].ToLower()
            New-Item -ItemType Directory -Force -Path (Split-Path $SlotRecord -Parent) | Out-Null
            $slot | Set-Content -Path $SlotRecord -Encoding ASCII
            return $slot
        }
    }
    return "a"
}

$DetectedAndroidSlot = Resolve-AndroidSlot
$OppositeSlot = if ($DetectedAndroidSlot -eq "a") { "b" } else { "a" }

Write-Host "=== hakios-pkr110-ios26 启动与动态槽位刷写工具 ==="
Write-Host "运行模式     : $Mode"
Write-Host "Fastboot     : $Fastboot"
Write-Host "原厂安卓槽位 : Slot $DetectedAndroidSlot（永久保护，绝不修改 boot_$DetectedAndroidSlot）" -ForegroundColor Cyan
Write-Host "iOS 对侧槽位 : Slot $OppositeSlot（boot_$OppositeSlot）" -ForegroundColor Green

if ($Mode -eq "flash-b" -and $DetectedAndroidSlot -eq "b") {
    throw "【安全拦截】当前检测到原厂安卓就在 Slot b！已拒绝 flash-b，请使用 -Mode flash-opposite（刷入对侧 boot_a）。"
}

if ($Mode -in @("ramboot", "flash-opposite", "flash-b")) {
    if (-not (Test-Path $Image)) {
        if ($DryRun) {
            Write-Host "[提示] 镜像尚未生成（DryRun 继续预览）: $Image" -ForegroundColor Yellow
        } else {
            throw "找不到启动镜像: $Image。请先编译或传入 -Image <路径>。"
        }
    } else {
        $imgItem = Get-Item $Image
        $sha = (Get-FileHash -Algorithm SHA256 -Path $imgItem.FullName).Hash
        Write-Host "镜像路径     : $($imgItem.FullName)"
        Write-Host "镜像大小     : $($imgItem.Length) 字节"
        Write-Host "SHA-256      : $sha"
        if ($imgItem.Length -ne $ExpectedBytes) {
            throw "启动镜像必须严格为 96 MiB ($ExpectedBytes 字节)，当前为 $($imgItem.Length) 字节！"
        }
    }
}

if ($Mode -eq "flash-twrp") {
    if ([string]::IsNullOrWhiteSpace($TwrpImage)) {
        $foundTwrp = Get-ChildItem -Path (Join-Path $RepoRoot "inputs") -Filter "*twrp*.img" -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($foundTwrp) { $TwrpImage = $foundTwrp.FullName }
    }
    if ([string]::IsNullOrWhiteSpace($TwrpImage) -or (-not (Test-Path $TwrpImage) -and -not $DryRun)) {
        throw "未找到 TWRP 镜像！请传入 -TwrpImage <路径> 或将 *twrp*.img 放入 inputs\。"
    }
    Write-Host "TWRP 镜像    : $TwrpImage（BootOnly=$BootOnly）"
}

if ($DryRun) {
    Write-Host ""
    Write-Host "=== 干跑预览模式（不会向手机发送任何真实命令） ===" -ForegroundColor Yellow
    if ($FromAdb) { Write-Host "  adb reboot bootloader" }
    switch ($Mode) {
        "ramboot" {
            Write-Host "  $Fastboot $($SelArgs -join ' ') boot `"$Image`""
            Write-Host "  # 等待 28 秒后被动探测 COM5 hotd"
        }
        { $_ -in @("flash-opposite", "flash-b") } {
            Write-Host "  # 原厂保护校验: 绝不修改 boot_$DetectedAndroidSlot"
            Write-Host "  $Fastboot $($SelArgs -join ' ') flash boot_$OppositeSlot `"$Image`""
            Write-Host "  $Fastboot $($SelArgs -join ' ') set_active $OppositeSlot"
            Write-Host "  $Fastboot $($SelArgs -join ' ') reboot"
        }
        "switch-android" {
            Write-Host "  $Fastboot $($SelArgs -join ' ') set_active $DetectedAndroidSlot"
            Write-Host "  $Fastboot $($SelArgs -join ' ') reboot"
        }
        "flash-twrp" {
            if ($BootOnly) {
                Write-Host "  $Fastboot $($SelArgs -join ' ') boot `"$TwrpImage`""
            } else {
                Write-Host "  $Fastboot $($SelArgs -join ' ') flash recovery_$DetectedAndroidSlot `"$TwrpImage`""
                Write-Host "  $Fastboot $($SelArgs -join ' ') reboot recovery"
            }
        }
    }
    exit 0
}

if ($FromAdb -and $Adb) {
    Write-Host "=== 正在通过 adb 将手机重启到 Fastboot 模式 ==="
    & $Adb @SelArgs reboot bootloader
    Start-Sleep -Seconds 5
}

$devs = (& $Fastboot devices 2>&1 | Out-String)
Write-Host "当前 fastboot 设备:`n$devs"
if ($devs -match 'xnuloader') {
    Write-Host "=== 检测到手机处于 xnuloader fastboot，正在重启回 ABL fastboot... ==="
    & $Fastboot -s xnuloader reboot-bootloader
    Start-Sleep -Seconds 4
    $devs = (& $Fastboot devices 2>&1 | Out-String)
}
if ([string]::IsNullOrWhiteSpace($devs.Trim())) {
    throw "未检测到任何 Fastboot 设备！请按住 音量减 + 电源键 进入 Fastboot，或检查 Windows USB 驱动。"
}

switch ($Mode) {
    "ramboot" {
        Write-Host "=== 正在内存无损启动 iOS 26（boot_a 与 boot_b 均保持不变） ===" -ForegroundColor Green
        & $Fastboot @SelArgs boot $Image
        if ($LASTEXITCODE -ne 0) { throw "fastboot boot 失败（退出码 $LASTEXITCODE）。" }
        Write-Host "=== 正在等待 28 秒让 XNU 完成 USB Dual-CDC 枚举... ==="
        Start-Sleep -Seconds 28
        $hot = Join-Path $RepoRoot "scripts\windows\hot.py"
        if (Test-Path $hot) { & python $hot --port COM5 ping }
        Write-Host "[完成] RAM-boot 启动指令已发送。" -ForegroundColor Green
    }
    { $_ -in @("flash-opposite", "flash-b") } {
        if (-not $Force) {
            Write-Host ""
            Write-Host "【注意】原厂安卓位于 Slot $DetectedAndroidSlot（永久保护，绝不修改 boot_$DetectedAndroidSlot）。" -ForegroundColor Cyan
            Write-Host "        即将把 iOS 26 刷入对侧槽位 boot_$OppositeSlot 并切换活动槽位至 $OppositeSlot！" -ForegroundColor Yellow
            $confirm = Read-Host "请切换英文输入法输入大写 YES 确认继续（其他任意输入取消）"
            if ($confirm -ne "YES") { Write-Host "已安全取消。"; exit 0 }
        }
        & $Fastboot @SelArgs flash "boot_$OppositeSlot" $Image
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        & $Fastboot @SelArgs set_active $OppositeSlot
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        & $Fastboot @SelArgs reboot
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        Write-Host "[完成] 已刷入对侧槽位 boot_$OppositeSlot 并激活 Slot $OppositeSlot 重启。" -ForegroundColor Green
    }
    "switch-android" {
        Write-Host "=== 正在切回原厂安卓槽位 Slot $DetectedAndroidSlot ===" -ForegroundColor Green
        & $Fastboot @SelArgs set_active $DetectedAndroidSlot
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        & $Fastboot @SelArgs reboot
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        Write-Host "[完成] 已切回原厂安卓 Slot $DetectedAndroidSlot 并重启。" -ForegroundColor Green
    }
    "flash-twrp" {
        if ($BootOnly) {
            Write-Host "=== 正在临时内存启动 TWRP（不覆盖原厂 Recovery） ===" -ForegroundColor Green
            & $Fastboot @SelArgs boot $TwrpImage
            if ($LASTEXITCODE -ne 0) { throw "fastboot boot TWRP 失败（退出码 $LASTEXITCODE）。" }
            Write-Host "[完成] 已发送 TWRP 临时启动指令。进入 TWRP 后请解密 /data 并关闭 MTP！" -ForegroundColor Cyan
        } else {
            if (-not $Force) {
                Write-Host ""
                Write-Host "【注意】即将把 TWRP 刷入 recovery_$DetectedAndroidSlot 并重启进入 TWRP。" -ForegroundColor Yellow
                $confirm = Read-Host "请切换英文输入法输入大写 YES 确认继续（其他任意输入取消）"
                if ($confirm -ne "YES") { Write-Host "已安全取消。"; exit 0 }
            }
            & $Fastboot @SelArgs flash "recovery_$DetectedAndroidSlot" $TwrpImage
            if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
            & $Fastboot @SelArgs reboot recovery
            if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
            Write-Host "[完成] 已刷入 recovery_$DetectedAndroidSlot 并重启进入 TWRP！请在界面解密 /data 并关闭 MTP。" -ForegroundColor Green
        }
    }
}
exit 0
