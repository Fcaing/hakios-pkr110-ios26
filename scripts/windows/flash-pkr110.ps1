param(
    [ValidateSet("ramboot", "flash-b", "switch-android")]
    [string]$Mode = "ramboot",
    [string]$Image = "",
    [string]$Serial = "",
    [switch]$FromAdb,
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
    Write-Host "一加 Ace 5 Pro (pkr110) iOS 26 安全 RAM-boot 启动 / boot_b 刷写 / 切回安卓工具"
    Write-Host ""
    Write-Host "常用用法："
    Write-Host "  .\ramboot.cmd [镜像.img]             # 内存无损启动 iOS 26（不动 boot_a 与 boot_b，强烈推荐）"
    Write-Host "  .\flash-bootb.cmd [镜像.img]         # 仅刷入 boot_b 并切换到 b 槽位（永不动原厂 boot_a）"
    Write-Host "  .\switch-android.cmd                 # 一键切回 a 槽位（原厂安卓）并重启"
    Write-Host ""
    Write-Host "可选参数："
    Write-Host "  -Image <路径>                  指定镜像路径（默认 out\boot-ios-pkr110-stage58i.img）"
    Write-Host "  -Serial <序列号>               多台设备连接时指定 Fastboot 设备序列号"
    Write-Host "  -FromAdb                       先从安卓通过 'adb reboot bootloader' 自动重启到 Fastboot"
    Write-Host "  -Force                         flash-b 模式跳过 YES 确认提示"
    Write-Host "  -DryRun                        仅预览将要执行的命令，不操作手机"
    Write-Host "  -AutoDownloadPlatformTools     缺少 fastboot/adb 时自动下载官方 Google platform-tools"
    exit 0
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$ToolsPt  = Join-Path $RepoRoot "tools\platform-tools"
$ExpectedBytes = 100663296L # 96 MiB

if ([string]::IsNullOrWhiteSpace($Image)) {
    $Image = Join-Path $RepoRoot "out\boot-ios-pkr110-stage58i.img"
}

function Find-Tool([string]$Name) {
    $cmd = Get-Command "$Name.exe" -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $cands = @(
        (Join-Path $ToolsPt "$Name.exe"),
        (Join-Path $env:LOCALAPPDATA "Android\Sdk\platform-tools\$Name.exe"),
        "C:\platform-tools\$Name.exe"
    )
    foreach ($c in $cands) {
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
            $ans = Read-Host "未检测到 fastboot.exe，是否自动下载官方 Google platform-tools 到 tools\platform-tools？(Y/N)"
            $doDl = ($ans -match '^[Yy]')
        }
        if (-not $doDl) {
            Write-Host "[错误] 缺少 fastboot.exe。请安装 Android platform-tools 或加参数 -AutoDownloadPlatformTools。" -ForegroundColor Red
            exit 2
        }
        New-Item -ItemType Directory -Force -Path $ToolsPt | Out-Null
        $zip = Join-Path $RepoRoot "tools\platform-tools-latest-windows.zip"
        Write-Host "=== 正在下载官方 Google platform-tools... ==="
        Invoke-WebRequest -Uri "https://dl.google.com/android/repository/platform-tools-latest-windows.zip" -OutFile $zip
        Expand-Archive -Path $zip -DestinationPath (Join-Path $RepoRoot "tools") -Force
        Remove-Item -Force $zip
        $Fastboot = Find-Tool "fastboot"
        $Adb = Find-Tool "adb"
        if (-not $Fastboot) {
            Write-Host "[错误] 下载完成但未找到 fastboot.exe，请手动解压 platform-tools。" -ForegroundColor Red
            exit 3
        }
    }
}

$SelArgs = @()
if (-not [string]::IsNullOrWhiteSpace($Serial)) {
    $SelArgs = @("-s", $Serial)
}

Write-Host "=== hakios-pkr110-ios26 启动与刷写工具 ==="
Write-Host "运行模式 : $Mode"
Write-Host "Fastboot : $Fastboot"
Write-Host "安全原则 : 本脚本永不修改原厂 boot_a（安卓）分区。" -ForegroundColor Cyan

if ($Mode -ne "switch-android") {
    if (-not (Test-Path $Image)) {
        Write-Host "[错误] 找不到启动镜像: $Image" -ForegroundColor Red
        Write-Host "[排查] 请先用 .\build.cmd 构建（需准备好 inputs\），或拖放 .img 文件到脚本图标上。"
        exit 4
    }
    $imgItem = Get-Item $Image
    $sha = (Get-FileHash -Algorithm SHA256 -Path $imgItem.FullName).Hash
    Write-Host "镜像路径 : $($imgItem.FullName)"
    Write-Host "镜像大小 : $($imgItem.Length) 字节"
    Write-Host "SHA-256  : $sha"
    if ($imgItem.Length -ne $ExpectedBytes) {
        Write-Host "[错误] 启动镜像必须严格为 96 MiB ($ExpectedBytes 字节)，当前为 $($imgItem.Length) 字节！" -ForegroundColor Red
        Write-Host "[排查] 请勿传入 standalone-payload*.bin 或未打包完的半成品镜像。"
        exit 5
    }
}

if ($DryRun) {
    Write-Host ""
    Write-Host "=== 干跑预览模式（不会向手机发送任何真实命令） ===" -ForegroundColor Yellow
    if ($FromAdb) {
        Write-Host "  adb reboot bootloader"
    }
    switch ($Mode) {
        "ramboot" {
            Write-Host "  $Fastboot $($SelArgs -join ' ') boot `"$Image`""
            Write-Host "  # 等待 28 秒完成 XNU USB Dual-CDC 枚举后再执行被动探测: hot.py --port COM5 ping"
        }
        "flash-b" {
            Write-Host "  $Fastboot $($SelArgs -join ' ') flash boot_b `"$Image`""
            Write-Host "  $Fastboot $($SelArgs -join ' ') set_active b"
            Write-Host "  $Fastboot $($SelArgs -join ' ') reboot"
        }
        "switch-android" {
            Write-Host "  $Fastboot $($SelArgs -join ' ') set_active a"
            Write-Host "  $Fastboot $($SelArgs -join ' ') reboot"
        }
    }
    exit 0
}

if ($FromAdb -and $Adb) {
    Write-Host "=== 正在通过 adb 将手机重启到 Fastboot 模式 ==="
    & $Adb reboot bootloader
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
    Write-Host "[错误] 未检测到任何 Fastboot 设备！" -ForegroundColor Red
    Write-Host "[排查] 1) 请同时按住 音量减 + 电源键 进入 Fastboot；"
    Write-Host "       2) 若设备管理器中出现黄色感叹号，请安装 Google USB/Bootloader 驱动（或运行 scripts\windows\fix-fastboot-driver.sh）。"
    exit 6
}

switch ($Mode) {
    "ramboot" {
        Write-Host "=== 正在内存无损启动 iOS 26（boot_a 与 boot_b 均保持不变） ===" -ForegroundColor Green
        & $Fastboot @SelArgs boot $Image
        if ($LASTEXITCODE -ne 0) {
            Write-Host "[错误] fastboot boot 失败（退出码 $LASTEXITCODE）。请确认当前为 ABL Fastboot 而非 xnuloader。" -ForegroundColor Red
            exit $LASTEXITCODE
        }
        Write-Host "=== 正在等待 28 秒让 XNU 完成 USB Dual-CDC 枚举（请勿提前轮询）... ==="
        Start-Sleep -Seconds 28
        $hot = Join-Path $RepoRoot "scripts\windows\hot.py"
        if (Test-Path $hot) {
            Write-Host "=== 正在被动探测 COM5 hotd 存活状态 ==="
            & python $hot --port COM5 ping
        }
        Write-Host "[完成] RAM-boot 启动指令已发送。如未进桌面请抓 COM4 串口日志排查。" -ForegroundColor Green
    }
    "flash-b" {
        if (-not $Force) {
            Write-Host ""
            Write-Host "【注意】即将把镜像仅刷入 boot_b，并将活动槽位切换为 b。" -ForegroundColor Yellow
            Write-Host "        原厂 boot_a（安卓）不会被修改。请切换为英文输入法！" -ForegroundColor Yellow
            $confirm = Read-Host "请输入大写英文 YES 确认继续（其他任意输入取消）"
            if ($confirm -ne "YES") {
                Write-Host "已安全取消，未做任何写入。"
                exit 0
            }
        }
        & $Fastboot @SelArgs flash boot_b $Image
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        & $Fastboot @SelArgs set_active b
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        & $Fastboot @SelArgs reboot
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        Write-Host "[完成] 已刷入 boot_b 并激活槽位 b 重启。随时可通过 switch-android.cmd 切回原厂安卓。" -ForegroundColor Green
    }
    "switch-android" {
        & $Fastboot @SelArgs set_active a
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        & $Fastboot @SelArgs reboot
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        Write-Host "[完成] 已将活动槽位切回 a（原厂安卓）并重启。" -ForegroundColor Green
    }
}
exit 0
