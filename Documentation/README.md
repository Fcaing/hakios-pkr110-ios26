# 技术文档总目录

**一加 Ace 5 Pro（`pkr110` / 高通 SM8750）** iOS 26.6.2（23G90 / XNU 12377.121.6）完整中文技术文档。

| 文档 | 内容说明 |
|---|---|
| **[PKR110-iOS26-Guide.pdf](PKR110-iOS26-Guide.pdf)** | **完整图文操作演示指南与报错排查手册（推荐先读）**：架构图、UFS 分区缩容/还原图、8 阶段保姆级步骤、25+ 高频报错排查与免责条款 |
| **[../DISCLAIMER.md](../DISCLAIMER.md)** | 高危风险后果清单与正式法律免责声明（中文为主，附英文摘要） |
| [building.md](building.md) | Windows 一键构建（`build.cmd`）、全部 `-Target` 目标、零缓存冷构建与编译报错排查 |
| [flashing.md](flashing.md) | 安全双系统启动、GPT 备份/缩容/还原、`ramboot.cmd` / `flash-bootb.cmd` / `switch-android.cmd` 详细说明 |
| [troubleshooting.md](troubleshooting.md) | 全链路报错排查手册（WSL/编译、ADB/Fastboot 驱动、GPT、IPSW/APFS、iOS 运行期 `COM4`/`COM5` 诊断） |
| [architecture.md](architecture.md) | 启动链架构、XNU 12377 子系统、显示/GPU 流水线、蜂窝基带与用户态架构 |
| [boot-args.md](boot-args.md) | Stage 58i 实测内核启动参数详解与 `< 934` 字符上限提醒 |
| [hardware-bringup.md](hardware-bringup.md) | 各硬件子系统适配总结（显示、GPU、Wi-Fi 7、蓝牙、蜂窝、音频、相机、GPS、电源） |
| [known-issues.md](known-issues.md) | 遗留未修复已知问题的如实记录与根因分析 |
| [history/](history/) | Stage 1–57 历史适配调试过程记录 |
