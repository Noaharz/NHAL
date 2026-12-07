// C#-Bindings für NHAL: Kern, time.monotonic, sys.info, fs.file, compute.tensor_basic und net.tls.
// Wie in C: Features mit Version anfordern, Context starten, Tabellen einmal
// holen. Höchstens ein aktiver Kontext pro Prozess (sonst Code.Busy).
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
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

    /// <summary>Dateien aus fs.file; null, wenn nicht aktiv.</summary>
    public Files? Files
    {
        get
        {
            var t = Table("fs.file", 1);
            return t == 0 ? null : new Files(this, (N.FsFileV1*)t);
        }
    }

    /// <summary>Rechenarten aus compute.tensor_basic; null, wenn nicht aktiv.</summary>
    public Tensors? Tensors
    {
        get
        {
            var t = Table("compute.tensor_basic", 1);
            return t == 0 ? null : new Tensors(this, (N.TensorBasicV1*)t);
        }
    }

    /// <summary>TLS-Client aus net.tls; null, wenn nicht aktiv.</summary>
    public Tls? Tls
    {
        get
        {
            var t = Table("net.tls", 1);
            return t == 0 ? null : new Tls(this, (N.NetTlsV1*)t);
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

/* ── fs.file ──────────────────────────────────────────────────────────── */

[Flags]
public enum OpenFlags : uint { Read = 1, Write = 2, Create = 4, Truncate = 8, Append = 16, Exclusive = 32 }

public sealed record FileStat(bool Exists, bool IsDir, ulong Size);
public sealed record DirEntry(string Name, bool IsDir, ulong Size);

/// <summary>Dateien und Ordner aus fs.file; nur gültig, solange der Kontext lebt.</summary>
public sealed unsafe class Files
{
    readonly Context _ctx;
    readonly N.FsFileV1* _t;
    internal Files(Context ctx, N.FsFileV1* t) { _ctx = ctx; _t = t; }

    static byte[] Utf8(string s) => Encoding.UTF8.GetBytes(s + "\0");

    public NhalFile Open(string path, OpenFlags flags)
    {
        _ctx.EnsureAlive();
        nint f = 0;
        fixed (byte* p = Utf8(path)) NhalException.Check(_t->Open(p, (uint)flags, &f));
        return new NhalFile(_ctx, _t, f);
    }

    public byte[] ReadAll(string path)
    {
        using var f = Open(path, OpenFlags.Read);
        var data = new byte[f.Size];
        int have = 0;
        while (have < data.Length)
        {
            int n = f.Read(data.AsSpan(have));
            if (n == 0) break;
            have += n;
        }
        return have == data.Length ? data : data[..have];
    }

    public void WriteAll(string path, ReadOnlySpan<byte> data)
    {
        using var f = Open(path, OpenFlags.Write | OpenFlags.Create | OpenFlags.Truncate);
        f.Write(data);
    }

    public FileStat Stat(string path)
    {
        _ctx.EnsureAlive();
        N.FileStat st;
        fixed (byte* p = Utf8(path)) NhalException.Check(_t->Stat(p, &st));
        return new FileStat(st.Exists != 0, st.IsDir != 0, st.Size);
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    static byte Collect(nint user, N.DirEntry* e)
    {
        var list = (List<DirEntry>)GCHandle.FromIntPtr(user).Target!;
        list.Add(new DirEntry(Marshal.PtrToStringUTF8(e->Name) ?? "", e->IsDir != 0, e->Size));
        return 1;
    }

    public IReadOnlyList<DirEntry> ListDir(string path)
    {
        _ctx.EnsureAlive();
        var list = new List<DirEntry>();
        var h = GCHandle.Alloc(list);
        try
        {
            fixed (byte* p = Utf8(path))
                NhalException.Check(_t->ListDir(p, &Collect, GCHandle.ToIntPtr(h)));
        }
        finally { h.Free(); }
        return list.OrderBy(e => e.Name, StringComparer.Ordinal).ToList();
    }

    public void MakeDir(string path) { _ctx.EnsureAlive(); fixed (byte* p = Utf8(path)) NhalException.Check(_t->MakeDir(p)); }
    public void Remove(string path) { _ctx.EnsureAlive(); fixed (byte* p = Utf8(path)) NhalException.Check(_t->Remove(p)); }
}

/// <summary>Offene Datei; Dispose schließt sie.</summary>
public sealed unsafe class NhalFile : IDisposable
{
    readonly Context _ctx;
    readonly N.FsFileV1* _t;
    nint _f;
    internal NhalFile(Context ctx, N.FsFileV1* t, nint f) { _ctx = ctx; _t = t; _f = f; }

    nint Handle { get { _ctx.EnsureAlive(); ObjectDisposedException.ThrowIf(_f == 0, this); return _f; } }

    /// <summary>Liest bis zu buffer.Length Bytes; 0 = Ende.</summary>
    public int Read(Span<byte> buffer)
    {
        nuint done = 0;
        fixed (byte* p = buffer) NhalException.Check(_t->Read(Handle, p, (nuint)buffer.Length, &done));
        return (int)done;
    }

    public void Write(ReadOnlySpan<byte> data)
    {
        fixed (byte* p = data) NhalException.Check(_t->Write(Handle, p, (nuint)data.Length));
    }

    public ulong Seek(long offset, SeekOrigin origin)
    {
        ulong pos = 0;
        NhalException.Check(_t->Seek(Handle, offset, (int)origin, &pos));
        return pos;
    }

    public ulong Size { get { ulong s = 0; NhalException.Check(_t->Size(Handle, &s)); return s; } }
    public void Sync() => NhalException.Check(_t->Sync(Handle));

    public void Dispose()
    {
        if (_f != 0) _t->Close(_f);
        _f = 0;
    }
}

/* ── compute.tensor_basic ─────────────────────────────────────────────── */

/// <summary>float32-Tensor (Rang 1–4), dicht und zeilenweise.</summary>
public sealed class Tensor
{
    public uint[] Shape { get; }
    public float[] Data { get; }
    public Tensor(uint[] shape, float[] data) { Shape = shape; Data = data; }
    public static Tensor Zeros(params uint[] shape) => new(shape, new float[shape.Aggregate(1L, (a, s) => a * s)]);
}

/// <summary>Rechenarten aus compute.tensor_basic; das Ergebnis ist ein neuer Tensor.</summary>
public sealed unsafe class Tensors
{
    readonly Context _ctx;
    readonly N.TensorBasicV1* _t;
    internal Tensors(Context ctx, N.TensorBasicV1* t) { _ctx = ctx; _t = t; }

    static N.Tensor Raw(Tensor t, float* data)
    {
        var r = new N.Tensor { Data = data, Rank = (uint)t.Shape.Length };
        for (int i = 0; i < t.Shape.Length && i < 4; ++i) r.Shape[i] = t.Shape[i];
        return r;
    }

    public Tensor Matmul(Tensor a, Tensor b, bool transposeA = false, bool transposeB = false)
    {
        _ctx.EnsureAlive();
        uint m = transposeA ? a.Shape.ElementAtOrDefault(1) : a.Shape.ElementAtOrDefault(0);
        uint n = transposeB ? b.Shape.ElementAtOrDefault(0) : b.Shape.ElementAtOrDefault(1);
        var o = Tensor.Zeros(m, n);
        uint flags = (transposeA ? 1u : 0u) | (transposeB ? 2u : 0u);
        fixed (float* pa = a.Data) fixed (float* pb = b.Data) fixed (float* po = o.Data)
        {
            var ra = Raw(a, pa); var rb = Raw(b, pb); var ro = Raw(o, po);
            NhalException.Check(_t->Matmul(&ra, &rb, &ro, flags));
        }
        return o;
    }

    Tensor Binary(delegate* unmanaged[Cdecl]<N.Tensor*, N.Tensor*, N.Tensor*, N.Status> f, Tensor a, Tensor b)
    {
        _ctx.EnsureAlive();
        var o = Tensor.Zeros(a.Shape);
        fixed (float* pa = a.Data) fixed (float* pb = b.Data) fixed (float* po = o.Data)
        {
            var ra = Raw(a, pa); var rb = Raw(b, pb); var ro = Raw(o, po);
            NhalException.Check(f(&ra, &rb, &ro));
        }
        return o;
    }

    Tensor Unary(delegate* unmanaged[Cdecl]<N.Tensor*, N.Tensor*, N.Status> f, Tensor a, uint[] shape)
    {
        _ctx.EnsureAlive();
        var o = Tensor.Zeros(shape);
        fixed (float* pa = a.Data) fixed (float* po = o.Data)
        {
            var ra = Raw(a, pa); var ro = Raw(o, po);
            NhalException.Check(f(&ra, &ro));
        }
        return o;
    }

    public Tensor Add(Tensor a, Tensor b) => Binary(_t->Add, a, b);
    public Tensor Mul(Tensor a, Tensor b) => Binary(_t->Mul, a, b);
    public Tensor Relu(Tensor a) => Unary(_t->Relu, a, a.Shape);
    public Tensor Softmax(Tensor a) => Unary(_t->Softmax, a, a.Shape);
    /// <summary>Summe über die letzte Achse.</summary>
    public Tensor SumLast(Tensor a) => Unary(_t->SumLast, a, WithoutLast(a));

    static uint[] WithoutLast(Tensor a) => a.Shape.Length > 1 ? a.Shape[..^1] : new uint[] { 1 };

    /// <summary>Neuere Einträge gibt es nur, wenn die Tabelle lang genug ist (StructSize).</summary>
    void Need(string field)
    {
        var end = (uint)Marshal.OffsetOf<N.TensorBasicV1>(field) + (uint)IntPtr.Size;
        if (_t->StructSize < end)
            throw new NotSupportedException($"Diese NHAL-Bibliothek ist älter und kennt {field} nicht");
    }

    public Tensor Sub(Tensor a, Tensor b) { Need(nameof(N.TensorBasicV1.Sub)); return Binary(_t->Sub, a, b); }
    public Tensor Div(Tensor a, Tensor b) { Need(nameof(N.TensorBasicV1.Div)); return Binary(_t->Div, a, b); }
    public Tensor Sigmoid(Tensor a) { Need(nameof(N.TensorBasicV1.Sigmoid)); return Unary(_t->Sigmoid, a, a.Shape); }
    public Tensor Tanh(Tensor a) { Need(nameof(N.TensorBasicV1.Tanh)); return Unary(_t->Tanh, a, a.Shape); }
    /// <summary>GELU in der tanh-Näherung.</summary>
    public Tensor Gelu(Tensor a) { Need(nameof(N.TensorBasicV1.Gelu)); return Unary(_t->Gelu, a, a.Shape); }
    /// <summary>Maximum über die letzte Achse.</summary>
    public Tensor MaxLast(Tensor a) { Need(nameof(N.TensorBasicV1.MaxLast)); return Unary(_t->MaxLast, a, WithoutLast(a)); }
    /// <summary>Rang 2: [M, N] → [N, M].</summary>
    public Tensor Transpose(Tensor a)
    {
        Need(nameof(N.TensorBasicV1.Transpose));
        return Unary(_t->Transpose, a, a.Shape.Length == 2 ? new[] { a.Shape[1], a.Shape[0] } : a.Shape);
    }

    /// <summary>Über die letzte Achse normieren: (x − Mittel) / √(Varianz + eps).</summary>
    public Tensor LayerNorm(Tensor a, float eps)
    {
        Need(nameof(N.TensorBasicV1.LayerNorm));
        _ctx.EnsureAlive();
        var o = Tensor.Zeros(a.Shape);
        fixed (float* pa = a.Data) fixed (float* po = o.Data)
        {
            var ra = Raw(a, pa); var ro = Raw(o, po);
            NhalException.Check(_t->LayerNorm(&ra, eps, &ro));
        }
        return o;
    }

    public Tensor Scale(Tensor a, float factor)
    {
        _ctx.EnsureAlive();
        var o = Tensor.Zeros(a.Shape);
        fixed (float* pa = a.Data) fixed (float* po = o.Data)
        {
            var ra = Raw(a, pa); var ro = Raw(o, po);
            NhalException.Check(_t->Scale(&ra, factor, &ro));
        }
        return o;
    }
}

/// <summary>TLS-Client aus net.tls; gültig, solange der Kontext lebt.</summary>
public sealed unsafe class Tls
{
    readonly Context _ctx;
    readonly N.NetTlsV1* _t;
    internal Tls(Context ctx, N.NetTlsV1* t) { _ctx = ctx; _t = t; }

    static byte[]? Utf8(string? s) => s is null ? null : Encoding.UTF8.GetBytes(s + "\0");

    /// <summary>Verbindung anstoßen (kehrt sofort zurück; nur die Namensauflösung blockiert).</summary>
    public TlsStream Connect(string host, ushort port, string? caFile = null, string? serverName = null)
    {
        _ctx.EnsureAlive();
        nint s = 0;
        fixed (byte* h = Utf8(host)) fixed (byte* ca = Utf8(caFile)) fixed (byte* sn = Utf8(serverName))
        {
            var o = new N.TlsOptions { StructSize = (uint)sizeof(N.TlsOptions), CaFile = ca, ServerName = sn };
            NhalException.Check(_t->Connect(h, port, &o, &s));
        }
        return new TlsStream(_t, s);
    }
}

/// <summary>Offene TLS-Verbindung. Fehler wie in C: Code.Busy = gerade nicht.</summary>
public sealed unsafe class TlsStream : IDisposable
{
    readonly N.NetTlsV1* _t;
    nint _s;
    internal TlsStream(N.NetTlsV1* t, nint s) { _t = t; _s = s; }

    nint Handle => _s != 0 ? _s : throw new ObjectDisposedException(nameof(TlsStream));

    /// <summary>Wirft bei Busy (Aufbau läuft), Unavailable oder Io (gescheitert bzw. beendet).</summary>
    public void State() => NhalException.Check(_t->State(Handle));
    public int Send(ReadOnlySpan<byte> data)
    {
        nuint n = 0;
        fixed (byte* p = data) NhalException.Check(_t->Send(Handle, p, (nuint)data.Length, &n));
        return (int)n;
    }
    public int Recv(Span<byte> buffer)
    {
        nuint n = 0;
        fixed (byte* p = buffer) NhalException.Check(_t->Recv(Handle, p, (nuint)buffer.Length, &n));
        return (int)n;
    }
    /// <summary>Wartet bis zu timeoutNs; liefert (lesbar, schreibbar). Busy = Zeit um.</summary>
    public (bool Readable, bool Writable) Wait(bool readable, bool writable, ulong timeoutNs)
    {
        uint r = 0;
        NhalException.Check(_t->Wait(Handle, (readable ? 1u : 0u) | (writable ? 2u : 0u), timeoutNs, &r));
        return ((r & 1u) != 0, (r & 2u) != 0);
    }
    /// <summary>12 oder 13 nach dem Handshake, sonst 0.</summary>
    public uint Version => _t->Version(Handle);

    public void Dispose()
    {
        if (_s != 0) _t->Close(_s);
        _s = 0;
    }
}
