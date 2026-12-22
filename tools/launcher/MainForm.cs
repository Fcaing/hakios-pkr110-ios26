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
        private Button btnCleanAll;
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
            btnOpenPdf = new Button { Text = "PDF 指南", Location = new Point(12, 12), Size = new Size(78, 32) };
            btnOpenPdf.Click += delegate { OpenRepoFile(@"Documentation\PKR110-iOS26-Guide.pdf"); };
            btnOpenDisclaimer = new Button { Text = "免责声明", Location = new Point(96, 12), Size = new Size(78, 32) };
            btnOpenDisclaimer.Click += delegate { OpenRepoFile("DISCLAIMER.md"); };
            btnSwitchAndroid = new Button { Text = "切回原厂安卓", Location = new Point(180, 12), Size = new Size(98, 32), BackColor = Color.FromArgb(220, 252, 231) };
            btnSwitchAndroid.Click += delegate { RunQuickSwitchAndroid(); };
            btnCleanAll = new Button {
                Text = "一键清除所有", Location = new Point(284, 12), Size = new Size(104, 32),
                BackColor = Color.FromArgb(254, 226, 226), ForeColor = Color.FromArgb(185, 28, 28),
                FlatStyle = FlatStyle.Flat, Font = new Font("Microsoft YaHei UI", 8.8f, FontStyle.Bold)
            };
            btnCleanAll.Click += delegate { RunCleanAll(); };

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

            bottom.Controls.AddRange(new Control[] { btnOpenPdf, btnOpenDisclaimer, btnSwitchAndroid, btnCleanAll, btnPrev, btnNext, btnSkip, btnRun });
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
                bool hasLocalUnpackMeta = File.Exists(Path.Combine(ctx.RepoRoot, @"out\ipsw-unpacked\UNPACK_LOCATION.txt"));
                Button bPick = new Button { Text = "选择本地 .ipsw", Location = new Point(10, 9), Size = new Size(122, 28) };
                Label lInfo = new Label {
                    Text = string.IsNullOrEmpty(ctx.IpswPath)
                        ? (hasLocalUnpackMeta ? "检测到本地解包缓存（将自动复用）" : "未选（优先沿用本地缓存）")
                        : (hasLocalUnpackMeta ? ("有缓存 | " + Path.GetFileName(ctx.IpswPath)) : ("IPSW: " + Path.GetFileName(ctx.IpswPath))),
                    Location = new Point(138, 14), Size = new Size(278, 20), AutoEllipsis = true,
                    ForeColor = hasLocalUnpackMeta ? Color.FromArgb(22, 101, 52) : Color.FromArgb(15, 23, 42)
                };
                CheckBox cbApfs = new CheckBox {
                    Text = "同时组装 APFS 镜像", Checked = ctx.MakeApfs,
                    Location = new Point(422, 12), AutoSize = true
                };
                CheckBox cbForce = new CheckBox {
                    Text = "强制重解（忽略缓存）", Checked = ctx.ForceUnpackIpsw,
                    Location = new Point(574, 12), AutoSize = true
                };
                cbApfs.CheckedChanged += delegate { ctx.MakeApfs = cbApfs.Checked; };
                cbForce.CheckedChanged += delegate { ctx.ForceUnpackIpsw = cbForce.Checked; };
                bPick.Click += delegate {
                    OpenFileDialog d = new OpenFileDialog { Filter = "iOS 固件 (*.ipsw)|*.ipsw|所有文件 (*.*)|*.*" };
                    if (d.ShowDialog() == DialogResult.OK) { ctx.IpswPath = d.FileName; lInfo.Text = "IPSW: " + Path.GetFileName(d.FileName); }
                };
                optPanel.Controls.AddRange(new Control[] { bPick, lInfo, cbApfs, cbForce });
            }
            else if (id == "dl_twrp")
            {
                if (string.IsNullOrEmpty(ctx.TwrpPath) || !File.Exists(ctx.TwrpPath))
                {
                    string cachedTwrp = StepEngine.FindCachedTwrp(ctx.RepoRoot);
                    if (!string.IsNullOrEmpty(cachedTwrp)) ctx.TwrpPath = cachedTwrp;
                }
                bool hasTwrp = !string.IsNullOrEmpty(ctx.TwrpPath) && File.Exists(ctx.TwrpPath);
                bool hasBuiltIn = !string.IsNullOrEmpty(StepEngine.FindBuiltInTwrpArchive(ctx.RepoRoot));
                Button bPick = new Button { Text = "选择本地 TWRP .img", Location = new Point(10, 9), Size = new Size(142, 28) };
                Label lUrl = new Label {
                    Text = hasTwrp
                        ? ("已复用: " + Path.GetFileName(ctx.TwrpPath))
                        : (hasBuiltIn ? "已内置离线 TWRP（无需下载）" : "自定义URL:"),
                    Location = new Point(158, 14), Size = new Size(220, 20), AutoEllipsis = true,
                    ForeColor = (hasTwrp || hasBuiltIn) ? Color.FromArgb(22, 101, 52) : Color.FromArgb(15, 23, 42)
                };
                TextBox tUrl = new TextBox { Text = ctx.TwrpUrl, Location = new Point(382, 11), Size = new Size(224, 24) };
                tUrl.TextChanged += delegate { ctx.TwrpUrl = tUrl.Text.Trim(); };
                CheckBox cbForce = new CheckBox {
                    Text = hasBuiltIn ? "强制重新解压" : "强制重新下载", Checked = ctx.ForceDownloadTwrp,
                    Location = new Point(614, 12), AutoSize = true
                };
                cbForce.CheckedChanged += delegate { ctx.ForceDownloadTwrp = cbForce.Checked; };
                bPick.Click += delegate {
                    OpenFileDialog d = new OpenFileDialog { Filter = "TWRP 镜像 (*.img)|*.img|所有文件 (*.*)|*.*" };
                    if (d.ShowDialog() == DialogResult.OK)
                    {
                        ctx.TwrpPath = d.FileName;
                        ctx.ForceDownloadTwrp = false;
                        BuildStepOptions("dl_twrp");
                    }
                };
                optPanel.Controls.AddRange(new Control[] { bPick, lUrl, tUrl, cbForce });
            }
            else if (id == "pull")
            {
                PhonePullCacheInfo pc = StepEngine.CheckPhonePullCache(ctx, null);
                Label lInfo = new Label {
                    Text = pc.IsComplete
                        ? string.Format("已检测到本地提取缓存（{0} {1}, {2} 个固件包），将直接复用", string.IsNullOrEmpty(pc.Device) ? "pkr110" : pc.Device, pc.Slot, pc.TarCount)
                        : "未检测到完整提取缓存，执行时将通过 Root ADB 只读拉取",
                    Location = new Point(12, 14), Size = new Size(510, 20), AutoEllipsis = true,
                    ForeColor = pc.IsComplete ? Color.FromArgb(22, 101, 52) : Color.FromArgb(71, 85, 105)
                };
                CheckBox cbForce = new CheckBox {
                    Text = "强制重新提取（忽略缓存）", Checked = ctx.ForcePullPhone,
                    Location = new Point(536, 12), AutoSize = true
                };
                cbForce.CheckedChanged += delegate { ctx.ForcePullPhone = cbForce.Checked; };
                optPanel.Controls.AddRange(new Control[] { lInfo, cbForce });
            }
            else if (id == "twrp")
            {
                if (string.IsNullOrEmpty(ctx.TwrpPath) || !File.Exists(ctx.TwrpPath))
                {
                    try
                    {
                        string inputsDir = Path.Combine(ctx.RepoRoot, "inputs");
                        if (Directory.Exists(inputsDir))
                        {
                            string[] found = Directory.GetFiles(inputsDir, "*twrp*.img");
                            if (found.Length > 0) ctx.TwrpPath = found[0];
                        }
                    }
                    catch { }
                }
                bool kernelLess = StepEngine.IsKernelLessRecoveryImage(ctx.TwrpPath);
                if (kernelLess) ctx.TwrpBootOnly = false;

                Button bPick = new Button { Text = "选择本地 TWRP .img", Location = new Point(10, 9), Size = new Size(138, 28) };
                CheckBox cb = new CheckBox {
                    Text = kernelLess
                        ? ("检测到 GKI 2.0 recovery 镜像（无内核），将自动备份原厂 recovery 后刷入 recovery_" + ctx.AndroidSlot)
                        : "仅临时启动 TWRP（fastboot boot，仅限带内核的 TWRP 镜像）",
                    Checked = ctx.TwrpBootOnly,
                    Enabled = !kernelLess,
                    Location = new Point(158, 12),
                    AutoSize = true
                };
                cb.CheckedChanged += delegate { ctx.TwrpBootOnly = cb.Checked; };
                bPick.Click += delegate {
                    OpenFileDialog d = new OpenFileDialog { Filter = "TWRP 镜像 (*.img)|*.img|所有文件 (*.*)|*.*" };
                    if (d.ShowDialog() == DialogResult.OK)
                    {
                        ctx.TwrpPath = d.FileName;
                        BuildStepOptions("twrp");
                    }
                };
                optPanel.Controls.AddRange(new Control[] { bPick, cb });
            }
            else if (id == "shrink")
            {
                Label l = new Label { Text = "分配给 iOS 的总容量 (GiB，保留 ≥32 GiB 安卓空间):", Location = new Point(12, 14), AutoSize = true };
                NumericUpDown num = new NumericUpDown { Minimum = 32, Maximum = 512, Value = ctx.IosGib, Location = new Point(320, 11), Size = new Size(76, 24) };
                num.ValueChanged += delegate { ctx.IosGib = (int)num.Value; };
                optPanel.Controls.Add(l); optPanel.Controls.Add(num);
            }
            else if (id == "flash_ios")
            {
                Label lInfo = new Label {
                    Text = "默认检测 darwin / darwin_var 已有有效 APFS 时自动跳过，保护现有 iOS 数据",
                    Location = new Point(12, 14), Size = new Size(490, 20), AutoEllipsis = true,
                    ForeColor = Color.FromArgb(22, 101, 52)
                };
                CheckBox cbForce = new CheckBox {
                    Text = "强制重写 iOS 分区（清空现有 iOS 数据）", Checked = ctx.ForceFlashIosPartitions,
                    Location = new Point(508, 12), AutoSize = true
                };
                cbForce.CheckedChanged += delegate { ctx.ForceFlashIosPartitions = cbForce.Checked; };
                optPanel.Controls.AddRange(new Control[] { lInfo, cbForce });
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
            if (btnCleanAll != null) btnCleanAll.Enabled = !flag;
        }

        private void ConfirmAndRunCurrentStep()
        {
            if (busy) return;
            WizardStep st = steps[currentIdx];
            string msg = "即将执行：" + st.Title + "\n\n【本步将做什么】\n" + st.WhatItDoes + "\n\n【风险与注意事项】\n" + st.Risks + "\n\n是否确认知晓上述风险并同意继续？";
            MessageBoxIcon icon = (st.Id == "shrink" || st.Id == "flash_ios" || st.Id == "twrp" || (st.Id == "boot" && !ctx.UseRamBoot)) ? MessageBoxIcon.Warning : MessageBoxIcon.Information;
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
                if (StepEngine.FindTool(ctx.RepoRoot, "adb.exe") == null)
                {
                    AppendLog("[提示] 未检测到 adb.exe，正在自动下载 platform-tools ...");
                    StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\pull-phone.ps1", "-AutoDownloadPlatformTools -DryRun", AppendLog, false);
                }
                SetProgress(15, "正在检测 ADB 连接与 Root 权限...");
                AdbRootCheckResult rootCheck = StepEngine.CheckAdbRoot(ctx, AppendLog);
                if (!rootCheck.AdbFound)
                {
                    Invoke(new Action(delegate {
                        MessageBox.Show(this, "未找到 adb.exe，请先执行步骤 1 安装 Android platform-tools。", "缺少 ADB 工具", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    }));
                    return false;
                }
                if (!rootCheck.DeviceConnected)
                {
                    string devMsg = "未检测到已授权的 ADB 设备（" + rootCheck.Detail + "）。\n\n请按以下步骤检查：\n1. 用数据线连接手机与电脑（选择「传输文件」或保持默认）；\n2. 在手机「开发者选项」中开启「USB 调试」；\n3. 若手机弹出「是否允许 USB 调试」，请勾选一律允许并点击确定；\n4. 完成后重新点击执行步骤 2。";
                    AppendLog("[提示] " + rootCheck.Detail);
                    Invoke(new Action(delegate {
                        MessageBox.Show(this, devMsg, "未检测到已授权的 ADB 设备", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    }));
                    return false;
                }
                if (!rootCheck.HasRoot)
                {
                    string guide = StepEngine.GetAdbRootGuideText();
                    AppendLog("=== 未获得 ADB Root 权限，已暂停步骤 2 ===");
                    AppendLog(guide);
                    Invoke(new Action(delegate {
                        MessageBox.Show(this, guide, "未获得 ADB Root 权限 — 请先开启", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    }));
                    return false;
                }
                AppendLog("[OK] ADB Root 权限检测通过（模式: " + rootCheck.RootMode + "，uid=0）。");
                SetProgress(35, "已获得 ADB Root 权限，正在识别槽位并只读备份 GPT...");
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
                if (!ctx.ForceUnpackIpsw)
                {
                    SetProgress(5, "正在检查本地是否已有解密解包过的 IPSW 缓存...");
                    UnpackedIpswCacheInfo cache = StepEngine.CheckUnpackedIpswCache(ctx, AppendLog);
                    if (cache.HasUnpackedTree && cache.MatchesSelectedIpsw)
                    {
                        if (!ctx.MakeApfs || cache.HasWinApfs)
                        {
                            AppendLog(string.Format("[沿用缓存] 已检测到本地完整解密解包的 IPSW（版本: {0}，WSL 目录: {1}），直接沿用，跳过重新解包！",
                                string.IsNullOrEmpty(cache.IosVersion) ? "未知" : cache.IosVersion, cache.WslStageDir));
                            SetProgress(100, "已沿用本地解密解包缓存（跳过重复解包）");
                            return true;
                        }
                        AppendLog("[沿用缓存] 检测到本地已有完整解包目录，跳过 IPSW 解密与 7z 解包，仅补充组装/导出 root-pkr110.apfs ...");
                    }
                    else if (cache.HasUnpackedTree && !cache.MatchesSelectedIpsw)
                    {
                        AppendLog("[提示] 所选 IPSW 与本地缓存不一致，将重新解密解包新固件...");
                    }
                }
                string ipswArg = string.IsNullOrEmpty(ctx.IpswPath) ? "" : ("-Ipsw \"" + ctx.IpswPath + "\" ");
                string flags = "";
                if (ctx.MakeApfs) flags += "-MakeApfs ";
                if (ctx.ForceUnpackIpsw) flags += "-Force ";
                return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\unpack-ipsw.ps1", (ipswArg + flags).Trim(), HandleProcessOutput, false) == 0;
            }
            return ExecuteStepPart2(st);
        }

        private bool ExecuteStepPart2(WizardStep st)
        {
            string id = st.Id;
            if (id == "dl_twrp")
            {
                if (!ctx.ForceDownloadTwrp)
                {
                    if (string.IsNullOrEmpty(ctx.TwrpPath) || !File.Exists(ctx.TwrpPath))
                    {
                        string cached = StepEngine.FindCachedTwrp(ctx.RepoRoot);
                        if (!string.IsNullOrEmpty(cached)) ctx.TwrpPath = cached;
                    }
                    if (!string.IsNullOrEmpty(ctx.TwrpPath) && File.Exists(ctx.TwrpPath))
                    {
                        AppendLog("[沿用缓存] 已检测到本地 TWRP 镜像: " + ctx.TwrpPath + "，跳过重复下载！");
                        SetProgress(100, "已沿用本地 TWRP 缓存");
                        return true;
                    }
                }
                string url = ctx.TwrpUrl;
                string destName = "twrp-pkr110-android" + (string.IsNullOrEmpty(ctx.AndroidVersion) ? "stock" : ctx.AndroidVersion) + ".img";
                if (string.IsNullOrEmpty(url))
                {
                    string builtInPath = StepEngine.EnsureBuiltInTwrp(ctx.RepoRoot, AppendLog, SetProgress);
                    if (!string.IsNullOrEmpty(builtInPath) && File.Exists(builtInPath))
                    {
                        ctx.TwrpPath = builtInPath;
                        return true;
                    }
                    RemoteAssetInfo tw = NetHelper.QueryTwrpRelease(ctx.AndroidVersion);
                    if (tw == null) { AppendLog("[提示] 未找到内置 TWRP 且暂未在预设源检索到匹配安卓 " + ctx.AndroidVersion + " 的成品。请在上方填入下载 URL 或点「选择本地 TWRP .img」。"); return false; }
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
            {
                if (!ctx.ForcePullPhone)
                {
                    SetProgress(10, "正在检查本地是否已有提取过的手机固件与 FDT...");
                    PhonePullCacheInfo pc = StepEngine.CheckPhonePullCache(ctx, AppendLog);
                    if (pc.IsComplete)
                    {
                        AppendLog(string.Format("[沿用缓存] 已检测到本地完整手机固件与设备树（{0} {1}，{2} 个固件包），直接沿用，跳过重复提取！",
                            string.IsNullOrEmpty(pc.Device) ? "pkr110" : pc.Device,
                            pc.Slot,
                            pc.TarCount));
                        SetProgress(100, "已沿用本地手机固件与 FDT 缓存");
                        return true;
                    }
                }
                string pArgs = "-AutoDownloadPlatformTools" + (ctx.ForcePullPhone ? " -Force" : "");
                return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\pull-phone.ps1", pArgs, AppendLog, false) == 0;
            }
            if (id == "twrp")
            {
                bool twrpReady = false;
                bool twrpNeedDecrypt = false;
                bool twrpMtpStillOn = false;
                bool twrpTimeout = false;
                Action<string> onTwrpLine = delegate(string line) {
                    if (line != null)
                    {
                        if (line.IndexOf("[TWRP_READY]", StringComparison.Ordinal) >= 0) twrpReady = true;
                        if (line.IndexOf("[TWRP_NEED_DECRYPT]", StringComparison.Ordinal) >= 0) twrpNeedDecrypt = true;
                        if (line.IndexOf("[TWRP_MTP_STILL_ON]", StringComparison.Ordinal) >= 0) twrpMtpStillOn = true;
                        if (line.IndexOf("[TWRP_WAIT_TIMEOUT]", StringComparison.Ordinal) >= 0) twrpTimeout = true;
                    }
                    HandleProcessOutput(line);
                };
                string tArg = string.IsNullOrEmpty(ctx.TwrpPath) ? "" : ("-TwrpImage \"" + ctx.TwrpPath + "\" ");
                string bArg = ctx.TwrpBootOnly ? "-BootOnly " : "-Force ";
                bool ok = StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\flash-pkr110.ps1", "-Mode flash-twrp -FromAdb -AutoDownloadPlatformTools " + tArg + bArg + "-AndroidSlot " + ctx.AndroidSlot, onTwrpLine, false) == 0;
                if (ok && twrpReady && !twrpNeedDecrypt && !twrpMtpStillOn)
                {
                    AppendLog("[完成] TWRP 已全自动就绪（/data 已解密读写挂载并启用 checkpoint，MTP 已自动关闭），可直接点击「下一步」执行第 8 步无损缩容！");
                }
                else if (ok && twrpNeedDecrypt)
                {
                    Invoke(new Action(delegate { MessageBox.Show(this, "手机已进入 TWRP，但 /data 仍未解密。\n请在手机 TWRP 屏幕输入锁屏密码完成解密！\n（MTP 已由工具自动处理，解密后可直接执行第 8 步。）", "需要输入锁屏密码解密 /data", MessageBoxButtons.OK, MessageBoxIcon.Information); }));
                }
                else if (ok && twrpMtpStillOn)
                {
                    Invoke(new Action(delegate { MessageBox.Show(this, "手机已进入 TWRP，但自动关闭 MTP 未生效。\n请在 TWRP「挂载」菜单手动点击「禁用 MTP」后再执行第 8 步。", "需要手动关闭 MTP", MessageBoxButtons.OK, MessageBoxIcon.Warning); }));
                }
                else if (ok && twrpTimeout)
                {
                    Invoke(new Action(delegate { MessageBox.Show(this, "等待 TWRP ADB 上线超时。\n请确认手机已进入 TWRP 界面并重新插拔数据线后，再次点击执行步骤 7（已进入 TWRP 时不会重复刷写）。", "等待 TWRP 连接超时", MessageBoxButtons.OK, MessageBoxIcon.Warning); }));
                }
                return ok;
            }
            if (id == "shrink")
                return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\partition-pkr110.ps1", "-Mode partition -IosGib " + ctx.IosGib + " -AutoDownloadPlatformTools", AppendLog, true) == 0;
            if (id == "flash_ios")
            {
                string iArg = string.IsNullOrEmpty(ctx.IpswPath) ? "" : ("-Ipsw \"" + ctx.IpswPath + "\" ");
                string fArg = ctx.ForceFlashIosPartitions ? "-Force " : "";
                return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\install-ios-partitions.ps1", "-AutoDownloadPlatformTools " + iArg + fArg, HandleProcessOutput, false) == 0;
            }
            if (id == "build")
            {
                if (StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\build-pkr110.ps1", "-Target uefi", AppendLog, false) != 0) return false;
                if (StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\build-pkr110.ps1", "-Target userland", AppendLog, false) != 0) return false;
                if (StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\build-pkr110.ps1", "-Target ramdisk", AppendLog, false) != 0) return false;
                if (StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\build-pkr110.ps1", "-Target all", AppendLog, false) != 0) return false;
                string bootImg = Path.Combine(ctx.RepoRoot, @"out\boot-ios-pkr110-stage58i.img");
                if (!File.Exists(bootImg) || new FileInfo(bootImg).Length != 100663296L)
                {
                    AppendLog("[错误] 未生成有效的 96 MiB 启动镜像: " + bootImg + "（请检查上方缺失输入提示）");
                    return false;
                }
                AppendLog("[OK] 已生成并校验 96 MiB 启动镜像: " + bootImg);
                return true;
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

        private CleanOptions ShowCleanAllDialog()
        {
            using (Form dlg = new Form())
            {
                dlg.Text = "一键清除所有已产生的文件与环境";
                dlg.Size = new Size(560, 380);
                dlg.FormBorderStyle = FormBorderStyle.FixedDialog;
                dlg.MaximizeBox = false;
                dlg.MinimizeBox = false;
                dlg.StartPosition = FormStartPosition.CenterParent;
                dlg.Font = new Font("Microsoft YaHei UI", 9f);
                dlg.BackColor = Color.White;

                Label warn = new Label {
                    Text = "警告：本操作仅清理电脑上由本工具产生的文件，绝不触碰手机。\n若手机仍处于双系统状态，请先将 backups\\ 原厂 GPT 备份拷贝到 U 盘！\n不会删除仓库源码、README.md、restore-stock.cmd 与本程序。",
                    Location = new Point(16, 14), Size = new Size(512, 58),
                    BackColor = Color.FromArgb(254, 242, 242), ForeColor = Color.FromArgb(153, 27, 27),
                    BorderStyle = BorderStyle.FixedSingle, Padding = new Padding(8, 6, 8, 6)
                };

                CheckBox cbOut = new CheckBox { Text = "产物目录 out\\（解包产物、APFS、内核、启动镜像等）", Checked = true, Location = new Point(20, 86), Size = new Size(500, 26) };
                CheckBox cbInputs = new CheckBox { Text = "输入与下载目录 inputs\\*（IPSW、TWRP、FDT、phone-pull，保留 README.md）", Checked = true, Location = new Point(20, 118), Size = new Size(500, 26) };
                CheckBox cbBackups = new CheckBox { Text = "GPT 与校准备份 backups\\（高危：删除后本地将无原厂 GPT 备份）", Checked = true, Location = new Point(20, 150), Size = new Size(500, 26), ForeColor = Color.FromArgb(185, 28, 28), Font = new Font("Microsoft YaHei UI", 9f, FontStyle.Bold) };
                CheckBox cbTools = new CheckBox { Text = "Windows 工具环境 tools\\platform-tools\\（adb / fastboot）与本地配置", Checked = true, Location = new Point(20, 182), Size = new Size(500, 26) };
                CheckBox cbWsl = new CheckBox { Text = "WSL2 构建环境与高速解包缓存（$HOME/pkr110-oneclick）", Checked = true, Location = new Point(20, 214), Size = new Size(500, 26) };
                CheckBox cbApt = new CheckBox { Text = "同时卸载 WSL2 中由本工具安装的 apt 编译依赖（可选，耗时较长）", Checked = false, Location = new Point(20, 246), Size = new Size(500, 26) };

                Button btnOk = new Button {
                    Text = "确认清除", Location = new Point(320, 290), Size = new Size(100, 34),
                    BackColor = Color.FromArgb(220, 38, 38), ForeColor = Color.White, FlatStyle = FlatStyle.Flat,
                    Font = new Font("Microsoft YaHei UI", 9f, FontStyle.Bold), DialogResult = DialogResult.OK
                };
                Button btnCancel = new Button {
                    Text = "取消", Location = new Point(428, 290), Size = new Size(100, 34),
                    DialogResult = DialogResult.Cancel
                };

                dlg.Controls.AddRange(new Control[] { warn, cbOut, cbInputs, cbBackups, cbTools, cbWsl, cbApt, btnOk, btnCancel });
                dlg.AcceptButton = btnOk;
                dlg.CancelButton = btnCancel;

                if (dlg.ShowDialog(this) != DialogResult.OK) return null;
                CleanOptions opts = new CleanOptions();
                opts.CleanOut = cbOut.Checked;
                opts.CleanInputs = cbInputs.Checked;
                opts.CleanBackups = cbBackups.Checked;
                opts.CleanTools = cbTools.Checked;
                opts.CleanWslWork = cbWsl.Checked;
                opts.CleanWslApt = cbApt.Checked;
                return opts;
            }
        }

        private void RunCleanAll()
        {
            if (busy) return;
            CleanOptions opts = ShowCleanAllDialog();
            if (opts == null) return;
            if (!opts.CleanOut && !opts.CleanInputs && !opts.CleanBackups && !opts.CleanTools && !opts.CleanWslWork && !opts.CleanWslApt)
            {
                AppendLog("[提示] 未勾选任何清理项，已取消。");
                return;
            }

            List<string> summary = new List<string>();
            if (opts.CleanOut) summary.Add("• out\\ 产物目录");
            if (opts.CleanInputs) summary.Add("• inputs\\*（IPSW、TWRP、FDT、phone-pull，保留 README.md）");
            if (opts.CleanBackups) summary.Add("• backups\\（【高危】原厂 GPT 与校准分区备份）");
            if (opts.CleanTools) summary.Add("• tools\\platform-tools\\ 与 pkr110-build.conf");
            if (opts.CleanWslWork) summary.Add("• WSL2 $HOME/pkr110-oneclick（构建与高速解包缓存）");
            if (opts.CleanWslApt) summary.Add("• WSL2 apt 编译依赖包");

            string confirmMsg = "即将永久删除以下内容（无法从回收站恢复）：\n\n" + string.Join("\n", summary.ToArray()) + "\n\n确定立即执行清除吗？";
            if (MessageBox.Show(this, confirmMsg, "最终确认 — 一键清除所有", MessageBoxButtons.YesNo, MessageBoxIcon.Warning, MessageBoxDefaultButton.Button2) != DialogResult.Yes)
            {
                AppendLog("[已取消] 用户放弃一键清除。");
                return;
            }

            SetBusy(true);
            SetProgress(0, "正在执行一键清除...");
            AppendLog("\n========== 开始: 一键清除所有已产生的文件与环境 ==========");
            Thread th = new Thread(delegate() {
                bool ok = StepEngine.CleanAllArtifacts(ctx.RepoRoot, opts, AppendLog, SetProgress);
                BeginInvoke(new Action(delegate() {
                    ctx.IpswPath = "";
                    ctx.TwrpPath = "";
                    ctx.TwrpUrl = "";
                    ctx.AndroidVersion = "";
                    ctx.DeviceCode = "";
                    ctx.AndroidSlot = StepEngine.LoadSavedSlot(ctx.RepoRoot);
                    foreach (WizardStep s in steps) s.Status = StepStatus.Pending;
                    SetBusy(false);
                    RefreshStepList();
                    SelectStep(0);
                    SetProgress(ok ? 100 : 0, ok ? "一键清除完成（所有步骤状态已重置）" : "部分项目清理失败，请查看日志");
                }));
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
