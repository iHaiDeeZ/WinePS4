// WinePS4's .NET console test: does Wine Mono's runtime and its JIT work on the PS4? Each check JIT-compiles
// and runs some of what programs use (generics, LINQ, exceptions from faults, Reflection.Emit, compiled
// regular expressions, threads, the garbage collector, P/Invoke, files, XML) and logs PASS or FAIL with its
// time; "ALL PASSED" at the end. Built 64-bit (dotnet-console.exe) and 32-bit (dotnet-console32.exe).
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection.Emit;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using System.Xml;

static class ConsoleTest
{
    static int passed, failed;

    static void Check(string name, Func<string> test)
    {
        Stopwatch sw = Stopwatch.StartNew();
        try
        {
            string result = test();
            passed++;
            TestLog.Line(string.Format("PASS {0} ({1} ms){2}", name, sw.ElapsedMilliseconds,
                                       string.IsNullOrEmpty(result) ? "" : ": " + result));
        }
        catch (Exception e)
        {
            failed++;
            TestLog.Line(string.Format("FAIL {0} ({1} ms): {2}", name, sw.ElapsedMilliseconds, e));
        }
    }

    static void Require(bool ok, string what)
    {
        if (!ok) throw new Exception("wrong result: " + what);
    }

    [DllImport("kernel32.dll")] static extern ulong GetTickCount64();
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    static extern uint GetWindowsDirectoryW(StringBuilder buffer, uint size);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern int GetSystemMetrics(int index);

    delegate int Adder(int a, int b);

    interface IShape { double Area(); }
    struct Circle : IShape { public double R; public double Area() { return Math.PI * R * R; } }
    class Square : IShape { public double S; public double Area() { return S * S; } }
    static T Largest<T>(IEnumerable<T> items) where T : IShape
    {
        T best = default(T);
        double area = -1;
        foreach (T item in items)
            if (item.Area() > area) { area = item.Area(); best = item; }
        return best;
    }

    static unsafe long SumUnsafe(int[] values)
    {
        long sum = 0;
        fixed (int* p = values)
            for (int i = 0; i < values.Length; i++) sum += p[i];
        int* scratch = stackalloc int[64];
        for (int i = 0; i < 64; i++) scratch[i] = i;
        return sum + scratch[63];
    }

    static int Main()
    {
        TestLog.Start("console");
        Stopwatch total = Stopwatch.StartNew();

        Check("JIT: sort 1,000,000 ints", delegate
        {
            Random r = new Random(1);
            int[] a = new int[1000000];
            for (int i = 0; i < a.Length; i++) a[i] = r.Next();
            Array.Sort(a);
            for (int i = 1; i < a.Length; i++) Require(a[i - 1] <= a[i], "order");
            return null;
        });
        Check("generics, interfaces and structs", delegate
        {
            List<IShape> shapes = new List<IShape>();
            for (int i = 1; i <= 1000; i++)
                shapes.Add(i % 2 == 0 ? (IShape)new Circle { R = i } : new Square { S = i });
            IShape big = Largest(shapes);
            Require(big is Circle && ((Circle)big).R == 1000, "largest");
            return big.Area().ToString("F0");
        });
        Check("LINQ over 100,000 items", delegate
        {
            var groups = Enumerable.Range(0, 100000).Where(i => i % 3 != 0).GroupBy(i => i % 10)
                                   .Select(g => new { Key = g.Key, Sum = g.Sum(i => (long)i) }).OrderBy(g => g.Key).ToList();
            Require(groups.Count == 10, "groups");
            return "sum of group 1 = " + groups[1].Sum;
        });
        Check("Dictionary of 200,000 strings", delegate
        {
            Dictionary<string, int> d = new Dictionary<string, int>();
            for (int i = 0; i < 200000; i++) d["key" + i] = i;
            Require(d["key123456"] == 123456, "lookup");
            return null;
        });
        Check("StringBuilder and string.Format", delegate
        {
            StringBuilder sb = new StringBuilder();
            for (int i = 0; i < 20000; i++) sb.AppendFormat("{0:X4};", i);
            Require(sb.Length == 100000, "length");
            return null;
        });
        Check("NullReferenceException from a memory fault", delegate
        {
            string s = null;
            try { return "not thrown, length " + s.Length; }
            catch (NullReferenceException) { return "caught"; }
        });
        Check("DivideByZeroException from the CPU", delegate
        {
            int zero = Environment.TickCount < 0 ? 1 : 0;
            try { return "not thrown: " + (10 / zero); }
            catch (DivideByZeroException) { return "caught"; }
        });
        Check("exceptions through 50 frames, finally blocks", delegate
        {
            int finallies = 0;
            Func<int, int> deep = null;
            deep = n => { try { if (n == 0) throw new InvalidOperationException("bottom"); return deep(n - 1); } finally { finallies++; } };
            try { deep(50); }
            catch (InvalidOperationException e) { Require(e.Message == "bottom", "message"); }
            Require(finallies == 51, "finally count " + finallies);
            return new StackTrace(true).FrameCount + " frames here";
        });
        Check("Reflection.Emit DynamicMethod (code made at run time)", delegate
        {
            DynamicMethod m = new DynamicMethod("add", typeof(int), new[] { typeof(int), typeof(int) });
            ILGenerator il = m.GetILGenerator();
            il.Emit(OpCodes.Ldarg_0);
            il.Emit(OpCodes.Ldarg_1);
            il.Emit(OpCodes.Add);
            il.Emit(OpCodes.Ret);
            Adder add = (Adder)m.CreateDelegate(typeof(Adder));
            Require(add(40, 2) == 42, "40 + 2");
            return "40 + 2 = " + add(40, 2);
        });
        Check("compiled Regex", delegate
        {
            Regex re = new Regex(@"(\w+)@(\w+)\.com", RegexOptions.Compiled);
            int n = 0;
            for (int i = 0; i < 20000; i++) if (re.IsMatch("user" + i + "@example.com")) n++;
            Require(n == 20000, "matches");
            return null;
        });
        Check("unsafe code and stackalloc", delegate
        {
            int[] v = Enumerable.Range(1, 1000).ToArray();
            Require(SumUnsafe(v) == 500500 + 63, "sum");
            return null;
        });
        Check("4 threads, Monitor and Interlocked", delegate
        {
            long counter = 0;
            object gate = new object();
            int shared = 0;
            Thread[] threads = new Thread[4];
            for (int t = 0; t < threads.Length; t++)
            {
                threads[t] = new Thread(() =>
                {
                    for (int i = 0; i < 250000; i++)
                    {
                        Interlocked.Increment(ref counter);
                        if (i % 1000 == 0) lock (gate) shared++;
                    }
                });
                threads[t].Start();
            }
            foreach (Thread t in threads) t.Join();
            Require(counter == 1000000 && shared == 1000, "counts " + counter + " " + shared);
            return null;
        });
        Check("Tasks on the thread pool", delegate
        {
            Task<long>[] tasks = new Task<long>[8];
            for (int t = 0; t < tasks.Length; t++)
            {
                int from = t;
                tasks[t] = Task.Run(() => { long s = 0; for (int i = from; i < 2000000; i += 8) s += i; return s; });
            }
            Task.WaitAll(tasks);
            Require(tasks.Sum(t => t.Result) == 1999999000000L, "sum");
            return null;
        });
        Check("Parallel.For", delegate
        {
            double[] r = new double[100000];
            Parallel.For(0, r.Length, i => { r[i] = Math.Sqrt(i) * Math.Sin(i); });
            return "checksum " + r.Sum().ToString("F3");
        });
        Check("garbage collector: 256 MiB through 1 MiB arrays", delegate
        {
            List<byte[]> keep = new List<byte[]>();
            for (int i = 0; i < 256; i++)
            {
                byte[] b = new byte[1 << 20];
                b[i] = 1;
                if (i % 8 == 0) keep.Add(b);
            }
            GC.Collect();
            GC.WaitForPendingFinalizers();
            Require(keep.Count == 32, "kept");
            return "collections: gen0 " + GC.CollectionCount(0) + ", gen2 " + GC.CollectionCount(2) +
                   ", heap " + (GC.GetTotalMemory(false) >> 20) + " MiB";
        });
        Check("floating point and decimal", delegate
        {
            double s = 0;
            for (int i = 1; i < 1000000; i++) s += Math.Sin(i) / i;
            decimal d = 0;
            for (int i = 0; i < 1000; i++) d += 0.001m;
            Require(d == 1m, "decimal");
            return "sum " + s.ToString("F6");
        });
        Check("P/Invoke into kernel32 and user32", delegate
        {
            StringBuilder dir = new StringBuilder(260);
            GetWindowsDirectoryW(dir, 260);
            return "uptime " + (GetTickCount64() / 1000) + " s, windows " + dir + ", screen " +
                   GetSystemMetrics(0) + "x" + GetSystemMetrics(1);
        });
        Check("files in %TEMP%", delegate
        {
            string path = Path.Combine(Path.GetTempPath(), "wineps4-dotnet-test.bin");
            byte[] data = new byte[4 << 20];
            new Random(2).NextBytes(data);
            File.WriteAllBytes(path, data);
            byte[] back = File.ReadAllBytes(path);
            File.Delete(path);
            Require(back.SequenceEqual(data), "read back");
            return path;
        });
        Check("System.Xml", delegate
        {
            XmlDocument doc = new XmlDocument();
            doc.LoadXml("<games><game name='A' year='2010'/><game name='B' year='2012'/></games>");
            XmlNodeList nodes = doc.SelectNodes("//game[@year > 2011]");
            Require(nodes.Count == 1 && nodes[0].Attributes["name"].Value == "B", "xpath");
            return null;
        });
        Check("dates, cultures and folders", delegate
        {
            return DateTime.Now.ToString("yyyy-MM-dd HH:mm") + ", " + TimeZoneInfo.Local.Id + ", " +
                   System.Globalization.CultureInfo.CurrentCulture.Name + ", documents " +
                   Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments);
        });

        TestLog.Memory("at end");
        TestLog.Line(string.Format("{0} in {1:F1} s: {2} passed, {3} failed", failed == 0 ? "ALL PASSED" : "FAILURES",
                                   total.Elapsed.TotalSeconds, passed, failed));
        Thread.Sleep(1500);
        return failed;
    }
}
