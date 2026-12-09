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
