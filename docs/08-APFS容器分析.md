# 08 — iOS 26.6.2 系统镜像分析（APFS 容器）

> 目标系统：**iOS 26.6.2 / 23G90**，机型按 k90 项目选 **iPhone 17（iPhone18,3 / V57AP）**。
> 全部工作在 WSL Ubuntu 24.04 内完成，**不需要 macOS**。

## 一、从 IPSW 到可读 APFS

| 步骤 | 输入 | 输出 | 用时 |
|---|---|---|---|
| 解 IPSW | `iPhone18,3_26.6.2_23G90_Restore.ipsw` 10.69 GiB | `BuildManifest.plist` + 141 个条目 | 秒级 |
| AEA 解密 OS | `094-96558-090.dmg.aea` 7.88 GiB | `os18_3.dmg` ≈9.11 GiB | ~70 s |
| AEA 解密 SystemOS | `Cryptex1,SystemOS` | `systemos.dmg` | ~20 s |
| 读卷 | `os18_3.dmg` | `LuckG23G90.V53OS` | 即时 |

- 解密工具：`env/install/ipsw/aea-key.py`（HPKE 取包裹密钥）+ `aea.py`（AEA1 解密）。
  HPKE = DHKEM(P-256, HKDF-SHA256) + HKDF-SHA256 + AES-256-GCM，密钥由
  `com.apple.wkms.fcs-key-url` 指向的 Apple FCS 公钥解包。
- IPSW 里那些 `.dmg` **不是 UDIF**，是裸 APFS 分区（`NXSB` 在偏移 0x20），
  所以 `dmg.py`（UDIF 解析）用不上，直接上 `apfs.py`。

## 二、三个卷的规格

| 卷名 | 角色 | 文件 | 目录 | 符号链接 | 已用 | 说明 |
|---|---|---|---|---|---|---|
| `LuckG23G90.V53OS` | 0x0001 System | 215 829 | 231 779 | 2 708 | 9.19 GB | 系统盘（rootfs），**只读挂载点** |
| `LuckG23G90.V53SystemCryptex` | — | 1 806 | 846 | — | 5.08 GB | SystemOS cryptex，sealed |
| `LuckG23G90.V53ExclaveOS` | — | 914 | 586 | — | 0.18 GB | ExclaveOS（Secure Enclave 协处理器） |

容器记录/节点：`1 290 019 records / 52 856 nodes`（rootfs 卷）。
`/System/Library/CoreServices/SystemVersion.plist` 读出：

```
ProductVersion      26.6.2
ProductBuildVersion 23G90
ProductName         iPhone OS
SystemImageID       099710FF-6A3B-4A9D-B181-09D94DE2603F
```

## 三、根目录布局（标准 iOS）

```
/Applications     /Developer      /Library        /System
/bin              /cores          /dev            /etc   -> /private/etc
/private          /sbin           /tmp   -> /private/var/tmp
/usr              /var   -> /private/var
```

- 只读系统卷 = `LuckG23G90.V53OS`
- 可写数据卷 = `darwin_var`（APFS），挂到 `/private/var`
- 启动时 `init` 从 `/dev/ufs_darwin` 只读挂载系统卷，经 `kern.annibale_switch_root` 切根（k90 的做法）

## 四、提取工具

`env/install/extract-ios.py`：把任意 APFS 卷导出成普通目录树，保留权限/属主/
时间戳/符号链接/设备节点，自动解 `com.apple.decmpfs` 压缩文件。

```bash
# 系统盘整盘
python3 env/install/extract-ios.py os18_1.dmg /root/ios26/rootfs
# 只要一个子树
python3 env/install/extract-ios.py os18_1.dmg out --only /System/Library/CoreServices
# 指定卷
python3 env/install/extract-ios.py systemos.dmg out --volume LuckG23G90.V53SystemCryptex
```

实测：`/System/Library/CoreServices` → 975 文件 / 1 626 目录 / 0 失败 / 0.17 GiB / **2 秒**；
全盘 9.19 GiB / 44 万条目约 **1–2 分钟**。

## 五、与移植的关系

1. **系统盘内容已可完全读取**——不需要 macOS，不需要越狱设备。
2. 内核要挂的 `/private/var` 是可写 APFS 卷，`darwin_var` 由 loader 侧创建。
3. `Cryptex1,SystemOS` 与 `Cryptex1,AppOS` 是独立的 sealed 卷，iOS 用它们承载
   dyld 共享缓存与系统 App，**XNU 侧必须能挂多个 APFS 卷**（k90 已实现，见
   `bsd/miscfs/apfs/`）。
4. ExclaveOS 是 SM8750 上没有对应硬件的部分，移植时可整体跳过。
