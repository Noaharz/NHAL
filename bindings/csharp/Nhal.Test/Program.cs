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

using (var ctx = new Context(Request.Need("time.monotonic", 1), Request.Want("sys.info", 1), Request.Want("gibt.es.nicht", 1)))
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
}
using (var again = new Context(Request.Need("time.monotonic", 1))) { Check(again.Clock is not null, "neuer Kontext nach Dispose"); }

Console.WriteLine(failures == 0 ? "csharp_test: alles in Ordnung" : $"csharp_test: {failures} Prüfung(en) fehlgeschlagen");
return failures == 0 ? 0 : 1;
