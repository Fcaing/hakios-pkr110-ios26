using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Text;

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
        public string AndroidVersion = "";
        public string DeviceCode = "";
        public string IpswPath = "";
        public string IpswUrl = "";
        public string TwrpPath = "";
        public string TwrpUrl = "";
        public bool TwrpBootOnly = true;
        public bool MakeApfs = true;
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
                WhatItDoes = "自动检测 WSL2 (Ubuntu-24.04, VERSION 2)、adb/fastboot (platform-tools)、WSL 内 clang-19 / 7z(≥23) / gcc-aarch64-linux-gnu / unzip 以及剩余磁盘空间（建议 ≥40 GB）。若缺失会在征得你同意后自动联网下载安装。",
                Risks = "仅修改电脑开发环境，不接触手机任何分区。下载依赖需要访问 Google / GitHub / Ubuntu 源，建议保持网络畅通。"
            });
            list.Add(new WizardStep {
                Index = 2, Id = "backup", Title = "2. 识别安卓槽位并只读备份原厂 GPT",
                RiskLabel = "极低风险（100% 只读）", RiskColorHex = "#16a34a",
                WhatItDoes = "通过 ADB 自动识别手机机型、当前安卓版本、当前安卓所在槽位（a 或 b，写入 backups\\android-slot.txt），并 100% 只读备份 /dev/block/sda 主/备 GPT 与 persist、modemst1/2、fsg、fsc 校准分区及 SHA256SUMS.txt。",
                Risks = "纯只读操作，不会向手机写入任何字节。请确保已开启 USB 调试并授予 Shell Root 权限，完成后建议将 backups\\ 额外拷贝到 U 盘双份保存。"
            });
            list.Add(new WizardStep {
                Index = 3, Id = "dl_ipsw", Title = "3. 下载 iOS 26.6.2 (23G90) IPSW",
                RiskLabel = "无风险（仅下载）", RiskColorHex = "#16a34a",
                WhatItDoes = "查询官方 Apple CDN 获取 iOS 26.6.2 (23G90) IPSW 链接，并支持断点续传下载到 inputs\\ 目录；如果你本地已有 .ipsw，也可直接点「选择本地文件」跳过下载。",
                Risks = "文件体积约 10.7 GB，请确保硬盘空间充足；本工具仅从官方地址下载，仓库本身不分发任何 Apple 专有文件。"
            });
            list.Add(new WizardStep {
                Index = 4, Id = "unpack", Title = "4. 解密并解包 IPSW（组装 APFS）",
                RiskLabel = "无风险（离线处理）", RiskColorHex = "#0284c7",
                WhatItDoes = "调用 scripts\\windows\\unpack-ipsw.ps1 解析 BuildManifest.plist、通过 ipsw/aea-key.py 解密 .aea 载荷、7z 解包系统卷并使用 mkapfs.py 组装 root-pkr110.apfs。",
                Risks = "仅在电脑硬盘操作，不碰手机。解密 .aea 时需要联网访问 Apple 公钥接口 wkms-public.apple.com，请预留至少 35 GB 临时空间。"
            });
            list.Add(new WizardStep {
                Index = 5, Id = "dl_twrp", Title = "5. 下载匹配当前安卓版本的 TWRP",
                RiskLabel = "低风险（仅下载）", RiskColorHex = "#0284c7",
                WhatItDoes = "根据步骤 2 识别到的当前安卓大版本，从 GitHub Releases 检索适配 OnePlus Ace 5 Pro (pkr110 / sm87xx) 的 TWRP 镜像并下载到 inputs\\；也支持手动输入 URL 或选择本地 twrp.img。",
                Risks = "请务必核对下载的 TWRP 版本是否适配你当前安装的 ColorOS/安卓版本；版本不匹配可能导致无法解密 /data。"
            });
            list.Add(new WizardStep {
                Index = 6, Id = "pull", Title = "6. 只读提取手机固件与设备树 (FDT)",
                RiskLabel = "极低风险（100% 只读）", RiskColorHex = "#16a34a",
                WhatItDoes = "调用 scripts\\windows\\pull-phone.ps1 通过 Root ADB 只读导出 /sys/firmware/fdt -> inputs\\pkr110.fdt、当前活动槽位 boot/uefi/xbl 与固件目录到 inputs\\phone-pull\\。",
                Risks = "100% 只读，不修改任何分区。提取的文件归属一加/高通与你本人设备，严禁上传或公开分享。"
            });
            list.Add(new WizardStep {
                Index = 7, Id = "twrp", Title = "7. 重启进 Fastboot 并刷入/启动 TWRP",
                RiskLabel = "中风险（操作 Recovery）", RiskColorHex = "#d97706",
                WhatItDoes = "重启手机进入 ABL Fastboot，按你的选择执行：① 仅临时 fastboot boot 启动 TWRP（默认推荐，不覆盖原厂 Recovery）；或 ② 刷入当前安卓槽位的 recovery_<安卓槽位> 并重启进入 TWRP。",
                Risks = "若选择刷入 recovery 分区会替换原厂 Recovery。进入 TWRP 后请手动输入锁屏密码解密 /data 并在挂载菜单关闭 MTP，再继续下一步。"
            });
            list.Add(new WizardStep {
                Index = 8, Id = "shrink", Title = "8. TWRP 在线无损缩容 userdata 并建分区",
                RiskLabel = "高风险（修改 GPT）", RiskColorHex = "#dc2626",
                WhatItDoes = "在已解密且关闭 MTP 的 TWRP 中编译并推送静态 AArch64 f2fs-shrink，调用内核 F2FS_IOC_RESIZE_FS 在线无损缩容（保留安卓全部应用与数据无需格式化），干净卸载 /data 后立即写入新 GPT 创建 darwin / darwin_var / darwin_nvram（1 MiB 对齐、安卓保底 ≥32 GiB）。",
                Risks = "正常 TWRP 流程保留安卓数据无需格式化；但写入 GPT 期间断电、松线或 TWRP 内核不兼容仍可能导致数据损坏甚至 UFS 变砖！请确保电量 ≥60% 且已双份保存原厂 GPT 备份。"
            });
            list.Add(new WizardStep {
                Index = 9, Id = "build", Title = "9. 编译 BootShim、Userland、XNU 内核与镜像",
                RiskLabel = "无风险（本地编译）", RiskColorHex = "#0284c7",
                WhatItDoes = "调用 scripts\\windows\\build-pkr110.ps1 依次执行 uefi（256 B BootShim.bin）、userland（11 个核心 ARM64 工具及 libmetal_compat.dylib）和 all（xnuloader + ath12k.o + usbcdc + XNU 12377 内核 + 打包 96 MiB 镜像）。",
                Risks = "纯本地 WSL2 编译，不碰手机。首次冷构建可能耗时 15–30 分钟并占用较多磁盘空间。"
            });
            list.Add(new WizardStep {
                Index = 10, Id = "boot", Title = "10. 启动测试（RAM-boot 或刷入安卓对侧槽位）",
                RiskLabel = "低/中风险（可选模式）", RiskColorHex = "#d97706",
                WhatItDoes = "默认首选 RAM-boot（fastboot boot，不动任何分区，长按电源键重启即回安卓）。也可选择刷入当前安卓系统的对侧槽位（例如安卓在 a 则刷 boot_b，安卓在 b 则刷 boot_a），绝不写死 B 分区、绝不修改原厂安卓槽位。",
                Risks = "RAM-boot 无分区风险；若选择刷入对侧槽位，会覆盖 boot_<对侧槽位> 并切换默认启动槽位。如需彻底退出并恢复原厂 GPT，请关闭本程序后双击根目录独立脚本 restore-stock.cmd。"
            });
            return list;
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
                psi.StandardOutputEncoding = Encoding.UTF8;
                psi.StandardErrorEncoding = Encoding.UTF8;
                try { psi.EnvironmentVariables["WSL_UTF8"] = "1"; } catch { }
                try { psi.EnvironmentVariables["PYTHONUNBUFFERED"] = "1"; } catch { }
            }
            using (Process proc = new Process())
            {
                proc.StartInfo = psi;
                if (!showWindow)
                {
                    proc.OutputDataReceived += delegate(object s, DataReceivedEventArgs e) {
                        if (e.Data != null && onLog != null) onLog(e.Data);
                    };
                    proc.ErrorDataReceived += delegate(object s, DataReceivedEventArgs e) {
                        if (e.Data != null && onLog != null) onLog(e.Data);
                    };
                }
                proc.Start();
                if (!showWindow)
                {
                    proc.BeginOutputReadLine();
                    proc.BeginErrorReadLine();
                }
                proc.WaitForExit();
                return proc.ExitCode;
            }
        }

        public static int RunPowerShellScript(string repoRoot, string scriptRelPath, string psArgs, Action<string> onLog, bool interactive)
        {
            string full = Path.Combine(repoRoot, scriptRelPath);
            string args = "-NoProfile -ExecutionPolicy Bypass -File \"" + full + "\" " + psArgs;
            if (interactive)
            {
                return RunProcess("cmd.exe", "/c chcp 65001 >nul & powershell.exe " + args + " & pause", repoRoot, onLog, true);
            }
            return RunProcess("powershell.exe", args, repoRoot, onLog, false);
        }

        public static string CaptureCommand(string fileName, string arguments)
        {
            StringBuilder sb = new StringBuilder();
            try
            {
                RunProcess(fileName, arguments, null, delegate(string line) { sb.AppendLine(line); }, false);
            }
            catch { }
            return sb.ToString().Trim();
        }

        public static string LoadSavedSlot(string repoRoot)
        {
            string p = Path.Combine(repoRoot, @"backups\android-slot.txt");
            if (File.Exists(p))
            {
                string s = File.ReadAllText(p, Encoding.ASCII).Trim().ToLower();
                if (s == "a" || s == "b") return s;
            }
            return "a";
        }

        public static void CheckEnvironment(WizardContext ctx, Action<string> onLog, out List<string> missing)
        {
            missing = new List<string>();
            onLog("=== 开始检查本地开发环境 ===");

            string wslOut = CaptureCommand("wsl.exe", "-l -v").Replace("\0", "");
            if (string.IsNullOrEmpty(wslOut))
            {
                missing.Add("WSL2 (Ubuntu-24.04)");
                onLog("[缺失] 未检测到 WSL2。");
            }
            else
            {
                onLog("[正常] 已检测到 WSL 发行版列表。");
                if (wslOut.IndexOf("2", StringComparison.Ordinal) < 0)
                    missing.Add("WSL2 版本升级（当前疑似为 WSL1）");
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

            try
            {
                DriveInfo di = new DriveInfo(Path.GetPathRoot(Path.GetFullPath(ctx.RepoRoot)));
                long freeGb = di.AvailableFreeSpace / (1024L * 1024L * 1024L);
                onLog(string.Format("[磁盘] 当前盘剩余可用空间: {0} GiB（建议 ≥40 GiB）", freeGb));
                if (freeGb < 40) missing.Add("磁盘剩余空间不足 40 GiB（当前 " + freeGb + " GiB）");
            }
            catch { }

            string[] wslTools = new string[] { "clang-19", "7z", "aarch64-linux-gnu-gcc", "unzip", "python3", "gcc" };
            foreach (string t in wslTools)
            {
                int rc = -1;
                try { rc = RunProcess("wsl.exe", "-- which " + t, ctx.RepoRoot, null, false); } catch { }
                if (rc == 0) onLog("[正常] WSL 工具: " + t);
                else { missing.Add("WSL 工具: " + t); onLog("[缺失] WSL 工具: " + t); }
            }
        }

        public static void DetectPhoneInfo(WizardContext ctx, Action<string> onLog)
        {
            string adb = FindTool(ctx.RepoRoot, "adb.exe");
            if (adb == null) return;
            string state = CaptureCommand(adb, "get-state");
            if (state != "device" && state != "recovery") return;
            string dev = CaptureCommand(adb, "shell getprop ro.product.device");
            string ver = CaptureCommand(adb, "shell getprop ro.build.version.release");
            string sfx = CaptureCommand(adb, "shell getprop ro.boot.slot_suffix").ToLower();
            if (!string.IsNullOrEmpty(dev)) ctx.DeviceCode = dev;
            if (!string.IsNullOrEmpty(ver)) ctx.AndroidVersion = ver;
            if (sfx == "_a" || sfx == "_b")
            {
                ctx.AndroidSlot = sfx.TrimStart('_');
                string dir = Path.GetDirectoryName(ctx.SlotRecordPath());
                if (!Directory.Exists(dir)) Directory.CreateDirectory(dir);
                File.WriteAllText(ctx.SlotRecordPath(), ctx.AndroidSlot, Encoding.ASCII);
            }
            onLog(string.Format("[设备信息] 机型={0}, 安卓版本={1}, 安卓槽位=Slot {2}, iOS 对侧槽位=Slot {3}",
                ctx.DeviceCode, ctx.AndroidVersion, ctx.AndroidSlot, ctx.OppositeSlot()));
        }

        public static int RunSelfTest(string repoRoot)
        {
            List<WizardStep> steps = CreateSteps();
            if (steps.Count != 10)
            {
                Console.WriteLine("SELF-TEST FAIL: expected 10 steps, got " + steps.Count);
                return 1;
            }
            if (GetOppositeSlot("a") != "b" || GetOppositeSlot("b") != "a")
            {
                Console.WriteLine("SELF-TEST FAIL: opposite slot logic invalid");
                return 2;
            }
            WizardContext ctx = new WizardContext();
            ctx.RepoRoot = repoRoot;
            ctx.AndroidSlot = LoadSavedSlot(repoRoot);
            Console.WriteLine("SELF-TEST OK: 10 steps loaded");
            Console.WriteLine("  a -> " + GetOppositeSlot("a") + " | b -> " + GetOppositeSlot("b"));
            Console.WriteLine("  saved AndroidSlot = " + ctx.AndroidSlot + ", opposite = " + ctx.OppositeSlot());
            List<string> missing;
            CheckEnvironment(ctx, delegate(string m) { Console.WriteLine("  " + m); }, out missing);
            Console.WriteLine("  missing items count = " + missing.Count);
            return 0;
        }
    }
}
