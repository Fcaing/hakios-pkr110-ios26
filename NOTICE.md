# 致谢与许可声明（NOTICE）

本项目为面向 **一加 Ace 5 Pro（`pkr110` / 高通 SM8750）** 的 Darwin / XNU 12377（`xnu26`）开源移植研究项目。

为防止上游 GitHub 仓库变更、删除分支或网络受限导致一键构建失效，本项目已将**全部构建所需的第三方开源上游依赖**内置在仓库的 `vendor/` 目录（完整校验见 `vendor/SHA256SUMS.txt`），下载本仓库后使用 `PKR110-iOS26-Tool.exe` 即可离线准备全部上游组件，无需再从他人的 GitHub 仓库拉取。

## 内置上游依赖来源与致谢（`vendor/`）

| 内置文件 | 上游仓库 / 来源 | 固定版本 / 提交 | 许可协议 | 用途 |
|---|---|---|---|---|
| `vendor/twrp/TWRP-3.7.1-16-sm87xx-2026-03-22.img.gz` | [kmiit/twrp_device_oplus_sm87xx](https://github.com/kmiit/twrp_device_oplus_sm87xx) | `2026-03-22`（Android 16） | GPL-3.0 | 在线无损缩容 `userdata` 用 TWRP Recovery |
| `vendor/gpu2-v76/gpu2-v76-metal.tar.xz` | [GIT-LINCC/nx789j-hakios-ios26](https://github.com/GIT-LINCC/nx789j-hakios-ios26) | `v77`（`gpu55-tu41`，`G54-v81+G55-v81`） | 开源组件（见上游说明） | Adreno 830 GPU2 Metal (`AnnibaleMetal`) 与 Mesa Turnip (`libvulkan_freedreno.dylib`) |
| `vendor/hackios-k90-v0.2.6/hackios-k90-v0.2.6-minimal.tar.xz` | [iola1999/hackios-redmi-k90-annibale](https://github.com/iola1999/hackios-redmi-k90-annibale) | `v0.2.6` | 见包内 `LICENSES/` | `ramdisk` 组装清单、`flashboot.apfs` 模板与基础骨架 |
| `vendor/bootimg-tools/{mkbootimg.py,avbtool.py}` | [iola1999/hackios-xnu-kernel](https://github.com/iola1999/hackios-xnu-kernel)（源自 AOSP） | `prebuilt/` | Apache-2.0 | 打包 96 MiB Android Boot Image 与 AVB 签名 |
| `vendor/ani-deps/ani-deps-src.tar.xz` | [apple-auth/apple-auth](https://github.com/apple-auth/apple-auth) + [Mbed-TLS/mbedtls](https://github.com/Mbed-TLS/mbedtls) | `98c862f7`（含 `apple-auth-pkr110.patch`）+ `107ea89d` | MIT / Apache-2.0 | 交叉编译 `redwood_anisetted`（`6969+8099 SAP/Mescal`） |
| `vendor/xnu-deps/xnu-12377-src-deps.tar.xz` | [apple-oss-distributions](https://github.com/apple-oss-distributions) + [markmentovai/bootstrap_cmds](https://github.com/markmentovai/bootstrap_cmds) + [fanf2/unifdef](https://github.com/fanf2/unifdef) | `AvailabilityVersions`/`libdispatch`/`libpthread` + `mig`/`migcom`/`unifdef` | APSL-2.0 / Apache-2.0 / BSD | XNU 12377 内核基础源码依赖与主机工具 |
| `vendor/xnu-deps/macos-kernel-headers.tar.xz` | [joseluisq/macosx-sdks](https://github.com/joseluisq/macosx-sdks) + [socheatsok78/macos-sdks](https://github.com/socheatsok78/macos-sdks) | `MacOSX13.3.sdk` + `MacOSX26.5.sdk`（仅 `Kernel.framework` 头文件） | Apple SDK 头文件 | 编译 XNU 内核 DriverKit / Kernel 头文件 |
| `vendor/xnu-deps/iPhoneOS16.5.sdk.tar.xz` | [theos/sdks](https://github.com/theos/sdks) | `iPhoneOS16.5.sdk` | 见上游说明 | 编译 39 个 `arm64e` 用户态组件与兼容动态库 |
| `vendor/xnu-deps/arm64e-tools-linux-x86_64.tar.xz` | [theos/toolchains](https://github.com/theos/toolchains) | Linux x86_64 `arm64e-tools` | APSL-2.0 / 见上游说明 | ARM64E Mach-O 链接器 (`ld`)、`ldid` 与二进制工具 |
| `vendor/xnu-deps/clang24-arm64e-linux-x86_64.tar.xz` | [llvm/llvm-project](https://github.com/llvm/llvm-project)（含完整 Apple `arm64e` PAC ABI） | Clang `24.0.0git`（精简 stripped + `lib/clang/24/include`） | Apache-2.0 WITH LLVM-exception | 交叉编译全部 39 个真实 `arm64e`（含 `__AUTH_CONST,__interpose` 与 ObjC PAC）用户态组件，彻底消除 `clang-19` 导致的启动卡死与子系统失效 |
| `vendor/xnu-deps/xnu-12377.121.6-base.tar.xz` | [apple-oss-distributions/xnu](https://github.com/apple-oss-distributions/xnu) | `xnu-12377.121.6`（已应用 `xnu26-pkr110-core.patch`） | APSL-2.0 | XNU 12377.121.6 基础内核源码树 |
| `vendor/uefi/mu-silicium-pkr110.tar.xz` | [Project-Silicium/Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) | 精简构建树（含必需子模块） | BSD-2-Clause-Patent / MIT | 编译一加 Ace 5 Pro `pkr110Pkg` UEFI (`uefi_fd.bin`) |
| `vendor/ath12k-deps/ath12k-src-deps.tar.xz` | [Linux `ath12k`](https://cdn.kernel.org/pub/linux/kernel/v7.x/) + [FreeBSD `sys/`](https://download.freebsd.org/releases/amd64/15.1-RELEASE/) | Linux `7.0.14` + FreeBSD `15.1` LinuxKPI 精简头文件 | GPL-2.0 / BSD-2-Clause | 离线编译 QCC2072 Wi-Fi 7 驱动 `ath12k.o`（免下载 392 MiB 源码包） |
| `vendor/app-metal-shaders/aweme-bili-metallibs.tar.xz` | 本项目 GPU2 AIR 2.x 预补丁着色器（配合 `userland/metal_compat.m`） | 36 个 `.metallib`（`0.45 MiB`） | 仅用于兼容层研究 | 修复抖音（`Aweme`）与 B 站（`bili-universal`）视频播放渲染（避免仅显示封面与声音） |
| `tools/fairplay/Mac端-一键提取/bin/*` | [DrWhax/unfairplay](https://github.com/DrWhax/unfairplay) + [GIT-LINCC/nx789j-hakios-ios26](https://github.com/GIT-LINCC/nx789j-hakios-ios26) | `ff1743a2983a`（含 `probe_arm64e`） | 见上游仓库协议 | 用户本机提取本人账号 16 字节 FairPlay 自动解密凭证 |

> 说明：由于许可证与体积原因，以下内容仍由用户自备或由安装向导从官方渠道获取，**本仓库绝不包含**：
> - **Apple iOS 26.6.2 (23G90) IPSW**（由用户提供或经向导从官方 Apple CDN 下载并本地解密）。
> - **手机原厂专有固件与设备树**（`pkr110.fdt`、Wi-Fi/蓝牙/GPU/相机 `.mbn`/`.bin`/`.elf`、UEFI DXE 驱动，由 `pull-phone.cmd` 从你本人手机只读提取）。

## 致谢名单

特别感谢以下开源项目与作者的卓越贡献：
- **HakiOS / `hackios-redmi-k90-annibale`**（`iola1999`，含 `v0.3.5` 与 `k90-xnu-kernel`）— 核心 SM8750 XNU 移植、蜂窝基带/IPA 桥接、`annibale_*` 驱动与用户态兼容层基础；本轮同步移植 SMC `0xB8`/`#KEY` 响应、APFS `O(log N)` extent 检索与正值 `fsid` / 目录统计与配额 ioctl、`ath12k` `0010`/`0011` RX 补充与 `peer_id=0` 补丁、BT HCI LE Event Mask 与 SCO 适配、`MiniIOSurfaceNotifier.inc`（selector 17/18 RenderBox 通知）以及源码编译的多摄用户态框架 `userland/camera/`（扩展适配一加 Ace 5 Pro 四摄）。
- **`nx789j-hakios-ios26`**（`GIT-LINCC`，升级至 `v77`）— 同平台 SM8750 `gpu55-tu41` Adreno 830 GPU2 Metal/Turnip、后台高负载热控 `cpumon-bg-fatal-w56.patch`、桌面小组件 `inject_chrono26.c`（`HEIC→PNG` 与 watchdog 保护）、`BackSuperWide` 多摄格式表参考、Clean-Room APNs Courier 桥接工具（`scripts/apns/apns_courier_bridge.py`）、SM8750 Qualcomm Spectra Titan 980 双核 ICP 驱动与 `cam3ad` 守护进程（`annibale_spectra*`、`userland/cam3ad/`）、Vulkan Compute GPU ISP（`camera_isp_gpu.c`）、App Store Anisette/FairPlay 方案与显示适配参考。
- **`ios-hyper`**（小米 17 Pro Max 移植）— 相机预览层尺寸修复（`inject_camera_app.c`）、App Store 圆角修复（`appstore_corner_fix.c`）、SpringBoard 接近传感器兼容（`sb_prox_guard.c`）、电池健康面板（`battery_health.m`）、SPMI v7 寄存器参考、Mac 端 APNs 导出脚本参考（`scripts/apns/export_apns_p12_mac.sh`）与 GPU/显示调优参考。
- **`kmiit/twrp_device_oplus_sm87xx`** — 一加 Ace 5 Pro (SM8750) TWRP 镜像支持。
- **`apple-auth` & `Mbed TLS`** — 开源 Anisette 与 SAP/Mescal 加密支持。
- **`Project-Silicium/Mu-Silicium`** — SM8750 UEFI 构建框架与 `SiliciumPkg`。
- **`theos`（`sdks` / `toolchains`）**、**Mesa Turnip & `metal2vulkan`**、**Linux `ath12k`** 与 **Apple OSS (`xnu` 等)**。

## 许可与免责声明

- 各子目录与 `vendor/` 中的组件均保留其原有开源协议（详见 `usbcdc/LICENSE`、`usbcdc/usb/LICENSE.m1n1`、`vendor/` 内 `LICENSE`/`LICENSES/` 及源文件头部声明）。
- 本仓库针对 `pkr110` 编写的胶水代码、自动化脚本与文档仅用于学习与研究，不提供任何担保（详见 [DISCLAIMER.md](DISCLAIMER.md)）。
- 不包含任何 Apple IPSW/DMG、高通/一加私有固件二进制、个人设备序列号、私钥、令牌或网络凭证。
