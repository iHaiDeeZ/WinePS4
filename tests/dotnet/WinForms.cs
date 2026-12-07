// WinePS4's WinForms test (dotnet-winforms.exe, 64-bit): a window of the controls launchers are made of (a
// menu, buttons, a text box, a check box, a drop-down list, a list, a slider, a progress bar, a grid, a status
// bar) and a panel drawn with GDI+ 30 times a second (System.Drawing on Wine's gdiplus). Logs when the window
// shows, its first drawing, the drawing rate every 10 s, and when it closes.
using System;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Windows.Forms;

class WinFormsTest : Form
{
    readonly Label info = new Label();
    readonly Button button = new Button();
    readonly TextBox text = new TextBox();
    readonly CheckBox check = new CheckBox();
    readonly ComboBox combo = new ComboBox();
    readonly ListBox list = new ListBox();
    readonly TrackBar slider = new TrackBar();
    readonly ProgressBar progress = new ProgressBar();
    readonly DataGridView grid = new DataGridView();
    readonly DoubleBufferedPanel canvas = new DoubleBufferedPanel();
    readonly StatusStrip status = new StatusStrip();
    readonly ToolStripStatusLabel statusText = new ToolStripStatusLabel("Starting");
    readonly Timer timer = new Timer();
    readonly Stopwatch clock = Stopwatch.StartNew();
    int clicks, paints, paintsLogged;
    double lastLog;

    class DoubleBufferedPanel : Panel
    {
        public DoubleBufferedPanel() { DoubleBuffered = true; ResizeRedraw = true; }
    }

    WinFormsTest()
    {
        Text = "WinForms test (.NET on Wine Mono)";
        ClientSize = new Size(1100, 680);
        StartPosition = FormStartPosition.CenterScreen;
        Font = new Font("Segoe UI", 10f);

        MenuStrip menu = new MenuStrip();
        ToolStripMenuItem file = new ToolStripMenuItem("File");
        file.DropDownItems.Add("Say hello", null, delegate { MessageBox.Show(this, "Hello from WinForms on the PS4", "WinForms test"); });
        file.DropDownItems.Add("Exit", null, delegate { Close(); });
        menu.Items.Add(file);
        MainMenuStrip = menu;

        info.SetBounds(16, 36, 520, 60);
        info.Text = string.Format("CLR {0}, {1}-bit\r\nWine Mono from {2}", Environment.Version, IntPtr.Size * 8,
                                  System.IO.Path.GetDirectoryName(typeof(object).Assembly.Location));
        button.SetBounds(16, 104, 160, 36);
        button.Text = "Click me";
        button.Click += delegate
        {
            clicks++;
            button.Text = "Clicked " + clicks + "x";
            list.Items.Insert(0, "Click " + clicks + " at " + DateTime.Now.ToLongTimeString());
            TestLog.Line("button clicked (" + clicks + ")");
        };
        text.SetBounds(190, 108, 346, 30);
        text.Text = "Type here";
        check.SetBounds(16, 150, 250, 28);
        check.Text = "A check box";
        check.CheckedChanged += delegate { TestLog.Line("check box: " + check.Checked); };
        combo.SetBounds(280, 150, 256, 30);
        combo.DropDownStyle = ComboBoxStyle.DropDownList;
        combo.Items.AddRange(new object[] { "Low", "Medium", "High", "Ultra" });
        combo.SelectedIndex = 1;
        list.SetBounds(16, 190, 520, 160);
        for (int i = 1; i <= 30; i++) list.Items.Add("List item " + i);
        slider.SetBounds(16, 360, 520, 45);
        slider.Maximum = 100;
        slider.Value = 40;
        slider.ValueChanged += delegate { progress.Value = slider.Value; };
        progress.SetBounds(16, 410, 520, 24);
        progress.Value = 40;
        grid.SetBounds(16, 444, 520, 190);
        grid.Columns.Add("game", "Game");
        grid.Columns.Add("year", "Year");
        grid.Columns.Add("fps", "FPS");
        grid.Rows.Add("First game", 2010, 60);
        grid.Rows.Add("Second game", 2012, 30);
        grid.Rows.Add("Third game", 2015, 45);
        grid.AutoSizeColumnsMode = DataGridViewAutoSizeColumnsMode.Fill;
        canvas.SetBounds(556, 36, 528, 598);
        canvas.BackColor = Color.Black;
        canvas.Paint += PaintCanvas;
        status.Items.Add(statusText);

        Controls.AddRange(new Control[] { info, button, text, check, combo, list, slider, progress, grid, canvas, status, menu });

        timer.Interval = 33;
        timer.Tick += delegate
        {
            canvas.Invalidate();
            double t = clock.Elapsed.TotalSeconds;
            if (t - lastLog >= 10)
            {
                TestLog.Line(string.Format("drawing: {0:F1} frames/s over the last {1:F0} s", (paints - paintsLogged) / (t - lastLog), t - lastLog));
                paintsLogged = paints;
                lastLog = t;
            }
        };
        Shown += delegate
        {
            TestLog.Line("window shown (" + ClientSize.Width + "x" + ClientSize.Height + ")");
            TestLog.Memory("window shown");
            lastLog = clock.Elapsed.TotalSeconds;
            timer.Start();
        };
        FormClosed += delegate { TestLog.Line("window closed after " + clicks + " clicks"); TestLog.Memory("at close"); };
    }

    void PaintCanvas(object sender, PaintEventArgs e)
    {
        Graphics g = e.Graphics;
        double t = clock.Elapsed.TotalSeconds;
        int w = canvas.ClientSize.Width, h = canvas.ClientSize.Height;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        using (LinearGradientBrush bg = new LinearGradientBrush(new Rectangle(0, 0, w, h),
                                                                Color.FromArgb(20, 30, 70), Color.FromArgb(90, 20, 60), (float)(t * 20 % 360)))
            g.FillRectangle(bg, 0, 0, w, h);
        for (int i = 0; i < 12; i++)
        {
            double a = t * 0.8 + i * Math.PI / 6;
            float x = (float)(w / 2 + Math.Cos(a) * w * 0.32), y = (float)(h / 2 + Math.Sin(a * 1.3) * h * 0.32);
            using (SolidBrush b = new SolidBrush(Color.FromArgb(180, ColorFromHue(i * 30 + t * 40))))
                g.FillEllipse(b, x - 30, y - 30, 60, 60);
        }
        using (Pen p = new Pen(Color.White, 3))
            g.DrawBezier(p, 20, h - 40, w / 3, (float)(h / 2 + Math.Sin(t) * 200), 2 * w / 3, (float)(h / 2 - Math.Sin(t) * 200), w - 20, 40);
        using (Font f = new Font("Segoe UI", 18f, FontStyle.Bold))
            g.DrawString("GDI+ " + paints + " frames", f, Brushes.White, 16, 16);
        if (paints++ == 0) TestLog.Line("first drawing done");
        statusText.Text = "Frames drawn: " + paints;
    }

    static Color ColorFromHue(double hue)
    {
        hue = hue % 360 / 60;
        int i = (int)hue;
        int f = (int)((hue - i) * 255), q = 255 - f;
        switch (i)
        {
        case 0: return Color.FromArgb(255, f, 0);
        case 1: return Color.FromArgb(q, 255, 0);
        case 2: return Color.FromArgb(0, 255, f);
        case 3: return Color.FromArgb(0, q, 255);
        case 4: return Color.FromArgb(f, 0, 255);
        default: return Color.FromArgb(255, 0, q);
        }
    }

    [STAThread]
    static void Main()
    {
        TestLog.Start("winforms");
        try
        {
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            Application.Run(new WinFormsTest());
            TestLog.Line("ended");
        }
        catch (Exception e)
        {
            TestLog.Line("FAIL: " + e);
        }
    }
}
