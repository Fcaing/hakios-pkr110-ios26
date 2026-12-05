# UFSDxe patched 实验（2026-11-30）

## 一、怎么发现的

翻 `2426120557/uefi_oneplus_ace5_pro`（同机型 hummer 的 UEFI 源码）时，注意到
`Binaries/hummer/QcomPkg/Drivers/` 里除了原版 `.efi`，还有 **9 个 `.patched.efi`**：

```
UFSDxe/UFSDxe.patched.efi                  151552 → 155648  (+4096)
SPMIDxe/SPMIDxe.patched.efi
PmicDxe/PmicDxeLa.patched.efi
ClockDxe/ClockDxe.patched.efi
TzDxe/TzDxeLA.patched.efi
ButtonsDxe/ButtonsDxe.patched.efi
QcomChargerDxe/QcomChargerDxeLA.patched.efi
UsbConfigDxe/UsbConfigDxe.patched.efi
UsbMsdDxe/UsbMsdDxe.patched.efi
```

我们的 `Binaries/pkr110/` 里**也有同名的一套**（当初整目录拷贝过来的），
但 `DXE.inc` 一直引的是原版 —— **patched 版从来没启用过**。

## 二、逆向：作者改了什么

以 hummer 的 `UFSDxe.patched.efi` 为例，与原版逐字节对比：

**PE 头的 27 字节改动**

| 偏移 | 原文 | 改成 | 含义 |
|---|---|---|---|
| `0x0e5e` | `03` | `04` | `NumberOfSections` 3 → 4 |
| `0x0fd8` | — | `.extra` | 新节名 |
| `0x0fe1` | — | `0x10` | `VirtualSize = 0x10` |
| `0x0fe5` | — | `0x2500` | `VirtualAddress = 0x2500` |
| `0x0fe9` | — | `0x10` | `SizeOfRawData = 0x10` |
| `0x0fed` | — | `0x2500` | `PointerToRawData = 0x2500` |
| `0x0ffc` | `0x1f0000` | `0x200000` | `SizeOfImage` 扩到 2 MB |

**三处代码改动**

```
0x0a998:  83050094 (bl  A)          → a2690094 (bl  .extra+0)     包装 A
0x106e9:  08a45239 (ldr w8,[x8,#..]) → 08008052 (mov w8,#0)        强制 0
0x1191c:  5afeff97 (bl  X)          → b94d0014 (b   .extra+0x20)  跳到重试段
```

**`.extra` 节（hummer 版）**

```
0000: 2a1f03e1   mov  w1, #0          ; 参数 0
0004: 97ffadb3   bl   <A>             ; 调原函数
0008: 35000060   cbnz w0, +0xc        ; 成功就跳过
000c: aa1303e0   mov  x0, x19
0010: 97ffb09d   bl   <第二个函数>
0014: 17ffb243   b    <返回>
0018: d503201f   nop
001c: d503201f   nop
0020: 52800021   mov  w1, #1          ; 换参数 1 再来
0024: 17ff9c2b   b    <返回>
```

**`.extra` 节（我们 pkr110 版，多两句）**

```
0000: 2a1f03e9   mov  w9, wzr
0004: 3912a409   strb w9, [x0, #0x4a9]   ; 先把结构体 +0x4a9 清 0
0008: 2a1f03e1   mov  w1, #0
000c: 97ffadb1   bl   <A>
0010: 35000080   cbnz w0, +0x10
0014: aa1303e0   mov  x0, x19
0018: 97ffb09b   bl   <第二个函数>
001c: 17ffb241   b    <返回>
0020: 2a0003f6   mov  w22, w0
0024: 528008e1   mov  w1, #0x47
```

结论：这不是配置问题，是**实测出来的重试逻辑** ——
"先用参数 0 初始化，失败就清掉某个标志（+0x4a9）换参数重来"。
pkr110 版的偏移与原版不同（`0x4a9`），说明**是专门针对我们这份原版打的**，不能与 hummer 那份互换。

## 三、改动

只改一个文件的一行：

`src/binaries-pkr110/QcomPkg/Drivers/UFSDxe/UFSDxe.inf`

```diff
 [Binaries.AARCH64]
   DXE_DEPEX|UFSDxe.depex|*
-  PE32|UFSDxe.efi|*
+  PE32|UFSDxe.patched.efi|*
```

带了一段中文注释说明 hook 的内容（见文件）。

## 四、构建验证

```
== [3/5] 编 UEFI (DEBUG) ==  PROGRESS - Success  11s
FV/SILICIUM_UEFI.fd  3145728 B  md5 60307a626911e28caa8001555f2a31f9

Ffs/85EC003E-...UFSDxe/85EC003E-...SEC2.1.pe32   155652 B
  MZ@0x24  PE@0xe7c  sections=4        ← 原版是 3
  .extra present: True                  ← patched 标志
```

`SizeOfImage` 从 `0x1f0000` 变 `0x200000`、节数 4、`.extra` 在 —— 三项都对上，
**确认 patched 版真的进了 FV**。

新镜像：

```
build/images/pkr110/boot.img   9457664 B  md5 9a48750a5b7b86affacd4320277b6928
out/rebuilt-20261130/pkr110-boot-ufspatched.img   同上
```

## 五、新脚本：`env/install/make-image.sh`

这次差点又白跑一轮：`build-uefi.sh` 只负责"编"，编出的 fd 在
`/root/uefi-sheng/Build/pkr110Pkg/<CFG>_CLANGPDB/FV/`；
而 `tools/image.py` 读的是 `/root/hakios/firmware/pkr110/uefi/SILICIUM_UEFI.fd`。
**少一次 `cp`，镜像里就永远是旧 UEFI** —— 第一次打出来的 md5 还是三天前的 `a852cb74...`。

`make-image.sh` 把五步串起来：

1. `sync-src.sh`（工作区 src → `/root/uefi-sheng`）
2. `rm -rf Build/pkr110Pkg/<CFG>_CLANGPDB/FV`（`build_uefi.py -c` 不会真的清）
3. `build-uefi.sh <CFG>`（默认 DEBUG）
4. 把 fd 复制到 `/root/hakios/firmware/pkr110/uefi/` 与 `src/firmware-pkr110/uefi/`，三处 md5 打印
5. `python3 tools/image.py build --board pkr110`

`build-uefi.sh` 同时改成接受 `REGION` 参数（`DEBUG` 默认 / `RELEASE`）。

```bash
bash env/install/make-image.sh                       # DEBUG
TAG=ufspatched bash env/install/make-image.sh        # 顺便收进 out/
bash env/install/make-image.sh RELEASE               # 注意：RELEASE 会被 ABL 拒
```

## 六、当前这版镜像包含的全部改动

| 改动 | 脚本 | 状态 |
|---|---|---|
| ASSERT 只打印不停机（`PcdDebugPropertyMask 0x2F→0x07`） | `patch-debug-assert.sh` | ✅ |
| CPU 异常跳过出错指令（`ELR += 4`） | `patch-exception.sh` | ✅ |
| 递归异常不再 `CpuDeadLoop` | `patch-exception.sh` | ✅ |
| XnuLoader 接管 `PlatformBootManagerUnableToBoot` | `patch-xnuloader.sh` | ✅ |
| XnuLoader 日志同时输出到 ConOut + 30 秒停留 | `src/xnuloader/XnuLoader.c` | ✅ |
| 11 个模块裁剪已回退（unprune） | `unprune-uefi-modules.sh` | ✅ |
| **UFSDxe 换 patched 版** | `UFSDxe.inf` | 🆕 待真机验证 |
| BdsDxe 挪到 DXE 列表末尾 | `DXE.inc` | ✅ |

## 七、待验证

手机已断连。连上后：

```bash
bash scripts/boot-once.sh out/rebuilt-20261130/pkr110-boot-ufspatched.img
```

**看三件事**：

1. `ASSERT UFS.c:2326` 还在不在 —— 还在就说明 patched 版没解决初始化失败
2. `sdc_err_loop: 11 / bb / 55` 还打不打
3. 有没有走到 `DiskIoDxe` → `PartitionDxe` → BDS → XnuLoader 的
   `== XNULOADER LOG v1 ==` / `XnuLoaderMain: enter`

如果 UFS 过了但 BDS 还没接管，下一个卡点就是 `RamManagerDxe` 之后那一步
（上一版是停在那里）。
