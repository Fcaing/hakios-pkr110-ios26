using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Threading;
using System.Windows.Forms;

namespace Pkr110Launcher
{
    public class MainForm : Form
    {
        private WizardContext ctx;
        private List<WizardStep> steps;
        private int currentIdx = 0;
        private bool busy = false;

        private ListBox stepList;
        private Label lblTitle;
        private Label lblRisk;
        private Label lblSlotBanner;
        private TextBox txtWhat;
        private TextBox txtRisk;
        private Panel optPanel;
        private RichTextBox logBox;
        private Label lblProgress;
        private ProgressBar progressBar;
        private string lastProgressStage = "";
        private int lastLoggedPct = -10;
        private Button btnRun;
        private Button btnSkip;
        private Button btnPrev;
        private Button btnNext;
        private Button btnSwitchAndroid;
        private Button btnOpenPdf;
        private Button btnOpenDisclaimer;

        public MainForm(string repoRoot)
        {
            ctx = new WizardContext();
            ctx.RepoRoot = repoRoot;
            ctx.AndroidSlot = StepEngine.LoadSavedSlot(repoRoot);
            steps = StepEngine.CreateSteps();

            Text = "一加 Ace 5 Pro (pkr110) iOS 26 一键集成安装向导 — Stage 58i";
            Size = new Size(1080, 740);
            MinimumSize = new Size(940, 650);
            StartPosition = FormStartPosition.CenterScreen;
            Font = new Font("Microsoft YaHei UI", 9f);
            BackColor = Color.FromArgb(245, 247, 250);

            BuildUI();
            RefreshStepList();
            SelectStep(0);
            AppendLog("欢迎使用一加 Ace 5 Pro (pkr110) iOS 26 一键集成向导。");
            AppendLog("安全提示：每一步执行前均需你明确阅读风险并点击同意；彻底退出恢复原厂 GPT 请运行根目录 restore-stock.cmd。");
            AppendLog("当前记录的原厂安卓槽位: Slot " + ctx.AndroidSlot + "（永久保护），对侧 iOS 槽位: Slot " + ctx.OppositeSlot());
        }

        private void BuildUI()
        {
            Panel header = new Panel();
            header.Dock = DockStyle.Top;
            header.Height = 62;
            header.BackColor = Color.FromArgb(15, 23, 42);
            Label hTitle = new Label();
            hTitle.Text = "一加 Ace 5 Pro (pkr110) iOS 26.6.2 一键安装向导";
            hTitle.ForeColor = Color.White;
            hTitle.Font = new Font("Microsoft YaHei UI", 13.5f, FontStyle.Bold);
            hTitle.Location = new Point(16, 10);
            hTitle.AutoSize = true;
            lblSlotBanner = new Label();
            lblSlotBanner.ForeColor = Color.FromArgb(125, 211, 252);
            lblSlotBanner.Font = new Font("Microsoft YaHei UI", 8.8f);
            lblSlotBanner.Location = new Point(18, 37);
            lblSlotBanner.AutoSize = true;
            lblSlotBanner.Text = "原厂安卓槽位: Slot " + ctx.AndroidSlot + "（永不覆盖） | 对侧槽位: Slot " + ctx.OppositeSlot() + " | 恢复原厂请用 restore-stock.cmd";
            header.Controls.Add(hTitle);
            header.Controls.Add(lblSlotBanner);
            Controls.Add(header);

            Panel bottom = new Panel();
            bottom.Dock = DockStyle.Bottom;
            bottom.Height = 56;
            bottom.BackColor = Color.White;
            bottom.BorderStyle = BorderStyle.FixedSingle;
            Controls.Add(bottom);
            BuildBottomButtons(bottom);

            SplitContainer split = new SplitContainer();
            split.Dock = DockStyle.Fill;
            split.SplitterDistance = 285;
            split.FixedPanel = FixedPanel.Panel1;
            Controls.Add(split);
            split.BringToFront();

            stepList = new ListBox();
            stepList.Dock = DockStyle.Fill;
            stepList.Font = new Font("Microsoft YaHei UI", 9f);
            stepList.ItemHeight = 32;
            stepList.IntegralHeight = false;
            stepList.SelectedIndexChanged += delegate {
                if (!busy && stepList.SelectedIndex >= 0 && stepList.SelectedIndex != currentIdx)
                    SelectStep(stepList.SelectedIndex);
            };
            split.Panel1.Controls.Add(stepList);
            BuildRightPanel(split.Panel2);
        }

        private void BuildBottomButtons(Panel bottom)
        {
            btnOpenPdf = new Button { Text = "PDF 指南", Location = new Point(12, 12), Size = new Size(88, 32) };
            btnOpenPdf.Click += delegate { OpenRepoFile(@"Documentation\PKR110-iOS26-Guide.pdf"); };
            btnOpenDisclaimer = new Button { Text = "免责声明", Location = new Point(106, 12), Size = new Size(88, 32) };
            btnOpenDisclaimer.Click += delegate { OpenRepoFile("DISCLAIMER.md"); };
            btnSwitchAndroid = new Button { Text = "切回原厂安卓", Location = new Point(200, 12), Size = new Size(106, 32), BackColor = Color.FromArgb(220, 252, 231) };
            btnSwitchAndroid.Click += delegate { RunQuickSwitchAndroid(); };

            btnPrev = new Button { Text = "上一步", Location = new Point(540, 12), Size = new Size(76, 32), Anchor = AnchorStyles.Top | AnchorStyles.Right };
            btnPrev.Click += delegate { if (currentIdx > 0) SelectStep(currentIdx - 1); };
            btnNext = new Button { Text = "下一步", Location = new Point(622, 12), Size = new Size(76, 32), Anchor = AnchorStyles.Top | AnchorStyles.Right };
            btnNext.Click += delegate { if (currentIdx < steps.Count - 1) SelectStep(currentIdx + 1); };
            btnSkip = new Button { Text = "跳过此步", Location = new Point(704, 12), Size = new Size(82, 32), Anchor = AnchorStyles.Top | AnchorStyles.Right };
            btnSkip.Click += delegate { steps[currentIdx].Status = StepStatus.Skipped; RefreshStepList(); if (currentIdx < steps.Count - 1) SelectStep(currentIdx + 1); };
            btnRun = new Button {
                Text = "我已知晓风险，同意执行此步", Location = new Point(794, 11), Size = new Size(260, 34),
                BackColor = Color.FromArgb(2, 132, 199), ForeColor = Color.White, FlatStyle = FlatStyle.Flat,
                Font = new Font("Microsoft YaHei UI", 9.2f, FontStyle.Bold), Anchor = AnchorStyles.Top | AnchorStyles.Right
            };
            btnRun.Click += delegate { ConfirmAndRunCurrentStep(); };

            bottom.Controls.AddRange(new Control[] { btnOpenPdf, btnOpenDisclaimer, btnSwitchAndroid, btnPrev, btnNext, btnSkip, btnRun });
        }

        private void BuildRightPanel(Control parent)
        {
            Panel topCard = new Panel { Dock = DockStyle.Top, Height = 266, Padding = new Padding(14), BackColor = Color.White };
            lblTitle = new Label { Location = new Point(14, 12), Size = new Size(540, 26), Font = new Font("Microsoft YaHei UI", 12f, FontStyle.Bold), ForeColor = Color.FromArgb(15, 23, 42) };
            lblRisk = new Label { Location = new Point(560, 13), Size = new Size(190, 24), TextAlign = ContentAlignment.MiddleCenter, ForeColor = Color.White, Font = new Font("Microsoft YaHei UI", 8.5f, FontStyle.Bold), Anchor = AnchorStyles.Top | AnchorStyles.Right };
            Label lWhat = new Label { Text = "【这一步会做什么】", Location = new Point(14, 46), AutoSize = true, Font = new Font("Microsoft YaHei UI", 8.8f, FontStyle.Bold), ForeColor = Color.FromArgb(12, 74, 110) };
            txtWhat = new TextBox { Location = new Point(14, 67), Size = new Size(736, 58), Multiline = true, ReadOnly = true, BackColor = Color.FromArgb(248, 250, 252), BorderStyle = BorderStyle.FixedSingle, ScrollBars = ScrollBars.Vertical, Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right };
            Label lRisk = new Label { Text = "【风险提示与前置要求】", Location = new Point(14, 132), AutoSize = true, Font = new Font("Microsoft YaHei UI", 8.8f, FontStyle.Bold), ForeColor = Color.FromArgb(185, 28, 28) };
            txtRisk = new TextBox { Location = new Point(14, 153), Size = new Size(736, 52), Multiline = true, ReadOnly = true, BackColor = Color.FromArgb(254, 242, 242), ForeColor = Color.FromArgb(127, 29, 29), BorderStyle = BorderStyle.FixedSingle, ScrollBars = ScrollBars.Vertical, Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right };
            optPanel = new Panel { Location = new Point(14, 212), Size = new Size(736, 46), BackColor = Color.FromArgb(241, 245, 249), Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right };
            topCard.Controls.AddRange(new Control[] { lblTitle, lblRisk, lWhat, txtWhat, lRisk, txtRisk, optPanel });

            lblProgress = new Label {
                Dock = DockStyle.Top, Height = 24, BackColor = Color.FromArgb(226, 232, 240),
                ForeColor = Color.FromArgb(15, 23, 42), Font = new Font("Microsoft YaHei UI", 8.6f, FontStyle.Bold),
                TextAlign = ContentAlignment.MiddleLeft, Padding = new Padding(10, 0, 0, 0),
                Text = "就绪 — 选择左侧步骤并点击右下角按钮开始"
            };
            progressBar = new ProgressBar { Dock = DockStyle.Top, Height = 18, Style = ProgressBarStyle.Continuous };
            logBox = new RichTextBox {
                Dock = DockStyle.Fill, ReadOnly = true, BackColor = Color.FromArgb(15, 23, 42),
                ForeColor = Color.FromArgb(226, 232, 240), Font = new Font("Consolas", 9f), BorderStyle = BorderStyle.None
            };
            parent.Controls.Add(logBox);
            parent.Controls.Add(progressBar);
            parent.Controls.Add(lblProgress);
            parent.Controls.Add(topCard);
        }

        private void RefreshStepList()
        {
            int sel = currentIdx;
            stepList.BeginUpdate();
            stepList.Items.Clear();
            foreach (WizardStep st in steps)
            {
                string tag = "[待执行]";
                if (st.Status == StepStatus.Running) tag = "[进行中]";
                else if (st.Status == StepStatus.Done) tag = "[已完成]";
                else if (st.Status == StepStatus.Skipped) tag = "[已跳过]";
                else if (st.Status == StepStatus.Failed) tag = "[失败!]";
                stepList.Items.Add(tag + " " + st.Title);
            }
            if (sel >= 0 && sel < stepList.Items.Count) stepList.SelectedIndex = sel;
            stepList.EndUpdate();
            lblSlotBanner.Text = "原厂安卓槽位: Slot " + ctx.AndroidSlot + "（永不覆盖） | 对侧槽位: Slot " + ctx.OppositeSlot() + " | 恢复原厂请用 restore-stock.cmd";
        }

        private void SelectStep(int idx)
        {
            currentIdx = idx;
            WizardStep st = steps[idx];
            lblTitle.Text = st.Title;
            lblRisk.Text = st.RiskLabel;
            lblRisk.BackColor = ColorTranslator.FromHtml(st.RiskColorHex);
            txtWhat.Text = st.WhatItDoes;
            txtRisk.Text = st.Risks;
            btnPrev.Enabled = (idx > 0);
            btnNext.Enabled = (idx < steps.Count - 1);
            if (stepList.SelectedIndex != idx) stepList.SelectedIndex = idx;
            BuildStepOptions(st.Id);
        }

        private void BuildStepOptions(string id)
        {
            optPanel.Controls.Clear();
            if (id == "dl_ipsw")
            {
                Button bPick = new Button { Text = "选择本地 .ipsw（跳过下载）", Location = new Point(10, 9), Size = new Size(190, 28) };
                Label lInfo = new Label { Text = string.IsNullOrEmpty(ctx.IpswPath) ? "默认从官方 Apple CDN 下载到 inputs\\" : ("已选: " + Path.GetFileName(ctx.IpswPath)), Location = new Point(210, 14), AutoSize = true };
                bPick.Click += delegate {
                    OpenFileDialog d = new OpenFileDialog { Filter = "iOS 固件 (*.ipsw)|*.ipsw|所有文件 (*.*)|*.*" };
                    if (d.ShowDialog() == DialogResult.OK) { ctx.IpswPath = d.FileName; lInfo.Text = "已选: " + Path.GetFileName(d.FileName); }
                };
                optPanel.Controls.Add(bPick); optPanel.Controls.Add(lInfo);
            }
            else if (id == "unpack")
            {
                if (string.IsNullOrEmpty(ctx.IpswPath))
                {
                    try
                    {
                        string inputsDir = Path.Combine(ctx.RepoRoot, "inputs");
                        if (Directory.Exists(inputsDir))
                        {
                            string[] found = Directory.GetFiles(inputsDir, "*.ipsw");
                            if (found.Length > 0) ctx.IpswPath = found[0];
                        }
                    }
                    catch { }
                }
                Button bPick = new Button { Text = "选择本地 .ipsw", Location = new Point(10, 9), Size = new Size(128, 28) };
                Label lInfo = new Label {
                    Text = string.IsNullOrEmpty(ctx.IpswPath) ? "未选择（将自动查找 inputs\\*.ipsw）" : ("IPSW: " + Path.GetFileName(ctx.IpswPath)),
                    Location = new Point(146, 14), Size = new Size(340, 20), AutoEllipsis = true
                };
                CheckBox cbApfs = new CheckBox {
                    Text = "同时组装 APFS 镜像 (-MakeApfs)", Checked = ctx.MakeApfs,
                    Location = new Point(494, 12), AutoSize = true
                };
                cbApfs.CheckedChanged += delegate { ctx.MakeApfs = cbApfs.Checked; };
                bPick.Click += delegate {
                    OpenFileDialog d = new OpenFileDialog { Filter = "iOS 固件 (*.ipsw)|*.ipsw|所有文件 (*.*)|*.*" };
                    if (d.ShowDialog() == DialogResult.OK) { ctx.IpswPath = d.FileName; lInfo.Text = "IPSW: " + Path.GetFileName(d.FileName); }
                };
                optPanel.Controls.AddRange(new Control[] { bPick, lInfo, cbApfs });
            }
            else if (id == "dl_twrp")
            {
                Button bPick = new Button { Text = "选择本地 TWRP .img", Location = new Point(10, 9), Size = new Size(148, 28) };
                Label lUrl = new Label { Text = "自定义URL:", Location = new Point(166, 14), AutoSize = true };
                TextBox tUrl = new TextBox { Text = ctx.TwrpUrl, Location = new Point(236, 11), Size = new Size(480, 24) };
                tUrl.TextChanged += delegate { ctx.TwrpUrl = tUrl.Text.Trim(); };
                bPick.Click += delegate {
                    OpenFileDialog d = new OpenFileDialog { Filter = "TWRP 镜像 (*.img)|*.img|所有文件 (*.*)|*.*" };
                    if (d.ShowDialog() == DialogResult.OK) { ctx.TwrpPath = d.FileName; tUrl.Text = d.FileName; }
                };
                optPanel.Controls.AddRange(new Control[] { bPick, lUrl, tUrl });
            }
            else if (id == "twrp")
            {
                CheckBox cb = new CheckBox { Text = "仅临时启动 TWRP（fastboot boot，推荐，不覆盖原厂 Recovery）", Checked = ctx.TwrpBootOnly, Location = new Point(12, 12), AutoSize = true };
                cb.CheckedChanged += delegate { ctx.TwrpBootOnly = cb.Checked; };
                optPanel.Controls.Add(cb);
            }
            else if (id == "shrink")
            {
                Label l = new Label { Text = "分配给 iOS 的总容量 (GiB，保留 ≥32 GiB 安卓空间):", Location = new Point(12, 14), AutoSize = true };
                NumericUpDown num = new NumericUpDown { Minimum = 32, Maximum = 512, Value = ctx.IosGib, Location = new Point(320, 11), Size = new Size(76, 24) };
                num.ValueChanged += delegate { ctx.IosGib = (int)num.Value; };
                optPanel.Controls.Add(l); optPanel.Controls.Add(num);
            }
            else if (id == "boot")
            {
                RadioButton rRam = new RadioButton { Text = "RAM-boot 内存无损测试（推荐，不动任何槽位）", Checked = ctx.UseRamBoot, Location = new Point(12, 12), AutoSize = true };
                RadioButton rOpp = new RadioButton { Text = "刷入当前安卓对侧槽位 boot_" + ctx.OppositeSlot() + "（永不动安卓 boot_" + ctx.AndroidSlot + "）", Checked = !ctx.UseRamBoot, Location = new Point(310, 12), AutoSize = true };
                rRam.CheckedChanged += delegate { ctx.UseRamBoot = rRam.Checked; };
                optPanel.Controls.Add(rRam); optPanel.Controls.Add(rOpp);
            }
            else
            {
                optPanel.Controls.Add(new Label { Text = "此步骤无需额外配置，点击右下角「我已知晓风险，同意执行此步」即可开始。", Location = new Point(12, 14), AutoSize = true, ForeColor = Color.FromArgb(71, 85, 105) });
            }
        }

        private void AppendLog(string line)
        {
            if (IsDisposed) return;
            if (InvokeRequired) { BeginInvoke(new Action<string>(AppendLog), line); return; }
            logBox.AppendText(line + Environment.NewLine);
            logBox.ScrollToCaret();
        }

        private void SetProgress(int pct)
        {
            SetProgress(pct, null);
        }

        private void SetProgress(int pct, string statusText)
        {
            if (IsDisposed) return;
            if (InvokeRequired) { BeginInvoke(new Action<int, string>(SetProgress), pct, statusText); return; }
            int clamped = Math.Max(0, Math.Min(100, pct));
            progressBar.Value = clamped;
            if (statusText != null && lblProgress != null)
            {
                lblProgress.Text = string.Format("进度 {0}%  |  {1}", clamped, statusText);
            }
        }

        private void HandleProcessOutput(string line)
        {
            if (line == null) return;
            if (line.StartsWith("[PROGRESS] ", StringComparison.Ordinal))
            {
                string body = line.Substring(11);
                int bar = body.IndexOf('|');
                int pct = 0;
                string detail = body.Trim();
                if (bar > 0)
                {
                    int.TryParse(body.Substring(0, bar).Trim(), out pct);
                    detail = body.Substring(bar + 1).Trim();
                }
                SetProgress(pct, detail);
                int colon = detail.IndexOf(':');
                string stage = colon > 0 ? detail.Substring(0, colon).Trim() : detail;
                if (stage != lastProgressStage || pct - lastLoggedPct >= 10 || pct == 100)
                {
                    lastProgressStage = stage;
                    lastLoggedPct = pct;
                    AppendLog(string.Format("[进度 {0}%] {1}", pct, detail));
                }
                return;
            }
            AppendLog(line);
        }

        private void SetBusy(bool flag)
        {
            if (IsDisposed) return;
            if (InvokeRequired) { BeginInvoke(new Action<bool>(SetBusy), flag); return; }
            busy = flag;
            btnRun.Enabled = !flag; btnSkip.Enabled = !flag; btnPrev.Enabled = !flag && currentIdx > 0; btnNext.Enabled = !flag && currentIdx < steps.Count - 1;
            stepList.Enabled = !flag; btnSwitchAndroid.Enabled = !flag;
        }

        private void ConfirmAndRunCurrentStep()
        {
            if (busy) return;
            WizardStep st = steps[currentIdx];
            string msg = "即将执行：" + st.Title + "\n\n【本步将做什么】\n" + st.WhatItDoes + "\n\n【风险与注意事项】\n" + st.Risks + "\n\n是否确认知晓上述风险并同意继续？";
            MessageBoxIcon icon = (st.Id == "shrink" || st.Id == "twrp" || (st.Id == "boot" && !ctx.UseRamBoot)) ? MessageBoxIcon.Warning : MessageBoxIcon.Information;
            if (MessageBox.Show(this, msg, "操作前风险确认", MessageBoxButtons.YesNo, icon, MessageBoxDefaultButton.Button2) != DialogResult.Yes)
            {
                AppendLog("[已取消] 用户未同意执行: " + st.Title);
                return;
            }
            SetBusy(true);
            st.Status = StepStatus.Running;
            RefreshStepList();
            lastProgressStage = "";
            lastLoggedPct = -10;
            SetProgress(0, "正在初始化: " + st.Title + " ...");
            Thread th = new Thread(delegate() {
                bool ok = false;
                try { ok = ExecuteStep(st); }
                catch (Exception ex) { AppendLog("[异常] " + ex.Message); }
                BeginInvoke(new Action(delegate() {
                    st.Status = ok ? StepStatus.Done : StepStatus.Failed;
                    SetProgress(ok ? 100 : 0, ok ? ("已完成: " + st.Title) : ("执行失败，请查看下方日志: " + st.Title));
                    SetBusy(false);
                    RefreshStepList();
                    SelectStep(currentIdx);
                    if (ok && currentIdx < steps.Count - 1)
                        AppendLog("[完成] " + st.Title + " 执行成功，可点击「下一步」继续。");
                }));
            });
            th.IsBackground = true;
            th.Start();
        }

        private bool ExecuteStep(WizardStep st)
        {
            AppendLog("\n========== 开始: " + st.Title + " ==========");
            string id = st.Id;
            if (id == "env")
            {
                List<string> missing;
                StepEngine.CheckEnvironment(ctx, AppendLog, out missing);
                if (missing.Count == 0) { AppendLog("[OK] 所有基础环境已就绪！"); return true; }
                string mText = "检测到以下缺失项：\n- " + string.Join("\n- ", missing.ToArray()) + "\n\n是否同意自动联网下载/安装缺失组件（platform-tools / WSL 依赖）？";
                DialogResult dr = DialogResult.No;
                Invoke(new Action(delegate { dr = MessageBox.Show(this, mText, "安装缺失环境确认", MessageBoxButtons.YesNo, MessageBoxIcon.Question); }));
                if (dr != DialogResult.Yes) { AppendLog("[提示] 用户拒绝自动安装。"); return false; }
                if (StepEngine.FindTool(ctx.RepoRoot, "adb.exe") == null)
                    StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\pull-phone.ps1", "-AutoDownloadPlatformTools -DryRun", AppendLog, false);
                return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\build-pkr110.ps1", "-Target deps", AppendLog, false) == 0;
            }
            if (id == "backup")
            {
                StepEngine.DetectPhoneInfo(ctx, AppendLog);
                return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\partition-pkr110.ps1", "-Mode backup -AutoDownloadPlatformTools", AppendLog, true) == 0;
            }
            if (id == "dl_ipsw")
            {
                if (!string.IsNullOrEmpty(ctx.IpswPath) && File.Exists(ctx.IpswPath)) { AppendLog("[跳过下载] 使用本地 IPSW: " + ctx.IpswPath); return true; }
                RemoteAssetInfo info = NetHelper.QueryIpswInfo();
                if (info == null) { AppendLog("[错误] 无法从 api.ipsw.me 查询 23G90，请手动下载后点「选择本地 .ipsw」。"); return false; }
                string dest = Path.Combine(ctx.RepoRoot, @"inputs\" + info.Name);
                AppendLog(string.Format("已找到: {0} ({1:0.00} GiB) -> {2}", info.Name, info.SizeBytes / 1073741824.0, dest));
                NetHelper.DownloadFile(info.Url, dest, delegate(long d, long t) {
                    if (t > 0)
                    {
                        int p = (int)(d * 100 / t);
                        SetProgress(p, string.Format("正在下载 {0}: {1:0.0}/{2:0.0} MB", info.Name, d / 1048576.0, t / 1048576.0));
                    }
                }, AppendLog);
                ctx.IpswPath = dest;
                return true;
            }
            if (id == "unpack")
            {
                string ipswArg = string.IsNullOrEmpty(ctx.IpswPath) ? "" : ("-Ipsw \"" + ctx.IpswPath + "\" ");
                string apfsArg = ctx.MakeApfs ? "-MakeApfs" : "";
                return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\unpack-ipsw.ps1", ipswArg + apfsArg, HandleProcessOutput, false) == 0;
            }
            return ExecuteStepPart2(st);
        }

        private bool ExecuteStepPart2(WizardStep st)
        {
            string id = st.Id;
            if (id == "dl_twrp")
            {
                if (!string.IsNullOrEmpty(ctx.TwrpPath) && File.Exists(ctx.TwrpPath)) { AppendLog("[跳过下载] 使用本地 TWRP: " + ctx.TwrpPath); return true; }
                string url = ctx.TwrpUrl;
                string destName = "twrp-pkr110-android" + (string.IsNullOrEmpty(ctx.AndroidVersion) ? "stock" : ctx.AndroidVersion) + ".img";
                if (string.IsNullOrEmpty(url))
                {
                    RemoteAssetInfo tw = NetHelper.QueryTwrpRelease(ctx.AndroidVersion);
                    if (tw == null) { AppendLog("[提示] 暂未在预设源检索到匹配安卓 " + ctx.AndroidVersion + " 的 TWRP 成品。请在上方填入下载 URL 或点「选择本地 TWRP .img」。"); return false; }
                    url = tw.Url;
                    destName = tw.Name;
                    AppendLog("匹配到 TWRP: " + tw.Name + " (" + tw.Note + ")");
                }
                else if (File.Exists(url)) { ctx.TwrpPath = url; return true; }
                string dest = Path.Combine(ctx.RepoRoot, @"inputs\" + destName);
                NetHelper.DownloadFile(url, dest, delegate(long d, long t) {
                    if (t > 0)
                    {
                        int p = (int)(d * 100 / t);
                        SetProgress(p, string.Format("正在下载 {0}: {1:0.0}/{2:0.0} MB", destName, d / 1048576.0, t / 1048576.0));
                    }
                }, AppendLog);
                ctx.TwrpPath = dest;
                return true;
            }
            if (id == "pull")
                return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\pull-phone.ps1", "-AutoDownloadPlatformTools", AppendLog, false) == 0;
            if (id == "twrp")
            {
                string tArg = string.IsNullOrEmpty(ctx.TwrpPath) ? "" : ("-TwrpImage \"" + ctx.TwrpPath + "\" ");
                string bArg = ctx.TwrpBootOnly ? "-BootOnly " : "";
                bool ok = StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\flash-pkr110.ps1", "-Mode flash-twrp -FromAdb -AutoDownloadPlatformTools " + tArg + bArg + "-AndroidSlot " + ctx.AndroidSlot, AppendLog, !ctx.TwrpBootOnly) == 0;
                if (ok) Invoke(new Action(delegate { MessageBox.Show(this, "手机正在进入 TWRP！\n进入后请先：\n1. 输入锁屏密码解密并读写挂载 /data\n2. 在挂载菜单关闭 MTP\n然后再执行第 8 步无损缩容！", "TWRP 操作提示", MessageBoxButtons.OK, MessageBoxIcon.Information); }));
                return ok;
            }
            if (id == "shrink")
                return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\partition-pkr110.ps1", "-Mode partition -IosGib " + ctx.IosGib + " -AutoDownloadPlatformTools", AppendLog, true) == 0;
            if (id == "build")
            {
                if (StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\build-pkr110.ps1", "-Target uefi", AppendLog, false) != 0) return false;
                if (StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\build-pkr110.ps1", "-Target userland", AppendLog, false) != 0) return false;
                return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\build-pkr110.ps1", "-Target all", AppendLog, false) == 0;
            }
            if (id == "boot")
            {
                if (ctx.UseRamBoot)
                    return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\flash-pkr110.ps1", "-Mode ramboot -FromAdb -AutoDownloadPlatformTools -AndroidSlot " + ctx.AndroidSlot, AppendLog, false) == 0;
                return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\flash-pkr110.ps1", "-Mode flash-opposite -FromAdb -AutoDownloadPlatformTools -AndroidSlot " + ctx.AndroidSlot, AppendLog, true) == 0;
            }
            return false;
        }

        private void RunQuickSwitchAndroid()
        {
            string msg = "即将把活动槽位切回原厂安卓 Slot " + ctx.AndroidSlot + " 并重启（不会刷写任何镜像）。\n确认手机处于 Fastboot 模式后点「是」继续。";
            if (MessageBox.Show(this, msg, "切回原厂安卓确认", MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes) return;
            SetBusy(true);
            Thread th = new Thread(delegate() {
                StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\flash-pkr110.ps1", "-Mode switch-android -AndroidSlot " + ctx.AndroidSlot + " -AutoDownloadPlatformTools", AppendLog, false);
                SetBusy(false);
            });
            th.IsBackground = true;
            th.Start();
        }

        private void OpenRepoFile(string relPath)
        {
            string p = Path.Combine(ctx.RepoRoot, relPath);
            if (!File.Exists(p)) { MessageBox.Show(this, "未找到文件: " + p, "提示", MessageBoxButtons.OK, MessageBoxIcon.Warning); return; }
            try { Process.Start(p); } catch (Exception ex) { MessageBox.Show(this, "无法打开: " + ex.Message); }
        }
    }
}
