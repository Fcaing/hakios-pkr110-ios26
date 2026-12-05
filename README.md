# hakios-pkr110-ios26

OnePlus Ace 5 Pro (**PKR110**, Qualcomm **SM8750** / Snapdragon 8 Elite) 移植运行 **iOS 26.6.2 (23G90)** 的内核驱动、驻留引导器（`xnuloader`）、用户态兼容层、编译脚本与一键安装工具源码仓库（进展至 `run30`）。

> 本仓库仅包含开源代码、内核驱动、补丁、构建脚本与文档；不包含 Apple 专有系统镜像、IPSW、固件二进制或私钥/设备序列号等敏感信息。

## 目录结构

- `kernel/` — XNU 12377 (`xnu26`) PKR110 自定义驱动源码与补丁：
  - `kernel/bsd/dev/annibale/` — 音频 (`audio` / `mic` / `WCD9395`)、Iris VPU 视频硬解、Goodix 触控、CPU SCMI 调频 (`annibale_cpufreq.c`)、蓝牙 HCI、S3910 UFS、电池与温控等驱动
  - `kernel/bsd/dev/adreno8/` — Adreno 830 GPU / GMU / HFI 调频与温控 (`adreno8_hfi.c`)
  - `kernel/bsd/dev/mhi/` — Qualcomm MHI PCIe 传输与固件加载
  - `kernel/iokit/Kernel/` — `AnnibaleGPU`、`MiniIOMobileFramebuffer` (120Hz / DPU `QSEED3LITE` / YUV 合成)、`MiniIOSurface`
  - `kernel/patches/` — 基于上游 XNU 与 `hackios-xnu-kernel` 的完整差异补丁及 `ath12k` 补丁
- `userland/` — 用户态插件与兼容垫片源码：
  - `audio_plugin.c` (`AnnibaleAudio.driver` CoreAudio HAL 插件与麦克风/触觉支持)
  - `metal_compat.m` (`libannibale-metal-compat.dylib`，修复 WebKit `setOwnerWithIdentity:` 崩溃)
  - `etc/` (`inject.conf`、`rc`、`rc.jobs`)
- `xnuloader/` — UEFI / Android Fastboot 驻留引导器与 `mkpayload.py` 打包工具
- `scripts/` — WSL 内核编译/打包脚本 (`scripts/wsl/`) 与 Windows 端工具及一键装 IPA 脚本 (`scripts/windows/install-ipa.ps1`)
- `docs/` — 完整移植日志与各阶段调试报告（至 `14-Run30进度汇总与IPA一键安装指南.md`）

## 当前实测进展（Run30）

- **可用功能**：120 Hz 显示与 DPU 缩放（无撕裂）、Goodix 触控、双扬声器外放、WCD9395 麦克风录音、2.4 GHz Wi-Fi、Iris VPU (`H.264/HEVC`) 硬解、Adreno 830 GPU + BO 复用池优化、TrollStore IPA 安装/卸载、优化后的 CPU/GPU 温控与触控调频策略（解决 47.5 °C 过热）。
- **待继续修复**：Safari 网页视频循环暂停-播放问题（当前已排查至无崩溃、无 Iris/AudioHAL 报错，正在进一步抓包 `mediaplaybackd`/`audiomxd` 状态切换原因）。

## 一键安装解密后的 IPA 到 iOS 26（Windows PowerShell）

手机已通过 `xnuloader` 引导进入 iOS 26 桌面并连接 USB 后，可直接使用仓库中的 [install-ipa.ps1](scripts/windows/install-ipa.ps1)（支持 **15 MiB 以上大体积 IPA 自动分块上传**、进度显示与临时文件清理）：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\windows\install-ipa.ps1 "C:\你的软件\App.ipa"
```

若 IPA 小于 15 MiB，也可在已配置 `fastboot` 的 PowerShell 中执行免脚本单行命令（将 `C:\path\App.ipa` 替换为实际路径）：

```powershell
fastboot -s xnuloader oem push; fastboot -s xnuloader stage "C:\path\App.ipa"; fastboot -s xnuloader oem "sh pull /private/var/tmp/app.ipa"; Start-Sleep 2; fastboot -s xnuloader oem "sh /annibale/bin/trollstorehelper install /private/var/tmp/app.ipa"; Start-Sleep 5; fastboot -s xnuloader oem "sh rm /private/var/tmp/app.ipa"; fastboot -s xnuloader oem log; fastboot -s xnuloader get_staged "$env:TEMP\ipa.log"; Select-String "trollstorehelper:|annsh .* exit" "$env:TEMP\ipa.log" | Select-Object -Last 10
```

## 直接下载实测可用成品（GitHub Release `v0.30-run30`）与一键启动

如需直接在 **OnePlus Ace 5 Pro (PKR110 / SM8750)** 真机运行当前已验证的 iOS 26.6.2 (`run30`)，请前往 [Releases v0.30-run30](https://github.com/Fcaing/hakios-pkr110-ios26/releases/tag/v0.30-run30) 下载以下文件放入同一目录：

- `pkr110-boot-k90loader-v6.img` — 驻留 Fastboot 引导镜像
- `flashboot-k90-v026.apfs` — flashboot APFS 启动盘
- `handoff-pkr110-ios26-m4-audio.bin` — 已打包 `run30` 内核 + `root-pkr110-m4.apfs` + boot-args 的完整载荷
- `boot-ios26.ps1` — Windows 一键引导脚本
- `install-ipa.ps1` — Windows 一键安装解密 IPA 脚本

手机连上 USB（Android 已开 USB 调试或已进入 Fastboot）后，在下载目录运行：

```powershell
powershell -ExecutionPolicy Bypass -File .\boot-ios26.ps1 -ImageDir .
```

或手动依次执行：

```powershell
fastboot boot .\pkr110-boot-k90loader-v6.img
# 等待设备重新枚举为 xnuloader 后执行：
fastboot -s xnuloader oem ramdisk
fastboot -s xnuloader stage .\flashboot-k90-v026.apfs
fastboot -s xnuloader stage .\handoff-pkr110-ios26-m4-audio.bin
fastboot -s xnuloader oem run
```

## 设备侧说明（UEFI / DTB）

- `uefi/BootShim/` & `uefi/pkr110Pkg/` — PKR110 EDK2 / Silicium UEFI 平台定义、内存映射与 DTB (`sm8750-oneplus-pkr110.dtb`)
