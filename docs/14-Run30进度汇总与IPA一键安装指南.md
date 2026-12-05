# OnePlus Ace 5 Pro (PKR110 / SM8750) iOS 26.6.2 (23G90) 移植进展汇总（至 Run30）

## 1. 当前核心状态

- **设备**：一加 Ace 5 Pro（PKR110 / Qualcomm SM8750）
- **系统版本**：iOS 26.6.2 (`23G90`, `V57AP`)
- **引导链路**：`pkr110-boot-k90loader-v6.img` (`xnuloader`) -> `flashboot-k90-v026.apfs` + `handoff-pkr110-ios26-m4-audio.bin`

## 2. 已验证可用子系统

| 子系统 | 状态 | 实现位置与说明 |
| :--- | :--- | :--- |
| 扬声器音频 | 可用（上下双扬声器正常出声） | `kernel/bsd/dev/annibale/annibale_audio*`, `userland/audio_plugin.c` (`AnnibaleAudio.driver`) |
| 麦克风录音 | 可用 | `WCD9395` + `LPASS TX_MACRO` (`annibale_mic.c`, `annibale_mic_wcd939x.inc`) |
| Wi-Fi | 2.4 GHz 实测可用（`6–20 ms`, `0%` 丢包） | `ath12k` (`kernel/patches/ath12k/`)，5 GHz 定位为 Q6 固件 `PHYB_DBG_DUMP=0xbaddbac0` 限制 |
| 触控 & 显示 | 120 Hz + DPU `QSEED3LITE` 缩放（无撕裂） | `MiniIOMobileFramebuffer.cpp`, `MiniFramebufferDpuScale.inc`, `annibale_goodix.c` |
| GPU / Metal | Adreno 830 (`AnnibaleGPU` + `AnnibaleMetal`) + BO 复用池优化 | `kernel/bsd/dev/adreno8/`, `kernel/iokit/Kernel/AnnibaleGPU*`, `userland/metal_compat.m` |
| 视频硬解 | Iris VPU v3.5 (`H.264` & `HEVC`) | `kernel/bsd/dev/annibale/annibale_iris*.c` + `libannibale-vt.dylib` |
| 应用安装 | 已打通 TrollStore 安装/卸载链路 | `trollstorehelper` + `scripts/windows/install-ipa.ps1` |
| 温控功耗 (`run30`) | GPU touch_boost `1100->525 MHz`, `74/84 °C` 中档阶梯控温 | `adreno8_hfi.c`, `annibale_cpufreq.c` |

## 3. Run27–Run30 关键修复记录

- **Run27**：启用 DPU `QSEED3LITE` 缩放 (`fb_dpu_scale=1`) 与 `120 Hz` 刷新率节拍 (`fb_hz=120 fb_ca_hz=120`)，解决桌面撕裂。
- **Run28**：编写 `libannibale-metal-compat.dylib` (`userland/metal_compat.m`) 注入 `setOwnerWithIdentity:`，解决 `com.apple.WebKit.GPU` 打开视频网页崩溃。
- **Run29**：
  - 在 `MiniIOMobileFramebuffer.cpp` 引入持久化 `fActiveLayer[SWAP_LAYERS]` 与 `MiniIOSurfaceRetain()`，配合单遍只写 YUV+UI 合成 (`fbCompositeYuvUnderUi()`)，解决 Safari 网页视频播放画面闪烁；
  - 调优 `AnnibaleGPUMemory.inc` BO 复用池（匹配命中优先于过期淘汰），消除 `76–109 ms` `fd bo new slow` 卡顿。
- **Run30**：
  - 将 `adreno8_hfi.c` `touch_boost` 初始目标从 `1100 MHz × 800 ms` 降至 `525 MHz × 350 ms`（高负载仍自动升频），解决轻触即满压拉满导致 `47.55 °C` 过热；
  - 将 CPU/GPU 温控阈值收敛为 `74 °C / 84 °C` 并添加中档下限（CPU `1555/1689 MHz`、GPU `342 MHz`），避免跌频断崖掉帧。
- **待继续排查问题**：Safari 视频网页目前无闪烁但约每秒循环暂停/重播（日志显示 `videocodecd` 每秒交替开关 `576x1024` 与 `1024x576` 会话且 `MediaPlaying` 闪烁），下一步将在 `run30` 实机上挂载 `mediaplaybackd`/`audiomxd` 实时日志定位触发源。

## 4. 一键安装解密 IPA 到 iOS 26

仓库内提供自动分块脚本 [`scripts/windows/install-ipa.ps1`](../scripts/windows/install-ipa.ps1)（支持任意大小的解密 `.ipa`，超过 15 MiB 自动按 15 MiB 分块经 `xnuloader` `oem push` + `annsh pull <offset>` 写入并调用 `/annibale/bin/trollstorehelper install`）：

```powershell
# 一键安装（任意大小 .ipa）
powershell -ExecutionPolicy Bypass -File .\scripts\windows\install-ipa.ps1 "C:\path\to\App.ipa"

# 一键卸载
powershell -ExecutionPolicy Bypass -File .\scripts\windows\install-ipa.ps1 -Uninstall "com.example.app"
```
