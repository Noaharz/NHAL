// C#-Bindings für NHAL: Kern, time.monotonic, sys.info, sys.shell, fs.file, fs.async_read, fs.nworld,
// fs.async_write, audio.decode, compute.tensor_basic, net.tls, net.resolve, net.socket_tcp, net.socket_udp, net.websocket,
// ipc.local_socket, proc.spawn, sys.crash_report, sys.random, time.calendar, sys.stop_request, sys.library, net.poll, net.http, thread.scheduler, window.basic,
// input.state, input.gamepad, input.actions, audio.output, audio.input, audio.mixer, gfx.device (Compute-Weg),
// compute.tensor_gpu, gfx2d.batch, ui.basic, gfx.allocator
// und text.truetype.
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

    internal NhalException(Code code, string feature, string reason) : base($"{code} ({feature}): {reason}")
    {
        Code = code;
        Feature = feature;
        Reason = reason;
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

    internal nint Table(string name, uint version)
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

    /// <summary>Belegter Arbeitsspeicher des eigenen Prozesses in Bytes (sys.process); null, wenn nicht aktiv.</summary>
    public ulong? ResidentBytes
    {
        get
        {
            var t = (N.SysProcessV1*)Table("sys.process", 1);
            if (t == null) return null;
            ulong v;
            NhalException.Check(t->ResidentBytes(&v));
            return v;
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

    /// <summary>Asynchrones Lesen aus fs.async_read (blockierend verpackt); null, wenn nicht aktiv.</summary>
    public Reader? Reader
    {
        get
        {
            var t = Table("fs.async_read", 2);
            return t == 0 ? null : new Reader(this, (N.FsAsyncReadV2*)t);
        }
    }

    /// <summary>.nworld-Container; null ohne fs.nworld oder fs.async_read (Schreiben braucht zusätzlich fs.file).</summary>
    public Worlds? Worlds
    {
        get
        {
            var t = Table("fs.nworld", 1);
            var r = Table("fs.async_read", 2);
            if (t == 0 || r == 0) return null;
            return new Worlds(this, (N.FsNworldV1*)t, (N.FsAsyncReadV2*)r, (N.FsFileV1*)Table("fs.file", 1));
        }
    }

    /// <summary>Schriften aus text.truetype; null, wenn nicht aktiv.</summary>
    public Fonts? Fonts
    {
        get
        {
            var t = Table("text.truetype", 1);
            return t == 0 ? null : new Fonts(this, (N.TextTruetypeV1*)t);
        }
    }

    /// <summary>Namensauflösung aus net.resolve; null, wenn nicht aktiv.</summary>
    public Resolver? Resolver
    {
        get
        {
            var t = Table("net.resolve", 1);
            return t == 0 ? null : new Resolver(this, (N.NetResolveV1*)t);
        }
    }

    /// <summary>TCP aus net.socket_tcp; null, wenn nicht aktiv.</summary>
    public Tcp? Tcp
    {
        get
        {
            var t = Table("net.socket_tcp", 1);
            return t == 0 ? null : new Tcp(this, (N.NetSocketTcpV1*)t);
        }
    }

    /// <summary>UDP aus net.socket_udp; null, wenn nicht aktiv.</summary>
    public Udp? Udp
    {
        get
        {
            var t = Table("net.socket_udp", 1);
            return t == 0 ? null : new Udp(this, (N.NetSocketUdpV1*)t);
        }
    }

    /// <summary>Asynchrones Schreiben aus fs.async_write (blockierend verpackt); null, wenn nicht aktiv.</summary>
    public Writer? Writer
    {
        get
        {
            var t = Table("fs.async_write", 1);
            return t == 0 ? null : new Writer(this, (N.FsAsyncWriteV1*)t);
        }
    }

    /// <summary>Audiodateien dekodieren aus audio.decode; null, wenn nicht aktiv.</summary>
    public Decoder? Decoder
    {
        get
        {
            var t = Table("audio.decode", 1);
            return t == 0 ? null : new Decoder(this, (N.AudioDecodeV1*)t);
        }
    }

    /// <summary>Lokale Prozess-Verbindungen aus ipc.local_socket; null, wenn nicht aktiv.</summary>
    public Ipc? Ipc
    {
        get
        {
            var t = Table("ipc.local_socket", 1);
            return t == 0 ? null : new Ipc(this, (N.IpcLocalSocketV1*)t);
        }
    }

    /// <summary>Sichere Zufallszahlen aus sys.random; null, wenn nicht aktiv.</summary>
    public SecureRandom? SecureRandom { get { var t = Table("sys.random", 1); return t == 0 ? null : new SecureRandom(this, (N.SysRandomV1*)t); } }
    /// <summary>Kalenderzeit aus time.calendar; null, wenn nicht aktiv.</summary>
    public Calendar? Calendar { get { var t = Table("time.calendar", 1); return t == 0 ? null : new Calendar(this, (N.TimeCalendarV1*)t); } }
    /// <summary>Bitten ums Beenden aus sys.stop_request; null, wenn nicht aktiv.</summary>
    public StopRequests? StopRequests { get { var t = Table("sys.stop_request", 1); return t == 0 ? null : new StopRequests(this, (N.SysStopRequestV1*)t); } }
    /// <summary>Bibliotheken laden aus sys.library; null, wenn nicht aktiv.</summary>
    public Libraries? Libraries { get { var t = Table("sys.library", 1); return t == 0 ? null : new Libraries(this, (N.SysLibraryV1*)t); } }
    /// <summary>Warten auf viele Sockets aus net.poll; null, wenn nicht aktiv.</summary>
    public Polls? Polls { get { var t = Table("net.poll", 1); return t == 0 ? null : new Polls(this, (N.NetPollV1*)t); } }
    /// <summary>HTTP-Client aus net.http; null, wenn nicht aktiv.</summary>
    public Http? Http { get { var t = Table("net.http", 1); return t == 0 ? null : new Http(this, (N.NetHttpV1*)t); } }

    /// <summary>Programme starten und beaufsichtigen aus proc.spawn; null, wenn nicht aktiv.</summary>
    public Processes? Processes
    {
        get
        {
            var t = Table("proc.spawn", 1);
            return t == 0 ? null : new Processes(this, (N.ProcSpawnV1*)t);
        }
    }

    /// <summary>WebSocket-Client aus net.websocket; null, wenn nicht aktiv.</summary>
    public WebSockets? WebSockets
    {
        get
        {
            var t = Table("net.websocket", 1);
            return t == 0 ? null : new WebSockets(this, (N.NetWebsocketV1*)t);
        }
    }

    /// <summary>Absturzberichte aus sys.crash_report; null, wenn nicht aktiv.</summary>
    public CrashReports? CrashReports
    {
        get
        {
            var t = Table("sys.crash_report", 1);
            return t == 0 ? null : new CrashReports(this, (N.SysCrashReportV1*)t);
        }
    }

    /// <summary>Task-Scheduler aus thread.scheduler; null, wenn nicht aktiv.</summary>
    public Scheduler? Scheduler
    {
        get
        {
            var t = Table("thread.scheduler", 1);
            return t == 0 ? null : new Scheduler(this, (N.ThreadSchedulerV1*)t);
        }
    }

    /// <summary>Fenster und Ereignisse aus window.basic; null, wenn nicht aktiv.</summary>
    public Windows? Windows
    {
        get
        {
            var t = Table("window.basic", 1);
            return t == 0 ? null : new Windows(this, (N.WindowBasicV1*)t);
        }
    }

    /// <summary>Eingabezustand aus input.state; null, wenn nicht aktiv.</summary>
    public Input? Input
    {
        get { var t = Table("input.state", 1); return t == 0 ? null : new Input(this, (N.InputStateV1*)t); }
    }

    /// <summary>Gamepads aus input.gamepad; null, wenn nicht aktiv.</summary>
    public Gamepads? Gamepads
    {
        get { var t = Table("input.gamepad", 1); return t == 0 ? null : new Gamepads(this, (N.InputGamepadV1*)t); }
    }

    /// <summary>Aktionen aus input.actions; null, wenn nicht aktiv.</summary>
    public Actions? Actions
    {
        get { var t = Table("input.actions", 1); return t == 0 ? null : new Actions(this, (N.InputActionsV1*)t); }
    }

    /// <summary>Audioausgabe aus audio.output; null, wenn nicht aktiv.</summary>
    public AudioOutputs? AudioOutputs
    {
        get { var t = Table("audio.output", 1); return t == 0 ? null : new AudioOutputs(this, (N.AudioOutputV1*)t); }
    }

    /// <summary>Mikrofonaufnahme aus audio.input; null, wenn nicht aktiv.</summary>
    public AudioInputs? AudioInputs
    {
        get { var t = Table("audio.input", 1); return t == 0 ? null : new AudioInputs(this, (N.AudioInputV1*)t); }
    }

    /// <summary>Mischer aus audio.mixer; null, wenn nicht aktiv.</summary>
    public Mixers? Mixers
    {
        get { var t = Table("audio.mixer", 1); return t == 0 ? null : new Mixers(this, (N.AudioMixerV1*)t); }
    }

    /// <summary>GPU-Gerät aus gfx.device (Compute-Weg); null, wenn nicht aktiv. Einmal holen und weiterreichen.</summary>
    public Gpu? Gpu
    {
        get { var t = Table("gfx.device", 2); return t == 0 ? null : new Gpu(this, (N.GfxDeviceV2*)t); }
    }

    /// <summary>Ordner der App aus sys.shell; null, wenn nicht aktiv.</summary>
    public Shell? Shell
    {
        get
        {
            var t = Table("sys.shell", 1);
            return t == 0 ? null : new Shell(this, (N.SysShellV1*)t);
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
    /// <summary>Umbenennen oder verschieben; eine vorhandene Zieldatei wird atomar ersetzt.</summary>
    public void Rename(string from, string to)
    {
        _ctx.EnsureAlive();
        if (_t->StructSize < (uint)Marshal.OffsetOf<N.FsFileV1>(nameof(N.FsFileV1.Rename)) + (uint)IntPtr.Size)
            throw new NhalException(Code.Unsupported, "fs.file", "rename fehlt in diesem Backend");
        fixed (byte* f = Utf8(from)) fixed (byte* t = Utf8(to)) NhalException.Check(_t->Rename(f, t));
    }

    /// <summary>Hat das Backend SyncDir, Rechte, Links und Sperren?</summary>
    public bool HasExt => HasExtTable(_t);
    internal static bool HasExtTable(N.FsFileV1* t) =>
        t->StructSize >= (uint)Marshal.OffsetOf<N.FsFileV1>(nameof(N.FsFileV1.Unlock)) + (uint)IntPtr.Size;
    internal static void Ext(N.FsFileV1* t, string what)
    {
        if (!HasExtTable(t)) throw new NhalException(Code.Unsupported, "fs.file", what + " fehlt in diesem Backend");
    }

    /// <summary>Ordner selbst festschreiben (nach Rename, damit der neue Name einen Stromausfall übersteht).</summary>
    public void SyncDir(string path) { _ctx.EnsureAlive(); Ext(_t, "sync_dir"); fixed (byte* p = Utf8(path)) NhalException.Check(_t->SyncDir(p)); }

    /// <summary>Zugriffsrechte als Unix-Bits (0777); Windows kennt nur den Schreibschutz.</summary>
    public uint GetMode(string path)
    {
        _ctx.EnsureAlive(); Ext(_t, "get_mode");
        uint m = 0;
        fixed (byte* p = Utf8(path)) NhalException.Check(_t->GetMode(p, &m));
        return m;
    }
    public void SetMode(string path, uint mode) { _ctx.EnsureAlive(); Ext(_t, "set_mode"); fixed (byte* p = Utf8(path)) NhalException.Check(_t->SetMode(p, mode)); }

    /// <summary>Symbolischen Link linkPath anlegen, der auf target zeigt.</summary>
    public void MakeLink(string target, string linkPath)
    {
        _ctx.EnsureAlive(); Ext(_t, "make_link");
        fixed (byte* t = Utf8(target)) fixed (byte* l = Utf8(linkPath)) NhalException.Check(_t->MakeLink(t, l));
    }
    public string ReadLink(string linkPath)
    {
        _ctx.EnsureAlive(); Ext(_t, "read_link");
        var buf = new byte[256];
        fixed (byte* l = Utf8(linkPath))
        {
            for (;;)
            {
                nuint len = 0;
                N.Status st;
                fixed (byte* b = buf) st = _t->ReadLink(l, b, (nuint)buf.Length, &len);
                if (st.Code == (int)Code.InvalidArgument && (int)len + 1 > buf.Length) { buf = new byte[(int)len + 1]; continue; }
                NhalException.Check(st);
                return Encoding.UTF8.GetString(buf, 0, (int)len);
            }
        }
    }
    public bool IsLink(string path)
    {
        _ctx.EnsureAlive(); Ext(_t, "is_link");
        byte v = 0;
        fixed (byte* p = Utf8(path)) NhalException.Check(_t->IsLink(p, &v));
        return v != 0;
    }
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
    /// <summary>Ganze Datei sperren: exclusive = allein, sonst geteilt; ohne wait sofort Busy, wenn belegt.</summary>
    public void Lock(bool exclusive, bool wait)
    {
        Files.Ext(_t, "lock");
        NhalException.Check(_t->Lock(Handle, exclusive ? (byte)1 : (byte)0, wait ? (byte)1 : (byte)0));
    }
    public void Unlock() { Files.Ext(_t, "unlock"); NhalException.Check(_t->Unlock(Handle)); }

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

    /// <summary>Gibt es den Server-Teil (Listen/Accept) in diesem Backend?</summary>
    public bool HasServer =>
        _t->StructSize >= (uint)Marshal.OffsetOf<N.NetTlsV1>(nameof(N.NetTlsV1.ListenerClose)) + (uint)IntPtr.Size;

    /// <summary>TLS-Server: Zertifikat und unverschlüsselter Schlüssel als PEM-Dateien.
    /// Port 0 = vom System gewählt (TlsListener.Address verrät ihn); backlog 0 = Systemstandard.</summary>
    public TlsListener Listen(Address bind, string certFile, string keyFile, uint backlog = 0)
    {
        _ctx.EnsureAlive();
        if (!HasServer) throw new NhalException(Code.Unsupported, "net.tls", "listen fehlt in diesem Backend");
        var raw = bind.ToRaw();
        nint l = 0;
        fixed (byte* c = Utf8(certFile)) fixed (byte* k = Utf8(keyFile))
        {
            var o = new N.TlsServerOptions { StructSize = (uint)sizeof(N.TlsServerOptions), CertFile = c, KeyFile = k };
            NhalException.Check(_t->Listen(&raw, backlog, &o, &l));
        }
        return new TlsListener(_t, l);
    }
}

/// <summary>Lauschender TLS-Server; Dispose schließt ihn (angenommene Verbindungen bleiben offen).</summary>
public sealed unsafe class TlsListener : IDisposable
{
    readonly N.NetTlsV1* _t;
    nint _l;
    internal TlsListener(N.NetTlsV1* t, nint l) { _t = t; _l = l; }

    nint Handle => _l != 0 ? _l : throw new ObjectDisposedException(nameof(TlsListener));

    /// <summary>Wartende Verbindung annehmen; wirft Busy, wenn niemand wartet. Der Handshake läuft
    /// danach wie beim Client weiter (TlsStream.State / Wait).</summary>
    public (TlsStream Connection, Address Peer) Accept()
    {
        nint c = 0;
        N.NetAddress peer;
        NhalException.Check(_t->Accept(Handle, &c, &peer));
        return (new TlsStream(_t, c), Address.FromRaw(&peer));
    }
    /// <summary>Wartet bis zu timeoutNs auf eine Verbindung; wirft Busy, wenn die Zeit um ist.</summary>
    public void Wait(ulong timeoutNs) => NhalException.Check(_t->ListenerWait(Handle, timeoutNs));
    public Address Address
    {
        get
        {
            N.NetAddress a;
            NhalException.Check(_t->ListenerAddress(Handle, &a));
            return Address.FromRaw(&a);
        }
    }

    public void Dispose()
    {
        if (_l != 0) _t->ListenerClose(_l);
        _l = 0;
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

/* ── fs.async_read ────────────────────────────────────────────────────── */

/// <summary>Asynchrones Lesen; hier blockierend verpackt (einreichen, warten, abholen).</summary>
public sealed unsafe class Reader
{
    readonly Context _ctx;
    readonly N.FsAsyncReadV2* _t;
    internal Reader(Context ctx, N.FsAsyncReadV2* t) { _ctx = ctx; _t = t; }

    /// <summary>Bis zu size Bytes ab offset; kürzer, wenn die Datei vorher endet.</summary>
    public byte[] Read(string path, ulong offset, int size)
    {
        _ctx.EnsureAlive();
        var buf = new byte[size];
        nuint n = 0;
        fixed (byte* p = Encoding.UTF8.GetBytes(path + "\0")) fixed (byte* b = buf)
        {
            ulong req = 0;
            NhalException.Check(_t->Submit(p, offset, (nuint)size, b, 0, 0, &req));
            for (;;)
            {
                var s = _t->Result(req, &n);
                if (s.Code != (int)Code.Busy) { NhalException.Check(s); break; }
                _t->Wait(req, ulong.MaxValue);
            }
        }
        return buf[..(int)n];
    }

    /// <summary>Zahl der Lese-Threads (Desktop 2, Web 0).</summary>
    public uint IoThreads { get { _ctx.EnsureAlive(); return _t->IoThreads(); } }
}

/* ── fs.nworld ────────────────────────────────────────────────────────── */

public sealed record WorldEntry(ulong Key, ulong Offset, ulong Size, uint Crc32c, string? Name);

/// <summary>.nworld-Container: Lesen über fs.async_read, Schreiben über fs.file.</summary>
public sealed unsafe class Worlds
{
    readonly Context _ctx;
    readonly N.FsNworldV1* _t;
    readonly N.FsAsyncReadV2* _r;
    readonly N.FsFileV1* _f;
    internal Worlds(Context ctx, N.FsNworldV1* t, N.FsAsyncReadV2* r, N.FsFileV1* f) { _ctx = ctx; _t = t; _r = r; _f = f; }

    internal static byte[] Utf8(string s) => Encoding.UTF8.GetBytes(s + "\0");

    /// <summary>Schlüssel zu einem Namen (FNV-1a, 64 Bit).</summary>
    public ulong Key(string name) { _ctx.EnsureAlive(); fixed (byte* p = Utf8(name)) return _t->Key(p); }

    public uint Crc32c(ReadOnlySpan<byte> data)
    {
        _ctx.EnsureAlive();
        fixed (byte* p = data) return _t->Crc32c(0, p, (nuint)data.Length);
    }

    /// <summary>Öffnen und warten, bis der Index geladen und geprüft ist.</summary>
    public World Open(string path)
    {
        _ctx.EnsureAlive();
        nint w = 0;
        fixed (byte* p = Utf8(path)) NhalException.Check(_t->Open(_r, p, &w));
        var world = new World(_t, _r, w);
        for (;;)
        {
            var s = _t->Status(w);
            if (s.Code != (int)Code.Busy)
            {
                if (s.Code != 0) world.Dispose();
                NhalException.Check(s);
                return world;
            }
            _r->Drain();
        }
    }

    /// <summary>Neue Datei anlegen (vorhandene wird ersetzt); braucht fs.file.</summary>
    public WorldWriter Create(string path)
    {
        _ctx.EnsureAlive();
        if (_f == null) throw new NotSupportedException("fs.file fehlt (zum Schreiben)");
        nint w = 0;
        fixed (byte* p = Utf8(path)) NhalException.Check(_t->WriterCreate(_f, p, &w));
        return new WorldWriter(_t, w);
    }
}

/// <summary>Geöffnete .nworld-Datei.</summary>
public sealed unsafe class World : IDisposable
{
    readonly N.FsNworldV1* _t;
    readonly N.FsAsyncReadV2* _r;
    nint _w;
    internal World(N.FsNworldV1* t, N.FsAsyncReadV2* r, nint w) { _t = t; _r = r; _w = w; }

    nint Handle => _w != 0 ? _w : throw new ObjectDisposedException(nameof(World));

    static WorldEntry Entry(in N.NworldEntry e) =>
        new(e.Key, e.Offset, e.Size, e.Crc32c, e.Name == 0 ? null : Marshal.PtrToStringUTF8(e.Name));

    public IReadOnlyList<WorldEntry> Entries
    {
        get
        {
            var n = _t->Count(Handle);
            var list = new List<WorldEntry>((int)n);
            for (uint i = 0; i < n; ++i)
            {
                N.NworldEntry e;
                if (_t->EntryAt(_w, i, &e).Code == 0) list.Add(Entry(e));
            }
            return list;
        }
    }

    /// <summary>null, wenn es den Schlüssel nicht gibt.</summary>
    public WorldEntry? Find(ulong key)
    {
        N.NworldEntry e;
        return _t->Find(Handle, key, &e).Code == 0 ? Entry(e) : null;
    }

    /// <summary>Teil lesen und prüfen (Code.Io bei falscher Prüfsumme).</summary>
    public byte[] Read(ulong key)
    {
        var buf = new byte[(int)(Find(key)?.Size ?? 0)];
        nuint n = 0;
        fixed (byte* b = buf)
        {
            ulong req = 0;
            NhalException.Check(_t->Read(Handle, key, b, (nuint)buf.Length, &req));
            for (;;)
            {
                var s = _t->Result(_w, req, &n);
                if (s.Code != (int)Code.Busy) { NhalException.Check(s); break; }
                _r->Wait(req, ulong.MaxValue);
            }
        }
        return buf[..(int)n];
    }

    public void Dispose()
    {
        if (_w != 0) _t->Close(_w);
        _w = 0;
    }
}

/// <summary>Schreiber für eine neue .nworld-Datei; Dispose ohne Finish bricht ab.</summary>
public sealed unsafe class WorldWriter : IDisposable
{
    readonly N.FsNworldV1* _t;
    nint _w;
    internal WorldWriter(N.FsNworldV1* t, nint w) { _t = t; _w = w; }

    nint Handle => _w != 0 ? _w : throw new ObjectDisposedException(nameof(WorldWriter));

    /// <summary>Teil anhängen: mit Namen (Schlüssel = Key(name)) oder eigenem Schlüssel ≠ 0.</summary>
    public void Add(string? name, ulong key, ReadOnlySpan<byte> data)
    {
        fixed (byte* n = name is null ? null : Worlds.Utf8(name)) fixed (byte* d = data)
            NhalException.Check(_t->WriterAdd(Handle, n, key, d, (nuint)data.Length));
    }

    /// <summary>Index und Kopf schreiben und schließen.</summary>
    public void Finish()
    {
        var w = Handle;
        _w = 0;
        NhalException.Check(_t->WriterFinish(w));
    }

    public void Dispose()
    {
        if (_w != 0) _t->WriterAbort(_w);
        _w = 0;
    }
}

/* ── text.truetype ────────────────────────────────────────────────────── */

public readonly record struct Metrics(float Ascent, float Descent, float LineGap);
public readonly record struct GlyphInfo(float Advance, float LeftBearing, int X0, int Y0, int X1, int Y1);
public readonly record struct Axis(uint Tag, float Min, float Default, float Max);

/// <summary>Schriften aus text.truetype; gültig, solange der Kontext lebt.</summary>
public sealed unsafe class Fonts
{
    readonly Context _ctx;
    readonly N.TextTruetypeV1* _t;
    internal Fonts(Context ctx, N.TextTruetypeV1* t) { _ctx = ctx; _t = t; }

    /// <summary>OpenType-Tag aus vier Zeichen, z. B. Tag("wght").</summary>
    public static uint Tag(string t) => (uint)t[0] << 24 | (uint)t[1] << 16 | (uint)t[2] << 8 | t[3];

    /// <summary>Lädt .ttf/.otf/.ttc (die Daten werden kopiert).</summary>
    public Font Load(ReadOnlySpan<byte> data)
    {
        _ctx.EnsureAlive();
        nint f = 0;
        fixed (byte* p = data) NhalException.Check(_t->Load(p, (nuint)data.Length, &f));
        return new Font(_t, f);
    }
}

/// <summary>Geladene Schrift.</summary>
public sealed unsafe class Font : IDisposable
{
    readonly N.TextTruetypeV1* _t;
    nint _f;
    internal Font(N.TextTruetypeV1* t, nint f) { _t = t; _f = f; }

    nint Handle => _f != 0 ? _f : throw new ObjectDisposedException(nameof(Font));

    bool Has(string field) => _t->StructSize >= (uint)Marshal.OffsetOf<N.TextTruetypeV1>(field) + (uint)IntPtr.Size;
    void Need(string field)
    {
        if (!Has(field)) throw new NotSupportedException($"Diese NHAL-Bibliothek ist älter und kennt {field} nicht");
    }

    public float ScaleForPixelHeight(float px) => _t->ScaleForPixelHeight(Handle, px);

    public Metrics Metrics(float scale)
    {
        N.TtfMetrics m;
        _t->Metrics(Handle, scale, &m);
        return new(m.Ascent, m.Descent, m.LineGap);
    }

    /// <summary>0 = Zeichen fehlt.</summary>
    public uint GlyphIndex(int codepoint) => _t->GlyphIndex(Handle, (uint)codepoint);

    public GlyphInfo GlyphInfo(uint glyph, float scale)
    {
        N.TtfGlyphInfo g;
        NhalException.Check(_t->GlyphInfo(Handle, glyph, scale, &g));
        return new(g.Advance, g.LeftBearing, g.X0, g.Y0, g.X1, g.Y1);
    }

    public float Kerning(uint left, uint right, float scale) => _t->Kerning(Handle, left, right, scale);

    /// <summary>Abdeckung 0–255, Zeile für Zeile (Breite X1 − X0, Höhe Y1 − Y0).</summary>
    public (GlyphInfo Info, byte[] Pixels) Rasterize(uint glyph, float scale)
    {
        var g = GlyphInfo(glyph, scale);
        uint w = (uint)Math.Max(0, g.X1 - g.X0), h = (uint)Math.Max(0, g.Y1 - g.Y0);
        var px = new byte[w * h];
        fixed (byte* p = px) NhalException.Check(_t->Rasterize(_f, glyph, scale, p, w, h, w));
        return (g, px);
    }

    /// <summary>Glyphen und Cluster (Index des Zeichens in text, in Unicode-Zeichen) nach GSUB.</summary>
    public IReadOnlyList<(uint Glyph, uint Cluster)> Shape(string text)
    {
        Need(nameof(N.TextTruetypeV1.Shape));
        var cps = new List<uint>();
        for (int i = 0; i < text.Length; i += char.IsSurrogatePair(text, i) ? 2 : 1)
            cps.Add((uint)char.ConvertToUtf32(text, i));
        var cp = cps.ToArray();
        int cap = cp.Length * 2 + 8;
        for (;;)
        {
            var g = new uint[cap];
            var c = new uint[cap];
            uint n = 0;
            N.Status s;
            fixed (uint* pc = cp) fixed (uint* pg = g) fixed (uint* pk = c)
                s = _t->Shape(Handle, pc, (uint)cp.Length, null, pg, pk, (uint)cap, &n);
            if (s.Code == (int)Code.OutOfMemory && cap < cp.Length * 64 + 64) { cap *= 4; continue; }
            NhalException.Check(s);
            return Enumerable.Range(0, (int)n).Select(i => (g[i], c[i])).ToList();
        }
    }

    /// <summary>Achsen aus fvar (leer bei festen Schriften).</summary>
    public IReadOnlyList<Axis> Axes()
    {
        if (!Has(nameof(N.TextTruetypeV1.Axes))) return Array.Empty<Axis>();
        var n = _t->Axes(Handle, null, 0);
        var a = new N.TtfAxis[n];
        fixed (N.TtfAxis* p = a) _t->Axes(_f, p, n);
        return a.Select(x => new Axis(x.Tag, x.Min, x.Def, x.Max)).ToList();
    }

    /// <summary>Achsenwerte in Nutzer-Einheiten, z. B. (Fonts.Tag("wght"), 700); leer = Standard.</summary>
    public void SetVariation(params (uint Tag, float Value)[] values)
    {
        Need(nameof(N.TextTruetypeV1.SetVariation));
        var v = values.Select(x => new N.TtfVariation { Tag = x.Tag, Value = x.Value }).ToArray();
        fixed (N.TtfVariation* p = v) NhalException.Check(_t->SetVariation(Handle, p, (uint)v.Length));
    }

    public void Dispose()
    {
        if (_f != 0) _t->Destroy(_f);
        _f = 0;
    }
}

/* ── net.resolve, net.socket_tcp ──────────────────────────────────────── */

public enum Family { V4 = 4, V6 = 6 }

/// <summary>Netzadresse: IPv4 in den ersten 4 Bytes, Port in Host-Reihenfolge.</summary>
public readonly struct Address : IEquatable<Address>
{
    readonly byte[] _bytes;
    public Family Family { get; }
    public ushort Port { get; }
    public ReadOnlySpan<byte> Bytes => _bytes;

    public Address(Family family, ReadOnlySpan<byte> bytes, ushort port)
    {
        _bytes = new byte[16];
        bytes[..Math.Min(bytes.Length, 16)].CopyTo(_bytes);
        Family = family;
        Port = port;
    }

    internal static unsafe Address FromRaw(N.NetAddress* a) =>
        new(a->Family == 6 ? Family.V6 : Family.V4, new ReadOnlySpan<byte>(a->Bytes, 16), a->Port);

    internal unsafe N.NetAddress ToRaw()
    {
        var r = new N.NetAddress { Family = (int)Family, Port = Port };
        for (int i = 0; i < 16; ++i) r.Bytes[i] = _bytes[i];
        return r;
    }

    public bool Equals(Address o) => Family == o.Family && Port == o.Port && Bytes.SequenceEqual(o.Bytes);
    public override bool Equals(object? o) => o is Address a && Equals(a);
    public override int GetHashCode() => HashCode.Combine(Family, Port, _bytes[0], _bytes[1], _bytes[2], _bytes[3]);
    public static bool operator ==(Address a, Address b) => a.Equals(b);
    public static bool operator !=(Address a, Address b) => !a.Equals(b);
}

/// <summary>Namensauflösung; blockiert, bis das System antwortet.</summary>
public sealed unsafe class Resolver
{
    readonly Context _ctx;
    readonly N.NetResolveV1* _t;
    internal Resolver(Context ctx, N.NetResolveV1* t) { _ctx = ctx; _t = t; }

    /// <summary>Adressen für host mit port; family null = beide Familien.</summary>
    public List<Address> Resolve(string host, ushort port, Family? family = null)
    {
        _ctx.EnsureAlive();
        var buf = stackalloc N.NetAddress[32];
        uint count = 0;
        fixed (byte* h = Encoding.UTF8.GetBytes(host + "\0"))
            NhalException.Check(_t->Resolve(h, port, family is null ? 0u : (uint)family.Value, buf, 32, &count));
        var list = new List<Address>();
        for (uint i = 0; i < count && i < 32; ++i) list.Add(Address.FromRaw(&buf[i]));
        return list;
    }
}

/// <summary>TCP; alles nicht blockierend, Code.Busy = gerade nicht.</summary>
public sealed unsafe class Tcp
{
    readonly Context _ctx;
    readonly N.NetSocketTcpV1* _t;
    internal Tcp(Context ctx, N.NetSocketTcpV1* t) { _ctx = ctx; _t = t; }

    /// <summary>Adresse aus Text (IPv4, IPv6 in eckigen Klammern, jeweils mit oder ohne Port).</summary>
    public Address Parse(string text)
    {
        _ctx.EnsureAlive();
        N.NetAddress a;
        fixed (byte* p = Encoding.UTF8.GetBytes(text + "\0")) NhalException.Check(_t->ParseAddress(p, &a));
        return Address.FromRaw(&a);
    }

    public string Format(Address address)
    {
        _ctx.EnsureAlive();
        var raw = address.ToRaw();
        var buf = stackalloc byte[48];
        _t->FormatAddress(&raw, buf, 48);
        return Marshal.PtrToStringUTF8((nint)buf) ?? "";
    }

    /// <summary>Server; Port 0 = vom System gewählt (LocalAddress verrät ihn).</summary>
    public TcpSocket Listen(Address bind, uint backlog = 0)
    {
        _ctx.EnsureAlive();
        var raw = bind.ToRaw();
        nint s = 0;
        NhalException.Check(_t->Listen(&raw, backlog, &s));
        return new TcpSocket(_t, s);
    }

    /// <summary>Verbindung anstoßen; TcpSocket.Connected sagt, wie weit der Aufbau ist.</summary>
    public TcpSocket Connect(Address to)
    {
        _ctx.EnsureAlive();
        var raw = to.ToRaw();
        nint s = 0;
        NhalException.Check(_t->Connect(&raw, &s));
        return new TcpSocket(_t, s);
    }
}

/// <summary>Offener TCP-Socket (Server oder Verbindung).</summary>
public sealed unsafe class TcpSocket : IDisposable
{
    readonly N.NetSocketTcpV1* _t;
    nint _s;
    internal TcpSocket(N.NetSocketTcpV1* t, nint s) { _t = t; _s = s; }

    nint Handle => _s != 0 ? _s : throw new ObjectDisposedException(nameof(TcpSocket));
    internal nint Raw => Handle;

    /// <summary>Wartende Verbindung annehmen; Busy = niemand wartet.</summary>
    public (TcpSocket Connection, Address Peer) Accept()
    {
        nint c = 0;
        N.NetAddress peer;
        NhalException.Check(_t->Accept(Handle, &c, &peer));
        return (new TcpSocket(_t, c), Address.FromRaw(&peer));
    }
    /// <summary>Wirft Busy (Aufbau läuft) oder Unavailable (abgelehnt).</summary>
    public void Connected() => NhalException.Check(_t->Connected(Handle));
    public int Send(ReadOnlySpan<byte> data)
    {
        nuint n = 0;
        fixed (byte* p = data) NhalException.Check(_t->Send(Handle, p, (nuint)data.Length, &n));
        return (int)n;
    }
    /// <summary>Unavailable = Gegenstelle hat geschlossen und alles ist gelesen.</summary>
    public int Recv(Span<byte> buffer)
    {
        nuint n = 0;
        fixed (byte* p = buffer) NhalException.Check(_t->Recv(Handle, p, (nuint)buffer.Length, &n));
        return (int)n;
    }
    public void ShutdownSend() => NhalException.Check(_t->ShutdownSend(Handle));
    /// <summary>Wartet bis zu timeoutNs; liefert (lesbar, schreibbar). Busy = Zeit um.</summary>
    public (bool Readable, bool Writable) Wait(bool readable, bool writable, ulong timeoutNs)
    {
        uint r = 0;
        NhalException.Check(_t->Wait(Handle, (readable ? 1u : 0u) | (writable ? 2u : 0u), timeoutNs, &r));
        return ((r & 1u) != 0, (r & 2u) != 0);
    }
    public Address LocalAddress
    {
        get
        {
            N.NetAddress a;
            NhalException.Check(_t->LocalAddress(Handle, &a));
            return Address.FromRaw(&a);
        }
    }
    public Address PeerAddress
    {
        get
        {
            N.NetAddress a;
            NhalException.Check(_t->PeerAddress(Handle, &a));
            return Address.FromRaw(&a);
        }
    }
    public void SetNodelay(bool on) => NhalException.Check(_t->SetNodelay(Handle, on ? (byte)1 : (byte)0));

    public void Dispose()
    {
        if (_s != 0) _t->Close(_s);
        _s = 0;
    }
}

/* ── sys.shell ────────────────────────────────────────────────────────── */

/// <summary>Ordner der App und "im System öffnen".</summary>
public sealed unsafe class Shell
{
    readonly Context _ctx;
    readonly N.SysShellV1* _t;
    internal Shell(Context ctx, N.SysShellV1* t) { _ctx = ctx; _t = t; }

    static string Dir(Func<nint, nuint, N.Status> f)
    {
        var buf = new byte[4096];
        fixed (byte* p = buf)
        {
            NhalException.Check(f((nint)p, (nuint)buf.Length));
            return Marshal.PtrToStringUTF8((nint)p) ?? "";
        }
    }

    public string ProgramDir { get { _ctx.EnsureAlive(); var t = _t; return Dir((b, n) => t->ProgramDir((byte*)b, n)); } }
    public string ResourceDir { get { _ctx.EnsureAlive(); var t = _t; return Dir((b, n) => t->ResourceDir((byte*)b, n)); } }

    /// <summary>Ordner für Spielstände und Einstellungen; wird bei Bedarf angelegt.</summary>
    public string UserDataDir(string appName)
    {
        _ctx.EnsureAlive();
        var name = Encoding.UTF8.GetBytes(appName + "\0");
        var t = _t;
        return Dir((b, n) => { fixed (byte* a = name) return t->UserDataDir(a, (byte*)b, n); });
    }

    /// <summary>URL oder vorhandene Datei mit dem Standardprogramm öffnen; kehrt sofort zurück.</summary>
    public void Open(string urlOrPath)
    {
        _ctx.EnsureAlive();
        fixed (byte* p = Encoding.UTF8.GetBytes(urlOrPath + "\0")) NhalException.Check(_t->Open(p));
    }
}

/* ── net.socket_udp ───────────────────────────────────────────────────── */

/// <summary>Empfangenes Datagramm.</summary>
public sealed record Datagram(byte[] Data, bool Truncated, Address From);

/// <summary>UDP; nicht blockierend, Code.Busy = Sendepuffer voll.</summary>
public sealed unsafe class Udp
{
    readonly Context _ctx;
    readonly N.NetSocketUdpV1* _t;
    internal Udp(Context ctx, N.NetSocketUdpV1* t) { _ctx = ctx; _t = t; }

    public Address Parse(string text)
    {
        _ctx.EnsureAlive();
        N.NetAddress a;
        fixed (byte* p = Encoding.UTF8.GetBytes(text + "\0")) NhalException.Check(_t->ParseAddress(p, &a));
        return Address.FromRaw(&a);
    }

    public string Format(Address address)
    {
        _ctx.EnsureAlive();
        var raw = address.ToRaw();
        var buf = stackalloc byte[48];
        _t->FormatAddress(&raw, buf, 48);
        return Marshal.PtrToStringUTF8((nint)buf) ?? "";
    }

    /// <summary>Socket an bind; Port 0 = vom System gewählt.</summary>
    public UdpSocket Open(Address bind)
    {
        _ctx.EnsureAlive();
        var raw = bind.ToRaw();
        nint s = 0;
        NhalException.Check(_t->Open(&raw, &s));
        return new UdpSocket(_t, s);
    }
}

/// <summary>Offener UDP-Socket.</summary>
public sealed unsafe class UdpSocket : IDisposable
{
    readonly N.NetSocketUdpV1* _t;
    nint _s;
    internal UdpSocket(N.NetSocketUdpV1* t, nint s) { _t = t; _s = s; }

    nint Handle => _s != 0 ? _s : throw new ObjectDisposedException(nameof(UdpSocket));
    internal nint Raw => Handle;

    public Address LocalAddress
    {
        get
        {
            N.NetAddress a;
            NhalException.Check(_t->LocalAddress(Handle, &a));
            return Address.FromRaw(&a);
        }
    }

    public void SendTo(Address to, ReadOnlySpan<byte> data)
    {
        var raw = to.ToRaw();
        fixed (byte* p = data) NhalException.Check(_t->SendTo(Handle, &raw, p, (nuint)data.Length));
    }

    /// <summary>Nächstes Datagramm (höchstens capacity Bytes); null = gerade keins da.</summary>
    public Datagram? RecvFrom(int capacity)
    {
        var buf = new byte[capacity];
        N.UdpDatagram d;
        fixed (byte* p = buf) NhalException.Check(_t->RecvFrom(Handle, p, (nuint)capacity, &d));
        if (d.Received == 0) return null;
        return new Datagram(buf[..(int)Math.Min((ulong)d.Size, (ulong)capacity)], d.Truncated != 0, Address.FromRaw(&d.From));
    }

    /// <summary>Wartet bis zu timeoutMs (0 = nur nachsehen); true = Daten da.</summary>
    public bool Wait(uint timeoutMs)
    {
        byte r = 0;
        NhalException.Check(_t->Wait(Handle, timeoutMs, &r));
        return r != 0;
    }

    public void Dispose()
    {
        if (_s != 0) _t->Close(_s);
        _s = 0;
    }
}

/* ── fs.async_write ───────────────────────────────────────────────────── */

/// <summary>Asynchrones Schreiben; hier blockierend verpackt (einreichen, warten, abholen).</summary>
public sealed unsafe class Writer
{
    readonly Context _ctx;
    readonly N.FsAsyncWriteV1* _t;
    internal Writer(Context ctx, N.FsAsyncWriteV1* t) { _ctx = ctx; _t = t; }

    /// <summary>Schreibt data ab offset; create legt die Datei an, truncate kürzt sie vorher.</summary>
    public int Write(string path, ulong offset, ReadOnlySpan<byte> data, bool create = false, bool truncate = false)
    {
        _ctx.EnsureAlive();
        uint flags = (create ? 1u : 0u) | (truncate ? 2u : 0u);
        nuint n = 0;
        fixed (byte* p = Encoding.UTF8.GetBytes(path + "\0")) fixed (byte* b = data)
        {
            ulong req = 0;
            NhalException.Check(_t->Submit(p, offset, b, (nuint)data.Length, flags, 0, 0, &req));
            for (;;)
            {
                var s = _t->Result(req, &n);
                if (s.Code != (int)Code.Busy) { NhalException.Check(s); break; }
                _t->Wait(req, ulong.MaxValue);
            }
        }
        return (int)n;
    }

    /// <summary>Zahl der Schreib-Threads.</summary>
    public uint IoThreads { get { _ctx.EnsureAlive(); return _t->IoThreads(); } }
}

/* ── audio.decode ─────────────────────────────────────────────────────── */

public enum Container { Unknown = 0, Wav, Ogg, Mp3, Flac }

public sealed record AudioInfo(Container Container, uint SampleRate, uint Channels, uint BitsPerSample, bool IsFloat, ulong Frames)
{
    internal static AudioInfo From(in N.AudioFileInfo i) =>
        new((Container)i.Container, i.SampleRate, i.Channels, i.BitsPerSample, i.IsFloat != 0, i.Frames);
}

/// <summary>WAV, FLAC, MP3 und Ogg Vorbis aus dem Speicher zu float-PCM (Kanäle verschränkt).</summary>
public sealed unsafe class Decoder
{
    readonly Context _ctx;
    readonly N.AudioDecodeV1* _t;
    internal Decoder(Context ctx, N.AudioDecodeV1* t) { _ctx = ctx; _t = t; }

    public AudioInfo Probe(ReadOnlySpan<byte> data)
    {
        _ctx.EnsureAlive();
        N.AudioFileInfo i;
        fixed (byte* p = data) NhalException.Check(_t->Probe(p, (nuint)data.Length, &i));
        return AudioInfo.From(i);
    }

    /// <summary>Ganze Datei dekodieren; Samples verschränkt (Frames × Kanäle).</summary>
    public (AudioInfo Info, float[] Samples) Decode(ReadOnlySpan<byte> data)
    {
        var probe = Probe(data);
        int ch = (int)Math.Max(1u, probe.Channels);
        var pcm = new float[checked((int)probe.Frames * ch)];
        N.AudioFileInfo i;
        ulong written = 0;
        fixed (byte* p = data) fixed (float* o = pcm)
            NhalException.Check(_t->Decode(p, (nuint)data.Length, o, probe.Frames, &i, &written));
        return (AudioInfo.From(i), pcm[..((int)written * ch)]);
    }

    /// <summary>Strom über data; NHAL hält die Bytes fest, bis der Strom geschlossen ist.</summary>
    public AudioStream Stream(byte[] data)
    {
        _ctx.EnsureAlive();
        if (_t->StructSize < (uint)sizeof(N.AudioDecodeV1))
            throw new NhalException(Code.Unsupported, "audio.decode", "stream_open fehlt in diesem Backend");
        var pin = GCHandle.Alloc(data, GCHandleType.Pinned);
        N.AudioFileInfo i;
        nint s = 0;
        var st = _t->StreamOpen((void*)pin.AddrOfPinnedObject(), (nuint)data.Length, &i, &s);
        if (st.Code != 0) { pin.Free(); NhalException.Check(st); }
        return new AudioStream(_t, s, pin, AudioInfo.From(i));
    }
}

/// <summary>Dekodierstrom.</summary>
public sealed unsafe class AudioStream : IDisposable
{
    readonly N.AudioDecodeV1* _t;
    nint _s;
    GCHandle _pin;
    public AudioInfo Info { get; }
    internal AudioStream(N.AudioDecodeV1* t, nint s, GCHandle pin, AudioInfo info) { _t = t; _s = s; _pin = pin; Info = info; }

    nint Handle => _s != 0 ? _s : throw new ObjectDisposedException(nameof(AudioStream));

    /// <summary>Bis zu maxFrames Frames; leer = Ende.</summary>
    public float[] Read(int maxFrames)
    {
        int ch = (int)Math.Max(1u, Info.Channels);
        var pcm = new float[maxFrames * ch];
        ulong written = 0;
        fixed (float* o = pcm) NhalException.Check(_t->StreamRead(Handle, o, (ulong)maxFrames, &written));
        return pcm[..((int)written * ch)];
    }
    public void Seek(ulong frame) => NhalException.Check(_t->StreamSeek(Handle, frame));
    public ulong Tell => _t->StreamTell(Handle);

    public void Dispose()
    {
        if (_s != 0) _t->StreamClose(_s);
        _s = 0;
        if (_pin.IsAllocated) _pin.Free();
    }
}

/* ── ipc.local_socket ─────────────────────────────────────────────────── */

/// <summary>Lokale Verbindungen zwischen Prozessen über einen Namen (1–64 Zeichen aus A–Z, a–z, 0–9, '.', '_', '-').</summary>
public sealed unsafe class Ipc
{
    readonly Context _ctx;
    readonly N.IpcLocalSocketV1* _t;
    internal Ipc(Context ctx, N.IpcLocalSocketV1* t) { _ctx = ctx; _t = t; }

    /// <summary>Server unter name; Busy = dort lauscht schon einer.</summary>
    public IpcSocket Listen(string name)
    {
        _ctx.EnsureAlive();
        nint s = 0;
        fixed (byte* n = Encoding.UTF8.GetBytes(name + "\0")) NhalException.Check(_t->Listen(n, &s));
        return new IpcSocket(_t, s);
    }

    /// <summary>Verbinden; NotFound = niemand lauscht unter dem Namen.</summary>
    public IpcSocket Connect(string name)
    {
        _ctx.EnsureAlive();
        nint s = 0;
        fixed (byte* n = Encoding.UTF8.GetBytes(name + "\0")) NhalException.Check(_t->Connect(n, &s));
        return new IpcSocket(_t, s);
    }
}

/// <summary>Server oder Verbindung; nicht blockierend (Busy = gerade nicht).</summary>
public sealed unsafe class IpcSocket : IDisposable
{
    readonly N.IpcLocalSocketV1* _t;
    nint _s;
    internal IpcSocket(N.IpcLocalSocketV1* t, nint s) { _t = t; _s = s; }

    nint Handle => _s != 0 ? _s : throw new ObjectDisposedException(nameof(IpcSocket));

    public IpcSocket Accept()
    {
        nint c = 0;
        NhalException.Check(_t->Accept(Handle, &c));
        return new IpcSocket(_t, c);
    }
    public int Send(ReadOnlySpan<byte> data)
    {
        nuint n = 0;
        fixed (byte* p = data) NhalException.Check(_t->Send(Handle, p, (nuint)data.Length, &n));
        return (int)n;
    }
    /// <summary>Unavailable = Gegenstelle hat geschlossen und alles ist gelesen.</summary>
    public int Recv(Span<byte> buffer)
    {
        nuint n = 0;
        fixed (byte* p = buffer) NhalException.Check(_t->Recv(Handle, p, (nuint)buffer.Length, &n));
        return (int)n;
    }
    /// <summary>Wartet bis zu timeoutNs; Busy = Zeit um.</summary>
    public (bool Readable, bool Writable) Wait(bool readable, bool writable, ulong timeoutNs)
    {
        uint r = 0;
        NhalException.Check(_t->Wait(Handle, (readable ? 1u : 0u) | (writable ? 2u : 0u), timeoutNs, &r));
        return ((r & 1u) != 0, (r & 2u) != 0);
    }

    public void Dispose()
    {
        if (_s != 0) _t->Close(_s);
        _s = 0;
    }
}

/* ── proc.spawn ───────────────────────────────────────────────────────── */

/// <summary>Optionen für Processes.Spawn (Bits wie NHAL_PROC_*).</summary>
[Flags]
public enum ProcFlags : uint
{
    None = 0,
    /// <summary>Process.Write und CloseStdin; sonst ist die Eingabe leer.</summary>
    PipeStdin = 1,
    /// <summary>Process.Read(ProcStream.Stdout); sonst erbt das Programm die Ausgabe.</summary>
    PipeStdout = 2,
    PipeStderr = 4,
    /// <summary>stderr dorthin, wohin stdout geht.</summary>
    MergeStderr = 8,
    /// <summary>Programm ohne Pfad im PATH suchen.</summary>
    SearchPath = 16,
    /// <summary>Läuft nach Dispose und dem Ende der App weiter.</summary>
    KeepRunning = 32,
    /// <summary>In einem Pseudo-Terminal (Processes.HasPty); Ein- und Ausgabe über Write/Read(Stdout).</summary>
    Pty = 64,
}

public enum ProcStream { Stdout = 0, Stderr = 1 }

/// <summary>Ende eines Programms: Exit-Code oder (macOS/Linux) das Signal, an dem es starb.</summary>
public readonly record struct ProcExit(int ExitCode, int Signal);

/// <summary>Was Processes.Spawn außer Programm und Argumenten braucht.</summary>
public sealed record SpawnOptions
{
    /// <summary>Arbeitsordner; null = der der App.</summary>
    public string? Cwd { get; init; }
    /// <summary>"NAME=WERT" setzt, "NAME" entfernt; null = Umgebung der App erben.</summary>
    public IReadOnlyList<string>? Env { get; init; }
    public ProcFlags Flags { get; init; }
    /// <summary>Ausgabe an diese Datei anhängen.</summary>
    public string? StdoutFile { get; init; }
    public string? StderrFile { get; init; }
    /// <summary>Mit ProcFlags.Pty: Breite und Höhe in Zeichen, 0 = 80 × 24.</summary>
    public ushort PtyCols { get; init; }
    public ushort PtyRows { get; init; }
}

/// <summary>Andere Programme starten und beaufsichtigen (proc.spawn).</summary>
public sealed unsafe class Processes
{
    readonly Context _ctx;
    readonly N.ProcSpawnV1* _t;
    internal Processes(Context ctx, N.ProcSpawnV1* t) { _ctx = ctx; _t = t; }

    /// <summary>Kann das Backend Pseudo-Terminals (ProcFlags.Pty, Process.Resize)?</summary>
    public bool HasPty => _t->StructSize >= (uint)Marshal.OffsetOf<N.ProcSpawnV1>(nameof(N.ProcSpawnV1.Resize)) + (uint)IntPtr.Size;

    /// <summary>Startet program mit args (ohne Shell). NotFound = Programm oder Arbeitsordner fehlt.</summary>
    public Process Spawn(string program, IReadOnlyList<string> args, SpawnOptions? options = null)
    {
        _ctx.EnsureAlive();
        options ??= new SpawnOptions();
        var mem = new List<nint>();
        nint Str(string? v)
        {
            if (v is null) return 0;
            var p = Marshal.StringToCoTaskMemUTF8(v);
            mem.Add(p);
            return p;
        }
        nint List(IReadOnlyList<string> items)
        {
            var p = Marshal.AllocCoTaskMem((items.Count + 1) * sizeof(nint));
            mem.Add(p);
            for (int i = 0; i < items.Count; ++i) Marshal.WriteIntPtr(p, i * sizeof(nint), Str(items[i]));
            Marshal.WriteIntPtr(p, items.Count * sizeof(nint), 0);
            return p;
        }
        try
        {
            var d = new N.ProcDesc
            {
                StructSize = (uint)sizeof(N.ProcDesc),
                Program = (byte*)Str(program),
                Args = (byte**)List(args),
                Cwd = (byte*)Str(options.Cwd),
                Env = options.Env is null ? null : (byte**)List(options.Env),
                Flags = (uint)options.Flags,
                StdoutFile = (byte*)Str(options.StdoutFile),
                StderrFile = (byte*)Str(options.StderrFile),
                PtyCols = options.PtyCols,
                PtyRows = options.PtyRows,
            };
            nint h = 0;
            NhalException.Check(_t->Spawn(&d, &h));
            return new Process(_t, h);
        }
        finally
        {
            foreach (var p in mem) Marshal.FreeCoTaskMem(p);
        }
    }
}

/// <summary>Ein gestartetes Programm. Dispose beendet es hart, außer mit ProcFlags.KeepRunning.</summary>
public sealed unsafe class Process : IDisposable
{
    readonly N.ProcSpawnV1* _t;
    nint _p;
    internal Process(N.ProcSpawnV1* t, nint p) { _t = t; _p = p; }

    nint Handle => _p != 0 ? _p : throw new ObjectDisposedException(nameof(Process));

    public ulong Pid => _t->Pid(Handle);

    /// <summary>Nicht blockierend; Busy = Leitung voll, Unavailable = liest nicht mehr.</summary>
    public int Write(ReadOnlySpan<byte> data)
    {
        nuint n = 0;
        fixed (byte* p = data) NhalException.Check(_t->Write(Handle, p, (nuint)data.Length, &n));
        return (int)n;
    }
    public void CloseStdin() => NhalException.Check(_t->CloseStdin(Handle));

    /// <summary>Nicht blockierend; Busy = gerade nichts da, Unavailable = zu und leer.</summary>
    public int Read(ProcStream stream, Span<byte> buffer)
    {
        nuint n = 0;
        fixed (byte* p = buffer) NhalException.Check(_t->Read(Handle, (int)stream, p, (nuint)buffer.Length, &n));
        return (int)n;
    }

    /// <summary>Wartet bis zu timeoutNs; Busy = Zeit um.</summary>
    public (bool Stdout, bool Stderr, bool Exited) Wait(bool stdout, bool stderr, bool exited, ulong timeoutNs)
    {
        uint r = 0;
        uint ev = (stdout ? 1u : 0u) | (stderr ? 2u : 0u) | (exited ? 4u : 0u);
        NhalException.Check(_t->Wait(Handle, ev, timeoutNs, &r));
        return ((r & 1u) != 0, (r & 2u) != 0, (r & 4u) != 0);
    }

    /// <summary>null = läuft noch.</summary>
    public ProcExit? Status()
    {
        N.ProcExit e;
        var s = _t->GetStatus(Handle, &e);
        if (s.Code == (int)Code.Busy) return null;
        NhalException.Check(s);
        return new ProcExit(e.ExitCode, e.Signal);
    }

    /// <summary>Größe des Pseudo-Terminals ändern (nur mit ProcFlags.Pty).</summary>
    public void Resize(ushort cols, ushort rows)
    {
        if (_t->StructSize < (uint)Marshal.OffsetOf<N.ProcSpawnV1>(nameof(N.ProcSpawnV1.Resize)) + (uint)IntPtr.Size)
            throw new NhalException(Code.Unsupported, "proc.spawn", "resize fehlt in diesem Backend");
        NhalException.Check(_t->Resize(Handle, cols, rows));
    }

    /// <summary>Ganze Gruppe beenden; force = hart. Windows ohne Fenster: höflich gibt Unsupported.</summary>
    public void Terminate(bool force) => NhalException.Check(_t->Terminate(Handle, force ? (byte)1 : (byte)0));

    /// <summary>Liest eine Leitung bis zum Ende (blockiert dafür, höchstens timeoutNs).</summary>
    public byte[] ReadToEnd(ProcStream stream, ulong timeoutNs)
    {
        var all = new List<byte>();
        var buf = new byte[4096];
        var watch = System.Diagnostics.Stopwatch.StartNew();
        for (;;)
        {
            try { int n = Read(stream, buf); all.AddRange(buf.AsSpan(0, n).ToArray()); }
            catch (NhalException e) when (e.Code == Code.Unavailable) { return all.ToArray(); }
            catch (NhalException e) when (e.Code == Code.Busy)
            {
                ulong spent = (ulong)watch.Elapsed.Ticks * 100;
                if (spent >= timeoutNs) throw;
                try { Wait(stream == ProcStream.Stdout, stream == ProcStream.Stderr, false, Math.Min(timeoutNs - spent, 100_000_000)); }
                catch (NhalException) { }
            }
        }
    }

    public void Dispose()
    {
        if (_p != 0) _t->Close(_p);
        _p = 0;
    }
}

/* ── net.websocket ────────────────────────────────────────────────────── */

public enum WsState { Connecting = 0, Open, Closing, Closed }

public sealed record WsMessage(byte[] Data, bool Text, bool Truncated);

/// <summary>WebSocket-Client (ws:// und wss://).</summary>
public sealed unsafe class WebSockets
{
    readonly Context _ctx;
    readonly N.NetWebsocketV1* _t;
    internal WebSockets(Context ctx, N.NetWebsocketV1* t) { _ctx = ctx; _t = t; }

    /// <summary>Verbindung anstoßen; caFile = zusätzlich vertrauenswürdige Zertifikate (PEM).</summary>
    public WebSocket Connect(string url, string? caFile = null)
    {
        _ctx.EnsureAlive();
        nint w = 0;
        fixed (byte* u = Encoding.UTF8.GetBytes(url + "\0"))
        {
            if (caFile is null) NhalException.Check(_t->Connect(u, &w));
            else
            {
                if (_t->StructSize < (uint)sizeof(N.NetWebsocketV1))
                    throw new NhalException(Code.Unsupported, "net.websocket", "connect_ex fehlt in diesem Backend");
                fixed (byte* c = Encoding.UTF8.GetBytes(caFile + "\0"))
                {
                    var o = new N.WsOptions { CaFile = c };
                    NhalException.Check(_t->ConnectEx(u, &o, &w));
                }
            }
        }
        return new WebSocket(_t, w);
    }
}

/// <summary>WebSocket-Verbindung.</summary>
public sealed unsafe class WebSocket : IDisposable
{
    readonly N.NetWebsocketV1* _t;
    nint _w;
    internal WebSocket(N.NetWebsocketV1* t, nint w) { _t = t; _w = w; }

    nint Handle => _w != 0 ? _w : throw new ObjectDisposedException(nameof(WebSocket));

    public WsState State => (WsState)_t->State(Handle);
    public void Send(ReadOnlySpan<byte> data, bool text = false)
    {
        fixed (byte* p = data) NhalException.Check(_t->Send(Handle, p, (nuint)data.Length, text ? (byte)1 : (byte)0));
    }
    public void SendText(string text) => Send(Encoding.UTF8.GetBytes(text), true);
    /// <summary>Nächste Nachricht; Busy = gerade keine, Unavailable = geschlossen und leer.</summary>
    public WsMessage Recv(int capacity)
    {
        var buf = new byte[capacity];
        N.WsMessage m;
        fixed (byte* p = buf) NhalException.Check(_t->Recv(Handle, p, (nuint)capacity, &m));
        return new WsMessage(buf[..(int)Math.Min((ulong)m.Size, (ulong)capacity)], m.Text != 0, m.Truncated != 0);
    }
    /// <summary>true = etwas ist passiert, false = Zeit um.</summary>
    public bool Wait(uint timeoutMs)
    {
        var s = _t->Wait(Handle, timeoutMs);
        if (s.Code == (int)Code.Busy) return false;
        NhalException.Check(s);
        return true;
    }
    /// <summary>Schließen anstoßen; code 1000 = normal, reason höchstens 123 Bytes.</summary>
    public void Close(ushort code = 1000, string reason = "")
    {
        fixed (byte* r = Encoding.UTF8.GetBytes(reason + "\0")) NhalException.Check(_t->Close(Handle, code, r));
    }
    /// <summary>Code aus der Close-Nachricht der Gegenstelle, 1006 ohne, 0 solange offen.</summary>
    public ushort CloseCode => _t->CloseCode(Handle);

    public void Dispose()
    {
        if (_w != 0) _t->Destroy(_w);
        _w = 0;
    }
}

/* ── sys.crash_report ─────────────────────────────────────────────────── */

public enum CoreDump { System = 0, Off, On }

/// <summary>
/// Absturzberichte schreiben und beim nächsten Start finden. Hinweis: Die
/// .NET-Laufzeit fängt Speicherfehler selbst (NullReferenceException). Nach
/// Install schreibt NHAL dafür zuerst einen Bericht und reicht das Signal dann
/// an .NET weiter; für reine .NET-Ausnahmen ist Install darum meist nicht das
/// Richtige, WriteReport und Previous schon.
/// </summary>
public sealed unsafe class CrashReports
{
    const int PathMax = 4096;
    readonly Context _ctx;
    readonly N.SysCrashReportV1* _t;
    internal CrashReports(Context ctx, N.SysCrashReportV1* t) { _ctx = ctx; _t = t; }

    /// <summary>Ab jetzt schreibt ein Absturz einen Bericht nach directory (muss existieren).</summary>
    public void Install(string directory, string appName, string? appVersion = null)
    {
        _ctx.EnsureAlive();
        fixed (byte* d = Encoding.UTF8.GetBytes(directory + "\0"))
        fixed (byte* n = Encoding.UTF8.GetBytes(appName + "\0"))
        fixed (byte* v = appVersion is null ? null : Encoding.UTF8.GetBytes(appVersion + "\0"))
        {
            var desc = new N.CrashDesc { Directory = d, AppName = n, AppVersion = v };
            NhalException.Check(_t->Install(&desc));
        }
    }

    public void Uninstall() { _ctx.EnsureAlive(); _t->Uninstall(); }

    /// <summary>Schreibt sofort einen Bericht, ohne zu beenden; liefert seinen Pfad.</summary>
    public string WriteReport(string reason)
    {
        _ctx.EnsureAlive();
        var buf = new byte[PathMax];
        fixed (byte* r = Encoding.UTF8.GetBytes(reason + "\0")) fixed (byte* p = buf)
        {
            NhalException.Check(_t->WriteReport(r, p, PathMax));
            return Marshal.PtrToStringUTF8((nint)p) ?? "";
        }
    }

    /// <summary>Neuester Bericht eines früheren Laufs; null = keiner.</summary>
    public string? Previous()
    {
        _ctx.EnsureAlive();
        var buf = new byte[PathMax];
        fixed (byte* p = buf)
        {
            var s = _t->Previous(p, PathMax);
            if (s.Code == (int)Code.NotFound) return null;
            NhalException.Check(s);
            return Marshal.PtrToStringUTF8((nint)p);
        }
    }

    void HasCoreDump()
    {
        _ctx.EnsureAlive();
        if (_t->StructSize < (uint)sizeof(N.SysCrashReportV1))
            throw new NhalException(Code.Unsupported, "sys.crash_report", "set_core_dump fehlt in diesem Backend");
    }

    public void SetCoreDump(CoreDump mode) { HasCoreDump(); NhalException.Check(_t->SetCoreDump((int)mode)); }

    /// <summary>Würde ein Absturz jetzt einen Abzug schreiben, und wohin (leer, wenn unbekannt).</summary>
    public (bool Enabled, string Location) CoreDumpInfo()
    {
        HasCoreDump();
        byte on = 0;
        var buf = new byte[PathMax];
        fixed (byte* p = buf)
        {
            NhalException.Check(_t->CoreDumpInfo(&on, p, PathMax));
            return (on != 0, Marshal.PtrToStringUTF8((nint)p) ?? "");
        }
    }
}

/* ── thread.scheduler ─────────────────────────────────────────────────── */

public enum Priority { High = 0, Normal, Low }

/// <summary>Handle einer Aufgabe (ein Wert; nach Abschluss meldet es weiter "fertig").</summary>
public readonly record struct TaskHandle(uint Index, uint Generation)
{
    public static readonly TaskHandle None = default;
    internal N.NhalTask Raw => new() { Index = Index, Generation = Generation };
}

/// <summary>Task-Scheduler mit Abhängigkeiten und Prioritäten.</summary>
public sealed unsafe class Scheduler
{
    readonly Context _ctx;
    readonly N.ThreadSchedulerV1* _t;
    internal Scheduler(Context ctx, N.ThreadSchedulerV1* t) { _ctx = ctx; _t = t; }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(System.Runtime.CompilerServices.CallConvCdecl) })]
    static void Run(nint user)
    {
        var h = GCHandle.FromIntPtr(user);
        var job = (Action)h.Target!;
        h.Free();
        // Eine Ausnahme darf nicht über die C-Grenze laufen.
        try { job(); }
        catch (Exception e) { Console.Error.WriteLine($"nhal: Aufgabe im thread.scheduler ist abgebrochen ({e.GetType().Name})"); }
    }

    /// <summary>Reiht job ein; er startet, wenn alle deps fertig sind. Busy = Tabelle voll.</summary>
    public TaskHandle Submit(Action job, Priority priority = Priority.Normal, params TaskHandle[] deps)
    {
        _ctx.EnsureAlive();
        var raw = new N.NhalTask[deps.Length];
        for (int i = 0; i < deps.Length; ++i) raw[i] = deps[i].Raw;
        var h = GCHandle.Alloc(job);
        N.NhalTask outTask;
        N.Status s;
        fixed (N.NhalTask* d = raw)
            s = _t->Submit(&Run, GCHandle.ToIntPtr(h), (int)priority, d, (uint)raw.Length, &outTask);
        if (s.Code != 0) { h.Free(); NhalException.Check(s); }
        return new TaskHandle(outTask.Index, outTask.Generation);
    }

    public bool IsDone(TaskHandle task) => _t->IsDone(task.Raw) != 0;
    /// <summary>Wartet auf task und führt währenddessen selbst bereite Aufgaben aus.</summary>
    public void Wait(TaskHandle task) => _t->Wait(task.Raw);
    public void WaitAll() => _t->WaitAll();
    /// <summary>Eigene Worker-Threads; 0 = Aufgaben laufen sofort im aufrufenden Thread.</summary>
    public uint WorkerCount => _t->WorkerCount();
    public uint Capacity => _t->Capacity();
}

/* ── window.basic ─────────────────────────────────────────────────────── */

/// <summary>Taste nach Position auf einer US-Tastatur (wie nhal_key).</summary>
public enum Key
{
    Unknown = 0,
    A = 1,
    B = 2,
    C = 3,
    D = 4,
    E = 5,
    F = 6,
    G = 7,
    H = 8,
    I = 9,
    J = 10,
    K = 11,
    L = 12,
    M = 13,
    N = 14,
    O = 15,
    P = 16,
    Q = 17,
    R = 18,
    S = 19,
    T = 20,
    U = 21,
    V = 22,
    W = 23,
    X = 24,
    Y = 25,
    Z = 26,
    D0 = 27,
    D1 = 28,
    D2 = 29,
    D3 = 30,
    D4 = 31,
    D5 = 32,
    D6 = 33,
    D7 = 34,
    D8 = 35,
    D9 = 36,
    F1 = 37,
    F2 = 38,
    F3 = 39,
    F4 = 40,
    F5 = 41,
    F6 = 42,
    F7 = 43,
    F8 = 44,
    F9 = 45,
    F10 = 46,
    F11 = 47,
    F12 = 48,
    F13 = 49,
    F14 = 50,
    F15 = 51,
    F16 = 52,
    F17 = 53,
    F18 = 54,
    F19 = 55,
    F20 = 56,
    Enter = 57,
    Escape = 58,
    Backspace = 59,
    Tab = 60,
    Space = 61,
    Minus = 62,
    Equal = 63,
    LeftBracket = 64,
    RightBracket = 65,
    Backslash = 66,
    Semicolon = 67,
    Apostrophe = 68,
    Grave = 69,
    Comma = 70,
    Period = 71,
    Slash = 72,
    IntlBackslash = 73,
    CapsLock = 74,
    LeftShift = 75,
    RightShift = 76,
    LeftCtrl = 77,
    RightCtrl = 78,
    LeftAlt = 79,
    RightAlt = 80,
    LeftSuper = 81,
    RightSuper = 82,
    Up = 83,
    Down = 84,
    Left = 85,
    Right = 86,
    Home = 87,
    End = 88,
    PageUp = 89,
    PageDown = 90,
    Insert = 91,
    Delete = 92,
    PrintScreen = 93,
    ScrollLock = 94,
    Pause = 95,
    Menu = 96,
    NumLock = 97,
    Kp0 = 98,
    Kp1 = 99,
    Kp2 = 100,
    Kp3 = 101,
    Kp4 = 102,
    Kp5 = 103,
    Kp6 = 104,
    Kp7 = 105,
    Kp8 = 106,
    Kp9 = 107,
    KpDecimal = 108,
    KpDivide = 109,
    KpMultiply = 110,
    KpSubtract = 111,
    KpAdd = 112,
    KpEnter = 113,
    KpEqual = 114,}

[Flags] public enum Mods : uint { None = 0, Shift = 1, Ctrl = 2, Alt = 4, Super = 8, CapsLock = 16 }
/// <summary>Zustand eines Fensters (Window.SetState).</summary>
public enum WindowState { Normal = 0, Maximized = 1, Minimized = 2 }

[Flags] public enum WindowFlags : uint { None = 0, Resizable = 1, Hidden = 2, Borderless = 4, HighDpi = 8, NoActivate = 16 }
public enum MouseButton { Left = 0, Right, Middle, X1, X2 }
public enum PointerPhase { Down = 0, Move, Up, Cancel }
public enum EventType
{
    None = 0, Quit, WindowClose, WindowResize, WindowFocus, WindowBlur, KeyDown, KeyUp, TextInput, TextEditing,
    MouseMove, MouseDown, MouseUp, MouseWheel, MouseEnter, MouseLeave, FileDrop, Touch, Pen,
}

public readonly record struct KeyEvent(Key Key, Mods Mods, bool Repeat = false, uint Native = 0);
public readonly record struct MouseEvent(float X, float Y, float Dx, float Dy, MouseButton Button, uint Buttons, uint Clicks, Mods Mods);
public readonly record struct WheelEvent(float Dx, float Dy, bool Precise, Mods Mods, float X, float Y);
public readonly record struct WindowSize(uint Width, uint Height, uint PixelWidth, uint PixelHeight, float Scale);
public readonly record struct DropEvent(string Path, float X, float Y, uint Index, uint Count);
public readonly record struct TouchEvent(ulong Id, PointerPhase Phase, float X, float Y, float Pressure);
public readonly record struct PenEvent(ulong Id, PointerPhase Phase, float X, float Y, float Pressure, float TiltX, float TiltY,
                                       bool Eraser, bool Contact, uint Buttons);

/// <summary>Ereignis aus window.basic; gefüllt ist nur die Nutzlast, die zu Type passt.</summary>
public sealed record Event(EventType Type, uint Window = 0)
{
    public double Time { get; init; }
    public bool Synthetic { get; init; } = true;
    public KeyEvent? Key { get; init; }
    /// <summary>TextInput und TextEditing (UTF-8 nach string).</summary>
    public string? Text { get; init; }
    public int Cursor { get; init; } = -1;
    public int SelectionLength { get; init; }
    public MouseEvent? Mouse { get; init; }
    public WheelEvent? Wheel { get; init; }
    public WindowSize? Resize { get; init; }
    public DropEvent? Drop { get; init; }
    public TouchEvent? Touch { get; init; }
    public PenEvent? Pen { get; init; }

    internal static Event From(in N.InputEvent e)
    {
        var t = (EventType)e.Type;
        var ev = new Event(t, e.Window) { Time = e.Time, Synthetic = e.Synthetic != 0 };
        var m = e.Mouse;
        var mouse = new MouseEvent(m.X, m.Y, m.Dx, m.Dy, (MouseButton)m.Button, m.Buttons, m.Clicks, (Mods)m.Mods);
        return t switch
        {
            EventType.KeyDown or EventType.KeyUp =>
                ev with { Key = new KeyEvent((Key)e.Key.Key, (Mods)e.Key.Mods, e.Key.Repeat != 0, e.Key.Native) },
            EventType.TextInput or EventType.TextEditing =>
                ev with { Text = Marshal.PtrToStringUTF8(e.Text.Text) ?? "", Cursor = e.Text.Cursor, SelectionLength = e.Text.SelectionLength },
            EventType.MouseMove or EventType.MouseDown or EventType.MouseUp or EventType.MouseEnter or EventType.MouseLeave =>
                ev with { Mouse = mouse },
            EventType.MouseWheel => ev with
            {
                Wheel = new WheelEvent(e.Wheel.Dx, e.Wheel.Dy, e.Wheel.Precise != 0, (Mods)e.Wheel.Mods, e.Wheel.X, e.Wheel.Y)
            },
            EventType.WindowResize => ev with
            {
                Resize = new WindowSize(e.Resize.Width, e.Resize.Height, e.Resize.PixelWidth, e.Resize.PixelHeight, e.Resize.Scale)
            },
            EventType.FileDrop => ev with
            {
                Drop = new DropEvent(Marshal.PtrToStringUTF8(e.Drop.Path) ?? "", e.Drop.X, e.Drop.Y, e.Drop.Index, e.Drop.Count)
            },
            EventType.Touch => ev with
            {
                Touch = new TouchEvent(e.Touch.Id, (PointerPhase)e.Touch.Phase, e.Touch.X, e.Touch.Y, e.Touch.Pressure)
            },
            EventType.Pen => ev with
            {
                Pen = new PenEvent(e.Pen.Id, (PointerPhase)e.Pen.Phase, e.Pen.X, e.Pen.Y, e.Pen.Pressure, e.Pen.TiltX,
                                   e.Pen.TiltY, e.Pen.Eraser != 0, e.Pen.Contact != 0, e.Pen.Buttons)
            },
            _ => ev,
        };
    }
}

/// <summary>Fenster und Ereignisse aus window.basic. macOS: nur im Hauptthread.</summary>
public sealed unsafe class Windows
{
    readonly Context _ctx;
    readonly N.WindowBasicV1* _t;
    internal Windows(Context ctx, N.WindowBasicV1* t) { _ctx = ctx; _t = t; }

    /// <summary>Neues Fenster; width/height 0 = 1280×720.</summary>
    public Window Create(string title, uint width = 0, uint height = 0, WindowFlags flags = WindowFlags.None)
    {
        _ctx.EnsureAlive();
        uint id = 0;
        fixed (byte* t = Encoding.UTF8.GetBytes(title + "\0"))
        {
            var d = new N.WindowDesc { Title = t, Width = width, Height = height, Flags = (uint)flags };
            NhalException.Check(_t->Create(&d, &id));
        }
        return new Window(_t, id);
    }

    internal static bool Has(N.WindowBasicV1* t, string field) =>
        t->StructSize >= (uint)Marshal.OffsetOf<N.WindowBasicV1>(field) + (uint)IntPtr.Size;

    /// <summary>Beschriftung einer Taste im aktuellen Tastaturlayout (Zeichentasten, z. B. Key.Y → "Z"
    /// auf deutscher Tastatur) bzw. fester englischer Name ("Enter", "F5", "Keypad 7").</summary>
    public string KeyName(Key key)
    {
        _ctx.EnsureAlive();
        if (!Has(_t, nameof(N.WindowBasicV1.KeyName)))
            throw new NhalException(Code.Unsupported, "window.basic", "key_name fehlt in diesem Backend");
        nuint n = 0;
        NhalException.Check(_t->KeyName((int)key, null, 0, &n));
        var buf = new byte[(int)n + 1];
        fixed (byte* p = buf) NhalException.Check(_t->KeyName((int)key, p, (nuint)buf.Length, &n));
        return Encoding.UTF8.GetString(buf, 0, (int)Math.Min(n, (nuint)(buf.Length - 1)));
    }

    /// <summary>Text in die Zwischenablage des Systems ("" leert sie).</summary>
    public void SetClipboardText(string text)
    {
        _ctx.EnsureAlive();
        if (!Has(_t, nameof(N.WindowBasicV1.ClipboardText)))
            throw new NhalException(Code.Unsupported, "window.basic", "set_clipboard_text fehlt in diesem Backend");
        fixed (byte* t = Encoding.UTF8.GetBytes(text + "\0")) NhalException.Check(_t->SetClipboardText(t));
    }

    /// <summary>Text aus der Zwischenablage ("" = keiner).</summary>
    public string ClipboardText()
    {
        _ctx.EnsureAlive();
        if (!Has(_t, nameof(N.WindowBasicV1.ClipboardText)))
            throw new NhalException(Code.Unsupported, "window.basic", "clipboard_text fehlt in diesem Backend");
        nuint n = 0;
        NhalException.Check(_t->ClipboardText(null, 0, &n));
        var buf = new byte[(int)n + 1];
        fixed (byte* p = buf) NhalException.Check(_t->ClipboardText(p, (nuint)buf.Length, &n));
        return Encoding.UTF8.GetString(buf, 0, (int)Math.Min(n, (nuint)(buf.Length - 1)));
    }

    /// <summary>Ereignisse vom System holen (nicht blockierend).</summary>
    public void PollEvents() { _ctx.EnsureAlive(); _t->PollEvents(); }
    /// <summary>Wie PollEvents, wartet aber bis zu timeoutMs; true = es kam eins.</summary>
    public bool WaitEvents(uint timeoutMs) { _ctx.EnsureAlive(); return _t->WaitEvents(timeoutMs) != 0; }

    public Event? NextEvent()
    {
        _ctx.EnsureAlive();
        N.InputEvent e;
        return _t->NextEvent(&e) != 0 ? Event.From(e) : null;
    }

    public ulong DroppedEvents => _t->DroppedEvents();

    /// <summary>Fertiges Ereignis einreihen (für Tests und Replays); NHAL kopiert den Text.</summary>
    public void PushEvent(Event ev)
    {
        _ctx.EnsureAlive();
        var e = ToRaw(ev, out var str);
        try { NhalException.Check(_t->PushEvent(&e)); }
        finally { Marshal.FreeCoTaskMem(str); }
    }

    /// <summary>Rohes C-Ereignis; str (Text oder Pfad) gibt der Aufrufer mit FreeCoTaskMem frei.</summary>
    internal static N.InputEvent ToRaw(Event ev, out nint str)
    {
        var e = new N.InputEvent { Type = (int)ev.Type, Window = ev.Window, Time = ev.Time, Synthetic = ev.Synthetic ? (byte)1 : (byte)0 };
        if (ev.Key is { } k) e.Key = new N.KeyEventRaw { Key = (int)k.Key, Mods = (uint)k.Mods, Repeat = k.Repeat ? (byte)1 : (byte)0, Native = k.Native };
        if (ev.Mouse is { } m)
            e.Mouse = new N.MouseEventRaw { X = m.X, Y = m.Y, Dx = m.Dx, Dy = m.Dy, Button = (int)m.Button, Buttons = m.Buttons, Clicks = m.Clicks, Mods = (uint)m.Mods };
        if (ev.Wheel is { } w)
            e.Wheel = new N.WheelEventRaw { Dx = w.Dx, Dy = w.Dy, Precise = w.Precise ? (byte)1 : (byte)0, Mods = (uint)w.Mods, X = w.X, Y = w.Y };
        if (ev.Resize is { } r)
            e.Resize = new N.ResizeEventRaw { Width = r.Width, Height = r.Height, PixelWidth = r.PixelWidth, PixelHeight = r.PixelHeight, Scale = r.Scale };
        if (ev.Touch is { } tc) e.Touch = new N.TouchEventRaw { Id = tc.Id, Phase = (int)tc.Phase, X = tc.X, Y = tc.Y, Pressure = tc.Pressure };
        if (ev.Pen is { } p)
            e.Pen = new N.PenEventRaw
            {
                Id = p.Id, Phase = (int)p.Phase, X = p.X, Y = p.Y, Pressure = p.Pressure, TiltX = p.TiltX, TiltY = p.TiltY,
                Eraser = p.Eraser ? (byte)1 : (byte)0, Contact = p.Contact ? (byte)1 : (byte)0, Buttons = p.Buttons,
            };
        str = Marshal.StringToCoTaskMemUTF8(ev.Drop is { } dr ? dr.Path : ev.Text);
        if (ev.Drop is { } d) e.Drop = new N.DropEventRaw { Path = str, X = d.X, Y = d.Y, Index = d.Index, Count = d.Count };
        else if (ev.Text is not null) e.Text = new N.TextEventRaw { Text = str, Cursor = ev.Cursor, SelectionLength = ev.SelectionLength };
        return e;
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(System.Runtime.CompilerServices.CallConvCdecl) })]
    static byte Frame(nint user)
    {
        var f = (Func<bool>)GCHandle.FromIntPtr(user).Target!;
        // Eine Ausnahme beendet die Schleife statt über die C-Grenze zu laufen.
        try { return f() ? (byte)1 : (byte)0; }
        catch (Exception e) { Console.Error.WriteLine($"nhal: Ausnahme in run ({e.GetType().Name})"); return 0; }
    }

    /// <summary>Ruft frame pro Bild auf, bis es false liefert (nativ kehrt Run danach zurück).</summary>
    public void Run(Func<bool> frame)
    {
        _ctx.EnsureAlive();
        var h = GCHandle.Alloc(frame);
        try { NhalException.Check(_t->Run(&Frame, 0, GCHandle.ToIntPtr(h))); }
        finally { h.Free(); }
    }
}

/// <summary>Offenes Fenster.</summary>
public sealed unsafe class Window : IDisposable
{
    internal readonly N.WindowBasicV1* _t;
    uint _id;
    internal Window(N.WindowBasicV1* t, uint id) { _t = t; _id = id; }

    /// <summary>ID wie in Event.Window.</summary>
    public uint Id => _id != 0 ? _id : throw new ObjectDisposedException(nameof(Window));

    public void Show(bool visible) => NhalException.Check(_t->Show(Id, visible ? (byte)1 : (byte)0));
    public void SetTitle(string title)
    {
        fixed (byte* t = Encoding.UTF8.GetBytes(title + "\0")) NhalException.Check(_t->SetTitle(Id, t));
    }
    public void SetSize(uint width, uint height) => NhalException.Check(_t->SetSize(Id, width, height));
    public WindowSize Size
    {
        get
        {
            N.WindowSizeRaw s;
            NhalException.Check(_t->Size(Id, &s));
            return new WindowSize(s.Width, s.Height, s.PixelWidth, s.PixelHeight, s.Scale);
        }
    }
    public bool Focused => _t->Focused(Id) != 0;
    public void TextInput(bool enabled) => NhalException.Check(_t->TextInput(Id, enabled ? (byte)1 : (byte)0));
    public void SetCursorVisible(bool visible) => NhalException.Check(_t->SetCursorVisible(Id, visible ? (byte)1 : (byte)0));

    void Control(string what)
    {
        if (_t->StructSize < (uint)Marshal.OffsetOf<N.WindowBasicV1>(nameof(N.WindowBasicV1.SetPosition)) + (uint)IntPtr.Size)
            throw new NhalException(Code.Unsupported, "window.basic", what + " fehlt in diesem Backend");
    }
    /// <summary>Zeiger fangen: unsichtbar, festgehalten, nur noch Bewegung (Dx, Dy) – für Kameras.</summary>
    public void SetRelativeMouse(bool enabled)
    {
        Control("set_relative_mouse");
        NhalException.Check(_t->SetRelativeMouse(Id, enabled ? (byte)1 : (byte)0));
    }
    /// <summary>Randloses Vollbild auf dem Bildschirm des Fensters; RESIZE folgt.</summary>
    public void SetFullscreen(bool enabled)
    {
        Control("set_fullscreen");
        NhalException.Check(_t->SetFullscreen(Id, enabled ? (byte)1 : (byte)0));
    }
    /// <summary>Gerade im Vollbild?</summary>
    public bool IsFullscreen
    {
        get
        {
            Control("fullscreen");
            return _t->Fullscreen(Id) != 0;
        }
    }
    /// <summary>Nach vorn holen, wiederherstellen, Fokus anfordern.</summary>
    public void Raise()
    {
        Control("raise");
        NhalException.Check(_t->Raise(Id));
    }
    /// <summary>Linke obere Ecke in Punkten.</summary>
    public void SetPosition(int x, int y)
    {
        Control("set_position");
        NhalException.Check(_t->SetPosition(Id, x, y));
    }
    /// <summary>Zentriert auf dem Bildschirm des Fensters.</summary>
    public void Center() => SetPosition(int.MaxValue, int.MaxValue);
    /// <summary>Lage des Textcursors in Punkten (relativ zum Fensterinhalt): Dort zeigt das System
    /// die Kandidaten der Eingabemethode (Japanisch, Chinesisch, Koreanisch).</summary>
    public void SetTextInputRect(int x, int y, uint width, uint height)
    {
        if (_t->StructSize < (uint)Marshal.OffsetOf<N.WindowBasicV1>(nameof(N.WindowBasicV1.SetTextInputRect)) + (uint)IntPtr.Size)
            throw new NhalException(Code.Unsupported, "window.basic", "set_text_input_rect fehlt in diesem Backend");
        NhalException.Check(_t->SetTextInputRect(Id, x, y, width, height));
    }
    /// <summary>Normal, maximiert oder minimiert; versteckt gilt der Wunsch ab Show(true).
    /// Maximieren braucht WindowFlags.Resizable.</summary>
    public void SetState(WindowState state)
    {
        if (!Windows.Has(_t, nameof(N.WindowBasicV1.State)))
            throw new NhalException(Code.Unsupported, "window.basic", "set_state fehlt in diesem Backend");
        NhalException.Check(_t->SetState(Id, (int)state));
    }
    /// <summary>Aktueller Zustand (Vollbild zählt nicht dazu).</summary>
    public WindowState State => Windows.Has(_t, nameof(N.WindowBasicV1.State)) ? (WindowState)_t->State(Id) : WindowState.Normal;
    /// <summary>Tastendruck durch den Weg der Plattform schicken.</summary>
    public void InjectKey(Key key, bool down, Mods mods = Mods.None) =>
        NhalException.Check(_t->InjectKey(Id, (int)key, down ? (byte)1 : (byte)0, (uint)mods));

    public void Dispose()
    {
        if (_id != 0) _t->Destroy(_id);
        _id = 0;
    }
}

/* ── input.state, input.gamepad, input.actions ────────────────────────── */

public readonly record struct TouchPoint(ulong Id, float X, float Y, float Pressure);

/// <summary>Zustand von Tastatur, Maus und Touch mit Flanken pro Frame.</summary>
public sealed unsafe class Input
{
    readonly Context _ctx;
    internal readonly N.InputStateV1* T;
    internal Input(Context ctx, N.InputStateV1* t) { _ctx = ctx; T = t; }

    public void BeginFrame() { _ctx.EnsureAlive(); T->BeginFrame(); }
    public void Feed(Event ev)
    {
        _ctx.EnsureAlive();
        var e = Windows.ToRaw(ev, out var str);
        try { T->Feed(&e); }
        finally { Marshal.FreeCoTaskMem(str); }
    }
    /// <summary>Alles los, ohne Flanken.</summary>
    public void Reset() => T->Reset();
    /// <summary>Nur Ereignisse dieses Fensters; 0 = alle.</summary>
    public void FilterWindow(uint window) => T->FilterWindow(window);
    public bool KeyDown(Key k) => T->KeyDown((int)k) != 0;
    public bool KeyPressed(Key k) => T->KeyPressed((int)k) != 0;
    public bool KeyReleased(Key k) => T->KeyReleased((int)k) != 0;
    public Mods Mods => (Mods)T->Mods();
    public bool MouseDown(MouseButton b) => T->MouseDown((int)b) != 0;
    public bool MousePressed(MouseButton b) => T->MousePressed((int)b) != 0;
    public bool MouseReleased(MouseButton b) => T->MouseReleased((int)b) != 0;
    /// <summary>clicks des letzten Drückens im Frame, sonst 0.</summary>
    public uint MouseClicks(MouseButton b) => T->MouseClicks((int)b);
    static (float, float) Pair(delegate* unmanaged[Cdecl]<float*, float*, void> f) { float a = 0, b = 0; f(&a, &b); return (a, b); }
    public (float X, float Y) MousePosition => Pair(T->MousePosition);
    /// <summary>Summe der Bewegungen im Frame.</summary>
    public (float Dx, float Dy) MouseDelta => Pair(T->MouseDelta);
    /// <summary>Summe der Raddrehung im Frame.</summary>
    public (float Dx, float Dy) Wheel => Pair(T->Wheel);
    public bool MouseInside => T->MouseInside() != 0;
    /// <summary>Text des Frames.</summary>
    public string Text => Marshal.PtrToStringUTF8((nint)T->Text()) ?? "";
    public List<TouchPoint> Touches
    {
        get
        {
            var list = new List<TouchPoint>();
            uint n = T->TouchCount();
            for (uint i = 0; i < n; ++i)
            {
                N.TouchPointRaw p;
                if (T->TouchAt(i, &p) != 0) list.Add(new TouchPoint(p.Id, p.X, p.Y, p.Pressure));
            }
            return list;
        }
    }
}

/// <summary>Knöpfe (Bits wie NHAL_GAMEPAD_*), Positionen wie beim Standard-Gamepad.</summary>
[Flags]
public enum GamepadButtons : uint
{
    None = 0, South = 1 << 0, East = 1 << 1, West = 1 << 2, North = 1 << 3, LeftShoulder = 1 << 4, RightShoulder = 1 << 5,
    Back = 1 << 6, Start = 1 << 7, LeftStick = 1 << 8, RightStick = 1 << 9, DpadUp = 1 << 10, DpadDown = 1 << 11,
    DpadLeft = 1 << 12, DpadRight = 1 << 13, Guide = 1 << 14,
}

public enum GamepadAxis { LeftX = 0, LeftY, RightX, RightY, LeftTrigger, RightTrigger }

public sealed record GamepadState(bool Connected, bool StandardMapping, GamepadButtons Buttons, float[] Axes, string Name);

/// <summary>Gamepads (bis zu 8 Plätze).</summary>
public sealed unsafe class Gamepads
{
    readonly Context _ctx;
    internal readonly N.InputGamepadV1* T;
    internal Gamepads(Context ctx, N.InputGamepadV1* t) { _ctx = ctx; T = t; }

    public void Poll() { _ctx.EnsureAlive(); T->Poll(); }
    /// <summary>null bei ungültigem Platz; sonst gefüllt, auch wenn nichts verbunden ist.</summary>
    public GamepadState? State(uint slot)
    {
        _ctx.EnsureAlive();
        N.GamepadStateRaw s;
        if (T->State(slot, &s) == 0) return null;
        var axes = new float[6];
        for (int i = 0; i < 6; ++i) axes[i] = s.Axes[i];
        s.Name[63] = 0;
        return new GamepadState(s.Connected != 0, s.StandardMapping != 0, (GamepadButtons)s.Buttons, axes,
                                Marshal.PtrToStringUTF8((nint)s.Name) ?? "");
    }
    public uint ConnectedCount => T->ConnectedCount();

    void Feedback(string what)
    {
        if (T->StructSize < (uint)Marshal.OffsetOf<N.InputGamepadV1>(nameof(N.InputGamepadV1.TriggerResistance)) + (uint)IntPtr.Size)
            throw new NhalException(Code.Unsupported, "input.gamepad", what + " fehlt in diesem Backend");
    }
    /// <summary>Was das Gerät auf dem Platz kann; None bei leerem Platz oder altem Backend.</summary>
    public GamepadFeatures Features(uint slot)
    {
        _ctx.EnsureAlive();
        if (T->StructSize < (uint)Marshal.OffsetOf<N.InputGamepadV1>(nameof(N.InputGamepadV1.TriggerResistance)) + (uint)IntPtr.Size)
            return GamepadFeatures.None;
        return (GamepadFeatures)T->Features(slot);
    }
    /// <summary>Vibration: schwerer (low) und leichter Motor (high), je 0..1, für durationMs.
    /// Ein neuer Aufruf ersetzt den alten; 0 ms oder beide 0 hält an.</summary>
    public void Rumble(uint slot, float low, float high, uint durationMs)
    {
        _ctx.EnsureAlive();
        Feedback("rumble");
        NhalException.Check(T->Rumble(slot, low, high, durationMs));
    }
    /// <summary>Widerstand im Trigger ab Stellung start (0..1) mit strength (0..1; 0 = aus). Nur DualSense.</summary>
    public void TriggerResistance(uint slot, bool right, float start, float strength)
    {
        _ctx.EnsureAlive();
        Feedback("trigger_resistance");
        NhalException.Check(T->TriggerResistance(slot, right ? (byte)1 : (byte)0, start, strength));
    }
}

/// <summary>Fähigkeiten eines Gamepads (Bits wie NHAL_GAMEPAD_FEATURE_*).</summary>
[Flags]
public enum GamepadFeatures : uint { None = 0, Rumble = 1 << 0, TriggerResistance = 1 << 1 }

/// <summary>Woran eine Aktion hängt.</summary>
public abstract record Binding
{
    public sealed record OnKey(Key Key) : Binding;
    public sealed record OnMouseButton(MouseButton Button) : Binding;
    public sealed record OnMouseWheelX : Binding;
    public sealed record OnMouseWheelY : Binding;
    public sealed record OnGamepadButton(GamepadButtons Button) : Binding;
    public sealed record OnGamepadAxis(GamepadAxis Axis) : Binding;
}

/// <summary>Aktionen statt Tasten ("jump" statt Leertaste). IDs aus Define/Find.</summary>
public sealed unsafe class Actions
{
    readonly Context _ctx;
    readonly N.InputActionsV1* _t;
    internal Actions(Context ctx, N.InputActionsV1* t) { _ctx = ctx; _t = t; }

    /// <summary>Gleicher Name → dieselbe ID.</summary>
    public int Define(string name)
    {
        _ctx.EnsureAlive();
        int id;
        fixed (byte* n = Encoding.UTF8.GetBytes(name + "\0")) id = _t->Define(n);
        return id >= 0 ? id : throw new NhalException(Code.InvalidArgument, "input.actions", "Name leer oder zu lang, oder Tabelle voll");
    }
    /// <summary>null = unbekannt.</summary>
    public int? Find(string name)
    {
        _ctx.EnsureAlive();
        int id;
        fixed (byte* n = Encoding.UTF8.GetBytes(name + "\0")) id = _t->Find(n);
        return id >= 0 ? id : null;
    }
    /// <summary>scale 0 gilt als 1; deadzone nur für Achsen (0..1).</summary>
    public void Bind(int action, Binding binding, float scale = 1, float deadzone = 0)
    {
        _ctx.EnsureAlive();
        var (kind, code) = binding switch
        {
            Binding.OnKey k => (1, (uint)k.Key),
            Binding.OnMouseButton m => (2, (uint)m.Button),
            Binding.OnMouseWheelX => (3, 0u),
            Binding.OnMouseWheelY => (4, 0u),
            Binding.OnGamepadButton g => (5, (uint)g.Button),
            Binding.OnGamepadAxis a => (6, (uint)a.Axis),
            _ => throw new ArgumentException("unbekannte Bindung", nameof(binding)),
        };
        var b = new N.ActionBinding { Kind = kind, Code = code, Scale = scale, Deadzone = deadzone };
        NhalException.Check(_t->Bind(action, &b));
    }
    public void UnbindAll(int action) => _t->UnbindAll(action);
    public void Clear() => _t->Clear();
    /// <summary>move_x, move_y, look_x, look_y, jump, confirm, cancel, pause … (ersetzt alle Aktionen).</summary>
    public void LoadDefault() { _ctx.EnsureAlive(); NhalException.Check(_t->LoadDefault()); }
    /// <summary>Pro Frame nach Input; ohne Gamepad null.</summary>
    public void Update(Input input, Gamepads? gamepads = null, uint slot = 0) =>
        _t->Update(input.T, gamepads is null ? null : gamepads.T, slot);
    public float Value(int action) => _t->Value(action);
    public bool Down(int action) => _t->Down(action) != 0;
    public bool Pressed(int action) => _t->Pressed(action) != 0;
    public bool Released(int action) => _t->Released(action) != 0;
    public uint Count => _t->Count();
    public string? Name(int action) => Marshal.PtrToStringUTF8((nint)_t->Name(action));
}

/* ── audio.output, audio.mixer ────────────────────────────────────────── */

public readonly record struct AudioFormat(uint SampleRate, uint Channels, uint FramesPerBuffer);
public enum AudioState { Stopped = 0, Running, Suspended }

/// <summary>Render-Funktion: verschränkte Samples füllen, Kanalzahl; läuft auf dem Audio-Thread.</summary>
public delegate void AudioRender(Span<float> samples, uint channels);

/// <summary>Audioausgabe aus audio.output.</summary>
public sealed unsafe class AudioOutputs
{
    readonly Context _ctx;
    readonly N.AudioOutputV1* _t;
    internal AudioOutputs(Context ctx, N.AudioOutputV1* t) { _ctx = ctx; _t = t; }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(System.Runtime.CompilerServices.CallConvCdecl) })]
    static void Render(nint user, float* samples, uint frames, uint channels)
    {
        var span = new Span<float>(samples, (int)(frames * channels));
        // Eine Ausnahme darf nicht über die C-Grenze laufen: dann Stille.
        try { ((AudioRender)GCHandle.FromIntPtr(user).Target!)(span, channels); }
        catch { span.Clear(); }
    }

    /// <summary>Standardgerät öffnen (0 = Wert des Geräts); Unavailable = kein Gerät.</summary>
    public (AudioOutputStream Stream, AudioFormat Format) Open(AudioRender render, uint sampleRate = 0, uint channels = 0, uint framesPerBuffer = 0)
    {
        _ctx.EnsureAlive();
        var h = GCHandle.Alloc(render);
        var cfg = new N.AudioConfig { SampleRate = sampleRate, Channels = channels, FramesPerBuffer = framesPerBuffer, Render = &Render, User = GCHandle.ToIntPtr(h) };
        nint s = 0;
        N.AudioFormatRaw f;
        var st = _t->Open(&cfg, &s, &f);
        if (st.Code != 0) { h.Free(); NhalException.Check(st); }
        return (new AudioOutputStream(_t, s, h), new AudioFormat(f.SampleRate, f.Channels, f.FramesPerBuffer));
    }
}

/// <summary>Offener Ausgabestrom; Dispose schließt ihn und gibt danach die Render-Funktion frei.</summary>
public sealed unsafe class AudioOutputStream : IDisposable
{
    readonly N.AudioOutputV1* _t;
    nint _s;
    GCHandle _render;
    internal AudioOutputStream(N.AudioOutputV1* t, nint s, GCHandle render) { _t = t; _s = s; _render = render; }

    nint Handle => _s != 0 ? _s : throw new ObjectDisposedException(nameof(AudioOutputStream));
    public void Start() => NhalException.Check(_t->Start(Handle));
    public void Stop() => NhalException.Check(_t->Stop(Handle));
    public AudioState State => (AudioState)_t->State(Handle);
    public ulong FramesRendered => _t->FramesRendered(Handle);

    public void Dispose()
    {
        if (_s != 0) _t->Close(_s); // danach ruft niemand mehr Render
        _s = 0;
        if (_render.IsAllocated) _render.Free();
    }
}

/* ── audio.input ──────────────────────────────────────────────────────── */

/// <summary>Darf die App das Mikrofon benutzen? Pending: RequestPermission rufen und später neu fragen.</summary>
public enum MicPermission { Pending = 0, Granted, Denied }
/// <summary>Starting: das System öffnet das Gerät noch (Web). Lost: Gerät weg, Aufnahme neu öffnen.</summary>
public enum CaptureState { Stopped = 0, Starting, Running, Lost }
/// <summary>Ein Aufnahmegerät; Id geht an AudioInputs.Open.</summary>
public sealed record InputDevice(string Id, string Name, bool IsDefault);
public readonly record struct CaptureFormat(uint SampleRate, uint Channels, uint BufferFrames);

/// <summary>Mikrofonaufnahme aus audio.input.</summary>
public sealed unsafe class AudioInputs
{
    readonly Context _ctx;
    readonly N.AudioInputV1* _t;
    internal AudioInputs(Context ctx, N.AudioInputV1* t) { _ctx = ctx; _t = t; }

    public MicPermission Permission { get { _ctx.EnsureAlive(); return (MicPermission)_t->Permission(); } }

    /// <summary>Fragt den Nutzer, wenn nötig; kehrt sofort zurück, die Antwort zeigt Permission.</summary>
    public void RequestPermission() { _ctx.EnsureAlive(); NhalException.Check(_t->RequestPermission()); }

    public InputDevice[] Devices()
    {
        _ctx.EnsureAlive();
        uint n = 0;
        NhalException.Check(_t->Devices(null, 0, &n));
        var raw = new N.AudioInputDevice[n];
        fixed (N.AudioInputDevice* p = raw)
        {
            NhalException.Check(_t->Devices(p, (uint)raw.Length, &n));
            var list = new InputDevice[Math.Min(n, (uint)raw.Length)];
            for (int i = 0; i < list.Length; ++i)
                list[i] = new InputDevice(Marshal.PtrToStringUTF8((nint)p[i].Id) ?? "", Marshal.PtrToStringUTF8((nint)p[i].Name) ?? "", p[i].IsDefault != 0);
            return list;
        }
    }

    /// <summary>Gerät öffnen, ohne schon aufzunehmen (0 = 48000 Hz, Mono, eine Sekunde Puffer; device null = Standardgerät).
    /// Unavailable = kein Gerät, NotFound = unbekannte Id.</summary>
    public (Capture Capture, CaptureFormat Format) Open(uint sampleRate = 0, uint channels = 0, uint bufferFrames = 0, string? device = null)
    {
        _ctx.EnsureAlive();
        nint s = 0;
        N.AudioInputFormat f;
        fixed (byte* id = device is null ? null : Encoding.UTF8.GetBytes(device + "\0"))
        {
            var cfg = new N.AudioInputConfig { StructSize = (uint)sizeof(N.AudioInputConfig), SampleRate = sampleRate, Channels = channels, BufferFrames = bufferFrames, DeviceId = id };
            NhalException.Check(_t->Open(&cfg, &s, &f));
        }
        return (new Capture(_t, s, f.Channels), new CaptureFormat(f.SampleRate, f.Channels, f.BufferFrames));
    }
}

/// <summary>Offene Aufnahme; Dispose schließt sie.</summary>
public sealed unsafe class Capture : IDisposable
{
    readonly N.AudioInputV1* _t;
    readonly uint _channels;
    nint _s;
    internal Capture(N.AudioInputV1* t, nint s, uint channels) { _t = t; _s = s; _channels = channels; }

    nint Handle => _s != 0 ? _s : throw new ObjectDisposedException(nameof(Capture));
    /// <summary>Nimmt nur mit Erlaubnis auf: offen = Busy, abgelehnt = Unavailable.</summary>
    public void Start() => NhalException.Check(_t->Start(Handle));
    public void Stop() => NhalException.Check(_t->Stop(Handle));
    public CaptureState State => (CaptureState)_t->State(Handle);
    /// <summary>Frames, die Read sofort liefert.</summary>
    public uint Available => _t->Available(Handle);
    /// <summary>Seit Start verlorene Frames, weil zu langsam gelesen wurde.</summary>
    public ulong Dropped => _t->Dropped(Handle);

    /// <summary>Holt verschränkte Samples ab, ohne zu warten; liefert die Zahl der Frames (Samples / Kanäle).</summary>
    public int Read(Span<float> samples)
    {
        fixed (float* p = samples) return (int)_t->Read(Handle, p, (uint)samples.Length / _channels);
    }

    public void Dispose()
    {
        if (_s != 0) _t->Close(_s);
        _s = 0;
    }
}

public record struct PlayOptions(uint Bus = 0, float Volume = 1, float Pan = 0, float Pitch = 1, bool Loop = false)
{
    public PlayOptions() : this(0, 1, 0, 1, false) { }
    internal N.PlayDesc Raw => new() { Bus = Bus, Volume = Volume, Pan = Pan, Pitch = Pitch, Loop = Loop ? (byte)1 : (byte)0 };
}

public enum BusFilter { None = 0, Lowpass, Highpass }

/// <summary>Mischer aus audio.mixer.</summary>
public sealed unsafe class Mixers
{
    readonly Context _ctx;
    readonly N.AudioMixerV1* _t;
    internal Mixers(Context ctx, N.AudioMixerV1* t) { _ctx = ctx; _t = t; }

    /// <summary>maxVoices 0 = 64, buses 0 = nur Master.</summary>
    public Mixer Create(uint sampleRate, uint channels, uint maxVoices = 0, uint buses = 0)
    {
        _ctx.EnsureAlive();
        var d = new N.MixerDesc { SampleRate = sampleRate, Channels = channels, MaxVoices = maxVoices, Buses = buses };
        nint m = 0;
        NhalException.Check(_t->Create(&d, &m));
        return new Mixer(_t, m, channels);
    }
}

/// <summary>
/// Mischer: Render auf dem Audio-Thread, alles andere auf einem Steuer-Thread.
/// Sounds und Strompuffer bleiben angeheftet, bis ihre Stimme fertig ist oder
/// der Mischer freigegeben wird. Dispose erst, wenn Render nicht mehr läuft.
/// </summary>
public sealed unsafe class Mixer : IDisposable
{
    readonly N.AudioMixerV1* _t;
    nint _m;
    readonly uint _channels;
    readonly List<(uint Voice, GCHandle Pin)> _keep = new();
    readonly Dictionary<uint, (Queue<GCHandle> Bufs, uint Done)> _streams = new();
    internal Mixer(N.AudioMixerV1* t, nint m, uint channels) { _t = t; _m = m; _channels = channels; }

    nint Handle => _m != 0 ? _m : throw new ObjectDisposedException(nameof(Mixer));
    bool HasStreams => _t->StructSize >= (uint)sizeof(N.AudioMixerV1);
    void NeedStreams() { if (!HasStreams) throw new NhalException(Code.Unsupported, "audio.mixer", "stream_play fehlt in diesem Backend"); }

    void Prune()
    {
        for (int i = _keep.Count - 1; i >= 0; --i)
            if (_t->VoicePlaying(_m, _keep[i].Voice) == 0) { _keep[i].Pin.Free(); _keep.RemoveAt(i); }
        foreach (var v in _streams.Keys.ToList())
        {
            var (bufs, done) = _streams[v];
            if (_t->VoicePlaying(_m, v) == 0) { while (bufs.Count > 0) bufs.Dequeue().Free(); _streams.Remove(v); continue; }
            uint played = _t->StreamPlayed(_m, v);
            while (done < played && bufs.Count > 0) { bufs.Dequeue().Free(); ++done; }
            _streams[v] = (bufs, done);
        }
    }

    /// <summary>Spielt verschränkte Samples; das Array bleibt angeheftet, solange die Stimme spielt.</summary>
    public uint Play(float[] samples, uint channels, uint sampleRate, PlayOptions options)
    {
        Prune();
        var pin = GCHandle.Alloc(samples, GCHandleType.Pinned);
        var s = new N.AudioSound { Samples = (float*)pin.AddrOfPinnedObject(), Frames = (uint)(samples.Length / Math.Max(1u, channels)), Channels = channels, SampleRate = sampleRate };
        var d = options.Raw;
        uint v = 0;
        var st = _t->Play(Handle, &s, &d, &v);
        if (st.Code != 0) { pin.Free(); NhalException.Check(st); }
        _keep.Add((v, pin));
        return v;
    }
    public void Stop(uint voice) => NhalException.Check(_t->VoiceStop(Handle, voice));
    public void Set(uint voice, float volume, float pan, float pitch) => NhalException.Check(_t->VoiceSet(Handle, voice, volume, pan, pitch));
    public bool Playing(uint voice) => _t->VoicePlaying(Handle, voice) != 0;
    public uint VoicesActive => _t->VoicesActive(Handle);
    public void BusVolume(uint bus, float volume) => NhalException.Check(_t->BusSetVolume(Handle, bus, volume));
    /// <summary>cutoff in Hz (unter halber Rate), q > 0 (0,707 = ohne Überhöhung).</summary>
    public void BusFilter(uint bus, BusFilter filter, float cutoff, float q) => NhalException.Check(_t->BusSetFilter(Handle, bus, (int)filter, cutoff, q));
    public void BusParent(uint bus, uint parent) => NhalException.Check(_t->BusSetParent(Handle, bus, parent));
    public void BusReverb(uint bus, float room, float damping, float wet) { NeedStreams(); NhalException.Check(_t->BusSetReverb(Handle, bus, room, damping, wet)); }

    /// <summary>Audio-Thread: überschreibt out (Frames × Kanäle des Mischers).</summary>
    public void Render(Span<float> output)
    {
        fixed (float* o = output) _t->Render(Handle, o, (uint)(output.Length / (int)Math.Max(1u, _channels)));
    }

    public uint StreamPlay(uint channels, uint sampleRate, PlayOptions options)
    {
        NeedStreams();
        Prune();
        var d = options.Raw;
        uint v = 0;
        NhalException.Check(_t->StreamPlay(Handle, channels, sampleRate, &d, &v));
        _streams[v] = (new Queue<GCHandle>(), 0);
        return v;
    }
    /// <summary>Hängt einen Puffer an; er bleibt angeheftet, bis er gespielt ist. Busy = Schlange voll.</summary>
    public void StreamQueue(uint voice, float[] samples, uint channels)
    {
        NeedStreams();
        Prune();
        var pin = GCHandle.Alloc(samples, GCHandleType.Pinned);
        var st = _t->StreamQueue(Handle, voice, (float*)pin.AddrOfPinnedObject(), (uint)(samples.Length / Math.Max(1u, channels)));
        if (st.Code != 0) { pin.Free(); NhalException.Check(st); }
        if (_streams.TryGetValue(voice, out var e)) e.Bufs.Enqueue(pin); else pin.Free();
    }
    public uint StreamPlayed(uint voice) => HasStreams ? _t->StreamPlayed(Handle, voice) : 0;

    public void Dispose()
    {
        if (_m != 0) _t->Destroy(_m);
        _m = 0;
        foreach (var (_, p) in _keep) p.Free();
        _keep.Clear();
        foreach (var (q, _) in _streams.Values) while (q.Count > 0) q.Dequeue().Free();
        _streams.Clear();
    }
}

/* ── gfx.device (erste Stufe: Compute-Weg) ────────────────────────────── */

public enum ShaderLanguage { Msl = 1, Wgsl = 2, Glsl = 3, Hlsl = 4 }

public sealed record GpuInfo(string Backend, string DeviceName, ShaderLanguage ShaderLanguage, bool UnifiedMemory,
                             bool BlockingWait, ulong MaxBufferSize)
{
    public bool PersistentMapping { get; init; }
    public bool TimestampQueries { get; init; }
    public bool IndirectFirstInstance { get; init; }
    /// <summary>Nanosekunden pro Zeitstempel-Tick.</summary>
    public double TimestampPeriod { get; init; }
    public uint MaxTextureSize { get; init; }
    /// <summary>Farbziele je Pass (höchstens 8).</summary>
    public uint MaxColorTargets { get; init; }
    /// <summary>Bytes aller Farbziele je Pixel (WebGPU-Regel, Apple ab A11 64).</summary>
    public uint MaxColorBytesPerSample { get; init; }
    public uint MaxSampledTexturesPerStage { get; init; }
    public uint MaxSamplersPerStage { get; init; }
    public uint MaxStorageBuffersPerStage { get; init; }
    public uint MaxUniformBuffersPerStage { get; init; }
}

/// <summary>Quelltexte eines Shader-Moduls; das Backend nimmt seine Sprache.</summary>
public sealed record ShaderSource
{
    public string? Msl { get; init; }
    public string? Wgsl { get; init; }
    public string? Hlsl { get; init; }
    /// <summary>Vulkan-GLSL ohne #version (siehe gfx/device.h).</summary>
    public string? Glsl { get; init; }
    /// <summary>Vulkan: fertiges SPIR-V statt GLSL.</summary>
    public byte[]? Spirv { get; init; }

    /// <summary>Lädt die Ausgaben von ./nhal shader --files-out DIR: name.metal, .hlsl, .spv, .wgsl.
    /// Fehlende Dateien bleiben null (etwa WGSL bei Mesh-Shadern); ganz ohne Datei kommt FileNotFoundException.</summary>
    public static ShaderSource FromFiles(string dir, string name)
    {
        string? Text(string ext) { var p = Path.Combine(dir, $"{name}.{ext}"); return File.Exists(p) ? File.ReadAllText(p) : null; }
        var spv = Path.Combine(dir, $"{name}.spv");
        var s = new ShaderSource { Msl = Text("metal"), Wgsl = Text("wgsl"), Hlsl = Text("hlsl"), Spirv = File.Exists(spv) ? File.ReadAllBytes(spv) : null };
        if (s.Msl is null && s.Wgsl is null && s.Hlsl is null && s.Spirv is null)
            throw new FileNotFoundException($"keine Shader-Dateien {name}.* in {dir}");
        return s;
    }
}

[Flags]
public enum BufferUsage : uint
{
    None = 0, Vertex = 1 << 0, Index = 1 << 1, Uniform = 1 << 2, Storage = 1 << 3, CopySrc = 1 << 4, CopyDst = 1 << 5,
    /// <summary>nur mit GpuInfo.PersistentMapping</summary>
    HostVisible = 1 << 6, Indirect = 1 << 7, QueryResolve = 1 << 8,
}

public enum BindingKind
{
    UniformBuffer = 1, StorageBuffer = 2, ReadStorageBuffer = 3, SampledTexture = 4, StorageTexture = 5, Sampler = 6,
    /// <summary>TLAS aus gfx.raytracing.</summary>
    AccelerationStructure = 7,
    DepthTexture = 8, ComparisonSampler = 9,
    /// <summary>SampledTexture als 2D-Array bzw. Cubemap.</summary>
    SampledTextureArray = 104, SampledTextureCube = 204,
}

/// <summary>GPU-Gerät (Compute-Weg). Nur aus einem Thread.</summary>
public sealed unsafe class Gpu
{
    readonly Context _ctx;
    internal readonly N.GfxDeviceV2* T;
    internal ulong LastSerial;
    internal Gpu(Context ctx, N.GfxDeviceV2* t) { _ctx = ctx; T = t; }

    /// <summary>2D-Textur ohne Mip-Stufen; sampleCount 1 oder 4 (MSAA, nur RenderTarget).</summary>
    public GpuTexture CreateTexture(uint width, uint height, Format format, TextureUsage usage, uint sampleCount = 1)
    {
        _ctx.EnsureAlive();
        var d = new N.GfxTextureDesc { Width = width, Height = height, Format = (int)format, Usage = (uint)usage, SampleCount = sampleCount, MipLevels = 1, ArrayLayers = 1 };
        nint t = 0;
        NhalException.Check(T->TextureCreate(&d, &t));
        return new GpuTexture(this, t, width, height);
    }

    /// <summary>Oberfläche für ein Fenster aus window.basic; danach Configure. Das native Objekt regelt NHAL.</summary>
    public GpuSurface CreateSurface(Window window)
    {
        _ctx.EnsureAlive();
        var r = new N.GfxWindowRef { Windows = window._t, Window = window.Id };
        var d = new N.GfxSurfaceDesc { Kind = 7 /* NHAL_GFX_SURFACE_WINDOW */, Handle = (nint)(&r) };
        nint s = 0;
        NhalException.Check(T->SurfaceCreate(&d, &s));
        return new GpuSurface(this, s);
    }

    /// <summary>linear = lineare Filterung, repeat = kacheln statt Rand halten.</summary>
    public GpuSampler CreateSampler(bool linear = false, bool repeat = false)
    {
        _ctx.EnsureAlive();
        var d = new N.GfxSamplerDesc { Filter = linear ? 1 : 0, Address = repeat ? 1 : 0 };
        nint s = 0;
        NhalException.Check(T->SamplerCreate(&d, &s));
        return new GpuSampler(this, s);
    }

    /// <summary>Render-Pipeline mit einem Farbziel; Slot-Bindungen gelten für Vertex- und Fragment-Shader.</summary>
    public GpuPipeline CreateRenderPipeline(GpuShader shader, RenderPipelineDesc d)
    {
        _ctx.EnsureAlive();
        var vbs = d.VertexBuffers ?? Array.Empty<VertexLayout>();
        if (vbs.Length > 4) throw new NhalException(Code.InvalidArgument, "gfx.device", "höchstens 4 Vertex-Puffer");
        var layouts = new N.GfxVertexBufferLayout[vbs.Length];
        for (int i = 0; i < vbs.Length; ++i)
        {
            var at = vbs[i].Attributes;
            if (at.Length > 8) throw new NhalException(Code.InvalidArgument, "gfx.device", "höchstens 8 Attribute je Vertex-Puffer");
            var l = new N.GfxVertexBufferLayout { Stride = vbs[i].Stride, PerInstance = vbs[i].PerInstance ? (byte)1 : (byte)0, AttributeCount = (uint)at.Length };
            var span = new Span<N.GfxVertexAttribute>(&l.A0, 8);
            for (int k = 0; k < at.Length; ++k) span[k] = new N.GfxVertexAttribute { Format = (int)at[k].Format, Offset = at[k].Offset, Location = at[k].Location };
            layouts[i] = l;
        }
        var gl = Groups3(d.Groups);
        var bs = d.Bindings ?? Array.Empty<(uint, BindingKind)>();
        var b = new N.GfxBindingDesc[bs.Length];
        for (int i = 0; i < b.Length; ++i) b[i] = Bind(bs[i].Item1, bs[i].Item2, 3);
        nint pl = 0;
        fixed (byte* ve = Encoding.UTF8.GetBytes(d.VertexEntry + "\0")) fixed (byte* fe = Encoding.UTF8.GetBytes(d.FragmentEntry + "\0"))
        fixed (N.GfxVertexBufferLayout* lp = layouts) fixed (N.GfxBindingDesc* bp = b)
        {
            var r = new N.GfxRenderPipelineDesc
            {
                Shader = shader.Raw, VertexEntry = ve, FragmentEntry = fe,
                VertexBufferCount = (uint)layouts.Length, VertexBuffers = lp, BindingCount = (uint)b.Length, Bindings = bp,
                ConstantsSize = d.ConstantsSize, ColorCount = (uint)Math.Max(1, d.Colors?.Length ?? 0),
                Group0 = gl[0]?.Raw ?? 0, Group1 = gl[1]?.Raw ?? 0, Group2 = gl[2]?.Raw ?? 0,
                Color0 = new N.GfxColorTarget { Format = (int)d.ColorFormat, Blend = (int)d.Blend },
                DepthCompare = (int)d.DepthCompare, FrontFace = d.FrontFaceCw ? 1 : 0,
                StencilTest = d.Stencil is null ? (byte)0 : (byte)1,
                StencilFront = Face(d.Stencil?.Front), StencilBack = Face(d.Stencil?.Back),
                StencilReadMask = d.Stencil?.ReadMask ?? 0, StencilWriteMask = d.Stencil?.WriteMask ?? 0,
                DepthBias = d.DepthBias, DepthBiasSlope = d.DepthBiasSlope, DepthBiasClamp = d.DepthBiasClamp,
                DepthFormat = d.DepthFormat is { } df ? (int)df : 0,
                DepthTest = d.DepthFormat is null ? (byte)0 : (byte)1,
                DepthWrite = d.DepthFormat is not null && d.DepthWrite ? (byte)1 : (byte)0,
                Topology = (int)d.Topology, Cull = (int)d.Cull, SampleCount = d.SampleCount,
            };
            if (d.Colors is { Length: > 8 }) throw new NhalException(Code.InvalidArgument, "gfx.device", "höchstens 8 Farbziele");
            if (d.Colors is not null)
            {
                var cs = new Span<N.GfxColorTarget>(&r.Color0, 8);
                for (int i = 0; i < d.Colors.Length; ++i) cs[i] = new N.GfxColorTarget { Format = (int)d.Colors[i].Format, Blend = (int)d.Colors[i].Blend, WriteMask = d.Colors[i].WriteMask };
            }
            NhalException.Check(T->RenderPipelineCreate(&r, &pl));
        }
        return new GpuPipeline(this, pl, gl);
    }

    static N.GfxStencilFace Face(StencilFace? f) => f is { } x
        ? new N.GfxStencilFace { Compare = (int)x.Compare, FailOp = (int)x.FailOp, DepthFailOp = (int)x.DepthFailOp, PassOp = (int)x.PassOp }
        : default;

    /// <summary>Heap aus gfx.allocator; blockSize 0 = 4 MiB, maxBlocks 0 = unbegrenzt. null ohne das Feature.</summary>
    public GpuHeap? CreateHeap(BufferUsage usage, ulong blockSize = 0, uint maxBlocks = 0)
    {
        _ctx.EnsureAlive();
        var t = (N.GfxAllocatorV1*)_ctx.Table("gfx.allocator", 1);
        if (t == null) return null;
        var d = new N.GfxHeapDesc { BlockSize = blockSize, Usage = (uint)usage, MaxBlocks = maxBlocks };
        nint h = 0;
        NhalException.Check(t->HeapCreate(T, &d, &h));
        return new GpuHeap(this, t, h);
    }

    /// <summary>Ring aus gfx.allocator; size Vielfaches von 256. null ohne das Feature.</summary>
    public GpuRing? CreateRing(ulong size, BufferUsage usage)
    {
        _ctx.EnsureAlive();
        var t = (N.GfxAllocatorV1*)_ctx.Table("gfx.allocator", 1);
        if (t == null) return null;
        var d = new N.GfxRingDesc { Size = size, Usage = (uint)usage };
        nint r = 0;
        NhalException.Check(t->RingCreate(T, &d, &r));
        return new GpuRing(this, t, r);
    }

    /// <summary>gfx.mesh_shader, falls aktiv (die GPU muss Mesh-Shader können).</summary>
    public GpuMesh? Mesh
    {
        get
        {
            _ctx.EnsureAlive();
            var t = (N.GfxMeshShaderV1*)_ctx.Table("gfx.mesh_shader", 1);
            return t == null ? null : new GpuMesh(this, t);
        }
    }

    /// <summary>gfx.buffer_address, falls aktiv (Metal ab macOS 13, Vulkan mit bufferDeviceAddress).</summary>
    public GpuAddress? Address
    {
        get
        {
            _ctx.EnsureAlive();
            var t = (N.GfxBufferAddressV1*)_ctx.Table("gfx.buffer_address", 1);
            return t == null ? null : new GpuAddress(t);
        }
    }

    /// <summary>true, wenn gfx.atomics64 aktiv ist (64-Bit-Min/Max in Shadern; Metal ab Apple8, Vulkan, D3D12 ab SM 6.6).</summary>
    public bool Atomics64
    {
        get
        {
            _ctx.EnsureAlive();
            return _ctx.Table("gfx.atomics64", 1) != 0;
        }
    }

    /// <summary>gfx.raytracing, falls aktiv (die GPU muss Raytracing können).</summary>
    public GpuRaytracing? Raytracing
    {
        get
        {
            _ctx.EnsureAlive();
            var t = (N.GfxRaytracingV1*)_ctx.Table("gfx.raytracing", 1);
            return t == null ? null : new GpuRaytracing(this, t);
        }
    }

    internal static N.GfxColorTarget Target(ColorTarget c) => new() { Format = (int)c.Format, Blend = (int)c.Blend, WriteMask = c.WriteMask };

    /// <summary>gfx2d.batch für dieses Gerät (muss bereit sein); null, wenn das Feature nicht aktiv ist.</summary>
    public Batch2d? CreateBatch2d(Format colorFormat = Format.Rgba8Unorm, uint sampleCount = 1, bool linear = false,
                                  uint maxVertices = 0, uint maxIndices = 0)
    {
        _ctx.EnsureAlive();
        var t = (N.Gfx2dBatchV1*)_ctx.Table("gfx2d.batch", 1);
        if (t == null) return null;
        var d = new N.Gfx2dDesc { ColorFormat = (int)colorFormat, SampleCount = sampleCount, Filter = linear ? 1 : 0, MaxVertices = maxVertices, MaxIndices = maxIndices };
        nint b = 0;
        NhalException.Check(t->Create(T, &d, &b));
        return new Batch2d(this, t, b);
    }

    internal Context Ctx => _ctx;

    /// <summary>compute.tensor_gpu für dieses Gerät (muss bereit sein); null, wenn das Feature nicht aktiv ist.</summary>
    public GpuTensors? CreateTensors()
    {
        _ctx.EnsureAlive();
        var t = (N.TensorGpuV1*)_ctx.Table("compute.tensor_gpu", 1);
        if (t == null) return null;
        nint c = 0;
        NhalException.Check(t->Create(T, &c));
        return new GpuTensors(this, t, c);
    }

    /// <summary>Vor dem Freigeben: abgeschickte Arbeit abwarten (gleiches Verhalten auf allen Backends).</summary>
    internal void Settle()
    {
        if (LastSerial != 0 && T->Completed() < LastSerial) T->Wait(LastSerial, ulong.MaxValue);
    }

    /// <summary>Pollt, bis das Gerät bereit ist (im Web kommt es asynchron).</summary>
    public void WaitReady(TimeSpan timeout)
    {
        _ctx.EnsureAlive();
        var sw = System.Diagnostics.Stopwatch.StartNew();
        for (;;)
        {
            T->Poll();
            var s = T->Ready();
            if (s.Code != (int)Code.Busy || sw.Elapsed >= timeout) { NhalException.Check(s); return; }
            System.Threading.Thread.Sleep(1);
        }
    }

    public GpuInfo Info
    {
        get
        {
            N.GfxInfo i;
            T->Info(&i);
            i.DeviceName[127] = 0;
            return new GpuInfo(Marshal.PtrToStringUTF8((nint)i.Backend) ?? "", Marshal.PtrToStringUTF8((nint)i.DeviceName) ?? "",
                               (ShaderLanguage)i.ShaderLanguage, i.UnifiedMemory != 0, i.BlockingWait != 0, i.MaxBufferSize)
            {
                PersistentMapping = i.PersistentMapping != 0, TimestampQueries = i.TimestampQueries != 0,
                IndirectFirstInstance = i.IndirectFirstInstance != 0, TimestampPeriod = i.TimestampPeriod, MaxTextureSize = i.MaxTextureSize,
                MaxColorTargets = i.MaxColorTargets, MaxColorBytesPerSample = i.MaxColorBytesPerSample,
                MaxSampledTexturesPerStage = i.MaxSampledTexturesPerStage, MaxSamplersPerStage = i.MaxSamplersPerStage,
                MaxStorageBuffersPerStage = i.MaxStorageBuffersPerStage, MaxUniformBuffersPerStage = i.MaxUniformBuffersPerStage,
            };
        }
    }

    /// <summary>Älteste asynchrone Fehlermeldung oder null.</summary>
    public string? TakeError()
    {
        var buf = stackalloc byte[512];
        return T->TakeError(buf, 512) != 0 ? Marshal.PtrToStringUTF8((nint)buf) : null;
    }

    /// <summary>Puffer mit size Bytes (Vielfaches von 4); initial null = Nullen, sonst genau size Bytes.</summary>
    public GpuBuffer CreateBuffer(ulong size, BufferUsage usage, ReadOnlySpan<byte> initial = default)
    {
        _ctx.EnsureAlive();
        if (!initial.IsEmpty && (ulong)initial.Length != size)
            throw new NhalException(Code.InvalidArgument, "gfx.device", "initial muss genau size Bytes haben");
        var d = new N.GfxBufferDesc { Size = size, Usage = (uint)usage };
        nint b = 0;
        fixed (byte* p = initial) NhalException.Check(T->BufferCreate(&d, initial.IsEmpty ? null : p, &b));
        return new GpuBuffer(this, b, size);
    }

    public GpuBuffer CreateBuffer(ReadOnlySpan<float> data, BufferUsage usage) =>
        CreateBuffer((ulong)data.Length * 4, usage, MemoryMarshal.AsBytes(data));

    public GpuShader CreateShader(ShaderSource src)
    {
        _ctx.EnsureAlive();
        static byte[]? U(string? s) => s is null ? null : Encoding.UTF8.GetBytes(s + "\0");
        byte[]? msl = U(src.Msl), wgsl = U(src.Wgsl), hlsl = U(src.Hlsl), glsl = U(src.Glsl);
        nint sh = 0;
        fixed (byte* a = msl) fixed (byte* b = wgsl) fixed (byte* c = hlsl) fixed (byte* g = glsl) fixed (byte* sp = src.Spirv)
        {
            var d = new N.GfxShaderDesc { Msl = a, Wgsl = b, Hlsl = c, Glsl = g, Spirv = sp, SpirvSize = (nuint)(src.Spirv?.Length ?? 0) };
            NhalException.Check(T->ShaderCreate(&d, &sh));
        }
        return new GpuShader(this, sh);
    }

    /// <summary>Compute-Pipeline mit Slot-Bindungen; workgroupSize muss zum Shader passen.</summary>
    public GpuPipeline CreateComputePipeline(GpuShader shader, string entry, (uint Slot, BindingKind Kind)[] bindings,
                                             uint constantsSize, uint wx, uint wy = 1, uint wz = 1, GpuGroupLayout?[]? groups = null)
    {
        var gl = Groups3(groups);
        _ctx.EnsureAlive();
        var b = new N.GfxBindingDesc[bindings.Length];
        for (int i = 0; i < b.Length; ++i) b[i] = Bind(bindings[i].Slot, bindings[i].Kind, 1u << 2);
        nint pl = 0;
        fixed (byte* e = Encoding.UTF8.GetBytes(entry + "\0")) fixed (N.GfxBindingDesc* bp = b)
        {
            var d = new N.GfxComputePipelineDesc { Shader = shader.Raw, Entry = e, BindingCount = (uint)b.Length, Bindings = bp, ConstantsSize = constantsSize,
                                                    Group0 = gl[0]?.Raw ?? 0, Group1 = gl[1]?.Raw ?? 0, Group2 = gl[2]?.Raw ?? 0 };
            d.WorkgroupSize[0] = wx; d.WorkgroupSize[1] = wy; d.WorkgroupSize[2] = wz;
            NhalException.Check(T->ComputePipelineCreate(&d, &pl));
        }
        return new GpuPipeline(this, pl, gl);
    }

    /// <summary>Speicherformat für Bindungen der Art StorageTexture (Slot → Format).</summary>
    public Dictionary<uint, Format> StorageTextureFormats { get; } = new();

    internal N.GfxBindingDesc Bind(uint slot, BindingKind k, uint stages) => new()
    {
        Slot = slot, Kind = (int)k % 100, Stages = stages, Dimension = (int)k / 100 + ((int)k >= 100 ? 1 : 0),
        StorageFormat = k == BindingKind.StorageTexture && StorageTextureFormats.TryGetValue(slot, out var f) ? (int)f : 0,
    };

    public GpuQuerySet CreateQuerySet(QueryKind kind, uint count)
    {
        _ctx.EnsureAlive();
        var d = new N.GfxQuerySetDesc { Kind = (int)kind, Count = count };
        nint q = 0;
        NhalException.Check(T->QuerySetCreate(&d, &q));
        return new GpuQuerySet(this, q);
    }

    public GpuGroupPool CreateGroupPool(uint maxGroups)
    {
        _ctx.EnsureAlive();
        nint p = 0;
        NhalException.Check(T->GroupPoolCreate(&maxGroups, &p));
        return new GpuGroupPool(this, p);
    }

    /// <summary>Gruppe aus einem Pool; lebt bis zum nächsten Reset des Pools (kein Dispose nötig).</summary>
    public GpuGroup CreateGroup(GpuGroupPool pool, GpuGroupLayout layout, params GroupEntry[] entries) => CreateGroupRaw(layout, entries, pool);

    public GpuSampler CreateSampler(SamplerDesc d)
    {
        _ctx.EnsureAlive();
        var r = new N.GfxSamplerDesc { Filter = d.Linear ? 1 : 0, Address = d.Repeat ? 1 : 0, MipFilter = (int)d.Mip,
                                       CompareEnable = d.Compare is null ? (byte)0 : (byte)1, Compare = d.Compare is { } c ? (int)c : 0,
                                       MaxAnisotropy = d.MaxAnisotropy };
        nint s = 0;
        NhalException.Check(T->SamplerCreate(&r, &s));
        return new GpuSampler(this, s);
    }

    /// <summary>Bits für Tiefen-/Stencil-Resolve (siehe gfx/device.h); 0 = keins.</summary>
    public uint DepthResolveSupport => T->DepthResolveSupport();

    /// <summary>Was das Gerät mit dem Format kann; <c>None</c> = gar nicht.</summary>
    public FormatSupportFlags FormatSupport(Format format) => (FormatSupportFlags)T->FormatSupport((int)format);

    static GpuGroupLayout?[] Groups3(GpuGroupLayout?[]? g)
    {
        if (g is { Length: > 3 }) throw new NhalException(Code.InvalidArgument, "gfx.device", "höchstens drei Gruppen");
        var r = new GpuGroupLayout?[3];
        if (g is not null) Array.Copy(g, r, g.Length);
        return r;
    }

    /// <summary>Gruppen-Layout; stages je Bindung: 1 Vertex, 2 Fragment, 4 Compute.</summary>
    public GpuGroupLayout CreateGroupLayout(params (uint Slot, BindingKind Kind, uint Stages)[] bindings)
    {
        _ctx.EnsureAlive();
        var b = new N.GfxBindingDesc[bindings.Length];
        for (int i = 0; i < b.Length; ++i) b[i] = Bind(bindings[i].Slot, bindings[i].Kind, bindings[i].Stages);
        nint l = 0;
        fixed (N.GfxBindingDesc* bp = b)
        {
            var d = new N.GfxGroupLayoutDesc { BindingCount = (uint)b.Length, Bindings = bp };
            NhalException.Check(T->GroupLayoutCreate(&d, &l));
        }
        return new GpuGroupLayout(this, l);
    }

    /// <summary>Gruppe zu einem Layout; Einträge: Puffer, Textur oder Sampler je Slot.</summary>
    public GpuGroup CreateGroup(GpuGroupLayout layout, params GroupEntry[] entries) => CreateGroupRaw(layout, entries, null);

    GpuGroup CreateGroupRaw(GpuGroupLayout layout, GroupEntry[] entries, GpuGroupPool? pool)
    {
        _ctx.EnsureAlive();
        var e = new N.GfxGroupEntry[entries.Length];
        for (int i = 0; i < e.Length; ++i)
            e[i] = new N.GfxGroupEntry { Slot = entries[i].Slot, Buffer = entries[i].Buffer?.Raw ?? 0, Offset = entries[i].Offset, Size = entries[i].Size,
                                         Texture = entries[i].Texture?.Raw ?? 0, Sampler = entries[i].Sampler?.Raw ?? 0 };
        nint g = 0;
        fixed (N.GfxGroupEntry* ep = e)
        {
            var d = new N.GfxGroupDesc { Layout = layout.Raw, EntryCount = (uint)e.Length, Entries = ep, Pool = pool?.Raw ?? 0 };
            NhalException.Check(T->GroupCreate(&d, &g));
        }
        return new GpuGroup(this, g, layout, entries, pool);
    }

    public GpuFence CreateFence()
    {
        _ctx.EnsureAlive();
        nint f = 0;
        NhalException.Check(T->FenceCreate(&f));
        return new GpuFence(this, f);
    }

    /// <summary>Textur mit Mip-Stufen, Layern oder als Cubemap.</summary>
    public GpuTexture CreateTexture(TextureDesc d)
    {
        _ctx.EnsureAlive();
        var r = new N.GfxTextureDesc { Width = d.Width, Height = d.Height, Format = (int)d.Format, Usage = (uint)d.Usage, SampleCount = d.SampleCount,
                                       MipLevels = d.MipLevels, ArrayLayers = d.ArrayLayers, Dimension = (int)d.Dimension };
        nint t = 0;
        NhalException.Check(T->TextureCreate(&r, &t));
        return new GpuTexture(this, t, d.Width, d.Height);
    }

    /// <summary>Neue Befehlsliste.</summary>
    public GpuCommands BeginCommands()
    {
        _ctx.EnsureAlive();
        nint c = 0;
        NhalException.Check(T->CommandsBegin(&c));
        return new GpuCommands(this, c);
    }

    public ulong Completed => T->Completed();
    /// <summary>Wartet bis zu timeoutNs auf serial; false = noch nicht fertig.</summary>
    public bool Wait(ulong serial, ulong timeoutNs)
    {
        var s = T->Wait(serial, timeoutNs);
        if (s.Code == (int)Code.Busy) return false;
        NhalException.Check(s);
        return true;
    }
}

/// <summary>GPU-Puffer; Dispose wartet die abgeschickte Arbeit ab.</summary>
public sealed unsafe class GpuBuffer : IDisposable
{
    readonly Gpu _gpu;
    nint _b;
    internal bool Owned = true; // false = Block eines Heaps oder Rings
    public ulong Size { get; }
    internal GpuBuffer(Gpu gpu, nint b, ulong size) { _gpu = gpu; _b = b; Size = size; }
    internal nint Raw => _b != 0 ? _b : throw new ObjectDisposedException(nameof(GpuBuffer));

    /// <summary>Wirkt vor allen danach abgeschickten Befehlslisten (Usage CopyDst).</summary>
    public void Write(ulong offset, ReadOnlySpan<byte> data)
    {
        fixed (byte* p = data) NhalException.Check(_gpu.T->BufferWrite(Raw, offset, p, (ulong)data.Length));
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(System.Runtime.CompilerServices.CallConvCdecl) })]
    static void ReadDone(nint user, N.Status s)
    {
        var st = (int*)user;
        st[0] = 1;
        st[1] = s.Code;
    }

    /// <summary>Liest nach aller bisher abgeschickten Arbeit (Usage CopySrc); blockiert bis dahin.</summary>
    public byte[] Read(ulong offset, ulong size)
    {
        var outBuf = new byte[size];
        int* st = stackalloc int[2];
        st[0] = 0;
        st[1] = 0;
        fixed (byte* o = outBuf)
        {
            NhalException.Check(_gpu.T->BufferRead(Raw, offset, size, o, &ReadDone, (nint)st));
            while (st[0] == 0) // die Meldung kommt aus poll()
            {
                _gpu.T->Poll();
                if (st[0] == 0) System.Threading.Thread.Sleep(0);
            }
        }
        if (st[1] != 0) throw new NhalException((Code)st[1], "gfx.device", "buffer_read fehlgeschlagen");
        return outBuf;
    }

    public float[] ReadFloats() => MemoryMarshal.Cast<byte, float>(Read(0, Size)).ToArray();

    byte* Mapped()
    {
        var p = (byte*)_gpu.T->BufferMapped(Raw);
        if (p == null) throw new NhalException(Code.Unsupported, "gfx.device", "Mapping (Usage HostVisible) fehlt");
        return p;
    }
    /// <summary>Schreibt direkt in einen HostVisible-Puffer; liest die GPU gerade daraus, vorher auf ihre Seriennummer warten.</summary>
    public void WriteMapped(ulong offset, ReadOnlySpan<byte> data)
    {
        var p = Mapped();
        if (offset > Size || (ulong)data.Length > Size - offset) throw new NhalException(Code.InvalidArgument, "gfx.device", "außerhalb des Puffers");
        data.CopyTo(new Span<byte>(p + offset, data.Length));
    }
    /// <summary>Liest direkt aus einem HostVisible-Puffer (nach Abschluss der schreibenden Arbeit).</summary>
    public byte[] ReadMapped(ulong offset, int length)
    {
        var p = Mapped();
        if (length < 0 || offset > Size || (ulong)length > Size - offset) throw new NhalException(Code.InvalidArgument, "gfx.device", "außerhalb des Puffers");
        return new ReadOnlySpan<byte>(p + offset, length).ToArray();
    }

    public void Dispose()
    {
        if (_b == 0) return;
        if (Owned) { _gpu.Settle(); _gpu.T->BufferDestroy(_b); }
        _b = 0;
    }
}

public sealed unsafe class GpuShader : IDisposable
{
    readonly Gpu _gpu;
    nint _s;
    internal GpuShader(Gpu gpu, nint s) { _gpu = gpu; _s = s; }
    internal nint Raw => _s != 0 ? _s : throw new ObjectDisposedException(nameof(GpuShader));
    public void Dispose() { if (_s == 0) return; _gpu.Settle(); _gpu.T->ShaderDestroy(_s); _s = 0; }
}

public sealed unsafe class GpuPipeline : IDisposable
{
    readonly Gpu _gpu;
    nint _p;
    readonly GpuGroupLayout?[]? _layouts; // hält die Layouts am Leben
    internal GpuPipeline(Gpu gpu, nint p, GpuGroupLayout?[]? layouts = null)
    {
        _gpu = gpu; _p = p; _layouts = layouts;
        if (layouts is not null) foreach (var l in layouts) l?.AddRef();
    }
    internal nint Raw => _p != 0 ? _p : throw new ObjectDisposedException(nameof(GpuPipeline));
    public void Dispose()
    {
        if (_p == 0) return;
        _gpu.Settle();
        _gpu.T->PipelineDestroy(_p);
        _p = 0;
        if (_layouts is not null) foreach (var l in _layouts) l?.Release();
    }
}

/// <summary>Befehlsliste; Submit schickt ab. Dispose ohne Submit schickt sie trotzdem ab (NHAL kann keine verwerfen).</summary>
public sealed unsafe class GpuCommands : IDisposable
{
    readonly Gpu _gpu;
    nint _c;
    internal GpuCommands(Gpu gpu, nint c) { _gpu = gpu; _c = c; }
    internal nint Raw => _c != 0 ? _c : throw new ObjectDisposedException(nameof(GpuCommands));

    /// <summary>Compute-Pass; höchstens einer gleichzeitig.</summary>
    public GpuComputePass BeginComputePass()
    {
        var p = _gpu.T->ComputePassBegin(Raw, null);
        if (p == 0) throw new NhalException(Code.InvalidArgument, "gfx.device", "compute_pass_begin fehlgeschlagen (Grund kommt beim Submit)");
        return new GpuComputePass(_gpu, p);
    }
    /// <summary>Render-Pass mit einem Farbziel; clear null = Inhalt behalten. resolve: bei MSAA das Ziel des Auflösens.</summary>
    /// <summary>depth: Tiefentextur; clearDepth null = Inhalt behalten.</summary>
    public GpuRenderPass BeginRenderPass(GpuTexture target, (float R, float G, float B, float A)? clear, GpuTexture? resolve = null,
                                         GpuTexture? depth = null, float? clearDepth = 1)
    {
        var d = new N.GfxRenderPassDesc { ColorCount = 1, ClearDepth = clearDepth ?? 1 };
        if (depth is not null) { d.Depth = depth.Raw; d.DepthLoad = clearDepth is null ? 1 : 0; }
        d.Color0.Texture = target.Raw;
        d.Color0.Resolve = resolve?.Raw ?? 0;
        d.Color0.Load = clear is null ? 1 : 0;
        d.Color0.Store = resolve is null ? 0 : 1;
        if (clear is { } c) { d.Color0.ClearColor[0] = c.R; d.Color0.ClearColor[1] = c.G; d.Color0.ClearColor[2] = c.B; d.Color0.ClearColor[3] = c.A; }
        var p = _gpu.T->RenderPassBegin(Raw, &d);
        if (p == 0) throw new NhalException(Code.InvalidArgument, "gfx.device", "render_pass_begin fehlgeschlagen (Grund kommt beim Submit)");
        return new GpuRenderPass(_gpu, p);
    }

    /// <summary>Schreibt count ulong-Werte ab first nach dst (Usage QueryResolve, Offset Vielfaches von 256).</summary>
    public void ResolveQueries(GpuQuerySet set, uint first, uint count, GpuBuffer dst, ulong dstOffset) =>
        _gpu.T->CommandsResolveQueries(Raw, set.Raw, first, count, dst.Raw, dstOffset);

    /// <summary>Compute-Pass mit Zeitstempeln und/oder manuellen Barrieren.</summary>
    public GpuComputePass BeginComputePass((GpuQuerySet Set, uint Begin, uint End)? timestamps, bool manualBarriers = false)
    {
        var d = new N.GfxComputePassDesc { TsSet = timestamps?.Set.Raw ?? 0, TsBegin = timestamps?.Begin ?? 0, TsEnd = timestamps?.End ?? 0,
                                           ManualBarriers = manualBarriers ? (byte)1 : (byte)0 };
        var p = _gpu.T->ComputePassBegin(Raw, &d);
        if (p == 0) throw new NhalException(Code.InvalidArgument, "gfx.device", "compute_pass_begin fehlgeschlagen (Grund kommt beim Submit)");
        return new GpuComputePass(_gpu, p);
    }

    /// <summary>Voller Render-Pass (MRT, Tiefe/Stencil, Occlusion, Zeitstempel).</summary>
    public GpuRenderPass BeginRenderPass(RenderPassDesc d)
    {
        if (d.Colors.Length > 8) throw new NhalException(Code.InvalidArgument, "gfx.device", "höchstens 8 Farbziele");
        var r = new N.GfxRenderPassDesc { ColorCount = (uint)d.Colors.Length, ClearDepth = 1 };
        var cs = new Span<N.GfxColorAttachment>(&r.Color0, 8);
        for (int i = 0; i < d.Colors.Length; ++i)
        {
            var c = d.Colors[i];
            cs[i].Texture = c.Texture.Raw;
            cs[i].Resolve = c.Resolve?.Raw ?? 0;
            cs[i].Load = c.Clear is null ? 1 : 0;
            cs[i].Store = c.Store ? 0 : 1;
            if (c.Clear is { } k) { cs[i].ClearColor[0] = k.R; cs[i].ClearColor[1] = k.G; cs[i].ClearColor[2] = k.B; cs[i].ClearColor[3] = k.A; }
        }
        if (d.Depth is { } z)
        {
            r.Depth = z.Texture.Raw;
            r.DepthLoad = z.Clear is null ? 1 : 0;
            r.DepthStore = z.Store ? 0 : 1;
            r.ClearDepth = z.Clear ?? 1;
            r.StencilLoad = z.ClearStencil is null ? 1 : 0;
            r.StencilStore = z.Store ? 0 : 1;
            r.ClearStencil = z.ClearStencil ?? 0;
            r.DepthResolve = z.Resolve?.Raw ?? 0;
            r.DepthResolveMode = (int)z.DepthResolveMode;
            r.StencilResolveMode = (int)z.StencilResolveMode;
        }
        r.Occlusion = d.Occlusion?.Raw ?? 0;
        if (d.Timestamps is { } t) { r.TsSet = t.Set.Raw; r.TsBegin = t.Begin; r.TsEnd = t.End; }
        var p = _gpu.T->RenderPassBegin(Raw, &r);
        if (p == 0) throw new NhalException(Code.InvalidArgument, "gfx.device", "render_pass_begin fehlgeschlagen (Grund kommt beim Submit)");
        return new GpuRenderPass(_gpu, p);
    }

    /// <summary>Signalisiert die Fence, wenn diese Liste fertig ist (höchstens 8 je Liste).</summary>
    public void SignalFence(GpuFence f) => _gpu.T->CommandsSignalFence(Raw, f.Raw);
    /// <summary>Füllt Stufe 1.. aller Layer aus Stufe 0; Farbtextur mit Sampled | RenderTarget, keine View.</summary>
    public void GenerateMipmaps(GpuTexture t) => _gpu.T->CommandsGenerateMipmaps(Raw, t.Raw);

    /// <summary>Kopiert die ganze Textur (Usage CopySrc) in einen Puffer; bytesPerRow Vielfaches von 256.</summary>
    public void CopyTextureToBuffer(GpuTexture src, GpuBuffer dst, ulong dstOffset, uint bytesPerRow) =>
        _gpu.T->CommandsCopyTextureToBuffer(Raw, src.Raw, dst.Raw, dstOffset, bytesPerRow);

    public void CopyBuffer(GpuBuffer src, ulong srcOffset, GpuBuffer dst, ulong dstOffset, ulong size) =>
        _gpu.T->CommandsCopyBuffer(Raw, src.Raw, srcOffset, dst.Raw, dstOffset, size);

    /// <summary>Schickt ab; liefert die Seriennummer.</summary>
    public ulong Submit()
    {
        var c = Raw;
        _c = 0;
        ulong serial = 0;
        NhalException.Check(_gpu.T->CommandsSubmit(c, &serial));
        _gpu.LastSerial = serial;
        return serial;
    }

    public void Dispose()
    {
        if (_c == 0) return;
        ulong serial = 0;
        _gpu.T->CommandsSubmit(_c, &serial);
        if (serial != 0) _gpu.LastSerial = serial;
        _c = 0;
    }
}

/// <summary>Offener Compute-Pass; Dispose beendet ihn.</summary>
public sealed unsafe class GpuComputePass : IDisposable
{
    readonly Gpu _gpu;
    nint _p;
    internal GpuComputePass(Gpu gpu, nint p) { _gpu = gpu; _p = p; }
    internal nint Raw => _p != 0 ? _p : throw new ObjectDisposedException(nameof(GpuComputePass));
    public void SetPipeline(GpuPipeline p) => _gpu.T->PassSetPipeline(Raw, p.Raw);
    /// <summary>size 0 = bis zum Ende des Puffers.</summary>
    public void SetBuffer(uint slot, GpuBuffer b, ulong offset = 0, ulong size = 0) => _gpu.T->PassSetBuffer(Raw, slot, b.Raw, offset, size);
    /// <summary>Push-Konstanten (Vielfaches von 4 Bytes, höchstens 128).</summary>
    public void SetConstants(ReadOnlySpan<byte> data)
    {
        fixed (byte* d = data) _gpu.T->PassSetConstants(Raw, d, (uint)data.Length);
    }
    public void Dispatch(uint x, uint y = 1, uint z = 1) => _gpu.T->PassDispatch(Raw, x, y, z);
    /// <summary>Gruppe 0–2; bleibt über Pipeline-Wechsel gesetzt.</summary>
    public void SetGroup(uint index, GpuGroup g) => _gpu.T->PassSetGroup(Raw, index, g.Raw);
    /// <summary>Argumente {x, y, z} als uint ab offset (Usage Indirect).</summary>
    public void DispatchIndirect(GpuBuffer args, ulong offset = 0) => _gpu.T->PassDispatchIndirect(Raw, args.Raw, offset);
    /// <summary>Nur mit manualBarriers: Schreibzugriffe davor sind danach sichtbar.</summary>
    public void Barrier() => _gpu.T->PassBarrier(Raw);
    public void Dispose() { if (_p != 0) _gpu.T->PassEnd(_p); _p = 0; }
}

/* ── compute.tensor_gpu ───────────────────────────────────────────────── */

/// <summary>Tensor-Rechnen auf der GPU; Rechenarten werden in eine Befehlsliste aufgezeichnet.
/// Ziel und Quelle müssen verschiedene Tensoren sein.</summary>
public sealed unsafe class GpuTensors : IDisposable
{
    readonly Gpu _gpu;
    internal readonly N.TensorGpuV1* T;
    nint _c;
    internal GpuTensors(Gpu gpu, N.TensorGpuV1* t, nint c) { _gpu = gpu; T = t; _c = c; }
    nint Raw => _c != 0 ? _c : throw new ObjectDisposedException(nameof(GpuTensors));

    void Has(int offset)
    {
        if (T->StructSize < offset + sizeof(nint))
            throw new NhalException(Code.Unsupported, "compute.tensor_gpu", "Diese NHAL-Bibliothek kennt die Rechenart nicht");
    }
    static int Off(string field) => (int)Marshal.OffsetOf<N.TensorGpuV1>(field);

    /// <summary>Tensor mit Form shape (Rang 1–4); init leer = Nullen, sonst genau so viele Werte.</summary>
    public GpuTensor CreateTensor(uint[] shape, ReadOnlySpan<float> init = default)
    {
        ulong count = 1;
        foreach (var d in shape) count *= d;
        if (shape.Length is < 1 or > 4 || (!init.IsEmpty && (ulong)init.Length != count))
            throw new NhalException(Code.InvalidArgument, "compute.tensor_gpu", "Rang 1–4 und init mit genau so vielen Werten wie die Form");
        var s = stackalloc uint[4];
        for (int i = 0; i < 4; ++i) s[i] = i < shape.Length ? shape[i] : 0;
        nint t = 0;
        fixed (float* p = init) NhalException.Check(T->TensorCreate(Raw, (uint)shape.Length, s, init.IsEmpty ? null : p, &t));
        return new GpuTensor(_gpu, this, t, (uint[])shape.Clone());
    }

    public void Matmul(GpuCommands c, GpuTensor a, GpuTensor b, GpuTensor o, bool transposeA = false, bool transposeB = false) =>
        NhalException.Check(T->Matmul(Raw, c.Raw, a.Raw, b.Raw, o.Raw, (transposeA ? 1u : 0) | (transposeB ? 2u : 0)));
    public void Add(GpuCommands c, GpuTensor a, GpuTensor b, GpuTensor o) => NhalException.Check(T->Add(Raw, c.Raw, a.Raw, b.Raw, o.Raw));
    public void Mul(GpuCommands c, GpuTensor a, GpuTensor b, GpuTensor o) => NhalException.Check(T->Mul(Raw, c.Raw, a.Raw, b.Raw, o.Raw));
    public void Sub(GpuCommands c, GpuTensor a, GpuTensor b, GpuTensor o) { Has(Off("Sub")); NhalException.Check(T->Sub(Raw, c.Raw, a.Raw, b.Raw, o.Raw)); }
    public void Div(GpuCommands c, GpuTensor a, GpuTensor b, GpuTensor o) { Has(Off("Div")); NhalException.Check(T->Div(Raw, c.Raw, a.Raw, b.Raw, o.Raw)); }
    public void Scale(GpuCommands c, GpuTensor a, float factor, GpuTensor o) => NhalException.Check(T->Scale(Raw, c.Raw, a.Raw, factor, o.Raw));
    public void Relu(GpuCommands c, GpuTensor a, GpuTensor o) => NhalException.Check(T->Relu(Raw, c.Raw, a.Raw, o.Raw));
    /// <summary>Über die letzte Achse.</summary>
    public void Softmax(GpuCommands c, GpuTensor a, GpuTensor o) => NhalException.Check(T->Softmax(Raw, c.Raw, a.Raw, o.Raw));
    public void SumLast(GpuCommands c, GpuTensor a, GpuTensor o) => NhalException.Check(T->SumLast(Raw, c.Raw, a.Raw, o.Raw));
    public void Sigmoid(GpuCommands c, GpuTensor a, GpuTensor o) { Has(Off("Sigmoid")); NhalException.Check(T->Sigmoid(Raw, c.Raw, a.Raw, o.Raw)); }
    public void Tanh(GpuCommands c, GpuTensor a, GpuTensor o) { Has(Off("Tanh")); NhalException.Check(T->Tanh(Raw, c.Raw, a.Raw, o.Raw)); }
    public void Gelu(GpuCommands c, GpuTensor a, GpuTensor o) { Has(Off("Gelu")); NhalException.Check(T->Gelu(Raw, c.Raw, a.Raw, o.Raw)); }
    /// <summary>Über die letzte Achse, ohne Gewichte.</summary>
    public void LayerNorm(GpuCommands c, GpuTensor a, float eps, GpuTensor o) { Has(Off("LayerNorm")); NhalException.Check(T->LayerNorm(Raw, c.Raw, a.Raw, eps, o.Raw)); }
    public void MaxLast(GpuCommands c, GpuTensor a, GpuTensor o) { Has(Off("MaxLast")); NhalException.Check(T->MaxLast(Raw, c.Raw, a.Raw, o.Raw)); }
    /// <summary>Tauscht die letzten beiden Achsen.</summary>
    public void Transpose(GpuCommands c, GpuTensor a, GpuTensor o) { Has(Off("Transpose")); NhalException.Check(T->Transpose(Raw, c.Raw, a.Raw, o.Raw)); }

    public void Dispose()
    {
        if (_c == 0) return;
        _gpu.Settle();
        T->Destroy(_c);
        _c = 0;
    }
}

/// <summary>float32-Tensor im GPU-Speicher; Dispose wartet die abgeschickte Arbeit ab.</summary>
public sealed unsafe class GpuTensor : IDisposable
{
    readonly Gpu _gpu;
    readonly GpuTensors _owner;
    nint _t;
    public uint[] Shape { get; }
    internal GpuTensor(Gpu gpu, GpuTensors owner, nint t, uint[] shape) { _gpu = gpu; _owner = owner; _t = t; Shape = shape; }
    internal nint Raw => _t != 0 ? _t : throw new ObjectDisposedException(nameof(GpuTensor));

    public int Length => (int)_owner.T->ElementCount(Raw);

    /// <summary>Genau Length Werte; wirkt vor allen danach abgeschickten Befehlslisten.</summary>
    public void Upload(ReadOnlySpan<float> data)
    {
        if (data.Length != Length) throw new NhalException(Code.InvalidArgument, "compute.tensor_gpu", "Upload braucht genau so viele Werte wie der Tensor");
        fixed (float* p = data) NhalException.Check(_owner.T->Upload(Raw, p));
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(System.Runtime.CompilerServices.CallConvCdecl) })]
    static void Done(nint user, N.Status s) { var st = (int*)user; st[0] = 1; st[1] = s.Code; }

    /// <summary>Liest nach der bisher abgeschickten Arbeit; blockiert bis dahin.</summary>
    public float[] Download()
    {
        var o = new float[Length];
        int* st = stackalloc int[2];
        st[0] = 0;
        st[1] = 0;
        fixed (float* p = o)
        {
            NhalException.Check(_owner.T->Download(Raw, p, &Done, (nint)st));
            while (st[0] == 0) { _gpu.T->Poll(); if (st[0] == 0) System.Threading.Thread.Sleep(0); }
        }
        if (st[1] != 0) throw new NhalException((Code)st[1], "compute.tensor_gpu", "Download fehlgeschlagen");
        return o;
    }

    public void Dispose()
    {
        if (_t == 0) return;
        _gpu.Settle();
        _owner.T->TensorDestroy(_t);
        _t = 0;
    }
}

/* ── gfx.device: Texturen und Render-Pass; gfx2d.batch ───────────────── */

public enum Format
{
    R8Unorm = 1, Rgba8Unorm, Rgba8Srgb, Bgra8Unorm, Bgra8Srgb, R32Float, Rg32Float, Rgba16Float, Rgba32Float,
    Depth32Float, Depth16Unorm, Depth24Stencil8,
    R16Float, Rg16Float,
    /// <summary>Nur, wo <see cref="Gpu.FormatSupport"/> es meldet (WebGPU: Adapter-Feature).</summary>
    Rgba16Unorm,
}

/// <summary>Was ein Format auf dem Gerät kann (Bits wie NHAL_GFX_FORMAT_SUPPORT_*).</summary>
[Flags]
/// <summary>Farbraum der Ausgabe (nhal_gfx_color_space).</summary>
public enum ColorSpace
{
    /// <summary>Standard: 8 Bit je Kanal, Werte 0..1.</summary>
    Srgb = 0,
    /// <summary>HDR (EDR bzw. scRGB): Rgba16Float, linear, 1.0 = SDR-Weiß, größere Werte heller.</summary>
    ExtendedLinear = 1,
}

public enum FormatSupportFlags : uint { None = 0, Sampled = 1, Filter = 2, RenderTarget = 4, Blend = 8, Storage = 16 }

[Flags]
public enum TextureUsage : uint { None = 0, Sampled = 1 << 0, Storage = 1 << 1, RenderTarget = 1 << 2, CopySrc = 1 << 3, CopyDst = 1 << 4 }

/// <summary>2D-Textur; Dispose wartet die abgeschickte Arbeit ab.</summary>
public sealed unsafe class GpuTexture : IDisposable
{
    readonly Gpu _gpu;
    nint _t;
    internal bool Owned = true; // false = Textur einer Oberfläche
    public uint Width { get; }
    public uint Height { get; }
    internal GpuTexture(Gpu gpu, nint t, uint w, uint h) { _gpu = gpu; _t = t; Width = w; Height = h; }
    internal nint Raw => _t != 0 ? _t : throw new ObjectDisposedException(nameof(GpuTexture));

    /// <summary>Ganze Textur schreiben (Usage CopyDst); data hat bytesPerRow × Height Bytes.</summary>
    public void Write(ReadOnlySpan<byte> data, uint bytesPerRow)
    {
        if ((ulong)data.Length < (ulong)bytesPerRow * Height) throw new NhalException(Code.InvalidArgument, "gfx.device", "zu wenig Daten für die Textur");
        fixed (byte* p = data) NhalException.Check(_gpu.T->TextureWrite(Raw, p, bytesPerRow));
    }

    /// <summary>RGBA8-Pixel als 0xAABBGGRR (Byte 0 = Rot).</summary>
    public void WriteRgba(ReadOnlySpan<uint> pixels) => Write(MemoryMarshal.AsBytes(pixels), Width * 4);

    /// <summary>Ganze Stufe mip eines Layers; Größe der Stufe: max(1, Width >> mip).</summary>
    public void WriteLevel(uint mip, uint layer, ReadOnlySpan<byte> data, uint bytesPerRow)
    {
        var h = Math.Max(1u, Height >> (int)Math.Min(mip, 31));
        if ((ulong)data.Length < (ulong)bytesPerRow * h) throw new NhalException(Code.InvalidArgument, "gfx.device", "zu wenig Daten für die Stufe");
        fixed (byte* p = data) NhalException.Check(_gpu.T->TextureWriteLevel(Raw, mip, layer, p, bytesPerRow));
    }

    /// <summary>Sicht auf Mip-Stufen oder Layer; vor der Textur freigeben.</summary>
    public GpuTexture CreateView(ViewDesc d)
    {
        var r = new N.GfxViewDesc { Format = d.Format is { } f ? (int)f : 0, Dimension = (int)d.Dimension, BaseMip = d.BaseMip, MipCount = d.MipCount,
                                    BaseLayer = d.BaseLayer, LayerCount = d.LayerCount };
        nint v = 0;
        NhalException.Check(_gpu.T->TextureViewCreate(Raw, &r, &v));
        var sh = (int)Math.Min(d.BaseMip, 31);
        return new GpuTexture(_gpu, v, Math.Max(1u, Width >> sh), Math.Max(1u, Height >> sh));
    }

    public void Dispose()
    {
        if (_t == 0) return;
        if (Owned) { _gpu.Settle(); _gpu.T->TextureDestroy(_t); }
        _t = 0;
    }
}

/// <summary>Offener Render-Pass; Dispose beendet ihn.</summary>
public sealed unsafe class GpuRenderPass : IDisposable
{
    readonly Gpu _gpu;
    nint _p;
    internal GpuRenderPass(Gpu gpu, nint p) { _gpu = gpu; _p = p; }
    internal nint Raw => _p != 0 ? _p : throw new ObjectDisposedException(nameof(GpuRenderPass));
    public void SetViewport(float x, float y, float w, float h) => _gpu.T->PassSetViewport(Raw, x, y, w, h);
    public void SetPipeline(GpuPipeline p) => _gpu.T->PassSetPipeline(Raw, p.Raw);
    public void SetVertexBuffer(uint index, GpuBuffer b, ulong offset = 0) => _gpu.T->PassSetVertexBuffer(Raw, index, b.Raw, offset);
    /// <summary>uint32 = 32-Bit-Indizes, sonst 16 Bit.</summary>
    public void SetIndexBuffer(GpuBuffer b, bool uint32 = false, ulong offset = 0) => _gpu.T->PassSetIndexBuffer(Raw, b.Raw, uint32 ? 1 : 0, offset);
    /// <summary>size 0 = bis zum Ende; Uniform-Offsets Vielfaches von 256.</summary>
    public void SetBuffer(uint slot, GpuBuffer b, ulong offset = 0, ulong size = 0) => _gpu.T->PassSetBuffer(Raw, slot, b.Raw, offset, size);
    public void SetTexture(uint slot, GpuTexture t) => _gpu.T->PassSetTexture(Raw, slot, t.Raw);
    public void SetSampler(uint slot, GpuSampler s) => _gpu.T->PassSetSampler(Raw, slot, s.Raw);
    public void SetStencilReference(uint reference) => _gpu.T->PassSetStencilReference(Raw, reference);
    /// <summary>Argumente {vertexCount, instanceCount, firstVertex, firstInstance} als uint ab offset (Usage Indirect).</summary>
    public void DrawIndirect(GpuBuffer args, ulong offset = 0) => _gpu.T->PassDrawIndirect(Raw, args.Raw, offset);
    /// <summary>Argumente {indexCount, instanceCount, firstIndex, baseVertex, firstInstance} ab offset.</summary>
    public void DrawIndexedIndirect(GpuBuffer args, ulong offset = 0) => _gpu.T->PassDrawIndexedIndirect(Raw, args.Raw, offset);
    /// <summary>Nur im Pass mit Occlusion-Set; nicht verschachtelt.</summary>
    public void BeginOcclusion(uint index) => _gpu.T->PassBeginOcclusion(Raw, index);
    public void EndOcclusion() => _gpu.T->PassEndOcclusion(Raw);
    /// <summary>Gruppe 0–2; bleibt über Pipeline-Wechsel gesetzt.</summary>
    public void SetGroup(uint index, GpuGroup g) => _gpu.T->PassSetGroup(Raw, index, g.Raw);
    /// <summary>Push-Konstanten (Vielfaches von 4 Bytes, höchstens 128).</summary>
    public void SetConstants(ReadOnlySpan<byte> data) { fixed (byte* d = data) _gpu.T->PassSetConstants(Raw, d, (uint)data.Length); }
    public void Draw(uint vertexCount, uint instanceCount = 1, uint firstVertex = 0, uint firstInstance = 0) =>
        _gpu.T->PassDraw(Raw, vertexCount, instanceCount, firstVertex, firstInstance);
    public void DrawIndexed(uint indexCount, uint instanceCount = 1, uint firstIndex = 0, int baseVertex = 0, uint firstInstance = 0) =>
        _gpu.T->PassDrawIndexed(Raw, indexCount, instanceCount, firstIndex, baseVertex, firstInstance);
    /// <summary>Pixel; muss im Ziel liegen.</summary>
    public void SetScissor(uint x, uint y, uint w, uint h) => _gpu.T->PassSetScissor(Raw, x, y, w, h);
    public void Dispose() { if (_p != 0) _gpu.T->PassEnd(_p); _p = 0; }
}

[StructLayout(LayoutKind.Sequential)]
public record struct Rect2d(float X, float Y, float W, float H);

[StructLayout(LayoutKind.Sequential)]
public record struct Vertex2d(float X, float Y, float U, float V, uint Color);

[StructLayout(LayoutKind.Sequential)]
public record struct Glyph(uint Codepoint, ushort X, ushort Y, ushort W, ushort H, short OffsetX, short OffsetY, ushort Advance);

/// <summary>Sprite: Zielrechteck in Pixeln, Ausschnitt Uv (null = ganze Textur), Drehung im Uhrzeigersinn
/// um Origin (0..1 relativ zum Rechteck), Farbe 0xAABBGGRR (0 = weiß).</summary>
public record struct Sprite(float X, float Y, float W, float H, Rect2d? Uv = null, float Rotation = 0, float OriginX = 0, float OriginY = 0, uint Color = 0);

/// <summary>Eigene Schrift eines Batches.</summary>
public readonly record struct FontId(int Index);

/// <summary>2D-Zeichnen über gfx.device. Benutzte Texturen müssen bis zum Abschicken leben; die Befehlsliste
/// mit dem Pass aus End muss vor dem nächsten End desselben Batches abgeschickt werden.</summary>
public sealed unsafe class Batch2d : IDisposable
{
    internal readonly Gpu _gpu;
    internal readonly N.Gfx2dBatchV1* T;
    nint _b;
    readonly List<nint> _fonts = new();
    internal Batch2d(Gpu gpu, N.Gfx2dBatchV1* t, nint b) { _gpu = gpu; T = t; _b = b; }
    internal nint Raw => _b != 0 ? _b : throw new ObjectDisposedException(nameof(Batch2d));

    internal nint Font(FontId? f) => f is { } id && id.Index >= 0 && id.Index < _fonts.Count && _fonts[id.Index] != 0 ? _fonts[id.Index] : T->FontBuiltin(Raw);
    static byte[] Utf8(string s) { var i = s.IndexOf('\0'); return Encoding.UTF8.GetBytes((i < 0 ? s : s[..i]) + "\0"); }

    public void Begin(uint width, uint height) => T->Begin(Raw, width, height);
    /// <summary>Lädt hoch und zeichnet in den Pass; false = nicht alles passte (der Rest ist gezeichnet).</summary>
    public bool End(GpuRenderPass pass)
    {
        var s = T->End(Raw, pass.Raw);
        if (s.Code == (int)Code.OutOfMemory) return false;
        NhalException.Check(s);
        return true;
    }
    /// <summary>Clip-Rechteck für alle folgenden Aufrufe; null = ganzes Bild.</summary>
    public void SetClip(Rect2d? clip)
    {
        if (clip is { } c) T->SetClip(Raw, &c); else T->SetClip(Raw, null);
    }
    public void Rect(float x, float y, float w, float h, uint color) => T->Rect(Raw, x, y, w, h, color);
    /// <summary>texture null = weiß.</summary>
    public void Sprite(GpuTexture? texture, Sprite s)
    {
        var uv = s.Uv ?? default;
        var r = new N.Gfx2dSprite { X = s.X, Y = s.Y, W = s.W, H = s.H, U = uv.X, V = uv.Y, Uw = uv.W, Vh = uv.H, Rotation = s.Rotation, OriginX = s.OriginX, OriginY = s.OriginY, Color = s.Color };
        T->Sprite(Raw, texture?.Raw ?? 0, &r);
    }
    /// <summary>Kachelkarte; tiles zeilenweise, 0xFFFF = leer.</summary>
    public void Tilemap(GpuTexture atlas, uint atlasColumns, uint atlasRows, ReadOnlySpan<ushort> tiles, uint mapWidth, uint mapHeight,
                        float x, float y, float tileWidth, float tileHeight, uint color = 0)
    {
        if ((ulong)tiles.Length < (ulong)mapWidth * mapHeight) throw new NhalException(Code.InvalidArgument, "gfx2d.batch", "tiles hat weniger Einträge als mapWidth × mapHeight");
        fixed (ushort* tp = tiles)
        {
            var m = new N.Gfx2dTilemap { Atlas = atlas.Raw, AtlasColumns = atlasColumns, AtlasRows = atlasRows, Tiles = tp, MapWidth = mapWidth, MapHeight = mapHeight, X = x, Y = y, TileWidth = tileWidth, TileHeight = tileHeight, Color = color };
            T->Tilemap(Raw, &m);
        }
    }
    /// <summary>Freie Dreiecke (z. B. aus einer Immediate-Mode-UI).</summary>
    public void Triangles(GpuTexture? texture, ReadOnlySpan<Vertex2d> vertices, ReadOnlySpan<uint> indices)
    {
        foreach (var i in indices) if (i >= (uint)vertices.Length) throw new NhalException(Code.InvalidArgument, "gfx2d.batch", "Index außerhalb der Vertices");
        fixed (Vertex2d* v = vertices) fixed (uint* ix = indices) T->Triangles(Raw, texture?.Raw ?? 0, v, (uint)vertices.Length, ix, (uint)indices.Length);
    }
    /// <summary>UTF-8-Text ab der linken oberen Ecke; font null = eingebaute 5×8-Schrift. Liefert die Breite.</summary>
    public float Text(FontId? font, float x, float y, float scale, uint color, string text)
    {
        fixed (byte* s = Utf8(text)) return T->Text(Raw, Font(font), x, y, scale, color, s);
    }
    public (float Width, float Height) Measure(FontId? font, float scale, string text)
    {
        float h = 0;
        float w;
        fixed (byte* s = Utf8(text)) w = T->Measure(Raw, Font(font), scale, s, &h);
        return (w, h);
    }
    /// <summary>Eigene Bitmap-Schrift; der Atlas (Usage Sampled) muss so lange leben wie der Batch.</summary>
    public FontId CreateFont(GpuTexture atlas, ReadOnlySpan<Glyph> glyphs, uint lineHeight)
    {
        nint f = 0;
        fixed (Glyph* g = glyphs)
        {
            var d = new N.Gfx2dFontDesc { Atlas = atlas.Raw, AtlasWidth = atlas.Width, AtlasHeight = atlas.Height, Glyphs = g, GlyphCount = (uint)glyphs.Length, LineHeight = lineHeight };
            NhalException.Check(T->FontCreate(Raw, &d, &f));
        }
        _fonts.Add(f);
        return new FontId(_fonts.Count - 1);
    }
    public void DestroyFont(FontId font)
    {
        if (font.Index < 0 || font.Index >= _fonts.Count || _fonts[font.Index] == 0) return;
        _gpu.Settle();
        T->FontDestroy(Raw, _fonts[font.Index]);
        _fonts[font.Index] = 0;
    }
    public void Dispose()
    {
        if (_b == 0) return;
        _gpu.Settle();
        foreach (var f in _fonts) if (f != 0) T->FontDestroy(_b, f);
        _fonts.Clear();
        T->Destroy(_b);
        _b = 0;
    }
}

/* ── ui.basic ─────────────────────────────────────────────────────────── */

/// <summary>Aussehen der UI (Farben 0xAABBGGRR); Ui.DefaultStyle liefert die Vorgabe.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct UiStyle
{
    public uint Scale;
    public float Padding, Spacing;
    public uint WindowBg, TitleBg, TitleActive, Border, Text, TextDim, Frame, FrameHover, FrameActive, Accent;
}

[Flags] public enum UiMouse : uint { None = 0, Left = 1 << 0, Right = 1 << 1 }
[Flags] public enum UiKeys : uint { None = 0, Backspace = 1 << 0, Delete = 1 << 1, Left = 1 << 2, Right = 1 << 3, Home = 1 << 4, End = 1 << 5, Enter = 1 << 6, Escape = 1 << 7 }
[Flags] public enum UiWindowFlags : uint { None = 0, NoMove = 1 << 0, NoTitle = 1 << 1 }

/// <summary>Eingaben eines Frames; Maus außerhalb des Bildes = keine Maus.</summary>
public record struct UiFrameInput(float Width, float Height, float MouseX = -1, float MouseY = -1, UiMouse Buttons = UiMouse.None,
                                  UiKeys Keys = UiKeys.None, string? Text = null, float Wheel = 0);

/// <summary>Immediate-Mode-UI, die in ihren eigenen Batch2d zeichnet (die UI besitzt ihn). Pro Frame:
/// Batch.Begin, BeginFrame, Widgets, EndFrame, dann Batch.End(pass).</summary>
public sealed unsafe class Ui : IDisposable
{
    readonly N.UiBasicV1* T;
    nint _u;
    byte[]? _text;
    GCHandle _textPin;
    public Batch2d Batch { get; }

    Ui(N.UiBasicV1* t, nint u, Batch2d batch) { T = t; _u = u; Batch = batch; }
    nint Raw => _u != 0 ? _u : throw new ObjectDisposedException(nameof(Ui));
    static byte[] U(string s) { var i = s.IndexOf('\0'); return Encoding.UTF8.GetBytes((i < 0 ? s : s[..i]) + "\0"); }

    /// <summary>Übernimmt den Batch (Dispose gibt ihn mit frei). null oder Ausnahme: ui.basic nicht aktiv bzw. Fehler;
    /// der Batch bleibt dann beim Aufrufer.</summary>
    public static Ui? Create(Batch2d batch, UiStyle? style = null)
    {
        var t = (N.UiBasicV1*)batch._gpu.Ctx.Table("ui.basic", 1);
        if (t == null) return null;
        var st = style ?? default;
        var d = new N.UiDesc { Gfx2d = batch.T, Batch = batch.Raw, Style = style is null ? null : &st };
        nint u = 0;
        NhalException.Check(t->Create(&d, &u));
        return new Ui(t, u, batch);
    }

    public UiStyle DefaultStyle { get { UiStyle s; T->DefaultStyle(&s); return s; } }
    public void SetStyle(UiStyle style) => T->SetStyle(Raw, &style);

    /// <summary>Nach Batch.Begin.</summary>
    public void BeginFrame(UiFrameInput input)
    {
        FreeText();
        if (input.Text is { } tx) { _text = U(tx); _textPin = GCHandle.Alloc(_text, GCHandleType.Pinned); }
        var i = new N.UiInput { Width = input.Width, Height = input.Height, MouseX = input.MouseX, MouseY = input.MouseY,
                                MouseButtons = (uint)input.Buttons, Keys = (uint)input.Keys, Wheel = input.Wheel,
                                Text = _text is null ? null : (byte*)_textPin.AddrOfPinnedObject() };
        T->BeginFrame(Raw, &i);
    }
    void FreeText() { if (_textPin.IsAllocated) _textPin.Free(); _text = null; }
    public void EndFrame() { T->EndFrame(Raw); FreeText(); }
    /// <summary>Maus gehört der UI (ab dem nächsten Frame).</summary>
    public bool WantMouse => T->WantMouse(Raw) != 0;
    /// <summary>Ein Textfeld hat den Fokus.</summary>
    public bool WantKeyboard => T->WantKeyboard(Raw) != 0;

    /// <summary>Fenster; beim Ziehen ändert die UI rect.X/Y.</summary>
    public void WindowBegin(string title, ref Rect2d rect, UiWindowFlags flags = UiWindowFlags.None)
    {
        fixed (byte* t = U(title)) fixed (Rect2d* r = &rect) T->WindowBegin(Raw, t, r, (uint)flags);
    }
    public void WindowEnd() => T->WindowEnd(Raw);
    public void Label(string text) { fixed (byte* t = U(text)) T->Label(Raw, t); }
    public bool Button(string label) { fixed (byte* t = U(label)) return T->Button(Raw, t) != 0; }
    public bool Checkbox(string label, ref bool value)
    {
        byte v = value ? (byte)1 : (byte)0;
        bool r;
        fixed (byte* t = U(label)) r = T->Checkbox(Raw, t, &v) != 0;
        value = v != 0;
        return r;
    }
    /// <summary>value bekommt option, wenn angeklickt.</summary>
    public bool Radio(string label, ref int value, int option) { fixed (byte* t = U(label)) fixed (int* v = &value) return T->Radio(Raw, t, v, option) != 0; }
    public bool Slider(string label, ref float value, float min, float max) { fixed (byte* t = U(label)) fixed (float* v = &value) return T->Slider(Raw, t, v, min, max) != 0; }
    /// <summary>Textfeld mit höchstens capacity − 1 Bytes UTF-8; Enter oder Escape beendet die Eingabe.</summary>
    public bool TextInput(string label, ref string value, int capacity)
    {
        var buf = new byte[Math.Max(1, capacity)];
        var src = Encoding.UTF8.GetBytes(value);
        int n = Math.Min(src.Length, buf.Length - 1);
        while (n > 0 && n < src.Length && (src[n] & 0xC0) == 0x80) --n; // nicht mitten im Zeichen abschneiden
        int z = Array.IndexOf(src, (byte)0, 0, n);
        if (z >= 0) n = z;
        Array.Copy(src, buf, n);
        bool r;
        fixed (byte* t = U(label)) fixed (byte* b = buf) r = T->TextInput(Raw, t, b, (nuint)buf.Length) != 0;
        int end = Array.IndexOf(buf, (byte)0);
        value = Encoding.UTF8.GetString(buf, 0, end < 0 ? buf.Length : end);
        return r;
    }
    /// <summary>fraction 0..1, optional mit Text darüber.</summary>
    public void Progress(float fraction, string? overlay = null)
    {
        if (overlay is null) { T->Progress(Raw, fraction, null); return; }
        fixed (byte* o = U(overlay)) T->Progress(Raw, fraction, o);
    }
    public void Separator() => T->Separator(Raw);
    public void SameLine() => T->SameLine(Raw);
    /// <summary>Rechteck des zuletzt gesetzten Widgets.</summary>
    public Rect2d LastItem => T->LastItem(Raw);

    static (byte[][] Bufs, GCHandle[] Pins, nint[] Ptrs) Strings(IReadOnlyList<string> items, int minCount)
    {
        var bufs = new byte[Math.Max(items.Count, minCount)][];
        var pins = new GCHandle[bufs.Length];
        var ptrs = new nint[bufs.Length];
        for (int i = 0; i < bufs.Length; ++i)
        {
            bufs[i] = U(i < items.Count ? items[i] : "");
            pins[i] = GCHandle.Alloc(bufs[i], GCHandleType.Pinned);
            ptrs[i] = pins[i].AddrOfPinnedObject();
        }
        return (bufs, pins, ptrs);
    }

    /// <summary>Liste mit rows sichtbaren Zeilen; selected Index oder −1. true = Auswahl geändert.</summary>
    public bool Listbox(string label, IReadOnlyList<string> items, ref int selected, int rows)
    {
        var (_, pins, ptrs) = Strings(items, 0);
        try
        {
            fixed (byte* t = U(label)) fixed (nint* p = ptrs) fixed (int* s = &selected)
                return T->Listbox(Raw, t, (byte**)p, items.Count, s, rows) != 0;
        }
        finally { foreach (var h in pins) h.Free(); }
    }
    /// <summary>Aufklappbarer Knoten; true = offen, dann Kinder und TreePop.</summary>
    public bool TreeNode(string label, bool defaultOpen = false) { fixed (byte* t = U(label)) return T->TreeNode(Raw, t, defaultOpen ? 1u : 0u) != 0; }
    public void TreePop() => T->TreePop(Raw);
    /// <summary>Zeile über die ganze Breite; true = angeklickt.</summary>
    public bool Selectable(string label, bool selected) { fixed (byte* t = U(label)) return T->Selectable(Raw, t, selected ? (byte)1 : (byte)0) != 0; }
    /// <summary>Tabelle mit 1–16 Spalten; widths in Pixeln (0 = Rest gleich verteilt), null = alle gleich.</summary>
    public void TableBegin(string label, int columns, float[]? widths = null)
    {
        if (columns is < 1 or > 16 || (widths is not null && widths.Length < columns))
            throw new NhalException(Code.InvalidArgument, "ui.basic", "1–16 Spalten, widths mit einem Wert je Spalte");
        fixed (byte* t = U(label)) fixed (float* w = widths) T->TableBegin(Raw, t, columns, w);
    }
    /// <summary>Kopfzeile; ein Name je Spalte.</summary>
    public void TableHeader(IReadOnlyList<string> names)
    {
        var (_, pins, ptrs) = Strings(names, 16);
        try { fixed (nint* p = ptrs) T->TableHeader(Raw, (byte**)p); }
        finally { foreach (var h in pins) h.Free(); }
    }
    public void TableNextColumn() => T->TableNextColumn(Raw);
    public void TableEnd() => T->TableEnd(Raw);
    /// <summary>Schrift des Batches für allen Text; null = eingebaute 5×8-Schrift.</summary>
    public void SetFont(FontId? font, float scale = 1) => T->SetFont(Raw, font is null ? 0 : Batch.Font(font), scale);
    /// <summary>Textcursor des fokussierten Textfelds aus diesem Frame (Pixel); null = kein Fokus.
    /// Durch den Scale des Fensters geteilt an Window.SetTextInputRect geben.</summary>
    public Rect2d? TextCursor
    {
        get
        {
            if (T->StructSize < (uint)Marshal.OffsetOf<N.UiBasicV1>(nameof(N.UiBasicV1.TextCursor)) + (uint)IntPtr.Size) return null;
            Rect2d r;
            return T->TextCursor(Raw, &r) != 0 ? r : null;
        }
    }

    public void Dispose()
    {
        if (_u == 0) return;
        T->Destroy(_u);
        _u = 0;
        FreeText();
        Batch.Dispose();
    }
}

/* ── gfx.device: Oberflächen, Sampler, Render-Pipelines ──────────────── */

public enum VertexFormat { Float32 = 1, Float32x2, Float32x3, Float32x4, Unorm8x4, Uint32 }
public record struct VertexAttribute(VertexFormat Format, uint Offset, uint Location);
public record struct VertexLayout(uint Stride, VertexAttribute[] Attributes, bool PerInstance = false);
public enum Blend { None, Alpha, Premultiplied, Additive, Multiply, Add }
public enum Topology { Triangles, TriangleStrip, Lines, Points }
public enum Cull { None, Back, Front }

/// <summary>Render-Pipeline mit einem Farbziel. DepthFormat gesetzt = Tiefentest (LESS).</summary>
public sealed record RenderPipelineDesc
{
    public string VertexEntry { get; init; } = "vs";
    public string FragmentEntry { get; init; } = "fs";
    public VertexLayout[]? VertexBuffers { get; init; }
    public (uint Slot, BindingKind Kind)[]? Bindings { get; init; }
    public uint ConstantsSize { get; init; }
    public Format ColorFormat { get; init; } = Format.Rgba8Unorm;
    public Blend Blend { get; init; }
    public Topology Topology { get; init; }
    public Cull Cull { get; init; }
    public uint SampleCount { get; init; } = 1;
    public Format? DepthFormat { get; init; }
    public bool DepthWrite { get; init; } = true;
    /// <summary>Gruppen-Layouts für die Gruppen 0–2 (Slot-Bindungen liegen in Gruppe 0).</summary>
    public GpuGroupLayout?[]? Groups { get; init; }
    /// <summary>Mehrere Farbziele (bis 4); null = eines aus ColorFormat und Blend.</summary>
    public ColorTarget[]? Colors { get; init; }
    public Compare DepthCompare { get; init; }
    /// <summary>true = im Uhrzeigersinn ist vorne.</summary>
    public bool FrontFaceCw { get; init; }
    /// <summary>Nur mit Depth24Stencil8.</summary>
    public StencilState? Stencil { get; init; }
    public int DepthBias { get; init; }
    public float DepthBiasSlope { get; init; }
    public float DepthBiasClamp { get; init; }
}

/// <summary>Farbziel einer Pipeline; WriteMask Bits R=1, G=2, B=4, A=8 (0 = alle).</summary>
public record struct ColorTarget(Format Format, Blend Blend = Blend.None, uint WriteMask = 0);
public enum Compare { Less, LessEqual, Greater, GreaterEqual, Equal, NotEqual, Always, Never }
public enum StencilOp { Keep, Zero, Replace, Invert, IncrementClamp, DecrementClamp, IncrementWrap, DecrementWrap }
public record struct StencilFace(Compare Compare, StencilOp FailOp = StencilOp.Keep, StencilOp DepthFailOp = StencilOp.Keep, StencilOp PassOp = StencilOp.Keep);
/// <summary>Stencil-Test; Masken 0 = 0xFF.</summary>
public record struct StencilState(StencilFace Front, StencilFace Back, uint ReadMask = 0, uint WriteMask = 0);
public enum QueryKind { Occlusion = 1, Timestamp }
public enum MipFilter { None, Nearest, Linear }
public sealed record SamplerDesc
{
    public bool Linear { get; init; }
    public bool Repeat { get; init; }
    public MipFilter Mip { get; init; }
    /// <summary>gesetzt = Vergleichs-Sampler (Bindung ComparisonSampler).</summary>
    public Compare? Compare { get; init; }
    /// <summary>0/1 = aus, 2–16; verlangt Linear und MipFilter.Linear.</summary>
    public uint MaxAnisotropy { get; init; }
}
public enum ResolveMode { None, Sample0, Min, Max }
/// <summary>Farbziel eines Render-Passes; Clear null = behalten; Store false = verwerfen.</summary>
public sealed record ColorAttachment(GpuTexture Texture)
{
    public GpuTexture? Resolve { get; init; }
    public (float R, float G, float B, float A)? Clear { get; init; }
    public bool Store { get; init; } = true;
}
/// <summary>Tiefe/Stencil eines Render-Passes.</summary>
public sealed record DepthAttachment(GpuTexture Texture)
{
    public float? Clear { get; init; } = 1;
    public bool Store { get; init; } = true;
    public uint? ClearStencil { get; init; }
    public GpuTexture? Resolve { get; init; }
    public ResolveMode DepthResolveMode { get; init; }
    public ResolveMode StencilResolveMode { get; init; }
}
/// <summary>Voller Render-Pass: bis zu 8 Farbziele, Tiefe/Stencil, Occlusion, Zeitstempel.</summary>
public sealed record RenderPassDesc(ColorAttachment[] Colors)
{
    public DepthAttachment? Depth { get; init; }
    public GpuQuerySet? Occlusion { get; init; }
    public (GpuQuerySet Set, uint Begin, uint End)? Timestamps { get; init; }
}

public sealed unsafe class GpuSampler : IDisposable
{
    readonly Gpu _gpu;
    nint _s;
    internal GpuSampler(Gpu gpu, nint s) { _gpu = gpu; _s = s; }
    internal nint Raw => _s != 0 ? _s : throw new ObjectDisposedException(nameof(GpuSampler));
    public void Dispose() { if (_s == 0) return; _gpu.Settle(); _gpu.T->SamplerDestroy(_s); _s = 0; }
}

/// <summary>Oberfläche eines NHAL-Fensters. Acquire → zeichnen → Submit → Present.</summary>
public sealed unsafe class GpuSurface : IDisposable
{
    readonly Gpu _gpu;
    nint _s;
    uint _w, _h;
    GpuTexture? _frame;
    internal GpuSurface(Gpu gpu, nint s) { _gpu = gpu; _s = s; }
    nint Raw => _s != 0 ? _s : throw new ObjectDisposedException(nameof(GpuSurface));

    static N.GfxSurfaceConfig Config(uint width, uint height, bool vsync, bool srgb, Format depth, ColorSpace space) => new()
    {
        StructSize = (uint)sizeof(N.GfxSurfaceConfig), Width = width, Height = height, Vsync = vsync ? (byte)1 : (byte)0,
        Srgb = srgb ? (byte)1 : (byte)0, DepthFormat = (int)depth, ColorSpace = (int)space,
    };

    /// <summary>Größe in Pixeln; vsync = an den Bildschirm takten; space = Farbraum (HDR: ExtendedLinear, srgb dann false).</summary>
    public void Configure(uint width, uint height, bool vsync = true, bool srgb = false, ColorSpace space = ColorSpace.Srgb)
    {
        _gpu.Settle();
        var c = Config(width, height, vsync, srgb, (Format)0, space);
        NhalException.Check(_gpu.T->SurfaceConfigureEx(Raw, &c));
        (_w, _h) = (width, height);
    }
    /// <summary>Wie Configure, dazu eine Tiefentextur in der Größe der Oberfläche (Depth).</summary>
    public void Configure(uint width, uint height, Format depthFormat, bool vsync = true, bool srgb = false,
                          ColorSpace space = ColorSpace.Srgb)
    {
        _gpu.Settle();
        var c = Config(width, height, vsync, srgb, depthFormat, space);
        NhalException.Check(_gpu.T->SurfaceConfigureEx(Raw, &c));
        (_w, _h) = (width, height);
        _depth?.Dispose();
        _depth = null;
    }
    /// <summary>Ob die Oberfläche diesen Farbraum kann.</summary>
    public bool Supports(ColorSpace space) => (_gpu.T->SurfaceColorSpaces(Raw) & (1u << (int)space)) != 0;
    /// <summary>Größter Wert, den der Bildschirm gerade heller zeigt (1.0 = nur SDR); 0 = unbekannt.</summary>
    public float Headroom => _gpu.T->SurfaceHeadroom(Raw);
    /// <summary>Größter Wert, den der Bildschirm überhaupt heller zeigen kann (1.0 = kein HDR); 0 = unbekannt.</summary>
    public float PotentialHeadroom =>
        _gpu.T->StructSize >= (uint)(Marshal.OffsetOf<Nhal.Native.GfxDeviceV2>(nameof(Nhal.Native.GfxDeviceV2.SurfacePotentialHeadroom)) + IntPtr.Size)
            ? _gpu.T->SurfacePotentialHeadroom(Raw) : 0f;
    GpuTexture? _depth;
    /// <summary>Tiefentextur aus Configure mit depthFormat; null ohne. Gilt bis zum nächsten Configure.</summary>
    public GpuTexture? Depth
    {
        get
        {
            if (_depth is not null) return _depth;
            var t = _gpu.T->SurfaceDepth(Raw);
            return t == 0 ? null : _depth = new GpuTexture(_gpu, t, _w, _h) { Owned = false };
        }
    }

    /// <summary>Format der Farbtextur.</summary>
    public Format Format => (Format)_gpu.T->SurfaceFormat(Raw);
    /// <summary>Textur für das nächste Bild; null = gerade keine frei. Gilt bis Present.</summary>
    public GpuTexture? Acquire()
    {
        nint t = 0;
        var s = _gpu.T->SurfaceAcquire(Raw, &t);
        if (s.Code == (int)Code.Busy) return null;
        NhalException.Check(s);
        _frame?.Dispose();
        _frame = new GpuTexture(_gpu, t, _w, _h) { Owned = false };
        return _frame;
    }
    /// <summary>Zeigt das Bild; die Befehlsliste, die hineinzeichnet, muss abgeschickt sein.</summary>
    public void Present()
    {
        NhalException.Check(_gpu.T->SurfacePresent(Raw));
        _frame?.Dispose();
        _frame = null;
    }
    public void Dispose()
    {
        if (_s == 0) return;
        _frame?.Dispose();
        _gpu.Settle();
        _gpu.T->SurfaceDestroy(_s);
        _s = 0;
    }
}

/* ── gfx.device: Gruppen, Fences, Texturen mit Stufen ─────────────────── */

public enum Dimension { Default, D2, D2Array, Cube }

public sealed record TextureDesc(uint Width, uint Height, Format Format, TextureUsage Usage)
{
    public uint SampleCount { get; init; } = 1;
    public uint MipLevels { get; init; } = 1;
    public uint ArrayLayers { get; init; } = 1;
    public Dimension Dimension { get; init; }
}

public sealed record ViewDesc
{
    /// <summary>null = wie die Textur; sonst nur das sRGB-/UNORM-Gegenstück.</summary>
    public Format? Format { get; init; }
    public Dimension Dimension { get; init; }
    public uint BaseMip { get; init; }
    public uint MipCount { get; init; } = 1;
    public uint BaseLayer { get; init; }
    public uint LayerCount { get; init; } = 1;
}

/// <summary>Eintrag einer Gruppe: genau eins von Buffer, Texture, Sampler.</summary>
public sealed record GroupEntry(uint Slot)
{
    public GpuBuffer? Buffer { get; init; }
    /// <summary>Vielfaches von 256.</summary>
    public ulong Offset { get; init; }
    /// <summary>0 = bis zum Ende.</summary>
    public ulong Size { get; init; }
    public GpuTexture? Texture { get; init; }
    public GpuSampler? Sampler { get; init; }
}

/// <summary>Gruppen-Layout; wird erst freigegeben, wenn auch keine Pipeline und keine Gruppe es mehr braucht.</summary>
public sealed unsafe class GpuGroupLayout : IDisposable
{
    readonly Gpu _gpu;
    nint _l;
    int _refs = 1;
    internal GpuGroupLayout(Gpu gpu, nint l) { _gpu = gpu; _l = l; }
    internal nint Raw => _l != 0 && _refs > 0 ? _l : throw new ObjectDisposedException(nameof(GpuGroupLayout));
    bool _disposed;
    internal void AddRef() => ++_refs;
    internal void Release()
    {
        if (--_refs > 0 || _l == 0) return;
        _gpu.Settle();
        _gpu.T->GroupLayoutDestroy(_l);
        _l = 0;
    }
    public void Dispose() { if (_disposed) return; _disposed = true; Release(); }
}

public sealed unsafe class GpuGroup : IDisposable
{
    readonly Gpu _gpu;
    nint _g;
    readonly GpuGroupLayout _layout;
    readonly GroupEntry[] _entries; // hält die Ressourcen erreichbar
    readonly GpuGroupPool? _pool;
    readonly int _poolGen;
    internal GpuGroup(Gpu gpu, nint g, GpuGroupLayout layout, GroupEntry[] entries, GpuGroupPool? pool = null)
    {
        _gpu = gpu; _g = g; _layout = layout; _entries = entries; _pool = pool; _poolGen = pool?.Generation ?? 0;
        layout.AddRef();
    }
    /// <summary>false nach Dispose oder nach Reset des Pools.</summary>
    public bool IsAlive => _g != 0 && (_pool is null || _pool.Generation == _poolGen);
    internal nint Raw => IsAlive ? _g : throw new ObjectDisposedException(nameof(GpuGroup));
    public void Dispose()
    {
        if (_g == 0) return;
        if (_pool is null) { _gpu.Settle(); _gpu.T->GroupDestroy(_g); }
        _g = 0;
        _layout.Release();
    }
}

/// <summary>Fence: wird erreicht, wenn die Befehlsliste fertig ist, die sie signalisiert.</summary>
public sealed unsafe class GpuFence : IDisposable
{
    readonly Gpu _gpu;
    nint _f;
    internal GpuFence(Gpu gpu, nint f) { _gpu = gpu; _f = f; }
    internal nint Raw => _f != 0 ? _f : throw new ObjectDisposedException(nameof(GpuFence));
    /// <summary>true = erreicht, false = noch nicht; Ausnahme, wenn sie nie abgeschickt wurde.</summary>
    public bool Reached
    {
        get { var s = _gpu.T->FenceStatus(Raw); if (s.Code == (int)Code.Busy) return false; NhalException.Check(s); return true; }
    }
    /// <summary>Wartet bis zu timeoutNs; true = erreicht.</summary>
    public bool Wait(ulong timeoutNs)
    {
        var s = _gpu.T->FenceWait(Raw, timeoutNs);
        if (s.Code == (int)Code.Busy) return false;
        NhalException.Check(s);
        return true;
    }
    /// <summary>Zurück auf „nie abgeschickt“.</summary>
    public void Reset() => _gpu.T->FenceReset(Raw);
    public void Dispose() { if (_f == 0) return; _gpu.Settle(); _gpu.T->FenceDestroy(_f); _f = 0; }
}

public sealed unsafe class GpuQuerySet : IDisposable
{
    readonly Gpu _gpu;
    nint _q;
    internal GpuQuerySet(Gpu gpu, nint q) { _gpu = gpu; _q = q; }
    internal nint Raw => _q != 0 ? _q : throw new ObjectDisposedException(nameof(GpuQuerySet));
    public void Dispose() { if (_q == 0) return; _gpu.Settle(); _gpu.T->QuerySetDestroy(_q); _q = 0; }
}

/// <summary>Pool für Gruppen, die alle auf einmal freigegeben werden (etwa pro Frame).</summary>
public sealed unsafe class GpuGroupPool : IDisposable
{
    readonly Gpu _gpu;
    nint _p;
    internal int Generation;
    internal GpuGroupPool(Gpu gpu, nint p) { _gpu = gpu; _p = p; }
    internal nint Raw => _p != 0 ? _p : throw new ObjectDisposedException(nameof(GpuGroupPool));
    /// <summary>Gibt alle Gruppen des Pools frei; danach werfen sie ObjectDisposedException.</summary>
    public void Reset() { _gpu.Settle(); _gpu.T->GroupPoolReset(Raw); ++Generation; }
    public void Dispose() { if (_p == 0) return; _gpu.Settle(); _gpu.T->GroupPoolDestroy(_p); _p = 0; ++Generation; }
}

/* ── gfx.allocator ────────────────────────────────────────────────────── */

[StructLayout(LayoutKind.Sequential)]
public struct HeapStats { public uint Blocks, Allocations, PendingFrees; public ulong Reserved, Used, LargestFree; }

/// <summary>Bereich (Puffer, Offset, Größe) aus einem Heap oder Ring; gilt bis Free bzw. bis der Allokator geht.</summary>
public sealed unsafe class GpuRange
{
    internal N.GfxRange RawRange;
    public GpuBuffer Buffer { get; }
    public ulong Offset => RawRange.Offset;
    public ulong Size => RawRange.Size;
    internal GpuRange(GpuBuffer b, N.GfxRange r) { Buffer = b; RawRange = r; }
    /// <summary>Schreibt in den Bereich (Usage CopyDst); höchstens Size Bytes.</summary>
    public void Write(ReadOnlySpan<byte> data)
    {
        if ((ulong)data.Length > Size) throw new NhalException(Code.InvalidArgument, "gfx.allocator", "größer als der Bereich");
        Buffer.Write(Offset, data);
    }
}

public sealed unsafe class GpuHeap : IDisposable
{
    readonly Gpu _gpu;
    readonly N.GfxAllocatorV1* _t;
    nint _h;
    internal GpuHeap(Gpu gpu, N.GfxAllocatorV1* t, nint h) { _gpu = gpu; _t = t; _h = h; }
    nint Raw => _h != 0 ? _h : throw new ObjectDisposedException(nameof(GpuHeap));
    /// <summary>align: Zweierpotenz 4..65536 (256 für Uniform-/Storage-Bindungen).</summary>
    public GpuRange Alloc(ulong size, ulong align)
    {
        N.GfxRange r;
        NhalException.Check(_t->HeapAlloc(Raw, size, align, &r));
        return new GpuRange(new GpuBuffer(_gpu, r.Buffer, r.Offset + r.Size) { Owned = false }, r);
    }
    /// <summary>Sofort freigeben (die GPU darf den Bereich nicht mehr benutzen).</summary>
    public void Free(GpuRange r) { var x = r.RawRange; _t->HeapFree(Raw, &x); }
    /// <summary>Freigeben, sobald die GPU serial erreicht hat.</summary>
    public void FreeAfter(GpuRange r, ulong serial) { var x = r.RawRange; _t->HeapFreeAfter(Raw, &x, serial); }
    public HeapStats Stats { get { HeapStats s; _t->HeapStats(Raw, &s); return s; } }
    public void Dispose() { if (_h == 0) return; _gpu.Settle(); _t->HeapDestroy(_h); _h = 0; }
}

public sealed unsafe class GpuRing : IDisposable
{
    readonly Gpu _gpu;
    readonly N.GfxAllocatorV1* _t;
    nint _r;
    internal GpuRing(Gpu gpu, N.GfxAllocatorV1* t, nint r) { _gpu = gpu; _t = t; _r = r; }
    nint Raw => _r != 0 ? _r : throw new ObjectDisposedException(nameof(GpuRing));
    /// <summary>null = Ring voll (zu viele Frames in Flight oder zu klein).</summary>
    public GpuRange? Alloc(ulong size, ulong align)
    {
        N.GfxRange r;
        var s = _t->RingAlloc(Raw, size, align, &r);
        if (s.Code == (int)Code.Busy) return null;
        NhalException.Check(s);
        return new GpuRange(new GpuBuffer(_gpu, r.Buffer, r.Offset + r.Size) { Owned = false }, r);
    }
    /// <summary>Schließt den Frame ab; serial = Nummer des Submit, das seine Daten nutzt.</summary>
    public void EndFrame(ulong serial) => _t->RingEndFrame(Raw, serial);
    public ulong Used => _t->RingUsed(Raw);
    public void Dispose() { if (_r == 0) return; _gpu.Settle(); _t->RingDestroy(_r); _r = 0; }
}

/* ── gfx.mesh_shader ──────────────────────────────────────────────────── */

/// <summary>Shader-Stufen für Bindungen.</summary>
[Flags]
public enum ShaderStage : uint { Vertex = 1, Fragment = 2, Compute = 4, Object = 8, Mesh = 16 }

/// <summary>Mesh-Pipeline: optional Object-(Task-)Stufe, Mesh-Stufe, Fragment.</summary>
public sealed record MeshPipelineDesc
{
    /// <summary>null = ohne Object-Stufe.</summary>
    public string? ObjectEntry { get; init; }
    public string MeshEntry { get; init; } = "msh";
    public string FragmentEntry { get; init; } = "frag";
    public (uint Slot, BindingKind Kind, ShaderStage Stages)[] Bindings { get; init; } = Array.Empty<(uint, BindingKind, ShaderStage)>();
    public GpuGroupLayout?[]? Groups { get; init; }
    public uint ConstantsSize { get; init; }
    /// <summary>null = ein Ziel Rgba8Unorm.</summary>
    public ColorTarget[]? Colors { get; init; }
    /// <summary>null oder Depth32Float.</summary>
    public Format? DepthFormat { get; init; }
    public bool DepthWrite { get; init; } = true;
    public Compare DepthCompare { get; init; }
    public Cull Cull { get; init; }
    public bool FrontFaceCw { get; init; }
    public uint SampleCount { get; init; } = 1;
    public (uint X, uint Y, uint Z) ObjectThreads { get; init; } = (1, 1, 1);
    public (uint X, uint Y, uint Z) MeshThreads { get; init; } = (1, 1, 1);
    /// <summary>Nutzlast von Object an Mesh, höchstens 16384.</summary>
    public uint PayloadBytes { get; init; }
}

/// <summary>Zugang zu gfx.mesh_shader; Pipelines sind normale GpuPipelines (im Render-Pass setzen).</summary>
/// <summary>gfx.buffer_address: GPU-Adressen (uint64) von Puffern für Zeiger in Shadern.</summary>
public sealed unsafe class GpuAddress
{
    readonly N.GfxBufferAddressV1* _t;
    internal GpuAddress(N.GfxBufferAddressV1* t) { _t = t; }

    /// <summary>GPU-Adresse von Byte 0; gilt, solange der Puffer lebt.</summary>
    public ulong Of(GpuBuffer b) => _t->Address(b.Raw);

    /// <summary>Puffer, den Shader im Pass nur über die Adresse erreichen (Metal braucht das).</summary>
    public void Use(GpuComputePass pass, GpuBuffer b, bool write) => _t->PassUse(pass.Raw, b.Raw, (byte)(write ? 1 : 0));

    /// <summary>Wie <see cref="Use(GpuComputePass, GpuBuffer, bool)"/>, im Render-Pass.</summary>
    public void Use(GpuRenderPass pass, GpuBuffer b, bool write) => _t->PassUse(pass.Raw, b.Raw, (byte)(write ? 1 : 0));
}

public sealed unsafe class GpuMesh
{
    readonly Gpu _gpu;
    readonly N.GfxMeshShaderV1* _t;
    internal GpuMesh(Gpu gpu, N.GfxMeshShaderV1* t) { _gpu = gpu; _t = t; }

    public GpuPipeline CreatePipeline(GpuShader shader, MeshPipelineDesc d)
    {
        if (d.Colors is { Length: > 8 }) throw new NhalException(Code.InvalidArgument, "gfx.mesh_shader", "höchstens 8 Farbziele");
        var b = new N.GfxBindingDesc[d.Bindings.Length];
        for (int i = 0; i < b.Length; ++i) b[i] = _gpu.Bind(d.Bindings[i].Slot, d.Bindings[i].Kind, (uint)d.Bindings[i].Stages);
        var gl = new GpuGroupLayout?[3];
        if (d.Groups is not null) for (int i = 0; i < Math.Min(3, d.Groups.Length); ++i) gl[i] = d.Groups[i];
        var oe = d.ObjectEntry is null ? null : Encoding.UTF8.GetBytes(d.ObjectEntry + "\0");
        var me = Encoding.UTF8.GetBytes(d.MeshEntry + "\0");
        var fe = Encoding.UTF8.GetBytes(d.FragmentEntry + "\0");
        nint pl = 0;
        fixed (N.GfxBindingDesc* bp = b)
        fixed (byte* op = oe, mp = me, fp = fe)
        {
            var r = new N.GfxMeshPipelineDesc
            {
                Shader = shader.Raw, ObjectEntry = op, MeshEntry = mp, FragmentEntry = fp,
                BindingCount = (uint)b.Length, Bindings = bp,
                Group0 = gl[0]?.Raw ?? 0, Group1 = gl[1]?.Raw ?? 0, Group2 = gl[2]?.Raw ?? 0,
                ConstantsSize = d.ConstantsSize, ColorCount = (uint)Math.Max(1, d.Colors?.Length ?? 0),
                Color0 = new N.GfxColorTarget { Format = (int)Format.Rgba8Unorm },
                DepthFormat = d.DepthFormat is { } df ? (int)df : 0,
                DepthTest = d.DepthFormat is null ? (byte)0 : (byte)1,
                DepthWrite = d.DepthFormat is not null && d.DepthWrite ? (byte)1 : (byte)0,
                DepthCompare = (int)d.DepthCompare, Cull = (int)d.Cull, FrontFace = d.FrontFaceCw ? 1 : 0,
                SampleCount = d.SampleCount,
                ObjectThreadsX = d.ObjectThreads.X, ObjectThreadsY = d.ObjectThreads.Y, ObjectThreadsZ = d.ObjectThreads.Z,
                MeshThreadsX = d.MeshThreads.X, MeshThreadsY = d.MeshThreads.Y, MeshThreadsZ = d.MeshThreads.Z,
                PayloadBytes = d.PayloadBytes,
            };
            if (d.Colors is not null)
            {
                var cs = new Span<N.GfxColorTarget>(&r.Color0, 8);
                for (int i = 0; i < d.Colors.Length; ++i) cs[i] = Gpu.Target(d.Colors[i]);
            }
            NhalException.Check(_t->PipelineCreate(&r, &pl));
        }
        return new GpuPipeline(_gpu, pl, gl);
    }

    /// <summary>Mit Object-Stufe: Object-Gruppen; ohne: Mesh-Gruppen. Mesh-Pipeline vorher setzen.</summary>
    public void Draw(GpuRenderPass pass, uint x, uint y = 1, uint z = 1) => _t->Draw(pass.Raw, x, y, z);
}

/* ── gfx.raytracing ───────────────────────────────────────────────────── */

/// <summary>BLAS oder TLAS. Eine TLAS hält die BLAS ihres letzten Baus am Leben.</summary>
public sealed unsafe class GpuAccel : IDisposable
{
    readonly Gpu _gpu;
    readonly N.GfxRaytracingV1* _t;
    nint _a;
    int _refs = 1;
    bool _disposed;
    internal GpuAccel[] BuiltFrom = Array.Empty<GpuAccel>();
    public bool IsTlas { get; }
    internal GpuAccel(Gpu gpu, N.GfxRaytracingV1* t, nint a, bool tlas) { _gpu = gpu; _t = t; _a = a; IsTlas = tlas; }
    internal nint Raw => _a != 0 && !_disposed ? _a : throw new ObjectDisposedException(nameof(GpuAccel));
    internal void AddRef() => ++_refs;
    internal void Release()
    {
        if (--_refs > 0 || _a == 0) return;
        _gpu.Settle();
        _t->AccelDestroy(_a);
        _a = 0;
        foreach (var b in BuiltFrom) b.Release();
        BuiltFrom = Array.Empty<GpuAccel>();
    }
    internal void SetBuiltFrom(GpuAccel[] blas)
    {
        foreach (var b in blas) b.AddRef();
        foreach (var b in BuiltFrom) b.Release();
        BuiltFrom = blas;
    }
    public void Dispose() { if (_disposed) return; _disposed = true; Release(); }
}

/// <summary>Instanz einer TLAS: BLAS, 3×4-Transformation zeilenweise (null = Einheit), Maske (0 = 0xFF).</summary>
public sealed record AccelInstance(GpuAccel Blas, float[]? Transform = null, uint Mask = 0)
{
    public static float[] Translation(float x, float y, float z) => new float[] { 1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z };
}

/// <summary>Zugang zu gfx.raytracing.</summary>
public sealed unsafe class GpuRaytracing
{
    readonly Gpu _gpu;
    readonly N.GfxRaytracingV1* _t;
    internal GpuRaytracing(Gpu gpu, N.GfxRaytracingV1* t) { _gpu = gpu; _t = t; }
    bool HasEx => _t->StructSize >= sizeof(N.GfxRaytracingV1);
    void NeedEx() { if (!HasEx) throw new NhalException(Code.Unsupported, "gfx.raytracing", "Refit und eigene IDs fehlen in dieser Version"); }

    /// <summary>BLAS aus Dreiecken: je Vertex drei float; indices null = je drei Vertices ein Dreieck. Inhalt kommt mit BuildBlas.</summary>
    public GpuAccel CreateBlas(GpuBuffer vertices, uint vertexCount, uint triangleCount, uint vertexStride = 12, ulong vertexOffset = 0,
                               GpuBuffer? indices = null, ulong indexOffset = 0, bool uint32Indices = false,
                               bool opaque = true, bool allowUpdate = false)
    {
        var d = new N.GfxBlasDesc
        {
            Vertices = vertices.Raw, VertexOffset = vertexOffset, VertexStride = vertexStride, VertexCount = vertexCount,
            Indices = indices?.Raw ?? 0, IndexOffset = indexOffset, IndexFormat = uint32Indices ? 1 : 0, TriangleCount = triangleCount,
            Opaque = opaque ? (byte)1 : (byte)0, AllowUpdate = allowUpdate ? (byte)1 : (byte)0,
        };
        return Create(&d);
    }

    /// <summary>BLAS aus Boxen (je sechs float: min x, y, z, max x, y, z; Usage Vertex); getroffen wird im Shader.</summary>
    public GpuAccel CreateAabbBlas(GpuBuffer aabbs, uint count, uint stride = 24, ulong offset = 0, bool opaque = true, bool allowUpdate = false)
    {
        var d = new N.GfxBlasDesc { Aabbs = aabbs.Raw, AabbOffset = offset, AabbStride = stride, AabbCount = count,
                                    Opaque = opaque ? (byte)1 : (byte)0, AllowUpdate = allowUpdate ? (byte)1 : (byte)0 };
        return Create(&d);
    }

    GpuAccel Create(N.GfxBlasDesc* d)
    {
        nint a = 0;
        NhalException.Check(_t->BlasCreate(d, &a));
        return new GpuAccel(_gpu, _t, a, false);
    }

    /// <summary>TLAS für 1..65536 Instanzen.</summary>
    public GpuAccel CreateTlas(uint maxInstances, bool allowUpdate = false)
    {
        var d = new N.GfxTlasDesc { MaxInstances = maxInstances, AllowUpdate = allowUpdate ? (byte)1 : (byte)0 };
        nint a = 0;
        NhalException.Check(_t->TlasCreate(&d, &a));
        return new GpuAccel(_gpu, _t, a, true);
    }

    /// <summary>Außerhalb eines Passes; Fehler kommen beim Submit.</summary>
    public void BuildBlas(GpuCommands c, GpuAccel blas) => _t->CommandsBuildBlas(c.Raw, blas.Raw);

    /// <summary>Liest die Vertices neu (nur mit allowUpdate, nach dem ersten Bau).</summary>
    public void RefitBlas(GpuCommands c, GpuAccel blas) { NeedEx(); _t->CommandsRefitBlas(c.Raw, blas.Raw); }

    /// <summary>Baut die TLAS; ids null = Position im Array; refit nur mit allowUpdate, gleicher Zahl und BLAS.</summary>
    public void BuildTlas(GpuCommands c, GpuAccel tlas, AccelInstance[] instances, uint[]? ids = null, bool refit = false)
    {
        if (ids is not null || refit) NeedEx();
        if (ids is not null && ids.Length != instances.Length) throw new NhalException(Code.InvalidArgument, "gfx.raytracing", "je Instanz eine ID");
        var v = new N.GfxInstance[instances.Length];
        for (int i = 0; i < v.Length; ++i)
        {
            v[i].Blas = instances[i].Blas.Raw;
            v[i].Mask = instances[i].Mask;
            var tr = instances[i].Transform ?? AccelInstance.Translation(0, 0, 0);
            if (tr.Length != 12) throw new NhalException(Code.InvalidArgument, "gfx.raytracing", "Transformation braucht 12 Werte");
            for (int k = 0; k < 12; ++k) v[i].Transform[k] = tr[k];
        }
        tlas.SetBuiltFrom(instances.Select(x => x.Blas).ToArray());
        fixed (N.GfxInstance* vp = v)
        fixed (uint* ip = ids)
        {
            if (ids is null && !refit) { _t->CommandsBuildTlas(c.Raw, tlas.Raw, vp, (uint)v.Length); return; }
            var b = new N.GfxTlasBuild { StructSize = (uint)sizeof(N.GfxTlasBuild), Instances = vp, Count = (uint)v.Length, InstanceIds = ip, Refit = refit ? (byte)1 : (byte)0 };
            _t->CommandsBuildTlasEx(c.Raw, tlas.Raw, &b);
        }
    }

    /// <summary>TLAS binden (Slot mit BindingKind.AccelerationStructure).</summary>
    public void SetTlas(GpuComputePass pass, uint slot, GpuAccel tlas) => _t->PassSetTlas(pass.Raw, slot, tlas.Raw);
    public void SetTlas(GpuRenderPass pass, uint slot, GpuAccel tlas) => _t->PassSetTlas(pass.Raw, slot, tlas.Raw);
}

/* ── sys.random ───────────────────────────────────────────────────────── */

/// <summary>Sichere Zufallszahlen aus der Quelle des Systems (sys.random).</summary>
public sealed unsafe class SecureRandom
{
    readonly Context _ctx;
    readonly N.SysRandomV1* _t;
    internal SecureRandom(Context ctx, N.SysRandomV1* t) { _ctx = ctx; _t = t; }
    public void Fill(Span<byte> buffer)
    {
        _ctx.EnsureAlive();
        fixed (byte* p = buffer) NhalException.Check(_t->Fill(p, (nuint)buffer.Length));
    }
    /// <summary>Gleichverteilt in 0 … bound − 1 (bound > 0).</summary>
    public ulong Below(ulong bound)
    {
        _ctx.EnsureAlive();
        ulong v = 0;
        NhalException.Check(_t->Below(bound, &v));
        return v;
    }
}

/* ── time.calendar ────────────────────────────────────────────────────── */

/// <summary>Datum und Uhrzeit; Weekday 1 = Montag (ISO 8601), UtcOffsetS = Abstand der Zone zu UTC.</summary>
public readonly record struct CalendarTime(int Year, int Month, int Day, int Hour, int Minute, int Second,
                                           int Weekday = 0, int Yearday = 0, uint Nanosecond = 0, int UtcOffsetS = 0)
{
    internal static CalendarTime From(in N.Datetime d) =>
        new(d.Year, d.Month, d.Day, d.Hour, d.Minute, d.Second, d.Weekday, d.Yearday, d.Nanosecond, d.UtcOffsetS);
    internal N.Datetime ToRaw() => new()
    {
        Year = Year, Month = (byte)Month, Day = (byte)Day, Hour = (byte)Hour, Minute = (byte)Minute, Second = (byte)Second,
        Weekday = (byte)Weekday, Yearday = (ushort)Yearday, Nanosecond = Nanosecond, UtcOffsetS = UtcOffsetS,
    };
}

/// <summary>Kalenderzeit (time.calendar): Unix-Zeit in Nanosekunden und zurück.</summary>
public sealed unsafe class Calendar
{
    readonly Context _ctx;
    readonly N.TimeCalendarV1* _t;
    internal Calendar(Context ctx, N.TimeCalendarV1* t) { _ctx = ctx; _t = t; }
    /// <summary>Nanosekunden seit 1970-01-01 UTC (Systemuhr, kann springen).</summary>
    public long Now() { _ctx.EnsureAlive(); long v = 0; NhalException.Check(_t->Now(&v)); return v; }
    public CalendarTime ToUtc(long unixNs) { _ctx.EnsureAlive(); N.Datetime d; NhalException.Check(_t->ToUtc(unixNs, &d)); return CalendarTime.From(d); }
    public CalendarTime ToLocal(long unixNs) { _ctx.EnsureAlive(); N.Datetime d; NhalException.Check(_t->ToLocal(unixNs, &d)); return CalendarTime.From(d); }
    /// <summary>Aus Feldern und UtcOffsetS; Weekday und Yearday zählen nicht.</summary>
    public long FromFields(CalendarTime t)
    {
        _ctx.EnsureAlive();
        var d = t.ToRaw();
        long v = 0;
        NhalException.Check(_t->FromFields(&d, &v));
        return v;
    }
}

/* ── sys.stop_request ─────────────────────────────────────────────────── */

[Flags]
public enum StopReason : uint { None = 0, Terminate = 1, Interrupt = 2, Hangup = 4, Close = 8, Logoff = 16, Shutdown = 32 }

/// <summary>Bitten ums Beenden abfangen (sys.stop_request).</summary>
public sealed unsafe class StopRequests
{
    readonly Context _ctx;
    readonly N.SysStopRequestV1* _t;
    internal StopRequests(Context ctx, N.SysStopRequestV1* t) { _ctx = ctx; _t = t; }
    /// <summary>Gründe, die diese Plattform melden kann.</summary>
    public StopReason Supported { get { _ctx.EnsureAlive(); return (StopReason)_t->Supported(); } }
    public void Enable(StopReason r) { _ctx.EnsureAlive(); NhalException.Check(_t->Enable((uint)r)); }
    public void Disable(StopReason r) { _ctx.EnsureAlive(); NhalException.Check(_t->Disable((uint)r)); }
    /// <summary>Angekommene Gründe abholen; None = keine.</summary>
    public StopReason Take() { _ctx.EnsureAlive(); uint r = 0; NhalException.Check(_t->Take(&r)); return (StopReason)r; }
    /// <summary>Warten; null = Zeit um.</summary>
    public StopReason? Wait(ulong timeoutNs)
    {
        _ctx.EnsureAlive();
        uint r = 0;
        var s = _t->Wait(timeoutNs, &r);
        if (s.Code == (int)Code.Busy) return null;
        NhalException.Check(s);
        return (StopReason)r;
    }
}

/* ── sys.library ──────────────────────────────────────────────────────── */

/// <summary>Bibliotheken zur Laufzeit laden (sys.library).</summary>
public sealed unsafe class Libraries
{
    readonly Context _ctx;
    readonly N.SysLibraryV1* _t;
    internal Libraries(Context ctx, N.SysLibraryV1* t) { _ctx = ctx; _t = t; }
    static byte[] Utf8(string s) => Encoding.UTF8.GetBytes(s + "\0");
    public NativeLibraryHandle Open(string path)
    {
        _ctx.EnsureAlive();
        nint h = 0;
        fixed (byte* p = Utf8(path)) NhalException.Check(_t->Open(p, &h));
        return new NativeLibraryHandle(_t, h);
    }
    /// <summary>Dateiname der Plattform zu einem Grundnamen ("plugin" → "libplugin.dylib", "plugin.dll", …).</summary>
    public string FileName(string baseName)
    {
        _ctx.EnsureAlive();
        var buf = new byte[256];
        fixed (byte* b0 = Utf8(baseName))
        {
            for (;;)
            {
                nuint len = 0;
                N.Status st;
                fixed (byte* b = buf) st = _t->FileName(b0, b, (nuint)buf.Length, &len);
                if (st.Code == (int)Code.InvalidArgument && (int)len + 1 > buf.Length) { buf = new byte[(int)len + 1]; continue; }
                NhalException.Check(st);
                return Encoding.UTF8.GetString(buf, 0, (int)len);
            }
        }
    }
}

/// <summary>Geladene Bibliothek; Dispose entlädt sie (Zeiger aus Symbol werden dann ungültig).</summary>
public sealed unsafe class NativeLibraryHandle : IDisposable
{
    readonly N.SysLibraryV1* _t;
    nint _h;
    internal NativeLibraryHandle(N.SysLibraryV1* t, nint h) { _t = t; _h = h; }
    /// <summary>Adresse eines exportierten Symbols; NotFound, wenn es fehlt.</summary>
    public nint Symbol(string name)
    {
        if (_h == 0) throw new ObjectDisposedException(nameof(NativeLibraryHandle));
        nint p = 0;
        fixed (byte* n = Encoding.UTF8.GetBytes(name + "\0")) NhalException.Check(_t->Symbol(_h, n, &p));
        return p;
    }
    public void Dispose()
    {
        if (_h != 0) _t->Close(_h);
        _h = 0;
    }
}

/* ── net.poll ─────────────────────────────────────────────────────────── */

public readonly record struct PollEvent(nint Key, bool Readable, bool Writable, bool Error);

/// <summary>Auf viele Sockets zugleich warten (net.poll).</summary>
public sealed unsafe class Polls
{
    readonly Context _ctx;
    readonly N.NetPollV1* _t;
    internal Polls(Context ctx, N.NetPollV1* t) { _ctx = ctx; _t = t; }
    public Poller Create()
    {
        _ctx.EnsureAlive();
        nint h = 0;
        NhalException.Check(_t->Create(&h));
        return new Poller(_t, h);
    }
}

/// <summary>Menge beobachteter Sockets. Sockets vor dem Schließen mit Remove austragen. Wake darf aus jedem Thread kommen.</summary>
public sealed unsafe class Poller : IDisposable
{
    readonly N.NetPollV1* _t;
    nint _h;
    internal Poller(N.NetPollV1* t, nint h) { _t = t; _h = h; }
    nint Handle => _h != 0 ? _h : throw new ObjectDisposedException(nameof(Poller));
    static uint Bits(bool r, bool w) => (r ? 1u : 0u) | (w ? 2u : 0u);
    public void Add(TcpSocket s, bool readable, bool writable, nint key) => NhalException.Check(_t->AddTcp(Handle, s.Raw, Bits(readable, writable), key));
    public void Add(UdpSocket s, bool readable, bool writable, nint key) => NhalException.Check(_t->AddUdp(Handle, s.Raw, Bits(readable, writable), key));
    public void Modify(TcpSocket s, bool readable, bool writable, nint key) => NhalException.Check(_t->Modify(Handle, s.Raw, Bits(readable, writable), key));
    public void Remove(TcpSocket s) => NhalException.Check(_t->Remove(Handle, s.Raw));
    public void Remove(UdpSocket s) => NhalException.Check(_t->Remove(Handle, s.Raw));
    /// <summary>Wartet bis zu timeoutNs; leer = geweckt; Busy = Zeit um.</summary>
    public PollEvent[] Wait(int capacity, ulong timeoutNs)
    {
        var ev = new N.PollEvent[Math.Max(1, capacity)];
        nuint n = 0;
        fixed (N.PollEvent* e = ev) NhalException.Check(_t->Wait(Handle, e, (nuint)ev.Length, timeoutNs, &n));
        var outp = new PollEvent[(int)n];
        for (int i = 0; i < (int)n; ++i)
            outp[i] = new PollEvent(ev[i].User, (ev[i].Events & 1) != 0, (ev[i].Events & 2) != 0, (ev[i].Events & 4) != 0);
        return outp;
    }
    public void Wake() => NhalException.Check(_t->Wake(Handle));
    public void Dispose()
    {
        if (_h != 0) _t->Destroy(_h);
        _h = 0;
    }
}

/* ── net.http ─────────────────────────────────────────────────────────── */

/// <summary>Anfrage für Http.Start.</summary>
public sealed record HttpRequest(string Url)
{
    /// <summary>null = "GET"</summary>
    public string? Method { get; init; }
    /// <summary>"Name: Wert"</summary>
    public IReadOnlyList<string> Headers { get; init; } = Array.Empty<string>();
    public byte[] Body { get; init; } = Array.Empty<byte>();
    public bool FollowRedirects { get; init; }
    /// <summary>PEM mit vertrauenswürdigen Zertifikaten; null = die des Systems.</summary>
    public string? CaFile { get; init; }
    /// <summary>ganze Anfrage; 0 = 30 s</summary>
    public ulong TimeoutNs { get; init; }
}

/// <summary>HTTP/1.1-Client (net.http).</summary>
public sealed unsafe class Http
{
    readonly Context _ctx;
    readonly N.NetHttpV1* _t;
    internal Http(Context ctx, N.NetHttpV1* t) { _ctx = ctx; _t = t; }

    /// <summary>Schickt die Anfrage los und kehrt sofort zurück.</summary>
    public HttpResponse Start(HttpRequest req)
    {
        _ctx.EnsureAlive();
        var mem = new List<nint>();
        nint Str(string? v)
        {
            if (v is null) return 0;
            var p = Marshal.StringToCoTaskMemUTF8(v);
            mem.Add(p);
            return p;
        }
        try
        {
            var hp = Marshal.AllocCoTaskMem((req.Headers.Count + 1) * sizeof(nint));
            mem.Add(hp);
            for (int i = 0; i < req.Headers.Count; ++i) Marshal.WriteIntPtr(hp, i * sizeof(nint), Str(req.Headers[i]));
            Marshal.WriteIntPtr(hp, req.Headers.Count * sizeof(nint), 0);
            fixed (byte* body = req.Body)
            {
                var d = new N.HttpDesc
                {
                    StructSize = (uint)sizeof(N.HttpDesc),
                    Method = (byte*)Str(req.Method),
                    Url = (byte*)Str(req.Url),
                    Headers = (byte**)hp,
                    Body = req.Body.Length > 0 ? body : null,
                    BodySize = (nuint)req.Body.Length,
                    Flags = req.FollowRedirects ? 1u : 0u,
                    CaFile = (byte*)Str(req.CaFile),
                    TimeoutNs = req.TimeoutNs,
                };
                nint h = 0;
                NhalException.Check(_t->Start(&d, &h));
                return new HttpResponse(_t, h);
            }
        }
        finally
        {
            foreach (var p in mem) Marshal.FreeCoTaskMem(p);
        }
    }

    /// <summary>Einfaches GET bis zum Ende, folgt Weiterleitungen (blockiert, höchstens timeoutNs).</summary>
    public (uint Status, byte[] Body) Get(string url, ulong timeoutNs)
    {
        using var r = Start(new HttpRequest(url) { FollowRedirects = true, TimeoutNs = timeoutNs });
        var body = r.ReadToEnd(timeoutNs);
        return (r.Status() ?? 0, body);
    }
}

/// <summary>Laufende Anfrage; Dispose bricht ab bzw. gibt frei.</summary>
public sealed unsafe class HttpResponse : IDisposable
{
    readonly N.NetHttpV1* _t;
    nint _h;
    internal HttpResponse(N.NetHttpV1* t, nint h) { _t = t; _h = h; }
    nint Handle => _h != 0 ? _h : throw new ObjectDisposedException(nameof(HttpResponse));

    /// <summary>Statuscode; null = Kopf noch nicht da.</summary>
    public uint? Status()
    {
        uint c = 0;
        var s = _t->GetStatus(Handle, &c);
        if (s.Code == (int)Code.Busy) return null;
        NhalException.Check(s);
        return c;
    }

    /// <summary>Kopfzeile (Groß-/Kleinschreibung egal, mehrfache mit ", "); null = fehlt.</summary>
    public string? Header(string name)
    {
        var buf = new byte[256];
        fixed (byte* n = Encoding.UTF8.GetBytes(name + "\0"))
        {
            for (;;)
            {
                nuint len = 0;
                N.Status st;
                fixed (byte* b = buf) st = _t->Header(Handle, n, b, (nuint)buf.Length, &len);
                if (st.Code == (int)Code.InvalidArgument && (int)len + 1 > buf.Length) { buf = new byte[(int)len + 1]; continue; }
                if (st.Code == (int)Code.NotFound) return null;
                NhalException.Check(st);
                return Encoding.UTF8.GetString(buf, 0, (int)len);
            }
        }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    static byte CollectHeader(nint user, byte* n, byte* v)
    {
        var list = (List<(string, string)>)GCHandle.FromIntPtr(user).Target!;
        list.Add((Marshal.PtrToStringUTF8((nint)n) ?? "", Marshal.PtrToStringUTF8((nint)v) ?? ""));
        return 1;
    }

    /// <summary>Alle Kopfzeilen (Namen klein geschrieben).</summary>
    public IReadOnlyList<(string Name, string Value)> Headers()
    {
        var list = new List<(string, string)>();
        var h = GCHandle.Alloc(list);
        try { NhalException.Check(_t->Headers(Handle, &CollectHeader, GCHandle.ToIntPtr(h))); }
        finally { h.Free(); }
        return list;
    }

    /// <summary>Nicht blockierend; 0 = Inhalt vollständig gelesen, Busy = gerade nichts.</summary>
    public int Read(Span<byte> buffer)
    {
        nuint n = 0;
        fixed (byte* p = buffer) NhalException.Check(_t->Read(Handle, p, (nuint)buffer.Length, &n));
        return (int)n;
    }

    /// <summary>Wartet auf Kopf und/oder Inhalt; Busy = Zeit um.</summary>
    public (bool Headers, bool Body) Wait(bool headers, bool body, ulong timeoutNs)
    {
        uint r = 0;
        NhalException.Check(_t->Wait(Handle, (headers ? 1u : 0u) | (body ? 2u : 0u), timeoutNs, &r));
        return ((r & 1u) != 0, (r & 2u) != 0);
    }

    /// <summary>Liest den Inhalt bis zum Ende (blockiert dafür, höchstens timeoutNs).</summary>
    public byte[] ReadToEnd(ulong timeoutNs)
    {
        var all = new MemoryStream();
        var buf = new byte[65536];
        var watch = System.Diagnostics.Stopwatch.StartNew();
        for (;;)
        {
            try
            {
                int n = Read(buf);
                if (n == 0) return all.ToArray();
                all.Write(buf, 0, n);
            }
            catch (NhalException e) when (e.Code == Code.Busy)
            {
                ulong spent = (ulong)watch.Elapsed.Ticks * 100;
                if (spent >= timeoutNs) throw;
                try { Wait(false, true, Math.Min(timeoutNs - spent, 100_000_000)); }
                catch (NhalException w) when (w.Code == Code.Busy) { }
            }
        }
    }

    public void Dispose()
    {
        if (_h != 0) _t->Close(_h);
        _h = 0;
    }
}
