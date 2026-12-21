# 全链路报错排查与诊断手册

> 图文版完整分步排查请参见 [PKR110-iOS26-Guide.pdf](PKR110-iOS26-Guide.pdf) 第 4 章。

## 一、Windows / WSL2 / 编译报错

| 报错 / 现象 | 常见原因 | 排查与解决方法 |
|---|---|---|
| `未检测到 WSL2` / 启动失败 | 未启用 WSL2 或当前为 WSL1 | 运行 `wsl -l -v` 核查；管理员 PowerShell 执行 `wsl --install -d Ubuntu-24.04` 后重启电脑 |
| `bash: $'\r': command not found` | GitHub ZIP 文本为 CRLF 换行 | 请通过 `.\build.cmd` 执行（会自动 `sed -i 's/\r$//'`）；手动运行前执行 `sed -i 's/\r$//' 脚本.sh` |
| 终端中文显示乱码 | 控制台代码页不是 UTF-8 | 确认直接双击 `.cmd`（内含 `chcp 65001 >nul`）；在旧版 PowerShell 中先执行 `[Console]::OutputEncoding=[Text.Encoding]::UTF8` |
| `apt-get` / GitHub 克隆超时 | 网络受限或 API 限流 | 配置 WSL 代理 `export HTTPS_PROXY=...` 后重跑 `.\build.cmd -Target deps` |
| `缺少 ARM64 Mach-O cctools` | 未下载 `theos/toolchains` | 执行 `.\build.cmd -Target deps` 或在 `pkr110-build.conf` 手动指定 `CCTOOLS=` |
| `No space left on device` | 磁盘剩余空间不足 | 确保至少保留 **40 GB** 剩余空间 |

## 二、ADB / Fastboot / USB 驱动报错

| 报错 / 现象 | 常见原因 | 排查与解决方法 |
|---|---|---|
| `adb get-state` 返回空 / `unauthorized` | 未开 USB 调试或手机未点授权 | 开发者选项开启 USB 调试，重新插拔原厂数据线并在手机弹窗勾选“一律允许” |
| `ADB Shell 未取得 Root 权限` | Magisk/KernelSU/APatch 未给 Shell 授权 | 打开 Root 管理器 → 超级用户列表 → 开启 `Shell`（`com.android.shell`）权限 |
| `未检测到任何 Fastboot 设备` | 未进 Fastboot 或 Windows 缺驱动 | 同时按住音量减 + 电源键进入 Fastboot；打开设备管理器看有无黄色感叹号设备，安装 Google USB Bootloader 驱动或参考 `scripts/windows/fix-fastboot-driver.sh` |
| `fastboot devices` 显示 `xnuloader` | 处于驻留引导器 fastboot 而非 ABL | 运行 `fastboot -s xnuloader reboot-bootloader`（`ramboot.cmd` 已自动处理） |
| `启动镜像必须严格为 96 MiB` | 传入了 `standalone-payload*.bin` 或损坏镜像 | 确认使用 `out\boot-ios-pkr110-stage58i.img`（精确 `100,663,296` 字节） |

## 三、GPT 备份 / 缩容 / 还原报错

| 报错 / 现象 | 常见原因 | 排查与解决方法 |
|---|---|---|
| `GPT 头/分区项表 CRC32 校验不匹配` | ADB 传输中断或文件损坏 | **绝对不要强行写回！** 换主板后置 USB 口与原厂线重新运行 `backup-gpt.cmd` |
| `GPT 中已存在分区 'darwin'` | 手机已经执行过缩容 | 先用 `pkr110_gpt_tool.py inspect` 查看现状；如需重分，须先用原厂备份执行 `restore-stock.cmd` |
| `低于安全下限 (32 GiB)` | `-IosGib` 设得过大 | 调小 `-IosGib`（例如 256 GB 机型建议 `64`） |
| 缩容后安卓卡开机或提示数据损坏 | 误跳过了 `f2fs-shrink` 在线缩容直接改了 GPT | **切勿直接 Format Data！** 先用 `restore-stock.cmd` 还原原厂 GPT 进安卓确认数据仍在，再按 TWRP 无损流程重做 |
| `SHA-256 校验不匹配，已拒绝写回` | 备份目录中的文件被改过或损坏 | 改用离线双份保存的原厂备份目录重新执行 `restore-stock.cmd` |


### TWRP 无损 F2FS 缩容常见报错
- **`ro.twrp.version` 为空 / 提示须在 TWRP 执行**：请先重启进入兼容 TWRP Recovery，解密 `/data` 并关闭 MTP。
- **`未开启 checkpoint=disable` / `RW 挂载失败`**：确保在 TWRP 中正确输入锁屏密码解密并读写挂载 `/data`。
- **`umount /data` 失败**：MTP 或其他进程仍占用 `/data`；**严禁使用 `-l` 或 `-f` 强制卸载**，请关闭 MTP 后重试。
- **`ENOTTY`（内核不支持 `F2FS_IOC_RESIZE_FS`）**：当前 TWRP 内核不支持在线缩容，请更换兼容 TWRP，**切勿强改 GPT**。
- **`ENOSPC`（可用空间不足）**：内核搬移尾部块需要额外空间，请先清理安卓缓存或调小 `-IosGib`。

## 四、IPSW 解密与 APFS 构建报错

| 报错 / 现象 | 常见原因 | 排查与解决方法 |
|---|---|---|
| `7z` 解包提示 `Unsupported Method` / 无法读 APFS | Ubuntu 自带 `7z` 版本低于 23 | 安装新版 `7zip`（`7z` ≥23）后再执行 `unpack-ipsw.cmd` |
| 下载 `blacktop/ipsw` 失败 | GitHub Releases 下载受限 | 配置代理，或手动下载 `ipsw_3.1.594_linux_x86_64.tar.gz` 解压到 WSL PATH |
| `AEA 解密失败` | 无法连通 `wkms-public.apple.com` | 检查网络/代理是否能访问 Apple WKMS 公钥接口；可尝试运行 `scripts/wsl/aea-key.py` 诊断 |
| `mkapfs.py` 参数或空间报错 | 磁盘空间不足或参数格式错误 | 正确用法为 `python3 scripts/wsl/mkapfs.py -o 输出.apfs 卷名=源目录`；暂存目录中**严禁残留 `.bak*` 文件** |

## 五、iOS 26 运行期被动诊断（`COM4` 与 `COM5`）

> 每次调用 `hot.py --port COM5` 之间请**至少间隔 600–800 ms**，且在 `fastboot boot` 后**等待至少 28 秒**再开始探测。

```powershell
# 1. 连通性与运行状态
python scripts/windows/hot.py --port COM5 ping

# 2. 蜂窝网络 / QMI / DMS 状态
python scripts/windows/hot.py --port COM5 sysctl kern.annibale.modem_qmi_slots
python scripts/windows/hot.py --port COM5 sysctl kern.annibale.modem_loc_status
python scripts/windows/hot.py --port COM5 sysctl kern.annibale.modem_state
python scripts/windows/hot.py --port COM5 sysctl kern.annibale.cellular_bars
python scripts/windows/hot.py --port COM5 sysctl kern.annibale.cellular_rat
python scripts/windows/hot.py --port COM5 sysctl kern.annibale.cellular_operator
python scripts/windows/hot.py --port COM5 run /sbin/ifconfig pdp_ip0

# 3. 启动参数、显示与温控
python scripts/windows/hot.py --port COM5 sysctl kern.bootargs
python scripts/windows/hot.py --port COM5 sysctl kern.annibale.display_activity
python scripts/windows/hot.py --port COM5 sysctl kern.annibale.cpufreq_batt_therm_lvl

# 4. 内核崩溃日志（正常应为 0 B 或不存在）
python scripts/windows/hot.py --port COM5 stat /private/var/db/panic.log
python scripts/windows/hot.py --port COM5 stat /private/var/log/panic.log

# 5. 查看关键守护进程
python scripts/windows/hot.py --port COM5 ps
```

### 正常 `kern.annibale.modem_qmi_slots` 参考输出（Stage 58i）

```text
uim=1(0:90) dms=1(0:111) nas=1(0:82) wds=1(0:92) voice=1(0:80) wms=1(0:106) loc=1(0:122) wda=1(0:94) dpm=1(0:88) imss=1(0:136)
```

若出现 `dms=0(0:0)`：
- 检查 `COM4` 串口日志中是否出现 `annibale-modem: QRTR re-lookup missing svc=0x02` 与 `annibale-modem: GLINK` 异常/重同步日志；
- 运行 `/annibale/bin/bb_ctl qrtr` 查看实时 QRTR 服务表（输出在 `COM4`）。

### 其他常见运行期坑点

- **刚 `fastboot boot` 后 `hot.py` 报错超时**：正常现象，请等满 28 秒完成 `xnuloader` 与 DWC3 Dual-CDC 枚举。
- **黑屏或卡住不动**：通过串口工具监听 `COM4`（115200/默认 USB CDC 波特率无限制）捕获最后 100 行内核日志。
- **`cmdline too long`**：自定义内核命令行总长度必须 **< 934 字符**（`xnuloader` 会在 1024 字节缓冲区前拼接 89 字节前缀）。
- **Wi-Fi 切换 160 MHz 触发 RDDM**：确认已使用 `sink:etb_lp` 而非 `sink:etb_np`（避免关闭 `WCSS_DBG`）。
