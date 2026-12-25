// Rohe C-Schnittstelle (nhal_core.h und die Feature-Header der Bindings). Layout wie in C.
// Die gemeinsame Bibliothek heißt nhal_shared (CMake: -DNHAL_BUILD_SHARED=ON).
using System.Runtime.InteropServices;

namespace Nhal.Native;

[StructLayout(LayoutKind.Sequential)]
public struct Status
{
    public int Code;
    public uint Feature;
    public nint Reason;
}

[StructLayout(LayoutKind.Sequential)]
public struct Request
{
    public uint Feature;
    public uint Version;
    public int Need; // 0 = Pflicht, 1 = optional
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct Manifest
{
    public Request* Requests;
    public nuint Count;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct InitInfo
{
    public uint StructSize;
    public Manifest* Manifest;
    public nint Allocator;
}

[StructLayout(LayoutKind.Sequential)]
public struct FeatureInfo
{
    public uint Id;
    public nint Name;
    public uint Version;
    public int Support;
    [MarshalAs(UnmanagedType.U1)] public bool Active;
    public Status Status;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct TimeMonotonicV1
{
    public uint StructSize;
    public int Suspend;
    public delegate* unmanaged[Cdecl]<ulong> NowNs;
    public delegate* unmanaged[Cdecl]<ulong> ResolutionNs;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct SysInfoData
{
    public fixed byte OsName[32];
    public fixed byte OsVersion[128];
    public fixed byte Arch[16];
    public fixed byte CpuName[128];
    public uint LogicalCores;
    public uint PhysicalCores;
    public ulong MemoryBytes;
    public byte MemoryIsEstimate;
    public uint PageSize;
    public uint CacheLine;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct SysInfoV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<SysInfoData*, Status> Get;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct SysProcessV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<ulong*, Status> ResidentBytes;
}

[StructLayout(LayoutKind.Sequential)]
public struct FileStat
{
    public byte Exists;
    public byte IsDir;
    public ulong Size;
}

[StructLayout(LayoutKind.Sequential)]
public struct DirEntry
{
    public nint Name;
    public byte IsDir;
    public ulong Size;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct FsFileV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<byte*, uint, nint*, Status> Open;
    public delegate* unmanaged[Cdecl]<nint, void> Close;
    public delegate* unmanaged[Cdecl]<nint, void*, nuint, nuint*, Status> Read;
    public delegate* unmanaged[Cdecl]<nint, void*, nuint, Status> Write;
    public delegate* unmanaged[Cdecl]<nint, long, int, ulong*, Status> Seek;
    public delegate* unmanaged[Cdecl]<nint, ulong*, Status> Size;
    public delegate* unmanaged[Cdecl]<nint, Status> Sync;
    public delegate* unmanaged[Cdecl]<byte*, FileStat*, Status> Stat;
    public delegate* unmanaged[Cdecl]<byte*, delegate* unmanaged[Cdecl]<nint, DirEntry*, byte>, nint, Status> ListDir;
    public delegate* unmanaged[Cdecl]<byte*, Status> MakeDir;
    public delegate* unmanaged[Cdecl]<byte*, Status> Remove;
    public delegate* unmanaged[Cdecl]<byte*, byte*, Status> Rename;   // neu am Ende: nur, wenn StructSize es abdeckt
    // nhal_fs_file_has_ext
    public delegate* unmanaged[Cdecl]<byte*, Status> SyncDir;
    public delegate* unmanaged[Cdecl]<byte*, uint*, Status> GetMode;
    public delegate* unmanaged[Cdecl]<byte*, uint, Status> SetMode;
    public delegate* unmanaged[Cdecl]<byte*, byte*, Status> MakeLink;
    public delegate* unmanaged[Cdecl]<byte*, byte*, nuint, nuint*, Status> ReadLink;
    public delegate* unmanaged[Cdecl]<byte*, byte*, Status> IsLink;            // C bool*
    public delegate* unmanaged[Cdecl]<nint, byte, byte, Status> Lock;          // C bool, bool
    public delegate* unmanaged[Cdecl]<nint, Status> Unlock;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct Tensor
{
    public float* Data;
    public uint Rank;
    public fixed uint Shape[4];
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct TensorBasicV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<Tensor*, Tensor*, Tensor*, uint, Status> Matmul;
    public delegate* unmanaged[Cdecl]<Tensor*, Tensor*, Tensor*, Status> Add;
    public delegate* unmanaged[Cdecl]<Tensor*, Tensor*, Tensor*, Status> Mul;
    public delegate* unmanaged[Cdecl]<Tensor*, float, Tensor*, Status> Scale;
    public delegate* unmanaged[Cdecl]<Tensor*, Tensor*, Status> Relu;
    public delegate* unmanaged[Cdecl]<Tensor*, Tensor*, Status> Softmax;
    public delegate* unmanaged[Cdecl]<Tensor*, Tensor*, Status> SumLast;
    public delegate* unmanaged[Cdecl]<Tensor*, ulong> ElementCount;
    // hinten angehängt; vorhanden, wenn StructSize sie abdeckt
    public delegate* unmanaged[Cdecl]<Tensor*, Tensor*, Tensor*, Status> Sub;
    public delegate* unmanaged[Cdecl]<Tensor*, Tensor*, Tensor*, Status> Div;
    public delegate* unmanaged[Cdecl]<Tensor*, Tensor*, Status> Sigmoid;
    public delegate* unmanaged[Cdecl]<Tensor*, Tensor*, Status> Tanh;
    public delegate* unmanaged[Cdecl]<Tensor*, Tensor*, Status> Gelu;
    public delegate* unmanaged[Cdecl]<Tensor*, float, Tensor*, Status> LayerNorm;
    public delegate* unmanaged[Cdecl]<Tensor*, Tensor*, Status> MaxLast;
    public delegate* unmanaged[Cdecl]<Tensor*, Tensor*, Status> Transpose;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct TlsOptions
{
    public uint StructSize;
    public byte* CaFile;
    public byte* ServerName;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct NetTlsV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<byte*, ushort, TlsOptions*, nint*, Status> Connect;
    public delegate* unmanaged[Cdecl]<nint, Status> State;
    public delegate* unmanaged[Cdecl]<nint, void*, nuint, nuint*, Status> Send;
    public delegate* unmanaged[Cdecl]<nint, void*, nuint, nuint*, Status> Recv;
    public delegate* unmanaged[Cdecl]<nint, uint, ulong, uint*, Status> Wait;
    public delegate* unmanaged[Cdecl]<nint, uint> Version;
    public delegate* unmanaged[Cdecl]<nint, void> Close;
    /* Server, hinten angehängt */
    public delegate* unmanaged[Cdecl]<NetAddress*, uint, TlsServerOptions*, nint*, Status> Listen;
    public delegate* unmanaged[Cdecl]<nint, nint*, NetAddress*, Status> Accept;
    public delegate* unmanaged[Cdecl]<nint, ulong, Status> ListenerWait;
    public delegate* unmanaged[Cdecl]<nint, NetAddress*, Status> ListenerAddress;
    public delegate* unmanaged[Cdecl]<nint, void> ListenerClose;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct TlsServerOptions
{
    public uint StructSize;
    public byte* CertFile;
    public byte* KeyFile;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct FsAsyncReadV2
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<byte*, ulong, nuint, void*, nint, nint, ulong*, Status> Submit;
    public delegate* unmanaged[Cdecl]<nuint, nuint> Poll;
    public delegate* unmanaged[Cdecl]<void> Drain;
    public delegate* unmanaged[Cdecl]<nuint> Pending;
    public delegate* unmanaged[Cdecl]<ulong, ulong, Status> Wait;
    public delegate* unmanaged[Cdecl]<ulong, nuint*, Status> Result;
    public delegate* unmanaged[Cdecl]<uint> IoThreads;
    /* hinten angehängt; vorhanden, wenn StructSize es abdeckt */
    public delegate* unmanaged[Cdecl]<ulong, Status> Cancel;
}

[StructLayout(LayoutKind.Sequential)]
public struct NworldEntry
{
    public ulong Key;
    public ulong Offset;
    public ulong Size;
    public uint Crc32c;
    public nint Name;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct FsNworldV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<byte*, ulong> Key;
    public delegate* unmanaged[Cdecl]<uint, void*, nuint, uint> Crc32c;
    public delegate* unmanaged[Cdecl]<FsAsyncReadV2*, byte*, nint*, Status> Open;
    public delegate* unmanaged[Cdecl]<nint, Status> Status;
    public delegate* unmanaged[Cdecl]<nint, void> Close;
    public delegate* unmanaged[Cdecl]<nint, uint> Count;
    public delegate* unmanaged[Cdecl]<nint, uint, NworldEntry*, Status> EntryAt;
    public delegate* unmanaged[Cdecl]<nint, ulong, NworldEntry*, Status> Find;
    public delegate* unmanaged[Cdecl]<nint, ulong, void*, nuint, ulong*, Status> Read;
    public delegate* unmanaged[Cdecl]<nint, ulong, nuint*, Status> Result;
    public delegate* unmanaged[Cdecl]<FsFileV1*, byte*, nint*, Status> WriterCreate;
    public delegate* unmanaged[Cdecl]<nint, byte*, ulong, void*, nuint, Status> WriterAdd;
    public delegate* unmanaged[Cdecl]<nint, Status> WriterFinish;
    public delegate* unmanaged[Cdecl]<nint, void> WriterAbort;
}

[StructLayout(LayoutKind.Sequential)]
public struct TtfMetrics { public float Ascent, Descent, LineGap; }

[StructLayout(LayoutKind.Sequential)]
public struct TtfGlyphInfo { public float Advance, LeftBearing; public int X0, Y0, X1, Y1; }

[StructLayout(LayoutKind.Sequential)]
public struct TtfAxis { public uint Tag; public float Min, Def, Max; }

[StructLayout(LayoutKind.Sequential)]
public struct TtfVariation { public uint Tag; public float Value; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct TextTruetypeV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<void*, nuint, nint*, Status> Load;
    public delegate* unmanaged[Cdecl]<nint, void> Destroy;
    public delegate* unmanaged[Cdecl]<nint, float, float> ScaleForPixelHeight;
    public delegate* unmanaged[Cdecl]<nint, float, TtfMetrics*, void> Metrics;
    public delegate* unmanaged[Cdecl]<nint, uint, uint> GlyphIndex;
    public delegate* unmanaged[Cdecl]<nint, uint, float, TtfGlyphInfo*, Status> GlyphInfo;
    public delegate* unmanaged[Cdecl]<nint, uint, uint, float, float> Kerning;
    public delegate* unmanaged[Cdecl]<nint, uint, float, byte*, uint, uint, uint, Status> Rasterize;
    public nint Bake; /* braucht gfx2d-Strukturen; hier nicht verpackt */
    /* hinten angehängt; vorhanden, wenn StructSize sie abdeckt */
    public delegate* unmanaged[Cdecl]<nint, uint*, uint, void*, uint*, uint*, uint, uint*, Status> Shape;
    public delegate* unmanaged[Cdecl]<nint, TtfAxis*, uint, uint> Axes;
    public delegate* unmanaged[Cdecl]<nint, TtfVariation*, uint, Status> SetVariation;
}

public static unsafe partial class Api
{
    const string Lib = "nhal_shared";

    [LibraryImport(Lib, EntryPoint = "nhal_init")] public static partial Status Init(InitInfo* info, nint* ctx);
    [LibraryImport(Lib, EntryPoint = "nhal_shutdown")] public static partial void Shutdown(nint ctx);
    [LibraryImport(Lib, EntryPoint = "nhal_get")] public static partial nint Get(nint ctx, uint feature, uint version);
    [LibraryImport(Lib, EntryPoint = "nhal_query")] [return: MarshalAs(UnmanagedType.U1)]
    public static partial bool Query(nint ctx, uint feature, FeatureInfo* info);
    [LibraryImport(Lib, EntryPoint = "nhal_feature_name")] public static partial nint FeatureName(uint feature);
    [LibraryImport(Lib, EntryPoint = "nhal_platform_name")] public static partial nint PlatformName();
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct NetAddress
{
    public int Family; // 4 oder 6
    public fixed byte Bytes[16];
    public ushort Port;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct NetResolveV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<byte*, ushort, uint, NetAddress*, uint, uint*, Status> Resolve;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct NetSocketTcpV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<byte*, NetAddress*, Status> ParseAddress;
    public delegate* unmanaged[Cdecl]<NetAddress*, byte*, nuint, nuint> FormatAddress;
    public delegate* unmanaged[Cdecl]<NetAddress*, uint, nint*, Status> Listen;
    public delegate* unmanaged[Cdecl]<nint, nint*, NetAddress*, Status> Accept;
    public delegate* unmanaged[Cdecl]<NetAddress*, nint*, Status> Connect;
    public delegate* unmanaged[Cdecl]<nint, Status> Connected;
    public delegate* unmanaged[Cdecl]<nint, void*, nuint, nuint*, Status> Send;
    public delegate* unmanaged[Cdecl]<nint, void*, nuint, nuint*, Status> Recv;
    public delegate* unmanaged[Cdecl]<nint, Status> ShutdownSend;
    public delegate* unmanaged[Cdecl]<nint, uint, ulong, uint*, Status> Wait;
    public delegate* unmanaged[Cdecl]<nint, NetAddress*, Status> LocalAddress;
    public delegate* unmanaged[Cdecl]<nint, NetAddress*, Status> PeerAddress;
    public delegate* unmanaged[Cdecl]<nint, byte, Status> SetNodelay; // C bool
    public delegate* unmanaged[Cdecl]<nint, void> Close;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct SysShellV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<byte*, nuint, Status> ProgramDir;
    public delegate* unmanaged[Cdecl]<byte*, nuint, Status> ResourceDir;
    public delegate* unmanaged[Cdecl]<byte*, byte*, nuint, Status> UserDataDir;
    public delegate* unmanaged[Cdecl]<byte*, Status> Open;
}

[StructLayout(LayoutKind.Sequential)]
public struct UdpDatagram
{
    public byte Received;  // C bool
    public byte Truncated; // C bool
    public nuint Size;
    public NetAddress From;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct NetSocketUdpV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<byte*, NetAddress*, Status> ParseAddress;
    public delegate* unmanaged[Cdecl]<NetAddress*, byte*, nuint, nuint> FormatAddress;
    public delegate* unmanaged[Cdecl]<NetAddress*, nint*, Status> Open;
    public delegate* unmanaged[Cdecl]<nint, void> Close;
    public delegate* unmanaged[Cdecl]<nint, NetAddress*, Status> LocalAddress;
    public delegate* unmanaged[Cdecl]<nint, NetAddress*, void*, nuint, Status> SendTo;
    public delegate* unmanaged[Cdecl]<nint, void*, nuint, UdpDatagram*, Status> RecvFrom;
    public delegate* unmanaged[Cdecl]<nint, uint, byte*, Status> Wait; // byte* = C bool*
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct FsAsyncWriteV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<byte*, ulong, void*, nuint, uint, nint, nint, ulong*, Status> Submit;
    public delegate* unmanaged[Cdecl]<nuint, nuint> Poll;
    public delegate* unmanaged[Cdecl]<void> Drain;
    public delegate* unmanaged[Cdecl]<nuint> Pending;
    public delegate* unmanaged[Cdecl]<ulong, ulong, Status> Wait;
    public delegate* unmanaged[Cdecl]<ulong, nuint*, Status> Result;
    public delegate* unmanaged[Cdecl]<uint> IoThreads;
    public delegate* unmanaged[Cdecl]<ulong, Status> Cancel;
}

[StructLayout(LayoutKind.Sequential)]
public struct AudioFileInfo
{
    public int Container; // 0 unbekannt, 1 WAV, 2 Ogg, 3 MP3, 4 FLAC
    public uint SampleRate;
    public uint Channels;
    public uint BitsPerSample;
    public byte IsFloat; // C bool
    public ulong Frames;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct AudioDecodeV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<void*, nuint, AudioFileInfo*, Status> Probe;
    public delegate* unmanaged[Cdecl]<void*, nuint, float*, ulong, AudioFileInfo*, ulong*, Status> Decode;
    public delegate* unmanaged[Cdecl]<void*, nuint, AudioFileInfo*, nint*, Status> StreamOpen;
    public delegate* unmanaged[Cdecl]<nint, float*, ulong, ulong*, Status> StreamRead;
    public delegate* unmanaged[Cdecl]<nint, ulong, Status> StreamSeek;
    public delegate* unmanaged[Cdecl]<nint, ulong> StreamTell;
    public delegate* unmanaged[Cdecl]<nint, void> StreamClose;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct IpcLocalSocketV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<byte*, nint*, Status> Listen;
    public delegate* unmanaged[Cdecl]<nint, nint*, Status> Accept;
    public delegate* unmanaged[Cdecl]<byte*, nint*, Status> Connect;
    public delegate* unmanaged[Cdecl]<nint, void*, nuint, nuint*, Status> Send;
    public delegate* unmanaged[Cdecl]<nint, void*, nuint, nuint*, Status> Recv;
    public delegate* unmanaged[Cdecl]<nint, uint, ulong, uint*, Status> Wait;
    public delegate* unmanaged[Cdecl]<nint, void> Close;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct ProcDesc
{
    public uint StructSize;
    public byte* Program;
    public byte** Args;
    public byte* Cwd;
    public byte** Env;
    public uint Flags;
    public byte* StdoutFile;
    public byte* StderrFile;
    public ushort PtyCols;  // neu am Ende
    public ushort PtyRows;
}

[StructLayout(LayoutKind.Sequential)]
public struct ProcExit { public int ExitCode, Signal; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct ProcSpawnV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<ProcDesc*, nint*, Status> Spawn;
    public delegate* unmanaged[Cdecl]<nint, ulong> Pid;
    public delegate* unmanaged[Cdecl]<nint, void*, nuint, nuint*, Status> Write;
    public delegate* unmanaged[Cdecl]<nint, Status> CloseStdin;
    public delegate* unmanaged[Cdecl]<nint, int, void*, nuint, nuint*, Status> Read;
    public delegate* unmanaged[Cdecl]<nint, uint, ulong, uint*, Status> Wait;
    public delegate* unmanaged[Cdecl]<nint, ProcExit*, Status> GetStatus;
    public delegate* unmanaged[Cdecl]<nint, byte, Status> Terminate; // C bool
    public delegate* unmanaged[Cdecl]<nint, void> Close;
    public delegate* unmanaged[Cdecl]<nint, ushort, ushort, Status> Resize; // nhal_proc_has_pty
}

[StructLayout(LayoutKind.Sequential)]
public struct WsMessage
{
    public nuint Size;
    public byte Text;      // C bool
    public byte Truncated; // C bool
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct WsOptions
{
    public byte* CaFile;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct NetWebsocketV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<byte*, nint*, Status> Connect;
    public delegate* unmanaged[Cdecl]<nint, int> State;
    public delegate* unmanaged[Cdecl]<nint, void*, nuint, byte, Status> Send; // byte = C bool
    public delegate* unmanaged[Cdecl]<nint, void*, nuint, WsMessage*, Status> Recv;
    public delegate* unmanaged[Cdecl]<nint, uint, Status> Wait;
    public delegate* unmanaged[Cdecl]<nint, ushort, byte*, Status> Close;
    public delegate* unmanaged[Cdecl]<nint, ushort> CloseCode;
    public delegate* unmanaged[Cdecl]<nint, void> Destroy;
    public delegate* unmanaged[Cdecl]<byte*, WsOptions*, nint*, Status> ConnectEx;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct CrashDesc
{
    public byte* Directory;
    public byte* AppName;
    public byte* AppVersion;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct SysCrashReportV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<CrashDesc*, Status> Install;
    public delegate* unmanaged[Cdecl]<void> Uninstall;
    public delegate* unmanaged[Cdecl]<byte*, byte*, nuint, Status> WriteReport;
    public delegate* unmanaged[Cdecl]<byte*, nuint, Status> Previous;
    public delegate* unmanaged[Cdecl]<int, Status> SetCoreDump;
    public delegate* unmanaged[Cdecl]<byte*, byte*, nuint, Status> CoreDumpInfo; // byte* = C bool*
}

[StructLayout(LayoutKind.Sequential)]
public struct NhalTask
{
    public uint Index;
    public uint Generation; // 0 = ungültig (zählt als fertig)
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct ThreadSchedulerV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<delegate* unmanaged[Cdecl]<nint, void>, nint, int, NhalTask*, uint, NhalTask*, Status> Submit;
    public delegate* unmanaged[Cdecl]<NhalTask, byte> IsDone; // C bool
    public delegate* unmanaged[Cdecl]<NhalTask, void> Wait;
    public delegate* unmanaged[Cdecl]<void> WaitAll;
    public delegate* unmanaged[Cdecl]<uint> WorkerCount;
    public delegate* unmanaged[Cdecl]<uint> Capacity;
}

[StructLayout(LayoutKind.Sequential)]
public struct KeyEventRaw { public int Key; public uint Mods; public byte Repeat; public uint Native; }

[StructLayout(LayoutKind.Sequential)]
public struct TextEventRaw { public nint Text; public int Cursor; public int SelectionLength; }

[StructLayout(LayoutKind.Sequential)]
public struct MouseEventRaw { public float X, Y, Dx, Dy; public int Button; public uint Buttons, Clicks, Mods; }

[StructLayout(LayoutKind.Sequential)]
public struct WheelEventRaw { public float Dx, Dy; public byte Precise; public uint Mods; public float X, Y; }

[StructLayout(LayoutKind.Sequential)]
public struct ResizeEventRaw { public uint Width, Height, PixelWidth, PixelHeight; public float Scale; }

[StructLayout(LayoutKind.Sequential)]
public struct DropEventRaw { public nint Path; public float X, Y; public uint Index, Count; }

[StructLayout(LayoutKind.Sequential)]
public struct TouchEventRaw { public ulong Id; public int Phase; public float X, Y, Pressure; }

[StructLayout(LayoutKind.Sequential)]
public struct PenEventRaw
{
    public ulong Id; public int Phase; public float X, Y, Pressure, TiltX, TiltY;
    public byte Eraser, Contact; public uint Buttons;
}

// Union wie in C: Art, Fenster, Zeit, synthetic, dann die Nutzdaten ab Byte 24.
[StructLayout(LayoutKind.Explicit, Size = 64)]
public struct InputEvent
{
    [FieldOffset(0)] public int Type;
    [FieldOffset(4)] public uint Window;
    [FieldOffset(8)] public double Time;
    [FieldOffset(16)] public byte Synthetic;
    [FieldOffset(24)] public KeyEventRaw Key;
    [FieldOffset(24)] public TextEventRaw Text;
    [FieldOffset(24)] public MouseEventRaw Mouse;
    [FieldOffset(24)] public WheelEventRaw Wheel;
    [FieldOffset(24)] public ResizeEventRaw Resize;
    [FieldOffset(24)] public DropEventRaw Drop;
    [FieldOffset(24)] public TouchEventRaw Touch;
    [FieldOffset(24)] public PenEventRaw Pen;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct WindowDesc { public byte* Title; public uint Width, Height, Flags; public byte* Canvas; }

[StructLayout(LayoutKind.Sequential)]
public struct WindowSizeRaw { public uint Width, Height, PixelWidth, PixelHeight; public float Scale; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct WindowBasicV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<WindowDesc*, uint*, Status> Create;
    public delegate* unmanaged[Cdecl]<uint, void> Destroy;
    public delegate* unmanaged[Cdecl]<uint, byte, Status> Show;
    public delegate* unmanaged[Cdecl]<uint, byte*, Status> SetTitle;
    public delegate* unmanaged[Cdecl]<uint, uint, uint, Status> SetSize;
    public delegate* unmanaged[Cdecl]<uint, WindowSizeRaw*, Status> Size;
    public delegate* unmanaged[Cdecl]<uint, WindowNative*, Status> Native; // nur intern für gfx-Oberflächen, nie öffentlich
    public delegate* unmanaged[Cdecl]<uint, byte> Focused;
    public delegate* unmanaged[Cdecl]<void> PollEvents;
    public delegate* unmanaged[Cdecl]<uint, byte> WaitEvents;
    public delegate* unmanaged[Cdecl]<InputEvent*, byte> NextEvent;
    public delegate* unmanaged[Cdecl]<ulong> DroppedEvents;
    public delegate* unmanaged[Cdecl]<uint, byte, Status> TextInput;
    public delegate* unmanaged[Cdecl]<uint, byte, Status> SetCursorVisible;
    public delegate* unmanaged[Cdecl]<InputEvent*, Status> PushEvent;
    public delegate* unmanaged[Cdecl]<uint, int, byte, uint, Status> InjectKey;
    public delegate* unmanaged[Cdecl]<delegate* unmanaged[Cdecl]<nint, byte>, nint, nint, Status> Run;
    public delegate* unmanaged[Cdecl]<uint, byte, Status> SetRelativeMouse;   // neu am Ende: nur, wenn StructSize es abdeckt
    public delegate* unmanaged[Cdecl]<uint, byte, Status> SetFullscreen;
    public delegate* unmanaged[Cdecl]<uint, byte> Fullscreen;
    public delegate* unmanaged[Cdecl]<uint, Status> Raise;
    public delegate* unmanaged[Cdecl]<uint, int, int, Status> SetPosition;
    public delegate* unmanaged[Cdecl]<uint, int, int, uint, uint, Status> SetTextInputRect;
    public delegate* unmanaged[Cdecl]<uint, int, Status> SetCursor;
    public delegate* unmanaged[Cdecl]<byte*, Status> SetClipboardText;
    public delegate* unmanaged[Cdecl]<byte*, nuint, nuint*, Status> ClipboardText;
    public delegate* unmanaged[Cdecl]<uint, int, Status> SetState;
    public delegate* unmanaged[Cdecl]<uint, int> State;
    public delegate* unmanaged[Cdecl]<int, byte*, nuint, nuint*, Status> KeyName;
}

[StructLayout(LayoutKind.Sequential)]
public struct TouchPointRaw { public ulong Id; public float X, Y, Pressure; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct InputStateV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<void> BeginFrame;
    public delegate* unmanaged[Cdecl]<InputEvent*, void> Feed;
    public delegate* unmanaged[Cdecl]<void> Reset;
    public delegate* unmanaged[Cdecl]<uint, void> FilterWindow;
    public delegate* unmanaged[Cdecl]<int, byte> KeyDown;
    public delegate* unmanaged[Cdecl]<int, byte> KeyPressed;
    public delegate* unmanaged[Cdecl]<int, byte> KeyReleased;
    public delegate* unmanaged[Cdecl]<uint> Mods;
    public delegate* unmanaged[Cdecl]<int, byte> MouseDown;
    public delegate* unmanaged[Cdecl]<int, byte> MousePressed;
    public delegate* unmanaged[Cdecl]<int, byte> MouseReleased;
    public delegate* unmanaged[Cdecl]<int, uint> MouseClicks;
    public delegate* unmanaged[Cdecl]<float*, float*, void> MousePosition;
    public delegate* unmanaged[Cdecl]<float*, float*, void> MouseDelta;
    public delegate* unmanaged[Cdecl]<float*, float*, void> Wheel;
    public delegate* unmanaged[Cdecl]<byte> MouseInside;
    public delegate* unmanaged[Cdecl]<byte*> Text;
    public delegate* unmanaged[Cdecl]<uint> TouchCount;
    public delegate* unmanaged[Cdecl]<uint, TouchPointRaw*, byte> TouchAt;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct GamepadStateRaw
{
    public byte Connected, StandardMapping;
    public uint Buttons;
    public fixed float Axes[6];
    public fixed byte Name[64];
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct InputGamepadV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<void> Poll;
    public delegate* unmanaged[Cdecl]<uint, GamepadStateRaw*, byte> State;
    public delegate* unmanaged[Cdecl]<uint> ConnectedCount;
    public delegate* unmanaged[Cdecl]<uint, uint> Features;
    public delegate* unmanaged[Cdecl]<uint, float, float, uint, Status> Rumble;
    public delegate* unmanaged[Cdecl]<uint, byte, float, float, Status> TriggerResistance;
}

[StructLayout(LayoutKind.Sequential)]
public struct ActionBinding { public int Kind; public uint Code; public float Scale, Deadzone; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct InputActionsV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<byte*, int> Define;
    public delegate* unmanaged[Cdecl]<byte*, int> Find;
    public delegate* unmanaged[Cdecl]<int, ActionBinding*, Status> Bind;
    public delegate* unmanaged[Cdecl]<int, void> UnbindAll;
    public delegate* unmanaged[Cdecl]<void> Clear;
    public delegate* unmanaged[Cdecl]<Status> LoadDefault;
    public delegate* unmanaged[Cdecl]<InputStateV1*, InputGamepadV1*, uint, void> Update;
    public delegate* unmanaged[Cdecl]<int, float> Value;
    public delegate* unmanaged[Cdecl]<int, byte> Down;
    public delegate* unmanaged[Cdecl]<int, byte> Pressed;
    public delegate* unmanaged[Cdecl]<int, byte> Released;
    public delegate* unmanaged[Cdecl]<uint> Count;
    public delegate* unmanaged[Cdecl]<int, byte*> Name;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct AudioConfig
{
    public uint SampleRate, Channels, FramesPerBuffer;
    public delegate* unmanaged[Cdecl]<nint, float*, uint, uint, void> Render;
    public nint User;
}

[StructLayout(LayoutKind.Sequential)]
public struct AudioFormatRaw { public uint SampleRate, Channels, FramesPerBuffer; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct AudioOutputV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<AudioConfig*, nint*, AudioFormatRaw*, Status> Open;
    public delegate* unmanaged[Cdecl]<nint, void> Close;
    public delegate* unmanaged[Cdecl]<nint, Status> Start;
    public delegate* unmanaged[Cdecl]<nint, Status> Stop;
    public delegate* unmanaged[Cdecl]<nint, int> State;
    public delegate* unmanaged[Cdecl]<nint, ulong> FramesRendered;
}

// audio.input v1
[StructLayout(LayoutKind.Sequential)]
public unsafe struct AudioInputDevice
{
    public fixed byte Id[256];
    public fixed byte Name[256];
    public byte IsDefault;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct AudioInputConfig
{
    public uint StructSize, SampleRate, Channels, BufferFrames;
    public byte* DeviceId;
}

[StructLayout(LayoutKind.Sequential)]
public struct AudioInputFormat { public uint SampleRate, Channels, BufferFrames; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct AudioInputV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<int> Permission;
    public delegate* unmanaged[Cdecl]<Status> RequestPermission;
    public delegate* unmanaged[Cdecl]<AudioInputDevice*, uint, uint*, Status> Devices;
    public delegate* unmanaged[Cdecl]<AudioInputConfig*, nint*, AudioInputFormat*, Status> Open;
    public delegate* unmanaged[Cdecl]<nint, void> Close;
    public delegate* unmanaged[Cdecl]<nint, Status> Start;
    public delegate* unmanaged[Cdecl]<nint, Status> Stop;
    public delegate* unmanaged[Cdecl]<nint, int> State;
    public delegate* unmanaged[Cdecl]<nint, uint> Available;
    public delegate* unmanaged[Cdecl]<nint, float*, uint, uint> Read;
    public delegate* unmanaged[Cdecl]<nint, ulong> Dropped;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct AudioSound { public float* Samples; public uint Frames, Channels, SampleRate; }

[StructLayout(LayoutKind.Sequential)]
public struct MixerDesc { public uint SampleRate, Channels, MaxVoices, Buses; }

[StructLayout(LayoutKind.Sequential)]
public struct PlayDesc { public uint Bus; public float Volume, Pan, Pitch; public byte Loop; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct AudioMixerV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<MixerDesc*, nint*, Status> Create;
    public delegate* unmanaged[Cdecl]<nint, void> Destroy;
    public delegate* unmanaged[Cdecl]<nint, AudioSound*, PlayDesc*, uint*, Status> Play;
    public delegate* unmanaged[Cdecl]<nint, uint, Status> VoiceStop;
    public delegate* unmanaged[Cdecl]<nint, uint, float, float, float, Status> VoiceSet;
    public delegate* unmanaged[Cdecl]<nint, uint, byte> VoicePlaying;
    public delegate* unmanaged[Cdecl]<nint, uint, float, Status> BusSetVolume;
    public delegate* unmanaged[Cdecl]<nint, uint, int, float, float, Status> BusSetFilter;
    public delegate* unmanaged[Cdecl]<nint, uint, uint, Status> BusSetParent;
    public delegate* unmanaged[Cdecl]<nint, float*, uint, void> Render;
    public delegate* unmanaged[Cdecl]<nint, uint> VoicesActive;
    public delegate* unmanaged[Cdecl]<nint, uint, uint, PlayDesc*, uint*, Status> StreamPlay;
    public delegate* unmanaged[Cdecl]<nint, uint, float*, uint, Status> StreamQueue;
    public delegate* unmanaged[Cdecl]<nint, uint, uint> StreamPlayed;
    public delegate* unmanaged[Cdecl]<nint, uint, float, float, float, Status> BusSetReverb;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct GfxInfo
{
    public byte* Backend;
    public fixed byte DeviceName[128];
    public int ShaderLanguage;
    public byte UnifiedMemory, PersistentMapping, BlockingWait, TimestampQueries, IndirectFirstInstance;
    public double TimestampPeriod;
    public uint MaxTextureSize;
    public ulong MaxBufferSize;
    public uint MaxColorTargets, MaxColorBytesPerSample, MaxSampledTexturesPerStage, MaxSamplersPerStage,
                MaxStorageBuffersPerStage, MaxUniformBuffersPerStage;
}

[StructLayout(LayoutKind.Sequential)]
public struct GfxBufferDesc { public ulong Size; public uint Usage; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct GfxShaderDesc { public byte* Msl, Wgsl, Hlsl; public void* Spirv; public nuint SpirvSize; public byte* Glsl; }

[StructLayout(LayoutKind.Sequential)]
public struct GfxBindingDesc { public uint Slot; public int Kind; public uint Stages; public int StorageFormat, Dimension; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct GfxComputePipelineDesc
{
    public nint Shader;
    public byte* Entry;
    public uint BindingCount;
    public GfxBindingDesc* Bindings;
    public nint Group0, Group1, Group2;
    public uint ConstantsSize;
    public fixed uint WorkgroupSize[3];
}

// gfx.device v2
[StructLayout(LayoutKind.Sequential)]
public unsafe struct GfxDeviceV2
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<Status> Ready;
    public delegate* unmanaged[Cdecl]<void> Poll;
    public delegate* unmanaged[Cdecl]<GfxInfo*, void> Info;
    public delegate* unmanaged[Cdecl]<byte*, nuint, byte> TakeError;
    public delegate* unmanaged[Cdecl]<GfxBufferDesc*, void*, nint*, Status> BufferCreate;
    public delegate* unmanaged[Cdecl]<nint, void> BufferDestroy;
    public delegate* unmanaged[Cdecl]<nint, ulong, void*, ulong, Status> BufferWrite;
    public delegate* unmanaged[Cdecl]<nint, ulong, ulong, void*, delegate* unmanaged[Cdecl]<nint, Status, void>, nint, Status> BufferRead;
    public delegate* unmanaged[Cdecl]<nint, void*> BufferMapped;
    public delegate* unmanaged[Cdecl]<GfxTextureDesc*, nint*, Status> TextureCreate;
    public delegate* unmanaged[Cdecl]<nint, void> TextureDestroy;
    public delegate* unmanaged[Cdecl]<nint, void*, uint, Status> TextureWrite;
    public delegate* unmanaged[Cdecl]<GfxSamplerDesc*, nint*, Status> SamplerCreate;
    public delegate* unmanaged[Cdecl]<nint, void> SamplerDestroy;
    public delegate* unmanaged[Cdecl]<GfxShaderDesc*, nint*, Status> ShaderCreate;
    public delegate* unmanaged[Cdecl]<nint, void> ShaderDestroy;
    public delegate* unmanaged[Cdecl]<GfxGroupLayoutDesc*, nint*, Status> GroupLayoutCreate;
    public delegate* unmanaged[Cdecl]<nint, void> GroupLayoutDestroy;
    public delegate* unmanaged[Cdecl]<GfxGroupDesc*, nint*, Status> GroupCreate;
    public delegate* unmanaged[Cdecl]<nint, void> GroupDestroy;
    public delegate* unmanaged[Cdecl]<GfxRenderPipelineDesc*, nint*, Status> RenderPipelineCreate;
    public delegate* unmanaged[Cdecl]<GfxComputePipelineDesc*, nint*, Status> ComputePipelineCreate;
    public delegate* unmanaged[Cdecl]<nint, void> PipelineDestroy;
    public delegate* unmanaged[Cdecl]<GfxQuerySetDesc*, nint*, Status> QuerySetCreate;
    public delegate* unmanaged[Cdecl]<nint, void> QuerySetDestroy;
    public delegate* unmanaged[Cdecl]<nint*, Status> CommandsBegin;
    public delegate* unmanaged[Cdecl]<nint, ulong*, Status> CommandsSubmit;
    public delegate* unmanaged[Cdecl]<ulong> Completed;
    public delegate* unmanaged[Cdecl]<ulong, ulong, Status> Wait;
    public delegate* unmanaged[Cdecl]<nint, nint, ulong, nint, ulong, ulong, void> CommandsCopyBuffer;
    public delegate* unmanaged[Cdecl]<nint, nint, nint, ulong, uint, void> CommandsCopyTextureToBuffer;
    public delegate* unmanaged[Cdecl]<nint, nint, uint, uint, nint, ulong, void> CommandsResolveQueries;
    public delegate* unmanaged[Cdecl]<nint, GfxRenderPassDesc*, nint> RenderPassBegin;
    public delegate* unmanaged[Cdecl]<nint, void*, nint> ComputePassBegin;
    public delegate* unmanaged[Cdecl]<nint, void> PassEnd;
    public delegate* unmanaged[Cdecl]<nint, nint, void> PassSetPipeline;
    public delegate* unmanaged[Cdecl]<nint, uint, nint, ulong, ulong, void> PassSetBuffer;
    public delegate* unmanaged[Cdecl]<nint, uint, nint, void> PassSetTexture;
    public delegate* unmanaged[Cdecl]<nint, uint, nint, void> PassSetSampler;
    public delegate* unmanaged[Cdecl]<nint, uint, nint, void> PassSetGroup;
    public delegate* unmanaged[Cdecl]<nint, void*, uint, void> PassSetConstants;
    public delegate* unmanaged[Cdecl]<nint, uint, nint, ulong, void> PassSetVertexBuffer;
    public delegate* unmanaged[Cdecl]<nint, nint, int, ulong, void> PassSetIndexBuffer;
    public delegate* unmanaged[Cdecl]<nint, float, float, float, float, void> PassSetViewport;
    public delegate* unmanaged[Cdecl]<nint, uint, uint, uint, uint, void> PassSetScissor;
    public delegate* unmanaged[Cdecl]<nint, uint, uint, uint, uint, void> PassDraw;
    public delegate* unmanaged[Cdecl]<nint, uint, uint, uint, int, uint, void> PassDrawIndexed;
    public delegate* unmanaged[Cdecl]<nint, nint, ulong, void> PassDrawIndirect;
    public delegate* unmanaged[Cdecl]<nint, nint, ulong, void> PassDrawIndexedIndirect;
    public delegate* unmanaged[Cdecl]<nint, uint, uint, uint, void> PassDispatch;
    public delegate* unmanaged[Cdecl]<nint, nint, ulong, void> PassDispatchIndirect;
    public delegate* unmanaged[Cdecl]<nint, uint, void> PassBeginOcclusion;
    public delegate* unmanaged[Cdecl]<nint, void> PassEndOcclusion;
    public delegate* unmanaged[Cdecl]<GfxSurfaceDesc*, nint*, Status> SurfaceCreate;
    public delegate* unmanaged[Cdecl]<nint, void> SurfaceDestroy;
    public delegate* unmanaged[Cdecl]<nint, uint, uint, byte, Status> SurfaceConfigure;
    public delegate* unmanaged[Cdecl]<nint, int> SurfaceFormat;
    public delegate* unmanaged[Cdecl]<nint, nint*, Status> SurfaceAcquire;
    public delegate* unmanaged[Cdecl]<nint, Status> SurfacePresent;
    public delegate* unmanaged[Cdecl]<nint, GfxViewDesc*, nint*, Status> TextureViewCreate;
    public delegate* unmanaged[Cdecl]<nint, uint, uint, void*, uint, Status> TextureWriteLevel;
    public delegate* unmanaged[Cdecl]<nint, uint, void> PassSetStencilReference;
    public delegate* unmanaged[Cdecl]<nint, void> PassBarrier;
    public delegate* unmanaged[Cdecl]<nint*, Status> FenceCreate;
    public delegate* unmanaged[Cdecl]<nint, void> FenceDestroy;
    public delegate* unmanaged[Cdecl]<nint, nint, void> CommandsSignalFence;
    public delegate* unmanaged[Cdecl]<nint, Status> FenceStatus;
    public delegate* unmanaged[Cdecl]<nint, ulong, Status> FenceWait;
    public delegate* unmanaged[Cdecl]<nint, void> FenceReset;
    public delegate* unmanaged[Cdecl]<uint*, nint*, Status> GroupPoolCreate;
    public delegate* unmanaged[Cdecl]<nint, void> GroupPoolReset;
    public delegate* unmanaged[Cdecl]<nint, void> GroupPoolDestroy;
    public delegate* unmanaged[Cdecl]<nint, GfxSurfaceConfig*, Status> SurfaceConfigureEx;
    public delegate* unmanaged[Cdecl]<nint, nint> SurfaceDepth;
    public delegate* unmanaged[Cdecl]<nint, nint, void> CommandsGenerateMipmaps;
    public delegate* unmanaged[Cdecl]<uint> DepthResolveSupport;
    public delegate* unmanaged[Cdecl]<int, uint> FormatSupport;
    public delegate* unmanaged[Cdecl]<nint, uint> SurfaceColorSpaces;
    public delegate* unmanaged[Cdecl]<nint, float> SurfaceHeadroom;
    public delegate* unmanaged[Cdecl]<nint, float> SurfacePotentialHeadroom;
}

// compute.tensor_gpu v1
[StructLayout(LayoutKind.Sequential)]
public unsafe struct TensorGpuV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<GfxDeviceV2*, nint*, Status> Create;
    public delegate* unmanaged[Cdecl]<nint, void> Destroy;
    public delegate* unmanaged[Cdecl]<nint, uint, uint*, float*, nint*, Status> TensorCreate;
    public delegate* unmanaged[Cdecl]<nint, void> TensorDestroy;
    public delegate* unmanaged[Cdecl]<nint, ulong> ElementCount;
    public delegate* unmanaged[Cdecl]<nint, float*, Status> Upload;
    public delegate* unmanaged[Cdecl]<nint, float*, delegate* unmanaged[Cdecl]<nint, Status, void>, nint, Status> Download;
    public delegate* unmanaged[Cdecl]<nint, nint, nint, nint, nint, uint, Status> Matmul;
    public delegate* unmanaged[Cdecl]<nint, nint, nint, nint, nint, Status> Add, Mul;
    public delegate* unmanaged[Cdecl]<nint, nint, nint, float, nint, Status> Scale;
    public delegate* unmanaged[Cdecl]<nint, nint, nint, nint, Status> Relu, Softmax, SumLast;
    public delegate* unmanaged[Cdecl]<nint, nint, nint, nint, nint, Status> Sub, Div;
    public delegate* unmanaged[Cdecl]<nint, nint, nint, nint, Status> Sigmoid, Tanh, Gelu;
    public delegate* unmanaged[Cdecl]<nint, nint, nint, float, nint, Status> LayerNorm;
    public delegate* unmanaged[Cdecl]<nint, nint, nint, nint, Status> MaxLast, Transpose;
}

[StructLayout(LayoutKind.Sequential)]
public struct GfxTextureDesc { public uint Width, Height; public int Format; public uint Usage, SampleCount, MipLevels, ArrayLayers; public int Dimension; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct GfxColorAttachment { public nint Texture, Resolve; public int Load, Store; public fixed float ClearColor[4]; }

[StructLayout(LayoutKind.Sequential)]
public struct GfxRenderPassDesc
{
    public uint ColorCount;
    public GfxColorAttachment Color0, Color1, Color2, Color3, Color4, Color5, Color6, Color7;
    public nint Depth;
    public int DepthLoad, DepthStore;
    public float ClearDepth;
    public nint Occlusion, TsSet;
    public uint TsBegin, TsEnd;
    public int StencilLoad, StencilStore;
    public uint ClearStencil;
    public nint DepthResolve;
    public int DepthResolveMode, StencilResolveMode;
}

// gfx2d.batch v1
[StructLayout(LayoutKind.Sequential)]
public struct Gfx2dDesc { public int ColorFormat; public uint SampleCount; public int Filter; public uint MaxVertices, MaxIndices; }

[StructLayout(LayoutKind.Sequential)]
public struct Gfx2dSprite { public float X, Y, W, H, U, V, Uw, Vh, Rotation, OriginX, OriginY; public uint Color; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct Gfx2dTilemap
{
    public nint Atlas;
    public uint AtlasColumns, AtlasRows;
    public ushort* Tiles;
    public uint MapWidth, MapHeight;
    public float X, Y, TileWidth, TileHeight;
    public uint Color;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct Gfx2dFontDesc { public nint Atlas; public uint AtlasWidth, AtlasHeight; public Nhal.Glyph* Glyphs; public uint GlyphCount, LineHeight; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct Gfx2dBatchV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<GfxDeviceV2*, Gfx2dDesc*, nint*, Status> Create;
    public delegate* unmanaged[Cdecl]<nint, void> Destroy;
    public delegate* unmanaged[Cdecl]<nint, uint, uint, void> Begin;
    public delegate* unmanaged[Cdecl]<nint, nint, Status> End;
    public delegate* unmanaged[Cdecl]<nint, Nhal.Rect2d*, void> SetClip;
    public delegate* unmanaged[Cdecl]<nint, float, float, float, float, uint, void> Rect;
    public delegate* unmanaged[Cdecl]<nint, nint, Gfx2dSprite*, void> Sprite;
    public delegate* unmanaged[Cdecl]<nint, Gfx2dTilemap*, void> Tilemap;
    public delegate* unmanaged[Cdecl]<nint, nint, Nhal.Vertex2d*, uint, uint*, uint, void> Triangles;
    public delegate* unmanaged[Cdecl]<nint, nint> FontBuiltin;
    public delegate* unmanaged[Cdecl]<nint, Gfx2dFontDesc*, nint*, Status> FontCreate;
    public delegate* unmanaged[Cdecl]<nint, nint, void> FontDestroy;
    public delegate* unmanaged[Cdecl]<nint, nint, float, float, float, uint, byte*, float> Text;
    public delegate* unmanaged[Cdecl]<nint, nint, float, byte*, float*, float> Measure;
}

// ui.basic v1
[StructLayout(LayoutKind.Sequential)]
public unsafe struct UiInput { public float Width, Height, MouseX, MouseY; public uint MouseButtons, Keys; public byte* Text; public float Wheel; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct UiDesc { public Gfx2dBatchV1* Gfx2d; public nint Batch; public Nhal.UiStyle* Style; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct UiBasicV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<UiDesc*, nint*, Status> Create;
    public delegate* unmanaged[Cdecl]<nint, void> Destroy;
    public delegate* unmanaged[Cdecl]<Nhal.UiStyle*, void> DefaultStyle;
    public delegate* unmanaged[Cdecl]<nint, Nhal.UiStyle*, void> SetStyle;
    public delegate* unmanaged[Cdecl]<nint, UiInput*, void> BeginFrame;
    public delegate* unmanaged[Cdecl]<nint, void> EndFrame;
    public delegate* unmanaged[Cdecl]<nint, byte> WantMouse, WantKeyboard;
    public delegate* unmanaged[Cdecl]<nint, byte*, Nhal.Rect2d*, uint, void> WindowBegin;
    public delegate* unmanaged[Cdecl]<nint, void> WindowEnd;
    public delegate* unmanaged[Cdecl]<nint, byte*, void> Label;
    public delegate* unmanaged[Cdecl]<nint, byte*, byte> Button;
    public delegate* unmanaged[Cdecl]<nint, byte*, byte*, byte> Checkbox;
    public delegate* unmanaged[Cdecl]<nint, byte*, int*, int, byte> Radio;
    public delegate* unmanaged[Cdecl]<nint, byte*, float*, float, float, byte> Slider;
    public delegate* unmanaged[Cdecl]<nint, byte*, byte*, nuint, byte> TextInput;
    public delegate* unmanaged[Cdecl]<nint, float, byte*, void> Progress;
    public delegate* unmanaged[Cdecl]<nint, void> Separator, SameLine;
    public delegate* unmanaged[Cdecl]<nint, Nhal.Rect2d> LastItem;
    public delegate* unmanaged[Cdecl]<nint, byte*, byte**, int, int*, int, byte> Listbox;
    public delegate* unmanaged[Cdecl]<nint, byte*, uint, byte> TreeNode;
    public delegate* unmanaged[Cdecl]<nint, void> TreePop;
    public delegate* unmanaged[Cdecl]<nint, byte*, byte, byte> Selectable;
    public delegate* unmanaged[Cdecl]<nint, byte*, int, float*, void> TableBegin;
    public delegate* unmanaged[Cdecl]<nint, byte**, void> TableHeader;
    public delegate* unmanaged[Cdecl]<nint, void> TableNextColumn, TableEnd;
    public delegate* unmanaged[Cdecl]<nint, nint, float, void> SetFont;
    public delegate* unmanaged[Cdecl]<nint, Nhal.Rect2d*, byte> TextCursor;
}

[StructLayout(LayoutKind.Sequential)]
public struct WindowNative { public int Kind; public nint Handle; }

[StructLayout(LayoutKind.Sequential)]
public struct GfxSurfaceDesc { public int Kind; public nint Handle; }

/// <summary>handle für NHAL_GFX_SURFACE_WINDOW (Art 7): Fenster-Tabelle und ID.</summary>
[StructLayout(LayoutKind.Sequential)]
public unsafe struct GfxWindowRef { public WindowBasicV1* Windows; public uint Window; }

[StructLayout(LayoutKind.Sequential)]
public struct GfxSurfaceConfig { public uint StructSize, Width, Height; public byte Vsync, Srgb; public int DepthFormat, ColorSpace; }

[StructLayout(LayoutKind.Sequential)]
public struct GfxSamplerDesc { public int Filter, Address, MipFilter; public byte CompareEnable; public int Compare; public uint MaxAnisotropy; }

[StructLayout(LayoutKind.Sequential)]
public struct GfxVertexAttribute { public int Format; public uint Offset, Location; }

[StructLayout(LayoutKind.Sequential)]
public struct GfxVertexBufferLayout
{
    public uint Stride;
    public byte PerInstance;
    public uint AttributeCount;
    public GfxVertexAttribute A0, A1, A2, A3, A4, A5, A6, A7;
}

[StructLayout(LayoutKind.Sequential)]
public struct GfxColorTarget { public int Format, Blend; public uint WriteMask; }

[StructLayout(LayoutKind.Sequential)]
public struct GfxStencilFace { public int Compare, FailOp, DepthFailOp, PassOp; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct GfxRenderPipelineDesc
{
    public nint Shader;
    public byte* VertexEntry, FragmentEntry;
    public uint VertexBufferCount;
    public GfxVertexBufferLayout* VertexBuffers;
    public uint BindingCount;
    public GfxBindingDesc* Bindings;
    public nint Group0, Group1, Group2;
    public uint ConstantsSize, ColorCount;
    public GfxColorTarget Color0, Color1, Color2, Color3, Color4, Color5, Color6, Color7;
    public int DepthFormat;
    public byte DepthTest, DepthWrite;
    public int DepthCompare, Topology, Cull, FrontFace;
    public uint SampleCount;
    public byte StencilTest;
    public GfxStencilFace StencilFront, StencilBack;
    public uint StencilReadMask, StencilWriteMask;
    public int DepthBias;
    public float DepthBiasSlope, DepthBiasClamp;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct GfxGroupLayoutDesc { public uint BindingCount; public GfxBindingDesc* Bindings; }

[StructLayout(LayoutKind.Sequential)]
public struct GfxGroupEntry { public uint Slot; public nint Buffer; public ulong Offset, Size; public nint Texture, Sampler; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct GfxGroupDesc { public nint Layout; public uint EntryCount; public GfxGroupEntry* Entries; public nint Pool; }

[StructLayout(LayoutKind.Sequential)]
public struct GfxViewDesc { public int Format, Dimension; public uint BaseMip, MipCount, BaseLayer, LayerCount; }

[StructLayout(LayoutKind.Sequential)]
public struct GfxQuerySetDesc { public int Kind; public uint Count; }

[StructLayout(LayoutKind.Sequential)]
public struct GfxComputePassDesc { public nint TsSet; public uint TsBegin, TsEnd; public byte ManualBarriers; }

// gfx.allocator v1
[StructLayout(LayoutKind.Sequential)]
public struct GfxRange { public nint Buffer; public ulong Offset, Size; public uint Id; }

[StructLayout(LayoutKind.Sequential)]
public struct GfxHeapDesc { public ulong BlockSize; public uint Usage, MaxBlocks; }

[StructLayout(LayoutKind.Sequential)]
public struct GfxRingDesc { public ulong Size; public uint Usage; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct GfxAllocatorV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<GfxDeviceV2*, GfxHeapDesc*, nint*, Status> HeapCreate;
    public delegate* unmanaged[Cdecl]<nint, void> HeapDestroy;
    public delegate* unmanaged[Cdecl]<nint, ulong, ulong, GfxRange*, Status> HeapAlloc;
    public delegate* unmanaged[Cdecl]<nint, GfxRange*, void> HeapFree;
    public delegate* unmanaged[Cdecl]<nint, GfxRange*, ulong, void> HeapFreeAfter;
    public delegate* unmanaged[Cdecl]<nint, Nhal.HeapStats*, void> HeapStats;
    public delegate* unmanaged[Cdecl]<GfxDeviceV2*, GfxRingDesc*, nint*, Status> RingCreate;
    public delegate* unmanaged[Cdecl]<nint, void> RingDestroy;
    public delegate* unmanaged[Cdecl]<nint, ulong, ulong, GfxRange*, Status> RingAlloc;
    public delegate* unmanaged[Cdecl]<nint, ulong, void> RingEndFrame;
    public delegate* unmanaged[Cdecl]<nint, ulong> RingUsed;
}

// gfx.mesh_shader v1
[StructLayout(LayoutKind.Sequential)]
public unsafe struct GfxMeshPipelineDesc
{
    public nint Shader;
    public byte* ObjectEntry, MeshEntry, FragmentEntry;
    public uint BindingCount;
    public GfxBindingDesc* Bindings;
    public nint Group0, Group1, Group2;
    public uint ConstantsSize, ColorCount;
    public GfxColorTarget Color0, Color1, Color2, Color3, Color4, Color5, Color6, Color7;
    public int DepthFormat;
    public byte DepthTest, DepthWrite;
    public int DepthCompare, Cull, FrontFace;
    public uint SampleCount;
    public uint ObjectThreadsX, ObjectThreadsY, ObjectThreadsZ;
    public uint MeshThreadsX, MeshThreadsY, MeshThreadsZ;
    public uint PayloadBytes;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct GfxBufferAddressV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<nint, ulong> Address;
    public delegate* unmanaged[Cdecl]<nint, nint, byte, void> PassUse;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct GfxMeshShaderV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<GfxMeshPipelineDesc*, nint*, Status> PipelineCreate;
    public delegate* unmanaged[Cdecl]<nint, uint, uint, uint, void> Draw;
}

// gfx.raytracing v1
[StructLayout(LayoutKind.Sequential)]
public struct GfxBlasDesc
{
    public nint Vertices;
    public ulong VertexOffset;
    public uint VertexStride, VertexCount;
    public nint Indices;
    public ulong IndexOffset;
    public int IndexFormat;
    public uint TriangleCount;
    public byte Opaque, AllowUpdate;
    public nint Aabbs;
    public ulong AabbOffset;
    public uint AabbStride, AabbCount;
}

[StructLayout(LayoutKind.Sequential)]
public struct GfxTlasDesc { public uint MaxInstances; public byte AllowUpdate; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct GfxInstance { public nint Blas; public fixed float Transform[12]; public uint Mask; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct GfxTlasBuild { public uint StructSize; public GfxInstance* Instances; public uint Count; public uint* InstanceIds; public byte Refit; }

[StructLayout(LayoutKind.Sequential)]
public unsafe struct GfxRaytracingV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<GfxBlasDesc*, nint*, Status> BlasCreate;
    public delegate* unmanaged[Cdecl]<GfxTlasDesc*, nint*, Status> TlasCreate;
    public delegate* unmanaged[Cdecl]<nint, void> AccelDestroy;
    public delegate* unmanaged[Cdecl]<nint, nint, void> CommandsBuildBlas;
    public delegate* unmanaged[Cdecl]<nint, nint, GfxInstance*, uint, void> CommandsBuildTlas;
    public delegate* unmanaged[Cdecl]<nint, uint, nint, void> PassSetTlas;
    public delegate* unmanaged[Cdecl]<nint, nint, void> CommandsRefitBlas;
    public delegate* unmanaged[Cdecl]<nint, nint, GfxTlasBuild*, void> CommandsBuildTlasEx;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct SysRandomV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<void*, nuint, Status> Fill;
    public delegate* unmanaged[Cdecl]<ulong, ulong*, Status> Below;
}

[StructLayout(LayoutKind.Sequential)]
public struct Datetime
{
    public int Year;
    public byte Month, Day, Hour, Minute, Second, Weekday;
    public ushort Yearday;
    public uint Nanosecond;
    public int UtcOffsetS;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct TimeCalendarV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<long*, Status> Now;
    public delegate* unmanaged[Cdecl]<long, Datetime*, Status> ToUtc;
    public delegate* unmanaged[Cdecl]<long, Datetime*, Status> ToLocal;
    public delegate* unmanaged[Cdecl]<Datetime*, long*, Status> FromFields;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct SysStopRequestV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<uint> Supported;
    public delegate* unmanaged[Cdecl]<uint, Status> Enable;
    public delegate* unmanaged[Cdecl]<uint, Status> Disable;
    public delegate* unmanaged[Cdecl]<uint*, Status> Take;
    public delegate* unmanaged[Cdecl]<ulong, uint*, Status> Wait;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct SysLibraryV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<byte*, nint*, Status> Open;
    public delegate* unmanaged[Cdecl]<nint, byte*, nint*, Status> Symbol;
    public delegate* unmanaged[Cdecl]<nint, void> Close;
    public delegate* unmanaged[Cdecl]<byte*, byte*, nuint, nuint*, Status> FileName;
}

[StructLayout(LayoutKind.Sequential)]
public struct PollEvent
{
    public nint User;
    public uint Events;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct NetPollV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<nint*, Status> Create;
    public delegate* unmanaged[Cdecl]<nint, void> Destroy;
    public delegate* unmanaged[Cdecl]<nint, nint, uint, nint, Status> AddTcp;
    public delegate* unmanaged[Cdecl]<nint, nint, uint, nint, Status> AddUdp;
    public delegate* unmanaged[Cdecl]<nint, nint, uint, nint, Status> Modify;
    public delegate* unmanaged[Cdecl]<nint, nint, Status> Remove;
    public delegate* unmanaged[Cdecl]<nint, PollEvent*, nuint, ulong, nuint*, Status> Wait;
    public delegate* unmanaged[Cdecl]<nint, Status> Wake;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct HttpDesc
{
    public uint StructSize;
    public byte* Method;
    public byte* Url;
    public byte** Headers;
    public void* Body;
    public nuint BodySize;
    public uint Flags;
    public byte* CaFile;
    public ulong TimeoutNs;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct NetHttpV1
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<HttpDesc*, nint*, Status> Start;
    public delegate* unmanaged[Cdecl]<nint, uint*, Status> GetStatus;
    public delegate* unmanaged[Cdecl]<nint, byte*, byte*, nuint, nuint*, Status> Header;
    public delegate* unmanaged[Cdecl]<nint, delegate* unmanaged[Cdecl]<nint, byte*, byte*, byte>, nint, Status> Headers;
    public delegate* unmanaged[Cdecl]<nint, void*, nuint, nuint*, Status> Read;
    public delegate* unmanaged[Cdecl]<nint, uint, ulong, uint*, Status> Wait;
    public delegate* unmanaged[Cdecl]<nint, void> Close;
}
