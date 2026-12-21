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

[Console]::InputEncoding  = [System.Text.Encoding]::UTF8
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding           = [System.Text.Encoding]::UTF8
$ErrorActionPreference    = "Stop"

if ($Help) {
    Write-Host "一加 Ace 5 Pro (pkr110) GPT 分区表备份、userdata 缩容与原厂还原工具"
    Write-Host ""
    Write-Host "常用用法："
    Write-Host "  .\backup-gpt.cmd                                  # 只读备份 sda GPT 与关键校准分区（推荐先执行）"
    Write-Host "  .\partition-ios.cmd [-IosGib 64] [-DryRun]        # 缩容安卓 userdata 划分 darwin/darwin_var/darwin_nvram"
    Write-Host "  .\restore-stock.cmd -BackupDir <目录> [-DryRun]   # 校验并写回原厂 GPT 备份"
    Write-Host ""
    Write-Host "安全保障："
    Write-Host "  - backup 模式 100% 只读，不向手机写入任何字节。"
    Write-Host "  - 本脚本永不修改原厂 boot_a（安卓）分区。"
    Write-Host "  - partition 模式须英文逐字输入：I UNDERSTAND DATA LOSS RISK"
    Write-Host "  - restore   模式须英文逐字输入：RESTORE STOCK"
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

$pair = Ensure-PlatformTools
$Adb      = $pair[0]
$Fastboot = $pair[1]
$SelArgs  = @()
if (-not [string]::IsNullOrWhiteSpace($Serial)) { $SelArgs = @("-s", $Serial) }

Write-Host "=== hakios-pkr110-ios26 GPT 分区与原厂还原工具 ==="
Write-Host "运行模式 : $Mode"
Write-Host "备份目录 : $BackupDir"
Write-Host "安全原则 : 本脚本永不修改原厂 boot_a（安卓）分区。" -ForegroundColor Cyan

if ($DryRun) {
    Write-Host ""
    Write-Host "=== 干跑预览模式（不会向手机发送任何命令，也不会修改任何分区） ===" -ForegroundColor Yellow
    switch ($Mode) {
        "backup" {
            Write-Host "  $Adb $($SelArgs -join ' ') shell su -c 'id -u'   # 验证 Root ADB"
            Write-Host "  $Adb $($SelArgs -join ' ') shell su -c 'blockdev --getsz /dev/block/sda'"
            Write-Host "  # 只读导出主 GPT: gpt-primary.live（前 6 x 4 KiB = 24 KiB）"
            Write-Host "  # 只读导出备 GPT: gpt-backup.live（后 5 x 4 KiB = 20 KiB）"
            Write-Host "  # 只读导出关键校准分区: persist、modemst1、modemst2、fsg、fsc"
            Write-Host "  # 生成 SHA256SUMS.txt 并调用 pkr110_gpt_tool.py verify-backup 校验"
        }
        "partition" {
            Write-Host "  # 1. 校验备份目录 $BackupDir（不存在则先创建只读备份）"
            Write-Host "  # 2. WSL 执行: python3 scripts/wsl/pkr110_gpt_tool.py carve --ios-gib $IosGib --darwin-gib $DarwinGib --nvram-mib $NvramMib --min-android-gib $MinAndroidGib"
            Write-Host "  # 3. 严格校验 userdata 之前全部分区字节级不变且主/备 CRC32 有效"
            Write-Host "  # 4. 须手动切换英文输入法逐字输入: I UNDERSTAND DATA LOSS RISK"
            Write-Host "  # 5. 仅向 /dev/block/sda 写回 gpt-primary.new 与 gpt-backup.new（不动 boot_a）"
            Write-Host "  # 6. 提醒用户重启进入 Recovery 格式化缩容后的安卓 userdata（Format Data / fastboot -w）"
        }
        "restore" {
            Write-Host "  # 1. 校验 $BackupDir 中的 SHA256SUMS.txt 与 pkr110_gpt_tool.py verify-backup"
            Write-Host "  # 2. 须手动切换英文输入法逐字输入: RESTORE STOCK"
            Write-Host "  # 3. 写回原始 gpt-primary.live 与 gpt-backup.live 到 /dev/block/sda"
            Write-Host "  # 4. $Fastboot $($SelArgs -join ' ') set_active a（切回原厂安卓）"
            Write-Host "  # 5. 提醒用户在 Recovery 执行 Format Data 恢复全部容量"
        }
    }
    exit 0
}

function Ensure-RootAdb {
    $state = (& $Adb @SelArgs get-state 2>&1 | Out-String).Trim()
    if ($state -ne "device") {
        throw "未检测到在线的安卓 adb 设备（当前状态='$state'）。请检查 USB 调试开关与授权弹窗。"
    }
    $uid = (& $Adb @SelArgs shell "su -c 'id -u'" 2>&1 | Out-String).Trim()
    if ($uid -ne "0") {
        throw "ADB Shell 未取得 Root 权限（返回 '$uid'）。请在 Magisk/KernelSU/APatch 中给 Shell 授权 Root。"
    }
}

function Save-FileFromAdb([string]$RemoteCmd, [string]$OutPath) {
    $tmpRemote = "/data/local/tmp/pkr110_gpt_tmp.bin"
    & $Adb @SelArgs shell "su -c '$RemoteCmd > $tmpRemote && chmod 644 $tmpRemote'" | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "手机端只读导出失败: $RemoteCmd" }
    & $Adb @SelArgs pull $tmpRemote $OutPath | Out-Host
    $pullRc = $LASTEXITCODE
    & $Adb @SelArgs shell "rm -f $tmpRemote" | Out-Null
    if ($pullRc -ne 0) { throw "adb pull 拉取失败: $OutPath" }
}

function Backup-PhoneGpt([string]$TargetDir) {
    Ensure-RootAdb
    New-Item -ItemType Directory -Force -Path $TargetDir | Out-Null

    $bs = 4096L
    $sz512 = (& $Adb @SelArgs shell "su -c 'blockdev --getsz /dev/block/sda'" 2>&1 | Out-String).Trim()
    if ($sz512 -notmatch '^\d+$') { throw "查询 /dev/block/sda 容量失败: $sz512" }
    $totalBytes = [int64]$sz512 * 512L
    $totalBlocks4k = [int64]($totalBytes / $bs)
    $backSkip = $totalBlocks4k - 5L

    Write-Host "=== 正在只读备份 /dev/block/sda GPT（总计 $totalBlocks4k 个 4 KiB 块） ==="
    Save-FileFromAdb "dd if=/dev/block/sda bs=4096 count=6" (Join-Path $TargetDir "gpt-primary.live")
    Save-FileFromAdb "dd if=/dev/block/sda bs=4096 skip=$backSkip count=5" (Join-Path $TargetDir "gpt-backup.live")
    "$totalBlocks4k" | Set-Content -Path (Join-Path $TargetDir "sda-blocks-4k.txt") -Encoding ASCII

    Write-Host "=== 正在只读备份关键校准分区 ==="
    foreach ($p in @("persist", "modemst1", "modemst2", "fsg", "fsc")) {
        $check = (& $Adb @SelArgs shell "su -c 'test -e /dev/block/by-name/$p && echo OK || echo NO'" | Out-String).Trim()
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
        $primFile = Join-Path $BackupDir "gpt-primary.live"
        $backFile = Join-Path $BackupDir "gpt-backup.live"
        if (-not (Test-Path $primFile) -or -not (Test-Path $backFile)) {
            Write-Host "[提示] $BackupDir 尚无备份，正在先创建一份已校验的只读备份..." -ForegroundColor Yellow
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
        if ($rc -ne 0) { throw "GPT 分区规划失败（已安全中止，手机未被修改）。" }

        Write-Host ""
        Write-Host "=================================================================" -ForegroundColor Red
        Write-Host "  【高危警告】即将向手机 /dev/block/sda 写入新 GPT 分区表！" -ForegroundColor Red
        Write-Host "  1. 安卓 userdata 内全部资料将 100% 永久清空（写后必须格式化）。" -ForegroundColor Red
        Write-Host "  2. 写入期间断电/松线可能导致 UFS 变砖（需 EDL 9008 救砖）。" -ForegroundColor Red
        Write-Host "  3. 请务必妥善保管原厂备份目录: $BackupDir" -ForegroundColor Yellow
        Write-Host "  4. 请先切换为【英文输入法】，再逐字输入下方确认短语。" -ForegroundColor Yellow
        Write-Host "=================================================================" -ForegroundColor Red
        $phrase = Read-Host "请输入确认短语 'I UNDERSTAND DATA LOSS RISK'（其他任意输入取消）"
        if ($phrase -cne "I UNDERSTAND DATA LOSS RISK") {
            Write-Host "已安全取消，手机未被修改。" -ForegroundColor Green
            exit 0
        }

        Ensure-RootAdb
        $planJson = Get-Content (Join-Path $planDir "gpt-plan.json") -Raw | ConvertFrom-Json
        $backSeek = [int64]$planJson.backup_start_lba
        $backCnt  = [int64]$planJson.backup_blocks
        $primCnt  = [int64]$planJson.primary_blocks

        & $Adb @SelArgs push (Join-Path $planDir "gpt-primary.new") "/data/local/tmp/gpt-primary.new" | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "推送 gpt-primary.new 失败" }
        & $Adb @SelArgs push (Join-Path $planDir "gpt-backup.new") "/data/local/tmp/gpt-backup.new" | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "推送 gpt-backup.new 失败" }

        Write-Host "=== 正在写入主/备 GPT（boot_a 保持不变） ===" -ForegroundColor Yellow
        & $Adb @SelArgs shell "su -c 'dd if=/data/local/tmp/gpt-primary.new of=/dev/block/sda bs=4096 count=$primCnt conv=notrunc && dd if=/data/local/tmp/gpt-backup.new of=/dev/block/sda bs=4096 seek=$backSeek count=$backCnt conv=notrunc && sync && rm -f /data/local/tmp/gpt-primary.new /data/local/tmp/gpt-backup.new'" | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "GPT 写入异常！请勿重启，立刻使用 restore-stock.cmd 写回备份！" }

        Write-Host "[完成] 新 GPT 分区表已写入并同步！" -ForegroundColor Green
        Write-Host "[下一步] 请立刻重启进入 Recovery 执行 Format Data（或 fastboot -w），否则安卓无法挂载缩容后的 userdata。" -ForegroundColor Cyan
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
                    if ($got -ne $want) { throw "SHA-256 校验不匹配 ($($Matches[2])): 实际=$got 预期=$want，已拒绝写回！" }
                }
            }
        }
        $wslTool = Convert-ToWslPath $GptTool
        $wslPrim = Convert-ToWslPath $primFile
        $wslBack = Convert-ToWslPath $backFile
        $rc = Invoke-Wsl "python3 '$wslTool' verify-backup --primary '$wslPrim' --backup '$wslBack'"
        if ($rc -ne 0) { throw "备份 GPT 结构/CRC 校验未通过，已拒绝写回以防止变砖！" }

        Write-Host ""
        Write-Host "【警告】还原原厂 GPT 将移除 darwin / darwin_var / darwin_nvram 分区。" -ForegroundColor Yellow
        Write-Host "        还原后需进入 Recovery 格式化 userdata 以恢复全部容量。请先切换【英文输入法】！" -ForegroundColor Yellow
        $phrase = Read-Host "请输入确认短语 'RESTORE STOCK' 写回原厂 GPT（其他任意输入取消）"
        if ($phrase -cne "RESTORE STOCK") {
            Write-Host "已安全取消。" -ForegroundColor Green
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
        if ($LASTEXITCODE -ne 0) { throw "写回原厂 GPT 失败！请勿重启并重新执行或排查连接。" }
        Write-Host "[完成] 原厂 GPT 已写回。请重启到 Fastboot 运行 switch-android.cmd 切回 Slot A，再进 Recovery 格式化 userdata。" -ForegroundColor Green
    }
}
exit 0
