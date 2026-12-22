# PKR110 FairPlay 一键提取 + 本地一键自动解密工具包

两件事各一个入口，全部一条命令完成：

| 步骤 | 在哪运行 | 入口 | 产物 |
| --- | --- | --- | --- |
| ① 从 Mac 提取自动解密材料 | 已登录 Mac App Store 的 Mac（全新 Mac 也行） | `Mac端-一键提取/PKR110-Mac一键提取.command` | Mac 桌面 `PKR110自动解密-<selector>-<时间>/` |
| ② 一键导入手机（本地一键自动解密） | 连着 PKR110 的 Windows 电脑 | `Windows端-一键安装/拖入Mac提取文件夹-一键安装.bat` | 手机端 `AUTO_DECRYPT_OK`，App Store 下载的应用装完即开 |

---

## 一、Mac 端：一键提取（全新 Mac 同样适用）

### 前置条件

1. 一台已登录 **Mac App Store** 的 Mac；推荐 Apple 芯片（M 系列）。Intel Mac 也能跑，但 probe 推导可能因 SIDB 格式不同而失败。
2. 在 Mac App Store 的「iPhone 与 iPad App」标签里，**下载任意一个 iOS 应用并打开一次**（例如哔哩哔哩；已有的话直接用它即可）。
3. 系统登录密码（脚本需要 `sudo` 导出本机 FairPlay enrollment）。

### 一键命令

把整个 `PKR110-FairPlay一键工具包` 文件夹拷到 Mac（桌面即可），然后在终端执行：

```bash
bash ~/Desktop/PKR110-FairPlay一键工具包/Mac端-一键提取/PKR110-Mac一键提取.command
```

也可以直接双击 `PKR110-Mac一键提取.command`。首次从网络/聊天软件下载的压缩包，macOS 可能拦截：
在 Finder 里 **右键 → 打开 → 打开**；或在终端先清隔离属性：

```bash
xattr -dr com.apple.quarantine ~/Desktop/PKR110-FairPlay一键工具包
```

指定某个已安装 iOS 应用（默认自动选最近修改的那个）：

```bash
FP_APP="/Applications/哔哩哔哩.app" bash ~/Desktop/PKR110-FairPlay一键工具包/Mac端-一键提取/PKR110-Mac一键提取.command
```

需要额外生成 `unfairplay setup` 的 model / recovery 材料（较慢，会多出 model 文件和 recovery 小文件）：

```bash
FP_FULL_SETUP=1 bash ~/Desktop/PKR110-FairPlay一键工具包/Mac端-一键提取/PKR110-Mac一键提取.command
```

### 脚本自动做了什么

1. 在 `/Applications`、`~/Applications` 中找到已安装的 iPhone/iPad 应用（带 `SC_Info/*.sinf`）。
2. `sudo unfairplay export-enrollment` 导出 `enrollment.snapshot`（含 SIDB + 硬件身份）。
3. 从 snapshot 拆出 `SC Info.sidb` 与 12 位硬件 MAC。
4. 先走快路径：直接取已安装应用的 `SINF` + `SIDB` + `MAC` 运行 `probe_arm64e` 推导 16 字节 credential；若快路径未通过，自动回退到完整的 `unfairplay setup --app ... --keep-work` 再取 `capture/ipa/App.sinf` 重新 probe。
5. 按 selector 把凭证命名为 `<user>_<key>.cred`，连同快照、SIDB、SINF、manifest、README 一起整理到桌面文件夹。

### 桌面产物

`~/Desktop/PKR110自动解密-<user>_<key>-<时间>/`

| 文件 | 说明 |
| --- | --- |
| `<user>_<key>.cred` | **16 字节 credential，手机端唯一必需文件**（0600） |
| `enrollment.snapshot` | 本机 enrollment 快照（SIDB + 硬件身份，0600） |
| `SC Info.sidb` | 从 snapshot 拆出的 SIDB |
| `App.sinf` | 已安装 iOS 应用的个性化 SINF |
| `manifest.json` | selector、硬件 MAC、各文件 SHA-256、时间 |
| `README.txt` | 该文件夹的下一步说明 |
| `run.log` | 本次运行完整日志 |
| `model/`、`materials/` | 仅在使用完整 `setup` 时存在 |

> credential 与这台 Mac 的 enrollment、以及下载应用所用的 Apple ID 绑定。**不要把这个文件夹发给别人**；别人用自己的 Mac 跑同一个工具即可得到自己的 credential。

---

## 二、Windows 端：本地一键安装自动解密

### 前置条件

- PKR110 已启动进入 iOS 桌面，USB 数据线插在 hotd 数据口（`hot.py` 会自动探测 `VID_1209&PID_316E&MI_02`，无需手填 COM 口）。
- Windows 已安装 Python 3（`python` 在 PATH 中）。
- 手机登录的 Apple ID 与 Mac 上提取时用的 Apple ID 一致。

### 一键使用

把 Mac 桌面的 `PKR110自动解密-<user>_<key>-<时间>` 整个文件夹拷到 Windows（任意位置），然后：

- 直接双击 `拖入Mac提取文件夹-一键安装.bat`：脚本会自动找脚本目录、再找 Windows 桌面上的 `PKR110自动解密-*` 文件夹；找不到会提示把文件夹拖进窗口回车。
- 或者把 `PKR110自动解密-*` 文件夹拖到 `拖入Mac提取文件夹-一键安装.bat` 图标上。
- 指定串口或 selector：

```bat
拖入Mac提取文件夹-一键安装.bat "C:\Users\你\Desktop\PKR110自动解密-xxxx" COM5
```

### 脚本自动做了什么

1. 从文件夹或文件名解析 selector（`<8hex>_<8hex>.cred` 或 `manifest.json`），校验 cred 长度 = 16 字节。
2. `hot.py ping` 探测手机；`pkr_store_ctl doctor` 记录安装前状态。
3. `pkr_store_ctl anisette local` 写 `anisette_url.txt` 拉起端侧 anisette relay。
4. 推送 cred 到 `/private/var/tmp/fp_cred.bin`（0600），`redwood_fpdec --import ... --selector <user>:<key> --json` 导入 `/private/var/hakios/fairplay/<user>_<key>.cred`。
5. 用全零覆盖手机上 `/private/var/tmp/fp_cred.bin`，不留下 16 字节明文。
6. 等 3 秒触发 kqueue watcher 写 `.rw_fpdec_armed` 并扫描已安装应用，循环查 `doctor`，看到 `PKR_STORE_DOCTOR_PASS` 且包含该 selector 后输出：

```
AUTO_DECRYPT_OK selector=<user>:<key>
```

之后 App Store 下载/安装的应用装完即可直接打开，不再闪退。

### 重启手机后又闪退时

**不用重跑 Mac 提取**。把同一个文件夹拷到 Windows，再双击一次 `拖入Mac提取文件夹-一键安装.bat` 即可（约 10 秒）。因为 credential 与 armed 标记在内核内存态，每次重启需要重新导入/扫描一次。

---

## 三、常见问题

| 现象 | 处理 |
| --- | --- |
| 双击 `.command` 提示无法打开 / 权限不足 | `xattr -dr com.apple.quarantine ~/Desktop/PKR110-FairPlay一键工具包 && chmod +x ~/Desktop/PKR110-FairPlay一键工具包/Mac端-一键提取/PKR110-Mac一键提取.command`，再运行 |
| Mac 端报「找不到已安装的 iPhone/iPad 应用」 | 在 Mac App Store 的「iPhone 与 iPad App」下载任意应用并打开一次；或用 `FP_APP="/Applications/xxx.app"` 指定 |
| `export-enrollment` 失败 | 确认 Mac App Store 已登录该 Apple ID，并已下载/打开过 iOS 应用；再试一次；仍失败查看桌面 `PKR110提取失败-*.log` |
| `probe` 输出 `0 hits` / 推导失败 | 所选 iOS 应用不是这台 Mac 当前 Apple ID 下载的；换一个应用（`FP_APP=...`）；或换 Apple 芯片 Mac |
| Windows 端 `ping` 失败 | 确认手机在 iOS、线插对 hotd 口；用 `-Port COM5` 指定串口；重装 Python `pyserial`（`pip install pyserial`） |
| Windows 端 `doctor` 没出现 `PKR_STORE_DOCTOR_PASS` | 等 5–10 秒再运行一次本工具；把 `doctor` 输出发回来排查 |
| 换 Apple ID 或 Apple 轮换 key 后旧 cred 不认 | 在 Mac 上重新运行本工具提取新 selector 的 cred，再用 Windows 工具导入（多份 cred 可共存，按 SINF selector 自动选择） |

---

## 四、目录结构

```
PKR110-FairPlay一键工具包/
├─ README.md
├─ Mac端-一键提取/
│  ├─ PKR110-Mac一键提取.command        # 双击/命令行入口（完整脚本）
│  └─ bin/
│     ├─ unfairplay-darwin-arm64        # Go 1.26 交叉编译（Apple 芯片）
│     ├─ unfairplay-darwin-amd64        # Intel Mac
│     ├─ probe_arm64e-darwin-arm64      # 由 SINF + SIDB + MAC 推导 16B cred
│     └─ probe_arm64e-darwin-amd64
└─ Windows端-一键安装/
   ├─ 拖入Mac提取文件夹-一键安装.bat      # 双击 / 拖入文件夹
   ├─ install-fp-autodecrypt.ps1        # UTF-8 BOM，兼容 PowerShell 5.1
   └─ tools/
      ├─ hot.py                         # Dual-CDC hotd 通信（自动探测 COM 口）
      └─ usb_cdc_terminal_v2.py
```

---

## 五、手动命令速查（不想用脚本时）

Mac（已有 `enrollment.snapshot`、`SC Info.sidb`、`App.sinf`）：

```bash
MAC=$(xxd -p -s 16 -l 6 enrollment.snapshot | tr -d '\n')
./bin/probe_arm64e-darwin-arm64 --sinf App.sinf --sidb "SC Info.sidb" --mac "$MAC" --out cred.bin
```

Windows（已有 `<user>_<key>.cred` 与 `tools/hot.py`）：

```powershell
python tools\hot.py ping
python tools\hot.py run /annibale/bin/pkr_store_ctl anisette local
python tools\hot.py push .\<user>_<key>.cred /private/var/tmp/fp_cred.bin --mode 0600
python tools\hot.py run /annibale/bin/redwood_fpdec --import /private/var/tmp/fp_cred.bin --dir /private/var/hakios/fairplay --selector <user>:<key> --json
python tools\hot.py run /annibale/bin/pkr_store_ctl doctor
```