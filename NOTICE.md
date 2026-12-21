# 致谢与许可声明（NOTICE）

本仓库为面向 **一加 Ace 5 Pro（`pkr110` / 高通 SM8750）** 的 Darwin / XNU 12377（`xnu26`）开源移植研究项目，仅包含源码、补丁、脚本与文档。

## 上游开源项目致谢

- **HakiOS / `hackios-redmi-k90-annibale`** — 核心 SM8750 XNU 移植、蜂窝基带/IPA 桥接、`annibale_*` 驱动与用户态兼容层基础。
- **ios-hyper**（小米 17 Pro Max 移植）— GPU 缓冲池预分配设计参考（`BoardGPU.cpp`）与 Metal/显示调优对比。
- **nx789j**（红魔 10 Pro 移植）— 同平台 SM8750 显示与基带适配参考。
- **Apple XNU** — APSL-2.0 开源内核基础（仓库仅提供修改文件与补丁，不分发完整 Apple 专有系统）。
- **Mesa Turnip & `metal2vulkan`** — 面向 Adreno 830 的 Vulkan / Metal 转译层。
- **Linux `ath12k` / Project Silicium（Mu-Silicium）** — QCC2072 Wi-Fi 7 驱动补丁与 UEFI 设备包基础。

## 许可协议

- 各子目录组件保留其原有开源协议（详见 `usbcdc/LICENSE`、`usbcdc/usb/LICENSE.m1n1` 及源文件头部声明）。
- 本仓库针对 `pkr110` 编写的胶水代码、自动化脚本与文档仅用于学习与研究，不提供任何担保（详见 [DISCLAIMER.md](DISCLAIMER.md)）。

## 不分发任何专有资产声明

- 不包含 Apple IPSW、iOS 根文件系统镜像、dyld 共享缓存或任何专有二进制文件。
- 不包含高通/一加基带、Wi-Fi、蓝牙、GPU 或 DSP 固件二进制（`.mbn`、`.bin`、`.elf`）。
- 不包含任何个人设备序列号、私钥、令牌或网络凭证。
