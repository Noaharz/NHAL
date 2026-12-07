// Prüft die C#-Bindings: Fehler mit Grund, Busy bei zweitem Kontext, Uhr, sys.info.
// Die Bibliothek nhal_shared muss im Suchpfad liegen (NHAL_LIB_DIR oder neben dem Programm).
using System.Runtime.InteropServices;
using Nhal;

var dir = Environment.GetEnvironmentVariable("NHAL_LIB_DIR");
if (dir is not null)
    NativeLibrary.SetDllImportResolver(typeof(Context).Assembly, (name, _, _) =>
    {
        var file = OperatingSystem.IsWindows() ? $"{name}.dll" : OperatingSystem.IsMacOS() ? $"lib{name}.dylib" : $"lib{name}.so";
        return NativeLibrary.Load(Path.Combine(dir, file));
    });

int failures = 0;
void Check(bool ok, string what) { if (!ok) { Console.Error.WriteLine($"csharp_test: {what} fehlgeschlagen"); ++failures; } }

Check(Library.FeatureId("time.monotonic") == 0xf84053ceu, "Feature-ID wie im Generator");
Check(Library.Platform.Length > 0, "Plattformname");

try { using var bad = new Context(Request.Need("time.monotonic", 99)); Check(false, "Version 99 abgelehnt"); }
catch (NhalException e) { Check(e.Feature == "time.monotonic" && e.Reason.Length > 0, "Fehler nennt Feature und Grund"); }

using (var ctx = new Context(Request.Need("time.monotonic", 1), Request.Want("sys.info", 1), Request.Want("gibt.es.nicht", 1),
                             Request.Want("fs.file", 1), Request.Want("compute.tensor_basic", 1), Request.Want("net.tls", 1)))
{
    try { using var second = new Context(Request.Need("time.monotonic", 1)); Check(false, "zweiter Kontext"); }
    catch (NhalException e) { Check(e.Code == Code.Busy, "zweiter Kontext liefert Busy"); }

    var clock = ctx.Clock;
    Check(clock is not null, "time.monotonic aktiv");
    if (clock is not null)
    {
        var a = clock.NowNs;
        Thread.Sleep(5);
        var b = clock.NowNs;
        Check(b > a && b - a >= 4_000_000, "Uhr läuft");
        Check(clock.ResolutionNs > 0, "Auflösung");
    }
    var info = ctx.Query("time.monotonic");
    Check(info is { Active: true, Version: 1 }, "query");
    var si = ctx.SystemInfo;
    if (si is not null)
    {
        Check(si.OsName.Length > 0 && si.LogicalCores >= 1 && si.MemoryBytes > 0, "sys.info");
        Console.WriteLine($"csharp_test: {si.OsName} {si.OsVersion} {si.Arch}, {si.LogicalCores} Kerne");
    }
    var fs = ctx.Files;
    if (fs is not null)
    {
        var tmp = Path.Combine(Path.GetTempPath(), $"nhal-cs-{Environment.ProcessId}").Replace('\\', '/');
        fs.MakeDir(tmp);
        var file = tmp + "/daten.bin";
        fs.WriteAll(file, "Hallo aus C#"u8);
        Check(System.Text.Encoding.UTF8.GetString(fs.ReadAll(file)) == "Hallo aus C#", "lesen/schreiben");
        var st = fs.Stat(file);
        Check(st.Exists && !st.IsDir && st.Size == 12, "stat");
        using (var f = fs.Open(file, OpenFlags.Read))
        {
            Check(f.Seek(6, SeekOrigin.Begin) == 6, "seek");
            var buf = new byte[3];
            Check(f.Read(buf) == 3 && System.Text.Encoding.UTF8.GetString(buf) == "aus", "read nach seek");
        }
        Check(fs.ListDir(tmp).Select(e => e.Name).SequenceEqual(new[] { "daten.bin" }), "list_dir");
        try { fs.Open(tmp + "/fehlt", OpenFlags.Read).Dispose(); Check(false, "fehlende Datei"); }
        catch (NhalException e) { Check(e.Code == Code.NotFound, "fehlende Datei liefert NotFound"); }
        fs.Remove(file);
        fs.Remove(tmp);
        Check(!fs.Stat(tmp).Exists, "remove");
        Console.WriteLine("csharp_test: fs.file – schreiben, lesen, seek, stat, list_dir, remove");
    }
    var ts = ctx.Tensors;
    if (ts is not null)
    {
        var a = new Tensor(new uint[] { 2, 3 }, new float[] { 1, 2, 3, 4, 5, 6 });
        var b = new Tensor(new uint[] { 3, 2 }, new float[] { 1, 0, 0, 1, 1, 1 });
        var c = ts.Matmul(a, b);
        Check(c.Shape.SequenceEqual(new uint[] { 2, 2 }) && c.Data.SequenceEqual(new float[] { 4, 5, 10, 11 }), "matmul");
        var r = ts.Relu(ts.Add(c, new Tensor(new uint[] { 2 }, new float[] { -4, -6 })));
        Check(r.Data.SequenceEqual(new float[] { 0, 0, 6, 5 }), "add + relu");
        Check(Math.Abs(ts.Softmax(new Tensor(new uint[] { 2 }, new float[] { 0, 0 })).Data[0] - 0.5f) < 1e-6f, "softmax");
        Check(ts.SumLast(a).Data.SequenceEqual(new float[] { 6, 15 }), "sum_last");
        try { ts.Matmul(a, a); Check(false, "falsche Form"); }
        catch (NhalException e) { Check(e.Code == Code.InvalidArgument, "falsche Form liefert InvalidArgument"); }
        Check(ts.Sub(c, new Tensor(new uint[] { 2 }, new float[] { -4, -6 })).Data.SequenceEqual(new float[] { 8, 11, 14, 17 }), "sub");
        Check(ts.Div(c, new Tensor(new uint[] { 1 }, new float[] { 2 })).Data.SequenceEqual(new float[] { 2, 2.5f, 5, 5.5f }), "div");
        var z = new Tensor(new uint[] { 3 }, new float[] { 0, 1, -1 });
        Check(ts.Sigmoid(z).Data[0] == 0.5f, "sigmoid");
        var th = ts.Tanh(z);
        Check(Math.Abs(th.Data[1] - 0.7615942f) < 1e-6f && th.Data[2] == -th.Data[1], "tanh");
        Check(Math.Abs(ts.Gelu(z).Data[1] - 0.841192f) < 1e-5f, "gelu");
        Check(Math.Abs(ts.LayerNorm(new Tensor(new uint[] { 1, 4 }, new float[] { 1, 2, 3, 4 }), 0).Data[0] + 1.3416408f) < 1e-5f, "layer_norm");
        Check(ts.MaxLast(a).Data.SequenceEqual(new float[] { 3, 6 }), "max_last");
        var tr = ts.Transpose(a);
        Check(tr.Shape.SequenceEqual(new uint[] { 3, 2 }) && tr.Data.SequenceEqual(new float[] { 1, 4, 2, 5, 3, 6 }), "transpose");
        Console.WriteLine("csharp_test: compute.tensor_basic – matmul, add, relu, softmax, sum_last, sub, div, sigmoid, tanh, gelu, layer_norm, max_last, transpose");
    }
    var tls = ctx.Tls;
    if (tls is not null)
    {
        try { tls.Connect("", 443).Dispose(); Check(false, "leerer Name"); }
        catch (NhalException e) { Check(e.Code == Code.InvalidArgument, "leerer Name liefert InvalidArgument"); }
        try { tls.Connect("gibt-es-nicht.invalid", 443).Dispose(); Check(false, "unbekannter Rechner"); }
        catch (NhalException e) { Check(e.Code == Code.NotFound, "unbekannter Rechner liefert NotFound"); }
        try
        {
            using var s = tls.Connect("127.0.0.1", 1, null, "localhost");
            Code got = Code.Busy;
            for (int i = 0; i < 1000 && got == Code.Busy; ++i)
            {
                try { s.State(); got = Code.Ok; }
                catch (NhalException e) { got = e.Code; }
                if (got == Code.Busy) { try { s.Wait(false, true, 10_000_000); } catch (NhalException) { } }
            }
            Check(got == Code.Unavailable && s.Version == 0, "abgelehnter Port liefert Unavailable");
        }
        catch (NhalException e) { Check(e.Code == Code.Unavailable, "abgelehnter Port sofort Unavailable"); }
        Console.WriteLine("csharp_test: net.tls – Fehlerwege (leerer Name, unbekannter Rechner, abgelehnter Port)");
    }
}
using (var again = new Context(Request.Need("time.monotonic", 1))) { Check(again.Clock is not null, "neuer Kontext nach Dispose"); }

Console.WriteLine(failures == 0 ? "csharp_test: alles in Ordnung" : $"csharp_test: {failures} Prüfung(en) fehlgeschlagen");
return failures == 0 ? 0 : 1;
