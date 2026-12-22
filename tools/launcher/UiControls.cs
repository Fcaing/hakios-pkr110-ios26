using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Windows.Forms;

namespace Pkr110Launcher
{
    public static class UiTheme
    {
        public static readonly Color HeaderDark = Color.FromArgb(15, 23, 42);       // #0F172A
        public static readonly Color HeaderMid = Color.FromArgb(23, 37, 68);        // #172544
        public static readonly Color HeaderAccent = Color.FromArgb(12, 74, 110);    // #0C4A6E
        public static readonly Color SkyAccent = Color.FromArgb(56, 189, 248);      // #38BDF8
        public static readonly Color PrimaryBlue = Color.FromArgb(2, 132, 199);     // #0284C7
        public static readonly Color PrimaryIndigo = Color.FromArgb(79, 70, 229);   // #4F46E5
        public static readonly Color Emerald = Color.FromArgb(5, 150, 105);         // #059669
        public static readonly Color DangerRed = Color.FromArgb(220, 38, 38);       // #DC2626
        public static readonly Color CanvasBg = Color.FromArgb(241, 245, 249);      // #F1F5F9
        public static readonly Color CardBg = Color.White;
        public static readonly Color CardBorder = Color.FromArgb(226, 232, 240);    // #E2E8F0
        public static readonly Color SidebarBg = Color.FromArgb(248, 250, 252);     // #F8FAFC
        public static readonly Color SidebarSelectBg = Color.FromArgb(239, 246, 255); // #EFF6FF
        public static readonly Color TextPrimary = Color.FromArgb(15, 23, 42);      // #0F172A
        public static readonly Color TextSecondary = Color.FromArgb(71, 85, 105);   // #475569
        public static readonly Color TextMuted = Color.FromArgb(100, 116, 139);     // #64748B
        public static readonly Color TerminalBg = Color.FromArgb(11, 17, 32);       // #0B1120
        public static readonly Color TerminalFg = Color.FromArgb(226, 232, 240);    // #E2E8F0

        public static GraphicsPath RoundedRect(Rectangle bounds, int radius)
        {
            GraphicsPath path = new GraphicsPath();
            int d = radius * 2;
            if (d <= 0)
            {
                path.AddRectangle(bounds);
                return path;
            }
            if (d > bounds.Width) d = bounds.Width;
            if (d > bounds.Height) d = bounds.Height;
            path.AddArc(bounds.X, bounds.Y, d, d, 180, 90);
            path.AddArc(bounds.Right - d, bounds.Y, d, d, 270, 90);
            path.AddArc(bounds.Right - d, bounds.Bottom - d, d, d, 0, 90);
            path.AddArc(bounds.X, bounds.Bottom - d, d, d, 90, 90);
            path.CloseFigure();
            return path;
        }

        public static Color ShiftColor(Color c, int delta)
        {
            int r = Math.Max(0, Math.Min(255, c.R + delta));
            int g = Math.Max(0, Math.Min(255, c.G + delta));
            int b = Math.Max(0, Math.Min(255, c.B + delta));
            return Color.FromArgb(c.A, r, g, b);
        }
    }

    public class GradientPanel : Panel
    {
        public Color StartColor = UiTheme.HeaderDark;
        public Color EndColor = UiTheme.HeaderAccent;
        public Color BottomAccentColor = UiTheme.SkyAccent;
        public int BottomAccentHeight = 2;

        public GradientPanel()
        {
            DoubleBuffered = true;
            SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.UserPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
        }

        protected override void OnPaintBackground(PaintEventArgs e)
        {
            Rectangle rc = ClientRectangle;
            if (rc.Width <= 0 || rc.Height <= 0) return;
            using (LinearGradientBrush lg = new LinearGradientBrush(rc, StartColor, EndColor, 18f))
            {
                e.Graphics.FillRectangle(lg, rc);
            }
            if (BottomAccentHeight > 0)
            {
                using (SolidBrush br = new SolidBrush(BottomAccentColor))
                {
                    e.Graphics.FillRectangle(br, 0, rc.Height - BottomAccentHeight, rc.Width, BottomAccentHeight);
                }
            }
        }
    }

    public class CardPanel : Panel
    {
        public int CornerRadius = 10;
        public Color FillColor = Color.White;
        public Color BorderColor = UiTheme.CardBorder;
        public Color LeftAccentColor = Color.Transparent;
        public int LeftAccentWidth = 0;

        public CardPanel()
        {
            DoubleBuffered = true;
            BackColor = Color.Transparent;
            SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.UserPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw | ControlStyles.SupportsTransparentBackColor, true);
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            Rectangle rc = new Rectangle(0, 0, Width - 1, Height - 1);
            if (rc.Width <= 2 || rc.Height <= 2) return;
            using (GraphicsPath path = UiTheme.RoundedRect(rc, CornerRadius))
            {
                using (SolidBrush fill = new SolidBrush(FillColor))
                {
                    g.FillPath(fill, path);
                }
                if (LeftAccentWidth > 0 && LeftAccentColor.A > 0)
                {
                    Region oldClip = g.Clip;
                    g.SetClip(path);
                    using (SolidBrush ab = new SolidBrush(LeftAccentColor))
                    {
                        g.FillRectangle(ab, 0, 0, LeftAccentWidth, Height);
                    }
                    g.Clip = oldClip;
                }
                using (Pen border = new Pen(BorderColor, 1f))
                {
                    g.DrawPath(border, path);
                }
            }
        }
    }

    public class RoundedBadge : Control
    {
        public Color FillColor = UiTheme.PrimaryBlue;
        public Color TextColor = Color.White;
        public Color BorderColor = Color.Transparent;
        public int CornerRadius = 11;

        public RoundedBadge()
        {
            DoubleBuffered = true;
            SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.UserPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw | ControlStyles.SupportsTransparentBackColor, true);
            BackColor = Color.Transparent;
            Font = new Font("Microsoft YaHei UI", 8.2f, FontStyle.Bold);
            Size = new Size(140, 24);
        }

        protected override void OnTextChanged(EventArgs e)
        {
            base.OnTextChanged(e);
            Invalidate();
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.ClearTypeGridFit;
            Rectangle rc = new Rectangle(0, 0, Width - 1, Height - 1);
            if (rc.Width <= 2 || rc.Height <= 2) return;
            using (GraphicsPath path = UiTheme.RoundedRect(rc, CornerRadius))
            {
                using (SolidBrush br = new SolidBrush(FillColor))
                {
                    g.FillPath(br, path);
                }
                if (BorderColor.A > 0)
                {
                    using (Pen pen = new Pen(BorderColor, 1f))
                    {
                        g.DrawPath(pen, path);
                    }
                }
            }
            TextFormatFlags flags = TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix | TextFormatFlags.SingleLine;
            TextRenderer.DrawText(g, Text ?? "", Font, ClientRectangle, TextColor, flags);
        }
    }

    public class ModernButton : Button
    {
        public Color FillColor = UiTheme.PrimaryBlue;
        public Color HoverColor = Color.Empty;
        public Color PressedColor = Color.Empty;
        public Color BorderColor = Color.Transparent;
        public Color DisabledFillColor = Color.FromArgb(203, 213, 225);
        public Color DisabledTextColor = Color.FromArgb(100, 116, 139);
        public int CornerRadius = 7;

        private bool isHover = false;
        private bool isPress = false;

        public ModernButton()
        {
            FlatStyle = FlatStyle.Flat;
            FlatAppearance.BorderSize = 0;
            Cursor = Cursors.Hand;
            ForeColor = Color.White;
            BackColor = Color.Transparent;
            Font = new Font("Microsoft YaHei UI", 8.8f, FontStyle.Bold);
            SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.UserPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw | ControlStyles.SupportsTransparentBackColor, true);
        }

        protected override void OnMouseEnter(EventArgs e)
        {
            isHover = true;
            Invalidate();
            base.OnMouseEnter(e);
        }

        protected override void OnMouseLeave(EventArgs e)
        {
            isHover = false;
            isPress = false;
            Invalidate();
            base.OnMouseLeave(e);
        }

        protected override void OnMouseDown(MouseEventArgs mevent)
        {
            if (mevent.Button == MouseButtons.Left)
            {
                isPress = true;
                Invalidate();
            }
            base.OnMouseDown(mevent);
        }

        protected override void OnMouseUp(MouseEventArgs mevent)
        {
            isPress = false;
            Invalidate();
            base.OnMouseUp(mevent);
        }

        protected override void OnEnabledChanged(EventArgs e)
        {
            Cursor = Enabled ? Cursors.Hand : Cursors.Default;
            Invalidate();
            base.OnEnabledChanged(e);
        }

        protected override void OnPaint(PaintEventArgs pevent)
        {
            Graphics g = pevent.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.ClearTypeGridFit;

            Color parentBg = (Parent != null && Parent.BackColor.A > 0) ? Parent.BackColor : SystemColors.Control;
            if (Parent is GradientPanel)
            {
                // Keep corners clean without painting solid block over gradient
            }
            else
            {
                using (SolidBrush pbg = new SolidBrush(parentBg))
                {
                    g.FillRectangle(pbg, ClientRectangle);
                }
            }

            Color bg = FillColor;
            Color fg = ForeColor;
            if (!Enabled)
            {
                bg = DisabledFillColor;
                fg = DisabledTextColor;
            }
            else if (isPress)
            {
                bg = PressedColor.IsEmpty ? UiTheme.ShiftColor(FillColor, -24) : PressedColor;
            }
            else if (isHover)
            {
                bg = HoverColor.IsEmpty ? UiTheme.ShiftColor(FillColor, 16) : HoverColor;
            }

            Rectangle rc = new Rectangle(0, 0, Width - 1, Height - 1);
            if (rc.Width <= 2 || rc.Height <= 2) return;
            using (GraphicsPath path = UiTheme.RoundedRect(rc, CornerRadius))
            {
                using (SolidBrush br = new SolidBrush(bg))
                {
                    g.FillPath(br, path);
                }
                if (BorderColor.A > 0 && Enabled)
                {
                    using (Pen pen = new Pen(BorderColor, 1f))
                    {
                        g.DrawPath(pen, path);
                    }
                }
            }

            TextFormatFlags flags = TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | TextFormatFlags.SingleLine | TextFormatFlags.NoPrefix | TextFormatFlags.EndEllipsis;
            TextRenderer.DrawText(g, Text ?? "", Font, ClientRectangle, fg, flags);
        }
    }

    public class ModernProgressBar : Control
    {
        private int val = 0;
        public int Maximum = 100;
        public Color TrackColor = Color.FromArgb(226, 232, 240);
        public Color StartColor = UiTheme.PrimaryBlue;
        public Color EndColor = UiTheme.PrimaryIndigo;

        public int Value
        {
            get { return val; }
            set
            {
                int nv = Math.Max(0, Math.Min(Maximum, value));
                if (nv != val)
                {
                    val = nv;
                    Invalidate();
                }
            }
        }

        public ModernProgressBar()
        {
            DoubleBuffered = true;
            Height = 10;
            SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.UserPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            Rectangle rc = new Rectangle(0, 0, Width - 1, Height - 1);
            if (rc.Width <= 2 || rc.Height <= 2) return;
            int radius = Math.Max(2, rc.Height / 2);

            Color parentBg = (Parent != null && Parent.BackColor.A > 0) ? Parent.BackColor : UiTheme.CanvasBg;
            using (SolidBrush bg = new SolidBrush(parentBg))
            {
                g.FillRectangle(bg, ClientRectangle);
            }

            using (GraphicsPath track = UiTheme.RoundedRect(rc, radius))
            {
                using (SolidBrush tb = new SolidBrush(TrackColor))
                {
                    g.FillPath(tb, track);
                }
                if (val > 0 && Maximum > 0)
                {
                    int fillW = (int)Math.Round((double)rc.Width * val / Maximum);
                    if (fillW < radius * 2 && fillW > 0) fillW = Math.Min(rc.Width, radius * 2);
                    Rectangle frc = new Rectangle(0, 0, fillW, rc.Height);
                    Region oldClip = g.Clip;
                    g.SetClip(track);
                    using (LinearGradientBrush fb = new LinearGradientBrush(new Rectangle(0, 0, Math.Max(1, rc.Width), Math.Max(1, rc.Height)), StartColor, EndColor, 0f))
                    {
                        using (GraphicsPath fp = UiTheme.RoundedRect(frc, radius))
                        {
                            g.FillPath(fb, fp);
                        }
                    }
                    g.Clip = oldClip;
                }
            }
        }
    }
}
