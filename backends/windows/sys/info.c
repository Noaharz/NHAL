/*
 * sys.info – Windows: RtlGetVersion (echte Version, ohne Kompatibilitätsschicht),
 * GetNativeSystemInfo, GlobalMemoryStatusEx, GetLogicalProcessorInformationEx,
 * CPU-Name aus der Registrierung.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "nhal/features/sys/info.h"
#include "nhal/nhal_backend.h"

#include <stdio.h>
#include <string.h>

typedef LONG(WINAPI* rtl_get_version_fn)(PRTL_OSVERSIONINFOW);

static void put(char* dst, size_t cap, const char* src) {
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
    while (n > 0 && dst[n - 1] == ' ') dst[--n] = '\0';
}

static void cpu_name(char* dst, size_t cap) {
    HKEY key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, KEY_READ, &key) != ERROR_SUCCESS)
        return;
    wchar_t w[128];
    DWORD bytes = sizeof w - sizeof(wchar_t), type = 0;
    if (RegQueryValueExW(key, L"ProcessorNameString", NULL, &type, (BYTE*)w, &bytes) == ERROR_SUCCESS && type == REG_SZ) {
        w[bytes / sizeof(wchar_t)] = 0;
        char u[256];
        if (WideCharToMultiByte(CP_UTF8, 0, w, -1, u, (int)sizeof u, NULL, NULL) > 0) put(dst, cap, u);
    }
    RegCloseKey(key);
}

/* Physische Kerne und Cache-Zeile der L1-Daten. */
static void topology(uint32_t* cores, uint32_t* line) {
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationAll, NULL, &len);
    if (!len) return;
    BYTE* buf = (BYTE*)HeapAlloc(GetProcessHeap(), 0, len);
    if (!buf) return;
    if (GetLogicalProcessorInformationEx(RelationAll, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf, &len)) {
        for (DWORD at = 0; at < len;) {
            const PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX e = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf + at);
            if (e->Relationship == RelationProcessorCore) ++*cores;
            if (e->Relationship == RelationCache && e->Cache.Level == 1 && e->Cache.Type != CacheInstruction && !*line)
                *line = e->Cache.LineSize;
            at += e->Size;
        }
    }
    HeapFree(GetProcessHeap(), 0, buf);
}

static nhal_status info_get(nhal_sys_info_data* out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    memset(out, 0, sizeof *out);
    put(out->os_name, sizeof out->os_name, "Windows");
    RTL_OSVERSIONINFOW v;
    memset(&v, 0, sizeof v);
    v.dwOSVersionInfoSize = sizeof v;
    const rtl_get_version_fn rtl = (rtl_get_version_fn)(void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    if (rtl && rtl(&v) == 0)
        snprintf(out->os_version, sizeof out->os_version, "%lu.%lu.%lu", (unsigned long)v.dwMajorVersion,
                 (unsigned long)v.dwMinorVersion, (unsigned long)v.dwBuildNumber);
    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    switch (si.wProcessorArchitecture) {
    case PROCESSOR_ARCHITECTURE_AMD64: put(out->arch, sizeof out->arch, "x86_64"); break;
    case PROCESSOR_ARCHITECTURE_ARM64: put(out->arch, sizeof out->arch, "arm64"); break;
    case PROCESSOR_ARCHITECTURE_INTEL: put(out->arch, sizeof out->arch, "x86"); break;
    case PROCESSOR_ARCHITECTURE_ARM: put(out->arch, sizeof out->arch, "arm"); break;
    default: break;
    }
    out->page_size = si.dwPageSize;
    out->logical_cores = (uint32_t)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    topology(&out->physical_cores, &out->cache_line);
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) out->memory_bytes = ms.ullTotalPhys;
    cpu_name(out->cpu_name, sizeof out->cpu_name);
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_sys_info_v1 table = { sizeof(nhal_sys_info_v1), info_get };

const nhal_feature_impl nhal_impl_sys_info = { 1u, feature_init, feature_shutdown, &table };
