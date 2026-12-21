# 编译与打包指南

## 一、Windows 一键构建（从 GitHub 源码 ZIP）

1. 在 GitHub 点击 **Code → Download ZIP**，解压到**不含中文与空格**的路径（推荐 `C:\pkr110-ios26\`）。
2. 确保已安装 **WSL2 + Ubuntu 24.04**（若未安装，以管理员身份运行 PowerShell 执行 `wsl --install -d Ubuntu-24.04`，重启电脑一次并完成初始化）。
3. 双击根目录的 **`build.cmd`**，或在 PowerShell 中按需指定构建目标：

```powershell
.\build.cmd                       # 全量构建 xnuloader + ath12k + usbcdc + 内核（inputs\ 齐全时自动打包 bootimg）
.\build.cmd -Target check         # 仅检查 WSL2 工具链、依赖缓存与 inputs\ 文件状态
.\build.cmd -Target deps          # 安装 Ubuntu 依赖包并拉取固定提交版本上游仓库
.\build.cmd -Target xnuloader     # 仅编译 loader.efi 与 loader-phone.efi
.\build.cmd -Target ath12k        # 仅编译 QCC2072 Wi-Fi 7 驱动 ath12k.o
.\build.cmd -Target usbcdc        # 仅编译 Dual-CDC USB 静态库 libPkr110UsbCdc.a
.\build.cmd -Target kernel        # 仅编译 XNU 12377.121.6 内核（mach.development.bcm2837）
.\build.cmd -Target userland      # 编译 11 个核心 ARM64 iOS 用户态工具与 libmetal_compat.dylib
.\build.cmd -Target uefi          # 编译 256 字节 BootShim.bin（若存在手机 DXE 驱动则同时构建 3 MiB uefi_fd.bin）
.\build.cmd -Target ipsw          # 解密并解包 inputs\*.ipsw
.\build.cmd -Target bootimg       # 打包 96 MiB AVB 启动镜像（需先准备好 inputs\）
```

### `build.cmd` 自动完成的工作

- 将解压后的 Windows 源码目录同步到高速 WSL Linux `ext4` 工作区（默认 `/root/pkr110-oneclick/repo`）。
- 自动将所有 `.sh`、`.py`、`.patch`、`.conf` 的 CRLF 换行转换为 LF，避免 GitHub ZIP 解压后 `bash`/`git apply` 报错。
- 自动检测已有工具链/依赖缓存（也可复制 `pkr110-build.conf.example` 为 `pkr110-build.conf` 自定义路径）。
- 若 `libPkr110UsbCdc.a` 发生更新，会自动重新链接内核保证一致性。
- 若 `inputs\` 中文件齐全，自动打包 `standalone-payload-pkr110-stage58i.bin` 与 96 MiB `boot-ios-pkr110-stage58i.img`。
- 所有构建产物连同 `SHA256SUMS.txt` 自动导出到 **`<仓库根目录>\out\`**。

> [!NOTE]
> **零缓存冷构建支持：** 仓库已内置开源主机包装脚本 `toolchain/host/` 与 Wi-Fi LinuxKPI 胶水源码 `wifi/lx/`，不再依赖任何外部 `hakios` 目录。全新电脑上 `scripts/wsl/setup_xnu_deps.sh` 会自动拉取固定版本依赖、`MacOSX13.3/26.5.sdk` 头文件、`iPhoneOS16.5.sdk` 与预编译 ARM64 Mach-O `cctools`，`scripts/wsl/mk_ath12k_pkr110.sh` 会自动从 Linux `7.0.14` + 12 个 `.peach` 补丁 + FreeBSD `15.1` 编译出 `ath12k.o`。

## 二、常见编译报错速查

| 报错现象 | 原因 | 解决方法 |
|---|---|---|
| `未检测到 WSL2` / `wsl -l -v` 为 VERSION 1 | 未启用 WSL2 或版本过旧 | 管理员 PowerShell 执行 `wsl --install -d Ubuntu-24.04` 或 `wsl --set-version Ubuntu-24.04 2` |
| `无法拉取提交 ...` / 下载 `MacOSX*.sdk` 超时 | GitHub 网络不稳定或被限流 | 在 WSL 中配置 `HTTP_PROXY`/`HTTPS_PROXY` 后重跑 `.\build.cmd -Target deps` |
| `缺少 clang-19` / `cctools` | 跳过了依赖安装步骤 | 执行 `.\build.cmd -Target deps`（不要加 `-NoApt`） |
| `暂未打包启动镜像（缺少以下设备专有输入文件）` | `inputs\` 中缺少 `pkr110.fdt`、`uefi_fd.bin`、`root-pkr110.apfs` 等 | 按 `inputs/README.md` 用 `pull-phone.cmd`、`unpack-ipsw.cmd`、`build.cmd -Target uefi` 补齐后运行 `.\build.cmd -Target bootimg` |
| `No space left on device` | WSL2 虚拟磁盘或 Windows 盘剩余空间不足 | 保证 ≥40 GB 可用空间，清理无用构建缓存或指定更大的 `-WorkDir` |

## 三、WSL2 / Linux 手动调用

```bash
cp pkr110-build.conf.example pkr110-build.conf   # 可选：自定义路径
TARGET=all bash scripts/wsl/pkr110-build.sh
```
