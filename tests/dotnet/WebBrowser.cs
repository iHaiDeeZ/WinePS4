// WinePS4's WebBrowser test (dotnet-webbrowser.exe 64-bit, dotnet-webbrowser32.exe 32-bit): a WinForms window
// whose WebBrowser control (Internet Explorer's ActiveX: Wine's mshtml on wine-gecko) shows a page with CSS,
// a table, a canvas and JavaScript. Logs when the page has loaded, its title, and what its script answers
// (the script engine ran); Reload loads it again, Blank shows about:blank.
using System;
using System.Diagnostics;
using System.Windows.Forms;

class WebBrowserTest : Form
{
    const string Page = @"<!DOCTYPE html>
<html><head><meta charset='utf-8'><meta http-equiv='X-UA-Compatible' content='IE=edge'><title>WinePS4 browser test</title>
<style>
 body { font-family: Arial, sans-serif; margin: 0; color: #eef; background: linear-gradient(135deg, #12304a, #4a1240); }
 h1 { margin: 0; padding: 18px 24px; background: rgba(0,0,0,.35); }
 .row { display: flex; gap: 16px; padding: 16px 24px; }
 .box { flex: 1; padding: 14px; border-radius: 10px; background: rgba(255,255,255,.12); }
 table { border-collapse: collapse; width: 100%; }
 td, th { border: 1px solid #889; padding: 6px 10px; text-align: left; }
 #clock { font-size: 40px; font-weight: bold; color: #ffd75a; }
</style></head>
<body>
<h1>HTML in a Windows program on the PS4</h1>
<div class='row'>
 <div class='box'><div>The time, from JavaScript:</div><div id='clock'>(script did not run)</div>
  <p id='agent'></p></div>
 <div class='box'><canvas id='c' width='360' height='200'></canvas></div>
</div>
<div class='row'><div class='box'>
 <table><tr><th>Part</th><th>What draws it</th></tr>
 <tr><td>This page</td><td>wine-gecko 2.47.4 (Wine's MSHTML)</td></tr>
 <tr><td>The window</td><td>WinForms on Wine Mono</td></tr>
 <tr><td>The screen</td><td>WinePS4's display driver</td></tr></table>
</div></div>
<script>
 var ticks = 0, canvas = 'canvas not tried';
 function tick() {
  ticks++;
  var d = new Date();
  document.getElementById('clock').innerHTML = d.toLocaleTimeString();
  try {
   var c = document.getElementById('c').getContext('2d');
   c.fillStyle = '#102030'; c.fillRect(0, 0, 360, 200);
   for (var i = 0; i < 8; i++) {
    c.fillStyle = 'hsl(' + (i * 45 + ticks * 10) % 360 + ',80%,60%)';
    c.beginPath(); c.arc(40 + i * 40, 100 + Math.sin(ticks / 3 + i) * 60, 16, 0, 2 * Math.PI); c.fill();
   }
   canvas = 'canvas drawn';
  } catch (e) { canvas = 'no canvas (' + e.message + ')'; }
 }
 document.getElementById('agent').innerHTML = navigator.userAgent + ', document mode ' + document.documentMode;
 tick(); setInterval(tick, 200);
 function testResult() { return 'script ok, ' + ticks + ' ticks, ' + document.getElementsByTagName('td').length + ' cells, ' + canvas + ', mode ' + document.documentMode; }
</script>
</body></html>";

    readonly WebBrowser browser = new WebBrowser();
    readonly Stopwatch clock = Stopwatch.StartNew();
    readonly Timer check = new Timer();
    int loads;

    WebBrowserTest()
    {
        Text = "WebBrowser test (" + (IntPtr.Size * 8) + "-bit)";
        ClientSize = new System.Drawing.Size(1100, 700);
        StartPosition = FormStartPosition.CenterScreen;

        ToolStrip bar = new ToolStrip();
        bar.Items.Add("Reload", null, delegate { TestLog.Line("reload"); browser.DocumentText = Page; });
        bar.Items.Add("Blank", null, delegate { TestLog.Line("about:blank"); browser.Navigate("about:blank"); });
        browser.Dock = DockStyle.Fill;
        browser.ScriptErrorsSuppressed = false;
        browser.Navigated += delegate(object s, WebBrowserNavigatedEventArgs e)
        {
            TestLog.Line("navigated to " + e.Url);
        };
        browser.DocumentCompleted += delegate(object s, WebBrowserDocumentCompletedEventArgs e)
        {
            loads++;
            TestLog.Line(string.Format("page loaded ({0}) after {1:F1} s: title \"{2}\"", e.Url, clock.Elapsed.TotalSeconds,
                                       browser.DocumentTitle));
            TestLog.Memory("page loaded");
            check.Start();
        };
        check.Interval = 2000;
        check.Tick += delegate
        {
            check.Stop();
            try
            {
                object answer = browser.Document == null ? "no document" : browser.Document.InvokeScript("testResult");
                TestLog.Line("the page's script answers: " + (answer ?? "nothing (the script engine did not run)"));
            }
            catch (Exception ex)
            {
                TestLog.Line("FAIL calling the page's script: " + ex.GetType().Name + ": " + ex.Message);
            }
        };
        Controls.Add(browser);
        Controls.Add(bar);
        Shown += delegate
        {
            TestLog.Line("window shown; loading the page");
            try
            {
                browser.DocumentText = Page;
            }
            catch (Exception ex)
            {
                TestLog.Line("FAIL loading the page: " + ex);
            }
        };
        FormClosed += delegate { TestLog.Line("window closed (" + loads + " pages loaded)"); };
    }

    [STAThread]
    static void Main()
    {
        TestLog.Start("webbrowser");
        try
        {
            Application.EnableVisualStyles();
            Application.Run(new WebBrowserTest());
            TestLog.Line("ended");
        }
        catch (Exception e)
        {
            TestLog.Line("FAIL: " + e);
        }
    }
}
