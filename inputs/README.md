# 设备专有输入文件目录（`inputs/`）

本仓库**不包含**任何受版权保护的 Apple、高通或一加闭源二进制文件。

- 仅编译 `xnuloader`（`loader.efi`、`loader-phone.efi`）、`usbcdc`（`libPkr110UsbCdc.a`）、`userland` 工具、`BootShim.bin` 以及 XNU 内核（`mach.development.bcm2837`）时，**本目录可以为空**。
- 如需进一步打包可刷写的 96 MiB AVB 启动镜像（`out\boot-ios-pkr110-stage58i.img`），请将你从自有设备或官方渠道合法提取的以下文件放入本目录：

| 文件名 | 说明与获取方式 |
|---|---|
| `pkr110.fdt` | 一加 Ace 5 Pro（`pkr110`）设备树（可通过 **`pull-phone.cmd`** 只读提取） |
| `BootShim.bin` | 256 字节 ARM64 BootShim（可通过 **`build.cmd -Target uefi`** 自动编译生成） |
| `uefi_fd.bin` **或** `pkr110-boot-loader.img` | 3 MiB Mu-Silicium UEFI 固件卷（或已包含它的 loader 镜像） |
| `root-pkr110.apfs` | APFS 根文件系统覆盖层（可通过 **`unpack-ipsw.cmd -MakeApfs`** 组装或自制） |
| `flashboot.apfs` | 恢复模式 ramdisk 镜像 |
| `*.ipsw`（可选） | 放入合法获取的 iOS 26.6.2 (23G90) `.ipsw` 供 `unpack-ipsw.cmd` 或 `build.cmd -Target ipsw` 自动识别 |

> **安全提示：** 本目录中的所有二进制文件（`*.img`、`*.bin`、`*.apfs`、`*.fdt`、`*.dtb`、`*.fd`、`*.ipsw`）均已被 `.gitignore` 自动忽略，请**绝对不要**将它们提交或公开分享。
