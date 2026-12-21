# 安全刷写、分区缩容与双系统切换

> [!CAUTION]
> **严禁刷写、擦除或修改原厂 `boot_a`（安卓）分区！**
> 每次测试新镜像请**务必先用 `ramboot.cmd`（`fastboot boot`）**进行内存无损启动测试，确认稳定后再刷入 `boot_b`。
> 分区缩容（`partition-ios.cmd`）与还原原厂 GPT（`restore-stock.cmd`）**必然导致安卓 `userdata` 全部数据被清空**，请先阅读 [../DISCLAIMER.md](../DISCLAIMER.md)。

## 一、GPT 备份、缩容与还原原厂（Root 安卓）

| 启动器 | 作用 | 安全确认 / 限制 |
|---|---|---|
| **`backup-gpt.cmd`** | 100% 只读备份 `sda` 主/备 GPT 与 `persist`/`modemst1`/`modemst2`/`fsg`/`fsc`，生成 `SHA256SUMS.txt` 并做 CRC32 校验 | 无风险（只读）；请把备份目录额外拷到 U 盘或网盘 |
| **`partition-ios.cmd`** | 缩容 `userdata` 创建 1 MiB 对齐的 `darwin`（16 GiB）、`darwin_var`、`darwin_nvram`（32 MiB） | 强制保留 ≥32 GiB 安卓空间；须切换英文输入法逐字输入 `I UNDERSTAND DATA LOSS RISK`；**写入后须进 Recovery 格式化 `userdata`** |
| **`restore-stock.cmd`** | 校验 `SHA256SUMS.txt` 与 CRC32 后写回原厂主/备 GPT，移除 `darwin*` 分区 | 须切换英文输入法逐字输入 `RESTORE STOCK`；**还原后须切回 Slot A 并在 Recovery 格式化 `userdata`** |

```powershell
# 1. 先干跑预览（不连接/不写入手机）
.\partition-ios.cmd -IosGib 64 -DryRun

# 2. 只读备份原厂 GPT 与校准分区
.\backup-gpt.cmd

# 3. 缩容 userdata（会清空安卓数据！提前全量备份！）
.\partition-ios.cmd -IosGib 64

# 4. 彻底退出并还原原厂 GPT
.\restore-stock.cmd -BackupDir backups\gpt-YYYYMMDD-HHMMSS
```

## 二、安全 RAM-boot 测试与 `boot_b` 持久化（Fastboot）

全部启动脚本位于仓库根目录，自动查找 `fastboot.exe`（可自动下载官方 Google `platform-tools`），遇到 `xnuloader` fastboot 时自动重启回 ABL fastboot，并严格校验镜像大小精确等于 **96 MiB（`100,663,296` 字节）**。

| 启动器 | 作用 | 分区安全性 |
|---|---|---|
| **`ramboot.cmd`** | `fastboot boot` 内存无损启动，等待 28 秒后被动探测 `COM5` `hotd` | **`boot_a` 与 `boot_b` 均不改动** |
| **`flash-bootb.cmd`** | 仅刷入 `boot_b` 并切换到 `b` 槽位重启（须输入 `YES`） | **永不修改原厂 `boot_a`** |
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
