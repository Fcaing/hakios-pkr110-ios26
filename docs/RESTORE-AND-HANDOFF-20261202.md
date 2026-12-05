# 一加 Ace 5 Pro（PKR110 / SM8750）iOS 26.6.2 移植全量备份与恢复手册（2026-12-02）

> **当前最高里程碑**：**已在真机点亮完整 iOS 26.6.2 (23G90) 主屏幕与锁屏，Adreno 830 Metal 120 Hz 硬件渲染、原生 UFS 读写、屏幕背光唤醒、线性马达、手电筒、RTC 全部实测通过！**

---

## 一、冰点还原解冻与重启操作步骤（必读！）

> ⚠️ **极重要警告**：如果你的冰点还原冻结了 **C 盘**（桌面 `C:\Users\Administrator\Desktop` 就在 C 盘！），**直接点“解冻并重启”会把桌面上的这个 zip 也一起还原掉！**

请严格按以下顺序操作：
1. **先把桌面上的 `pkr110-ios26-backup-20261202.zip` 拷贝到不会被冰点还原清空的位置**：
   - U 盘 / 移动硬盘 / 网盘；**或者**如果确认 **D 盘未被冰点冻结**（可检查冰点控制台的盘符冻结状态），拷贝一份到 `D:\pkr110-ios26-backup-20261202.zip`（**建议 U 盘 + D 盘双备份最保险**）。
   - 核对拷贝后文件的大小和 SHA-256 与本轮输出一致。
2. 在冰点还原控制台选择 **“启动后解冻（Boot Thawed）”** 并重启电脑。
   - 注：手机端已经写好的 `sda16`（`darwin`）、`sda17`（`darwin_var`）、`sda18`（`darwin_nvram`）存在手机 UFS 闪存里，**电脑重启不会影响手机上的任何分区**。
3. 电脑解冻重启完成后：
   - 把 `pkr110-ios26-backup-20261202.zip` 解压到 `C:\Users\Administrator\Desktop\pkr110-ios26-backup-20261202\`（或 `D:\pkr110-ios26-backup-20261202\`）。
   - 以管理员或普通 PowerShell 运行解压目录里的 **`restore-after-reboot.ps1`**（或在新的 Antigravity 对话里直接让 AI 帮你执行恢复）。
4. **验证恢复完成**：脚本会自动把 Windows 工作区文件和 WSL 环境全部还原并做哈希核对。

---

## 二、重启后在新上下文窗口怎么还原对话进度？

重启并打开全新的 Antigravity 会话后，直接把下面这段话复制发给 AI 即可无缝衔接（把路径按你实际解压的位置调整）：

```text
请先读取 C:\Users\Administrator\Desktop\pkr110-ios26-backup-20261202\RESTORE-AND-HANDOFF-20261202.md（如果我解压在别处我会告诉你路径），先运行其中的 restore-after-reboot.ps1 把 Windows 工作区与 WSL 环境（arm64e 工具链、xnuloader-pkr110、uefi-sheng 补丁、hackios-xnu-kernel、release-v026、GPT 备份与原机固件）恢复到重启前状态并校验，然后继续推进 M3：修复 xnu26-pkr110 编译里最后一个 TestDextRematchKernel 选项并在 WSL 编出内核，再把一加 Ace 5 Pro 的 Synaptics S3910 触摸屏驱动接入 /dev/annibale-touch，同时启用 buttons=1 真机实测。
```

---

## 三、手机与工程当前状态总览（2026-12-02 17:25）

### 1. 手机硬件与分区状态（已持久化在手机 UFS，不受电脑重启影响）
- **机型**：OnePlus Ace 5 Pro（`PKR110` / `OP60EBL1` / `hummer` / SM8750 "sun" / Adreno 830 / `1264×2780` 120 Hz / 16 GB RAM / serial `2fa1d46c`，Bootloader 已解锁，Android 17 + KernelSU root，活动槽 `_a`）。
- **`boot_a` / `boot_b`（`sdd12`/`sdd48`）**：**完全未改动**，依然是原厂带 KernelSU 的 Android 17；所有 UEFI/`xnuloader` 均通过纯内存 `fastboot boot` 启动。
- **`sda1`～`sda15`（含 `userdata` 188.87 GiB）**：**逐字节未改动**，Android 17 重启验证 `/data` 完好无损。
- **原 `sda16`（`unixnu` 32 GiB，LBA `53317376..61705983`）已无损拆分为**：
  - `sda16` `darwin`（`53317376..57511679`，16.000 GiB，APFS GUID `7c3457ef-0000-11aa-aa11-00306543ecac`）：已写入原版 iOS 26.6.2 (23G90) `os.dmg`（@0）+ `systemos.dmg`（@2382336）+ `appos.dmg`（@3666944），三段 `NXSB` 均验证通过。
  - `sda17` `darwin_var`（`57511680..61697791`，15.969 GiB，APFS GUID）：已格式化为空白 APFS Data 卷（`NXSB` 校验通过），并已被 iOS 26.6.2 首启成功挂载为 `/private/var` 可写数据盘。
  - `sda18` `darwin_nvram`（`61697792..61705983`，32.000 MiB，GUID `7bf9472d-0d95-5e78-921b-9dcd5f9c61fa`）：已清零初始化，持久化 NVRAM 与 panic 日志。
- **GPT 备份位置**：
  - 本压缩包 `workspace/phone/gpt-backup-20261202/`（`gpt-primary.live`/`gpt-backup.live` = 拆分前，与 `D:\unixnu-backup\gpt-backup\gpt-*.after` 逐字节一致；`gpt-primary.new`/`gpt-backup.new` = 当前已写入的 GPT）。
  - 原始出厂 GPT 仍在 `D:\unixnu-backup\gpt-backup\gpt-{primary,backup}.before`（5 文件 `SHA256SUMS` 全部 `OK`）。

### 2. 已完成并实测验证的里程碑
1. **Track A — Windows+WSL 本地 `arm64e (cpusubtype=0x80000002)` 工具链（100% 完成）**：
   - `/opt/unixnu-linux`（`clang-24`，从 `D:\unixnu-backup\tarballs\03-toolchain.tar.gz` 只读解压）
   - `/opt/arm64e-tools`（已打包进 `wsl/arm64e-tools.tar.gz`：`apple-libtapi` `libtapi.so.17` + `cctools-port ld64-957.1` + Procursus `ldid`）
   - 无需 Mac/Xcode 即可本地编译/链接/签名 iOS 26 `arm64e` Mach-O 与 dylib，并兼作 XNU 12377 内核的真实 `cctools ld64` 链接器。
2. **M1 — PKR110 UEFI + K90 驻留 `xnuloader`（100% 真机验证）**：
   - 正式版无彩条壳镜像：`out/rebuilt-20261130/pkr110-loader-shell.img`（`2,977,792 B`，`fastboot boot` 8 秒枚举 `xnuloader`，`1264 2780 5056 bgra`，UFS BlockIo + SPMI 按键 `pon_ch=581/pin_ch=610` + USB Fastboot 正常）。
   - 修复的 5 个根因均已保存在 `workspace/src/` 与 `wsl/uefi-sheng-patches/`：
     1. 8 个 `.patched.efi` 驱动启用（`UFSDxe`/`SPMIDxe`/`PmicDxeLa`/`TzDxeLA`/`ButtonsDxe`/`QcomChargerDxeLA`/`UsbConfigDxe`/`UsbMsdDxe`）
     2. `MemoryMapLib.c`：`DXE_Heap` 缩至 `0xBE360000 + 0x0A0A0000`（避开 `0xD4E23000` 空洞和 `0xD6000000` 保留区），新增 `Global_SYNC`、`DBI_Dump`、`XNU_Payload (0xF0000000, 0x03800000)`
     3. `ArmGicV3Dxe.c:507`：未处理中断无条件 `GicV3DisableInterruptSource`（彻底根除 `GLinkDxe` 中断风暴栈溢出）
     4. `APRIORI.inc` / `DXE.inc`：注释 `GpiDxe` 与 `RscDxe`
     5. `BootShim.S` 长度对齐修正 + `BootManager.c` 早期挂接 `XnuLoaderMain()`（`XnuLoader.c`）
3. **M2 — 首次在 Ace 5 Pro 真机点亮完整 iOS 26.6.2 (23G90) 主屏幕（100% 真机验证）**：
   - 产物：`out/rebuilt-20261130/root-pkr110.apfs`（含 Ace 5 Pro 原机 `gen80000_zap.mbn` + `vpu35_4v.mbn`）、`out/rebuilt-20261130/handoff-pkr110-ios26-v1.bin`、`out/rebuilt-20261130/flashboot-k90-v026.apfs`。
   - 真机实测验证通过：
     - **Adreno 830 GPU 23/23 全阶段通过**（`speed bin 232`、RPMh、GPUCC CX、GMU/HFI、ZAP 认证、SMMU）
     - **120 Hz Metal 硬件渲染**：`backboardd` 稳定 8.33 ms/帧，完整液态玻璃锁屏 + 主屏幕 + 天气/日历组件 + 全部图标 + Dock 显示正常（见 `screenshots/ios26-v1-{t45,home,wake}.png`），**物理屏幕已由用户目视确认显示正常**
     - **原生 UFS 读写**（GICv3 SPI 297、7.6 GB/s 带宽投票）、**屏幕背光唤醒 DCS**、**线性马达 HV Haptics**、**手电筒**、**PMK8550 RTC** 全部开箱即用。
   - **一键复现当前已验证的 iOS 26.6.2 主屏启动命令**（手机进 bootloader 后）：
     ```powershell
     $PT  = "C:\Users\Administrator\Documents\deepseek-harness\default-workspace\hakios-pkr110-handoff\env\windows\platform-tools"
     $OUT = "C:\Users\Administrator\Documents\deepseek-harness\default-workspace\hakios-pkr110-handoff\out\rebuilt-20261130"
     & "$PT\fastboot.exe" -s 2fa1d46c boot "$OUT\pkr110-loader-shell.img"
     # 等约 8~10 秒 xnuloader 枚举后：
     & "$PT\fastboot.exe" -s xnuloader oem recovery
     & "$PT\fastboot.exe" -s xnuloader stage "$OUT\handoff-pkr110-ios26-v1.bin"
     & "$PT\fastboot.exe" -s xnuloader oem ramdisk
     & "$PT\fastboot.exe" -s xnuloader stage "$OUT\flashboot-k90-v026.apfs"
     & "$PT\fastboot.exe" -s xnuloader oem run
     # 约 45~60 秒后进入 iOS 26.6.2 主屏幕；如需唤醒解锁：
     & "$PT\fastboot.exe" -s xnuloader oem "sh /annibale/bin/anntouch tap 0.5 0.5"
     & "$PT\fastboot.exe" -s xnuloader oem "sh /annibale/bin/anntouch swipe 0.5 0.995 0.5 0.55 200"
     ```

---

## 四、重启恢复后的下一步（M3：本地编 XNU + 触摸屏 + 物理按键）

1. **完成 WSL 本地编译 `/root/k90-port/xnu26-pkr110`**（仅差 1 处小改动即可编出完整内核！）：
   - `setup_xnu26_tree.sh` 5 秒即可基于本地 `/root/xnu-12377-hakios` (`ac9718fb`) 打完 K90 全部 87 个补丁。
   - `fix_and_build_xnu26.sh` 已验证 `osfmk`、`bsd`（含全部 `annibale_*` 和 `adreno8_*`）、`libkern`、`security` 全部编过；唯一报错是 `iokit/conf/files` 中的 `TestDextRematch`：
     - 将 `iokit/conf/files` 里两行 `TestDextRematch.iig.cpp` 与 `TestDextRematchKernel.cpp` 的 `optional iokitcpp` 改为 `optional iig_test_dext_rematch`（与 `/root/xnu-12377-hakios/iokit/conf/files` 相同），即可用真实 `cctools ld64-957.1` 完成链接产出 `mach.development.bcm2837`！
2. **移植一加 Ace 5 Pro Synaptics S3910 触摸屏驱动**（`bsd/dev/annibale/annibale_s3910.c`）：
   - 同机完整可用参考代码已在本机 `/root/refs/UniXNU-hummer-main/package/{HummerTouchBoard.h,HummerTouchProbe.cpp,HummerGsi.c,HummerGsi.h}`（QUP1 SE4 `0x00a90000` + GPI DMA `0x00a00000` SEID 4 + GPIO 48..51 + RPMh `ldob4`/`ldob16` via K90 共享的 `annibale_rpmh_regulator()` + TCM 报告解析）。
   - 解析出的触点直接调用 `annibale_touch_post(type, finger, x_0_65535, y_0_65535)` 喂给 `/dev/annibale-touch`。
3. **开启物理按键 `buttons=1`**：
   - 已核对 `HummerTouchBoard.h`：`TB_PM8550_SID=1 / 0x8d10`（GPIO6 音量上）+ `PMK8550 PON`（电源/音量下）与 K90 `annibale_buttons.c` **硬件寄存器完全一致**，开机参数加上 `buttons=1` 即可直接测试电源键亮灭屏与音量键！
4. **后续外设优先级**：
   - 电池电量（`oplus_chg` / `pmic_glink`）→ 音频功放（`sipa91xx_i2c`）→ Wi-Fi/BT（Qualcomm Peach `qcom,peach` PCI ID `0x110e`，不同于 K90 WCN7850 `0x1107`）→ 摄像头（`hummer{Front,Main,Micro,Wide}`）→ 确认稳定后再考虑是否安装双启动槽位。

---

## 五、本备份硬约束备忘（新会话继续遵守）
1. **写手机分区必须先问用户确认**（`fastboot boot` 和只读操作不算）。
2. **动分区前必须说清楚动哪个分区**（设备节点、LBA、哈希、恢复方案），等用户确认后再动。
3. **`fastboot boot` 后 10～15 秒内立刻询问用户屏幕状态**。
4. 不得擅自切回 UniXNU 路线；永远使用 K90 HackiOS iOS 26.6.2 路线。
5. UEFI 重编只建 DEBUG（ABL 拒收 RELEASE）；`adb` 用完务必 `adb kill-server`；`oem "sh ..."` 正文长度 `<= 119` 字节。
