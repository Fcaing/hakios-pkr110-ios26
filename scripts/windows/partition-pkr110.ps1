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
    [switch]$Force,
    [switch]$AutoDownloadPlatformTools,
    [switch]$Help
)

[Console]::InputEncoding  = [System.Text.Encoding]::UTF8
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding           = [System.Text.Encoding]::UTF8
$ErrorActionPreference    = "Stop"

if ($Help) {
    Write-Host "一加 Ace 5 Pro (pkr110) GPT 备份、TWRP 无损缩容与原厂还原工具"
    Write-Host ""
    Write-Host "常用用法："
    Write-Host "  .\backup-gpt.cmd                                  # 只读备份 sda GPT 与校准分区（TWRP 或 Root 安卓均可）"
    Write-Host "  .\partition-ios.cmd [-IosGib 64] [-DryRun]        # TWRP 在线无损缩容 F2FS 并改 GPT（保留安卓数据！）"
    Write-Host "  .\restore-stock.cmd -BackupDir <目录> [-DryRun]   # 校验并写回原厂 GPT（仅移 iOS 分区，保留安卓数据）"
    Write-Host ""
    Write-Host "安全保障："
    Write-Host "  - backup 模式 100% 只读，不向手机写入任何字节。"
    Write-Host "  - partition 模式走 TWRP + F2FS_IOC_RESIZE_FS 无损缩容：保留安卓应用与数据，无需格式化。"
    Write-Host "  - 本脚本永不修改原厂 boot_a（安卓）分区。"
    Write-Host "  - partition 模式须输入：yes（不区分大小写）"
    Write-Host "  - restore   模式须英文逐字输入：RESTORE STOCK"
    exit 0
}

$RepoRoot    = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$ToolsPt     = Join-Path $RepoRoot "tools\platform-tools"
$GptTool     = Join-Path $RepoRoot "scripts\wsl\pkr110_gpt_tool.py"
$ShrinkBuild = Join-Path $RepoRoot "scripts\wsl\build_f2fs_shrink.sh"

if ([string]::IsNullOrWhiteSpace($BackupDir)) {
    $stamp = Get-Date -Format "yyyyMMdd-HHmmss"
    $BackupDir = Join-Path $RepoRoot "backups\gpt-$stamp"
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
        Write-Host "[提示] 本地未检测到 adb/fastboot（DryRun 干跑模式使用占位符继续）。" -ForegroundColor Yellow
        return @("<adb.exe>", "<fastboot.exe>")
    }
    $doDl = $AutoDownloadPlatformTools.IsPresent
    if (-not $doDl) {
        $ans = Read-Host "未检测到 adb/fastboot，是否自动下载官方 Google platform-tools 到 tools\platform-tools？(Y/N)"
        $doDl = ($ans -match '^[Yy]')
    }
    if (-not $doDl) {
        throw "缺少 adb.exe 与 fastboot.exe。请安装 Android platform-tools 或加参数 -AutoDownloadPlatformTools。"
    }
    New-Item -ItemType Directory -Force -Path $ToolsPt | Out-Null
    $zip = Join-Path $RepoRoot "tools\platform-tools-latest-windows.zip"
    Invoke-WebRequest -Uri "https://dl.google.com/android/repository/platform-tools-latest-windows.zip" -OutFile $zip
    Expand-Archive -Path $zip -DestinationPath (Join-Path $RepoRoot "tools") -Force
    Remove-Item -Force $zip
    return @((Find-Tool "adb"), (Find-Tool "fastboot"))
}

$pair     = Ensure-PlatformTools
$Adb      = $pair[0]
$Fastboot = $pair[1]
$SelArgs  = @()
if (-not [string]::IsNullOrWhiteSpace($Serial)) { $SelArgs = @("-s", $Serial) }

Write-Host "=== hakios-pkr110-ios26 GPT 分区、TWRP 无损缩容与原厂还原工具 ==="
Write-Host "运行模式 : $Mode"
Write-Host "备份目录 : $BackupDir"
Write-Host "安全原则 : 正常 TWRP 流程保留安卓数据无需格式化；永不修改原厂 boot_a。" -ForegroundColor Cyan

if ($DryRun) {
    Write-Host ""
    Write-Host "=== 干跑预览模式（不会向手机发送任何命令，也不会修改任何分区） ===" -ForegroundColor Yellow
    switch ($Mode) {
        "backup" {
            Write-Host "  # 自动适配 TWRP Root ADB 或 Android su -c Root ADB（100% 只读）"
            Write-Host "  # 只读导出 gpt-primary.live (24 KiB)、gpt-backup.live (20 KiB)"
            Write-Host "  # 只读导出关键校准分区: persist、modemst1、modemst2、fsg、fsc"
            Write-Host "  # 生成 SHA256SUMS.txt 并调用 pkr110_gpt_tool.py verify-backup 校验"
        }
        "partition" {
            Write-Host "  # 1. 校验手机处于兼容 TWRP Recovery 且 /data 已解密读写挂载、MTP 已关闭"
            Write-Host "  # 2. WSL 调用 scripts/wsl/build_f2fs_shrink.sh 编译静态 AArch64 f2fs-shrink（保留安卓数据！）"
            Write-Host "  # 3. 推送 /tmp/f2fs-shrink 并执行 probe 读取当前 F2FS 块数与可用空间"
            Write-Host "  # 4. 调用 pkr110_gpt_tool.py carve --ios-gib $IosGib --darwin-gib $DarwinGib --nvram-mib $NvramMib --min-android-gib $MinAndroidGib"
            Write-Host "  # 5. 中文提示后输入: yes（不区分大小写）"
            Write-Host "  # 6. 在线无损缩容: /tmp/f2fs-shrink shrink -> 干净卸载 /data -> /tmp/f2fs-shrink offline 复验"
            Write-Host "  # 7. 立即写回 gpt-primary.new 与 gpt-backup.new 并 sync（写前绝不重启！）"
            Write-Host "  # 8. 直接重启回安卓，原有应用与数据完好保留，无需格式化！"
        }
        "restore" {
            Write-Host "  # 1. 校验 $BackupDir 中的 SHA256SUMS.txt 与 pkr110_gpt_tool.py verify-backup"
            Write-Host "  # 2. 英文逐字输入: RESTORE STOCK"
            Write-Host "  # 3. 写回原始 gpt-primary.live 与 gpt-backup.live 到 /dev/block/sda 并 sync"
            Write-Host "  # 4. 仅移除 iOS darwin* 分区，保留安卓数据无需格式化；重启后安卓自动扩回满容量"
        }
    }
    exit 0
}

$script:IsRootShell = $false

function Invoke-RootShell([string]$Cmd) {
    if ($script:IsRootShell) {
        return (& $Adb @SelArgs shell $Cmd)
    }
    return (& $Adb @SelArgs shell "su -c '$Cmd'")
}

function Invoke-NativeQuiet([string]$Exe, [string[]]$ArgList) {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $raw = & $Exe @ArgList 2>&1
        $lines = @($raw | ForEach-Object { "$_" } | Where-Object { $_ -notmatch '^\*\s*daemon\s' })
        return ($lines -join "`n").Trim()
    } finally {
        $ErrorActionPreference = $prev
    }
}

function Ensure-RootAdb([switch]$RequireTwpr) {
    $state = Invoke-NativeQuiet $Adb ($SelArgs + @("get-state"))
    if ($state -notin @("device", "recovery")) {
        throw "未检测到在线 ADB 设备（状态='$state'）。请检查数据线连接、USB 调试或 TWRP 模式。"
    }
    $directUid = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "id -u"))
    if ($directUid -eq "0") {
        $script:IsRootShell = $true
    } else {
        $suUid = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "su -c 'id -u'"))
        if ($suUid -ne "0") {
            Write-Host ""
            Write-Host "【错误】ADB 未获得 Root 权限（直接 uid='$directUid', su 返回='$suUid'）。" -ForegroundColor Red
            Write-Host "请先开启 ADB Root 权限（Shell / UID 2000）后再重试：" -ForegroundColor Yellow
            Write-Host "  • KernelSU / SukiSU：打开管理器 → 超级用户 → 右上角勾选「显示系统应用」→ 找到 Shell (UID 2000) → 打开开关"
            Write-Host "  • Magisk：打开 Magisk → 超级用户 → 找到 Shell (UID 2000) 并打开开关（留意手机授权弹窗）"
            Write-Host "  • APatch：打开 APatch → 超级用户 → 显示系统应用 → 找到 Shell (UID 2000) 并授权"
            Write-Host "  • TWRP 备选：也可先进入已解密的 TWRP Recovery（自带直接 Root ADB，uid=0）后再运行本脚本"
            throw "ADB 未取得 Root 权限（直接 uid='$directUid', su uid='$suUid'）。请按上述步骤授予 Shell Root 权限或进入 TWRP。"
        }
        $script:IsRootShell = $false
    }
    if ($RequireTwpr) {
        $twrp = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "getprop ro.twrp.version"))
        if ($state -ne "recovery" -or [string]::IsNullOrWhiteSpace($twrp)) {
            throw "无损 F2FS 缩容必须在兼容的 TWRP Recovery 中执行（当前 ADB 状态='$state', ro.twrp.version='$twrp'）！请先重启进 TWRP、解密 /data 并关闭 MTP。"
        }
    }
}

function Save-FileFromAdb([string]$RemoteCmd, [string]$OutPath) {
    $tmpRemote = if ($script:IsRootShell) { "/tmp/pkr110_gpt_tmp.bin" } else { "/data/local/tmp/pkr110_gpt_tmp.bin" }
    Invoke-RootShell "$RemoteCmd > $tmpRemote && chmod 644 $tmpRemote" | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "手机端只读导出失败: $RemoteCmd" }
    & $Adb @SelArgs pull $tmpRemote $OutPath | Out-Host
    $pullRc = $LASTEXITCODE
    Invoke-RootShell "rm -f $tmpRemote" | Out-Null
    if ($pullRc -ne 0) { throw "adb pull 拉取失败: $OutPath" }
}

function Backup-PhoneGpt([string]$TargetDir) {
    Ensure-RootAdb
    New-Item -ItemType Directory -Force -Path $TargetDir | Out-Null

    $bs = 4096L
    $sz512 = (Invoke-RootShell "blockdev --getsz /dev/block/sda" | Out-String).Trim()
    if ($sz512 -notmatch '^\d+$') { throw "查询 /dev/block/sda 容量失败: $sz512" }
    $totalBytes = [int64]$sz512 * 512L
    $totalBlocks4k = [int64]($totalBytes / $bs)
    $backSkip = $totalBlocks4k - 5L

    $sfx = (& $Adb @SelArgs shell "getprop ro.boot.slot_suffix" 2>$null | Out-String).Trim().ToLower()
    if ($sfx -eq "_a" -or $sfx -eq "_b") {
        $aSlot = $sfx.TrimStart("_")
        $slotFile = Join-Path $RepoRoot "backups\android-slot.txt"
        New-Item -ItemType Directory -Force -Path (Split-Path $slotFile -Parent) | Out-Null
        $aSlot | Set-Content -Path $slotFile -Encoding ASCII
        Write-Host "已记录原厂安卓槽位: Slot $aSlot -> backups\android-slot.txt"
    }
    Write-Host "=== 正在只读备份 /dev/block/sda GPT（总计 $totalBlocks4k 个 4 KiB 块） ==="
    Save-FileFromAdb "dd if=/dev/block/sda bs=4096 count=6" (Join-Path $TargetDir "gpt-primary.live")
    Save-FileFromAdb "dd if=/dev/block/sda bs=4096 skip=$backSkip count=5" (Join-Path $TargetDir "gpt-backup.live")
    "$totalBlocks4k" | Set-Content -Path (Join-Path $TargetDir "sda-blocks-4k.txt") -Encoding ASCII

    Write-Host "=== 正在只读备份关键校准分区 ==="
    foreach ($p in @("persist", "modemst1", "modemst2", "fsg", "fsc")) {
        $check = (Invoke-RootShell "test -e /dev/block/by-name/$p && echo OK || echo NO" | Out-String).Trim()
        if ($check -eq "OK") {
            Write-Host "  正在导出 $p ..."
            Save-FileFromAdb "cat /dev/block/by-name/$p" (Join-Path $TargetDir "$p.img")
        }
    }

    Write-Host "=== 正在生成 SHA256SUMS.txt 校验清单 ==="
    $lines = Get-ChildItem -Path $TargetDir -File | Where-Object { $_.Name -ne "SHA256SUMS.txt" } | Sort-Object Name | ForEach-Object {
        $h = (Get-FileHash -Algorithm SHA256 -Path $_.FullName).Hash.ToLower()
        "$h  $($_.Name)"
    }
    $lines | Set-Content -Path (Join-Path $TargetDir "SHA256SUMS.txt") -Encoding ASCII

    $wslTool = Convert-ToWslPath $GptTool
    $wslPrim = Convert-ToWslPath (Join-Path $TargetDir "gpt-primary.live")
    $wslBack = Convert-ToWslPath (Join-Path $TargetDir "gpt-backup.live")
    $rc = Invoke-Wsl "python3 '$wslTool' verify-backup --primary '$wslPrim' --backup '$wslBack' --disk-blocks $totalBlocks4k"
    if ($rc -ne 0) { throw "GPT 备份校验失败！请重新导出并检查数据线连接。" }
    Write-Host "[完成] 已校验的只读备份保存在: $TargetDir" -ForegroundColor Green
    Write-Host "[建议] 请立刻将此文件夹额外复制到 U 盘或网盘离线保存！" -ForegroundColor Yellow
}

switch ($Mode) {
    "backup" {
        Backup-PhoneGpt $BackupDir
    }
    "partition" {
        Ensure-RootAdb -RequireTwpr
        $usbCfg = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "getprop sys.usb.config"))
        $usbState = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "getprop sys.usb.state"))
        if ($usbCfg -match 'mtp' -or $usbState -match 'mtp') {
            Write-Host "[自动准备] 检测到 TWRP MTP 仍处于开启状态，正在通过 ConfigFS 安全切换纯 ADB（不停止 adbd）..." -ForegroundColor Cyan
            $mtpSh = @'
#!/system/bin/sh
trap '' HUP PIPE
ctrl=$(getprop sys.usb.controller)
[ -n "$ctrl" ] || ctrl=$(cat /config/usb_gadget/g1/UDC 2>/dev/null)
if [ -n "$ctrl" ] && [ "$ctrl" != "none" ] && [ -e /config/usb_gadget/g1/functions/ffs.adb ]; then
    twrp set tw_mtp_enabled 0 >/dev/null 2>&1 || true
    echo "" > /config/usb_gadget/g1/UDC
    rm -f /config/usb_gadget/g1/configs/b.1/f1 /config/usb_gadget/g1/configs/b.1/f2 /config/usb_gadget/g1/configs/b.1/f3
    echo 0x18D1 > /config/usb_gadget/g1/idVendor
    echo 0x4EE7 > /config/usb_gadget/g1/idProduct
    echo "adb" > /config/usb_gadget/g1/configs/b.1/strings/0x409/configuration
    ln -s /config/usb_gadget/g1/functions/ffs.adb /config/usb_gadget/g1/configs/b.1/f1
    echo "$ctrl" > /config/usb_gadget/g1/UDC
    setprop sys.usb.config adb
    setprop sys.usb.state adb
fi
rm -f /tmp/pkr110_disable_mtp.sh
'@
            ($mtpSh -replace "`r`n", "`n") + "`n" | & $Adb @SelArgs shell "tr -d '\r' > /tmp/pkr110_disable_mtp.sh && chmod 700 /tmp/pkr110_disable_mtp.sh" 2>&1 | Out-Null
            & $Adb @SelArgs shell "sh /tmp/pkr110_disable_mtp.sh </dev/null >/dev/null 2>&1 &" 2>&1 | Out-Null
            Start-Sleep -Seconds 2
            $deadline = (Get-Date).AddSeconds(25)
            $reconnected = $false
            while ((Get-Date) -lt $deadline) {
                $st = Invoke-NativeQuiet $Adb ($SelArgs + @("get-state"))
                if ($st -eq "recovery") { $reconnected = $true; break }
                Start-Sleep -Milliseconds 1500
            }
            if (-not $reconnected) { throw "自动关闭 MTP 后 ADB 未在 25 秒内恢复连接，请在 TWRP 手动关闭 MTP 后重试。" }
            Write-Host "[自动准备] MTP 已关闭，纯 ADB 连接已恢复。" -ForegroundColor Green
        }
        $dataMnt = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "grep ' /data ' /proc/mounts"))
        if ($dataMnt -match 'checkpoint=disable') {
            Write-Host "[自动准备] 检测到 /data 存在 checkpoint=disable，正在自动 remount 为 checkpoint=enable..." -ForegroundColor Cyan
            $prevEap = $ErrorActionPreference
            $ErrorActionPreference = "Continue"
            & $Adb @SelArgs shell "mount -o remount,rw,checkpoint=enable /data" | Out-Host
            $remountRc = $LASTEXITCODE
            $ErrorActionPreference = $prevEap
            $dataMnt2 = Invoke-NativeQuiet $Adb ($SelArgs + @("shell", "grep ' /data ' /proc/mounts"))
            if ($remountRc -ne 0 -or $dataMnt2 -match 'checkpoint=disable' -or $dataMnt2 -notmatch '\brw\b') {
                throw "自动清除 /data checkpoint=disable 失败（当前挂载: $dataMnt2），已安全中止。"
            }
            Write-Host "[自动准备] 已成功启用 checkpoint=enable。" -ForegroundColor Green
        }
        $primFile = Join-Path $BackupDir "gpt-primary.live"
        $backFile = Join-Path $BackupDir "gpt-backup.live"
        if (-not (Test-Path $primFile) -or -not (Test-Path $backFile)) {
            Write-Host "[提示] $BackupDir 尚无备份，正在先创建一份已校验的只读备份..." -ForegroundColor Yellow
            Backup-PhoneGpt $BackupDir
        }
        $totalBlocks4k = [int64]((Get-Content (Join-Path $BackupDir "sda-blocks-4k.txt")).Trim())
        $planDir = Join-Path $BackupDir "plan"
        New-Item -ItemType Directory -Force -Path $planDir | Out-Null

        Write-Host "=== 正在 WSL 中编译静态 AArch64 f2fs-shrink（TWRP 在线无损缩容工具） ==="
        $wslShrinkSh = Convert-ToWslPath $ShrinkBuild
        $wslRepo     = Convert-ToWslPath $RepoRoot
        $wslPlan     = Convert-ToWslPath $planDir
        $rc = Invoke-Wsl "REPO='$wslRepo' OUT_DIR='$wslPlan/tools' bash '$wslShrinkSh'"
        if ($rc -ne 0) { throw "编译 f2fs-shrink 失败（请确认 WSL 已安装 gcc 与 gcc-aarch64-linux-gnu）。" }

        $rawUd = (Invoke-RootShell "readlink -f /dev/block/by-name/userdata" | Out-String).Trim()
        & $Adb @SelArgs push (Join-Path $planDir "tools\f2fs-shrink") "/tmp/f2fs-shrink" | Out-Host
        Invoke-RootShell "chmod 700 /tmp/f2fs-shrink" | Out-Null
        $probeRaw = (Invoke-RootShell "/tmp/f2fs-shrink probe $rawUd" | Out-String).Trim()
        if ($LASTEXITCODE -ne 0) { throw "F2FS 探测失败（请确认 TWRP 已解密挂载 /data 且关闭 MTP）：$probeRaw" }
        $probe = $probeRaw | ConvertFrom-Json
        Write-Host "当前 F2FS: blocks=$($probe.blocks), available=$($probe.available_blocks), mapped=$($probe.mapped)"

        $wslTool = Convert-ToWslPath $GptTool
        $wslPrim = Convert-ToWslPath $primFile
        $wslBack = Convert-ToWslPath $backFile
        $rc = Invoke-Wsl "python3 '$wslTool' carve --primary '$wslPrim' --backup '$wslBack' --out-dir '$wslPlan' --ios-gib $IosGib --darwin-gib $DarwinGib --nvram-mib $NvramMib --min-android-gib $MinAndroidGib --disk-blocks $totalBlocks4k"
        if ($rc -ne 0) { throw "GPT 分区规划失败（已安全中止，手机未被修改）。" }

        $planJson = [System.IO.File]::ReadAllText((Join-Path $planDir "gpt-plan.json"), [System.Text.Encoding]::UTF8) | ConvertFrom-Json
        $limitBlocks = [int64]$planJson.partitions.userdata.new_blocks
        $partBytes   = [int64]$probe.partition_bytes
        $oldBlocks   = [int64]$probe.blocks
        $rem         = $oldBlocks % 512L
        $reqBlocks   = [int64]([Math]::Floor(($limitBlocks - $rem) / 512.0) * 512L)
        $expBlocks   = if ($oldBlocks -le $limitBlocks) { $oldBlocks } else { $oldBlocks - [int64]([Math]::Floor(($oldBlocks - $reqBlocks) / 512.0) * 512L) }
        $availGib    = [Math]::Round(([int64]$probe.available_blocks * 4096.0) / 1073741824.0, 2)
        $shrinkGib   = if ($oldBlocks -gt $reqBlocks) { [Math]::Round((($oldBlocks - $reqBlocks) * 4096.0) / 1073741824.0, 2) } else { 0 }
        Write-Host ("空间预检 : 当前 /data 可用 {0} GiB | 本次拟缩容释放 {1} GiB（iOS 总分配: {2} GiB）" -f $availGib, $shrinkGib, $IosGib) -ForegroundColor Cyan
        if ($oldBlocks -gt $limitBlocks -and ($oldBlocks - $reqBlocks) -ge [int64]$probe.available_blocks) {
            throw ("当前 /data 仅剩约 {0} GiB 可用空间，不足以无损缩容释放 {1} GiB（iOS 目标总分配 {2} GiB）！请在向导界面调小「分配给 iOS 的总容量」（建议 32–40 GiB）或先在安卓清理无用文件后重试。原分区与 GPT 未作任何修改。" -f $availGib, $shrinkGib, $IosGib)
        }

        Write-Host ""
        Write-Host "=================================================================" -ForegroundColor Yellow
        Write-Host "  【高危提示】即将在 TWRP 中无损缩容 F2FS 并写入新 GPT！" -ForegroundColor Yellow
        Write-Host "  1. 正常流程会保留安卓全部应用、照片与数据，无需格式化 userdata。" -ForegroundColor Green
        Write-Host "  2. 但中途断电、松线或内核不兼容仍可能损坏数据，请确保已备份！" -ForegroundColor Red
        Write-Host "  3. 缩容完成后会立刻写 GPT（切勿在中间重启），原厂备份: $BackupDir" -ForegroundColor Yellow
        if (-not $Force) {
            Write-Host "  4. 请先切换为【英文输入法】，再输入 yes 确认继续（不区分大小写）。" -ForegroundColor Yellow
            Write-Host "=================================================================" -ForegroundColor Yellow
            $phrase = Read-Host "请输入 yes 确认继续（不区分大小写，其他任意输入取消）"
            if (-not $phrase -or $phrase.Trim().ToLower() -ne "yes") {
                Write-Host "已安全取消，手机未被修改。" -ForegroundColor Green
                exit 0
            }
        }

        Write-Host "=== 步骤 1/3：调用内核 F2FS_IOC_RESIZE_FS 在线无损缩容（保留数据） ===" -ForegroundColor Cyan
        Invoke-RootShell "/tmp/f2fs-shrink shrink $rawUd $partBytes $oldBlocks $limitBlocks" | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "F2FS 缩容失败！原 GPT 未改动，请检查 TWRP dmesg，勿盲目重试。" }

        Write-Host "=== 步骤 2/3：干净卸载 $($probe.mapped) 所有挂载点（含子挂载）并离线校验双份超级块 ===" -ForegroundColor Cyan
        $umountSh = "sync && (mount --make-rprivate /data 2>/dev/null || true) && for m in `$(grep '^$($probe.mapped) ' /proc/mounts | cut -d' ' -f2 | sort -r); do (mount --make-private `$m 2>/dev/null || true); echo umount `$m; umount `$m || exit 1; done"
        Invoke-RootShell $umountSh | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "卸载 /data 失败（严禁强制卸载）！请关闭 MTP 与占用进程后检查；原 GPT 未改动。" }
        Invoke-RootShell "/tmp/f2fs-shrink offline $rawUd $partBytes $expBlocks $limitBlocks $($probe.mapped)" | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "离线校验未通过！已拒绝写入新 GPT，请勿重启并排查 dmesg。" }

        Write-Host "=== 步骤 3/3：写入主/备 GPT（boot_a 不变，写后可直接回安卓） ===" -ForegroundColor Yellow
        $backSeek = [int64]$planJson.backup_start_lba
        $backCnt  = [int64]$planJson.backup_blocks
        $primCnt  = [int64]$planJson.primary_blocks
        & $Adb @SelArgs push (Join-Path $planDir "gpt-primary.new") "/tmp/gpt-primary.new" | Out-Host
        & $Adb @SelArgs push (Join-Path $planDir "gpt-backup.new") "/tmp/gpt-backup.new" | Out-Host
        Invoke-RootShell "dd if=/tmp/gpt-primary.new of=/dev/block/sda bs=4096 count=$primCnt conv=notrunc && dd if=/tmp/gpt-backup.new of=/dev/block/sda bs=4096 seek=$backSeek count=$backCnt conv=notrunc && sync && rm -f /tmp/gpt-primary.new /tmp/gpt-backup.new /tmp/f2fs-shrink" | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "GPT 写入异常！请保持 Recovery 勿重启，立即检查主/备 GPT 或用 restore-stock.cmd 写回！" }

        Write-Host "[完成] TWRP 无损缩容 F2FS 与新 GPT 写入全部完成！" -ForegroundColor Green
        Write-Host "[下一步] 现在可直接重启进入原厂安卓，原有应用与数据完好保留，无需格式化！" -ForegroundColor Cyan
    }
    "restore" {
        $primFile = Join-Path $BackupDir "gpt-primary.live"
        $backFile = Join-Path $BackupDir "gpt-backup.live"
        $sumsFile = Join-Path $BackupDir "SHA256SUMS.txt"
        if (-not (Test-Path $primFile) -or -not (Test-Path $backFile)) {
            throw "在 $BackupDir 中未找到备份文件，请传入 -BackupDir <原厂备份目录>。"
        }
        if (Test-Path $sumsFile) {
            Write-Host "=== 正在校验 SHA256SUMS.txt ==="
            foreach ($line in Get-Content $sumsFile) {
                if ($line -match '^([0-9a-fA-F]{64})\s+(.+)$') {
                    $want = $Matches[1].ToLower()
                    $f = Join-Path $BackupDir $Matches[2]
                    if (-not (Test-Path $f)) { throw "备份文件缺失: $f" }
                    $got = (Get-FileHash -Algorithm SHA256 -Path $f).Hash.ToLower()
                    if ($got -ne $want) { throw "SHA-256 校验不匹配 ($($Matches[2]))，已拒绝写回！" }
                }
            }
        }
        $wslTool = Convert-ToWslPath $GptTool
        $wslPrim = Convert-ToWslPath $primFile
        $wslBack = Convert-ToWslPath $backFile
        $rc = Invoke-Wsl "python3 '$wslTool' verify-backup --primary '$wslPrim' --backup '$wslBack'"
        if ($rc -ne 0) { throw "备份 GPT 结构/CRC 校验未通过，已拒绝写回以防止变砖！" }

        Write-Host ""
        Write-Host "【提示】还原原厂 GPT 仅移除 darwin / darwin_var / darwin_nvram 分区。" -ForegroundColor Yellow
        Write-Host "        正常情况下安卓 userdata 数据完好保留无需格式化；重启后安卓自动扩回满容量。请切换【英文输入法】！" -ForegroundColor Green
        $phrase = Read-Host "请输入确认短语 'RESTORE STOCK' 写回原厂 GPT（其他任意输入取消）"
        if ($phrase -cne "RESTORE STOCK") {
            Write-Host "已安全取消。" -ForegroundColor Green
            exit 0
        }

        Ensure-RootAdb
        $totalBlocks4k = [int64]((Get-Content (Join-Path $BackupDir "sda-blocks-4k.txt")).Trim())
        $primCnt  = [int64]((Get-Item $primFile).Length / 4096L)
        $backCnt  = [int64]((Get-Item $backFile).Length / 4096L)
        $backSeek = $totalBlocks4k - $backCnt
        $tmpP = if ($script:IsRootShell) { "/tmp/gpt-primary.restore" } else { "/data/local/tmp/gpt-primary.restore" }
        $tmpB = if ($script:IsRootShell) { "/tmp/gpt-backup.restore" } else { "/data/local/tmp/gpt-backup.restore" }
        & $Adb @SelArgs push $primFile $tmpP | Out-Host
        & $Adb @SelArgs push $backFile $tmpB | Out-Host
        Invoke-RootShell "dd if=$tmpP of=/dev/block/sda bs=4096 count=$primCnt conv=notrunc && dd if=$tmpB of=/dev/block/sda bs=4096 seek=$backSeek count=$backCnt conv=notrunc && sync && rm -f $tmpP $tmpB" | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "写回原厂 GPT 失败！请勿重启并检查连接。" }
        Write-Host "[完成] 原厂 GPT 已写回（安卓数据保留）。切回原厂安卓槽位（见 backups\android-slot.txt）重启后，安卓 fs_mgr 或 TWRP Resize File System 即可扩回满容量。" -ForegroundColor Green
    }
}
exit 0
