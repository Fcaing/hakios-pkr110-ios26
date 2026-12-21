# 12 · K90 驻留 `xnuloader` 跑通、XNU 12377 真机首启与本地 `arm64e` 工具链（2026-12-02）

## 一、里程碑总览

1. **Windows + WSL 本地 `arm64e (0x80000002)` 工具链打通**（不再硬依赖 Mac / Xcode）。
2. **一加 Ace 5 Pro（PKR110）UEFI 越过全部阻塞，首次跑通 K90 风格驻留 `xnuloader`**（屏幕苹果图标启动菜单 + UFS 读写 + SPMI 物理按键 + `fastboot -s xnuloader` USB 实时通信）。
3. **XNU 25.6.0（`xnu-12377.121.6` / iOS 26.6.2 内核）首次在 Ace 5 Pro 真机完成全套内核初始化并干净返回**，经 USB 拉回 `40,794 B` 内核日志。

---

## 二、Track A：WSL 本地 `arm64e (0x80000002)` 工具链

此前判断 Linux clang 编不出 iOS 26 `arm64e`（因为 K90 容器用的是旧版 `clang 18.1.3`）。本轮在 WSL（Ubuntu 24.04）组合并实测通过以下工具链：

| 组件 | 路径 | 大小 / 版本 | 作用 |
|---|---|---|---|
| `clang-24` | `/opt/unixnu-linux/llvm/bin/clang-24.real`（来自 `D:\unixnu-backup\tarballs\03-toolchain.tar.gz`） | `clang version 24.0.0git` | `-target arm64e-apple-ios26.0` 自动启用全部 10 项 Apple ptrauth 标志（含 `objc-isa` / `objc-class-ro` / `objc-interface-sel`） |
| `libtapi` | `/opt/arm64e-tools/lib/libtapi.so.17` | `1,102,536 B` | `tpoechtrager/apple-libtapi` 源码编译，支持 `.tbd` v4 |
| `ld64` | `/opt/arm64e-tools/bin/aarch64-apple-darwin-ld` | `4,690,168 B`（`ld64-957.1`） | `tpoechtrager/cctools-port` + `libtapi`，原生支持 `-arch arm64e` |
| `ldid` | `/opt/arm64e-tools/bin/ldid` | `274,504 B` | Procursus 版，生成 SHA-256 `LC_CODE_SIGNATURE` ad-hoc 签名 |

**实测产物验证（`/tmp/libtest_pkr.dylib`，Objective-C + `<ptrauth.h>`，`67,168 B`）**：
- `cputype = 0x0100000c`、`cpusubtype = 0x80000002`（`ARM64E` + `LIB64 / USR00`）
- Load commands：`LC_DYLD_CHAINED_FIXUPS`、`LC_DYLD_EXPORTS_TRIE`、`LC_BUILD_VERSION (platform=iOS, minos=26.0, sdk=26.0)`、`LC_CODE_SIGNATURE`
- 反汇编含真实 PAC 指令：`pacibsp`、`xpaci`、`blraaz`、`retab` 及 `__TEXT,__auth_stubs`。

---

## 三、Track B（M1）：PKR110 UEFI 四处根因修复与驻留 `xnuloader`

### 3.1 四处根因修复

| # | 现象 | 根因 | 修复位置 |
|---|---|---|---|
| 1 | `SPMIDxe` 异常、`UFS.c:2326` 失败、驱动链中断 | `src/binaries-pkr110/` 已有全套 8 个 `.patched.efi`，但此前只启用了 `UFSDxe` | 将 `SPMIDxe`、`PmicDxeLa`、`TzDxeLA`、`ButtonsDxe`、`QcomChargerDxeLA`、`UsbConfigDxe`、`UsbMsdDxe`（连同 `UFSDxe`）全部指向 `.patched.efi`（对齐 `hummerPkg`） |
| 2 | `Synchronous Exception at 0xD6537008` | `phone/iomem.txt` 中 `0xD4E23000-0xD50FFFFF` 为内存空洞、`0xD6000000-0xD7FFFFFF` 为保留区，原 `DXE_Heap` 跨入保留区；且缺 `XNU_Payload` 保留区 | `src/pkr110Pkg/Library/MemoryMapLib/MemoryMapLib.c`：`DXE_Heap` 设为 `0xBE360000` / `0x0A0A0000`（`160 MiB` 纯未保留 RAM），新增 `Global_SYNC` 与 `XNU_Payload`（`0xF0000000` / `0x03800000`） |
| 3 | `GLinkDxe` 阶段 `ArmCpuDxe` 30+ 层递归，`SP=0xA760D450 / FAR=0xA760C460` 栈溢出 | `Mu_Basecore` 的 `ArmGicV3Dxe.c` 未对未注册的电平触发中断调用 `GicV3DisableInterruptSource`，EOI 后瞬间重入打爆 256 KB 栈 | `/root/uefi-sheng/Mu_Basecore/ArmPkg/Drivers/ArmGicDxe/GicV3/ArmGicV3Dxe.c:507` 无条件调用 `GicV3DisableInterruptSource (&gHardwareInterruptV3Protocol, GicInterrupt);` |
| 4 | 卡死在 `Loading driver ... GpiDxe.efi` 后重启 | 同机型 `hummerPkg` 与 K90 `annibalePkg` 均禁用了 `GpiDxe`（`hummerPkg` 也无 `RscDxe`） | `src/pkr110Pkg/Include/{APRIORI,DXE}.inc` 注释掉 `GpiDxe` 与 `RscDxe` |

同时修复了 `src/BootShim/BootShim.S` 的 `_CopyPayload` 长度计算（从 `N` 改为 `align_up(8 + N, 16)` 避免漏拷尾部 8 字节与非 16 对齐死循环），并在 `BootManager.c` 的 `PlatformBootManagerAfterConsole()` 刚完成 `PostGopSetup` 处直接交接给 `XnuLoaderMain()`。

### 3.2 真机验收结果（`pkr110-boot-k90loader-v6.img`）

- 镜像：`out/rebuilt-20261130/pkr110-boot-k90loader-v6.img`（`2,977,792 B`，md5 `67e258b71ed9d44063bd084f70c8c6fc`），仅 `fastboot boot` 进 RAM。
- 屏幕点亮 `HackiOS Startup / ONEPLUS ACE 5 PRO - Select Boot System`（`Loader pkr110-m1v5`）并进入 `USB Fastboot Connected / WAITING FOR HOST`。
- 主机 `fastboot` 握手：
  - `fastboot devices` → `xnuloader fastboot`
  - `getvar product` → `xnuloader`
  - `getvar version-bootloader` → `pkr110-m1v5`
  - `getvar screen` → `1264 2780 5056 bgra`
  - `getvar ramdisk-protocol` → `1`
  - `getvar result` → `idle`

---

## 四、M2 首测：XNU 12377.121.6 真机首启（纯 RAM）

通过 `fastboot -s xnuloader` 上传 K90 `v0.2.6` 内核打包的 `handoff-pkr110-ktest1.bin`（`21,316,864 B`，md5 `8a9923fd670f12bed6d5f460dc7aa00c`）+ `flashboot-k90-v026.apfs`（`4,194,304 B`），纯 SoC 参数：

```text
cpus=2 bootcpu=7 small_cores_after=0 loader_return_after=15 rootdev=md0 adreno8=0 -v
```

- 结果：`result: returned 40794 0`（无 panic，干净返回 `xnuloader`）。
- 完整日志：`logs/xnu-ktest1.log`（`32,767 B`），实机确认通过：
  - `Darwin Kernel Version 25.6.0`（`xnu-12377.121.6`）
  - `pmap_startup`（`44,584 us`）、`vm_page_bootstrap`（`578,917` free pages）
  - `minicrypto`（ARMv8/v9 CE）、`AMFI`、`Sandbox`、`IONVRAM`
  - `psci: method=smc version=1.1`、`GenericARMCPU` 核 `0x10100` + `0x10000`
  - `MiniIOMobileFramebuffer: display 1125x2436 on a panel of 1264x2780 (5056 bytes per row)` + `DSI0 version 20090000`
  - `Skywalk` 全项自测 `PASSED`
  - `BSD root: md0, major 1, minor 0` + XNU 原生 UFS 驱动读出 GPT 分区。
