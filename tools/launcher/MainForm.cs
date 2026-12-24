using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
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
        private bool isPreview = false;

        private ListBox stepList;
        private Label lblTitle;
        private RoundedBadge lblRisk;
        private Label lblSlotBanner;
        private RoundedBadge lblDeviceBadge;
        private TextBox txtWhat;
        private TextBox txtRisk;
        private CardPanel optPanel;
        private RichTextBox logBox;
        private Label lblProgress;
        private ModernProgressBar progressBar;
        private string lastProgressStage = "";
        private int lastLoggedPct = -10;
        private DateTime lastProgressLogTime = DateTime.MinValue;

        private ModernButton btnInstallIpa;
        private ModernButton btnRebootIos;
        private ModernButton btnSwitchAndroid;
        private ModernButton btnRefreshStatus;
        private ModernButton btnUpdatePill;
        private ModernButton btnRun;
        private ModernButton btnSkip;
        private ModernButton btnPrev;
        private ModernButton btnNext;
        private ModernButton btnRestoreStock;
        private ModernButton btnCleanAll;
        private ModernButton btnCheckUpdate;
        private ModernButton btnOpenPdf;
        private ModernButton btnOpenDisclaimer;
        private ModernButton btnClearLog;

        private GitHubUpdateInfo latestUpdateInfo = null;
        private bool checkingUpdate = false;

        public MainForm(string repoRoot) : this(repoRoot, false)
        {
        }

        public MainForm(string repoRoot, bool previewMode)
        {
            isPreview = previewMode;
            ctx = new WizardContext();
            ctx.RepoRoot = repoRoot;
            string savedSlotInit = StepEngine.TryLoadSavedSlot(repoRoot);
            if (!string.IsNullOrEmpty(savedSlotInit))
            {
                ctx.AndroidSlot = savedSlotInit;
                ctx.AndroidSlotDetected = true;
                ctx.AndroidSlotSource = @"backups\android-slot.txt";
            }
            else
            {
                ctx.AndroidSlotDetected = false;
                ctx.AndroidSlotSource = "";
            }
            steps = StepEngine.CreateSteps();

            Text = "一加 Ace 5 Pro (pkr110) iOS 26.6.2 双系统工具箱 — Stage 58i";
            Size = new Size(1220, 800);
            MinimumSize = new Size(1100, 700);
            StartPosition = FormStartPosition.CenterScreen;
            Font = new Font("Microsoft YaHei UI", 9f);
            BackColor = UiTheme.CanvasBg;
            DoubleBuffered = true;

            BuildUI();
            RefreshStepList();
            SelectStep(0);
            AppendLog("欢迎使用一加 Ace 5 Pro (pkr110) iOS 26.6.2 双系统工具箱。");
            AppendLog("[提示] 右上角支持「安装砸壳 IPA」（选择 .ipa/.tipa 一键装入 iOS 26）、「重启到 iOS 26」与「一键切回安卓」。");
            if (ctx.AndroidSlotDetected)
                AppendLog("[提示] 当前记录的原厂安卓槽位: Slot " + ctx.AndroidSlot + "（永久保护），对侧槽位: Slot " + ctx.OppositeSlot() + "。");
            else
                AppendLog("[提示] 尚未检测到原厂安卓槽位记录，连接手机后将自动实时识别（a/b），绝不默认写死 B 槽位。");

            if (isPreview)
            {
                lblDeviceBadge.Text = "安卓 Slot a  |  未刷入 iOS 26";
                lblDeviceBadge.FillColor = Color.FromArgb(30, 64, 175);
                AppendLog("[OK] 离线 vendor/ 上游依赖校验就绪，可按步骤执行或直接双系统切换。");
                AppendLog("[进度 100%] 界面预览加载完成");
            }
            else
            {
                Shown += delegate {
                    RefreshDeviceStatusAsync(false);
                    DetectInitialStepStatesAsync();
                    CheckGitHubUpdateAsync(false);
                };
            }
        }

        private void BuildUI()
        {
            GradientPanel header = new GradientPanel();
            header.Dock = DockStyle.Top;
            header.Height = 92;
            header.StartColor = UiTheme.HeaderDark;
            header.EndColor = UiTheme.HeaderAccent;
            header.BottomAccentColor = UiTheme.SkyAccent;
            header.BottomAccentHeight = 3;

            Label hTitle = new Label();
            hTitle.Text = "一加 Ace 5 Pro (pkr110) · iOS 26.6.2 工具箱";
            hTitle.ForeColor = Color.White;
            hTitle.BackColor = Color.Transparent;
            hTitle.Font = new Font("Microsoft YaHei UI", 11.4f, FontStyle.Bold);
            hTitle.Location = new Point(20, 13);
            hTitle.AutoSize = true;

            lblSlotBanner = new Label();
            lblSlotBanner.ForeColor = Color.FromArgb(186, 230, 253);
            lblSlotBanner.BackColor = Color.Transparent;
            lblSlotBanner.Font = new Font("Microsoft YaHei UI", 8.6f);
            lblSlotBanner.Location = new Point(22, 42);
            lblSlotBanner.AutoSize = true;
            lblSlotBanner.Text = "原厂安卓: Slot " + ctx.AndroidSlot + "（永久保护）  ·  对侧槽位: Slot " + ctx.OppositeSlot() + "  ·  Stage 58i";

            lblDeviceBadge = new RoundedBadge();
            lblDeviceBadge.Location = new Point(22, 63);
            lblDeviceBadge.Size = new Size(340, 21);
            lblDeviceBadge.CornerRadius = 10;
            lblDeviceBadge.FillColor = Color.FromArgb(51, 65, 85);
            lblDeviceBadge.BorderColor = Color.FromArgb(100, 116, 139);
            lblDeviceBadge.TextColor = Color.FromArgb(241, 245, 249);
            lblDeviceBadge.Font = new Font("Microsoft YaHei UI", 7.9f, FontStyle.Bold);
            lblDeviceBadge.Text = "正在检测手机连接状态...";

            btnInstallIpa = new ModernButton {
                Text = "安装砸壳 IPA", Size = new Size(106, 36),
                FillColor = Color.FromArgb(124, 58, 237), HoverColor = Color.FromArgb(139, 92, 246),
                CornerRadius = 8, Font = new Font("Microsoft YaHei UI", 8.4f, FontStyle.Bold)
            };
            btnInstallIpa.Click += delegate { RunInstallIpa(); };

            btnRebootIos = new ModernButton {
                Text = "重启到 iOS 26", Size = new Size(112, 36),
                FillColor = UiTheme.PrimaryIndigo, HoverColor = Color.FromArgb(99, 102, 241),
                CornerRadius = 8, Font = new Font("Microsoft YaHei UI", 8.4f, FontStyle.Bold)
            };
            btnRebootIos.Click += delegate { RunRebootToIos(); };

            btnSwitchAndroid = new ModernButton {
                Text = "一键切回安卓", Size = new Size(104, 36),
                FillColor = UiTheme.Emerald, HoverColor = Color.FromArgb(16, 185, 129),
                CornerRadius = 8, Font = new Font("Microsoft YaHei UI", 8.4f, FontStyle.Bold)
            };
            btnSwitchAndroid.Click += delegate { RunQuickSwitchAndroid(); };

            btnRefreshStatus = new ModernButton {
                Text = "检测状态", Size = new Size(76, 36),
                FillColor = Color.FromArgb(51, 65, 85), HoverColor = Color.FromArgb(71, 85, 105),
                BorderColor = Color.FromArgb(148, 163, 184), CornerRadius = 8,
                Font = new Font("Microsoft YaHei UI", 8.3f, FontStyle.Bold)
            };
            btnRefreshStatus.Click += delegate { RefreshDeviceStatusAsync(true); };

            btnUpdatePill = new ModernButton {
                Text = "发现新版本 · 点击查看", Size = new Size(240, 22), Visible = false,
                FillColor = Color.FromArgb(217, 119, 6), HoverColor = Color.FromArgb(245, 158, 11),
                BorderColor = Color.FromArgb(253, 224, 71), ForeColor = Color.White,
                CornerRadius = 10, Font = new Font("Microsoft YaHei UI", 7.8f, FontStyle.Bold)
            };
            btnUpdatePill.Click += delegate { ShowUpdateDialog(latestUpdateInfo); };

            Action layoutHeaderButtons = delegate {
                int right = header.ClientSize.Width - 16;
                int y = (header.ClientSize.Height - 3 - btnRebootIos.Height) / 2;
                btnRefreshStatus.Location = new Point(right - btnRefreshStatus.Width, y);
                btnSwitchAndroid.Location = new Point(btnRefreshStatus.Left - 6 - btnSwitchAndroid.Width, y);
                btnRebootIos.Location = new Point(btnSwitchAndroid.Left - 6 - btnRebootIos.Width, y);
                btnInstallIpa.Location = new Point(btnRebootIos.Left - 6 - btnInstallIpa.Width, y);
                int pillX = lblDeviceBadge.Right + 8;
                int maxPillW = Math.Max(140, btnInstallIpa.Left - 10 - pillX);
                btnUpdatePill.Location = new Point(pillX, 62);
                btnUpdatePill.Size = new Size(Math.Min(290, maxPillW), 22);
            };
            header.Resize += delegate { layoutHeaderButtons(); };
            header.Controls.AddRange(new Control[] { hTitle, lblSlotBanner, lblDeviceBadge, btnUpdatePill, btnInstallIpa, btnRebootIos, btnSwitchAndroid, btnRefreshStatus });
            Controls.Add(header);
            layoutHeaderButtons();

            Panel bottom = new Panel();
            bottom.Dock = DockStyle.Bottom;
            bottom.Height = 62;
            bottom.BackColor = Color.White;
            bottom.Paint += delegate(object s, PaintEventArgs pe) {
                using (Pen p = new Pen(UiTheme.CardBorder, 1f))
                    pe.Graphics.DrawLine(p, 0, 0, bottom.Width, 0);
            };
            Controls.Add(bottom);
            BuildBottomButtons(bottom);

            Panel sideHost = new Panel { Dock = DockStyle.Left, Width = 300, BackColor = UiTheme.SidebarBg };
            Panel sideBorder = new Panel { Dock = DockStyle.Right, Width = 1, BackColor = UiTheme.CardBorder };
            Panel sideContent = new Panel { Dock = DockStyle.Fill, BackColor = UiTheme.SidebarBg };
            sideHost.Controls.Add(sideContent);
            sideHost.Controls.Add(sideBorder);

            Panel rightHost = new Panel { Dock = DockStyle.Fill, BackColor = UiTheme.CanvasBg };
            Controls.Add(rightHost);
            Controls.Add(sideHost);
            rightHost.BringToFront();

            BuildSidebar(sideContent);
            BuildRightPanel(rightHost);
        }

        private void BuildSidebar(Panel panel)
        {
            panel.BackColor = UiTheme.SidebarBg;
            Label sideHeader = new Label {
                Text = "安装与构建流程（共 " + steps.Count + " 步）",
                Dock = DockStyle.Top, Height = 36, BackColor = UiTheme.SidebarBg,
                ForeColor = UiTheme.TextSecondary, Font = new Font("Microsoft YaHei UI", 8.8f, FontStyle.Bold),
                TextAlign = ContentAlignment.MiddleLeft, Padding = new Padding(14, 2, 0, 0)
            };
            stepList = new ListBox();
            stepList.Dock = DockStyle.Fill;
            stepList.BackColor = UiTheme.SidebarBg;
            stepList.BorderStyle = BorderStyle.None;
            stepList.DrawMode = DrawMode.OwnerDrawFixed;
            stepList.ItemHeight = 48;
            stepList.IntegralHeight = false;
            stepList.DrawItem += DrawStepItem;
            stepList.SelectedIndexChanged += delegate {
                if (!busy && stepList.SelectedIndex >= 0 && stepList.SelectedIndex != currentIdx)
                    SelectStep(stepList.SelectedIndex);
            };
            Panel sideFooter = new Panel { Dock = DockStyle.Bottom, Height = 62, BackColor = Color.White };
            sideFooter.Paint += delegate(object s, PaintEventArgs pe) {
                using (Pen p = new Pen(UiTheme.CardBorder, 1f))
                    pe.Graphics.DrawLine(p, 0, 0, sideFooter.Width, 0);
            };
            Label lblVer = new Label {
                Text = "当前版本\n" + NetHelper.AppCurrentTag,
                Location = new Point(14, 13), Size = new Size(160, 36),
                BackColor = Color.White, ForeColor = UiTheme.TextSecondary,
                Font = new Font("Microsoft YaHei UI", 7.9f, FontStyle.Regular)
            };
            btnCheckUpdate = new ModernButton {
                Text = "检查更新", Location = new Point(190, 14), Size = new Size(94, 34),
                FillColor = Color.FromArgb(241, 245, 249), ForeColor = UiTheme.TextPrimary, BorderColor = UiTheme.CardBorder,
                Font = new Font("Microsoft YaHei UI", 8.3f, FontStyle.Regular)
            };
            btnCheckUpdate.Click += delegate { CheckGitHubUpdateAsync(true); };
            sideFooter.Controls.AddRange(new Control[] { lblVer, btnCheckUpdate });

            panel.Controls.Add(stepList);
            panel.Controls.Add(sideFooter);
            panel.Controls.Add(sideHeader);
        }

        private void DrawStepItem(object sender, DrawItemEventArgs e)
        {
            if (e.Index < 0 || e.Index >= steps.Count) return;
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.ClearTypeGridFit;

            WizardStep st = steps[e.Index];
            bool selected = ((e.State & DrawItemState.Selected) == DrawItemState.Selected);
            Rectangle row = e.Bounds;

            using (SolidBrush bg = new SolidBrush(selected ? UiTheme.SidebarSelectBg : UiTheme.SidebarBg))
                g.FillRectangle(bg, row);
            if (selected)
            {
                using (SolidBrush bar = new SolidBrush(UiTheme.PrimaryBlue))
                    g.FillRectangle(bar, row.X, row.Y + 4, 4, row.Height - 8);
            }
            using (Pen sep = new Pen(Color.FromArgb(226, 232, 240), 1f))
                g.DrawLine(sep, row.X + 12, row.Bottom - 1, row.Right - 12, row.Bottom - 1);

            Color circleColor = Color.FromArgb(203, 213, 225);
            Color circleText = Color.FromArgb(51, 65, 85);
            string glyph = st.Index.ToString();
            string subTag = "待执行";
            Color tagColor = UiTheme.TextMuted;

            if (st.Status == StepStatus.Running) { circleColor = UiTheme.PrimaryBlue; circleText = Color.White; glyph = "●"; subTag = "进行中"; tagColor = UiTheme.PrimaryBlue; }
            else if (st.Status == StepStatus.Done) { circleColor = UiTheme.Emerald; circleText = Color.White; glyph = "✓"; subTag = "已完成"; tagColor = UiTheme.Emerald; }
            else if (st.Status == StepStatus.Skipped) { circleColor = Color.FromArgb(148, 163, 184); circleText = Color.White; glyph = "–"; subTag = "已跳过"; tagColor = Color.FromArgb(100, 116, 139); }
            else if (st.Status == StepStatus.Failed) { circleColor = UiTheme.DangerRed; circleText = Color.White; glyph = "!"; subTag = "失败，请看日志"; tagColor = UiTheme.DangerRed; }
            else if (selected) { circleColor = UiTheme.PrimaryBlue; circleText = Color.White; }

            Rectangle badgeRc = new Rectangle(row.X + 12, row.Y + 11, 26, 26);
            using (SolidBrush cb = new SolidBrush(circleColor))
                g.FillEllipse(cb, badgeRc);
            using (Font gf = new Font("Microsoft YaHei UI", 8.5f, FontStyle.Bold))
                TextRenderer.DrawText(g, glyph, gf, badgeRc, circleText, TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | TextFormatFlags.SingleLine);

            string cleanTitle = st.Title;
            int dotPos = cleanTitle.IndexOf(". ");
            if (dotPos >= 0 && dotPos <= 3) cleanTitle = cleanTitle.Substring(dotPos + 2);

            Rectangle titleRc = new Rectangle(row.X + 46, row.Y + 6, row.Width - 54, 20);
            Rectangle tagRc = new Rectangle(row.X + 46, row.Y + 26, row.Width - 54, 16);
            using (Font tf = new Font("Microsoft YaHei UI", 8.8f, selected ? FontStyle.Bold : FontStyle.Regular))
                TextRenderer.DrawText(g, cleanTitle, tf, titleRc, selected ? Color.FromArgb(12, 74, 110) : UiTheme.TextPrimary, TextFormatFlags.Left | TextFormatFlags.VerticalCenter | TextFormatFlags.EndEllipsis | TextFormatFlags.SingleLine);
            using (Font sf = new Font("Microsoft YaHei UI", 7.6f))
                TextRenderer.DrawText(g, subTag, sf, tagRc, tagColor, TextFormatFlags.Left | TextFormatFlags.VerticalCenter | TextFormatFlags.SingleLine);
        }

        private void BuildBottomButtons(Panel bottom)
        {
            btnOpenPdf = new ModernButton {
                Text = "PDF 指南", Location = new Point(14, 14), Size = new Size(76, 34),
                FillColor = Color.FromArgb(241, 245, 249), ForeColor = UiTheme.TextPrimary, BorderColor = UiTheme.CardBorder,
                Font = new Font("Microsoft YaHei UI", 8.3f, FontStyle.Regular)
            };
            btnOpenPdf.Click += delegate { OpenRepoFile(@"Documentation\PKR110-iOS26-Guide.pdf"); };

            btnOpenDisclaimer = new ModernButton {
                Text = "免责声明", Location = new Point(96, 14), Size = new Size(76, 34),
                FillColor = Color.FromArgb(241, 245, 249), ForeColor = UiTheme.TextPrimary, BorderColor = UiTheme.CardBorder,
                Font = new Font("Microsoft YaHei UI", 8.3f, FontStyle.Regular)
            };
            btnOpenDisclaimer.Click += delegate { OpenRepoFile("DISCLAIMER.md"); };

            btnRestoreStock = new ModernButton {
                Text = "彻底还原原厂", Location = new Point(178, 14), Size = new Size(100, 34),
                FillColor = Color.FromArgb(255, 247, 237), ForeColor = Color.FromArgb(194, 65, 12),
                BorderColor = Color.FromArgb(253, 186, 116),
                Font = new Font("Microsoft YaHei UI", 8.3f, FontStyle.Bold)
            };
            btnRestoreStock.Click += delegate { RunRestoreStockCmd(); };

            btnCleanAll = new ModernButton {
                Text = "一键清除缓存", Location = new Point(284, 14), Size = new Size(100, 34),
                FillColor = Color.FromArgb(254, 242, 242), ForeColor = Color.FromArgb(185, 28, 28),
                BorderColor = Color.FromArgb(252, 165, 165),
                Font = new Font("Microsoft YaHei UI", 8.3f, FontStyle.Bold)
            };
            btnCleanAll.Click += delegate { RunCleanAll(); };

            btnPrev = new ModernButton {
                Text = "上一步", Size = new Size(68, 34),
                FillColor = Color.FromArgb(241, 245, 249), ForeColor = UiTheme.TextPrimary, BorderColor = UiTheme.CardBorder,
                Font = new Font("Microsoft YaHei UI", 8.3f, FontStyle.Regular)
            };
            btnPrev.Click += delegate { if (currentIdx > 0) SelectStep(currentIdx - 1); };

            btnNext = new ModernButton {
                Text = "下一步", Size = new Size(68, 34),
                FillColor = Color.FromArgb(241, 245, 249), ForeColor = UiTheme.TextPrimary, BorderColor = UiTheme.CardBorder,
                Font = new Font("Microsoft YaHei UI", 8.3f, FontStyle.Regular)
            };
            btnNext.Click += delegate { if (currentIdx < steps.Count - 1) SelectStep(currentIdx + 1); };

            btnSkip = new ModernButton {
                Text = "跳过此步", Size = new Size(76, 34),
                FillColor = Color.FromArgb(241, 245, 249), ForeColor = UiTheme.TextSecondary, BorderColor = UiTheme.CardBorder,
                Font = new Font("Microsoft YaHei UI", 8.3f, FontStyle.Regular)
            };
            btnSkip.Click += delegate {
                steps[currentIdx].Status = StepStatus.Skipped;
                RefreshStepList();
                if (currentIdx < steps.Count - 1) SelectStep(currentIdx + 1);
            };

            btnRun = new ModernButton {
                Text = "我已知晓风险，同意执行此步", Size = new Size(234, 38),
                FillColor = UiTheme.PrimaryBlue, HoverColor = Color.FromArgb(3, 105, 161),
                CornerRadius = 8, Font = new Font("Microsoft YaHei UI", 8.9f, FontStyle.Bold)
            };
            btnRun.Click += delegate { ConfirmAndRunCurrentStep(); };

            Action layoutBottom = delegate {
                int right = bottom.ClientSize.Width - 14;
                btnRun.Location = new Point(right - btnRun.Width, 12);
                btnSkip.Location = new Point(btnRun.Left - 6 - btnSkip.Width, 14);
                btnNext.Location = new Point(btnSkip.Left - 6 - btnNext.Width, 14);
                btnPrev.Location = new Point(btnNext.Left - 6 - btnPrev.Width, 14);
            };
            bottom.Resize += delegate { layoutBottom(); };
            bottom.Controls.AddRange(new Control[] { btnOpenPdf, btnOpenDisclaimer, btnRestoreStock, btnCleanAll, btnPrev, btnNext, btnSkip, btnRun });
            layoutBottom();
        }

        private void BuildRightPanel(Control parent)
        {
            parent.BackColor = UiTheme.CanvasBg;

            Panel topWrap = new Panel { Dock = DockStyle.Top, Height = 302, BackColor = UiTheme.CanvasBg, Padding = new Padding(14, 12, 14, 8) };
            CardPanel topCard = new CardPanel { Dock = DockStyle.Fill, FillColor = Color.White, BorderColor = UiTheme.CardBorder, CornerRadius = 10 };
            topWrap.Controls.Add(topCard);

            lblTitle = new Label { Location = new Point(18, 14), Size = new Size(540, 28), Font = new Font("Microsoft YaHei UI", 12.2f, FontStyle.Bold), ForeColor = UiTheme.TextPrimary, BackColor = Color.White, AutoEllipsis = true };
            lblRisk = new RoundedBadge { Size = new Size(204, 26), CornerRadius = 12 };

            CardPanel whatBox = new CardPanel {
                Location = new Point(18, 50), Size = new Size(600, 84),
                FillColor = Color.FromArgb(240, 249, 255), BorderColor = Color.FromArgb(186, 230, 253),
                LeftAccentColor = UiTheme.PrimaryBlue, LeftAccentWidth = 4, CornerRadius = 8
            };
            Label lWhat = new Label { Text = "这一步会做什么", Location = new Point(14, 6), AutoSize = true, Font = new Font("Microsoft YaHei UI", 8.2f, FontStyle.Bold), ForeColor = Color.FromArgb(3, 105, 161), BackColor = Color.FromArgb(240, 249, 255) };
            txtWhat = new TextBox { Location = new Point(14, 24), Size = new Size(572, 54), Multiline = true, ReadOnly = true, BackColor = Color.FromArgb(240, 249, 255), ForeColor = Color.FromArgb(15, 23, 42), BorderStyle = BorderStyle.None, ScrollBars = ScrollBars.None };
            whatBox.Controls.AddRange(new Control[] { lWhat, txtWhat });

            CardPanel riskBox = new CardPanel {
                Location = new Point(18, 142), Size = new Size(600, 66),
                FillColor = Color.FromArgb(254, 242, 242), BorderColor = Color.FromArgb(254, 202, 202),
                LeftAccentColor = UiTheme.DangerRed, LeftAccentWidth = 4, CornerRadius = 8
            };
            Label lRisk = new Label { Text = "风险提示与前置要求", Location = new Point(14, 6), AutoSize = true, Font = new Font("Microsoft YaHei UI", 8.2f, FontStyle.Bold), ForeColor = Color.FromArgb(185, 28, 28), BackColor = Color.FromArgb(254, 242, 242) };
            txtRisk = new TextBox { Location = new Point(14, 24), Size = new Size(572, 36), Multiline = true, ReadOnly = true, BackColor = Color.FromArgb(254, 242, 242), ForeColor = Color.FromArgb(127, 29, 29), BorderStyle = BorderStyle.None, ScrollBars = ScrollBars.None };
            riskBox.Controls.AddRange(new Control[] { lRisk, txtRisk });

            optPanel = new CardPanel {
                Location = new Point(18, 216), Size = new Size(600, 52),
                FillColor = Color.FromArgb(248, 250, 252), BorderColor = UiTheme.CardBorder,
                CornerRadius = 8
            };

            Action layoutTopCard = delegate {
                int w = Math.Max(320, topCard.ClientSize.Width - 36);
                lblRisk.Location = new Point(18 + w - lblRisk.Width, 15);
                lblTitle.Size = new Size(Math.Max(180, w - lblRisk.Width - 12), 28);
                whatBox.Size = new Size(w, 84);
                txtWhat.Size = new Size(Math.Max(180, w - 26), 54);
                riskBox.Size = new Size(w, 66);
                txtRisk.Size = new Size(Math.Max(180, w - 26), 36);
                optPanel.Size = new Size(w, 52);
            };
            topCard.Resize += delegate { layoutTopCard(); };
            topCard.Controls.AddRange(new Control[] { lblTitle, lblRisk, whatBox, riskBox, optPanel });

            Panel progWrap = new Panel { Dock = DockStyle.Top, Height = 46, BackColor = UiTheme.CanvasBg };
            lblProgress = new Label {
                Location = new Point(16, 2), Size = new Size(500, 20),
                BackColor = UiTheme.CanvasBg, ForeColor = UiTheme.TextSecondary,
                Font = new Font("Microsoft YaHei UI", 8.5f, FontStyle.Bold),
                Text = "就绪 — 选择左侧步骤执行，或使用右上角双系统快捷开关"
            };
            btnClearLog = new ModernButton {
                Text = "清空日志", Size = new Size(76, 22),
                FillColor = Color.FromArgb(226, 232, 240), ForeColor = UiTheme.TextSecondary,
                BorderColor = Color.FromArgb(203, 213, 225),
                CornerRadius = 5, Font = new Font("Microsoft YaHei UI", 7.8f, FontStyle.Regular)
            };
            btnClearLog.Click += delegate { logBox.Clear(); AppendLog("[提示] 日志已清空。"); };
            progressBar = new ModernProgressBar { Location = new Point(14, 27), Size = new Size(500, 12), TrackColor = Color.FromArgb(203, 213, 225) };

            Action layoutProg = delegate {
                int w = Math.Max(200, progWrap.ClientSize.Width - 28);
                btnClearLog.Location = new Point(14 + w - btnClearLog.Width, 1);
                lblProgress.Size = new Size(Math.Max(120, w - btnClearLog.Width - 10), 20);
                progressBar.Size = new Size(w, 12);
            };
            progWrap.Resize += delegate { layoutProg(); };
            progWrap.Controls.AddRange(new Control[] { lblProgress, btnClearLog, progressBar });

            Panel logWrap = new Panel { Dock = DockStyle.Fill, BackColor = UiTheme.CanvasBg, Padding = new Padding(14, 0, 14, 12) };
            CardPanel logCard = new CardPanel { Dock = DockStyle.Fill, FillColor = UiTheme.TerminalBg, BorderColor = Color.FromArgb(30, 41, 59), CornerRadius = 10, Padding = new Padding(10, 8, 10, 8) };
            logBox = new RichTextBox {
                Dock = DockStyle.Fill, ReadOnly = true, BackColor = UiTheme.TerminalBg,
                ForeColor = UiTheme.TerminalFg, Font = new Font("Consolas", 9.0f), BorderStyle = BorderStyle.None
            };
            logCard.Controls.Add(logBox);
            logWrap.Controls.Add(logCard);

            parent.Controls.Add(logWrap);
            parent.Controls.Add(progWrap);
            parent.Controls.Add(topWrap);
            layoutTopCard();
            layoutProg();
        }

        private void RefreshStepList()
        {
            if (stepList == null) return;
            stepList.Invalidate();
            lblSlotBanner.Text = ctx.AndroidSlotDetected
                ? ("原厂安卓: Slot " + ctx.AndroidSlot + "（永久保护）  ·  对侧槽位: Slot " + ctx.OppositeSlot() + "  ·  Stage 58i")
                : "原厂安卓: 待自动识别（a/b）  ·  对侧槽位: 自动计算  ·  Stage 58i";
        }

        private void SelectStep(int idx)
        {
            currentIdx = idx;
            WizardStep st = steps[idx];
            lblTitle.Text = st.Title;
            lblRisk.Text = st.RiskLabel;
            lblRisk.FillColor = ColorTranslator.FromHtml(st.RiskColorHex);
            txtWhat.Text = st.WhatItDoes;
            txtRisk.Text = st.Risks;
            btnPrev.Enabled = (idx > 0 && !busy);
            btnNext.Enabled = (idx < steps.Count - 1 && !busy);
            if (stepList.Items.Count != steps.Count)
            {
                stepList.Items.Clear();
                foreach (WizardStep s in steps) stepList.Items.Add(s.Title);
            }
            if (stepList.SelectedIndex != idx) stepList.SelectedIndex = idx;
            stepList.Invalidate();
            BuildStepOptions(st.Id);
        }

        private void BuildStepOptions(string id)
        {
            optPanel.Controls.Clear();
            Color optBg = Color.FromArgb(248, 250, 252);
            if (id == "dl_ipsw")
            {
                Button bPick = new Button { Text = "选择本地 .ipsw（跳过下载）", Location = new Point(12, 11), Size = new Size(192, 30) };
                Label lInfo = new Label { Text = string.IsNullOrEmpty(ctx.IpswPath) ? "默认从官方 Apple CDN 下载到 inputs\\" : ("已选: " + Path.GetFileName(ctx.IpswPath)), Location = new Point(214, 16), AutoSize = true, BackColor = optBg, ForeColor = UiTheme.TextPrimary };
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
                Button bPick = new Button { Text = "选择本地 .ipsw", Location = new Point(12, 11), Size = new Size(124, 30) };
                Label lInfo = new Label {
                    Text = string.IsNullOrEmpty(ctx.IpswPath)
                        ? (hasLocalUnpackMeta ? "检测到本地缓存（将自动复用）" : "未选（优先沿用本地缓存）")
                        : (hasLocalUnpackMeta ? ("有缓存 | " + Path.GetFileName(ctx.IpswPath)) : ("IPSW: " + Path.GetFileName(ctx.IpswPath))),
                    Location = new Point(144, 16), Size = new Size(240, 20), AutoEllipsis = true, BackColor = optBg,
                    ForeColor = hasLocalUnpackMeta ? Color.FromArgb(22, 101, 52) : UiTheme.TextPrimary
                };
                CheckBox cbApfs = new CheckBox { Text = "额外组装单容器 APFS（可选，需 45G+）", Checked = ctx.MakeApfs, Location = new Point(392, 15), AutoSize = true, BackColor = optBg };
                CheckBox cbForce = new CheckBox { Text = "强制重解（忽略缓存）", Checked = ctx.ForceUnpackIpsw, Location = new Point(646, 15), AutoSize = true, BackColor = optBg };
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
                Button bPick = new Button { Text = "选择本地 TWRP .img", Location = new Point(12, 11), Size = new Size(146, 30) };
                Label lUrl = new Label {
                    Text = hasTwrp ? ("已复用: " + Path.GetFileName(ctx.TwrpPath)) : (hasBuiltIn ? "已内置离线 TWRP（无需下载）" : "自定义URL:"),
                    Location = new Point(166, 16), Size = new Size(218, 20), AutoEllipsis = true, BackColor = optBg,
                    ForeColor = (hasTwrp || hasBuiltIn) ? Color.FromArgb(22, 101, 52) : UiTheme.TextPrimary
                };
                TextBox tUrl = new TextBox { Text = ctx.TwrpUrl, Location = new Point(392, 14), Size = new Size(232, 24) };
                tUrl.TextChanged += delegate { ctx.TwrpUrl = tUrl.Text.Trim(); };
                CheckBox cbForce = new CheckBox { Text = hasBuiltIn ? "强制重新解压" : "强制重新下载", Checked = ctx.ForceDownloadTwrp, Location = new Point(636, 15), AutoSize = true, BackColor = optBg };
                cbForce.CheckedChanged += delegate { ctx.ForceDownloadTwrp = cbForce.Checked; };
                bPick.Click += delegate {
                    OpenFileDialog d = new OpenFileDialog { Filter = "TWRP 镜像 (*.img)|*.img|所有文件 (*.*)|*.*" };
                    if (d.ShowDialog() == DialogResult.OK) { ctx.TwrpPath = d.FileName; ctx.ForceDownloadTwrp = false; BuildStepOptions("dl_twrp"); }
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
                    Location = new Point(14, 16), Size = new Size(540, 20), AutoEllipsis = true, BackColor = optBg,
                    ForeColor = pc.IsComplete ? Color.FromArgb(22, 101, 52) : UiTheme.TextSecondary
                };
                CheckBox cbForce = new CheckBox { Text = "强制重新提取（忽略缓存）", Checked = ctx.ForcePullPhone, Location = new Point(564, 15), AutoSize = true, BackColor = optBg };
                cbForce.CheckedChanged += delegate { ctx.ForcePullPhone = cbForce.Checked; };
                optPanel.Controls.AddRange(new Control[] { lInfo, cbForce });
            }
            else { BuildStepOptionsPart2(id, optBg); }
        }

        private void BuildStepOptionsPart2(string id, Color optBg)
        {
            if (id == "twrp")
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
                Button bPick = new Button { Text = "选择本地 TWRP .img", Location = new Point(12, 11), Size = new Size(146, 30) };
                CheckBox cb = new CheckBox {
                    Text = kernelLess
                        ? (ctx.AndroidSlotDetected
                            ? ("检测到 GKI 2.0 无内核镜像，将自动备份原厂 recovery 后刷入 recovery_" + ctx.AndroidSlot)
                            : "检测到 GKI 2.0 无内核镜像，将自动识别安卓槽位并备份/刷入对应 recovery")
                        : "仅临时启动 TWRP（fastboot boot，仅限带内核镜像）",
                    Checked = ctx.TwrpBootOnly, Enabled = !kernelLess, Location = new Point(168, 15), AutoSize = true, BackColor = optBg
                };
                cb.CheckedChanged += delegate { ctx.TwrpBootOnly = cb.Checked; };
                bPick.Click += delegate {
                    OpenFileDialog d = new OpenFileDialog { Filter = "TWRP 镜像 (*.img)|*.img|所有文件 (*.*)|*.*" };
                    if (d.ShowDialog() == DialogResult.OK) { ctx.TwrpPath = d.FileName; BuildStepOptions("twrp"); }
                };
                optPanel.Controls.AddRange(new Control[] { bPick, cb });
            }
            else if (id == "shrink")
            {
                Label l = new Label { Text = "分配给 iOS 的总容量 (GiB，支持任意容量，保留 ≥32 GiB 安卓空间):", Location = new Point(14, 16), AutoSize = true, BackColor = optBg };
                NumericUpDown num = new NumericUpDown { Minimum = 32, Maximum = 900, Value = Math.Max(32, Math.Min(900, ctx.IosGib)), Location = new Point(408, 13), Size = new Size(76, 24) };
                num.ValueChanged += delegate { ctx.IosGib = (int)num.Value; };
                optPanel.Controls.Add(l); optPanel.Controls.Add(num);
            }
            else if (id == "flash_ios")
            {
                Label lInfo = new Label {
                    Text = "默认检测 darwin / darwin_var 已有有效 APFS 时自动跳过，保护现有 iOS 数据",
                    Location = new Point(14, 16), Size = new Size(510, 20), AutoEllipsis = true, BackColor = optBg,
                    ForeColor = Color.FromArgb(22, 101, 52)
                };
                CheckBox cbForce = new CheckBox { Text = "强制重写 iOS 分区（清空现有 iOS 数据）", Checked = ctx.ForceFlashIosPartitions, Location = new Point(530, 15), AutoSize = true, BackColor = optBg };
                cbForce.CheckedChanged += delegate { ctx.ForceFlashIosPartitions = cbForce.Checked; };
                optPanel.Controls.AddRange(new Control[] { lInfo, cbForce });
            }
            else if (id == "boot")
            {
                string oppText = ctx.AndroidSlotDetected
                    ? ("刷入当前安卓对侧槽位 boot_" + ctx.OppositeSlot() + "（永不动安卓 boot_" + ctx.AndroidSlot + "）")
                    : "刷入当前安卓对侧槽位（执行时实时识别安卓槽位 a/b，永不动原厂安卓）";
                RadioButton rRam = new RadioButton { Text = "RAM-boot 内存无损测试（推荐，不动任何槽位）", Checked = ctx.UseRamBoot, Location = new Point(14, 15), AutoSize = true, BackColor = optBg };
                RadioButton rOpp = new RadioButton { Text = oppText, Checked = !ctx.UseRamBoot, Location = new Point(318, 15), AutoSize = true, BackColor = optBg };
                rRam.CheckedChanged += delegate { ctx.UseRamBoot = rRam.Checked; };
                optPanel.Controls.Add(rRam); optPanel.Controls.Add(rOpp);
            }
            else
            {
                optPanel.Controls.Add(new Label { Text = "此步骤无需额外配置，点击右下角「我已知晓风险，同意执行此步」即可开始。", Location = new Point(14, 16), AutoSize = true, BackColor = optBg, ForeColor = UiTheme.TextSecondary });
            }
        }

        private void AppendLog(string line)
        {
            if (IsDisposed || line == null) return;
            if (InvokeRequired) { BeginInvoke(new Action<string>(AppendLog), line); return; }
            Color col = UiTheme.TerminalFg;
            if (line.IndexOf("[完成]", StringComparison.Ordinal) >= 0 || line.IndexOf("[OK]", StringComparison.Ordinal) >= 0 || line.IndexOf("[沿用缓存]", StringComparison.Ordinal) >= 0)
                col = Color.FromArgb(74, 222, 128);
            else if (line.IndexOf("[错误]", StringComparison.Ordinal) >= 0 || line.IndexOf("[失败]", StringComparison.Ordinal) >= 0 || line.IndexOf("[异常]", StringComparison.Ordinal) >= 0 || line.IndexOf("ERROR", StringComparison.OrdinalIgnoreCase) >= 0)
                col = Color.FromArgb(248, 113, 113);
            else if (line.IndexOf("[警告]", StringComparison.Ordinal) >= 0 || line.IndexOf("[提示]", StringComparison.Ordinal) >= 0 || line.IndexOf("[跳过", StringComparison.Ordinal) >= 0)
                col = Color.FromArgb(251, 191, 36);
            else if (line.IndexOf("[进度", StringComparison.Ordinal) >= 0 || line.IndexOf("==========", StringComparison.Ordinal) >= 0 || line.IndexOf("===", StringComparison.Ordinal) >= 0 || line.IndexOf("[状态检测]", StringComparison.Ordinal) >= 0)
                col = Color.FromArgb(56, 189, 248);

            logBox.SelectionStart = logBox.TextLength;
            logBox.SelectionLength = 0;
            logBox.SelectionColor = col;
            logBox.AppendText(line + Environment.NewLine);
            logBox.SelectionColor = UiTheme.TerminalFg;
            logBox.ScrollToCaret();
        }

        private void SetProgress(int pct) { SetProgress(pct, null); }

        private void SetProgress(int pct, string statusText)
        {
            if (IsDisposed) return;
            if (InvokeRequired) { BeginInvoke(new Action<int, string>(SetProgress), pct, statusText); return; }
            int clamped = Math.Max(0, Math.Min(100, pct));
            progressBar.Value = clamped;
            if (statusText != null && lblProgress != null)
                lblProgress.Text = string.Format("进度 {0}%  ·  {1}", clamped, statusText);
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
                DateTime nowUtc = DateTime.UtcNow;
                if (stage != lastProgressStage || pct - lastLoggedPct >= 2 || (nowUtc - lastProgressLogTime).TotalSeconds >= 3.0 || pct == 100)
                {
                    lastProgressStage = stage;
                    lastLoggedPct = pct;
                    lastProgressLogTime = nowUtc;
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
            btnRun.Enabled = !flag; btnSkip.Enabled = !flag;
            btnPrev.Enabled = !flag && currentIdx > 0;
            btnNext.Enabled = !flag && currentIdx < steps.Count - 1;
            stepList.Enabled = !flag;
            btnInstallIpa.Enabled = !flag;
            btnRebootIos.Enabled = !flag;
            btnSwitchAndroid.Enabled = !flag;
            btnRefreshStatus.Enabled = !flag;
            btnRestoreStock.Enabled = !flag;
            btnCleanAll.Enabled = !flag;
        }

        private void UpdateDeviceBadge(IosDeviceProbeResult pr)
        {
            if (IsDisposed || pr == null) return;
            if (InvokeRequired) { BeginInvoke(new Action<IosDeviceProbeResult>(UpdateDeviceBadge), pr); return; }
            bool slotChanged = false;
            bool isLiveAdbSlot = (pr.ConnState == "android" || pr.ConnState == "twrp") && !string.IsNullOrEmpty(pr.CurrentSlot);
            bool isFirstFbSlot = (pr.ConnState == "abl_fastboot") && !ctx.AndroidSlotDetected && !string.IsNullOrEmpty(pr.CurrentSlot);
            if (isLiveAdbSlot || isFirstFbSlot)
            {
                if (!ctx.AndroidSlotDetected || ctx.AndroidSlot != pr.CurrentSlot)
                    slotChanged = true;
                ctx.AndroidSlot = pr.CurrentSlot;
                ctx.AndroidSlotDetected = true;
                ctx.AndroidSlotSource = pr.ConnLabel;
            }
            lblDeviceBadge.Text = pr.SummaryLine;
            if (pr.ConnState == "ios_running")
                lblDeviceBadge.FillColor = UiTheme.PrimaryIndigo;
            else if (pr.ConnState == "android" && pr.HasIosInstalled)
                lblDeviceBadge.FillColor = Color.FromArgb(30, 64, 175);
            else if (pr.ConnState == "android")
                lblDeviceBadge.FillColor = Color.FromArgb(6, 95, 70);
            else if (pr.ConnState == "abl_fastboot" || pr.ConnState == "xnuloader_fastboot" || pr.ConnState == "twrp")
                lblDeviceBadge.FillColor = Color.FromArgb(146, 64, 14);
            else
                lblDeviceBadge.FillColor = Color.FromArgb(51, 65, 85);
            RefreshStepList();
            if (slotChanged && !busy && currentIdx >= 0 && currentIdx < steps.Count)
            {
                string curId = steps[currentIdx].Id;
                if (curId == "boot" || curId == "twrp")
                    BuildStepOptions(curId);
            }
        }

        private void RefreshDeviceStatusAsync(bool logVerbose)
        {
            if (busy || isPreview) return;
            lblDeviceBadge.Text = "正在检测手机连接与 iOS 26 状态...";
            lblDeviceBadge.FillColor = Color.FromArgb(51, 65, 85);
            Thread th = new Thread(delegate() {
                IosDeviceProbeResult pr = StepEngine.ProbeIosDeviceState(ctx, logVerbose ? (Action<string>)AppendLog : null);
                UpdateDeviceBadge(pr);
            });
            th.IsBackground = true;
            th.Start();
        }

        private void ConfirmAndRunCurrentStep()
        {
            if (busy) return;
            WizardStep st = steps[currentIdx];
            string msg = "即将执行：" + st.Title + "\n\n【本步将做什么】\n" + st.WhatItDoes + "\n\n【风险与注意事项】\n" + st.Risks + "\n\n是否确认知晓上述风险并同意继续？";
            bool isHighRisk = (st.Id == "shrink" || st.Id == "flash_ios" || st.Id == "twrp" || (st.Id == "boot" && !ctx.UseRamBoot));
            MessageBoxIcon icon = isHighRisk ? MessageBoxIcon.Warning : MessageBoxIcon.Information;
            MessageBoxDefaultButton defBtn = isHighRisk ? MessageBoxDefaultButton.Button2 : MessageBoxDefaultButton.Button1;
            if (MessageBox.Show(this, msg, "操作前风险确认", MessageBoxButtons.YesNo, icon, defBtn) != DialogResult.Yes)
            {
                AppendLog("[已取消] 用户未同意执行: " + st.Title);
                return;
            }
            SetBusy(true);
            st.Status = StepStatus.Running;
            RefreshStepList();
            lastProgressStage = ""; lastLoggedPct = -10; lastProgressLogTime = DateTime.MinValue;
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
                    if (ok && currentIdx < steps.Count - 1)
                    {
                        SelectStep(currentIdx + 1);
                        AppendLog("[完成] " + st.Title + " 执行成功，已自动跳转至下一步：" + steps[currentIdx].Title);
                    }
                    else
                    {
                        SelectStep(currentIdx);
                    }
                    if (ok && (st.Id == "backup" || st.Id == "twrp" || st.Id == "shrink" || st.Id == "flash_ios" || st.Id == "boot"))
                        RefreshDeviceStatusAsync(false);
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
                WslCheckResult wslState;
                StepEngine.CheckEnvironment(ctx, AppendLog, out missing, out wslState);
                if (missing.Count == 0) { AppendLog("[OK] 所有基础环境已就绪！"); return true; }
                bool onlyDiskLow = (missing.Count == 1 && missing[0].StartsWith("磁盘剩余空间不足", StringComparison.Ordinal));
                if (onlyDiskLow)
                {
                    Invoke(new Action(delegate { MessageBox.Show(this, missing[0] + "\n请先清理磁盘空间后再继续。", "磁盘空间不足", MessageBoxButtons.OK, MessageBoxIcon.Warning); }));
                    return false;
                }
                bool needWslAction = (wslState.NeedsInstall || wslState.NeedsUpgradeToV2 || wslState.NeedsEnableOrReboot);
                bool needDrv = missing.Contains("Fastboot USB 驱动 (VID_18D1&PID_D00D)");
                bool needPy = missing.Contains("Windows Python 3 (hot.py 通信)");
                bool needWslDeps = needWslAction;
                foreach (string m in missing) { if (m.StartsWith("WSL 工具:", StringComparison.Ordinal)) needWslDeps = true; }
                string extraHint = (needWslAction || needDrv) ? "\n\n注意：自动安装 WSL2 或 Fastboot USB 驱动将请求 UAC 管理员提权；首次启用虚拟化组件后可能需要重启电脑一次。" : "";
                string mText = "检测到以下缺失项：\n- " + string.Join("\n- ", missing.ToArray()) + "\n\n是否同意自动联网下载/安装缺失组件（platform-tools / Python / 驱动 / WSL2 / 编译依赖）？" + extraHint;
                DialogResult dr = DialogResult.No;
                Invoke(new Action(delegate { dr = MessageBox.Show(this, mText, "安装缺失环境确认", MessageBoxButtons.YesNo, MessageBoxIcon.Question); }));
                if (dr != DialogResult.Yes) { AppendLog("[提示] 用户拒绝自动安装。"); return false; }

                if (StepEngine.FindTool(ctx.RepoRoot, "adb.exe") == null || StepEngine.FindTool(ctx.RepoRoot, "fastboot.exe") == null)
                {
                    if (!StepEngine.EnsurePlatformTools(ctx, AppendLog, SetProgress))
                    {
                        AppendLog("[错误] Android platform-tools 下载或解压失败。");
                        return false;
                    }
                }
                if (needPy)
                {
                    SetProgress(18, "正在自动下载免安装 Windows Python 3 ...");
                    if (!StepEngine.EnsureWindowsPython(ctx, AppendLog, SetProgress))
                    {
                        AppendLog("[错误] Windows 免安装 Python 3 下载或解压失败。");
                        return false;
                    }
                }
                if (needDrv)
                {
                    SetProgress(28, "正在自动安装 Google Fastboot USB 驱动 ...");
                    int drvRc = StepEngine.InstallFastbootDriver(ctx, AppendLog);
                    if (drvRc != 0)
                    {
                        AppendLog(string.Format("[警告] Fastboot USB 驱动安装未完成（退出码 {0}），可稍后重新执行第 1 步重试。", drvRc));
                    }
                }
                if (needWslAction)
                {
                    SetProgress(42, "正在自动安装/修复 WSL2 (Ubuntu-24.04) ...");
                    int wslRc = StepEngine.InstallOrRepairWsl(ctx, AppendLog);
                    if (wslRc == 3010)
                    {
                        string rbMsg = "WSL2 组件/发行版已启用或安装完成，但系统尚需重启一次才能生效。\n\n请先重启电脑，重新打开本程序后再执行第 1 步以完成 Ubuntu 编译依赖安装。\n（若重启后仍报错，请进 BIOS 开启 CPU 虚拟化 VT-x / AMD SVM。）";
                        AppendLog("[提示] " + rbMsg.Replace("\n", " "));
                        Invoke(new Action(delegate { MessageBox.Show(this, rbMsg, "需要重启电脑以启用 WSL2", MessageBoxButtons.OK, MessageBoxIcon.Information); }));
                        return false;
                    }
                    if (wslRc != 0)
                    {
                        AppendLog(string.Format("[错误] WSL2 自动安装/修复未完成（退出码 {0}）。", wslRc));
                        return false;
                    }
                }
                if (needWslDeps)
                {
                    SetProgress(68, "正在安装 WSL2 Ubuntu 编译依赖与内置工具链...");
                    return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\build-pkr110.ps1", "-Target deps", AppendLog, false) == 0;
                }
                AppendLog("[OK] 所有缺失环境已安装完成！");
                return true;
            }
            if (id == "backup")
            {
                if (StepEngine.FindTool(ctx.RepoRoot, "adb.exe") == null)
                {
                    AppendLog("[提示] 未检测到 adb.exe，正在自动下载 platform-tools ...");
                    StepEngine.EnsurePlatformTools(ctx, AppendLog, SetProgress);
                }
                SetProgress(15, "正在检测 ADB 连接与 Root 权限...");
                AdbRootCheckResult rootCheck = StepEngine.CheckAdbRoot(ctx, AppendLog);
                if (!rootCheck.AdbFound)
                {
                    Invoke(new Action(delegate { MessageBox.Show(this, "未找到 adb.exe，请先执行步骤 1 安装 Android platform-tools。", "缺少 ADB 工具", MessageBoxButtons.OK, MessageBoxIcon.Warning); }));
                    return false;
                }
                if (!rootCheck.DeviceConnected)
                {
                    string devMsg = "未检测到已授权的 ADB 设备（" + rootCheck.Detail + "）。\n\n请检查数据线连接、开启「USB 调试」并授权电脑。";
                    Invoke(new Action(delegate { MessageBox.Show(this, devMsg, "未检测到已授权的 ADB 设备", MessageBoxButtons.OK, MessageBoxIcon.Warning); }));
                    return false;
                }
                if (!rootCheck.HasRoot)
                {
                    string guide = StepEngine.GetAdbRootGuideText();
                    AppendLog(guide);
                    Invoke(new Action(delegate { MessageBox.Show(this, guide, "未获得 ADB Root 权限 — 请先开启", MessageBoxButtons.OK, MessageBoxIcon.Warning); }));
                    return false;
                }
                AppendLog("[OK] ADB Root 权限检测通过（模式: " + rootCheck.RootMode + "，uid=0）。");
                SetProgress(35, "已获得 ADB Root 权限，正在识别槽位并只读备份 GPT...");
                StepEngine.DetectPhoneInfo(ctx, AppendLog);
                return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\partition-pkr110.ps1", "-Mode backup -AutoDownloadPlatformTools", HandleProcessOutput, false) == 0;
            }
            if (id == "dl_ipsw")
            {
                if (!string.IsNullOrEmpty(ctx.IpswPath) && File.Exists(ctx.IpswPath)) { AppendLog("[跳过下载] 使用本地 IPSW: " + ctx.IpswPath); return true; }
                RemoteAssetInfo info = NetHelper.QueryIpswInfo();
                if (info == null) { AppendLog("[错误] 无法从 api.ipsw.me 查询 23G90，请手动下载后点「选择本地 .ipsw」。"); return false; }
                string dest = Path.Combine(ctx.RepoRoot, @"inputs\" + info.Name);
                if (File.Exists(dest) && new FileInfo(dest).Length > 0 && (info.SizeBytes <= 0 || new FileInfo(dest).Length == info.SizeBytes))
                {
                    AppendLog("[沿用缓存] 检测到 inputs\\ 已有完整 IPSW，跳过重复下载: " + dest);
                    ctx.IpswPath = dest;
                    SetProgress(100, "已沿用本地完整 IPSW");
                    return true;
                }
                AppendLog(string.Format("已找到: {0} ({1:0.00} GiB) -> {2}（8 线程并发下载 + 断点续传）", info.Name, info.SizeBytes / 1073741824.0, dest));
                NetHelper.DownloadFile(info.Url, dest, delegate(long d, long t, double spd) {
                    if (t > 0)
                    {
                        int pct = (int)Math.Min(100L, d * 100L / t);
                        string spdTxt = spd > 1024 ? string.Format("{0:0.0} MB/s", spd / 1048576.0) : "测速中";
                        string etaTxt = "";
                        if (spd > 10240 && t > d)
                        {
                            int etaSec = (int)Math.Ceiling((t - d) / spd);
                            etaTxt = string.Format(", 预计剩余 {0}分{1:00}秒", etaSec / 60, etaSec % 60);
                        }
                        SetProgress(pct, string.Format("正在 8 线程下载 {0}: {1:0.0}/{2:0.0} MB ({3}{4})", info.Name, d / 1048576.0, t / 1048576.0, spdTxt, etaTxt));
                    }
                }, AppendLog, 8);
                ctx.IpswPath = dest;
                return true;
            }
            return ExecuteStepPart2(st);
        }

        private bool ExecuteStepPart2(WizardStep st)
        {
            string id = st.Id;
            if (id == "unpack")
            {
                if (!ctx.ForceUnpackIpsw)
                {
                    SetProgress(5, "正在检查本地是否已有解密解包过的 IPSW 缓存...");
                    UnpackedIpswCacheInfo cache = StepEngine.CheckUnpackedIpswCache(ctx, AppendLog);
                    if ((cache.HasDmgs || cache.HasUnpackedTree) && cache.MatchesSelectedIpsw && (!ctx.MakeApfs || cache.HasWinApfs))
                    {
                        AppendLog(string.Format("[沿用缓存] 已检测到本地完整缓存（DMG={0}，目录树={1}，版本={2}），跳过重复解密！",
                            cache.HasDmgs ? "有" : "无",
                            cache.HasUnpackedTree ? "完整" : "无",
                            string.IsNullOrEmpty(cache.IosVersion) ? "未知" : cache.IosVersion));
                        SetProgress(100, "已沿用本地 IPSW 缓存");
                        return true;
                    }
                }
                string ipswArg = string.IsNullOrEmpty(ctx.IpswPath) ? "" : ("-Ipsw \"" + ctx.IpswPath + "\" ");
                string flags = (ctx.MakeApfs ? "-MakeApfs " : "") + (ctx.ForceUnpackIpsw ? "-Force " : "");
                return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\unpack-ipsw.ps1", (ipswArg + flags).Trim(), HandleProcessOutput, false) == 0;
            }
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
                        AppendLog("[沿用缓存] 已检测到本地 TWRP 镜像: " + ctx.TwrpPath);
                        SetProgress(100, "已沿用本地 TWRP 缓存");
                        return true;
                    }
                }
                string url = ctx.TwrpUrl;
                string destName = "twrp-pkr110-android" + (string.IsNullOrEmpty(ctx.AndroidVersion) ? "stock" : ctx.AndroidVersion) + ".img";
                if (string.IsNullOrEmpty(url))
                {
                    string builtInPath = StepEngine.EnsureBuiltInTwrp(ctx.RepoRoot, AppendLog, SetProgress);
                    if (!string.IsNullOrEmpty(builtInPath) && File.Exists(builtInPath)) { ctx.TwrpPath = builtInPath; return true; }
                    RemoteAssetInfo tw = NetHelper.QueryTwrpRelease(ctx.AndroidVersion);
                    if (tw == null) { AppendLog("[提示] 未找到内置 TWRP，请在上方填入 URL 或选择本地 .img。"); return false; }
                    url = tw.Url; destName = tw.Name;
                }
                else if (File.Exists(url)) { ctx.TwrpPath = url; return true; }
                string dest = Path.Combine(ctx.RepoRoot, @"inputs\" + destName);
                NetHelper.DownloadFile(url, dest, delegate(long d, long t) { if (t > 0) SetProgress((int)(d * 100 / t), string.Format("正在下载 {0}: {1:0.0}/{2:0.0} MB", destName, d / 1048576.0, t / 1048576.0)); }, AppendLog);
                ctx.TwrpPath = dest;
                return true;
            }
            if (id == "pull")
            {
                if (!ctx.ForcePullPhone)
                {
                    PhonePullCacheInfo pc = StepEngine.CheckPhonePullCache(ctx, AppendLog);
                    if (pc.IsComplete) { AppendLog("[沿用缓存] 已检测到本地完整手机固件与设备树，直接复用！"); SetProgress(100, "已沿用本地固件缓存"); return true; }
                }
                if (StepEngine.FindTool(ctx.RepoRoot, "adb.exe") == null)
                    StepEngine.EnsurePlatformTools(ctx, AppendLog, SetProgress);
                AdbRootCheckResult rcPull = StepEngine.CheckAdbRoot(ctx, AppendLog);
                if (!rcPull.DeviceConnected)
                {
                    Invoke(new Action(delegate { MessageBox.Show(this, "未检测到已授权的 ADB 设备（" + rcPull.Detail + "）。\n\n请检查数据线连接、开启「USB 调试」并授权电脑。", "未检测到已授权设备", MessageBoxButtons.OK, MessageBoxIcon.Warning); }));
                    return false;
                }
                if (!rcPull.HasRoot)
                {
                    string guide = StepEngine.GetAdbRootGuideText();
                    AppendLog(guide);
                    Invoke(new Action(delegate { MessageBox.Show(this, guide, "未获得 ADB Root 权限 — 请先开启", MessageBoxButtons.OK, MessageBoxIcon.Warning); }));
                    return false;
                }
                return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\pull-phone.ps1", "-AutoDownloadPlatformTools" + (ctx.ForcePullPhone ? " -Force" : ""), HandleProcessOutput, false) == 0;
            }
            if (id == "twrp")
            {
                if (string.IsNullOrEmpty(ctx.TwrpPath) || !File.Exists(ctx.TwrpPath))
                {
                    string cached = StepEngine.FindCachedTwrp(ctx.RepoRoot);
                    if (!string.IsNullOrEmpty(cached)) ctx.TwrpPath = cached;
                    else
                    {
                        string builtIn = StepEngine.EnsureBuiltInTwrp(ctx.RepoRoot, AppendLog, SetProgress);
                        if (!string.IsNullOrEmpty(builtIn)) ctx.TwrpPath = builtIn;
                    }
                }
                bool ready = false, needDec = false, mtpOn = false, timedOut = false;
                Action<string> onLine = delegate(string line) {
                    if (line != null)
                    {
                        if (line.IndexOf("[TWRP_READY]", StringComparison.Ordinal) >= 0) ready = true;
                        if (line.IndexOf("[TWRP_NEED_DECRYPT]", StringComparison.Ordinal) >= 0) needDec = true;
                        if (line.IndexOf("[TWRP_MTP_STILL_ON]", StringComparison.Ordinal) >= 0) mtpOn = true;
                        if (line.IndexOf("[TWRP_WAIT_TIMEOUT]", StringComparison.Ordinal) >= 0) timedOut = true;
                    }
                    HandleProcessOutput(line);
                };
                string tArg = string.IsNullOrEmpty(ctx.TwrpPath) ? "" : ("-TwrpImage \"" + ctx.TwrpPath + "\" ");
                bool ok = StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\flash-pkr110.ps1", "-Mode flash-twrp -FromAdb -AutoDownloadPlatformTools " + tArg + (ctx.TwrpBootOnly ? "-BootOnly" : "-Force"), onLine, false) == 0;
                if (ok && needDec) Invoke(new Action(delegate { MessageBox.Show(this, "手机已进入 TWRP，请在手机屏幕输入锁屏密码解密 /data。", "需要解密 /data", MessageBoxButtons.OK, MessageBoxIcon.Information); }));
                else if (ok && mtpOn) Invoke(new Action(delegate { MessageBox.Show(this, "请在 TWRP 挂载菜单手动禁用 MTP。", "需要关闭 MTP", MessageBoxButtons.OK, MessageBoxIcon.Warning); }));
                else if (ok && timedOut) Invoke(new Action(delegate { MessageBox.Show(this, "等待 TWRP ADB 超时，请重插数据线后重试。", "等待超时", MessageBoxButtons.OK, MessageBoxIcon.Warning); }));
                else if (ok && ready) AppendLog("[完成] TWRP 已全自动就绪，可直接执行第 8 步！");
                return ok;
            }
            return ExecuteStepPart3(st);
        }

        private bool HasGptBackup()
        {
            try
            {
                string backupsDir = Path.Combine(ctx.RepoRoot, "backups");
                if (!Directory.Exists(backupsDir)) return false;
                foreach (string d in Directory.GetDirectories(backupsDir, "gpt-*"))
                {
                    if (File.Exists(Path.Combine(d, "gpt-primary.live"))) return true;
                }
            }
            catch { }
            return false;
        }

        private static bool HasValidBuildAbiStamp(string repoRoot)
        {
            try
            {
                string stampPath = Path.Combine(repoRoot, @"out\build-abi.ver");
                if (!File.Exists(stampPath)) return false;
                return File.ReadAllText(stampPath, System.Text.Encoding.UTF8).Trim() == "stage58i-clang24-arm64e-v1";
            }
            catch { return false; }
        }

        private bool ExecuteStepPart3(WizardStep st)
        {
            string id = st.Id;
            if (id == "shrink")
            {
                if (!HasGptBackup())
                {
                    DialogResult warn = DialogResult.No;
                    Invoke(new Action(delegate {
                        warn = MessageBox.Show(this, "未检测到本地原厂 GPT 备份（backups\\gpt-*\\gpt-primary.live）。\n\n强烈建议先回到第 2 步完成只读备份再进行缩容操作！\n确定仍要继续吗？", "缺少原厂 GPT 备份警告", MessageBoxButtons.YesNo, MessageBoxIcon.Warning, MessageBoxDefaultButton.Button2);
                    }));
                    if (warn != DialogResult.Yes) { AppendLog("[已取消] 请先执行第 2 步备份原厂 GPT。"); return false; }
                }
                return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\partition-pkr110.ps1", "-Mode partition -IosGib " + ctx.IosGib + " -AutoDownloadPlatformTools", AppendLog, true) == 0;
            }
            if (id == "flash_ios")
            {
                string iArg = string.IsNullOrEmpty(ctx.IpswPath) ? "" : ("-Ipsw \"" + ctx.IpswPath + "\" ");
                return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\install-ios-partitions.ps1", "-AutoDownloadPlatformTools " + iArg + (ctx.ForceFlashIosPartitions ? "-Force" : ""), HandleProcessOutput, false) == 0;
            }
            if (id == "build")
            {
                string bootImg = Path.Combine(ctx.RepoRoot, @"out\boot-ios-pkr110-stage58i.img");
                bool imgExists = File.Exists(bootImg) && new FileInfo(bootImg).Length == 100663296L;
                if (imgExists && HasValidBuildAbiStamp(ctx.RepoRoot))
                {
                    DialogResult reuse = DialogResult.Yes;
                    Invoke(new Action(delegate {
                        reuse = MessageBox.Show(this, "检测到本地已存在有效的 96 MiB 启动镜像（clang-24 完整 arm64e ABI）：\n" + bootImg + "\n\n「是」= 直接复用（秒过本步）\n「否」= 重新编译覆盖", "已存在启动镜像", MessageBoxButtons.YesNo, MessageBoxIcon.Question, MessageBoxDefaultButton.Button1);
                    }));
                    if (reuse == DialogResult.Yes)
                    {
                        AppendLog("[沿用缓存] 直接复用现有 96 MiB 启动镜像: " + bootImg);
                        SetProgress(100, "已沿用本地 96 MiB 启动镜像");
                        return true;
                    }
                }
                else if (imgExists)
                {
                    AppendLog("[ABI 升级] 检测到旧版镜像（非完整 arm64e clang-24 编译），将自动重新编译用户态并重打包启动镜像...");
                }
                SetProgress(2, "正在启动单次全流程构建（UEFI + 用户态 + Ramdisk + 内核 + 96 MiB 镜像）...");
                if (StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\build-pkr110.ps1", "-Target full", HandleProcessOutput, false) != 0) return false;
                if (!File.Exists(bootImg) || new FileInfo(bootImg).Length != 100663296L) { AppendLog("[错误] 未生成有效的 96 MiB 启动镜像: " + bootImg); return false; }
                SetProgress(100, "96 MiB 启动镜像编译完成");
                AppendLog("[OK] 已生成并校验 96 MiB 启动镜像: " + bootImg);
                return true;
            }
            if (id == "boot")
            {
                string bootImg = Path.Combine(ctx.RepoRoot, @"out\boot-ios-pkr110-stage58i.img");
                if (!File.Exists(bootImg) || new FileInfo(bootImg).Length != 100663296L)
                {
                    AppendLog("[错误] 未找到有效的 96 MiB 启动镜像: " + bootImg);
                    Invoke(new Action(delegate { MessageBox.Show(this, "未找到有效的 96 MiB 启动镜像：\n" + bootImg + "\n\n请先执行第 10 步编译生成后再启动。", "缺少启动镜像", MessageBoxButtons.OK, MessageBoxIcon.Warning); }));
                    return false;
                }
                StepEngine.DetectPhoneInfo(ctx, AppendLog);
                if (ctx.UseRamBoot)
                    return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\flash-pkr110.ps1", "-Mode ramboot -FromAdb -AutoDownloadPlatformTools", AppendLog, false) == 0;
                return StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\flash-pkr110.ps1", "-Mode flash-opposite -FromAdb -AutoDownloadPlatformTools", AppendLog, true) == 0;
            }
            return false;
        }

        private void RunRebootToIos()
        {
            if (busy) return;
            SetBusy(true);
            SetProgress(10, "正在检测手机是否已刷入 iOS 26 及历史启动方式...");
            AppendLog("\n========== 开始: 检测并重启到 iOS 26 ==========");
            Thread th = new Thread(delegate() {
                IosDeviceProbeResult pr = StepEngine.ProbeIosDeviceState(ctx, AppendLog);
                UpdateDeviceBadge(pr);
                BeginInvoke(new Action(delegate() {
                    if (pr.ConnState == "none")
                    {
                        SetBusy(false); SetProgress(0, "未检测到在线手机");
                        MessageBox.Show(this, "未检测到在线手机。\n请将手机连接电脑（安卓 USB 调试、TWRP 或 Fastboot 模式均可）。", "未检测到手机", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                        return;
                    }
                    if (pr.ConnState == "ios_running")
                    {
                        SetBusy(false); SetProgress(100, "手机已在 iOS 26 系统中");
                        MessageBox.Show(this, "手机当前已经在 iOS 26 系统中运行（hotd 在线），无需重启！", "提示", MessageBoxButtons.OK, MessageBoxIcon.Information);
                        return;
                    }
                    if (!pr.HasIosInstalled)
                    {
                        SetBusy(false); SetProgress(0, "未检测到 iOS 26 系统");
                        MessageBox.Show(this, "检测结果：手机上未发现 iOS 26 系统分区（darwin / darwin_var）。\n\n当前状态：" + pr.ConnLabel + "\n请先完成左侧安装向导后再使用「重启到 iOS 26」。", "未刷入 iOS 26", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                        return;
                    }
                    if ((pr.ConnState == "android" || pr.ConnState == "twrp") && pr.HasRootAdb && !pr.HasValidApfs)
                    {
                        SetBusy(false); SetProgress(0, "iOS 分区缺少有效 APFS 系统");
                        MessageBox.Show(this, "检测到 darwin / darwin_var 分区，但尚未刷入有效的 APFS 系统（缺少 NXSB 签名）。\n请先执行左侧第 9 步刷入 iOS 系统分区。", "iOS 系统未刷写完成", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                        return;
                    }
                    string imgPath = pr.LocalBootImgPath;
                    if (pr.BootMode != "opposite_slot" && !pr.HasLocalBootImg)
                    {
                        DialogResult pick = MessageBox.Show(this, "检测到之前刷入 iOS 26 的方式为【" + pr.BootModeLabel + "】，\n但本地未找到 96 MiB 启动镜像：\n" + imgPath + "\n\n是否现在手动选择本地 96 MiB .img 启动镜像？", "选择 RAM-boot 启动镜像", MessageBoxButtons.YesNo, MessageBoxIcon.Question);
                        if (pick != DialogResult.Yes) { SetBusy(false); SetProgress(0, "已取消"); return; }
                        OpenFileDialog ofd = new OpenFileDialog { Filter = "iOS 26 启动镜像 (*.img)|*.img|所有文件 (*.*)|*.*" };
                        if (ofd.ShowDialog(this) != DialogResult.OK) { SetBusy(false); SetProgress(0, "已取消"); return; }
                        imgPath = ofd.FileName;
                    }
                    string summary = "已完成自动检测：\n\n• 当前手机状态：" + pr.ConnLabel + "\n• iOS 26 分区：已安装（APFS 有效）\n• 之前启动方式：" + pr.BootModeLabel + "\n\n" +
                        (pr.BootMode == "opposite_slot"
                            ? ("将自动切换活动槽位至 Slot " + pr.OppositeSlot + " 并重启进入 iOS 26。")
                            : ("将自动进入 Fastboot 并通过 RAM-boot 发送 96 MiB 镜像启动 iOS 26（不动任何槽位）。\n镜像：" + Path.GetFileName(imgPath))) +
                        "\n\n确定立即重启到 iOS 26 吗？";
                    if (MessageBox.Show(this, summary, "确认重启到 iOS 26", MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes)
                    {
                        SetBusy(false); SetProgress(0, "已取消重启到 iOS 26");
                        return;
                    }
                    StartRebootIosWorker(pr, imgPath);
                }));
            });
            th.IsBackground = true;
            th.Start();
        }

        private void StartRebootIosWorker(IosDeviceProbeResult pr, string imgPath)
        {
            SetProgress(30, "正在重启到 iOS 26（" + pr.BootModeLabel + "）...");
            Thread runTh = new Thread(delegate() {
                string args = "-Mode reboot-ios -AutoDownloadPlatformTools -AndroidSlot " + pr.AndroidSlot;
                if (pr.BootMode != "opposite_slot" && !string.IsNullOrEmpty(imgPath))
                    args += " -Image \"" + imgPath + "\"";
                int rc = StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\flash-pkr110.ps1", args, AppendLog, false);
                IosDeviceProbeResult after = StepEngine.ProbeIosDeviceState(ctx, null);
                UpdateDeviceBadge(after);
                BeginInvoke(new Action(delegate() {
                    SetBusy(false);
                    SetProgress(rc == 0 ? 100 : 0, rc == 0 ? "已发送重启到 iOS 26 指令" : "重启到 iOS 26 失败，请查看日志");
                }));
            });
            runTh.IsBackground = true;
            runTh.Start();
        }

        private void DetectInitialStepStatesAsync()
        {
            if (isPreview) return;
            Thread th = new Thread(delegate() {
                bool backupDone = false, ipswDone = false, unpackDone = false, twrpDone = false, pullDone = false, buildDone = false;
                string foundIpsw = "", foundTwrp = "";
                try
                {
                    backupDone = File.Exists(ctx.SlotRecordPath()) && HasGptBackup();
                    string inputsDir = Path.Combine(ctx.RepoRoot, "inputs");
                    if (Directory.Exists(inputsDir))
                    {
                        foreach (string f in Directory.GetFiles(inputsDir, "*.ipsw"))
                        {
                            if (new FileInfo(f).Length > 1073741824L) { ipswDone = true; foundIpsw = f; break; }
                        }
                    }
                    unpackDone = File.Exists(Path.Combine(ctx.RepoRoot, @"out\ipsw-unpacked\UNPACK_LOCATION.txt"));
                    string ct = StepEngine.FindCachedTwrp(ctx.RepoRoot);
                    if (!string.IsNullOrEmpty(ct)) { twrpDone = true; foundTwrp = ct; }
                    pullDone = StepEngine.CheckPhonePullCache(ctx, null).IsComplete;
                    string bootImg = Path.Combine(ctx.RepoRoot, @"out\boot-ios-pkr110-stage58i.img");
                    buildDone = File.Exists(bootImg) && new FileInfo(bootImg).Length == 100663296L && HasValidBuildAbiStamp(ctx.RepoRoot);
                }
                catch { }
                if (IsDisposed) return;
                BeginInvoke(new Action(delegate() {
                    if (IsDisposed || busy) return;
                    if (!string.IsNullOrEmpty(foundIpsw) && string.IsNullOrEmpty(ctx.IpswPath)) ctx.IpswPath = foundIpsw;
                    if (!string.IsNullOrEmpty(foundTwrp) && string.IsNullOrEmpty(ctx.TwrpPath)) ctx.TwrpPath = foundTwrp;
                    Dictionary<string, bool> map = new Dictionary<string, bool>();
                    map["backup"] = backupDone; map["dl_ipsw"] = ipswDone; map["unpack"] = unpackDone;
                    map["dl_twrp"] = twrpDone; map["pull"] = pullDone; map["build"] = buildDone;
                    int marked = 0;
                    foreach (WizardStep s in steps)
                    {
                        bool isDone;
                        if (map.TryGetValue(s.Id, out isDone) && isDone && s.Status == StepStatus.Pending)
                        {
                            s.Status = StepStatus.Done;
                            marked++;
                        }
                    }
                    if (marked > 0)
                    {
                        RefreshStepList();
                        int firstPending = -1;
                        for (int i = 0; i < steps.Count; i++)
                        {
                            if (steps[i].Status == StepStatus.Pending) { firstPending = i; break; }
                        }
                        if (firstPending >= 0) SelectStep(firstPending);
                        AppendLog(string.Format("[自动续传] 检测到本地已有 {0} 步缓存产物，已自动标记完成并定位到下一步。", marked));
                    }
                }));
            });
            th.IsBackground = true;
            th.Start();
        }

        private static bool IsZipLikeIpa(string path)
        {
            try
            {
                FileInfo fi = new FileInfo(path);
                if (!fi.Exists || fi.Length < 4) return false;
                byte[] hdr = new byte[2];
                using (FileStream fs = File.OpenRead(path))
                {
                    if (fs.Read(hdr, 0, 2) < 2) return false;
                }
                return (hdr[0] == 0x50 && hdr[1] == 0x4B);
            }
            catch { return false; }
        }

        private void RunInstallIpa()
        {
            if (busy) return;
            string[] files;
            using (OpenFileDialog ofd = new OpenFileDialog())
            {
                ofd.Title = "选择要安装到 iOS 26 的已砸壳安装包 (.ipa / .tipa)";
                ofd.Filter = "iOS 已砸壳安装包 (*.ipa;*.tipa)|*.ipa;*.tipa|所有文件 (*.*)|*.*";
                ofd.Multiselect = true;
                ofd.CheckFileExists = true;
                if (ofd.ShowDialog(this) != DialogResult.OK || ofd.FileNames == null || ofd.FileNames.Length == 0)
                    return;
                files = ofd.FileNames;
            }

            List<string> valid = new List<string>();
            List<string> invalid = new List<string>();
            foreach (string f in files)
            {
                if (IsZipLikeIpa(f)) valid.Add(f);
                else invalid.Add(Path.GetFileName(f));
            }
            if (valid.Count == 0)
            {
                MessageBox.Show(this, "所选文件不是有效的 IPA/TIPA 安装包（缺少 ZIP/PK 文件头或文件为空）：\n• " + string.Join("\n• ", invalid.ToArray()), "安装包无效", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }
            if (invalid.Count > 0)
            {
                AppendLog("[警告] 已跳过无效文件: " + string.Join(", ", invalid.ToArray()));
            }

            SetBusy(true);
            SetProgress(5, "准备安装已砸壳 IPA 到 iOS 26...");
            AppendLog(string.Format("\n========== 开始: 安装已砸壳 IPA（共 {0} 个） ==========", valid.Count));
            Thread th = new Thread(delegate() {
                List<string> okList = new List<string>();
                List<string> failList = new List<string>();
                if (!StepEngine.EnsureWindowsPython(ctx, AppendLog, SetProgress))
                {
                    BeginInvoke(new Action(delegate() {
                        SetBusy(false);
                        SetProgress(0, "缺少 Windows Python 3，无法连接 iOS 26");
                        MessageBox.Show(this, "未能准备好 Windows Python 3（用于 Dual-CDC 连接 iOS 26）。\n请先运行左侧第 1 步或检查网络后重试。", "缺少运行环境", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    }));
                    return;
                }
                for (int i = 0; i < valid.Count; i++)
                {
                    string ipa = valid[i];
                    string name = Path.GetFileName(ipa);
                    int p0 = (i * 100) / valid.Count;
                    int p1 = ((i + 1) * 100) / valid.Count;
                    AppendLog(string.Format("[{0}/{1}] 正在安装: {2}", i + 1, valid.Count, name));
                    Action<string> onLine = delegate(string line) {
                        if (line != null && line.StartsWith("[PROGRESS] ", StringComparison.Ordinal))
                        {
                            string body = line.Substring(11);
                            int bar = body.IndexOf('|');
                            int subPct = 0;
                            string detail = body.Trim();
                            if (bar > 0) { int.TryParse(body.Substring(0, bar).Trim(), out subPct); detail = body.Substring(bar + 1).Trim(); }
                            int mapped = p0 + ((p1 - p0) * Math.Max(0, Math.Min(100, subPct))) / 100;
                            SetProgress(mapped, string.Format("[{0}/{1}] {2}", i + 1, valid.Count, detail));
                            AppendLog(string.Format("[进度 {0}%] {1}", mapped, detail));
                            return;
                        }
                        AppendLog(line);
                    };
                    int rc = StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\install-ipa.ps1", "-IpaPath \"" + ipa + "\"", onLine, false);
                    if (rc == 0) { okList.Add(name); AppendLog("[完成] 安装成功: " + name); }
                    else { failList.Add(name); AppendLog(string.Format("[失败] 安装失败: {0}（退出码 {1}）", name, rc)); }
                }
                IosDeviceProbeResult after = StepEngine.ProbeIosDeviceState(ctx, null);
                UpdateDeviceBadge(after);
                BeginInvoke(new Action(delegate() {
                    SetBusy(false);
                    bool allOk = (failList.Count == 0);
                    SetProgress(allOk ? 100 : (okList.Count > 0 ? 50 : 0), allOk ? string.Format("已完成安装 {0} 个 IPA", okList.Count) : string.Format("安装结束：成功 {0}，失败 {1}", okList.Count, failList.Count));
                    string msg = string.Format("安装结果汇总：\n\n• 成功：{0} 个", okList.Count);
                    if (okList.Count > 0) msg += "\n  " + string.Join("\n  ", okList.ToArray());
                    if (failList.Count > 0)
                    {
                        msg += string.Format("\n\n• 失败：{0} 个\n  ", failList.Count) + string.Join("\n  ", failList.ToArray());
                        msg += "\n\n请确认手机已启动进入 iOS 26 桌面并连接 USB 数据线（hotd / Dual-CDC 在线），详见下方日志。";
                    }
                    else
                    {
                        msg += "\n\n已通过 trollstorehelper 完成永久签名安装，请直接查看 iOS 26 桌面！";
                    }
                    MessageBox.Show(this, msg, allOk ? "IPA 安装完成" : "IPA 安装部分/全部失败", MessageBoxButtons.OK, allOk ? MessageBoxIcon.Information : MessageBoxIcon.Warning);
                }));
            });
            th.IsBackground = true;
            th.Start();
        }

        private void RunQuickSwitchAndroid()
        {
            if (busy) return;
            string slotDesc = ctx.AndroidSlotDetected ? ("Slot " + ctx.AndroidSlot) : "自动识别的原厂安卓槽位";
            string msg = "即将自动检测手机当前状态（iOS 26 / Fastboot / xnuloader / TWRP / 安卓），\n并一键切回" + slotDesc + "（不会刷写任何镜像，不改动数据）。\n\n确定立即切回原厂安卓吗？";
            if (MessageBox.Show(this, msg, "一键切回原厂安卓确认", MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes) return;
            SetBusy(true);
            SetProgress(20, "正在检测手机状态并切回原厂安卓...");
            AppendLog("\n========== 开始: 一键切回原厂安卓 ==========");
            Thread th = new Thread(delegate() {
                string slotArg = ctx.AndroidSlotDetected ? (" -AndroidSlot " + ctx.AndroidSlot) : "";
                int rc = StepEngine.RunPowerShellScript(ctx.RepoRoot, @"scripts\windows\flash-pkr110.ps1", "-Mode switch-android" + slotArg + " -AutoDownloadPlatformTools", AppendLog, false);
                IosDeviceProbeResult after = StepEngine.ProbeIosDeviceState(ctx, null);
                UpdateDeviceBadge(after);
                BeginInvoke(new Action(delegate() {
                    SetBusy(false);
                    SetProgress(rc == 0 ? 100 : 0, rc == 0 ? "已完成一键切回原厂安卓" : "切回安卓失败，请查看日志");
                }));
            });
            th.IsBackground = true;
            th.Start();
        }

        private void RunRestoreStockCmd()
        {
            if (busy) return;
            string cmdPath = Path.Combine(ctx.RepoRoot, "restore-stock.cmd");
            if (!File.Exists(cmdPath)) { MessageBox.Show(this, "未找到 restore-stock.cmd: " + cmdPath, "提示", MessageBoxButtons.OK, MessageBoxIcon.Warning); return; }
            string msg = "将打开独立命令行工具 restore-stock.cmd 执行彻底原厂还原：\n• 自动检测手机状态并切回原厂安卓槽位\n• 还原原厂 GPT（移除 darwin*，保留全部安卓数据）\n• 自动在 TWRP 中无损扩回 /data 满容量\n• 自动还原对侧 boot 与原厂 recovery（移除 TWRP）\n\n是否打开并开始？";
            if (MessageBox.Show(this, msg, "打开彻底原厂还原工具", MessageBoxButtons.YesNo, MessageBoxIcon.Warning, MessageBoxDefaultButton.Button2) != DialogResult.Yes) return;
            try
            {
                ProcessStartInfo psi = new ProcessStartInfo();
                psi.FileName = "cmd.exe";
                psi.Arguments = "/c \"" + cmdPath + "\"";
                psi.WorkingDirectory = ctx.RepoRoot;
                Process.Start(psi);
                AppendLog("[提示] 已启动独立窗口: restore-stock.cmd");
            }
            catch (Exception ex) { MessageBox.Show(this, "无法启动 restore-stock.cmd: " + ex.Message); }
        }

        private CleanOptions ShowCleanAllDialog()
        {
            using (Form dlg = new Form())
            {
                dlg.Text = "一键清除所有已产生的文件与环境";
                dlg.Size = new Size(580, 425);
                dlg.FormBorderStyle = FormBorderStyle.FixedDialog;
                dlg.MaximizeBox = false; dlg.MinimizeBox = false;
                dlg.StartPosition = FormStartPosition.CenterParent;
                dlg.Font = new Font("Microsoft YaHei UI", 9f); dlg.BackColor = Color.White;
                Label warn = new Label { Text = "警告：本操作仅清理电脑上由本工具产生的文件与环境，绝不触碰手机。\n若手机仍处于双系统状态，请先将 backups\\ 原厂 GPT 备份拷贝到 U 盘！\n不会删除仓库源码、README.md、restore-stock.cmd 与本程序。", Location = new Point(16, 14), Size = new Size(532, 58), BackColor = Color.FromArgb(254, 242, 242), ForeColor = Color.FromArgb(153, 27, 27), BorderStyle = BorderStyle.FixedSingle, Padding = new Padding(8, 6, 8, 6) };
                CheckBox cbOut = new CheckBox { Text = "产物目录 out\\（解包产物、APFS、内核、启动镜像等）", Checked = true, Location = new Point(20, 86), Size = new Size(520, 26) };
                CheckBox cbInputs = new CheckBox { Text = "输入与下载目录 inputs\\*（IPSW、TWRP、FDT、phone-pull，保留 README.md）", Checked = true, Location = new Point(20, 118), Size = new Size(520, 26) };
                CheckBox cbBackups = new CheckBox { Text = "GPT 与校准备份 backups\\（高危：删除后本地将无原厂 GPT 备份）", Checked = true, Location = new Point(20, 150), Size = new Size(520, 26), ForeColor = Color.FromArgb(185, 28, 28), Font = new Font("Microsoft YaHei UI", 9f, FontStyle.Bold) };
                CheckBox cbTools = new CheckBox { Text = "Windows 工具目录 tools\\（platform-tools / python / usb_driver）与本地配置", Checked = true, Location = new Point(20, 182), Size = new Size(520, 26) };
                CheckBox cbWsl = new CheckBox { Text = "WSL2 构建环境与高速解包缓存（/root/pkr110-oneclick）", Checked = true, Location = new Point(20, 214), Size = new Size(520, 26) };
                CheckBox cbApt = new CheckBox { Text = "同时卸载 WSL2 中由本工具安装的 apt 编译依赖（可选，耗时较长）", Checked = false, Location = new Point(20, 246), Size = new Size(520, 26) };
                CheckBox cbUninstallWsl = new CheckBox { Text = "彻底删除并卸载 WSL2（注销 Ubuntu-24.04、删除 pkr110-wsl、卸载 WSL 组件）", Checked = true, Location = new Point(20, 278), Size = new Size(530, 28), ForeColor = Color.FromArgb(185, 28, 28), Font = new Font("Microsoft YaHei UI", 9f, FontStyle.Bold) };
                ModernButton btnOk = new ModernButton { Text = "确认清除", Location = new Point(340, 330), Size = new Size(100, 34), FillColor = UiTheme.DangerRed, DialogResult = DialogResult.OK };
                ModernButton btnCancel = new ModernButton { Text = "取消", Location = new Point(448, 330), Size = new Size(100, 34), FillColor = Color.FromArgb(241, 245, 249), ForeColor = UiTheme.TextPrimary, BorderColor = UiTheme.CardBorder, DialogResult = DialogResult.Cancel };
                dlg.Controls.AddRange(new Control[] { warn, cbOut, cbInputs, cbBackups, cbTools, cbWsl, cbApt, cbUninstallWsl, btnOk, btnCancel });
                dlg.AcceptButton = btnOk; dlg.CancelButton = btnCancel;
                if (dlg.ShowDialog(this) != DialogResult.OK) return null;
                return new CleanOptions { CleanOut = cbOut.Checked, CleanInputs = cbInputs.Checked, CleanBackups = cbBackups.Checked, CleanTools = cbTools.Checked, CleanWslWork = cbWsl.Checked, CleanWslApt = cbApt.Checked, UninstallWsl = cbUninstallWsl.Checked };
            }
        }

        private void RunCleanAll()
        {
            if (busy) return;
            CleanOptions opts = ShowCleanAllDialog();
            if (opts == null) return;
            if (!opts.CleanOut && !opts.CleanInputs && !opts.CleanBackups && !opts.CleanTools && !opts.CleanWslWork && !opts.CleanWslApt && !opts.UninstallWsl)
            {
                AppendLog("[提示] 未勾选任何清理项，已取消。");
                return;
            }
            List<string> summary = new List<string>();
            if (opts.CleanOut) summary.Add("• out\\ 产物目录");
            if (opts.CleanInputs) summary.Add("• inputs\\*（IPSW、TWRP、FDT、phone-pull，保留 README.md）");
            if (opts.CleanBackups) summary.Add("• backups\\（【高危】原厂 GPT 与校准分区备份）");
            if (opts.CleanTools) summary.Add("• tools\\（platform-tools / python / usb_driver）与 pkr110-build.conf");
            if (opts.CleanWslWork && !opts.UninstallWsl) summary.Add("• WSL2 /root/pkr110-oneclick（构建与高速解包缓存）");
            if (opts.CleanWslApt && !opts.UninstallWsl) summary.Add("• WSL2 apt 编译依赖包");
            if (opts.UninstallWsl) summary.Add("• 【高危】彻底删除并卸载 WSL2（注销 Ubuntu-24.04、删除 pkr110-wsl、卸载 WSL 组件并禁用虚拟化，将弹出 UAC 提权）");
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
                    ctx.IpswPath = ""; ctx.TwrpPath = ""; ctx.TwrpUrl = "";
                    ctx.AndroidVersion = ""; ctx.DeviceCode = "";
                    string savedAfterClean = StepEngine.TryLoadSavedSlot(ctx.RepoRoot);
                    if (!string.IsNullOrEmpty(savedAfterClean))
                    {
                        ctx.AndroidSlot = savedAfterClean;
                        ctx.AndroidSlotDetected = true;
                        ctx.AndroidSlotSource = @"backups\android-slot.txt";
                    }
                    else
                    {
                        ctx.AndroidSlot = "a";
                        ctx.AndroidSlotDetected = false;
                        ctx.AndroidSlotSource = "";
                    }
                    foreach (WizardStep s in steps) s.Status = StepStatus.Pending;
                    SetBusy(false); RefreshStepList(); SelectStep(0);
                    SetProgress(ok ? 100 : 0, ok ? "一键清除完成（所有步骤状态已重置）" : "部分项目清理失败，请查看日志");
                    RefreshDeviceStatusAsync(false);
                }));
            });
            th.IsBackground = true;
            th.Start();
        }

        private void CheckGitHubUpdateAsync(bool manual)
        {
            if (checkingUpdate) return;
            checkingUpdate = true;
            if (manual && btnCheckUpdate != null)
            {
                btnCheckUpdate.Enabled = false;
                btnCheckUpdate.Text = "检测中...";
            }
            Thread th = new Thread(delegate() {
                GitHubUpdateInfo info = NetHelper.QueryGitHubUpdate();
                try
                {
                    BeginInvoke(new Action(delegate() {
                        checkingUpdate = false;
                        if (btnCheckUpdate != null) btnCheckUpdate.Enabled = true;

                        if (info != null && info.Success && info.HasUpdate)
                        {
                            latestUpdateInfo = info;
                            string labelVer = !string.IsNullOrEmpty(info.RemoteTag)
                                ? info.RemoteTag
                                : (string.IsNullOrEmpty(info.RemoteCommitShort) ? "最新" : info.RemoteCommitShort);
                            if (btnUpdatePill != null)
                            {
                                btnUpdatePill.Text = "发现新版本: " + labelVer + " · 点击更新";
                                btnUpdatePill.Visible = true;
                            }
                            if (btnCheckUpdate != null)
                            {
                                btnCheckUpdate.Text = "有新版本";
                                btnCheckUpdate.FillColor = Color.FromArgb(255, 247, 237);
                                btnCheckUpdate.ForeColor = Color.FromArgb(194, 65, 12);
                                btnCheckUpdate.BorderColor = Color.FromArgb(251, 146, 60);
                                btnCheckUpdate.Invalidate();
                            }
                            AppendLog("[更新提示] GitHub 发现新版本（" + info.Reason + "）— 点击顶部橙色提示或底部「有新版本」查看下载链接。");
                            if (manual) ShowUpdateDialog(info);
                        }
                        else if (info != null && info.Success)
                        {
                            latestUpdateInfo = info;
                            if (btnUpdatePill != null) btnUpdatePill.Visible = false;
                            if (btnCheckUpdate != null) btnCheckUpdate.Text = "检查更新";
                            if (manual)
                            {
                                string verLine = "当前版本：" + info.LocalTag + "（构建时间 " + info.LocalBuildUtc + "）\n"
                                    + "GitHub 最新：" + (string.IsNullOrEmpty(info.RemoteTag) ? info.LocalTag : info.RemoteTag)
                                    + (string.IsNullOrEmpty(info.RemoteCommitShort) ? "" : ("（提交 " + info.RemoteCommitShort + "）")) + "\n"
                                    + (string.IsNullOrEmpty(info.RemoteUpdatedUtc) ? "" : ("远端更新时间：" + info.RemoteUpdatedUtc + "\n"))
                                    + "\n当前已是最新版本！是否仍要打开 GitHub 发行版页面查看？";
                                if (MessageBox.Show(this, verLine, "检查更新 — 已是最新", MessageBoxButtons.YesNo, MessageBoxIcon.Information, MessageBoxDefaultButton.Button2) == DialogResult.Yes)
                                {
                                    OpenUrlInBrowser(string.IsNullOrEmpty(info.RemoteReleaseUrl) ? NetHelper.GitHubReleasesPage : info.RemoteReleaseUrl);
                                }
                            }
                        }
                        else
                        {
                            if (btnCheckUpdate != null) btnCheckUpdate.Text = (latestUpdateInfo != null && latestUpdateInfo.HasUpdate) ? "有新版本" : "检查更新";
                            string errMsg = (info == null || string.IsNullOrEmpty(info.ErrorMessage)) ? "无法连接 GitHub" : info.ErrorMessage;
                            if (manual)
                            {
                                if (MessageBox.Show(this, "检查 GitHub 更新失败：\n" + errMsg + "\n\n是否直接在浏览器中打开发行版页面查看？", "检查更新失败", MessageBoxButtons.YesNo, MessageBoxIcon.Warning) == DialogResult.Yes)
                                    OpenUrlInBrowser(NetHelper.GitHubReleasesPage);
                            }
                            else
                            {
                                AppendLog("[提示] 自动检查 GitHub 更新跳过：" + errMsg);
                            }
                        }
                    }));
                }
                catch { checkingUpdate = false; }
            });
            th.IsBackground = true;
            th.Start();
        }

        private void ShowUpdateDialog(GitHubUpdateInfo info)
        {
            if (info == null) { CheckGitHubUpdateAsync(true); return; }
            string sizeLine = "";
            if (info.RemoteAssetSize > 0)
                sizeLine = string.Format("资源包：{0}（{1:0.0} MiB）\n", info.RemoteAssetName, info.RemoteAssetSize / 1048576.0);
            string commitLine = "";
            if (!string.IsNullOrEmpty(info.RemoteCommitShort))
                commitLine = "最新提交：" + info.RemoteCommitShort + (string.IsNullOrEmpty(info.RemoteCommitMessage) ? "" : (" - " + info.RemoteCommitMessage)) + "\n";
            string body = "检测到 GitHub 仓库有更新！\n\n"
                + "原因：" + info.Reason + "\n"
                + "本地版本：" + info.LocalTag + "（" + info.LocalBuildUtc + "）\n"
                + "GitHub 最新：" + (string.IsNullOrEmpty(info.RemoteTag) ? info.LocalTag : info.RemoteTag)
                + (string.IsNullOrEmpty(info.RemoteUpdatedUtc) ? "" : ("（" + info.RemoteUpdatedUtc + "）")) + "\n"
                + commitLine + sizeLine;
            if (!string.IsNullOrEmpty(info.ReleaseHighlights))
                body += "\n更新重点：\n" + info.ReleaseHighlights + "\n";
            body += "\n是否立即在浏览器中打开 GitHub 发行版页面下载最新版本？";
            string targetUrl = string.IsNullOrEmpty(info.RemoteReleaseUrl) ? NetHelper.GitHubReleasesPage : info.RemoteReleaseUrl;
            if (MessageBox.Show(this, body, "发现 GitHub 新版本", MessageBoxButtons.YesNo, MessageBoxIcon.Information) == DialogResult.Yes)
                OpenUrlInBrowser(targetUrl);
        }

        private void OpenUrlInBrowser(string url)
        {
            try { Process.Start(url); }
            catch (Exception ex) { MessageBox.Show(this, "无法打开浏览器: " + ex.Message + "\n地址: " + url, "提示", MessageBoxButtons.OK, MessageBoxIcon.Warning); }
        }

        private void OpenRepoFile(string relPath)
        {
            string p = Path.Combine(ctx.RepoRoot, relPath);
            if (!File.Exists(p)) { MessageBox.Show(this, "未找到文件: " + p, "提示", MessageBoxButtons.OK, MessageBoxIcon.Warning); return; }
            try { Process.Start(p); } catch (Exception ex) { MessageBox.Show(this, "无法打开: " + ex.Message); }
        }
    }
}
