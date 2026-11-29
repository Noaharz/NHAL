// Rohe C-Schnittstelle (nhal_core.h, time.monotonic, sys.info). Layout wie in C.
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
