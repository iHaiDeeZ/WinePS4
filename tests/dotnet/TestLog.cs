// WinePS4's .NET tests (tests/dotnet/build.sh): the log they share. Every line goes to the console and
// to Z:\data\WinePS4\dotnet-tests.log (/data/WinePS4 on the console, fetched by FTP), tagged with the
// test's name, 32 or 64-bit and the seconds since it started.
using System;
using System.Diagnostics;
using System.IO;
using System.Reflection;

static class TestLog
{
    public static string Name = "test";
    static readonly Stopwatch Clock = Stopwatch.StartNew();
    static readonly object Lock = new object();
    static readonly string FilePath = Pick();

    static string Pick()
    {
        foreach (string dir in new[] { @"Z:\data\WinePS4", Path.GetTempPath() })
            try { if (Directory.Exists(dir)) return Path.Combine(dir, "dotnet-tests.log"); }
            catch (Exception) { }
        return "dotnet-tests.log";
    }

    public static void Line(string text)
    {
        string line = string.Format("[{0} {1}-bit {2,7:F2}s] {3}", Name, IntPtr.Size * 8,
                                    Clock.Elapsed.TotalSeconds, text);
        Console.WriteLine(line);
        lock (Lock)
            try { File.AppendAllText(FilePath, line + Environment.NewLine); }
            catch (Exception) { }
    }

    // which runtime runs this (Wine Mono's name and version), and from where
    public static void Start(string name)
    {
        Name = name;
        Line("---- start ----");
        string mono = "not Mono";
        Type t = Type.GetType("Mono.Runtime");
        if (t != null)
        {
            MethodInfo m = t.GetMethod("GetDisplayName", BindingFlags.NonPublic | BindingFlags.Static);
            if (m != null) mono = "Mono " + m.Invoke(null, null);
        }
        Line("runtime: CLR " + Environment.Version + ", " + mono + ", " + Environment.OSVersion + ", " +
             Environment.ProcessorCount + " CPUs, 64-bit process: " + Environment.Is64BitProcess);
        Line("mscorlib from " + typeof(object).Assembly.Location);
        Memory("at start");
    }

    public static void Memory(string when)
    {
        try
        {
            Process p = Process.GetCurrentProcess();
            p.Refresh();
            Line(string.Format("memory {0}: private {1} MiB, working set {2} MiB, GC heap {3} MiB", when,
                               p.PrivateMemorySize64 >> 20, p.WorkingSet64 >> 20, GC.GetTotalMemory(false) >> 20));
        }
        catch (Exception e)
        {
            Line("memory " + when + ": " + e.GetType().Name + ": " + e.Message);
        }
    }
}
