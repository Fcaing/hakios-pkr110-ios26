# 安全刷写、分区缩容与双系统切换

> [!CAUTION]
> **严禁刷写、擦除或修改原厂 `boot_a`（安卓）分区！**
> 每次测试新镜像请**务必先用 `ramboot.cmd`（`fastboot boot`）**进行内存无损启动测试，确认稳定后再刷入 `boot_b`。
> `partition-ios.cmd` 采用 **TWRP + `f2fs-shrink`（`F2FS_IOC_RESIZE_FS`）在线无损缩容**，正常流程**保留安卓应用与数据、无需格式化 `userdata`**；还原原厂 GPT 同样保留安卓数据。但任何 GPT 写入若断电/松线仍可能损坏数据或变砖，请先备份并阅读 [../DISCLAIMER.md](../DISCLAIMER.md)。

## 一、集成向导 `PKR110-iOS26-Tool.exe` 与独立还原 `restore-stock.cmd`

> 仓库根目录已将原 9 个 `.cmd` 启动器整合为 **`PKR110-iOS26-Tool.exe`**（开源 C# WinForms，源码位于 `tools/launcher/`，每步执行前须明确点击同意），仅保留独立 **`restore-stock.cmd`** 用于彻底退出并恢复原厂 GPT。
> 持久化刷写改为**动态对侧槽位（`flash-opposite`：`a→b`、`b→a` 自动检测并记录至 `backups\android-slot.txt`）**，不一定是 B 分区，永久锁死保护真实原厂安卓槽位。

### GPT 备份、缩容与还原原厂（底层脚本仍可通过 PowerShell 调用）

| 启动器 | 作用 | 安全确认 / 限制 |
|---|---|---|
| **`backup-gpt.cmd`** | 100% 只读备份 `sda` 主/备 GPT 与 `persist`/`modemst1`/`modemst2`/`fsg`/`fsc`，生成 `SHA256SUMS.txt` 并做 CRC32 校验 | 无风险（只读）；请把备份目录额外拷到 U 盘或网盘 |
| **`partition-ios.cmd`** | **TWRP 下**调用 `f2fs-shrink`（`F2FS_IOC_RESIZE_FS`）无损缩容 F2FS、干净卸载 `/data` 后立即写入新 GPT 创建 `darwin`/`darwin_var`/`darwin_nvram` | 须处于已解密 `/data` 且关闭 MTP 的兼容 TWRP；保留 ≥32 GiB 安卓空间；**保留安卓数据无需格式化** |
| **`restore-stock.cmd`** | 校验 `SHA256SUMS.txt` 与 CRC32 后写回原厂主/备 GPT，仅移除 `darwin*` 分区 | 须切换英文输入法逐字输入 `RESTORE STOCK`；**保留安卓数据无需格式化**，重启后由 `fs_mgr` 或 TWRP Resize File System 扩回满容量 |

```powershell
# 1. 先干跑预览（不连接/不写入手机）
.\partition-ios.cmd -IosGib 64 -DryRun

# 2. 只读备份原厂 GPT 与校准分区
.\backup-gpt.cmd

# 3. 进入兼容 TWRP（解密 /data 并关闭 MTP），无损缩容 F2FS 并改 GPT（保留安卓数据！）
.\partition-ios.cmd -IosGib 64

# 4. 彻底退出并还原原厂 GPT
.\restore-stock.cmd -BackupDir backups\gpt-YYYYMMDD-HHMMSS
```

## 二、安全 RAM-boot 测试与 `boot_b` 持久化（Fastboot）

全部启动脚本位于仓库根目录，自动查找 `fastboot.exe`（可自动下载官方 Google `platform-tools`），遇到 `xnuloader` fastboot 时自动重启回 ABL fastboot，并严格校验镜像大小精确等于 **96 MiB（`100,663,296` 字节）**。

| 启动器 | 作用 | 分区安全性 |
|---|---|---|
| **`ramboot.cmd`** | `fastboot boot` 内存无损启动，等待 28 秒后被动探测 `COM5` `hotd` | **`boot_a` 与 `boot_b` 均不改动** |
| **`flash-bootb.cmd`** | 自动识别原厂安卓槽位（`a` 或 `b`），仅刷入**对侧槽位**并切换启动（须输入 `YES`） | **永不修改真实原厂安卓槽位** |
| **`switch-android.cmd`** | 在 Fastboot 下执行 `set_active a` 重启回原厂安卓 | 不刷写任何镜像 |

```powershell
.\ramboot.cmd -DryRun                                # 仅预览命令
.\ramboot.cmd -Image out\boot-ios-pkr110-stage58i.img
.\ramboot.cmd -FromAdb                               # 先从安卓自动 adb reboot bootloader
.\flash-bootb.cmd -Image out\boot-ios-pkr110-stage58i.img
.\switch-android.cmd
```

> **提示：** 直接把任意 `.img` 文件拖放到 `ramboot.cmd` 或 `flash-bootb.cmd` 图标上也可直接运行；加 `-AutoDownloadPlatformTools` 可自动下载官方 `platform-tools` 到 `tools\platform-tools\`。

## 三、安装已解密 IPA（进入 iOS 26 且连接 `COM5`）

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\windows\install-ipa.ps1 "C:\你的目录\App.ipa"
```
