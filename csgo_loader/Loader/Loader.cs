using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Text;
using System.IO;
using System.Linq;
using System.Net;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using System.Windows.Forms;

namespace Loader
{
    // Loader window drawn in the look of the menu: header with logo + tabs, three cards,
    // footer with status and the Load button. Everything is painted by hand (no extra DLLs).
    public class Loader : Form
    {
        // ---- settings of the loader (see README) ----
        const string Product = "FATALITY";
        const string UserName = "User";
        const string DaysLeft = "";                      // e.g. "365 days left", empty = hidden
        const string DllUrl = "paste direct download link for dll here";
        const string DllName = "sys32";
        const string DllFolder = "C:\\Windows\\";
        const int TimeToWait = 40000;                    // ms to wait for the game after launching it
        const string ProcessName = "csgo";

        const int W = 760, H = 440, HeaderH = 58, FooterH = 34;

        enum Stage { Idle, Downloading, Launching, Waiting, Injecting, Done, Failed }

        sealed class Hit
        {
            public Rectangle Rect;
            public string Id;
        }

        readonly List<Hit> hits = new List<Hit>();
        readonly List<string> log = new List<string>();
        readonly Dictionary<string, bool> options = new Dictionary<string, bool>();
        string hover = "";
        string tab = "loader";
        Stage stage = Stage.Idle;
        float progress = 0f;
        string status = "Ready";

        Font fBig, fTitle, fTab, fCard, fSmall, fText, fButton;

        [DllImport("user32.dll")]
        static extern bool ReleaseCapture();
        [DllImport("user32.dll")]
        static extern IntPtr SendMessage(IntPtr hWnd, int msg, int wParam, int lParam);

        public Loader()
        {
            SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.UserPaint | ControlStyles.OptimizedDoubleBuffer
                | ControlStyles.ResizeRedraw | ControlStyles.Selectable, true);
            FormBorderStyle = FormBorderStyle.None;
            StartPosition = FormStartPosition.CenterScreen;
            ClientSize = new Size(W, H);
            BackColor = Theme.Bg;
            Text = Product + " Loader";
            try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }

            fBig = new Font("Segoe UI", 20f, FontStyle.Bold);
            fTitle = new Font("Segoe UI", 12.5f, FontStyle.Bold);
            fTab = new Font("Segoe UI", 9.5f, FontStyle.Regular);
            fCard = new Font("Segoe UI", 10f, FontStyle.Bold);
            fSmall = new Font("Segoe UI", 8f, FontStyle.Regular);
            fText = new Font("Segoe UI", 9.5f, FontStyle.Regular);
            fButton = new Font("Segoe UI", 10f, FontStyle.Bold);

            options["steam"] = true;
            options["delete"] = true;
            options["close"] = true;

            ApplyRound();
            Add("Loader ready.");
        }

        void ApplyRound()
        {
            using (GraphicsPath p = Theme.Round(new RectangleF(0, 0, W, H), 12))
                Region = new Region(p);
        }

        void Add(string line)
        {
            log.Add(line);
            while (log.Count > 6) log.RemoveAt(0);
            Invalidate();
        }

        // ------------------------------------------------------------ painting
        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.TextRenderingHint = TextRenderingHint.ClearTypeGridFit;
            hits.Clear();

            DrawBackground(g);
            DrawHeader(g);
            if (tab == "loader") DrawLoaderTab(g);
            else if (tab == "settings") DrawSettingsTab(g);
            else DrawInfoTab(g);
            DrawFooter(g);
            Theme.Stroke(g, new RectangleF(0.5f, 0.5f, W - 1, H - 1), 12, Theme.CardBorder);
        }

        void DrawBackground(Graphics g)
        {
            using (LinearGradientBrush lg = new LinearGradientBrush(new Rectangle(0, 0, W, H), Color.FromArgb(24, 20, 44), Color.FromArgb(14, 12, 26), 70f))
                g.FillRectangle(lg, 0, 0, W, H);
            // soft crimson glow, top left
            using (GraphicsPath gp = new GraphicsPath())
            {
                gp.AddEllipse(-220, -240, 640, 520);
                using (PathGradientBrush pg = new PathGradientBrush(gp))
                {
                    pg.CenterColor = Color.FromArgb(46, 232, 48, 94);
                    pg.SurroundColors = new[] { Color.FromArgb(0, 232, 48, 94) };
                    g.FillPath(pg, gp);
                }
            }
        }

        void AddHit(string id, Rectangle r)
        {
            hits.Add(new Hit { Rect = r, Id = id });
        }

        void DrawHeader(Graphics g)
        {
            using (SolidBrush b = new SolidBrush(Color.FromArgb(150, 20, 18, 38)))
                g.FillRectangle(b, 0, 0, W, HeaderH);
            using (Pen p = new Pen(Theme.Line))
                g.DrawLine(p, 0, HeaderH, W, HeaderH);

            Theme.Moon(g, 20, 17, 24, Theme.Accent, Color.FromArgb(24, 21, 42));
            string spaced = string.Join(" ", Product.ToCharArray().Select(c => c.ToString()).ToArray());
            Theme.Label(g, spaced, fTitle, Theme.Text, new RectangleF(54, 0, 170, HeaderH), StringAlignment.Near, StringAlignment.Center);

            string[] ids = { "loader", "settings", "info" };
            string[] names = { "Loader", "Settings", "Info" };
            int x = 230;
            for (int i = 0; i < ids.Length; i++)
            {
                SizeF sz = g.MeasureString(names[i], fTab);
                int w = (int)sz.Width + 34;
                Rectangle r = new Rectangle(x, 0, w, HeaderH);
                bool active = tab == ids[i];
                bool hot = hover == "tab_" + ids[i];
                Color c = active ? Theme.Text : (hot ? Theme.Text : Theme.Muted);
                DrawTabIcon(g, ids[i], x + 6, 22, active ? Theme.Accent : c);
                Theme.Label(g, names[i], fTab, c, new RectangleF(x + 24, 0, w - 24, HeaderH), StringAlignment.Near, StringAlignment.Center);
                if (active)
                {
                    Theme.Fill(g, new RectangleF(x + 4, HeaderH - 3, w - 8, 3), 1.5f, Theme.Accent);
                }
                AddHit("tab_" + ids[i], r);
                x += w + 4;
            }

            // user block + window buttons
            Theme.Label(g, UserName, fText, Theme.Text, new RectangleF(W - 260, DaysLeft.Length == 0 ? 0 : 12, 150, DaysLeft.Length == 0 ? HeaderH : 18), StringAlignment.Far, StringAlignment.Center);
            Theme.Label(g, DaysLeft, fSmall, Theme.Muted, new RectangleF(W - 260, 30, 150, 16), StringAlignment.Far, StringAlignment.Center);

            Rectangle min = new Rectangle(W - 98, 17, 24, 24);
            Rectangle close = new Rectangle(W - 62, 17, 24, 24);
            DrawWinButton(g, min, "min", false);
            DrawWinButton(g, close, "close", true);
            AddHit("min", min);
            AddHit("close", close);
            AddHit("drag", new Rectangle(0, 0, W, HeaderH));
        }

        void DrawWinButton(Graphics g, Rectangle r, string id, bool isClose)
        {
            bool hot = hover == id;
            if (hot) Theme.Fill(g, r, 6, isClose ? Theme.Accent : Theme.Field);
            using (Pen p = new Pen(hot ? Color.White : Theme.Muted, 1.6f))
            {
                float cx = r.X + r.Width / 2f, cy = r.Y + r.Height / 2f;
                if (isClose)
                {
                    g.DrawLine(p, cx - 4.5f, cy - 4.5f, cx + 4.5f, cy + 4.5f);
                    g.DrawLine(p, cx - 4.5f, cy + 4.5f, cx + 4.5f, cy - 4.5f);
                }
                else
                {
                    g.DrawLine(p, cx - 5, cy + 3, cx + 5, cy + 3);
                }
            }
        }

        void DrawTabIcon(Graphics g, string id, int x, int y, Color c)
        {
            using (Pen p = new Pen(c, 1.5f))
            {
                if (id == "loader")
                {
                    g.DrawEllipse(p, x, y, 12, 12);
                    g.DrawLine(p, x + 6, y - 2, x + 6, y + 14);
                    g.DrawLine(p, x - 2, y + 6, x + 14, y + 6);
                }
                else if (id == "settings")
                {
                    g.DrawLine(p, x, y + 2, x + 12, y + 2);
                    g.DrawLine(p, x, y + 10, x + 12, y + 10);
                    g.DrawEllipse(p, x + 6, y, 4, 4);
                    g.DrawEllipse(p, x + 2, y + 8, 4, 4);
                }
                else
                {
                    g.DrawEllipse(p, x, y, 12, 12);
                    g.DrawLine(p, x + 6, y + 5, x + 6, y + 9);
                    g.FillEllipse(new SolidBrush(c), x + 5, y + 2.5f, 2, 2);
                }
            }
        }

        Rectangle Body
        {
            get { return new Rectangle(16, HeaderH + 16, W - 32, H - HeaderH - FooterH - 28); }
        }

        void DrawCard(Graphics g, Rectangle r, string title, string sub, string iconId)
        {
            Theme.Fill(g, r, 8, Theme.Card);
            Theme.Stroke(g, r, 8, Theme.CardBorder);
            // icon: small accent ring
            using (Pen p = new Pen(Theme.Accent, 1.6f))
            {
                g.DrawEllipse(p, r.X + 14, r.Y + 15, 11, 11);
                g.FillEllipse(new SolidBrush(Theme.Accent), r.X + 17.5f, r.Y + 18.5f, 4, 4);
            }
            Theme.Label(g, title, fCard, Theme.Text, new RectangleF(r.X + 34, r.Y + 8, r.Width - 100, 26), StringAlignment.Near, StringAlignment.Center);
            Theme.Label(g, sub, fSmall, Theme.Muted, new RectangleF(r.Right - 100, r.Y + 8, 88, 26), StringAlignment.Far, StringAlignment.Center);
            using (Pen p = new Pen(Theme.Line))
                g.DrawLine(p, r.X + 1, r.Y + 40, r.Right - 1, r.Y + 40);
        }

        void DrawRow(Graphics g, Rectangle card, int row, string label, string value, Color valueColor)
        {
            int y = card.Y + 52 + row * 34;
            Theme.Label(g, label, fText, Theme.Text, new RectangleF(card.X + 14, y, 100, 26), StringAlignment.Near, StringAlignment.Center);
            Theme.Label(g, value, fText, valueColor, new RectangleF(card.X + 100, y, card.Width - 114, 26), StringAlignment.Far, StringAlignment.Center);
        }

        void DrawToggleRow(Graphics g, Rectangle card, int row, string key, string label)
        {
            int y = card.Y + 52 + row * 34;
            Theme.Label(g, label, fText, Theme.Text, new RectangleF(card.X + 14, y, card.Width - 80, 26), StringAlignment.Near, StringAlignment.Center);
            Rectangle t = new Rectangle(card.Right - 14 - 36, y + 4, 36, 18);
            bool on = options[key];
            Theme.Fill(g, t, 9, on ? Theme.Accent : Theme.Off);
            float kx = on ? t.Right - 16 : t.X + 2;
            using (SolidBrush b = new SolidBrush(Color.White))
                g.FillEllipse(b, kx, t.Y + 2, 14, 14);
            AddHit("opt_" + key, new Rectangle(card.X, y, card.Width, 26));
        }

        void DrawLoaderTab(Graphics g)
        {
            Rectangle b = Body;
            int gap = 14;
            int lw = (int)(b.Width * 0.56f);
            Rectangle hero = new Rectangle(b.X, b.Y, lw, b.Height);
            Rectangle opt = new Rectangle(hero.Right + gap, b.Y, b.Width - lw - gap, 156);
            Rectangle lg = new Rectangle(opt.X, opt.Bottom + gap, opt.Width, b.Bottom - opt.Bottom - gap);

            // hero card
            Theme.Fill(g, hero, 10, Theme.Card);
            Theme.Stroke(g, hero, 10, Theme.CardBorder);
            using (GraphicsPath gp = new GraphicsPath())
            {
                gp.AddEllipse(hero.X + hero.Width / 2 - 130, hero.Y - 10, 260, 170);
                using (PathGradientBrush pg = new PathGradientBrush(gp))
                {
                    pg.CenterColor = Color.FromArgb(60, 232, 48, 94);
                    pg.SurroundColors = new[] { Color.FromArgb(0, 232, 48, 94) };
                    g.FillPath(pg, gp);
                }
            }
            int cx = hero.X + hero.Width / 2;
            Theme.Moon(g, cx - 28, hero.Y + 26, 56, Theme.Accent, Color.FromArgb(34, 30, 56));
            Theme.Label(g, string.Join(" ", Product.ToCharArray().Select(c => c.ToString()).ToArray()), fBig, Theme.Text, new RectangleF(hero.X, hero.Y + 92, hero.Width, 34), StringAlignment.Center, StringAlignment.Center);
            Theme.Label(g, "Counter-Strike: Global Offensive", fSmall, Theme.Muted, new RectangleF(hero.X, hero.Y + 124, hero.Width, 18), StringAlignment.Center, StringAlignment.Center);

            // status pill
            Rectangle pill = new Rectangle(cx - 60, hero.Y + 152, 120, 24);
            Theme.Fill(g, pill, 12, Theme.Field);
            using (SolidBrush br = new SolidBrush(StageColor()))
                g.FillEllipse(br, pill.X + 12, pill.Y + 8, 8, 8);
            Theme.Label(g, StageName(), fSmall, Theme.Text, new RectangleF(pill.X + 26, pill.Y, pill.Width - 30, pill.Height), StringAlignment.Near, StringAlignment.Center);

            // big load button
            bool busy = stage != Stage.Idle && stage != Stage.Failed;
            Rectangle load = new Rectangle(hero.X + 28, hero.Bottom - 28 - 44, hero.Width - 56, 44);
            bool hl = hover == "load" && !busy;
            Color a = busy ? Theme.AccentDark : (hl ? Theme.AccentHover : Theme.Accent);
            using (GraphicsPath p = Theme.Round(load, 10))
            using (LinearGradientBrush lgb = new LinearGradientBrush(load, a, Color.FromArgb(Math.Max(0, a.R - 40), a.G, Math.Min(255, a.B + 30)), 0f))
                g.FillPath(lgb, p);
            Theme.Label(g, busy ? "Working..." : "Load", fButton, Color.White, load, StringAlignment.Center, StringAlignment.Center);
            if (!busy) AddHit("load", load);

            // progress line above the button
            Rectangle bar = new Rectangle(hero.X + 28, load.Y - 18, hero.Width - 56, 4);
            Theme.Fill(g, bar, 2, Theme.Line);
            if (progress > 0f)
                Theme.Fill(g, new Rectangle(bar.X, bar.Y, Math.Max(6, (int)(bar.Width * Math.Min(1f, progress))), bar.Height), 2, Theme.Accent);

            // options
            DrawCard(g, opt, "Options", "launch", "o");
            DrawToggleRow(g, opt, 0, "steam", "Start the game");
            DrawToggleRow(g, opt, 1, "delete", "Delete file on exit");
            DrawToggleRow(g, opt, 2, "close", "Hide loader on inject");

            // log
            DrawCard(g, lg, "Log", "live", "l");
            int ly = lg.Y + 46;
            int rows = Math.Max(1, (lg.Bottom - ly - 8) / 20);
            foreach (string line in log.Skip(Math.Max(0, log.Count - rows)))
            {
                Theme.Label(g, line, fSmall, Theme.Muted, new RectangleF(lg.X + 14, ly, lg.Width - 28, 20), StringAlignment.Near, StringAlignment.Center);
                ly += 20;
            }
        }

        void DrawSettingsTab(Graphics g)
        {
            Rectangle b = Body;
            int gap = 14;
            int cw = (b.Width - gap) / 2;
            Rectangle c1 = new Rectangle(b.X, b.Y, cw, b.Height);
            Rectangle c2 = new Rectangle(b.X + cw + gap, b.Y, cw, b.Height);

            DrawCard(g, c1, "Launch", "options", "o");
            DrawToggleRow(g, c1, 0, "steam", "Start the game");
            DrawToggleRow(g, c1, 1, "delete", "Delete file on exit");
            DrawToggleRow(g, c1, 2, "close", "Hide loader on inject");

            DrawCard(g, c2, "Paths", "download", "p");
            DrawRow(g, c2, 0, "Folder", DllFolder, Theme.Muted);
            DrawRow(g, c2, 1, "File", DllName + ".dll", Theme.Muted);
            DrawRow(g, c2, 2, "Game", ProcessName + ".exe", Theme.Muted);
            DrawRow(g, c2, 3, "Delay", (TimeToWait / 1000) + " s", Theme.Muted);
        }

        void DrawInfoTab(Graphics g)
        {
            Rectangle b = Body;
            DrawCard(g, b, "Information", Product, "i");
            DrawRow(g, b, 0, "Product", Product, Theme.Text);
            DrawRow(g, b, 1, "User", UserName, Theme.Text);
            DrawRow(g, b, 2, "Loader", "v" + Application.ProductVersion, Theme.Muted);
            Theme.Label(g, "Press Load, the loader downloads the file, starts the game and loads it for you.",
                fSmall, Theme.Muted, new RectangleF(b.X + 14, b.Y + 164, b.Width - 28, 40), StringAlignment.Near, StringAlignment.Near);
        }

        void DrawFooter(Graphics g)
        {
            int y = H - FooterH;
            using (SolidBrush br = new SolidBrush(StageColor()))
                g.FillEllipse(br, 22, y + 14, 7, 7);
            Theme.Label(g, status, fSmall, Theme.Muted, new RectangleF(36, y + 6, W - 200, 22), StringAlignment.Near, StringAlignment.Center);
            Theme.Label(g, Product.ToLower() + " loader", fSmall, Theme.Off, new RectangleF(W - 180, y + 6, 160, 22), StringAlignment.Far, StringAlignment.Center);
        }

        string StageName()
        {
            switch (stage)
            {
                case Stage.Downloading: return "Downloading";
                case Stage.Launching: return "Launching";
                case Stage.Waiting: return "Waiting";
                case Stage.Injecting: return "Loading";
                case Stage.Done: return "Loaded";
                case Stage.Failed: return "Error";
                default: return "Ready";
            }
        }

        Color StageColor()
        {
            if (stage == Stage.Failed) return Theme.Accent;
            if (stage == Stage.Done || stage == Stage.Idle) return Theme.Good;
            return Theme.Warn;
        }

        // ------------------------------------------------------------ input
        string HitAt(Point p)
        {
            for (int i = hits.Count - 1; i >= 0; i--)
                if (hits[i].Rect.Contains(p) && hits[i].Id != "drag") return hits[i].Id;
            return "";
        }

        protected override void OnMouseMove(MouseEventArgs e)
        {
            string h = HitAt(e.Location);
            if (h != hover)
            {
                hover = h;
                Cursor = h == "" ? Cursors.Default : Cursors.Hand;
                Invalidate();
            }
            base.OnMouseMove(e);
        }

        protected override void OnMouseLeave(EventArgs e)
        {
            hover = "";
            Invalidate();
            base.OnMouseLeave(e);
        }

        protected override void OnMouseDown(MouseEventArgs e)
        {
            base.OnMouseDown(e);
            if (e.Button != MouseButtons.Left) return;
            string id = HitAt(e.Location);
            if (id == "")
            {
                if (e.Y < HeaderH)
                {
                    ReleaseCapture();
                    SendMessage(Handle, 0xA1, 0x2, 0);   // WM_NCLBUTTONDOWN, HTCAPTION: drag the window
                }
                return;
            }
            if (id.StartsWith("tab_")) { tab = id.Substring(4); Invalidate(); }
            else if (id.StartsWith("opt_")) { string k = id.Substring(4); options[k] = !options[k]; Invalidate(); }
            else if (id == "close" || id == "exit") Environment.Exit(0);
            else if (id == "min") WindowState = FormWindowState.Minimized;
            else if (id == "load") StartLoad();
        }

        // ------------------------------------------------------------ loading
        void Set(Stage s, string text, float p)
        {
            stage = s;
            status = text;
            progress = p;
            Add(text);
        }

        async void StartLoad()
        {
            if (stage != Stage.Idle && stage != Stage.Failed) return;
            string mainpath = DllFolder + DllName + ".dll";
            try
            {
                Set(Stage.Downloading, "Downloading...", 0.1f);
                await Task.Run(() =>
                {
                    using (WebClient wb = new WebClient())
                        wb.DownloadFile(DllUrl, mainpath);
                });

                if (options["steam"])
                {
                    Set(Stage.Launching, "Starting the game...", 0.25f);
                    Process.Start("steam://rungameid/730");
                }

                Set(Stage.Waiting, "Waiting for the game...", 0.3f);
                int steps = 40;
                for (int i = 0; i < steps; i++)
                {
                    await Task.Delay(TimeToWait / steps);
                    progress = 0.3f + 0.6f * (i + 1) / steps;
                    Invalidate();
                }

                Process csgo = Process.GetProcessesByName(ProcessName).FirstOrDefault();
                if (csgo == null)
                {
                    Set(Stage.Failed, "The game was not found. Start it and press Load again.", 0f);
                    return;
                }

                Set(Stage.Injecting, "Loading...", 0.95f);
                Inject.InjectMethod.Inject(mainpath, ProcessName);
                Set(Stage.Done, "Loaded. Have fun.", 1f);

                if (options["close"]) Hide();
                await Task.Run(() => csgo.WaitForExit());

                if (options["delete"] && File.Exists(mainpath)) File.Delete(mainpath);
                Environment.Exit(0);
            }
            catch (Exception ex)
            {
                Show();
                Set(Stage.Failed, "Error: " + ex.Message, 0f);
            }
        }
    }
}
