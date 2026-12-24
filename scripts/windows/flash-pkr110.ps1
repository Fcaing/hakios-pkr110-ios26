param(
    [ValidateSet("ramboot", "flash-opposite", "flash-b", "switch-android", "reboot-ios", "flash-twrp")]
    [string]$Mode = "ramboot",
    [string]$Image = "",
    [string]$TwrpImage = "",
    [ValidateSet("", "a", "b")]
    [string]$AndroidSlot = "",
    [string]$Serial = "",
    [switch]$FromAdb,
    [switch]$BootOnly,
    [switch]$ForceReflash,
    [switch]$Force,
    [switch]$DryRun,
    [switch]$AutoDownloadPlatformTools,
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
    Write-Host "一加 Ace 5 Pro (pkr110) iOS 26 启动 / 动态对侧槽位刷写 / TWRP 刷入工具"
    Write-Host ""
    Write-Host "支持模式 (-Mode)："
    Write-Host "  ramboot         内存无损启动 iOS 26（不动任何槽位，首选推荐）"
    Write-Host "  flash-opposite  自动识别当前安卓槽位（a 或 b），仅刷入对侧槽位 boot_<对侧>"
    Write-Host "  switch-android  自动检测手机当前状态（iOS 26 / Fastboot / xnuloader / TWRP / 安卓）并一键切回原厂安卓"
Write-Host "  reboot-ios      检测手机是否已刷入 iOS 26 及之前启动方式（RAM-boot / 对侧槽位），自动重启到 iOS 26"
    Write-Host "  flash-twrp      临时启动 (-BootOnly) 或刷入 recovery_<安卓槽位> 并进 TWRP"
    Write-Host "  flash-b         兼容旧模式：等同于指定对侧槽位（若安卓在 b 会自动拒绝误覆盖）"
    exit 0
}

$RepoRoot      = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$ToolsPt       = Join-Path $RepoRoot "tools\platform-tools"
$SlotRecord    = Join-Path $RepoRoot "backups\android-slot.txt"
$BootModeFile  = Join-Path $RepoRoot "backups\ios-boot-mode.txt"
$HotPy         = Join-Path $RepoRoot "scripts\windows\hot.py"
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

function Invoke-Native([string]$Exe, [string[]]$ArgList, [switch]$Stream) {
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        if ($Stream) {
            $lines = @()
            & $Exe @ArgList 2>&1 | ForEach-Object {
                $s = "$_"
                $lines += $s
                [Console]::Out.WriteLine($s)
                [Console]::Out.Flush()
            }
            return @{ ExitCode = [int]$LASTEXITCODE; Output = ($lines -join "`n") }
        }
        $raw = & $Exe @ArgList 2>&1
        $lines = @($raw | ForEach-Object { "$_" } | Where-Object { $_ -notmatch '^\*\s*daemon\s' })
        return @{ ExitCode = [int]$LASTEXITCODE; Output = ($lines -join "`n") }
    } finally {
        $ErrorActionPreference = $prevEap
    }
}

function Get-AndroidImgHeader([string]$Path) {
    if (-not (Test-Path $Path)) { return $null }
    try {
        $fs = [System.IO.File]::OpenRead($Path)
        try {
            $buf = New-Object byte[] 48
            $read = $fs.Read($buf, 0, 48)
            if ($read -lt 44) { return $null }
        } finally {
            $fs.Close()
        }
        $magic = [System.Text.Encoding]::ASCII.GetString($buf, 0, 8)
        if ($magic -ne "ANDROID!") { return $null }
        $ksz = [BitConverter]::ToUInt32($buf, 8)
        $hv  = [BitConverter]::ToUInt32($buf, 40)
        $rsz = if ($hv -ge 3) { [BitConverter]::ToUInt32($buf, 12) } else { [BitConverter]::ToUInt32($buf, 16) }
        return @{ Magic = $magic; HeaderVersion = $hv; KernelSize = $ksz; RamdiskSize = $rsz }
    } catch {
        return $null
    }
}

function Test-FastbootD00dDriverInstalled {
    try {
        $repoDir = Join-Path $env:SystemRoot "System32\DriverStore\FileRepository"
        if (-not [System.IO.Directory]::Exists($repoDir)) { return $false }
        foreach ($pat in @("android*", "qcadb*", "oneplus*", "oplus*", "adb*")) {
            foreach ($d in [System.IO.Directory]::GetDirectories($repoDir, $pat)) {
                foreach ($inf in [System.IO.Directory]::GetFiles($d, "*.inf")) {
                    $txt = [System.IO.File]::ReadAllText($inf)
                    if ($txt.IndexOf("VID_18D1&PID_D00D", [System.StringComparison]::OrdinalIgnoreCase) -ge 0) {
                        return $true
                    }
                }
            }
        }
    } catch {}
    return $false
}

function Find-UnboundFastbootPnpDevice {
    try {
        $r = Invoke-Native "pnputil.exe" @("/enum-devices", "/problem")
        if ($r.Output -match '(?i)VID_18D1&PID_D00D|VID_2A70&PID_D00D|VID_18D1|\bAndroid\b') {
            return $true
        }
    } catch {}
    try {
        $errDevs = Get-PnpDevice -Status Error -ErrorAction SilentlyContinue
        foreach ($ed in $errDevs) {
            if ($ed.InstanceId -match '(?i)VID_18D1|VID_2A70' -or $ed.FriendlyName -match '(?i)Android|Bootloader|Fastboot') {
                return $true
            }
        }
    } catch {}
    return $false
}

function Wait-FastbootDevice([int]$TimeoutSec = 30) {
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    while ((Get-Date) -lt $deadline) {
        $r = Invoke-Native $Fastboot @("devices")
        $text = $r.Output.Trim()
        if ($text -match 'xnuloader') {
            Write-Host "=== 检测到手机处于 xnuloader fastboot，正在重启回 ABL fastboot... ==="
            [void](Invoke-Native $Fastboot @("-s", "xnuloader", "reboot-bootloader") -Stream)
            Start-Sleep -Seconds 3
            continue
        }
        if (-not [string]::IsNullOrWhiteSpace($text)) {
            return $text
        }
        Start-Sleep -Seconds 1
    }
    return ""
}

function Backup-StockRecovery([string]$Slot) {
    if (-not $Adb) { return }
    $bkDir = Join-Path $RepoRoot "backups"
    New-Item -ItemType Directory -Force -Path $bkDir | Out-Null
    $dst = Join-Path $bkDir "recovery_$Slot.stock.img"
    if (Test-Path $dst) {
        Write-Host "[备份] 已存在原厂 recovery 备份: $dst（跳过重复备份）" -ForegroundColor Cyan
        return
    }
    $st = (Invoke-Native $Adb ($SelArgs + @("get-state"))).Output.Trim()
    if ($st -notin @("device", "recovery")) { return }
    $directUid = (Invoke-Native $Adb ($SelArgs + @("shell", "id -u"))).Output.Trim()
    $prefix = if ($directUid -eq "0") { "" } else {
        $suUid = (Invoke-Native $Adb ($SelArgs + @("shell", "su -c 'id -u'"))).Output.Trim()
        if ($suUid -ne "0") {
            Write-Host "[提示] 当前 ADB 无 Root 权限，跳过原厂 recovery_$Slot 自动备份（可在刷入后用官方全量包恢复）。" -ForegroundColor Yellow
            return
        }
        "su -c "
    }
    Write-Host "=== 正在只读备份原厂 recovery_$Slot -> $dst ===" -ForegroundColor Cyan
    $tmp = if ($st -eq "recovery") { "/tmp/recovery_$Slot.stock.img" } else { "/data/local/tmp/recovery_$Slot.stock.img" }
    $dumpCmd = if ($prefix) { "su -c 'dd if=/dev/block/by-name/recovery_$Slot of=$tmp bs=4194304 && chmod 644 $tmp'" } else { "dd if=/dev/block/by-name/recovery_$Slot of=$tmp bs=4194304 && chmod 644 $tmp" }
    $r1 = Invoke-Native $Adb ($SelArgs + @("shell", $dumpCmd)) -Stream
    if ($r1.ExitCode -eq 0) {
        $r2 = Invoke-Native $Adb ($SelArgs + @("pull", $tmp, $dst)) -Stream
        [void](Invoke-Native $Adb ($SelArgs + @("shell", "rm -f $tmp")))
        if ($r2.ExitCode -eq 0) {
            Write-Host "[完成] 已备份原厂 recovery_$Slot -> $dst" -ForegroundColor Green
            return
        }
    }
    Write-Host "[提示] 自动备份 recovery_$Slot 未成功（不影响继续操作）。" -ForegroundColor Yellow
}

function Backup-StockOppositeBoot([string]$Slot) {
    if (-not $Adb) { return }
    $bkDir = Join-Path $RepoRoot "backups"
    New-Item -ItemType Directory -Force -Path $bkDir | Out-Null
    $dst = Join-Path $bkDir "boot_$Slot.stock.img"
    if (Test-Path -LiteralPath $dst) {
        Write-Host "[备份] 已存在对侧原厂 boot_$Slot 备份: $dst（跳过重复备份）" -ForegroundColor Cyan
        return
    }
    $st = (Invoke-Native $Adb ($SelArgs + @("get-state"))).Output.Trim()
    if ($st -notin @("device", "recovery")) { return }
    $directUid = (Invoke-Native $Adb ($SelArgs + @("shell", "id -u"))).Output.Trim()
    $isRoot = ($directUid -eq "0")
    if (-not $isRoot) {
        $suUid = (Invoke-Native $Adb ($SelArgs + @("shell", "su -c 'id -u'"))).Output.Trim()
        if ($suUid -ne "0") {
            Write-Host "[提示] 当前 ADB 无 Root 权限，跳过对侧原厂 boot_$Slot 自动备份。" -ForegroundColor Yellow
            return
        }
    }
    $markerSh = "mg=`$(dd if=/dev/block/by-name/boot_$Slot bs=8 count=1 2>/dev/null | tr -cd 'A-Za-z0-9!'); gz=`$(dd if=/dev/block/by-name/boot_$Slot bs=1 skip=4096 count=2 2>/dev/null | od -An -tx1 | tr -d ' \n'); if [ `"`$mg`" = `"ANDROID!`" ] && [ `"`$gz`" = `"1f8b`" ]; then echo IOS_BOOT; else echo CLEAN_BOOT; fi"
    $mOut = (Invoke-RootQuiet $markerSh $isRoot).Text
    if ($mOut -match 'IOS_BOOT') {
        Write-Host "[跳过] 检测到当前 boot_$Slot 为 iOS/xnuloader 启动镜像（ANDROID! + gzip），不将其覆盖为原厂备份。" -ForegroundColor Yellow
        return
    }
    Write-Host "=== 正在只读备份对侧原厂 boot_$Slot -> $dst ===" -ForegroundColor Cyan
    $tmp = if ($st -eq "recovery") { "/tmp/boot_$Slot.stock.img" } else { "/data/local/tmp/boot_$Slot.stock.img" }
    $dumpCmd = if ($isRoot) { "dd if=/dev/block/by-name/boot_$Slot of=$tmp bs=4194304 && chmod 644 $tmp" } else { "su -c 'dd if=/dev/block/by-name/boot_$Slot of=$tmp bs=4194304 && chmod 644 $tmp'" }
    $r1 = Invoke-Native $Adb ($SelArgs + @("shell", $dumpCmd)) -Stream
    if ($r1.ExitCode -eq 0) {
        $r2 = Invoke-Native $Adb ($SelArgs + @("pull", $tmp, $dst)) -Stream
        [void](Invoke-Native $Adb ($SelArgs + @("shell", "rm -f $tmp")))
        if ($r2.ExitCode -eq 0) {
            Write-Host "[完成] 已备份对侧原厂 boot_$Slot -> $dst" -ForegroundColor Green
            return
        }
    }
    Write-Host "[提示] 自动备份 boot_$Slot 未成功（不影响继续操作）。" -ForegroundColor Yellow
}

function Wait-TwrpAdb([int]$TimeoutSec = 60) {
    if (-not $Adb) { return "" }
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    while ((Get-Date) -lt $deadline) {
        $st = (Invoke-Native $Adb ($SelArgs + @("get-state"))).Output.Trim()
        if ($st -eq "recovery") {
            $ver = (Invoke-Native $Adb ($SelArgs + @("shell", "getprop ro.twrp.version"))).Output.Trim()
            if (-not [string]::IsNullOrWhiteSpace($ver)) {
                return $ver
            }
        }
        Start-Sleep -Milliseconds 1500
    }
    return ""
}

function Clear-RecoveryBcbIfSet {
    if (-not $Adb) { return }
    $st = (Invoke-Native $Adb ($SelArgs + @("get-state"))).Output.Trim()
    if ($st -ne "recovery") { return }
    $bcbSh = @'
if [ ! -e /dev/block/by-name/misc ]; then
  echo NO_MISC
  exit 0
fi
cmd=$(dd if=/dev/block/by-name/misc bs=32 count=1 2>/dev/null | tr '\0' '\n' | head -n 1)
case "$cmd" in
  boot-recovery*|bootonce-*)
    if dd if=/dev/zero of=/dev/block/by-name/misc bs=2048 count=1 conv=notrunc >/dev/null 2>&1 && sync; then
      echo "BCB_CLEARED:$cmd"
    else
      echo "BCB_ERR:$cmd"
    fi
    ;;
  *)
    echo "BCB_CLEAN"
    ;;
esac
'@
    $cleanSh = (($bcbSh -replace "`r`n", "`n") -replace "`r", "") + "`n"
    $b64 = [Convert]::ToBase64String([System.Text.Encoding]::UTF8.GetBytes($cleanSh))
    $res = (Invoke-Native $Adb ($SelArgs + @("shell", "echo $b64 | base64 -d | sh"))).Output.Trim()
    if ($res -match 'BCB_CLEARED:(.+)') {
        Write-Host ("[修复] 检测到 misc BCB 残留 '{0}'，已安全清零前 2048 字节（防止重启死循环进 TWRP，保留 OPLUS 扩展数据）。" -f $Matches[1].Trim()) -ForegroundColor Green
    } elseif ($res -match 'BCB_ERR:(.+)') {
        Write-Host ("[警告] 清理 misc BCB 残留 '{0}' 失败，重启后可能再次进入 TWRP。" -f $Matches[1].Trim()) -ForegroundColor Yellow
    }
}

function Prepare-TwrpForShrink {
    if (-not $Adb) {
        Write-Host "[TWRP_WAIT_TIMEOUT] 未找到 adb.exe，无法自动检测并配置 TWRP。" -ForegroundColor Yellow
        return $false
    }
    Write-Host "[PROGRESS] 55 | 正在等待手机进入 TWRP Recovery 并连接 ADB..."
    Write-Host "=== 正在等待 TWRP Recovery ADB 上线（最长 60 秒）===" -ForegroundColor Cyan
    $twrpVer = Wait-TwrpAdb 60
    if ([string]::IsNullOrWhiteSpace($twrpVer)) {
        Write-Host "[TWRP_WAIT_TIMEOUT] 等待 TWRP ADB 上线超时（60 秒），请检查数据线或手机屏幕是否已进入 TWRP。" -ForegroundColor Yellow
        return $false
    }
    Write-Host "[OK] 已连接 TWRP Recovery: $twrpVer" -ForegroundColor Green
    Clear-RecoveryBcbIfSet
    Start-Sleep -Seconds 3

    # 1. 自动关闭 MTP（避免占用 /data/media 导致第 8 步卸载失败）
    Write-Host "[PROGRESS] 70 | 正在检测并自动关闭 TWRP MTP..."
    $usbCfg = (Invoke-Native $Adb ($SelArgs + @("shell", "getprop sys.usb.config"))).Output.Trim()
    $usbState = (Invoke-Native $Adb ($SelArgs + @("shell", "getprop sys.usb.state"))).Output.Trim()
    Write-Host "  当前 USB 状态: config='$usbCfg', state='$usbState'"
    if ($usbCfg -match 'mtp' -or $usbState -match 'mtp') {
        Write-Host "  检测到 MTP 已开启，正在通过 ConfigFS 安全切换为纯 ADB 模式（不停止 adbd）..." -ForegroundColor Cyan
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
        [void](Invoke-Native $Adb ($SelArgs + @("shell", "sh /tmp/pkr110_disable_mtp.sh </dev/null >/dev/null 2>&1 &")))
        Start-Sleep -Seconds 2
        $twrpVer2 = Wait-TwrpAdb 25
        if ([string]::IsNullOrWhiteSpace($twrpVer2)) {
            Write-Host "[TWRP_WAIT_TIMEOUT] 关闭 MTP 切换 USB 模式后 ADB 超过 25 秒未恢复，请重插数据线或在 TWRP 挂载菜单手动关闭 MTP。" -ForegroundColor Yellow
            return $false
        }
        $usbCfg = (Invoke-Native $Adb ($SelArgs + @("shell", "getprop sys.usb.config"))).Output.Trim()
        $usbState = (Invoke-Native $Adb ($SelArgs + @("shell", "getprop sys.usb.state"))).Output.Trim()
        Write-Host "  切换后 USB 状态: config='$usbCfg', state='$usbState'"
        if ($usbCfg -match 'mtp' -or $usbState -match 'mtp') {
            Write-Host "[TWRP_MTP_STILL_ON] 自动关闭 MTP 后状态仍含 mtp（config='$usbCfg', state='$usbState'），请在 TWRP「挂载」菜单手动点击「禁用 MTP」。" -ForegroundColor Yellow
            return $false
        }
        Write-Host "[OK] 已自动关闭 MTP，纯 ADB 连接稳定！" -ForegroundColor Green
    } else {
        Write-Host "[OK] MTP 当前已处于关闭状态。" -ForegroundColor Green
    }

    # 2. 自动检查 /data 解密与读写挂载状态（轮询等待 TWRP 开机自动 fsck/挂载，最长 180 秒）
    Write-Host "[PROGRESS] 85 | 正在检查 /data 解密与读写挂载状态..."
    $mntLine = ""
    for ($i = 0; $i -lt 60; $i++) {
        $mntLine = (Invoke-Native $Adb ($SelArgs + @("shell", "grep ' /data ' /proc/mounts"))).Output.Trim()
        if (-not [string]::IsNullOrWhiteSpace($mntLine)) { break }
        if ($i -eq 5) {
            Write-Host "  TWRP 正在后台执行 fsck.f2fs / 解密挂载 /data，请耐心等待（最多 180 秒）..." -ForegroundColor Cyan
        }
        Start-Sleep -Seconds 3
    }
    if ([string]::IsNullOrWhiteSpace($mntLine)) {
        Write-Host "  /data 尚未自动挂载，请检查手机 TWRP 屏幕（如弹出锁屏密码界面请先输入解锁）..." -ForegroundColor Yellow
        $mntLine = (Invoke-Native $Adb ($SelArgs + @("shell", "grep ' /data ' /proc/mounts"))).Output.Trim()
    }
    $decOk = (Invoke-Native $Adb ($SelArgs + @("shell", "test -d /data/app -o -d /data/adb -o -d /data/system -o -d /data/media && echo DEC_OK || echo DEC_NO"))).Output.Trim()
    if ([string]::IsNullOrWhiteSpace($mntLine) -or $mntLine -notmatch '\bf2fs\b' -or $mntLine -notmatch '\brw\b' -or $decOk -notmatch 'DEC_OK') {
        Write-Host "[TWRP_NEED_DECRYPT] 检测到 /data 尚未解密或未以 F2FS 读写挂载（mount='$mntLine', decrypted='$decOk'）。" -ForegroundColor Yellow
        Write-Host "  请在手机 TWRP 屏幕输入锁屏密码完成解密；解密后无需再手动操作 MTP，直接执行第 8 步即可。" -ForegroundColor Yellow
        return $false
    }
    Write-Host "[OK] /data 已自动解密并以 F2FS 读写模式挂载！" -ForegroundColor Green

    # 3. 自动清除 checkpoint=disable（确保第 8 步 F2FS_IOC_RESIZE_FS 顺利缩容）
    if ($mntLine -match 'checkpoint=disable') {
        Write-Host "[PROGRESS] 93 | 检测到 /data 带有 checkpoint=disable，正在自动切换为 checkpoint=enable..."
        Write-Host "  正在执行: mount -o remount,rw,checkpoint=enable /data" -ForegroundColor Cyan
        $rmRes = Invoke-Native $Adb ($SelArgs + @("shell", "mount -o remount,rw,checkpoint=enable /data")) -Stream
        $mntLine2 = (Invoke-Native $Adb ($SelArgs + @("shell", "grep ' /data ' /proc/mounts"))).Output.Trim()
        if ($rmRes.ExitCode -ne 0 -or $mntLine2 -match 'checkpoint=disable' -or $mntLine2 -notmatch '\brw\b') {
            Write-Host "[警告] 自动清除 checkpoint=disable 未生效（mount='$mntLine2'）。请勿强行缩容，需先排查 dmesg。" -ForegroundColor Red
            return $false
        }
        Write-Host "[OK] 已自动启用 checkpoint=enable，满足无损缩容要求！" -ForegroundColor Green
    } else {
        Write-Host "[OK] /data 未开启 checkpoint=disable，满足无损缩容要求！" -ForegroundColor Green
    }

    Write-Host "[PROGRESS] 100 | TWRP 已全自动就绪（/data 已解密并启用 checkpoint，MTP 已关闭）"
    Write-Host "[TWRP_READY]" -ForegroundColor Green
    Write-Host "[完成] TWRP 已全自动就绪：/data 已解密并读写挂载、checkpoint=enable 已生效、MTP 已自动关闭，可直接执行第 8 步无损缩容！" -ForegroundColor Green
    return $true
}

function Find-Python {
    $localPy = Join-Path $RepoRoot "tools\python\python.exe"
    if (Test-Path -LiteralPath $localPy) {
        $lfi = Get-Item -LiteralPath $localPy -ErrorAction SilentlyContinue
        if ($lfi -and $lfi.Length -gt 0) {
            return @{ Exe = $localPy; Prefix = @() }
        }
    }
    foreach ($cand in @("python", "py")) {
        $cmd = Get-Command $cand -ErrorAction SilentlyContinue
        if ($cmd -and $cmd.Source) {
            $fi = Get-Item -LiteralPath $cmd.Source -ErrorAction SilentlyContinue
            if ($fi -and $fi.Length -gt 0) {
                if ($cand -eq "py") { return @{ Exe = $cmd.Source; Prefix = @("-3") } }
                return @{ Exe = $cmd.Source; Prefix = @() }
            }
        }
    }
    return $null
}

function Invoke-HotQuiet([string[]]$HotArgs) {
    if (-not (Test-Path -LiteralPath $HotPy)) { return @{ Code = -1; Text = "hot.py missing" } }
    $py = Find-Python
    if (-not $py) { return @{ Code = -1; Text = "python missing" } }
    $r = Invoke-Native $py.Exe (@($py.Prefix) + @($HotPy) + $HotArgs)
    return @{ Code = $r.ExitCode; Text = $r.Output.Trim() }
}

function Invoke-RootQuiet([string]$Cmd, [bool]$DirectRoot) {
    $clean = (($Cmd -replace "`r`n", "`n") -replace "`r", "") + "`n"
    $b64 = [Convert]::ToBase64String([System.Text.Encoding]::UTF8.GetBytes($clean))
    $shellCmd = if ($DirectRoot) { "echo $b64 | base64 -d | sh" } else { "echo $b64 | base64 -d | su" }
    $r = Invoke-Native $Adb ($SelArgs + @("shell", $shellCmd))
    return @{ Code = $r.ExitCode; Text = $r.Output.Trim() }
}

function Save-BootMode([string]$BootModeName) {
    try {
        New-Item -ItemType Directory -Force -Path (Split-Path $BootModeFile -Parent) | Out-Null
        $BootModeName | Set-Content -Path $BootModeFile -Encoding ASCII
    } catch {}
}

function Get-SavedBootMode {
    if (Test-Path -LiteralPath $BootModeFile) {
        $m = (Get-Content -LiteralPath $BootModeFile -ErrorAction SilentlyContinue | Out-String).Trim().ToLower()
        if ($m -in @("ramboot", "opposite_slot")) { return $m }
    }
    return ""
}

function Wait-AblOrAdb([int]$TimeoutSec = 60, [switch]$AllowAdb) {
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    while ((Get-Date) -lt $deadline) {
        $r = Invoke-Native $Fastboot @("devices")
        $text = $r.Output.Trim()
        if (-not [string]::IsNullOrWhiteSpace($text)) {
            if ($text -match 'xnuloader') {
                Write-Host "=== 检测到手机处于 xnuloader fastboot，正在重启回 ABL fastboot... ==="
                [void](Invoke-Native $Fastboot @("-s", "xnuloader", "reboot-bootloader") -Stream)
                Start-Sleep -Seconds 3
                continue
            }
            return @{ Kind = "abl_fastboot"; Text = $text }
        }
        if ($AllowAdb -and $Adb) {
            $st = (Invoke-Native $Adb ($SelArgs + @("get-state"))).Output.Trim()
            if ($st -eq "device") { return @{ Kind = "android"; Text = $st } }
            if ($st -eq "recovery") { return @{ Kind = "twrp"; Text = $st } }
        }
        Start-Sleep -Seconds 1
    }
    return @{ Kind = "none"; Text = "" }
}

function Detect-DeviceAndIosState([string]$AndroidSlotHint, [string]$OppSlotHint) {
    $savedMode = Get-SavedBootMode
    $info = @{
        ConnState          = "none"
        ConnLabel          = "未检测到在线设备"
        CurrentSlot        = ""
        HasIosPartitions   = $false
        HasValidApfs       = $false
        OppositeSlotHasIos = $false
        DetectedBootMode   = "none"
        SavedBootMode      = $savedMode
        IosVersion         = ""
    }

    if ($Adb) {
        $adbSt = (Invoke-Native $Adb ($SelArgs + @("get-state"))).Output.Trim()
        if ($adbSt -in @("device", "recovery")) {
            $sfx = (Invoke-Native $Adb ($SelArgs + @("shell", "getprop ro.boot.slot_suffix"))).Output.Trim().ToLower()
            $slot = if ($sfx -in @("_a", "_b")) { $sfx.TrimStart("_") } else { "" }
            $twrpVer = if ($adbSt -eq "recovery") { (Invoke-Native $Adb ($SelArgs + @("shell", "getprop ro.twrp.version"))).Output.Trim() } else { "" }
            $info.CurrentSlot = $slot
            $info.ConnState = if ($adbSt -eq "recovery") { "twrp" } else { "android" }
            $info.ConnLabel = if ($adbSt -eq "recovery") {
                if ($twrpVer) { "TWRP Recovery ($twrpVer)" } else { "Recovery 模式" }
            } else {
                if ($slot) { "原厂安卓系统 (Slot $slot)" } else { "原厂安卓系统" }
            }
            $directUid = (Invoke-Native $Adb ($SelArgs + @("shell", "id -u"))).Output.Trim()
            $isRoot = ($directUid -eq "0")
            if (-not $isRoot) {
                $suUid = (Invoke-Native $Adb ($SelArgs + @("shell", "su -c 'id -u'"))).Output.Trim()
                $isRoot = ($suUid -eq "0")
            }
            if ($isRoot) {
                $probeSh = @'
has_d=0
has_v=0
apfs_ok=0
opp_ios=0
test -e /dev/block/by-name/darwin && has_d=1
test -e /dev/block/by-name/darwin_var && has_v=1
if [ "$has_d" = "1" ]; then
  sig=$(dd if=/dev/block/by-name/darwin bs=1 skip=32 count=4 2>/dev/null)
  [ "$sig" = "NXSB" ] && apfs_ok=1
elif command -v sgdisk >/dev/null 2>&1; then
  sg_out=$(sgdisk --print /dev/block/sda 2>/dev/null)
  d_lba=$(printf '%s\n' "$sg_out" | awk '$NF=="darwin"{print $2; exit}')
  v_lba=$(printf '%s\n' "$sg_out" | awk '$NF=="darwin_var"{print $2; exit}')
  [ -n "$d_lba" ] && has_d=1
  [ -n "$v_lba" ] && has_v=1
  if [ -n "$d_lba" ]; then
    sig=$(dd if=/dev/block/sda bs=4096 skip="$d_lba" count=1 2>/dev/null | dd bs=1 skip=32 count=4 2>/dev/null)
    [ "$sig" = "NXSB" ] && apfs_ok=1
  fi
fi
if [ -e /dev/block/by-name/boot___OPP__ ]; then
  bmg=$(dd if=/dev/block/by-name/boot___OPP__ bs=8 count=1 2>/dev/null | tr -cd 'A-Za-z0-9!')
  bgz=$(dd if=/dev/block/by-name/boot___OPP__ bs=1 skip=4096 count=2 2>/dev/null | od -An -tx1 | tr -d ' \n')
  if [ "$bmg" = "ANDROID!" ] && [ "$bgz" = "1f8b" ]; then opp_ios=1; fi
fi
echo "D=$has_d V=$has_v APFS=$apfs_ok OPP=$opp_ios"
'@ -replace '__OPP__', $OppSlotHint
                $pr = Invoke-RootQuiet $probeSh ($directUid -eq "0")
                if ($pr.Text -match 'D=(\d)\s+V=(\d)\s+APFS=(\d)\s+OPP=(\d)') {
                    $hasD = ($Matches[1] -eq "1")
                    $hasV = ($Matches[2] -eq "1")
                    $apfsOk = ($Matches[3] -eq "1")
                    $oppIos = ($Matches[4] -eq "1")
                    $info.HasIosPartitions = ($hasD -and $hasV)
                    $info.HasValidApfs = $apfsOk
                    $info.OppositeSlotHasIos = $oppIos
                    if (-not $info.HasIosPartitions) {
                        $info.DetectedBootMode = "none"
                    } elseif ($oppIos) {
                        $info.DetectedBootMode = "opposite_slot"
                    } else {
                        $info.DetectedBootMode = "ramboot"
                    }
                }
            } else {
                $info.DetectedBootMode = if ($savedMode) { $savedMode } else { "unknown" }
            }
            return $info
        }
    }

    if ($Fastboot -and $Fastboot -ne "<fastboot.exe>") {
        $fbOut = (Invoke-Native $Fastboot @("devices")).Output.Trim()
        if (-not [string]::IsNullOrWhiteSpace($fbOut)) {
            if ($fbOut -match 'xnuloader') {
                $info.ConnState = "xnuloader_fastboot"
                $info.ConnLabel = "xnuloader Fastboot（驻留引导器）"
                $info.HasIosPartitions = $true
                $info.HasValidApfs = $true
                $info.DetectedBootMode = if ($savedMode) { $savedMode } else { "opposite_slot" }
                return $info
            }
            $slotRaw = (Invoke-Native $Fastboot ($SelArgs + @("getvar", "current-slot"))).Output
            $curSlot = if ($slotRaw -match 'current-slot:\s*([abAB])') { $Matches[1].ToLower() } else { "" }
            $info.ConnState = "abl_fastboot"
            $info.CurrentSlot = $curSlot
            $info.ConnLabel = if ($curSlot) { "ABL Fastboot (current-slot=$curSlot)" } else { "ABL Fastboot" }

            $psD = (Invoke-Native $Fastboot ($SelArgs + @("getvar", "partition-size:darwin"))).Output
            $psV = (Invoke-Native $Fastboot ($SelArgs + @("getvar", "partition-size:darwin_var"))).Output
            $hasD = ($psD -match 'partition-size:darwin:\s*0x[1-9a-fA-F]')
            $hasV = ($psV -match 'partition-size:darwin_var:\s*0x[1-9a-fA-F]')
            $info.HasIosPartitions = ($hasD -and $hasV)
            $info.HasValidApfs = $info.HasIosPartitions
            if (-not $info.HasIosPartitions) {
                $info.DetectedBootMode = "none"
            } elseif ($curSlot -eq $OppSlotHint) {
                $info.DetectedBootMode = "opposite_slot"
            } elseif ($savedMode) {
                $info.DetectedBootMode = $savedMode
            } else {
                $info.DetectedBootMode = "unknown"
            }
            return $info
        }
    }

    $hp = Invoke-HotQuiet @("ping")
    if ($hp.Code -eq 0 -and $hp.Text -match "status=0") {
        $iosVer = ""
        $sv = Invoke-HotQuiet @("sysctl", "kern.osversion")
        if ($sv.Code -eq 0 -and $sv.Text -match "status=0:\s*([^\r\n]+)") {
            $iosVer = $Matches[1].Trim()
        }
        $info.ConnState = "ios_running"
        $info.IosVersion = $iosVer
        $info.ConnLabel = if ($iosVer) { "iOS 26 运行中 ($iosVer, hotd 在线)" } else { "iOS 26 运行中 (hotd 在线)" }
        $info.HasIosPartitions = $true
        $info.HasValidApfs = $true
        $info.DetectedBootMode = if ($savedMode) { $savedMode } else { "unknown" }
        return $info
    }

    return $info
}

function Save-AndroidSlotRecord([string]$Slot) {
    if ($Slot -notin @("a", "b") -or $DryRun) { return }
    try {
        New-Item -ItemType Directory -Force -Path (Split-Path $SlotRecord -Parent) | Out-Null
        $Slot | Set-Content -Path $SlotRecord -Encoding ASCII
    } catch {}
}

function Get-LastCleanLine([string]$Text) {
    if ([string]::IsNullOrWhiteSpace($Text)) { return "" }
    $lines = @($Text -split "`r?`n" | ForEach-Object { $_.Trim() } | Where-Object { $_ -and $_ -notmatch '^\*' })
    if ($lines.Count -eq 0) { return "" }
    return $lines[$lines.Count - 1]
}

function Resolve-AndroidSlot {
    if (-not [string]::IsNullOrWhiteSpace($AndroidSlot)) {
        return @{ Slot = $AndroidSlot.ToLower(); Source = "命令行参数 -AndroidSlot"; LiveVerified = $false }
    }
    if ($Adb) {
        $st = Get-LastCleanLine (Invoke-Native $Adb ($SelArgs + @("get-state"))).Output
        if ($st -in @("device", "recovery")) {
            $sfx = (Get-LastCleanLine (Invoke-Native $Adb ($SelArgs + @("shell", "getprop ro.boot.slot_suffix"))).Output).ToLower()
            if ($sfx -eq "_a" -or $sfx -eq "_b") {
                $slot = $sfx.TrimStart("_")
                Save-AndroidSlotRecord $slot
                $srcLabel = if ($st -eq "recovery") { "TWRP ADB ro.boot.slot_suffix" } else { "安卓 ADB ro.boot.slot_suffix" }
                return @{ Slot = $slot; Source = $srcLabel; LiveVerified = $true }
            }
        }
    }
    if (Test-Path -LiteralPath $SlotRecord) {
        $saved = (Get-Content -LiteralPath $SlotRecord -ErrorAction SilentlyContinue | Out-String).Trim().ToLower()
        if ($saved -in @("a", "b")) {
            return @{ Slot = $saved; Source = "backups\android-slot.txt"; LiveVerified = $false }
        }
    }
    if ($Fastboot -and $Fastboot -ne "<fastboot.exe>") {
        $fbDevs = (Invoke-Native $Fastboot @("devices")).Output.Trim()
        if (-not [string]::IsNullOrWhiteSpace($fbDevs) -and $fbDevs -notmatch 'xnuloader') {
            $raw = (Invoke-Native $Fastboot ($SelArgs + @("getvar", "current-slot"))).Output
            if ($raw -match 'current-slot:\s*([abAB])') {
                $slot = $Matches[1].ToLower()
                Save-AndroidSlotRecord $slot
                return @{ Slot = $slot; Source = "ABL Fastboot current-slot"; LiveVerified = $true }
            }
        }
    }
    return @{ Slot = ""; Source = "未检测到在线设备"; LiveVerified = $false }
}

$SlotInfo = Resolve-AndroidSlot
$DetectedAndroidSlot = $SlotInfo.Slot
$SlotSource = $SlotInfo.Source
$OppositeSlot = if ($DetectedAndroidSlot -eq "a") { "b" } elseif ($DetectedAndroidSlot -eq "b") { "a" } else { "" }

Write-Host "=== hakios-pkr110-ios26 启动与动态槽位刷写工具 ==="
Write-Host "运行模式     : $Mode"
Write-Host "Fastboot     : $Fastboot"
if ($DetectedAndroidSlot) {
    Write-Host "原厂安卓槽位 : Slot $DetectedAndroidSlot（来源: $SlotSource；永久保护，绝不修改 boot_$DetectedAndroidSlot）" -ForegroundColor Cyan
    Write-Host "iOS 对侧槽位 : Slot $OppositeSlot（boot_$OppositeSlot）" -ForegroundColor Green
} else {
    Write-Host "原厂安卓槽位 : 未检测到在线设备（将在连接设备后实时识别 a/b，绝不默认写死 B 槽位）" -ForegroundColor Yellow
    Write-Host "iOS 对侧槽位 : 待识别安卓槽位后自动计算" -ForegroundColor Yellow
}

if ($Mode -eq "reboot-ios") {
    $stInfo = Detect-DeviceAndIosState $DetectedAndroidSlot $OppositeSlot
    Write-Host ""
    Write-Host "=== iOS 26 安装与启动方式检测结果 ===" -ForegroundColor Cyan
    Write-Host ("  当前手机状态 : {0} ({1})" -f $stInfo.ConnLabel, $stInfo.ConnState)
    Write-Host ("  iOS 分区检测 : {0}（APFS 有效: {1}）" -f $(if ($stInfo.HasIosPartitions) { "已检测到 darwin / darwin_var" } else { "未检测到 iOS 26 分区" }), $stInfo.HasValidApfs)
    $modeLabel = switch ($stInfo.DetectedBootMode) {
        "opposite_slot" { "安卓对侧槽位 boot_$OppositeSlot 启动" }
        "ramboot"       { "RAM-boot（内存启动）" }
        "none"          { "未刷入 iOS 26" }
        default         { "未知（请提供 96 MiB 镜像或检查 root/备份记录）" }
    }
    Write-Host ("  历史启动方式 : {0}（boot_$OppositeSlot 含 iOS 特征={1}，本地记录='{2}'）" -f $modeLabel, $stInfo.OppositeSlotHasIos, $stInfo.SavedBootMode)

    if ($stInfo.ConnState -eq "ios_running") {
        Write-Host "[完成] 手机当前已经在 iOS 26 系统中运行，无需再次重启！" -ForegroundColor Green
        exit 0
    }
    if ($stInfo.ConnState -eq "none") {
        throw "未检测到在线手机！请将手机连接电脑（安卓 USB 调试、TWRP 或 Fastboot 模式均可）。"
    }
    if (-not $stInfo.HasIosPartitions -and $stInfo.ConnState -ne "xnuloader_fastboot") {
        throw "未在手机上检测到 iOS 26 系统分区（darwin / darwin_var）！请先通过向导完成分区与刷入 iOS 26 后再使用重启到 iOS 26 功能。"
    }
    if ($stInfo.ConnState -in @("android", "twrp") -and $stInfo.HasIosPartitions -and -not $stInfo.HasValidApfs -and $stInfo.DetectedBootMode -ne "unknown") {
        throw "检测到 darwin 分区但未包含有效的 APFS 系统（缺少 NXSB 签名）！请先执行第 9 步刷入 iOS 系统分区。"
    }

    $useOpp = ($stInfo.DetectedBootMode -eq "opposite_slot")
    $useRam = (-not $useOpp)
    if ($useRam) {
        if (-not (Test-Path -LiteralPath $Image)) {
            throw "检测到之前为 RAM-boot（内存启动）方式，但未找到 96 MiB 启动镜像: $Image。请先编译第 10 步或通过参数 -Image 指定镜像路径。"
        }
        $imgLen = (Get-Item -LiteralPath $Image).Length
        if ($imgLen -ne $ExpectedBytes) {
            throw "启动镜像大小必须严格为 96 MiB ($ExpectedBytes 字节)，当前为 $imgLen 字节！"
        }
    }

    if ($DryRun) {
        Write-Host ""
        Write-Host "=== 干跑预览模式（不会向手机发送任何命令） ===" -ForegroundColor Yellow
        if ($useOpp) {
            Write-Host "  [判定] 之前刷入方式为【安卓对侧槽位 boot_$OppositeSlot】，将：" -ForegroundColor Green
            if ($stInfo.ConnState -in @("android", "twrp")) { Write-Host "    1. adb reboot bootloader -> 等待 ABL Fastboot" }
            if ($stInfo.ConnState -eq "xnuloader_fastboot") { Write-Host "    1. fastboot -s xnuloader reboot-bootloader -> 等待 ABL Fastboot" }
            Write-Host "    2. fastboot set_active $OppositeSlot"
            Write-Host "    3. fastboot reboot（进入 iOS 26，不改写任何分区）"
        } else {
            Write-Host "  [判定] 之前刷入方式为【RAM-boot 内存启动】，将：" -ForegroundColor Green
            if ($stInfo.ConnState -in @("android", "twrp")) { Write-Host "    1. adb reboot bootloader -> 等待 ABL Fastboot" }
            Write-Host "    2. fastboot boot `"$Image`"（不动任何槽位）"
        }
        exit 0
    }

    if ($stInfo.ConnState -in @("android", "twrp")) {
        if ($stInfo.ConnState -eq "twrp") { Clear-RecoveryBcbIfSet }
        Write-Host "=== 正在通过 adb 将手机重启到 Fastboot 模式（等待最长 30 秒）===" -ForegroundColor Cyan
        [void](Invoke-Native $Adb ($SelArgs + @("reboot", "bootloader")) -Stream)
        $wr = Wait-AblOrAdb 30
        if ($wr.Kind -ne "abl_fastboot") { throw "等待 ABL Fastboot 超时，请手动长按【音量减 + 电源键】进入 Fastboot 后重试。" }
    } elseif ($stInfo.ConnState -eq "xnuloader_fastboot") {
        Write-Host "=== 正在从 xnuloader 退回 ABL Fastboot ===" -ForegroundColor Cyan
        $wr = Wait-AblOrAdb 30
        if ($wr.Kind -ne "abl_fastboot") { throw "从 xnuloader 退回 ABL Fastboot 超时。" }
    }

    if ($useOpp) {
        if (-not $DetectedAndroidSlot -or -not $OppositeSlot) {
            throw "未能识别原厂安卓槽位（a/b），已拒绝切换到未确认的对侧槽位！"
        }
        Write-Host "=== 正在切换到对侧槽位 Slot $OppositeSlot 并启动 iOS 26 ===" -ForegroundColor Green
        $r = Invoke-Native $Fastboot ($SelArgs + @("set_active", $OppositeSlot)) -Stream
        if ($r.ExitCode -ne 0) { exit $r.ExitCode }
        $r = Invoke-Native $Fastboot ($SelArgs + @("reboot")) -Stream
        if ($r.ExitCode -ne 0) { exit $r.ExitCode }
        Save-BootMode "opposite_slot"
    } else {
        Write-Host "=== 正在通过 RAM-boot 内存无损启动 iOS 26（不动任何槽位） ===" -ForegroundColor Green
        $r = Invoke-Native $Fastboot ($SelArgs + @("boot", $Image)) -Stream
        if ($r.ExitCode -ne 0) { throw "fastboot boot 失败（退出码 $($r.ExitCode)）。" }
        Save-BootMode "ramboot"
    }
    Write-Host "=== 正在等待 XNU 完成 USB Dual-CDC 枚举（最多 50 秒）... ==="
    Start-Sleep -Seconds 20
    $hp2 = @{ Code = -1; Text = "" }
    for ($wi = 0; $wi -lt 6; $wi++) {
        $hp2 = Invoke-HotQuiet @("ping")
        if ($hp2.Code -eq 0 -and $hp2.Text -match "status=0") { break }
        if ($wi -lt 5) { Start-Sleep -Seconds 5 }
    }
    if ($hp2.Code -eq 0 -and $hp2.Text -match "status=0") {
        Write-Host ("[完成] iOS 26 已启动上线: " + $hp2.Text) -ForegroundColor Green
    } else {
        Write-Host "[提示] 启动指令已发送（hotd 暂未响应，请稍候手机进入桌面）。" -ForegroundColor Yellow
    }
    exit 0
}

if ($Mode -eq "switch-android") {
    $swInfo = Detect-DeviceAndIosState $DetectedAndroidSlot $OppositeSlot
    Write-Host ""
    Write-Host "=== 一键切回原厂安卓 — 当前状态检测 ===" -ForegroundColor Cyan
    Write-Host ("  当前手机状态 : {0} ({1})" -f $swInfo.ConnLabel, $swInfo.ConnState)
    Write-Host ("  目标安卓槽位 : Slot {0}" -f $DetectedAndroidSlot)

    if ($DryRun) {
        Write-Host ""
        Write-Host "=== 干跑预览模式（不会向手机发送任何命令） ===" -ForegroundColor Yellow
        switch ($swInfo.ConnState) {
            "android"            { Write-Host "  # 手机当前已在原厂安卓系统 (Slot $($swInfo.CurrentSlot))，无需操作。" }
            "twrp"               { Write-Host "  # $Adb reboot（从 TWRP 重启回安卓）" }
            "ios_running"        { Write-Host "  # hot.py run /annibale/bin/pkr_store_ctl reboot-bootloader -> 自动监听 ABL Fastboot 或安卓 ADB -> set_active $DetectedAndroidSlot + reboot" }
            "xnuloader_fastboot" { Write-Host "  # fastboot -s xnuloader reboot-bootloader -> set_active $DetectedAndroidSlot -> reboot" }
            "abl_fastboot"       { Write-Host "  # fastboot set_active $DetectedAndroidSlot -> reboot" }
            default              { Write-Host "  # [提示] 未检测到在线设备，请连接手机后再执行。" }
        }
        exit 0
    }

    if ($swInfo.ConnState -eq "android") {
        Write-Host ("[完成] 手机当前已在原厂安卓系统（Slot {0}），无需切换！" -f $swInfo.CurrentSlot) -ForegroundColor Green
        exit 0
    }
    if ($swInfo.ConnState -eq "twrp") {
        Clear-RecoveryBcbIfSet
        Write-Host "=== 正在从 TWRP 重启回原厂安卓 ===" -ForegroundColor Green
        [void](Invoke-Native $Adb ($SelArgs + @("reboot")) -Stream)
        Write-Host "[完成] 已发送重启命令，等待安卓开机完成。" -ForegroundColor Green
        exit 0
    }
    if ($swInfo.ConnState -eq "ios_running") {
        Write-Host "=== 检测到手机处于 iOS 26，正在安全退出并切回原厂安卓 ===" -ForegroundColor Cyan
        $null = Invoke-HotQuiet @("run", "/annibale/bin/pkr_store_ctl", "reboot-bootloader")
        Write-Host "  已发送退出指令，正在同时监听 ABL Fastboot / xnuloader / 安卓 ADB（最长 90 秒）..."
        $wr = Wait-AblOrAdb 90 -AllowAdb
        if ($wr.Kind -eq "none") {
            Write-Host "[提示] 90 秒内未检测到 Fastboot 或安卓 ADB，请手动长按【音量减 + 电源键】进入 Fastboot（继续等待 60 秒）..." -ForegroundColor Yellow
            $wr = Wait-AblOrAdb 60 -AllowAdb
        }
        if ($wr.Kind -eq "none") { throw "未检测到 ABL Fastboot 或安卓 ADB 设备。" }
        if ($wr.Kind -eq "android") {
            Write-Host "[完成] 手机已直接重启回原厂安卓系统（此前为 RAM-boot 启动的 iOS 26）！" -ForegroundColor Green
            exit 0
        }
        if ($wr.Kind -eq "twrp") {
            Clear-RecoveryBcbIfSet
            [void](Invoke-Native $Adb ($SelArgs + @("reboot")) -Stream)
            Write-Host "[完成] 已从 TWRP 重启回原厂安卓。" -ForegroundColor Green
            exit 0
        }
    } elseif ($swInfo.ConnState -eq "xnuloader_fastboot") {
        Write-Host "=== 正在从 xnuloader 退回 ABL Fastboot ===" -ForegroundColor Cyan
        $wr = Wait-AblOrAdb 35
        if ($wr.Kind -ne "abl_fastboot") { throw "从 xnuloader 退回 ABL Fastboot 超时。" }
    } elseif ($swInfo.ConnState -eq "none") {
        throw "未检测到任何在线手机！请连接手机（iOS 26 / Fastboot / xnuloader / TWRP 均可）后重试。"
    }

    if (-not $DetectedAndroidSlot) {
        $fbSlotRaw = (Invoke-Native $Fastboot ($SelArgs + @("getvar", "current-slot"))).Output
        if ($fbSlotRaw -match 'current-slot:\s*([abAB])') {
            $curFb = $Matches[1].ToLower()
            throw "未找到原厂安卓槽位记录（backups\android-slot.txt），当前 Fastboot 活动槽位为 Slot $curFb。为防止误切回 iOS 槽位，请通过参数 -AndroidSlot a|b 显式指定原厂安卓槽位后重试。"
        }
        throw "未能识别原厂安卓槽位（a/b），请通过参数 -AndroidSlot a|b 显式指定后重试。"
    }
    Write-Host "=== 正在切回原厂安卓槽位 Slot $DetectedAndroidSlot ===" -ForegroundColor Green
    $r = Invoke-Native $Fastboot ($SelArgs + @("set_active", $DetectedAndroidSlot)) -Stream
    if ($r.ExitCode -ne 0) { exit $r.ExitCode }
    $r = Invoke-Native $Fastboot ($SelArgs + @("reboot")) -Stream
    if ($r.ExitCode -ne 0) { exit $r.ExitCode }
    Write-Host "[完成] 已切回原厂安卓 Slot $DetectedAndroidSlot 并重启。" -ForegroundColor Green
    exit 0
}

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
    if (Test-Path $TwrpImage) {
        $thdr = Get-AndroidImgHeader $TwrpImage
        if ($thdr) {
            Write-Host ("TWRP 镜像头  : magic={0}, hdrver={1}, kernel_size={2}, ramdisk_size={3}" -f $thdr.Magic, $thdr.HeaderVersion, $thdr.KernelSize, $thdr.RamdiskSize)
            if ($BootOnly -and $thdr.HeaderVersion -ge 3 -and $thdr.KernelSize -eq 0) {
                throw "【已拦截】该 TWRP 镜像为 GKI 2.0 recovery 分区 ramdisk 镜像（hdrver=$($thdr.HeaderVersion), kernel_size=0，不含内核），在一加 Ace 5 Pro (SM8750) 上无法使用 'fastboot boot' 临时启动（否则会触发回退到另一槽位）！请取消勾选「仅临时启动 TWRP」，改为刷入 recovery_$DetectedAndroidSlot（工具会自动先备份原厂 recovery_$DetectedAndroidSlot）。"
            }
        }
    }
}

if ($DryRun) {
    Write-Host ""
    Write-Host "=== 干跑预览模式（不会向手机发送任何真实命令） ===" -ForegroundColor Yellow
    if ($FromAdb) { Write-Host "  # 若手机不在 Fastboot，则执行: adb reboot bootloader 并轮询等待最多 30 秒" }
    switch ($Mode) {
        "ramboot" {
            Write-Host "  $Fastboot $($SelArgs -join ' ') boot `"$Image`""
            Write-Host "  # 等待 28 秒后被动探测 COM5 hotd"
        }
        { $_ -in @("flash-opposite", "flash-b") } {
            if ($DetectedAndroidSlot) {
                Write-Host "  # 原厂保护校验: 绝不修改 boot_$DetectedAndroidSlot（槽位来源: $SlotSource）"
                Write-Host "  $Fastboot $($SelArgs -join ' ') flash boot_$OppositeSlot `"$Image`""
                Write-Host "  $Fastboot $($SelArgs -join ' ') set_active $OppositeSlot"
                Write-Host "  $Fastboot $($SelArgs -join ' ') reboot"
            } else {
                Write-Host "  # [待识别] 当前未检测到在线设备且无 backups\android-slot.txt，实际执行时将在连接 ADB/TWRP/Fastboot 后实时识别安卓槽位（绝不默认写死 B 槽位）" -ForegroundColor Yellow
            }
        }
        "switch-android" {
            if ($DetectedAndroidSlot) {
                Write-Host "  $Fastboot $($SelArgs -join ' ') set_active $DetectedAndroidSlot"
                Write-Host "  $Fastboot $($SelArgs -join ' ') reboot"
            } else {
                Write-Host "  # [待识别] 实际执行时将在连接设备后实时识别原厂安卓槽位（绝不默认写死 Slot a）" -ForegroundColor Yellow
            }
        }
        "flash-twrp" {
            if ($BootOnly) {
                Write-Host "  $Fastboot $($SelArgs -join ' ') boot `"$TwrpImage`""
            } else {
                $slotDisp = if ($DetectedAndroidSlot) { $DetectedAndroidSlot } else { "<实时识别>" }
                Write-Host "  # 若有 Root ADB，先自动备份 /dev/block/by-name/recovery_$slotDisp -> backups\recovery_$slotDisp.stock.img"
                Write-Host "  $Fastboot $($SelArgs -join ' ') set_active $slotDisp"
                Write-Host "  $Fastboot $($SelArgs -join ' ') flash recovery_$slotDisp `"$TwrpImage`""
                Write-Host "  $Fastboot $($SelArgs -join ' ') reboot recovery"
                Write-Host "  # 自动等待 TWRP ADB 上线 -> 自动关闭 MTP -> 自动校验 /data 解密与读写挂载 -> 自动启用 checkpoint=enable"
            }
        }
    }
    exit 0
}

if ($Mode -eq "flash-twrp" -and -not $ForceReflash -and $Adb) {
    $preOut = (Invoke-Native $Adb ($SelArgs + @("get-state"))).Output.Trim()
    $preState = ($preOut -split "`r?`n" | Where-Object { $_ -notmatch '^\*' } | Select-Object -Last 1)
    if ($preState) { $preState = $preState.Trim() }
    if ($preState -eq "recovery") {
        $preTwrp = (Invoke-Native $Adb ($SelArgs + @("shell", "getprop ro.twrp.version"))).Output.Trim()
        if (-not [string]::IsNullOrWhiteSpace($preTwrp)) {
            Write-Host "[跳过刷写] 检测到手机已在 TWRP Recovery 中（$preTwrp），直接执行自动就绪检查（如需重刷请加 -ForceReflash）..." -ForegroundColor Cyan
            [void](Prepare-TwrpForShrink)
            exit 0
        }
    }
}

function Test-BootSlotIsIosImage([string]$Slot, [bool]$DirectRoot) {
    if ($Slot -notin @("a", "b") -or -not $Adb) { return $false }
    $markerSh = "if [ -e /dev/block/by-name/boot_$Slot ]; then mg=`$(dd if=/dev/block/by-name/boot_$Slot bs=8 count=1 2>/dev/null | tr -cd 'A-Za-z0-9!'); gz=`$(dd if=/dev/block/by-name/boot_$Slot bs=1 skip=4096 count=2 2>/dev/null | od -An -tx1 | tr -d ' \n'); if [ `"`$mg`" = `"ANDROID!`" ] && [ `"`$gz`" = `"1f8b`" ]; then echo IOS_BOOT; else echo CLEAN_BOOT; fi; else echo NO_PART; fi"
    $mOut = (Invoke-RootQuiet $markerSh $DirectRoot).Text
    return ($mOut -match 'IOS_BOOT')
}

$devs = Wait-FastbootDevice 2
if ([string]::IsNullOrWhiteSpace($devs) -and $FromAdb -and $Adb) {
    $adbRaw = (Invoke-Native $Adb ($SelArgs + @("get-state"))).Output.Trim()
    $adbState = Get-LastCleanLine $adbRaw
    if ($adbState -in @("device", "recovery")) {
        if (-not $DetectedAndroidSlot) {
            $sfxNow = (Get-LastCleanLine (Invoke-Native $Adb ($SelArgs + @("shell", "getprop ro.boot.slot_suffix"))).Output).ToLower()
            if ($sfxNow -eq "_a" -or $sfxNow -eq "_b") {
                $DetectedAndroidSlot = $sfxNow.TrimStart("_")
                $OppositeSlot = if ($DetectedAndroidSlot -eq "a") { "b" } else { "a" }
                $SlotSource = if ($adbState -eq "recovery") { "TWRP ADB ro.boot.slot_suffix" } else { "安卓 ADB ro.boot.slot_suffix" }
                Save-AndroidSlotRecord $DetectedAndroidSlot
                Write-Host "[槽位识别] 已从 $SlotSource 实时识别: 原厂安卓 Slot $DetectedAndroidSlot / iOS 对侧 Slot $OppositeSlot" -ForegroundColor Cyan
            }
        }
        if ($Mode -eq "flash-twrp" -and -not $BootOnly -and $DetectedAndroidSlot) {
            Backup-StockRecovery $DetectedAndroidSlot
        }
        if ($Mode -in @("flash-opposite", "flash-b") -and $DetectedAndroidSlot) {
            $duidChk = Get-LastCleanLine (Invoke-Native $Adb ($SelArgs + @("shell", "id -u"))).Output
            $hasDirectRoot = ($duidChk -eq "0")
            $hasAnyRoot = $hasDirectRoot
            if (-not $hasAnyRoot) {
                $suidChk = Get-LastCleanLine (Invoke-Native $Adb ($SelArgs + @("shell", "su -c 'id -u'"))).Output
                $hasAnyRoot = ($suidChk -eq "0")
            }
            if ($hasAnyRoot -and (Test-BootSlotIsIosImage $DetectedAndroidSlot $hasDirectRoot)) {
                throw "【安全拦截】检测到 boot_$DetectedAndroidSlot 已包含 iOS/xnuloader 启动镜像特征（ANDROID! + gzip），疑似安卓槽位识别颠倒！已中止刷写，请核实后重试。"
            }
            Backup-StockOppositeBoot $OppositeSlot
        }
        if ($adbState -eq "recovery") {
            Clear-RecoveryBcbIfSet
        }
        Write-Host "=== 正在通过 adb 将手机重启到 Fastboot 模式（轮询等待最多 40 秒）==="
        [void](Invoke-Native $Adb ($SelArgs + @("reboot", "bootloader")) -Stream)
        $devs = Wait-FastbootDevice 40
    } else {
        Write-Host "[提示] 当前 ADB 状态为 '$adbState'，尝试继续等待 Fastboot..." -ForegroundColor Yellow
        $devs = Wait-FastbootDevice 15
    }
}
if ([string]::IsNullOrWhiteSpace($devs.Trim())) {
    $pnpProblem = Find-UnboundFastbootPnpDevice
    $hasD00d = Test-FastbootD00dDriverInstalled
    if ($pnpProblem -or (-not $hasD00d)) {
        Write-Host "[诊断] 手机可能已进入 Fastboot (USB\VID_18D1&PID_D00D)，但 Windows 缺少对应的 WHQL Fastboot 驱动！" -ForegroundColor Yellow
        Write-Host "       正在自动调用 setup-usb-driver.ps1 安装微软 WHQL 驱动并重新扫描设备..." -ForegroundColor Cyan
        $drvScript = Join-Path $PSScriptRoot "setup-usb-driver.ps1"
        if (Test-Path -LiteralPath $drvScript) {
            $id = [Security.Principal.WindowsIdentity]::GetCurrent()
            $isAdmin = (New-Object Security.Principal.WindowsPrincipal($id)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
            if ($isAdmin) {
                & $drvScript
            } else {
                try {
                    $p = Start-Process -FilePath "powershell.exe" -ArgumentList ("-NoProfile -ExecutionPolicy Bypass -File `"$drvScript`"") -Verb RunAs -Wait -PassThru
                    Write-Host ("[诊断] setup-usb-driver.ps1 已结束（退出码 {0}）。" -f $p.ExitCode) -ForegroundColor Cyan
                } catch {
                    Write-Host "[警告] 未能完成 UAC 提权安装 Fastboot 驱动: $($_.Exception.Message)" -ForegroundColor Yellow
                }
            }
        }
        try { [void](Invoke-Native "pnputil.exe" @("/scan-devices")) } catch {}
        $devs = Wait-FastbootDevice 20
    }
}
Write-Host "当前 fastboot 设备:`n$devs"
if ([string]::IsNullOrWhiteSpace($devs.Trim())) {
    if (Find-UnboundFastbootPnpDevice) {
        throw "检测到 Fastboot/Android USB 设备存在驱动异常（设备管理器黄色感叹号，通常是缺少 VID_18D1&PID_D00D 驱动）！请同意 UAC 弹窗安装 WHQL Fastboot 驱动，或在设备管理器右键「Android」更新驱动。"
    }
    throw "未检测到任何 Fastboot 设备！请按住 音量减 + 电源键 确认处于 Fastboot 界面，或更换 USB 数据线/电脑后置 USB 口重试。"
}

if (-not $DetectedAndroidSlot) {
    $SlotInfo = Resolve-AndroidSlot
    $DetectedAndroidSlot = $SlotInfo.Slot
    $SlotSource = $SlotInfo.Source
    $OppositeSlot = if ($DetectedAndroidSlot -eq "a") { "b" } elseif ($DetectedAndroidSlot -eq "b") { "a" } else { "" }
    if ($DetectedAndroidSlot) {
        Write-Host "[槽位识别] 已在 Fastboot 阶段实时识别: 原厂安卓 Slot $DetectedAndroidSlot（来源: $SlotSource）/ iOS 对侧 Slot $OppositeSlot" -ForegroundColor Cyan
    }
}
if ($Mode -in @("flash-opposite", "flash-b", "flash-twrp", "switch-android") -and -not ($Mode -eq "flash-twrp" -and $BootOnly) -and -not $DetectedAndroidSlot) {
    throw "【安全拦截】未能自动识别当前手机的原厂安卓槽位（a 或 b）！已拒绝按默认 Slot a 猜测刷写 boot_b。请先连接安卓/TWRP 运行第 2 步，或显式传入 -AndroidSlot a|b。"
}
if ($Mode -eq "flash-b" -and $DetectedAndroidSlot -eq "b") {
    throw "【安全拦截】当前检测到原厂安卓就在 Slot b！已拒绝 flash-b，请使用 -Mode flash-opposite（刷入对侧 boot_a）。"
}

switch ($Mode) {
    "ramboot" {
        Write-Host "=== 正在内存无损启动 iOS 26（boot_a 与 boot_b 均保持不变） ===" -ForegroundColor Green
        $r = Invoke-Native $Fastboot ($SelArgs + @("boot", $Image)) -Stream
        if ($r.ExitCode -ne 0) { throw "fastboot boot 失败（退出码 $($r.ExitCode)）。" }
        Write-Host "=== 正在等待 XNU 完成 USB Dual-CDC 枚举（最多 50 秒）... ==="
        Start-Sleep -Seconds 20
        $hp2 = @{ Code = -1; Text = "" }
        for ($wi = 0; $wi -lt 6; $wi++) {
            $hp2 = Invoke-HotQuiet @("ping")
            if ($hp2.Code -eq 0 -and $hp2.Text -match "status=0") { break }
            if ($wi -lt 5) { Start-Sleep -Seconds 5 }
        }
        if ($hp2.Code -eq 0 -and $hp2.Text -match "status=0") {
            Write-Host ("[完成] iOS 26 已启动上线: " + $hp2.Text) -ForegroundColor Green
        } else {
            Write-Host "[提示] hotd 暂未响应（不影响 RAM-boot 启动，可稍后等待手机进入系统或检查 USB 串口驱动）。" -ForegroundColor Yellow
        }
        Write-Host "[完成] RAM-boot 启动指令已发送。" -ForegroundColor Green
        Save-BootMode "ramboot"
    }
    { $_ -in @("flash-opposite", "flash-b") } {
        $liveFbRaw = (Invoke-Native $Fastboot ($SelArgs + @("getvar", "current-slot"))).Output
        $liveFbSlot = if ($liveFbRaw -match 'current-slot:\s*([abAB])') { $Matches[1].ToLower() } else { "" }
        if ($liveFbSlot -and $SlotSource -eq "backups\android-slot.txt" -and $liveFbSlot -ne $DetectedAndroidSlot) {
            Write-Host ""
            Write-Host "【注意】实时 Fastboot current-slot 为 Slot $liveFbSlot，与 backups\android-slot.txt 记录的 Slot $DetectedAndroidSlot 不一致！" -ForegroundColor Yellow
            Write-Host "        可能原因：(1) 手机当前已切至对侧 iOS 槽位；或 (2) 安卓 OTA 更新后实际原厂槽位已变更为 Slot $liveFbSlot。" -ForegroundColor Yellow
            Write-Host "        请务必确认当前原厂安卓究竟位于哪个槽位后再输入 yes！" -ForegroundColor Yellow
        }
        if (-not $Force) {
            Write-Host ""
            Write-Host "【注意】原厂安卓位于 Slot $DetectedAndroidSlot（来源: $SlotSource；永久保护，绝不修改 boot_$DetectedAndroidSlot）。" -ForegroundColor Cyan
            Write-Host "        即将把 iOS 26 刷入对侧槽位 boot_$OppositeSlot 并切换活动槽位至 $OppositeSlot！" -ForegroundColor Yellow
            $confirm = Read-Host "请切换英文输入法输入 yes 确认继续（不区分大小写，其他任意输入取消）"
            if ($confirm.Trim().ToLower() -ne "yes") { Write-Host "已安全取消。"; exit 0 }
        }
        $r = Invoke-Native $Fastboot ($SelArgs + @("flash", "boot_$OppositeSlot", $Image)) -Stream
        if ($r.ExitCode -ne 0) { exit $r.ExitCode }
        $r = Invoke-Native $Fastboot ($SelArgs + @("set_active", $OppositeSlot)) -Stream
        if ($r.ExitCode -ne 0) { exit $r.ExitCode }
        $r = Invoke-Native $Fastboot ($SelArgs + @("reboot")) -Stream
        if ($r.ExitCode -ne 0) { exit $r.ExitCode }
        Save-BootMode "opposite_slot"
        Write-Host "[完成] 已刷入对侧槽位 boot_$OppositeSlot 并激活 Slot $OppositeSlot 重启。" -ForegroundColor Green
    }
    "switch-android" {
        if (-not $DetectedAndroidSlot) {
        $fbSlotRaw = (Invoke-Native $Fastboot ($SelArgs + @("getvar", "current-slot"))).Output
        if ($fbSlotRaw -match 'current-slot:\s*([abAB])') {
            $curFb = $Matches[1].ToLower()
            throw "未找到原厂安卓槽位记录（backups\android-slot.txt），当前 Fastboot 活动槽位为 Slot $curFb。为防止误切回 iOS 槽位，请通过参数 -AndroidSlot a|b 显式指定原厂安卓槽位后重试。"
        }
        throw "未能识别原厂安卓槽位（a/b），请通过参数 -AndroidSlot a|b 显式指定后重试。"
    }
    Write-Host "=== 正在切回原厂安卓槽位 Slot $DetectedAndroidSlot ===" -ForegroundColor Green
        $r = Invoke-Native $Fastboot ($SelArgs + @("set_active", $DetectedAndroidSlot)) -Stream
        if ($r.ExitCode -ne 0) { exit $r.ExitCode }
        $r = Invoke-Native $Fastboot ($SelArgs + @("reboot")) -Stream
        if ($r.ExitCode -ne 0) { exit $r.ExitCode }
        Write-Host "[完成] 已切回原厂安卓 Slot $DetectedAndroidSlot 并重启。" -ForegroundColor Green
    }
    "flash-twrp" {
        if ($BootOnly) {
            Write-Host "=== 正在临时内存启动 TWRP（不覆盖原厂 Recovery） ===" -ForegroundColor Green
            $r = Invoke-Native $Fastboot ($SelArgs + @("boot", $TwrpImage)) -Stream
            if ($r.ExitCode -ne 0) { throw "fastboot boot TWRP 失败（退出码 $($r.ExitCode)）。" }
            Write-Host "[完成] 已发送 TWRP 临时启动指令，正在自动等待并配置 TWRP..." -ForegroundColor Cyan
            [void](Prepare-TwrpForShrink)
        } else {
            if (-not $Force) {
                Write-Host ""
                Write-Host "【注意】即将把 TWRP 刷入 recovery_$DetectedAndroidSlot 并重启进入 TWRP。" -ForegroundColor Yellow
                $confirm = Read-Host "请切换英文输入法输入 yes 确认继续（不区分大小写，其他任意输入取消）"
                if ($confirm.Trim().ToLower() -ne "yes") { Write-Host "已安全取消。"; exit 0 }
            }
            Write-Host "=== 正在确认活动槽位为 Slot $DetectedAndroidSlot 并刷入 recovery_$DetectedAndroidSlot ===" -ForegroundColor Green
            $r = Invoke-Native $Fastboot ($SelArgs + @("set_active", $DetectedAndroidSlot)) -Stream
            if ($r.ExitCode -ne 0) { exit $r.ExitCode }
            $r = Invoke-Native $Fastboot ($SelArgs + @("flash", "recovery_$DetectedAndroidSlot", $TwrpImage)) -Stream
            if ($r.ExitCode -ne 0) { exit $r.ExitCode }
            $r = Invoke-Native $Fastboot ($SelArgs + @("reboot", "recovery")) -Stream
            if ($r.ExitCode -ne 0) { exit $r.ExitCode }
            Write-Host "[完成] 已刷入 recovery_$DetectedAndroidSlot 并重启进入 TWRP，正在自动等待并配置 TWRP..." -ForegroundColor Green
            [void](Prepare-TwrpForShrink)
        }
    }
}
exit 0
