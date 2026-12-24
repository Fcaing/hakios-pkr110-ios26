using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Threading;

namespace Pkr110Launcher
{
    public enum StepStatus { Pending, Running, Done, Skipped, Failed }

    public class WizardStep
    {
        public int Index;
        public string Id;
        public string Title;
        public string RiskLabel;
        public string RiskColorHex;
        public string WhatItDoes;
        public string Risks;
        public StepStatus Status;
    }

    public class WizardContext
    {
        public string RepoRoot;
        public string AndroidSlot = "a";
        public bool AndroidSlotDetected = false;
        public string AndroidSlotSource = "";
        public string AndroidVersion = "";
        public string DeviceCode = "";
        public string IpswPath = "";
        public string IpswUrl = "";
        public string TwrpPath = "";
        public string TwrpUrl = "";
        public bool TwrpBootOnly = false;
        public bool MakeApfs = false;
        public bool ForceUnpackIpsw = false;
        public bool ForceDownloadTwrp = false;
        public bool ForcePullPhone = false;
        public bool ForceFlashIosPartitions = false;
        public int IosGib = 64;
        public bool UseRamBoot = true;

        public string OppositeSlot()
        {
            return StepEngine.GetOppositeSlot(AndroidSlot);
        }

        public string SlotRecordPath()
        {
            return Path.Combine(RepoRoot, @"backups\android-slot.txt");
        }
    }

    public class AdbRootCheckResult
    {
        public bool AdbFound = false;
        public bool DeviceConnected = false;
        public string DeviceState = "";
        public bool HasRoot = false;
        public string RootMode = "none";
        public string Detail = "";
    }

    public class UnpackedIpswCacheInfo
    {
        public bool HasDmgs = false;
        public bool HasUnpackedTree = false;
        public bool HasWinApfs = false;
        public bool HasWslApfs = false;
        public bool MatchesSelectedIpsw = false;
        public string IosVersion = "";
        public string CachedIpswId = "";
        public string WslStageDir = "";
        public string WinOutDir = "";
        public long ApfsBytes = 0L;
    }

    public class PhonePullCacheInfo
    {
        public bool IsComplete = false;
        public bool HasFdt = false;
        public bool HasSource = false;
        public bool HasBootImg = false;
        public bool HasUefiImg = false;
        public int TarCount = 0;
        public string Device = "";
        public string Slot = "";
        public string PulledAt = "";
    }

    public class CleanOptions
    {
        public bool CleanOut = true;
        public bool CleanInputs = true;
        public bool CleanBackups = true;
        public bool CleanTools = true;
        public bool CleanWslWork = true;
        public bool CleanWslApt = false;
        public bool UninstallWsl = false;
    }

    public class WslCheckResult
    {
        public bool WslExeFound = false;
        public bool HasDistro = false;
        public string DefaultDistro = "";
        public int DefaultVersion = 0;
        public bool CanRunBash = false;
        public bool HasApt = false;
        public bool NeedsInstall = false;
        public bool NeedsUpgradeToV2 = false;
        public bool NeedsEnableOrReboot = false;
        public string Summary = "";
    }

    public class IosDeviceProbeResult
    {
        public string ConnState = "none";       // android | twrp | abl_fastboot | xnuloader_fastboot | ios_running | none
        public string ConnLabel = "未连接手机";
        public string CurrentSlot = "";
        public string AndroidSlot = "a";
        public string OppositeSlot = "b";
        public bool HasRootAdb = false;
        public bool HasIosInstalled = false;
        public bool HasValidApfs = false;
        public bool OppositeSlotHasIos = false;
        public bool SlotDetectedFromDevice = false;
        public string BootMode = "none";        // opposite_slot | ramboot | none | unknown
        public string BootModeLabel = "未刷入 iOS 26";
        public string SavedBootMode = "";
        public bool HasLocalBootImg = false;
        public string LocalBootImgPath = "";
        public string SummaryLine = "未检测到在线设备";
    }

    public static class StepEngine
    {
        public static string GetOppositeSlot(string slot)
        {
            string s = (slot ?? "").Trim().ToLower();
            if (s == "b") return "a";
            return "b";
        }

        public static List<WizardStep> CreateSteps()
        {
            List<WizardStep> list = new List<WizardStep>();
            list.Add(new WizardStep {
                Index = 1, Id = "env", Title = "1. 检查环境与下载缺失依赖",
                RiskLabel = "低风险（联网安装）", RiskColorHex = "#0284c7",
                WhatItDoes = "自动检测 WSL2 (Ubuntu-24.04, VERSION 2)、adb/fastboot (platform-tools)、Windows 免安装 Python 3（用于 iOS 26 状态检测/切回安卓/装 IPA）、WHQL Fastboot USB 驱动 (VID_18D1&PID_D00D)、WSL 内 clang-19 / 7z(≥23) / gcc-aarch64-linux-gnu / unzip / python3-cryptography / liblzfse1 以及剩余磁盘空间（建议 ≥40 GB）。若缺失会在征得你同意后自动下载与提权安装。",
                Risks = "仅修改电脑开发环境，不接触手机任何分区。自动安装 WSL2 与 Fastboot USB 驱动会触发 UAC 管理员提权，首次启用虚拟化组件后可能需要重启电脑一次；下载依赖需保持网络畅通。"
            });
            list.Add(new WizardStep {
                Index = 2, Id = "backup", Title = "2. 识别安卓槽位并只读备份原厂 GPT",
                RiskLabel = "极低风险（100% 只读）", RiskColorHex = "#16a34a",
                WhatItDoes = "先检测 ADB 连接与 ADB Root 权限（uid=0），通过后自动识别手机机型、当前安卓版本、当前安卓所在槽位（a 或 b，写入 backups\\android-slot.txt），并 100% 只读备份 /dev/block/sda 主/备 GPT 与 persist、modemst1/2、fsg、fsc 校准分区及 SHA256SUMS.txt。",
                Risks = "纯只读操作，不会向手机写入任何字节。必须先开启 USB 调试并授予 Shell（UID 2000）Root 权限（若未授权工具会弹窗提示开启步骤）；完成后建议将 backups\\ 额外拷贝到 U 盘双份保存。"
            });
            list.Add(new WizardStep {
                Index = 3, Id = "dl_ipsw", Title = "3. 下载 iOS 26.6.2 (23G90) IPSW",
                RiskLabel = "无风险（仅下载）", RiskColorHex = "#16a34a",
                WhatItDoes = "查询官方 Apple CDN 获取 iOS 26.6.2 (23G90) IPSW 链接，默认使用 8 线程 HTTP Range 分片并发下载并支持断点续传与实时速率/ETA 显示（若 inputs\\ 已有完整匹配包则自动复用）；如果你本地已有 .ipsw，也可直接点「选择本地文件」跳过下载。",
                Risks = "文件体积约 10.7 GB，请确保硬盘空间充足；本工具仅从官方地址下载，仓库本身不分发任何 Apple 专有文件。"
            });
            list.Add(new WizardStep {
                Index = 4, Id = "unpack", Title = "4. 解密 IPSW 镜像（高速 DMG 模式）",
                RiskLabel = "无风险（离线处理）", RiskColorHex = "#0284c7",
                WhatItDoes = "先检查本地是否已有完整的三容器 DMG 缓存（dmgs/os,systemos,appos.dmg）或旧版解包目录树，若有则直接沿用跳过；否则调用 scripts\\windows\\unpack-ipsw.ps1 多线程零拷贝解密出 3 个 DMG 与 DeviceTree.bin（约 15 GiB，第 9 步写入分区和第 10 步编译 ramdisk 均直接复用）。可选的「额外组装单容器 APFS」正常安装无需勾选。",
                Risks = "仅在电脑硬盘操作，不碰手机。解密 .aea 时需要联网访问 Apple 公钥接口 wkms-public.apple.com；默认模式需预留 ≥16 GiB 空间，若勾选「额外组装单容器 APFS」需预留 ≥40 GiB。"
            });
            list.Add(new WizardStep {
                Index = 5, Id = "dl_twrp", Title = "5. 准备匹配当前安卓版本的 TWRP（已内置）",
                RiskLabel = "低风险（离线解压）", RiskColorHex = "#0284c7",
                WhatItDoes = "优先复用 inputs\\ 中已有 TWRP 镜像；否则直接从仓库内置 vendor\\twrp\\ 解压 TWRP-3.7.1-16-sm87xx-2026-03-22.img.gz（无需从他人 GitHub 下载），也支持手动填入自定义 URL 或选择本地 twrp.img。",
                Risks = "请务必核对 TWRP 版本是否适配你当前安装的 ColorOS/安卓版本；版本不匹配可能导致无法解密 /data。"
            });
            list.Add(new WizardStep {
                Index = 6, Id = "pull", Title = "6. 只读提取手机固件与设备树 (FDT)",
                RiskLabel = "极低风险（100% 只读）", RiskColorHex = "#16a34a",
                WhatItDoes = "先检查本地是否已有完整提取过的 inputs\\pkr110.fdt 与 inputs\\phone-pull\\（SOURCE.txt、boot/uefi 镜像及固件包），如有则直接复用；否则调用 scripts\\windows\\pull-phone.ps1 通过 Root ADB 只读导出。",
                Risks = "100% 只读，不修改任何分区。提取的文件归属一加/高通与你本人设备，严禁上传或公开分享。"
            });
            list.Add(new WizardStep {
                Index = 7, Id = "twrp", Title = "7. 重启进 Fastboot 并刷入/启动 TWRP",
                RiskLabel = "中风险（操作 Recovery）", RiskColorHex = "#d97706",
                WhatItDoes = "若手机已在 TWRP 则跳过重复刷写；否则自动备份原厂 recovery_<安卓槽位>，重启进入 Fastboot 刷入 TWRP 并重启进入。进入后自动等待 TWRP ADB 上线、自动关闭 MTP、自动校验 /data 解密读写挂载并启用 checkpoint=enable，无需手动操作。",
                Risks = "一加 Ace 5 Pro (SM8750) 的 GKI 2.0 TWRP 镜像不含内核（kernel_size=0），不支持 fastboot boot 临时启动，必须刷入 recovery 分区（误用 fastboot boot 会导致槽位回退）。仅当 /data 确实未自动解密时，才会提示你在手机屏幕输入锁屏密码。"
            });
            list.Add(new WizardStep {
                Index = 8, Id = "shrink", Title = "8. TWRP 在线无损缩容 userdata 并建分区",
                RiskLabel = "高风险（修改 GPT）", RiskColorHex = "#dc2626",
                WhatItDoes = "在已解密且关闭 MTP 的 TWRP 中编译并推送静态 AArch64 f2fs-shrink，调用内核 F2FS_IOC_RESIZE_FS 在线无损缩容（保留安卓全部应用与数据无需格式化），干净卸载 /data 后立即写入新 GPT 创建 darwin / darwin_var / darwin_nvram（1 MiB 对齐、安卓保底 ≥32 GiB）。",
                Risks = "正常 TWRP 流程保留安卓数据无需格式化；但写入 GPT 期间断电、松线或 TWRP 内核不兼容仍可能导致数据损坏甚至 UFS 变砖！请确保电量 ≥60% 且已双份保存原厂 GPT 备份。"
            });
            list.Add(new WizardStep {
                Index = 9, Id = "flash_ios", Title = "9. 写入 iOS 26 系统与数据分区 (darwin / darwin_var)",
                RiskLabel = "高风险（写入 iOS 分区）", RiskColorHex = "#dc2626",
                WhatItDoes = "自动检测 darwin 与 darwin_var 分区：若已包含有效 APFS 容器头（NXSB）则自动跳过以保护现有 iOS 数据；否则通过 4 MiB 管道流式写入 iOS 26 三容器镜像（os/systemos/appos.dmg）到 darwin，初始化空 APFS 数据卷到 darwin_var，并清零 darwin_nvram 前 1 MiB。",
                Risks = "仅写入新建的 darwin / darwin_var / darwin_nvram 分区，绝不触碰安卓 userdata 与 boot_a。如勾选「强制重写」会清空现有 iOS 26 应用与设置，请保持数据线稳固连接且电量 ≥50%。"
            });
            list.Add(new WizardStep {
                Index = 10, Id = "build", Title = "10. 编译 BootShim、UEFI、用户态、内核与打包镜像",
                RiskLabel = "无风险（本地编译）", RiskColorHex = "#0284c7",
                WhatItDoes = "调用 scripts\\windows\\build-pkr110.ps1 依次执行 uefi（BootShim.bin + Mu-Silicium uefi_fd.bin）、userland（30 个 arm64e 组件，含 redwood_anisetted 6969+8099、libannibale-camapp.dylib、AnnibaleAudio）、ramdisk（32 MiB 启动 ramdisk + flashboot.apfs）和 all（xnuloader + ath12k.o + usbcdc + XNU 12377 内核 + 96 MiB 镜像）。全部上游 GitHub 依赖均已内置于 vendor\\，无需从他人 GitHub 下载。",
                Risks = "纯本地 WSL2 编译，不碰手机。首次冷构建可能耗时 15–30 分钟并占用较多磁盘空间。"
            });
            list.Add(new WizardStep {
                Index = 11, Id = "boot", Title = "11. 启动测试（RAM-boot 或刷入安卓对侧槽位）",
                RiskLabel = "低/中风险（可选模式）", RiskColorHex = "#d97706",
                WhatItDoes = "默认首选 RAM-boot（fastboot boot，不动任何分区，长按电源键重启即回安卓）。也可选择刷入当前安卓系统的对侧槽位（例如安卓在 a 则刷 boot_b，安卓在 b 则刷 boot_a），绝不写死 B 分区、绝不修改原厂安卓槽位。",
                Risks = "RAM-boot 无分区风险；若选择刷入对侧槽位，会覆盖 boot_<对侧槽位> 并切换默认启动槽位。如需彻底退出并恢复原厂 GPT，请关闭本程序后双击根目录独立脚本 restore-stock.cmd。"
            });
            return list;
        }

        public static string FindCachedTwrp(string repoRoot)
        {
            try
            {
                string inputsDir = Path.Combine(repoRoot, "inputs");
                if (!Directory.Exists(inputsDir)) return null;
                string[] files = Directory.GetFiles(inputsDir, "*.img");
                string bestPath = null;
                DateTime bestTime = DateTime.MinValue;
                foreach (string f in files)
                {
                    string name = Path.GetFileName(f);
                    if (name.IndexOf("twrp", StringComparison.OrdinalIgnoreCase) < 0) continue;
                    FileInfo fi = new FileInfo(f);
                    if (fi.Length < 1048576L) continue;
                    byte[] hdr = new byte[8];
                    using (FileStream fs = File.OpenRead(f))
                    {
                        if (fs.Read(hdr, 0, 8) < 8) continue;
                    }
                    if (Encoding.ASCII.GetString(hdr) != "ANDROID!") continue;
                    if (fi.LastWriteTimeUtc >= bestTime)
                    {
                        bestTime = fi.LastWriteTimeUtc;
                        bestPath = f;
                    }
                }
                return bestPath;
            }
            catch
            {
                return null;
            }
        }

        public static string FindBuiltInTwrpArchive(string repoRoot)
        {
            try
            {
                string dir = Path.Combine(repoRoot, @"vendor\twrp");
                if (!Directory.Exists(dir)) return null;
                string[] files = Directory.GetFiles(dir, "*.img.gz");
                if (files.Length > 0) return files[0];
                return null;
            }
            catch
            {
                return null;
            }
        }

        public static string EnsureBuiltInTwrp(string repoRoot, Action<string> onLog, Action<int, string> onProgress)
        {
            string gzPath = FindBuiltInTwrpArchive(repoRoot);
            if (string.IsNullOrEmpty(gzPath) || !File.Exists(gzPath))
                return null;

            string inputsDir = Path.Combine(repoRoot, "inputs");
            if (!Directory.Exists(inputsDir))
                Directory.CreateDirectory(inputsDir);

            string gzName = Path.GetFileName(gzPath);
            string imgName = gzName.EndsWith(".gz", StringComparison.OrdinalIgnoreCase)
                ? gzName.Substring(0, gzName.Length - 3)
                : (gzName + ".img");
            string outPath = Path.Combine(inputsDir, imgName);
            string tmpPath = outPath + ".tmp";

            if (onLog != null) onLog("[内置依赖] 正在从 vendor\\twrp\\ 解压 " + gzName + " -> " + outPath);
            if (onProgress != null) onProgress(10, "正在解压内置 TWRP 镜像...");

            long gzLen = new FileInfo(gzPath).Length;
            using (FileStream fsIn = File.OpenRead(gzPath))
            using (System.IO.Compression.GZipStream gz = new System.IO.Compression.GZipStream(fsIn, System.IO.Compression.CompressionMode.Decompress))
            using (FileStream fsOut = new FileStream(tmpPath, FileMode.Create, FileAccess.Write, FileShare.None))
            {
                byte[] buf = new byte[131072];
                int n;
                DateTime lastReport = DateTime.MinValue;
                while ((n = gz.Read(buf, 0, buf.Length)) > 0)
                {
                    fsOut.Write(buf, 0, n);
                    if (onProgress != null && gzLen > 0 && (DateTime.Now - lastReport).TotalMilliseconds >= 150)
                    {
                        int pct = (int)Math.Min(95L, fsIn.Position * 95L / gzLen);
                        onProgress(pct, string.Format("正在解压内置 TWRP: {0}%", pct));
                        lastReport = DateTime.Now;
                    }
                }
            }

            byte[] hdr = new byte[8];
            using (FileStream fs = File.OpenRead(tmpPath))
            {
                if (fs.Read(hdr, 0, 8) < 8 || Encoding.ASCII.GetString(hdr) != "ANDROID!")
                {
                    try { File.Delete(tmpPath); } catch { }
                    throw new InvalidDataException("解压后的内置 TWRP 镜像头无效（缺少 ANDROID! 魔数）");
                }
            }

            if (File.Exists(outPath)) File.Delete(outPath);
            File.Move(tmpPath, outPath);
            if (onProgress != null) onProgress(100, "内置 TWRP 解压并校验完成");
            if (onLog != null) onLog(string.Format("[完成] 已就绪内置 TWRP 镜像: {0} ({1} 字节, ANDROID! 校验通过)", outPath, new FileInfo(outPath).Length));
            return outPath;
        }

        public static PhonePullCacheInfo CheckPhonePullCache(WizardContext ctx, Action<string> onLog)
        {
            PhonePullCacheInfo info = new PhonePullCacheInfo();
            try
            {
                string inputsDir = Path.Combine(ctx.RepoRoot, "inputs");
                string fdtPath = Path.Combine(inputsDir, "pkr110.fdt");
                string pullDir = Path.Combine(inputsDir, "phone-pull");
                string srcPath = Path.Combine(pullDir, "SOURCE.txt");
                string partDir = Path.Combine(pullDir, "partitions");

                if (File.Exists(fdtPath) && new FileInfo(fdtPath).Length >= 65536L)
                    info.HasFdt = true;

                if (File.Exists(srcPath))
                {
                    info.HasSource = true;
                    foreach (string raw in File.ReadAllLines(srcPath, Encoding.UTF8))
                    {
                        string line = raw.Trim();
                        if (line.StartsWith("device=", StringComparison.Ordinal)) info.Device = line.Substring(7).Trim();
                        else if (line.StartsWith("slot=", StringComparison.Ordinal)) info.Slot = line.Substring(5).Trim();
                        else if (line.StartsWith("pulled=", StringComparison.Ordinal)) info.PulledAt = line.Substring(7).Trim();
                    }
                }

                if (Directory.Exists(partDir))
                {
                    foreach (string f in Directory.GetFiles(partDir, "boot_*.img"))
                    {
                        if (new FileInfo(f).Length > 0) { info.HasBootImg = true; break; }
                    }
                    foreach (string f in Directory.GetFiles(partDir, "uefi_*.img"))
                    {
                        if (new FileInfo(f).Length > 0) { info.HasUefiImg = true; break; }
                    }
                }

                if (Directory.Exists(pullDir))
                {
                    int cnt = 0;
                    foreach (string f in Directory.GetFiles(pullDir, "*.tar"))
                    {
                        if (new FileInfo(f).Length > 0) cnt++;
                    }
                    info.TarCount = cnt;
                }

                info.IsComplete = info.HasFdt && info.HasSource && info.HasBootImg && info.HasUefiImg && info.TarCount >= 3;
            }
            catch { }

            if (onLog != null)
            {
                onLog(string.Format("[缓存检测] 手机固件提取: 完整={0} | FDT={1} | SOURCE={2} | boot={3} | uefi={4} | 固件tar={5} | 设备={6} | 槽位={7}",
                    info.IsComplete ? "是" : "否",
                    info.HasFdt ? "有" : "无",
                    info.HasSource ? "有" : "无",
                    info.HasBootImg ? "有" : "无",
                    info.HasUefiImg ? "有" : "无",
                    info.TarCount,
                    string.IsNullOrEmpty(info.Device) ? "未知" : info.Device,
                    string.IsNullOrEmpty(info.Slot) ? "未知" : info.Slot));
            }
            return info;
        }

        public static bool IsKernelLessRecoveryImage(string path)
        {
            if (string.IsNullOrEmpty(path) || !File.Exists(path)) return false;
            try
            {
                byte[] buf = new byte[48];
                using (FileStream fs = File.OpenRead(path))
                {
                    if (fs.Read(buf, 0, 48) < 44) return false;
                }
                string magic = Encoding.ASCII.GetString(buf, 0, 8);
                if (magic != "ANDROID!") return false;
                uint ksz = BitConverter.ToUInt32(buf, 8);
                uint hv = BitConverter.ToUInt32(buf, 40);
                return (hv >= 3 && ksz == 0);
            }
            catch
            {
                return false;
            }
        }

        public static string FindTool(string repoRoot, string exeName)
        {
            string localPt = Path.Combine(repoRoot, @"tools\platform-tools\" + exeName);
            if (File.Exists(localPt)) return localPt;
            string sdkPt = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                @"Android\Sdk\platform-tools\" + exeName);
            if (File.Exists(sdkPt)) return sdkPt;
            if (File.Exists(@"C:\platform-tools\" + exeName)) return @"C:\platform-tools\" + exeName;
            string pathEnv = Environment.GetEnvironmentVariable("PATH") ?? "";
            foreach (string p in pathEnv.Split(';'))
            {
                if (string.IsNullOrEmpty(p)) continue;
                try
                {
                    string cand = Path.Combine(p.Trim(), exeName);
                    if (File.Exists(cand)) return cand;
                }
                catch { }
            }
            return null;
        }

        public static string DecodeSmartBytes(byte[] raw, int count)
        {
            return DecodeSmartBytes(raw, count, false);
        }

        public static string DecodeSmartBytes(byte[] raw, int count, bool forceUtf16Le)
        {
            if (raw == null || count <= 0) return "";
            int offset = 0;
            if (count >= 2 && raw[0] == 0xFF && raw[1] == 0xFE)
            {
                return Encoding.Unicode.GetString(raw, 2, count - 2).Replace("\0", "").TrimEnd('\r');
            }
            if (count >= 2 && raw[0] == 0xFE && raw[1] == 0xFF)
            {
                return Encoding.BigEndianUnicode.GetString(raw, 2, count - 2).Replace("\0", "").TrimEnd('\r');
            }
            if (forceUtf16Le)
            {
                int uOff = 0;
                int uLen = count;
                if (uLen > 0 && raw[0] == 0) { uOff = 1; uLen--; }
                if (uLen > 0 && (uLen % 2) == 1)
                {
                    byte[] padded = new byte[uLen + 1];
                    Buffer.BlockCopy(raw, uOff, padded, 0, uLen);
                    return Encoding.Unicode.GetString(padded).Replace("\0", "").TrimEnd('\r');
                }
                return Encoding.Unicode.GetString(raw, uOff, uLen).Replace("\0", "").TrimEnd('\r');
            }
            if (count >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF)
            {
                offset = 3;
            }
            int len = count - offset;
            if (len <= 0) return "";

            if (len >= 2 && (len % 2) == 0 && raw[offset + len - 2] == 0x0D && raw[offset + len - 1] == 0x00)
            {
                return Encoding.Unicode.GetString(raw, offset, len).Replace("\0", "").TrimEnd('\r');
            }

            int zeroCount = 0;
            int oddZero = 0;
            int evenZero = 0;
            for (int i = 0; i < len; i++)
            {
                if (raw[offset + i] == 0)
                {
                    zeroCount++;
                    if ((i % 2) == 1) oddZero++;
                    else evenZero++;
                }
            }
            if (zeroCount > 0 && (oddZero * 5 >= len || evenZero * 5 >= len))
            {
                int uOff = offset;
                int uLen = len;
                if (evenZero > oddZero && raw[uOff] == 0)
                {
                    uOff++;
                    uLen--;
                }
                if (uLen > 0 && (uLen % 2) == 1)
                {
                    uLen++;
                    byte[] padded = new byte[uLen];
                    Buffer.BlockCopy(raw, uOff, padded, 0, uLen - 1);
                    return Encoding.Unicode.GetString(padded).Replace("\0", "").TrimEnd('\r');
                }
                return Encoding.Unicode.GetString(raw, uOff, uLen).Replace("\0", "").TrimEnd('\r');
            }

            try
            {
                return new UTF8Encoding(false, true).GetString(raw, offset, len).TrimEnd('\r');
            }
            catch
            {
                return Encoding.Default.GetString(raw, offset, len).TrimEnd('\r');
            }
        }

        private static bool LooksLikeUtf16LeLine(byte[] raw, int count)
        {
            if (raw == null || count < 2) return false;
            if (raw[0] == 0xFF && raw[1] == 0xFE) return true;
            if ((count % 2) == 0 && raw[count - 2] == 0x0D && raw[count - 1] == 0x00) return true;
            int oz = 0, ez = 0;
            for (int i = 0; i < count; i++) { if (raw[i] == 0) { if ((i % 2) == 1) oz++; else ez++; } }
            return (oz * 5 >= count || ez * 5 >= count);
        }

        private static void PumpStreamSmart(Stream stream, Action<string> onLine)
        {
            if (stream == null) return;
            byte[] buf = new byte[4096];
            MemoryStream line = new MemoryStream(256);
            bool skipLeadingZeroAfterLf = false;
            bool streamIsUtf16Le = false;
            try
            {
                int n;
                while ((n = stream.Read(buf, 0, buf.Length)) > 0)
                {
                    for (int i = 0; i < n; i++)
                    {
                        byte b = buf[i];
                        if (skipLeadingZeroAfterLf)
                        {
                            skipLeadingZeroAfterLf = false;
                            if (b == 0x00)
                            {
                                streamIsUtf16Le = true;
                                continue;
                            }
                        }
                        if (b == 0x0A)
                        {
                            if (onLine != null)
                            {
                                byte[] arr = line.ToArray();
                                if (!streamIsUtf16Le && LooksLikeUtf16LeLine(arr, arr.Length)) streamIsUtf16Le = true;
                                onLine(DecodeSmartBytes(arr, arr.Length, streamIsUtf16Le));
                            }
                            line.SetLength(0);
                            skipLeadingZeroAfterLf = true;
                        }
                        else
                        {
                            line.WriteByte(b);
                        }
                    }
                }
                if (line.Length > 0 && onLine != null)
                {
                    byte[] arr = line.ToArray();
                    onLine(DecodeSmartBytes(arr, arr.Length, streamIsUtf16Le));
                }
            }
            catch { }
            finally
            {
                line.Dispose();
            }
        }

        public static int RunProcess(string fileName, string arguments, string workDir, Action<string> onLog, bool showWindow)
        {
            ProcessStartInfo psi = new ProcessStartInfo();
            psi.FileName = fileName;
            psi.Arguments = arguments;
            psi.WorkingDirectory = string.IsNullOrEmpty(workDir) ? Environment.CurrentDirectory : workDir;
            psi.UseShellExecute = showWindow;
            if (!showWindow)
            {
                psi.CreateNoWindow = true;
                psi.RedirectStandardOutput = true;
                psi.RedirectStandardError = true;
                try { psi.EnvironmentVariables["WSL_UTF8"] = "1"; } catch { }
                try { psi.EnvironmentVariables["PYTHONUNBUFFERED"] = "1"; } catch { }
                try { psi.EnvironmentVariables["PYTHONUTF8"] = "1"; } catch { }
                try { psi.EnvironmentVariables["PYTHONIOENCODING"] = "utf-8"; } catch { }
            }
            using (Process proc = new Process())
            {
                proc.StartInfo = psi;
                proc.Start();
                Thread tOut = null;
                Thread tErr = null;
                if (!showWindow)
                {
                    tOut = new Thread(delegate() { PumpStreamSmart(proc.StandardOutput.BaseStream, onLog); });
                    tErr = new Thread(delegate() { PumpStreamSmart(proc.StandardError.BaseStream, onLog); });
                    tOut.IsBackground = true;
                    tErr.IsBackground = true;
                    tOut.Start();
                    tErr.Start();
                }
                proc.WaitForExit();
                if (tOut != null) tOut.Join(3000);
                if (tErr != null) tErr.Join(3000);
                return proc.ExitCode;
            }
        }

        public static int RunPowerShellScript(string repoRoot, string scriptRelPath, string psArgs, Action<string> onLog, bool interactive)
        {
            string full = Path.Combine(repoRoot, scriptRelPath);
            string args = "-NoProfile -ExecutionPolicy Bypass -File \"" + full + "\" " + psArgs;
            if (interactive)
            {
                return RunProcess("cmd.exe", "/v:on /c \"chcp 65001 >nul & powershell.exe " + args + " & set RC=!ERRORLEVEL! & pause & exit /b !RC!\"", repoRoot, onLog, true);
            }
            return RunProcess("powershell.exe", args, repoRoot, onLog, false);
        }

        public static string CaptureCommand(string fileName, string arguments)
        {
            StringBuilder sb = new StringBuilder();
            try
            {
                RunProcess(fileName, arguments, null, delegate(string line) { lock (sb) sb.AppendLine(line); }, false);
            }
            catch { }
            return sb.ToString().Trim();
        }

        public static string TryLoadSavedSlot(string repoRoot)
        {
            try
            {
                string p = Path.Combine(repoRoot, @"backups\android-slot.txt");
                if (File.Exists(p))
                {
                    string s = File.ReadAllText(p, Encoding.ASCII).Trim().ToLower();
                    if (s == "a" || s == "b") return s;
                }
            }
            catch { }
            return "";
        }

        public static string LoadSavedSlot(string repoRoot)
        {
            string s = TryLoadSavedSlot(repoRoot);
            return string.IsNullOrEmpty(s) ? "a" : s;
        }

        public static WslCheckResult ParseWslListOutput(string raw)
        {
            WslCheckResult res = new WslCheckResult();
            res.WslExeFound = true;
            if (string.IsNullOrEmpty(raw))
            {
                res.NeedsInstall = true;
                res.Summary = "未检测到已安装的 WSL 发行版";
                return res;
            }
            string clean = raw.Replace("\0", "");
            string[] lines = clean.Split(new char[] { '\r', '\n' }, StringSplitOptions.RemoveEmptyEntries);
            string bestName = "";
            int bestVer = 0;
            bool bestIsDefault = false;
            bool bestIsUbuntu = false;

            foreach (string rawLine in lines)
            {
                string line = rawLine.Trim();
                if (string.IsNullOrEmpty(line)) continue;
                if (line.IndexOf("NAME", StringComparison.OrdinalIgnoreCase) == 0 && line.IndexOf("VERSION", StringComparison.OrdinalIgnoreCase) > 0) continue;
                if (line.IndexOf("no installed distributions", StringComparison.OrdinalIgnoreCase) >= 0) continue;
                if (line.IndexOf("没有已安装的分发", StringComparison.Ordinal) >= 0) continue;
                if (line.IndexOf("WSL_E_NO_INSTALLED", StringComparison.OrdinalIgnoreCase) >= 0) continue;

                bool isDef = false;
                if (line.StartsWith("*", StringComparison.Ordinal))
                {
                    isDef = true;
                    line = line.Substring(1).Trim();
                }
                string[] parts = line.Split(new char[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
                if (parts.Length < 3) continue;
                int ver = 0;
                if (!int.TryParse(parts[parts.Length - 1], out ver)) continue;
                string name = parts[0].Trim();
                if (name.StartsWith("docker-desktop", StringComparison.OrdinalIgnoreCase)) continue;
                if (name.StartsWith("rancher-desktop", StringComparison.OrdinalIgnoreCase)) continue;

                bool isUbuntu = name.StartsWith("Ubuntu", StringComparison.OrdinalIgnoreCase);
                bool take = false;
                if (string.IsNullOrEmpty(bestName)) take = true;
                else if (isUbuntu && !bestIsUbuntu) take = true;
                else if (isUbuntu == bestIsUbuntu && isDef && !bestIsDefault) take = true;
                else if (isUbuntu == bestIsUbuntu && isDef == bestIsDefault && ver > bestVer) take = true;
                if (take)
                {
                    bestName = name;
                    bestVer = ver;
                    bestIsDefault = isDef;
                    bestIsUbuntu = isUbuntu;
                }
            }

            if (string.IsNullOrEmpty(bestName))
            {
                res.NeedsInstall = true;
                res.Summary = "未检测到已安装的 Linux 发行版";
                return res;
            }
            res.HasDistro = true;
            res.DefaultDistro = bestName;
            res.DefaultVersion = bestVer;
            if (bestVer < 2)
            {
                res.NeedsUpgradeToV2 = true;
                res.Summary = string.Format("检测到 {0}，但当前为 WSL{1}（需升级为 WSL2）", bestName, bestVer);
            }
            else
            {
                res.Summary = string.Format("检测到 {0} (VERSION {1})", bestName, bestVer);
            }
            return res;
        }

        public static WslCheckResult CheckWslState(Action<string> onLog)
        {
            string sysWsl = Path.Combine(Environment.SystemDirectory, "wsl.exe");
            string wslBin = File.Exists(sysWsl) ? sysWsl : "wsl.exe";
            WslCheckResult res;
            try
            {
                string raw = CaptureCommand(wslBin, "-l -v");
                res = ParseWslListOutput(raw);
            }
            catch (Exception ex)
            {
                res = new WslCheckResult();
                res.WslExeFound = false;
                res.NeedsInstall = true;
                res.Summary = "无法调用 wsl.exe: " + ex.Message;
                return res;
            }

            if (res.HasDistro && res.DefaultVersion >= 2)
            {
                string probeArgs = "-d " + res.DefaultDistro + " -u root -- bash -lc \"command -v apt-get >/dev/null && echo WSL_READY_APT || echo WSL_READY_NOAPT\"";
                string probe = CaptureCommand(wslBin, probeArgs);
                if (probe.IndexOf("WSL_READY_APT", StringComparison.Ordinal) >= 0)
                {
                    res.CanRunBash = true;
                    res.HasApt = true;
                    res.Summary = string.Format("WSL2 就绪：{0} (VERSION {1}, apt 可用)", res.DefaultDistro, res.DefaultVersion);
                }
                else if (probe.IndexOf("WSL_READY_NOAPT", StringComparison.Ordinal) >= 0)
                {
                    res.CanRunBash = true;
                    res.HasApt = false;
                    res.Summary = string.Format("WSL2 就绪：{0} (VERSION {1})", res.DefaultDistro, res.DefaultVersion);
                }
                else
                {
                    res.CanRunBash = false;
                    res.NeedsEnableOrReboot = true;
                    res.Summary = string.Format("检测到 {0}，但无法启动（虚拟化未启用或尚未重启生效）", res.DefaultDistro);
                }
            }
            return res;
        }

        public static bool IsAdministrator()
        {
            try
            {
                System.Security.Principal.WindowsIdentity id = System.Security.Principal.WindowsIdentity.GetCurrent();
                System.Security.Principal.WindowsPrincipal wp = new System.Security.Principal.WindowsPrincipal(id);
                return wp.IsInRole(System.Security.Principal.WindowsBuiltInRole.Administrator);
            }
            catch { return false; }
        }

        public static bool EnsurePlatformTools(WizardContext ctx, Action<string> onLog, Action<int, string> onProgress)
        {
            if (FindTool(ctx.RepoRoot, "adb.exe") != null && FindTool(ctx.RepoRoot, "fastboot.exe") != null)
                return true;
            string toolsDir = Path.Combine(ctx.RepoRoot, "tools");
            string zipPath = Path.Combine(toolsDir, "platform-tools-latest-windows.zip");
            try
            {
                if (!Directory.Exists(toolsDir)) Directory.CreateDirectory(toolsDir);
                if (onLog != null) onLog("[下载] 正在从 Google 官方下载 Android platform-tools ...");
                NetHelper.DownloadFile(
                    "https://dl.google.com/android/repository/platform-tools-latest-windows.zip",
                    zipPath,
                    delegate(long d, long t) {
                        if (onProgress != null && t > 0)
                            onProgress((int)(d * 100 / t), string.Format("正在下载 platform-tools: {0:0.0}/{1:0.0} MB", d / 1048576.0, t / 1048576.0));
                    },
                    onLog);
                if (onLog != null) onLog("[解压] 正在解压 platform-tools 到 tools\\platform-tools\\ ...");
                string psCmd = string.Format("-NoProfile -Command \"Expand-Archive -LiteralPath '{0}' -DestinationPath '{1}' -Force\"", zipPath.Replace("'", "''"), toolsDir.Replace("'", "''"));
                int rc = RunProcess("powershell.exe", psCmd, ctx.RepoRoot, onLog, false);
                try { if (File.Exists(zipPath)) File.Delete(zipPath); } catch { }
                bool ok = (rc == 0 && FindTool(ctx.RepoRoot, "adb.exe") != null && FindTool(ctx.RepoRoot, "fastboot.exe") != null);
                if (ok && onLog != null) onLog("[完成] Android platform-tools (adb/fastboot) 已就绪！");
                return ok;
            }
            catch (Exception ex)
            {
                if (onLog != null) onLog("[错误] 下载或解压 platform-tools 失败: " + ex.Message);
                return false;
            }
        }

        public static bool EnsureWindowsPython(WizardContext ctx, Action<string> onLog, Action<int, string> onProgress)
        {
            string prefix;
            string existing = FindPythonExe(ctx.RepoRoot, out prefix);
            if (!string.IsNullOrEmpty(existing)) return true;

            string toolsDir = Path.Combine(ctx.RepoRoot, "tools");
            string pyDir = Path.Combine(toolsDir, "python");
            string zipPath = Path.Combine(toolsDir, "python-embed.zip");
            try
            {
                if (!Directory.Exists(pyDir)) Directory.CreateDirectory(pyDir);
                if (onLog != null) onLog("[下载] 正在从 python.org 下载官方免安装 Python 3.12.9 (embed amd64) ...");
                NetHelper.DownloadFile(
                    "https://www.python.org/ftp/python/3.12.9/python-3.12.9-embed-amd64.zip",
                    zipPath,
                    delegate(long d, long t) {
                        if (onProgress != null && t > 0)
                            onProgress((int)(d * 100 / t), string.Format("正在下载 Python 3: {0:0.0}/{1:0.0} MB", d / 1048576.0, t / 1048576.0));
                    },
                    onLog);
                if (onLog != null) onLog("[解压] 正在解压免安装 Python 3 到 tools\\python\\ ...");
                string psCmd = string.Format("-NoProfile -Command \"Expand-Archive -LiteralPath '{0}' -DestinationPath '{1}' -Force\"", zipPath.Replace("'", "''"), pyDir.Replace("'", "''"));
                int rc = RunProcess("powershell.exe", psCmd, ctx.RepoRoot, onLog, false);
                try { if (File.Exists(zipPath)) File.Delete(zipPath); } catch { }
                string pyExe = Path.Combine(pyDir, "python.exe");
                if (rc == 0 && File.Exists(pyExe) && new FileInfo(pyExe).Length > 0)
                {
                    string ver = CaptureCommand(pyExe, "--version");
                    if (onLog != null) onLog("[完成] Windows 免安装 Python 已就绪: " + ver);
                    return true;
                }
                if (onLog != null) onLog("[错误] 解压免安装 Python 失败或缺少 python.exe。");
                return false;
            }
            catch (Exception ex)
            {
                if (onLog != null) onLog("[错误] 下载或解压 Python 3 失败: " + ex.Message);
                return false;
            }
        }

        public static bool CheckFastbootDriver(Action<string> onLog)
        {
            try
            {
                string repoDir = Path.Combine(Environment.SystemDirectory, @"DriverStore\FileRepository");
                if (!Directory.Exists(repoDir)) return false;
                string[] patterns = new string[] { "android*", "qcadb*", "oneplus*", "oplus*", "adb*" };
                foreach (string pat in patterns)
                {
                    string[] dirs;
                    try { dirs = Directory.GetDirectories(repoDir, pat); }
                    catch { continue; }
                    foreach (string d in dirs)
                    {
                        string[] infs;
                        try { infs = Directory.GetFiles(d, "*.inf"); }
                        catch { continue; }
                        foreach (string inf in infs)
                        {
                            try
                            {
                                string txt = File.ReadAllText(inf);
                                if (txt.IndexOf("VID_18D1&PID_D00D", StringComparison.OrdinalIgnoreCase) >= 0)
                                    return true;
                            }
                            catch { }
                        }
                    }
                }
                return false;
            }
            catch (Exception ex)
            {
                if (onLog != null) onLog("[提示] 检测 Fastboot USB 驱动异常: " + ex.Message);
                return false;
            }
        }

        public static int InstallFastbootDriver(WizardContext ctx, Action<string> onLog)
        {
            string scriptPath = Path.Combine(ctx.RepoRoot, @"scripts\windows\setup-usb-driver.ps1");
            if (!File.Exists(scriptPath))
            {
                if (onLog != null) onLog("[错误] 找不到驱动安装脚本: " + scriptPath);
                return 2;
            }
            if (IsAdministrator())
            {
                if (onLog != null) onLog("[驱动] 当前已具备管理员权限，正在执行 setup-usb-driver.ps1 ...");
                return RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\setup-usb-driver.ps1", "", onLog, false);
            }
            if (onLog != null) onLog("[驱动] 安装 Google Fastboot USB 驱动需要管理员权限，正在请求 UAC 提权弹窗...");
            try
            {
                ProcessStartInfo psi = new ProcessStartInfo();
                psi.FileName = "powershell.exe";
                psi.Arguments = "-NoProfile -ExecutionPolicy Bypass -File \"" + scriptPath + "\"";
                psi.WorkingDirectory = ctx.RepoRoot;
                psi.UseShellExecute = true;
                psi.Verb = "runas";
                using (Process proc = Process.Start(psi))
                {
                    proc.WaitForExit();
                    int rc = proc.ExitCode;
                    if (onLog != null) onLog(string.Format("[驱动] setup-usb-driver.ps1 已结束，退出码: {0}", rc));
                    return rc;
                }
            }
            catch (System.ComponentModel.Win32Exception ex)
            {
                if (ex.NativeErrorCode == 1223)
                {
                    if (onLog != null) onLog("[已取消] 用户拒绝了 Fastboot 驱动安装 UAC 提权请求。");
                    return -1;
                }
                if (onLog != null) onLog("[错误] 无法启动提权驱动安装进程: " + ex.Message);
                return -2;
            }
        }

        public static int InstallOrRepairWsl(WizardContext ctx, Action<string> onLog)
        {
            string scriptPath = Path.Combine(ctx.RepoRoot, @"scripts\windows\setup-wsl.ps1");
            if (!File.Exists(scriptPath))
            {
                if (onLog != null) onLog("[错误] 找不到 WSL 安装脚本: " + scriptPath);
                return 2;
            }
            if (IsAdministrator())
            {
                if (onLog != null) onLog("[WSL2] 当前已具备管理员权限，正在执行 setup-wsl.ps1 ...");
                return RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\setup-wsl.ps1", "", onLog, false);
            }
            if (onLog != null) onLog("[WSL2] 需要管理员权限启用虚拟化与安装 WSL2，正在请求 UAC 提权弹窗...");
            try
            {
                ProcessStartInfo psi = new ProcessStartInfo();
                psi.FileName = "powershell.exe";
                psi.Arguments = "-NoProfile -ExecutionPolicy Bypass -File \"" + scriptPath + "\"";
                psi.WorkingDirectory = ctx.RepoRoot;
                psi.UseShellExecute = true;
                psi.Verb = "runas";
                using (Process proc = Process.Start(psi))
                {
                    proc.WaitForExit();
                    int rc = proc.ExitCode;
                    if (onLog != null) onLog(string.Format("[WSL2] setup-wsl.ps1 已结束，退出码: {0}", rc));
                    return rc;
                }
            }
            catch (System.ComponentModel.Win32Exception ex)
            {
                if (ex.NativeErrorCode == 1223)
                {
                    if (onLog != null) onLog("[已取消] 用户拒绝了 UAC 管理员提权请求。");
                    return -1;
                }
                if (onLog != null) onLog("[错误] 无法启动提权安装进程: " + ex.Message);
                return -2;
            }
        }

        public static void CheckEnvironment(WizardContext ctx, Action<string> onLog, out List<string> missing)
        {
            WslCheckResult wslState;
            CheckEnvironment(ctx, onLog, out missing, out wslState);
        }

        public static void CheckEnvironment(WizardContext ctx, Action<string> onLog, out List<string> missing, out WslCheckResult wslState)
        {
            missing = new List<string>();
            onLog("=== 开始检查本地开发环境 ===");

            wslState = CheckWslState(onLog);
            if (wslState.CanRunBash)
            {
                onLog("[正常] " + wslState.Summary);
            }
            else if (wslState.NeedsUpgradeToV2)
            {
                missing.Add("WSL2 版本升级（当前 " + wslState.DefaultDistro + " 为 WSL" + wslState.DefaultVersion + "）");
                onLog("[缺失] " + wslState.Summary);
            }
            else if (wslState.NeedsEnableOrReboot)
            {
                missing.Add("WSL2 虚拟化未启用或尚未重启生效（" + wslState.DefaultDistro + "）");
                onLog("[缺失] " + wslState.Summary);
            }
            else
            {
                missing.Add("WSL2 (Ubuntu-24.04)");
                onLog("[缺失] " + wslState.Summary);
            }

            string adb = FindTool(ctx.RepoRoot, "adb.exe");
            string fb  = FindTool(ctx.RepoRoot, "fastboot.exe");
            if (adb == null || fb == null)
            {
                missing.Add("Android platform-tools (adb.exe / fastboot.exe)");
                onLog("[缺失] 未检测到 adb.exe 或 fastboot.exe。");
            }
            else
            {
                onLog("[正常] ADB: " + adb);
                onLog("[正常] Fastboot: " + fb);
            }

            string pyPrefix;
            string winPy = FindPythonExe(ctx.RepoRoot, out pyPrefix);
            if (string.IsNullOrEmpty(winPy))
            {
                missing.Add("Windows Python 3 (hot.py 通信)");
                onLog("[缺失] 未检测到 Windows Python 3（将自动下载免安装版至 tools\\python\\）。");
            }
            else
            {
                onLog("[正常] Windows Python: " + winPy);
            }

            if (CheckFastbootDriver(onLog))
            {
                onLog("[正常] Fastboot USB 驱动 (VID_18D1&PID_D00D)");
            }
            else
            {
                missing.Add("Fastboot USB 驱动 (VID_18D1&PID_D00D)");
                onLog("[缺失] 未检测到支持 VID_18D1&PID_D00D 的 Fastboot USB 驱动。");
            }

            try
            {
                DriveInfo di = new DriveInfo(Path.GetPathRoot(Path.GetFullPath(ctx.RepoRoot)));
                long freeGb = di.AvailableFreeSpace / (1024L * 1024L * 1024L);
                onLog(string.Format("[磁盘] 当前盘剩余可用空间: {0} GiB（建议 ≥40 GiB）", freeGb));
                if (freeGb < 40) missing.Add("磁盘剩余空间不足 40 GiB（当前 " + freeGb + " GiB）");
            }
            catch { }

            if (!wslState.CanRunBash)
            {
                onLog("[待安装] WSL2 就绪后将自动安装 Ubuntu 编译工具链 (clang-19 / 7z / gcc-aarch64-linux-gnu / unzip / python3 / gcc)。");
                return;
            }

            string sysWsl = Path.Combine(Environment.SystemDirectory, "wsl.exe");
            string wslBin = File.Exists(sysWsl) ? sysWsl : "wsl.exe";
            string wslPrefix = string.IsNullOrEmpty(wslState.DefaultDistro) ? "-u root -- which " : ("-d " + wslState.DefaultDistro + " -u root -- which ");
            string[] wslTools = new string[] { "clang-19", "7z", "aarch64-linux-gnu-gcc", "unzip", "python3", "gcc" };
            foreach (string t in wslTools)
            {
                int rc = -1;
                try { rc = RunProcess(wslBin, wslPrefix + t, ctx.RepoRoot, null, false); } catch { }
                if (rc == 0) onLog("[正常] WSL 工具: " + t);
                else { missing.Add("WSL 工具: " + t); onLog("[缺失] WSL 工具: " + t); }
            }

            string arm64LibcArgs = string.IsNullOrEmpty(wslState.DefaultDistro)
                ? "-u root -- sh -c \"test -f /usr/aarch64-linux-gnu/include/bits/wordsize.h && test -f /usr/aarch64-linux-gnu/lib/libc.a\""
                : ("-d " + wslState.DefaultDistro + " -u root -- sh -c \"test -f /usr/aarch64-linux-gnu/include/bits/wordsize.h && test -f /usr/aarch64-linux-gnu/lib/libc.a\"");
            int arm64LibcRc = -1;
            try { arm64LibcRc = RunProcess(wslBin, arm64LibcArgs, ctx.RepoRoot, null, false); } catch { }
            if (arm64LibcRc == 0) onLog("[正常] WSL AArch64 交叉编译头文件: libc6-dev-arm64-cross");
            else { missing.Add("WSL 工具: libc6-dev-arm64-cross（AArch64 交叉编译库）"); onLog("[缺失] WSL AArch64 交叉编译头文件: libc6-dev-arm64-cross"); }

            string plistArgs = string.IsNullOrEmpty(wslState.DefaultDistro)
                ? "-u root -- sh -c \"ldconfig -p 2>/dev/null | grep -q libplist-2.0.so.4 || test -e /usr/lib/x86_64-linux-gnu/libplist-2.0.so.4\""
                : ("-d " + wslState.DefaultDistro + " -u root -- sh -c \"ldconfig -p 2>/dev/null | grep -q libplist-2.0.so.4 || test -e /usr/lib/x86_64-linux-gnu/libplist-2.0.so.4\"");
            int plistRc = -1;
            try { plistRc = RunProcess(wslBin, plistArgs, ctx.RepoRoot, null, false); } catch { }
            if (plistRc == 0) onLog("[正常] WSL ldid 签名运行库: libplist-2.0-4");
            else { missing.Add("WSL 工具: libplist-2.0-4（ldid 签名库）"); onLog("[缺失] WSL ldid 签名运行库: libplist-2.0-4"); }

            string aeaPrefix = string.IsNullOrEmpty(wslState.DefaultDistro)
                ? "-u root -- python3 -c \"import cryptography, ctypes, ctypes.util; assert hasattr(ctypes.CDLL(ctypes.util.find_library('lzfse') or 'liblzfse.so.1'), 'lzfse_decode_buffer')\""
                : ("-d " + wslState.DefaultDistro + " -u root -- python3 -c \"import cryptography, ctypes, ctypes.util; assert hasattr(ctypes.CDLL(ctypes.util.find_library('lzfse') or 'liblzfse.so.1'), 'lzfse_decode_buffer')\"");
            int aeaRc = -1;
            try { aeaRc = RunProcess(wslBin, aeaPrefix, ctx.RepoRoot, null, false); } catch { }
            if (aeaRc == 0) onLog("[正常] WSL 高速 AEA 解密依赖: python3-cryptography / liblzfse1");
            else { missing.Add("WSL 工具: python3-cryptography / liblzfse1（高速 AEA 解密）"); onLog("[缺失] WSL 高速 AEA 解密依赖: python3-cryptography / liblzfse1"); }
        }

        public static string GetAdbRootGuideText()
        {
            return "本步骤需要 ADB Root 权限（Shell / UID 2000），否则无法只读导出 GPT 与校准分区。\n\n"
                + "【前置条件】\n"
                + "1. 手机已开启「设置 → 关于本机 → 连续点击版本号 → 开发者选项 → USB 调试」，并在弹窗中勾选「一律允许」。\n"
                + "2. 手机已解锁 Bootloader 并完成 Root（KernelSU / SukiSU / Magisk / APatch 之一）。\n\n"
                + "【开启 ADB Root 权限步骤】\n"
                + "• KernelSU / SukiSU：\n"
                + "  打开管理器 → 底部「超级用户」→ 右上角勾选「显示系统应用」→ 搜索并找到 Shell（UID 2000 / com.android.shell）→ 打开「超级用户权限」开关。\n"
                + "• Magisk：\n"
                + "  打开 Magisk → 底部「超级用户」→ 找到 Shell（UID 2000）并打开开关（首次触发 su 时请在手机屏幕上点「允许」）。\n"
                + "• APatch：\n"
                + "  打开 APatch →「超级用户」→ 显示系统应用 → 找到 Shell（UID 2000）并授予超级用户权限。\n"
                + "• TWRP 备选方案：\n"
                + "  若当前安卓未 Root，也可先进入已解密的 TWRP Recovery（自带直接 Root ADB，uid=0）后再点击执行步骤 2 备份。\n\n"
                + "开启完成后，请重新点击右下角「我已知晓风险，同意执行此步」重试。";
        }

        public static string CleanAdbOutput(string raw)
        {
            if (string.IsNullOrEmpty(raw)) return "";
            List<string> lines = new List<string>();
            foreach (string ln in raw.Split(new char[] { '\r', '\n' }, StringSplitOptions.RemoveEmptyEntries))
            {
                string t = ln.Trim();
                if (t.StartsWith("* daemon", StringComparison.OrdinalIgnoreCase) || t.StartsWith("* ", StringComparison.Ordinal))
                    continue;
                lines.Add(t);
            }
            return string.Join("\n", lines.ToArray()).Trim();
        }

        public static AdbRootCheckResult CheckAdbRoot(WizardContext ctx, Action<string> onLog)
        {
            AdbRootCheckResult res = new AdbRootCheckResult();
            string adb = FindTool(ctx.RepoRoot, "adb.exe");
            if (adb == null)
            {
                res.AdbFound = false;
                res.Detail = "未找到 adb.exe";
                if (onLog != null) onLog("[缺失] 未找到 adb.exe，请先执行步骤 1 安装 platform-tools。");
                return res;
            }
            res.AdbFound = true;
            if (onLog != null) onLog("[ADB检测] 使用 ADB: " + adb);

            string state = CleanAdbOutput(CaptureCommand(adb, "get-state"));
            res.DeviceState = state;
            if (state != "device" && state != "recovery")
            {
                string devs = CleanAdbOutput(CaptureCommand(adb, "devices"));
                if (devs.IndexOf("unauthorized", StringComparison.OrdinalIgnoreCase) >= 0)
                {
                    res.DeviceState = "unauthorized";
                    res.Detail = "设备未授权 USB 调试（请在手机弹窗中点击允许）";
                }
                else
                {
                    res.Detail = string.IsNullOrEmpty(state) ? "未检测到在线 ADB 设备" : ("设备状态异常: " + state);
                }
                if (onLog != null) onLog("[ADB检测失败] " + res.Detail);
                return res;
            }
            res.DeviceConnected = true;
            if (onLog != null) onLog("[ADB检测] 设备已连接，状态: " + state);

            string directUid = CleanAdbOutput(CaptureCommand(adb, "shell id -u"));
            if (directUid == "0")
            {
                res.HasRoot = true;
                res.RootMode = "direct";
                res.Detail = "直接 Root ADB（uid=0）";
                if (onLog != null) onLog("[ADB Root] 检测通过：" + res.Detail);
                return res;
            }

            string suUid = CleanAdbOutput(CaptureCommand(adb, "shell \"su -c 'id -u'\""));
            if (suUid == "0")
            {
                res.HasRoot = true;
                res.RootMode = "su";
                res.Detail = "通过 su 获得 Root（uid=0）";
                if (onLog != null) onLog("[ADB Root] 检测通过：" + res.Detail);
                return res;
            }

            res.HasRoot = false;
            res.RootMode = "none";
            res.Detail = string.Format("未获得 Root 权限（直接 uid='{0}', su 返回='{1}'）", directUid, suUid);
            if (onLog != null) onLog("[ADB Root 失败] " + res.Detail);
            return res;
        }

        private static string CaptureWslScript(string bashScript)
        {
            StringBuilder sb = new StringBuilder();
            try
            {
                string sysWsl = Path.Combine(Environment.SystemDirectory, "wsl.exe");
                ProcessStartInfo psi = new ProcessStartInfo();
                psi.FileName = File.Exists(sysWsl) ? sysWsl : "wsl.exe";
                psi.Arguments = "-u root -e bash -s";
                psi.UseShellExecute = false;
                psi.CreateNoWindow = true;
                psi.RedirectStandardInput = true;
                psi.RedirectStandardOutput = true;
                psi.RedirectStandardError = true;
                try { psi.EnvironmentVariables["WSL_UTF8"] = "1"; } catch { }
                try { psi.EnvironmentVariables["PYTHONUTF8"] = "1"; } catch { }
                try { psi.EnvironmentVariables["PYTHONIOENCODING"] = "utf-8"; } catch { }
                using (Process proc = new Process())
                {
                    proc.StartInfo = psi;
                    proc.Start();
                    Thread tOut = new Thread(delegate() {
                        PumpStreamSmart(proc.StandardOutput.BaseStream, delegate(string ln) { lock (sb) sb.AppendLine(ln); });
                    });
                    Thread tErr = new Thread(delegate() {
                        PumpStreamSmart(proc.StandardError.BaseStream, delegate(string ln) { });
                    });
                    tOut.IsBackground = true;
                    tErr.IsBackground = true;
                    tOut.Start();
                    tErr.Start();
                    byte[] bytes = new UTF8Encoding(false).GetBytes(bashScript.Replace("\r\n", "\n"));
                    proc.StandardInput.BaseStream.Write(bytes, 0, bytes.Length);
                    proc.StandardInput.Close();
                    proc.WaitForExit();
                    tOut.Join(3000);
                    tErr.Join(3000);
                }
            }
            catch { }
            return sb.ToString().Trim();
        }

        public static UnpackedIpswCacheInfo CheckUnpackedIpswCache(WizardContext ctx, Action<string> onLog)
        {
            UnpackedIpswCacheInfo info = new UnpackedIpswCacheInfo();
            info.WinOutDir = Path.Combine(ctx.RepoRoot, @"out\ipsw-unpacked");
            info.WslStageDir = "$HOME/pkr110-oneclick/ipsw-unpacked";

            string locFile = Path.Combine(info.WinOutDir, "UNPACK_LOCATION.txt");
            if (File.Exists(locFile))
            {
                try
                {
                    foreach (string raw in File.ReadAllLines(locFile, Encoding.UTF8))
                    {
                        string line = raw.Trim();
                        if (line.StartsWith("wsl_stage_dir=", StringComparison.Ordinal))
                        {
                            string v = line.Substring(14).Trim();
                            if (!string.IsNullOrEmpty(v)) info.WslStageDir = v;
                        }
                        else if (line.StartsWith("ios_version=", StringComparison.Ordinal))
                        {
                            info.IosVersion = line.Substring(12).Trim();
                        }
                    }
                }
                catch { }
            }

            string winApfs = Path.Combine(info.WinOutDir, "root-pkr110.apfs");
            if (File.Exists(winApfs))
            {
                try
                {
                    long sz = new FileInfo(winApfs).Length;
                    if (sz > 0)
                    {
                        info.HasWinApfs = true;
                        info.ApfsBytes = sz;
                    }
                }
                catch { }
            }

            string stageExpr = info.WslStageDir.StartsWith("$HOME", StringComparison.Ordinal)
                ? ("\"" + info.WslStageDir + "\"")
                : ("'" + info.WslStageDir.Replace("'", "'\\''") + "'");
            string bashScript = "D=" + stageExpr + "\n"
                + "echo \"STAGE_DIR=$D\"\n"
                + "if [ -s \"$D/dmgs/os.dmg\" ] && [ -s \"$D/dmgs/systemos.dmg\" ] && [ -s \"$D/dmgs/appos.dmg\" ] && [ -f \"$D/BuildManifest.plist\" ]; then\n"
                + "  echo DMGS_OK=1\n"
                + "else\n"
                + "  echo DMGS_OK=0\n"
                + "fi\n"
                + "if [ -f \"$D/.done-rootfs\" ] && [ -f \"$D/.done-cryptex_os\" ] && [ -f \"$D/.done-cryptex_app\" ] && [ -f \"$D/BuildManifest.plist\" ] && [ -d \"$D/rootfs\" ] && [ -d \"$D/cryptex/os\" ] && [ -d \"$D/cryptex/app\" ]; then\n"
                + "  echo TREE_OK=1\n"
                + "else\n"
                + "  echo TREE_OK=0\n"
                + "fi\n"
                + "if [ -s \"$D/root-pkr110.apfs\" ]; then\n"
                + "  echo \"WSL_APFS_BYTES=$(stat -c %s \"$D/root-pkr110.apfs\")\"\n"
                + "else\n"
                + "  echo WSL_APFS_BYTES=0\n"
                + "fi\n"
                + "if [ -f \"$D/.ipsw-id\" ]; then\n"
                + "  echo \"IPSW_ID=$(head -n 1 \"$D/.ipsw-id\")\"\n"
                + "fi\n";
            string wslOut = CaptureWslScript(bashScript);
            foreach (string raw in wslOut.Split(new char[] { '\r', '\n' }, StringSplitOptions.RemoveEmptyEntries))
            {
                string line = raw.Trim();
                if (line.StartsWith("STAGE_DIR=", StringComparison.Ordinal)) info.WslStageDir = line.Substring(10);
                else if (line == "DMGS_OK=1") info.HasDmgs = true;
                else if (line == "TREE_OK=1") info.HasUnpackedTree = true;
                else if (line.StartsWith("WSL_APFS_BYTES=", StringComparison.Ordinal))
                {
                    long b = 0;
                    if (long.TryParse(line.Substring(15), out b) && b > 0)
                    {
                        info.HasWslApfs = true;
                        if (info.ApfsBytes == 0) info.ApfsBytes = b;
                    }
                }
                else if (line.StartsWith("IPSW_ID=", StringComparison.Ordinal)) info.CachedIpswId = line.Substring(8).Trim();
            }

            if (string.IsNullOrEmpty(ctx.IpswPath))
            {
                info.MatchesSelectedIpsw = (info.HasDmgs || info.HasUnpackedTree);
            }
            else if (File.Exists(ctx.IpswPath) && !string.IsNullOrEmpty(info.CachedIpswId))
            {
                string selId = Path.GetFileName(ctx.IpswPath) + "|" + new FileInfo(ctx.IpswPath).Length;
                info.MatchesSelectedIpsw = string.Equals(selId, info.CachedIpswId, StringComparison.Ordinal);
            }

            if (onLog != null)
            {
                onLog(string.Format("[缓存检测] 目录={0} | DMG缓存={1} | 目录树={2} | WSL APFS={3} | Windows APFS={4} | 版本={5} | 匹配所选IPSW={6}",
                    info.WslStageDir,
                    info.HasDmgs ? "有" : "无",
                    info.HasUnpackedTree ? "完整" : "无",
                    info.HasWslApfs ? "有" : "无",
                    info.HasWinApfs ? "有" : "无",
                    string.IsNullOrEmpty(info.IosVersion) ? "未知" : info.IosVersion,
                    info.MatchesSelectedIpsw ? "是" : "否"));
            }
            return info;
        }

        public static void DetectPhoneInfo(WizardContext ctx, Action<string> onLog)
        {
            string adb = FindTool(ctx.RepoRoot, "adb.exe");
            bool detectedLive = false;
            if (adb != null)
            {
                string state = CleanAdbOutput(CaptureCommand(adb, "get-state"));
                if (state == "device" || state == "recovery")
                {
                    string dev = CleanAdbOutput(CaptureCommand(adb, "shell getprop ro.product.device"));
                    string ver = CleanAdbOutput(CaptureCommand(adb, "shell getprop ro.build.version.release"));
                    string sfx = CleanAdbOutput(CaptureCommand(adb, "shell getprop ro.boot.slot_suffix")).ToLower();
                    if (!string.IsNullOrEmpty(dev)) ctx.DeviceCode = dev;
                    if (!string.IsNullOrEmpty(ver)) ctx.AndroidVersion = ver;
                    if (sfx == "_a" || sfx == "_b")
                    {
                        ctx.AndroidSlot = sfx.TrimStart('_');
                        ctx.AndroidSlotDetected = true;
                        ctx.AndroidSlotSource = (state == "recovery") ? "TWRP ADB ro.boot.slot_suffix" : "安卓 ADB ro.boot.slot_suffix";
                        detectedLive = true;
                        string dir = Path.GetDirectoryName(ctx.SlotRecordPath());
                        if (!Directory.Exists(dir)) Directory.CreateDirectory(dir);
                        File.WriteAllText(ctx.SlotRecordPath(), ctx.AndroidSlot, Encoding.ASCII);
                    }
                }
            }
            if (!detectedLive)
            {
                string saved = TryLoadSavedSlot(ctx.RepoRoot);
                if (!string.IsNullOrEmpty(saved))
                {
                    ctx.AndroidSlot = saved;
                    ctx.AndroidSlotDetected = true;
                    ctx.AndroidSlotSource = @"backups\android-slot.txt";
                }
                else
                {
                    string fb = FindTool(ctx.RepoRoot, "fastboot.exe");
                    if (fb != null)
                    {
                        string fbDevs = CleanAdbOutput(CaptureCommand(fb, "devices"));
                        if (!string.IsNullOrEmpty(fbDevs) && fbDevs.IndexOf("xnuloader", StringComparison.OrdinalIgnoreCase) < 0)
                        {
                            string slRaw = RunQuickCapture(fb, "getvar current-slot", 6000);
                            string fbSlot = "";
                            if (slRaw.IndexOf("current-slot: a", StringComparison.OrdinalIgnoreCase) >= 0 || slRaw.IndexOf("current-slot:a", StringComparison.OrdinalIgnoreCase) >= 0)
                                fbSlot = "a";
                            else if (slRaw.IndexOf("current-slot: b", StringComparison.OrdinalIgnoreCase) >= 0 || slRaw.IndexOf("current-slot:b", StringComparison.OrdinalIgnoreCase) >= 0)
                                fbSlot = "b";
                            if (!string.IsNullOrEmpty(fbSlot))
                            {
                                ctx.AndroidSlot = fbSlot;
                                ctx.AndroidSlotDetected = true;
                                ctx.AndroidSlotSource = "ABL Fastboot current-slot";
                                string dir = Path.GetDirectoryName(ctx.SlotRecordPath());
                                if (!Directory.Exists(dir)) Directory.CreateDirectory(dir);
                                File.WriteAllText(ctx.SlotRecordPath(), ctx.AndroidSlot, Encoding.ASCII);
                            }
                        }
                    }
                }
            }
            if (onLog != null)
            {
                if (ctx.AndroidSlotDetected)
                {
                    onLog(string.Format("[设备信息] 机型={0}, 安卓版本={1}, 安卓槽位=Slot {2}（来源: {3}）, iOS 对侧槽位=Slot {4}",
                        ctx.DeviceCode, ctx.AndroidVersion, ctx.AndroidSlot, ctx.AndroidSlotSource, ctx.OppositeSlot()));
                }
                else
                {
                    onLog("[设备信息] 暂未检测到在线设备，安卓槽位将在执行刷写时实时识别（绝不默认写死 B 槽位）。");
                }
            }
        }

        private static void ClearAttributesRecursive(string path)
        {
            if (File.Exists(path))
            {
                try { File.SetAttributes(path, FileAttributes.Normal); } catch { }
                return;
            }
            if (!Directory.Exists(path)) return;
            try
            {
                string[] files = Directory.GetFiles(path);
                foreach (string f in files)
                {
                    try { File.SetAttributes(f, FileAttributes.Normal); } catch { }
                }
                string[] dirs = Directory.GetDirectories(path);
                foreach (string d in dirs)
                {
                    ClearAttributesRecursive(d);
                }
                File.SetAttributes(path, FileAttributes.Normal);
            }
            catch { }
        }

        private static bool ForceDeleteFile(string path, Action<string> onLog)
        {
            if (!File.Exists(path)) return false;
            try
            {
                File.SetAttributes(path, FileAttributes.Normal);
                File.Delete(path);
                if (onLog != null) onLog("[已删除文件] " + path);
                return true;
            }
            catch (Exception ex)
            {
                if (onLog != null) onLog("[删除失败] " + path + " (" + ex.Message + ")");
                return false;
            }
        }

        private static bool ForceDeleteDirectory(string path, Action<string> onLog)
        {
            if (!Directory.Exists(path)) return false;
            Exception lastEx = null;
            for (int attempt = 1; attempt <= 3; attempt++)
            {
                try
                {
                    ClearAttributesRecursive(path);
                    Directory.Delete(path, true);
                    if (onLog != null) onLog("[已删除目录] " + path);
                    return true;
                }
                catch (Exception ex)
                {
                    lastEx = ex;
                    if (attempt < 3) Thread.Sleep(400);
                }
            }
            if (onLog != null) onLog("[删除失败] " + path + " (" + (lastEx != null ? lastEx.Message : "unknown") + ")");
            return false;
        }

        public static int UninstallWslEnvironment(string repoRoot, Action<string> onLog)
        {
            string scriptPath = Path.Combine(repoRoot, @"scripts\windows\uninstall-wsl.ps1");
            if (!File.Exists(scriptPath))
            {
                if (onLog != null) onLog("[错误] 找不到 WSL 卸载脚本: " + scriptPath);
                return 2;
            }
            if (IsAdministrator())
            {
                if (onLog != null) onLog("[WSL2 卸载] 当前已具备管理员权限，正在执行 uninstall-wsl.ps1 ...");
                return RunPowerShellScript(repoRoot, @"scripts\windows\uninstall-wsl.ps1", "", onLog, false);
            }
            if (onLog != null) onLog("[WSL2 卸载] 注销与卸载 WSL2 需要管理员权限，正在请求 UAC 提权弹窗...");
            try
            {
                ProcessStartInfo psi = new ProcessStartInfo();
                psi.FileName = "powershell.exe";
                psi.Arguments = "-NoProfile -ExecutionPolicy Bypass -File \"" + scriptPath + "\"";
                psi.WorkingDirectory = repoRoot;
                psi.UseShellExecute = true;
                psi.Verb = "runas";
                using (Process proc = Process.Start(psi))
                {
                    proc.WaitForExit();
                    int rc = proc.ExitCode;
                    if (onLog != null) onLog(string.Format("[WSL2 卸载] uninstall-wsl.ps1 已结束，退出码: {0}", rc));
                    return rc;
                }
            }
            catch (System.ComponentModel.Win32Exception ex)
            {
                if (ex.NativeErrorCode == 1223)
                {
                    if (onLog != null) onLog("[已取消] 用户拒绝了 WSL2 卸载 UAC 管理员提权请求。");
                    return -1;
                }
                if (onLog != null) onLog("[错误] 无法启动提权卸载进程: " + ex.Message);
                return -2;
            }
        }

        public static bool CleanAllArtifacts(string repoRoot, CleanOptions opts, Action<string> onLog, Action<int, string> onProgress)
        {
            if (string.IsNullOrEmpty(repoRoot) || !Directory.Exists(repoRoot))
            {
                if (onLog != null) onLog("[错误] 无效的仓库根目录: " + repoRoot);
                return false;
            }
            if (opts == null) opts = new CleanOptions();

            bool allOk = true;
            int cleaned = 0;

            if (onProgress != null) onProgress(10, "正在停止占用工具文件的 ADB 服务...");
            if (opts.CleanTools)
            {
                string localAdb = Path.Combine(repoRoot, @"tools\platform-tools\adb.exe");
                if (File.Exists(localAdb))
                {
                    try
                    {
                        if (onLog != null) onLog("[清理] 正在停止 adb server 以释放文件锁...");
                        RunProcess(localAdb, "kill-server", repoRoot, null, false);
                        Thread.Sleep(500);
                    }
                    catch { }
                }
            }

            if (opts.CleanOut)
            {
                if (onProgress != null) onProgress(25, "正在删除 out\\ 产物目录...");
                string outDir = Path.Combine(repoRoot, "out");
                if (Directory.Exists(outDir))
                {
                    if (ForceDeleteDirectory(outDir, onLog)) cleaned++;
                    else allOk = false;
                }
                else if (onLog != null) onLog("[跳过] out\\ 不存在");
            }

            if (opts.CleanInputs)
            {
                if (onProgress != null) onProgress(45, "正在清空 inputs\\（保留 README.md）...");
                string inputsDir = Path.Combine(repoRoot, "inputs");
                if (Directory.Exists(inputsDir))
                {
                    string[] files = Directory.GetFiles(inputsDir);
                    foreach (string f in files)
                    {
                        string name = Path.GetFileName(f);
                        if (string.Equals(name, "README.md", StringComparison.OrdinalIgnoreCase)) continue;
                        if (ForceDeleteFile(f, onLog)) cleaned++;
                        else allOk = false;
                    }
                    string[] dirs = Directory.GetDirectories(inputsDir);
                    foreach (string d in dirs)
                    {
                        if (ForceDeleteDirectory(d, onLog)) cleaned++;
                        else allOk = false;
                    }
                }
                else if (onLog != null) onLog("[跳过] inputs\\ 不存在");
            }

            if (opts.CleanBackups)
            {
                if (onProgress != null) onProgress(60, "正在删除 backups\\（GPT 与校准备份）...");
                string backupsDir = Path.Combine(repoRoot, "backups");
                if (Directory.Exists(backupsDir))
                {
                    if (ForceDeleteDirectory(backupsDir, onLog)) cleaned++;
                    else allOk = false;
                }
                else if (onLog != null) onLog("[跳过] backups\\ 不存在");
            }

            if (opts.CleanTools)
            {
                if (onProgress != null) onProgress(75, "正在清理 tools\\platform-tools\\ 与本地配置...");
                string ptDir = Path.Combine(repoRoot, @"tools\platform-tools");
                if (Directory.Exists(ptDir))
                {
                    if (ForceDeleteDirectory(ptDir, onLog)) cleaned++;
                    else allOk = false;
                }
                string ptZip = Path.Combine(repoRoot, @"tools\platform-tools-latest-windows.zip");
                if (File.Exists(ptZip))
                {
                    if (ForceDeleteFile(ptZip, onLog)) cleaned++;
                    else allOk = false;
                }
                string conf = Path.Combine(repoRoot, "pkr110-build.conf");
                if (File.Exists(conf))
                {
                    if (ForceDeleteFile(conf, onLog)) cleaned++;
                    else allOk = false;
                }
                string pyDir = Path.Combine(repoRoot, @"tools\python");
                if (Directory.Exists(pyDir))
                {
                    if (ForceDeleteDirectory(pyDir, onLog)) cleaned++;
                    else allOk = false;
                }
                string drvDir = Path.Combine(repoRoot, @"tools\usb_driver");
                if (Directory.Exists(drvDir))
                {
                    if (ForceDeleteDirectory(drvDir, onLog)) cleaned++;
                    else allOk = false;
                }
                string pyZip = Path.Combine(repoRoot, @"tools\python-embed.zip");
                if (File.Exists(pyZip))
                {
                    if (ForceDeleteFile(pyZip, onLog)) cleaned++;
                    else allOk = false;
                }
                string drvZip = Path.Combine(repoRoot, @"tools\usb_driver\usb_driver_r13-windows.zip");
                if (File.Exists(drvZip))
                {
                    if (ForceDeleteFile(drvZip, onLog)) cleaned++;
                    else allOk = false;
                }
            }

            if (opts.CleanWslWork && !opts.UninstallWsl)
            {
                if (onProgress != null) onProgress(82, "正在清理 WSL2 构建与解包缓存（/root/pkr110-oneclick）...");
                try
                {
                    int rc = RunProcess("wsl.exe", "-u root -- bash -lc \"rm -rf /root/pkr110-oneclick && (fstrim / 2>/dev/null || true) && echo WSL_WORK_CLEANED\"", repoRoot, onLog, false);
                    if (rc == 0) cleaned++;
                    else { allOk = false; if (onLog != null) onLog("[警告] WSL 缓存清理返回退出码 " + rc); }
                }
                catch (Exception ex)
                {
                    if (onLog != null) onLog("[跳过] 未能调用 WSL2: " + ex.Message);
                }
            }

            if (opts.CleanWslApt && !opts.UninstallWsl)
            {
                if (onProgress != null) onProgress(90, "正在卸载 WSL2 中由本工具安装的 apt 编译依赖...");
                try
                {
                    string cmd = "-u root -- bash -lc \"apt-get remove --purge -y liblzfse1 7zip unzip gcc-aarch64-linux-gnu clang-19 lld-19 llvm-19 2>&1; apt-get autoremove -y 2>&1 || true\"";
                    int rc = RunProcess("wsl.exe", cmd, repoRoot, onLog, false);
                    if (rc == 0) cleaned++;
                    else if (onLog != null) onLog("[提示] apt 依赖卸载完成（退出码 " + rc + "，部分包可能本就未安装或需要 sudo 密码）");
                }
                catch (Exception ex)
                {
                    if (onLog != null) onLog("[跳过] 未能卸载 WSL apt 依赖: " + ex.Message);
                }
            }

            if (opts.UninstallWsl)
            {
                if (onProgress != null) onProgress(92, "正在彻底删除并卸载 WSL2（注销 Ubuntu-24.04、删除 pkr110-wsl、卸载组件）...");
                int uRc = UninstallWslEnvironment(repoRoot, onLog);
                if (uRc == 0 || uRc == 3010)
                {
                    cleaned++;
                    if (uRc == 3010 && onLog != null)
                        onLog("[提示] WSL2 已卸载，禁用 Windows 可选功能需重启电脑一次后彻底生效。");
                }
                else
                {
                    allOk = false;
                    if (onLog != null) onLog(string.Format("[警告] WSL2 卸载未完成（退出码 {0}）。", uRc));
                }
            }

            if (onProgress != null) onProgress(100, "清理结束（已清除 " + cleaned + " 项）");
            if (onLog != null) onLog(string.Format("=== 一键清理完成：共处理 {0} 项，结果={1} ===", cleaned, allOk ? "全部成功" : "部分失败（请查看上方日志）"));
            return allOk;
        }

        private static int RunCleanSelfTest()
        {
            string sandbox = Path.Combine(Path.GetTempPath(), "pkr110_clean_selftest_" + Guid.NewGuid().ToString("N"));
            try
            {
                Directory.CreateDirectory(Path.Combine(sandbox, "out"));
                Directory.CreateDirectory(Path.Combine(sandbox, @"inputs\phone-pull"));
                Directory.CreateDirectory(Path.Combine(sandbox, @"backups\gpt-1"));
                Directory.CreateDirectory(Path.Combine(sandbox, @"tools\platform-tools"));
                Directory.CreateDirectory(Path.Combine(sandbox, @"tools\python"));
                Directory.CreateDirectory(Path.Combine(sandbox, @"tools\usb_driver"));
                Directory.CreateDirectory(Path.Combine(sandbox, @"tools\launcher"));

                File.WriteAllText(Path.Combine(sandbox, @"out\boot.img"), "x");
                File.WriteAllText(Path.Combine(sandbox, @"inputs\README.md"), "keep");
                string roIpsw = Path.Combine(sandbox, @"inputs\test.ipsw");
                File.WriteAllText(roIpsw, "ipsw");
                File.SetAttributes(roIpsw, FileAttributes.ReadOnly);
                File.WriteAllText(Path.Combine(sandbox, @"inputs\twrp.img"), "twrp");
                File.WriteAllText(Path.Combine(sandbox, @"inputs\phone-pull\p.bin"), "fw");
                File.WriteAllText(Path.Combine(sandbox, @"backups\gpt-1\gpt-primary.live"), "gpt");
                File.WriteAllText(Path.Combine(sandbox, @"tools\platform-tools\adb.exe"), "adb");
                File.WriteAllText(Path.Combine(sandbox, @"tools\python\python.exe"), "py");
                File.WriteAllText(Path.Combine(sandbox, @"tools\python-embed.zip"), "zip");
                File.WriteAllText(Path.Combine(sandbox, @"tools\usb_driver\android_winusb.inf"), "inf");
                File.WriteAllText(Path.Combine(sandbox, @"tools\launcher\keep.txt"), "keep");
                File.WriteAllText(Path.Combine(sandbox, "pkr110-build.conf"), "cfg");

                CleanOptions opts = new CleanOptions();
                opts.CleanOut = true;
                opts.CleanInputs = true;
                opts.CleanBackups = true;
                opts.CleanTools = true;
                opts.CleanWslWork = false;
                opts.CleanWslApt = false;
                opts.UninstallWsl = false;

                bool ok = CleanAllArtifacts(sandbox, opts, null, null);
                if (!ok) { Console.WriteLine("CLEAN SELF-TEST FAIL: CleanAllArtifacts returned false"); return 3; }

                string[] mustBeGone = new string[] {
                    Path.Combine(sandbox, "out"),
                    Path.Combine(sandbox, "backups"),
                    Path.Combine(sandbox, @"tools\platform-tools"),
                    Path.Combine(sandbox, @"tools\python"),
                    Path.Combine(sandbox, @"tools\python-embed.zip"),
                    Path.Combine(sandbox, @"tools\usb_driver"),
                    Path.Combine(sandbox, @"inputs\test.ipsw"),
                    Path.Combine(sandbox, @"inputs\twrp.img"),
                    Path.Combine(sandbox, @"inputs\phone-pull"),
                    Path.Combine(sandbox, "pkr110-build.conf")
                };
                foreach (string p in mustBeGone)
                {
                    if (File.Exists(p) || Directory.Exists(p))
                    {
                        Console.WriteLine("CLEAN SELF-TEST FAIL: still exists -> " + p);
                        return 4;
                    }
                }
                string[] mustKeep = new string[] {
                    Path.Combine(sandbox, @"inputs\README.md"),
                    Path.Combine(sandbox, @"tools\launcher\keep.txt")
                };
                foreach (string p in mustKeep)
                {
                    if (!File.Exists(p))
                    {
                        Console.WriteLine("CLEAN SELF-TEST FAIL: protected file missing -> " + p);
                        return 5;
                    }
                }
                Console.WriteLine("CLEAN SELF-TEST OK");
                return 0;
            }
            finally
            {
                try { ForceDeleteDirectory(sandbox, null); } catch { }
            }
        }

        private static string RunQuickCapture(string exe, string args, int timeoutMs)
        {
            if (string.IsNullOrEmpty(exe)) return "";
            try
            {
                ProcessStartInfo psi = new ProcessStartInfo();
                psi.FileName = exe;
                psi.Arguments = args;
                psi.UseShellExecute = false;
                psi.CreateNoWindow = true;
                psi.RedirectStandardOutput = true;
                psi.RedirectStandardError = true;
                try { psi.EnvironmentVariables["WSL_UTF8"] = "1"; } catch { }
                try { psi.EnvironmentVariables["PYTHONUTF8"] = "1"; } catch { }
                try { psi.EnvironmentVariables["PYTHONIOENCODING"] = "utf-8"; } catch { }
                using (Process p = Process.Start(psi))
                {
                    if (p == null) return "";
                    StringBuilder sbOut = new StringBuilder();
                    StringBuilder sbErr = new StringBuilder();
                    Thread tOut = new Thread(delegate() { PumpStreamSmart(p.StandardOutput.BaseStream, delegate(string ln) { lock (sbOut) sbOut.AppendLine(ln); }); });
                    Thread tErr = new Thread(delegate() { PumpStreamSmart(p.StandardError.BaseStream, delegate(string ln) { lock (sbErr) sbErr.AppendLine(ln); }); });
                    tOut.IsBackground = true; tErr.IsBackground = true;
                    tOut.Start(); tErr.Start();
                    if (!p.WaitForExit(timeoutMs))
                    {
                        try { p.Kill(); } catch { }
                        return "";
                    }
                    tOut.Join(1000); tErr.Join(1000);
                    string combined = sbOut.ToString() + "\n" + sbErr.ToString();
                    return combined.Trim();
                }
            }
            catch { return ""; }
        }

        private static string FindPythonExe(string repoRoot, out string prefix)
        {
            prefix = "";
            if (!string.IsNullOrEmpty(repoRoot))
            {
                string localPy = Path.Combine(repoRoot, @"tools\python\python.exe");
                if (File.Exists(localPy))
                {
                    try { if (new FileInfo(localPy).Length > 0) return localPy; } catch { }
                }
            }
            foreach (string cand in new string[] { "python.exe", "py.exe" })
            {
                string full = FindExeInPath(cand);
                if (!string.IsNullOrEmpty(full))
                {
                    if (cand == "py.exe") prefix = "-3 ";
                    return full;
                }
            }
            return null;
        }

        private static string FindPythonExe(out string prefix)
        {
            return FindPythonExe(null, out prefix);
        }

        private static string FindExeInPath(string name)
        {
            try
            {
                string pathEnv = Environment.GetEnvironmentVariable("PATH") ?? "";
                foreach (string dir in pathEnv.Split(';'))
                {
                    string d = (dir ?? "").Trim();
                    if (d.Length == 0) continue;
                    string candidate = Path.Combine(d, name);
                    if (File.Exists(candidate))
                    {
                        try
                        {
                            if (new FileInfo(candidate).Length > 0) return candidate;
                        }
                        catch { }
                    }
                }
            }
            catch { }
            return null;
        }

        public static IosDeviceProbeResult ProbeIosDeviceState(WizardContext ctx, Action<string> log)
        {
            IosDeviceProbeResult res = new IosDeviceProbeResult();
            res.AndroidSlot = string.IsNullOrEmpty(ctx.AndroidSlot) ? LoadSavedSlot(ctx.RepoRoot) : ctx.AndroidSlot;
            res.OppositeSlot = GetOppositeSlot(res.AndroidSlot);

            string bootImg = Path.Combine(ctx.RepoRoot, @"out\boot-ios-pkr110-stage58i.img");
            res.LocalBootImgPath = bootImg;
            try
            {
                if (File.Exists(bootImg) && new FileInfo(bootImg).Length == 100663296L)
                    res.HasLocalBootImg = true;
            }
            catch { }

            string modeFile = Path.Combine(ctx.RepoRoot, @"backups\ios-boot-mode.txt");
            try
            {
                if (File.Exists(modeFile))
                {
                    string m = File.ReadAllText(modeFile, Encoding.ASCII).Trim().ToLower();
                    if (m == "ramboot" || m == "opposite_slot") res.SavedBootMode = m;
                }
            }
            catch { }

            string adb = FindTool(ctx.RepoRoot, "adb.exe");
            string fb = FindTool(ctx.RepoRoot, "fastboot.exe");

            if (!string.IsNullOrEmpty(adb))
            {
                string stRaw = RunQuickCapture(adb, "get-state", 6000);
                string[] stLines = stRaw.Split(new char[] { '\r', '\n' }, StringSplitOptions.RemoveEmptyEntries);
                string st = "";
                foreach (string ln in stLines)
                {
                    string t = ln.Trim();
                    if (!t.StartsWith("*", StringComparison.Ordinal)) st = t;
                }

                if (st == "device" || st == "recovery")
                {
                    res.ConnState = (st == "recovery") ? "twrp" : "android";
                    string sfx = RunQuickCapture(adb, "shell getprop ro.boot.slot_suffix", 5000).Trim().ToLower();
                    if (sfx == "_a" || sfx == "_b")
                    {
                        res.CurrentSlot = sfx.Substring(1);
                        res.AndroidSlot = res.CurrentSlot;
                        res.OppositeSlot = GetOppositeSlot(res.AndroidSlot);
                        res.SlotDetectedFromDevice = true;
                        try
                        {
                            string slotPath = Path.Combine(ctx.RepoRoot, @"backups\android-slot.txt");
                            if (st == "device" || !File.Exists(slotPath))
                            {
                                string sDir = Path.GetDirectoryName(slotPath);
                                if (!Directory.Exists(sDir)) Directory.CreateDirectory(sDir);
                                File.WriteAllText(slotPath, res.CurrentSlot, Encoding.ASCII);
                            }
                        }
                        catch { }
                    }
                    if (st == "recovery")
                    {
                        string tw = RunQuickCapture(adb, "shell getprop ro.twrp.version", 5000).Trim();
                        res.ConnLabel = string.IsNullOrEmpty(tw) ? "Recovery 模式" : ("TWRP " + tw);
                    }
                    else
                    {
                        res.ConnLabel = string.IsNullOrEmpty(res.CurrentSlot) ? "原厂安卓" : ("安卓 Slot " + res.CurrentSlot);
                    }

                    string duid = RunQuickCapture(adb, "shell id -u", 5000).Trim();
                    bool directRoot = (duid == "0");
                    bool hasRoot = directRoot;
                    if (!hasRoot)
                    {
                        string suid = RunQuickCapture(adb, "shell \"su -c 'id -u'\"", 5000).Trim();
                        hasRoot = (suid == "0");
                    }
                    res.HasRootAdb = hasRoot;

                    if (hasRoot)
                    {
                        string probeSh =
                            "has_d=0; has_v=0; apfs_ok=0; opp_ios=0\n" +
                            "test -e /dev/block/by-name/darwin && has_d=1\n" +
                            "test -e /dev/block/by-name/darwin_var && has_v=1\n" +
                            "if [ \"$has_d\" = \"1\" ]; then sig=$(dd if=/dev/block/by-name/darwin bs=1 skip=32 count=4 2>/dev/null); [ \"$sig\" = \"NXSB\" ] && apfs_ok=1; " +
                            "elif command -v sgdisk >/dev/null 2>&1; then sg_out=$(sgdisk --print /dev/block/sda 2>/dev/null); d_lba=$(printf '%s\\n' \"$sg_out\" | awk '$NF==\"darwin\"{print $2; exit}'); v_lba=$(printf '%s\\n' \"$sg_out\" | awk '$NF==\"darwin_var\"{print $2; exit}'); [ -n \"$d_lba\" ] && has_d=1; [ -n \"$v_lba\" ] && has_v=1; if [ -n \"$d_lba\" ]; then sig=$(dd if=/dev/block/sda bs=4096 skip=\"$d_lba\" count=1 2>/dev/null | dd bs=1 skip=32 count=4 2>/dev/null); [ \"$sig\" = \"NXSB\" ] && apfs_ok=1; fi; fi\n" +
                            "if [ -e /dev/block/by-name/boot_" + res.OppositeSlot + " ]; then bmg=$(dd if=/dev/block/by-name/boot_" + res.OppositeSlot + " bs=8 count=1 2>/dev/null | tr -cd 'A-Za-z0-9!'); bgz=$(dd if=/dev/block/by-name/boot_" + res.OppositeSlot + " bs=1 skip=4096 count=2 2>/dev/null | od -An -tx1 | tr -d ' \\n'); if [ \"$bmg\" = \"ANDROID!\" ] && [ \"$bgz\" = \"1f8b\" ]; then opp_ios=1; fi; fi\n" +
                            "echo \"D=$has_d V=$has_v APFS=$apfs_ok OPP=$opp_ios\"\n";
                        string b64 = Convert.ToBase64String(Encoding.UTF8.GetBytes(probeSh));
                        string shTarget = directRoot ? "sh" : "su";
                        string prOut = RunQuickCapture(adb, "shell \"echo " + b64 + " | base64 -d | " + shTarget + "\"", 15000);
                        int di = prOut.IndexOf("D=", StringComparison.Ordinal);
                        if (di >= 0)
                        {
                            string tail = prOut.Substring(di);
                            bool hasD = tail.IndexOf("D=1", StringComparison.Ordinal) >= 0;
                            bool hasV = tail.IndexOf("V=1", StringComparison.Ordinal) >= 0;
                            bool apfsOk = tail.IndexOf("APFS=1", StringComparison.Ordinal) >= 0;
                            bool oppIos = tail.IndexOf("OPP=1", StringComparison.Ordinal) >= 0;
                            res.HasIosInstalled = (hasD && hasV);
                            res.HasValidApfs = apfsOk;
                            res.OppositeSlotHasIos = oppIos;
                            if (!res.HasIosInstalled)
                            {
                                res.BootMode = "none";
                                res.BootModeLabel = "未刷入 iOS 26";
                            }
                            else if (oppIos)
                            {
                                res.BootMode = "opposite_slot";
                                res.BootModeLabel = "安卓对侧槽位 boot_" + res.OppositeSlot + " 启动";
                            }
                            else
                            {
                                res.BootMode = "ramboot";
                                res.BootModeLabel = "RAM-boot 内存启动";
                            }
                        }
                    }
                    else
                    {
                        res.BootMode = string.IsNullOrEmpty(res.SavedBootMode) ? "unknown" : res.SavedBootMode;
                        res.BootModeLabel = "未获 Root，无法深查分区";
                    }

                    res.SummaryLine = res.ConnLabel + "  |  " + res.BootModeLabel;
                    if (log != null) log("[状态检测] " + res.SummaryLine);
                    return res;
                }
            }

            if (!string.IsNullOrEmpty(fb))
            {
                string fbOut = RunQuickCapture(fb, "devices", 6000);
                if (!string.IsNullOrEmpty(fbOut))
                {
                    if (fbOut.IndexOf("xnuloader", StringComparison.OrdinalIgnoreCase) >= 0)
                    {
                        res.ConnState = "xnuloader_fastboot";
                        res.ConnLabel = "xnuloader Fastboot";
                        res.HasIosInstalled = true;
                        res.HasValidApfs = true;
                        res.BootMode = string.IsNullOrEmpty(res.SavedBootMode) ? "opposite_slot" : res.SavedBootMode;
                        res.BootModeLabel = (res.BootMode == "ramboot") ? "RAM-boot 内存启动" : ("安卓对侧槽位 boot_" + res.OppositeSlot + " 启动");
                        res.SummaryLine = res.ConnLabel + "  |  " + res.BootModeLabel;
                        if (log != null) log("[状态检测] " + res.SummaryLine);
                        return res;
                    }
                    res.ConnState = "abl_fastboot";
                    string slRaw = RunQuickCapture(fb, "getvar current-slot", 6000);
                    if (slRaw.IndexOf("current-slot: a", StringComparison.OrdinalIgnoreCase) >= 0 || slRaw.IndexOf("current-slot:a", StringComparison.OrdinalIgnoreCase) >= 0)
                        res.CurrentSlot = "a";
                    else if (slRaw.IndexOf("current-slot: b", StringComparison.OrdinalIgnoreCase) >= 0 || slRaw.IndexOf("current-slot:b", StringComparison.OrdinalIgnoreCase) >= 0)
                        res.CurrentSlot = "b";
                    res.ConnLabel = string.IsNullOrEmpty(res.CurrentSlot) ? "ABL Fastboot" : ("Fastboot (Slot " + res.CurrentSlot + ")");
                    if (!string.IsNullOrEmpty(res.CurrentSlot) && string.IsNullOrEmpty(TryLoadSavedSlot(ctx.RepoRoot)))
                    {
                        res.AndroidSlot = res.CurrentSlot;
                        res.OppositeSlot = GetOppositeSlot(res.AndroidSlot);
                        res.SlotDetectedFromDevice = true;
                    }

                    string psD = RunQuickCapture(fb, "getvar partition-size:darwin", 6000);
                    string psV = RunQuickCapture(fb, "getvar partition-size:darwin_var", 6000);
                    bool hasD = (psD.IndexOf("partition-size:darwin:", StringComparison.OrdinalIgnoreCase) >= 0 && psD.IndexOf("FAILED", StringComparison.OrdinalIgnoreCase) < 0 && psD.IndexOf("0x0\n", StringComparison.OrdinalIgnoreCase) < 0 && !psD.Trim().EndsWith(": 0x0", StringComparison.OrdinalIgnoreCase));
                    bool hasV = (psV.IndexOf("partition-size:darwin_var:", StringComparison.OrdinalIgnoreCase) >= 0 && psV.IndexOf("FAILED", StringComparison.OrdinalIgnoreCase) < 0 && psV.IndexOf("0x0\n", StringComparison.OrdinalIgnoreCase) < 0 && !psV.Trim().EndsWith(": 0x0", StringComparison.OrdinalIgnoreCase));
                    res.HasIosInstalled = (hasD && hasV);
                    res.HasValidApfs = res.HasIosInstalled;
                    if (!res.HasIosInstalled)
                    {
                        res.BootMode = "none";
                        res.BootModeLabel = "未刷入 iOS 26";
                    }
                    else if (res.CurrentSlot == res.OppositeSlot)
                    {
                        res.BootMode = "opposite_slot";
                        res.BootModeLabel = "安卓对侧槽位 boot_" + res.OppositeSlot + " 启动";
                    }
                    else if (!string.IsNullOrEmpty(res.SavedBootMode))
                    {
                        res.BootMode = res.SavedBootMode;
                        res.BootModeLabel = (res.BootMode == "ramboot") ? "RAM-boot 内存启动" : ("安卓对侧槽位 boot_" + res.OppositeSlot + " 启动");
                    }
                    else
                    {
                        res.BootMode = "unknown";
                        res.BootModeLabel = "已刷入 iOS 26（启动方式未知）";
                    }
                    res.SummaryLine = res.ConnLabel + "  |  " + res.BootModeLabel;
                    if (log != null) log("[状态检测] " + res.SummaryLine);
                    return res;
                }
            }

            string hotPy = Path.Combine(ctx.RepoRoot, @"scripts\windows\hot.py");
            string pyPrefix;
            string pyExe = FindPythonExe(ctx.RepoRoot, out pyPrefix);
            if (File.Exists(hotPy) && !string.IsNullOrEmpty(pyExe))
            {
                string hp = RunQuickCapture(pyExe, pyPrefix + "\"" + hotPy + "\" ping", 6000);
                if (hp.IndexOf("status=0", StringComparison.Ordinal) >= 0)
                {
                    res.ConnState = "ios_running";
                    res.ConnLabel = "iOS 26 运行中 (hotd 在线)";
                    res.HasIosInstalled = true;
                    res.HasValidApfs = true;
                    res.BootMode = string.IsNullOrEmpty(res.SavedBootMode) ? "unknown" : res.SavedBootMode;
                    res.BootModeLabel = (res.BootMode == "ramboot") ? "RAM-boot 内存启动" : ((res.BootMode == "opposite_slot") ? ("对侧槽位 boot_" + res.OppositeSlot) : "iOS 26 已启动");
                    res.SummaryLine = res.ConnLabel + "  |  " + res.BootModeLabel;
                    if (log != null) log("[状态检测] " + res.SummaryLine);
                    return res;
                }
            }

            res.SummaryLine = "未检测到在线设备（支持安卓 / TWRP / Fastboot / iOS 26）";
            if (log != null) log("[状态检测] " + res.SummaryLine);
            return res;
        }

        public static int RunSelfTest(string repoRoot)
        {
            byte[] u8 = new UTF8Encoding(false).GetBytes("中文UTF8测试");
            byte[] u8bom = new UTF8Encoding(true).GetPreamble();
            byte[] u8withBom = new byte[u8bom.Length + u8.Length];
            Buffer.BlockCopy(u8bom, 0, u8withBom, 0, u8bom.Length);
            Buffer.BlockCopy(u8, 0, u8withBom, u8bom.Length, u8.Length);
            byte[] u16 = Encoding.Unicode.GetBytes("wsl: 检测到 localhost 代理配置");
            byte[] gbk = Encoding.GetEncoding(936).GetBytes("默认分发: Ubuntu-24.04");
            byte[] u16PureZh = Encoding.Unicode.GetBytes("操作成功完成。\r");
            if (DecodeSmartBytes(u8, u8.Length) != "中文UTF8测试") { Console.WriteLine("DECODE FAIL: utf8"); return 8; }
            if (DecodeSmartBytes(u8withBom, u8withBom.Length) != "中文UTF8测试") { Console.WriteLine("DECODE FAIL: utf8bom"); return 8; }
            if (DecodeSmartBytes(u16, u16.Length) != "wsl: 检测到 localhost 代理配置") { Console.WriteLine("DECODE FAIL: utf16le"); return 8; }
            if (DecodeSmartBytes(gbk, gbk.Length) != "默认分发: Ubuntu-24.04") { Console.WriteLine("DECODE FAIL: gbk"); return 8; }
            if (DecodeSmartBytes(u16PureZh, u16PureZh.Length) != "操作成功完成。") { Console.WriteLine("DECODE FAIL: utf16le-pure-zh"); return 8; }
            Console.WriteLine("DECODE SMART SELF-TEST OK (5/5)");

            string daemonSample = "* daemon not running; starting now at tcp:5037\n* daemon started successfully\ndevice";
            if (CleanAdbOutput(daemonSample) != "device")
            {
                Console.WriteLine("ADB DAEMON FILTER FAIL"); return 9;
            }
            Console.WriteLine("ADB DAEMON FILTER SELF-TEST OK");

            int nhRc = NetHelper.RunSelfTest();
            if (nhRc != 0) return nhRc;

            if (ParseWslListOutput("").NeedsInstall != true)
            {
                Console.WriteLine("WSL PARSE FAIL: empty"); return 7;
            }
            if (ParseWslListOutput("适用于 Linux 的 Windows 子系统没有已安装的分发。").NeedsInstall != true)
            {
                Console.WriteLine("WSL PARSE FAIL: zh empty"); return 7;
            }
            WslCheckResult w1 = ParseWslListOutput("  NAME STATE VERSION\n* Ubuntu-24.04 Stopped 1");
            if (!w1.HasDistro || !w1.NeedsUpgradeToV2 || w1.DefaultDistro != "Ubuntu-24.04")
            {
                Console.WriteLine("WSL PARSE FAIL: wsl1"); return 7;
            }
            if (!ParseWslListOutput("  NAME STATE VERSION\n* docker-desktop Running 2").NeedsInstall)
            {
                Console.WriteLine("WSL PARSE FAIL: docker-only"); return 7;
            }
            WslCheckResult w2 = ParseWslListOutput("  NAME STATE VERSION\n* Ubuntu-24.04 Stopped 2");
            if (!w2.HasDistro || w2.NeedsInstall || w2.NeedsUpgradeToV2 || w2.DefaultVersion != 2)
            {
                Console.WriteLine("WSL PARSE FAIL: ubuntu24 v2"); return 7;
            }
            Console.WriteLine("WSL PARSE SELF-TEST OK (5/5)");

            List<WizardStep> steps = CreateSteps();
            if (steps.Count != 11)
            {
                Console.WriteLine("SELF-TEST FAIL: expected 11 steps, got " + steps.Count);
                return 1;
            }
            if (steps[8].Id != "flash_ios")
            {
                Console.WriteLine("SELF-TEST FAIL: step 9 expected flash_ios, got " + steps[8].Id);
                return 1;
            }
            if (GetOppositeSlot("a") != "b" || GetOppositeSlot("b") != "a")
            {
                Console.WriteLine("SELF-TEST FAIL: opposite slot logic invalid");
                return 2;
            }
            string slotTmp = Path.Combine(Path.GetTempPath(), "pkr110_slot_test_" + Guid.NewGuid().ToString("N"));
            try
            {
                if (!string.IsNullOrEmpty(TryLoadSavedSlot(slotTmp)))
                {
                    Console.WriteLine("SLOT TEST FAIL: missing file should return empty");
                    return 2;
                }
                Directory.CreateDirectory(Path.Combine(slotTmp, "backups"));
                File.WriteAllText(Path.Combine(slotTmp, @"backups\android-slot.txt"), "b\r\n", Encoding.ASCII);
                if (TryLoadSavedSlot(slotTmp) != "b" || GetOppositeSlot(TryLoadSavedSlot(slotTmp)) != "a")
                {
                    Console.WriteLine("SLOT TEST FAIL: slot b should map opposite to a");
                    return 2;
                }
                Console.WriteLine("SLOT DETECTION SELF-TEST OK (empty->'', b->opp a)");
            }
            finally
            {
                try { ForceDeleteDirectory(slotTmp, null); } catch { }
            }
            WizardContext ctx = new WizardContext();
            ctx.RepoRoot = repoRoot;
            ctx.AndroidSlot = LoadSavedSlot(repoRoot);
            Console.WriteLine("SELF-TEST OK: 11 steps loaded");
            Console.WriteLine("  a -> " + GetOppositeSlot("a") + " | b -> " + GetOppositeSlot("b"));
            Console.WriteLine("  saved AndroidSlot = " + ctx.AndroidSlot + ", opposite = " + ctx.OppositeSlot());
            List<string> missing;
            WslCheckResult wslCheck;
            CheckEnvironment(ctx, delegate(string m) { Console.WriteLine("  " + m); }, out missing, out wslCheck);
            Console.WriteLine(string.Format("  wsl_check distro={0} ver={1} can_bash={2} apt={3} needs_install={4} needs_v2={5} needs_reboot={6}",
                wslCheck.DefaultDistro, wslCheck.DefaultVersion, wslCheck.CanRunBash, wslCheck.HasApt,
                wslCheck.NeedsInstall, wslCheck.NeedsUpgradeToV2, wslCheck.NeedsEnableOrReboot));
            string stPyPrefix;
            string stPy = FindPythonExe(repoRoot, out stPyPrefix);
            Console.WriteLine(string.Format("  win_python={0} fastboot_driver={1}", string.IsNullOrEmpty(stPy) ? "<missing>" : stPy, CheckFastbootDriver(null)));
            Console.WriteLine("  missing items count = " + missing.Count);
            string guide = GetAdbRootGuideText();
            if (guide.IndexOf("KernelSU", StringComparison.Ordinal) < 0
                || guide.IndexOf("Magisk", StringComparison.Ordinal) < 0
                || guide.IndexOf("APatch", StringComparison.Ordinal) < 0
                || guide.IndexOf("Shell", StringComparison.Ordinal) < 0)
            {
                Console.WriteLine("ADB ROOT GUIDE SELF-TEST FAIL: missing required manager keywords");
                return 6;
            }
            Console.WriteLine("ADB ROOT GUIDE SELF-TEST OK");
            AdbRootCheckResult rootCheck = CheckAdbRoot(ctx, delegate(string m) { Console.WriteLine("  " + m); });
            Console.WriteLine(string.Format("  adb_found={0} connected={1} has_root={2} mode={3}",
                rootCheck.AdbFound, rootCheck.DeviceConnected, rootCheck.HasRoot, rootCheck.RootMode));
            UnpackedIpswCacheInfo cache = CheckUnpackedIpswCache(ctx, delegate(string m) { Console.WriteLine("  " + m); });
            Console.WriteLine(string.Format("  ipsw_cache tree_ok={0} has_wsl_apfs={1} has_win_apfs={2} ver={3}",
                cache.HasUnpackedTree, cache.HasWslApfs, cache.HasWinApfs, cache.IosVersion));
            string cachedTwrp = FindCachedTwrp(repoRoot);
            Console.WriteLine("  twrp_cache path=" + (string.IsNullOrEmpty(cachedTwrp) ? "<none>" : Path.GetFileName(cachedTwrp)));
            PhonePullCacheInfo pullCache = CheckPhonePullCache(ctx, delegate(string m) { Console.WriteLine("  " + m); });
            Console.WriteLine(string.Format("  phone_pull_cache complete={0} fdt={1} tars={2} dev={3} slot={4}",
                pullCache.IsComplete, pullCache.HasFdt, pullCache.TarCount, pullCache.Device, pullCache.Slot));
            IosDeviceProbeResult iosProbe = ProbeIosDeviceState(ctx, null);
            Console.WriteLine(string.Format("  ios_probe state={0} slot={1} installed={2} apfs={3} mode={4} local_img={5}",
                iosProbe.ConnState, iosProbe.CurrentSlot, iosProbe.HasIosInstalled, iosProbe.HasValidApfs, iosProbe.BootMode, iosProbe.HasLocalBootImg));
            return RunCleanSelfTest();
        }
    }
}
