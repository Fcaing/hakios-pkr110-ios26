# 更新日志（CHANGELOG）

## 整合为单文件图形向导 PKR110-iOS26-Tool.exe 与动态对侧槽位刷写

- 新增开源 C# 5 WinForms 10 步向导 `tools/launcher/{NetHelper.cs,StepEngine.cs,MainForm.cs,Program.cs,build-exe.cmd}`，编译生成根目录 `PKR110-iOS26-Tool.exe`（Windows 零依赖运行）。每一步执行前均弹窗说明操作内容与风险并取得用户同意。
- 升级 `scripts/windows/flash-pkr110.ps1` 支持 **`-Mode flash-opposite`（动态检测 `backups\android-slot.txt` / ADB / Fastboot 真实安卓槽位，`a→b` 或 `b→a`，硬拦截误覆盖安卓槽位）** 与 **`-Mode flash-twrp`**（默认 `-BootOnly` 临时启动或刷入 `recovery_<安卓槽位>`）。
- 精简根目录：移除 8 个冗余 `.cmd`，仅保留 **`PKR110-iOS26-Tool.exe`** 与独立 **`restore-stock.cmd`**（所有后端脚本保留在 `scripts/` 下）。

## 集成 TWRP 在线无损 F2FS 缩容工具并更正数据保留说明

- 新增 `scripts/wsl/f2fs_shrink.c`（基于 UniXNU BSD-2-Clause-Patent，调用内核 `F2FS_IOC_RESIZE_FS`）与 `scripts/wsl/build_f2fs_shrink.sh`（主机段对齐自检 + 编译静态 AArch64 ELF）。
- 更新 `scripts/wsl/pkr110_gpt_tool.py`（补充 `new_blocks` 字段并修正提示文案）与 `scripts/windows/partition-pkr110.ps1`（自动识别 TWRP Root / Android Root，串联 `probe -> carve -> shrink -> umount /data -> offline -> GPT write`，还原原厂 GPT 同样保留安卓数据无需格式化）。
- 更正 `README.md`、`DISCLAIMER.md`、`Documentation/flashing.md`、`Documentation/troubleshooting.md` 与 `Documentation/PKR110-iOS26-Guide.pdf` 中关于缩容会清空数据的不实表述，补齐 TWRP/F2FS 排障指引。

## 中文优先体验升级与深度图文排障 PDF（当前版本）

- **全量命令行中文化**：根目录 9 个 `.cmd` 启动器（UTF-8 无 BOM + CRLF + `chcp 65001 >nul`）、5 个核心 Windows `.ps1` 脚本（UTF-8 带 BOM + CRLF + 显式 UTF-8 控制台编码）以及 6 个核心 WSL `.sh`/`.py` 脚本的提示、帮助、风险警告与排查建议全面切换为简体中文为主。
- **全量文档切换简体中文为主**：将原英文 `README.md` 迁至 `README.en.md`，`README.md` 升级为简体中文主文档（保留提交 `90e4c16` 修改）；`DISCLAIMER.md`、`inputs/README.md`、`NOTICE.md`、`CHANGELOG.md` 及 `Documentation/*.md` 全部中文化。
- **深度升级图文 PDF 指南（`Documentation/PKR110-iOS26-Guide.pdf`）**：扩充为约 10–11 页 A4 印刷级指南，新增**保姆级 8 阶段分步演示**（每步含前置条件、操作命令、预期输出、验证方式、失败止损动作）与**完整报错排查手册**（覆盖 Windows/WSL 编译、ADB/Fastboot/驱动、GPT、IPSW/APFS、iOS 运行期五大类 25+ 高频报错）。

## 完整 Windows 工具链、图文 PDF 与免责声明（Stage 58i）

- **模块 A — GPT 备份、`userdata` 缩容与原厂还原**：新增 `scripts/wsl/pkr110_gpt_tool.py`、`scripts/windows/partition-pkr110.ps1`、`backup-gpt.cmd`、`partition-ios.cmd`、`restore-stock.cmd`（保留 ≥32 GiB 安卓空间，1 MiB 对齐，字节级校验 `userdata` 之前分区不变，CRC32 重算复验，永不动 `boot_a`）。
- **模块 B — IPSW 解密解包、Userland 编译与 APFS 组装**：集成 `aea-key.py`、`mkapfs.py`，新增 `unpack_ipsw_pkr110.sh`、`unpack-ipsw.ps1`、`unpack-ipsw.cmd` 与 `build_userland_pkr110.sh`（11/11 核心 ARM64 iOS 工具及 `libmetal_compat.dylib` 编译通过）。
- **模块 C — 手机只读拉取与 UEFI / BootShim 自动构建**：新增 `pull-phone.ps1`、`pull-phone.cmd`、`build_uefi_pkr110.sh`（编译出与参考文件逐字节一致的 256 B `BootShim.bin`）。
- **风险与免责说明**：新增双语 `DISCLAIMER.md` 与 `Documentation/PKR110-iOS26-Guide.pdf`。

## Stage 58i+（零缓存冷构建与一键启动/刷写）

- 内置自包含 `toolchain/host/` 与 `wifi/lx/`（移除外部 `/root/hakios` 依赖），新增 `setup_xnu_deps.sh` 与 `mk_ath12k_pkr110.sh`。
- 新增 `ramboot.cmd`、`flash-bootb.cmd`、`switch-android.cmd` 与 `scripts/windows/flash-pkr110.ps1`。
- 修复 `pack_boot_stage58i.py` 调用 `mkstandalone.py` 参数，端到端冷构建生成的 `mach.development.bcm2837` 与实机验证内核 SHA-256 逐位一致。

## Stage 58i（修复蜂窝无信号 / DMS=0）

- `annibale_qrtr.c` 将 `qrtr_servers` 扩容 128→256，新增表满告警与 `annibale_qrtr_query_node()`（`QRTR_NEW_LOOKUP`）。
- `annibale_modem.c` 将 `MPSS_RX_PEND_MAX` 扩容 64→256，将 GLINK RX 静默 `Z_NOWAIT` 丢包改为 `Z_WAITOK` 回退并增加重同步日志，以及针对缺失核心 QMI 服务（含 DMS `0x02`）的有界自动重查。
- 实机 RAM-boot 验证：10/10 QMI 服务上线（`dms=1(0:111)`），`dms_mode=0`，`pdp_ip0` 双栈 IPv4+IPv6 `UP,RUNNING`，`panic.log=0 B`。

## Stage 58e–58h（显示、GPU 显存池与遥测调优）

- `AnnibaleGPUSubmit.inc` / `AnnibaleGPUMemory.inc` / `AnnibaleGPU.cpp`：256-IB 动态分块提交（消除控制中心 GPU 注销），缓冲池扩至 640 MiB / 60 s 并引入 `gSpares` 后台预分配（192 MiB 上限）。
- `MiniIOMobileFramebuffer.cpp`：发布 `large-format-phone=1`、`display-corner-radius=55`、`artwork-device-subtype=2796`，加入 TE 相位锁与 `zc reaper` 优先级 92。
- `userland/etc/preferences/com.apple.libEDR.plist` 锁定 `MinEDRScalingFactorLimit = 1.0`；恢复 `m2v-dyn-fb=1 tu-autotune=4 fb_beat=0 fb_queue=1`（**98.6% GMEM**，`mean=2.30 ms`，`max=15 ms`）。

## Stage 57（显示分辨率与分屏控制中心）

- `1290×2796` @ 120 Hz 三槽零拷贝 DPU `QSEED3LITE` 缩放；竖屏前摄挖孔左右分屏与横屏分屏手势；第三方 App 底部 Home 条常显。

## Stage 56（蓝牙 3.2 Mbaud 与 AirPods 弹窗）

- QCC2072 SE14 UART 稳定 `3.2 Mbaud`（`ovr=0`），A2DP 音频传输正常；完整修复 AirPods 开盖弹窗、3D 旋转动画与电量显示。

## Stage 45–55（Wi-Fi 7 全频宽）

- 修复 `sink:etb_np` 导致 `cause=101` RDDM 的问题，默认切换至 `sink:etb_lp`，稳定支持 2.4/5 GHz 20/40/80/160 MHz（`11ax-he160`，`1.20 Gbps` 握手，TX 峰值 `824.4 Mbps`）。

## Run 30–38（基础子系统点亮）

- 12 GB LPDDR5X、UFS 4.0 原生读写、Dual-CDC USB `hotd`、ADSP 120s 看门狗修复、WCD9395 麦克风、IMX471 前摄、Iris VPU 硬解/硬编、GNSS/GPS、BQ28Z610 电池遥测与 `install-ipa.ps1`。
