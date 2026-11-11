using System.Drawing;
using System.Drawing.Drawing2D;

namespace Loader
{
    // Colours and drawing helpers of the menu look: dark navy panels, rounded cards,
    // crimson accent, pill toggles.
    static class Theme
    {
        public static readonly Color Bg = Color.FromArgb(18, 16, 32);
        public static readonly Color Header = Color.FromArgb(22, 20, 40);
        public static readonly Color Card = Color.FromArgb(26, 24, 48);
        public static readonly Color CardBorder = Color.FromArgb(42, 39, 70);
        public static readonly Color Line = Color.FromArgb(36, 33, 62);
        public static readonly Color Field = Color.FromArgb(32, 30, 58);
        public static readonly Color Accent = Color.FromArgb(232, 48, 94);
        public static readonly Color AccentHover = Color.FromArgb(246, 74, 118);
        public static readonly Color AccentDark = Color.FromArgb(150, 30, 66);
        public static readonly Color Text = Color.FromArgb(232, 230, 245);
        public static readonly Color Muted = Color.FromArgb(130, 127, 164);
        public static readonly Color Off = Color.FromArgb(52, 50, 82);
        public static readonly Color Good = Color.FromArgb(74, 214, 120);
        public static readonly Color Warn = Color.FromArgb(240, 190, 70);

        public static GraphicsPath Round(RectangleF r, float radius)
        {
            float d = radius * 2f;
            GraphicsPath p = new GraphicsPath();
            if (radius <= 0.5f)
            {
                p.AddRectangle(r);
                return p;
            }
            if (d > r.Width) d = r.Width;
            if (d > r.Height) d = r.Height;
            p.AddArc(r.X, r.Y, d, d, 180, 90);
            p.AddArc(r.Right - d, r.Y, d, d, 270, 90);
            p.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90);
            p.AddArc(r.X, r.Bottom - d, d, d, 90, 90);
            p.CloseFigure();
            return p;
        }

        public static void Fill(Graphics g, RectangleF r, float radius, Color c)
        {
            using (GraphicsPath p = Round(r, radius))
            using (SolidBrush b = new SolidBrush(c))
                g.FillPath(b, p);
        }

        public static void Stroke(Graphics g, RectangleF r, float radius, Color c)
        {
            using (GraphicsPath p = Round(r, radius))
            using (Pen pen = new Pen(c, 1f))
                g.DrawPath(pen, p);
        }

        public static void Label(Graphics g, string s, Font f, Color c, RectangleF r, StringAlignment h, StringAlignment v)
        {
            using (SolidBrush b = new SolidBrush(c))
            using (StringFormat sf = new StringFormat(StringFormatFlags.NoWrap))
            {
                sf.Alignment = h;
                sf.LineAlignment = v;
                sf.Trimming = StringTrimming.EllipsisCharacter;
                g.DrawString(s, f, b, r, sf);
            }
        }

        // The crescent of the Specter logo: accent circle minus a shifted dark circle.
        public static void Moon(Graphics g, float x, float y, float size, Color c, Color bg)
        {
            using (SolidBrush a = new SolidBrush(c))
                g.FillEllipse(a, x, y, size, size);
            float r2 = size * 0.844f;
            using (SolidBrush b = new SolidBrush(bg))
                g.FillEllipse(b, x + size * 0.18f, y - size * 0.05f, r2, r2);
        }
    }
}
