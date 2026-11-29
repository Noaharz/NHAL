// C#-Bindings für NHAL: Kern, time.monotonic und sys.info.
// Wie in C: Features mit Version anfordern, Context starten, Tabellen einmal
// holen. Höchstens ein aktiver Kontext pro Prozess (sonst Code.Busy).
using System;
using System.Runtime.InteropServices;
using N = Nhal.Native;

namespace Nhal;

public enum Code { Ok = 0, InvalidArgument, Unsupported, Unavailable, OutOfMemory, Io, NotFound, Busy }

public sealed class NhalException : Exception
{
    public Code Code { get; }
    public string? Feature { get; }
    public string Reason { get; }

    internal NhalException(N.Status s) : base(Describe(s))
    {
        Code = (Code)s.Code;
        Feature = Library.FeatureName(s.Feature);
        Reason = Marshal.PtrToStringUTF8(s.Reason) ?? "";
    }

    static string Describe(N.Status s)
    {
        var f = Library.FeatureName(s.Feature);
        var r = Marshal.PtrToStringUTF8(s.Reason) ?? "";
        return f is null ? $"{(Code)s.Code}: {r}" : $"{(Code)s.Code} ({f}): {r}";
    }

    internal static void Check(N.Status s)
    {
        if (s.Code != 0) throw new NhalException(s);
    }
}

public static class Library
{
    /// <summary>Feature-ID wie im Generator: FNV-1a (32 Bit) über den Namen.</summary>
    public static uint FeatureId(string name)
    {
        uint h = 0x811c9dc5;
        foreach (var b in System.Text.Encoding.UTF8.GetBytes(name)) { h ^= b; h *= 0x01000193; }
        return h;
    }

    public static string Platform => Marshal.PtrToStringUTF8(N.Api.PlatformName()) ?? "";

    internal static string? FeatureName(uint id) => id == 0 ? null : Marshal.PtrToStringUTF8(N.Api.FeatureName(id));
}

public readonly record struct Request(string Name, uint Version, bool Required)
{
    public static Request Need(string name, uint version) => new(name, version, true);
    public static Request Want(string name, uint version) => new(name, version, false);
}

public sealed record FeatureInfo(string Name, uint Version, bool Native, bool Active, string? Reason);

public sealed record SystemInfo(string OsName, string OsVersion, string Arch, string CpuName, uint LogicalCores,
                                uint PhysicalCores, ulong MemoryBytes, bool MemoryIsEstimate, uint PageSize, uint CacheLine);

public sealed unsafe class Context : IDisposable
{
    nint _raw;

    public Context(params Request[] requests)
    {
        var raw = new N.Request[requests.Length];
        for (int i = 0; i < raw.Length; ++i)
            raw[i] = new N.Request { Feature = Library.FeatureId(requests[i].Name), Version = requests[i].Version, Need = requests[i].Required ? 0 : 1 };
        fixed (N.Request* p = raw)
        {
            var m = new N.Manifest { Requests = p, Count = (nuint)raw.Length };
            var info = new N.InitInfo { StructSize = (uint)sizeof(N.InitInfo), Manifest = &m, Allocator = 0 };
            nint ctx = 0;
            NhalException.Check(N.Api.Init(&info, &ctx));
            _raw = ctx;
        }
    }

    nint Table(string name, uint version)
    {
        ObjectDisposedException.ThrowIf(_raw == 0, this);
        return N.Api.Get(_raw, Library.FeatureId(name), version);
    }

    public FeatureInfo? Query(string name)
    {
        ObjectDisposedException.ThrowIf(_raw == 0, this);
        N.FeatureInfo i;
        if (!N.Api.Query(_raw, Library.FeatureId(name), &i)) return null;
        return new FeatureInfo(Marshal.PtrToStringUTF8(i.Name) ?? name, i.Version, i.Support == 2, i.Active,
                               i.Status.Code == 0 ? null : Marshal.PtrToStringUTF8(i.Status.Reason));
    }

    /// <summary>Uhr aus time.monotonic; null, wenn nicht aktiv.</summary>
    public Clock? Clock
    {
        get
        {
            var t = Table("time.monotonic", 1);
            return t == 0 ? null : new Clock(this, (N.TimeMonotonicV1*)t);
        }
    }

    /// <summary>Daten aus sys.info; null, wenn nicht aktiv.</summary>
    public SystemInfo? SystemInfo
    {
        get
        {
            var t = (N.SysInfoV1*)Table("sys.info", 1);
            if (t == null) return null;
            N.SysInfoData d;
            NhalException.Check(t->Get(&d));
            static string S(byte* p) => Marshal.PtrToStringUTF8((nint)p) ?? "";
            return new SystemInfo(S(d.OsName), S(d.OsVersion), S(d.Arch), S(d.CpuName), d.LogicalCores, d.PhysicalCores,
                                  d.MemoryBytes, d.MemoryIsEstimate != 0, d.PageSize, d.CacheLine);
        }
    }

    internal void EnsureAlive() => ObjectDisposedException.ThrowIf(_raw == 0, this);

    public void Dispose()
    {
        if (_raw != 0) N.Api.Shutdown(_raw);
        _raw = 0;
    }
}

/// <summary>Monotone Uhr in Nanosekunden; nur gültig, solange der Kontext lebt.</summary>
public sealed unsafe class Clock
{
    readonly Context _ctx;
    readonly N.TimeMonotonicV1* _t;
    internal Clock(Context ctx, N.TimeMonotonicV1* t) { _ctx = ctx; _t = t; }
    public ulong NowNs { get { _ctx.EnsureAlive(); return _t->NowNs(); } }
    public ulong ResolutionNs { get { _ctx.EnsureAlive(); return _t->ResolutionNs(); } }
}
