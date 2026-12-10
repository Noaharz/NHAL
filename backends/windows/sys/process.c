/*
 * sys.process – Windows (GetProcessMemoryInfo, WorkingSetSize).
 */
#include "nhal/features/sys/process.h"
#include "nhal/nhal_backend.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>

static nhal_status process_resident_bytes(uint64_t* out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out fehlt");
    PROCESS_MEMORY_COUNTERS pmc;
    ZeroMemory(&pmc, sizeof pmc);
    pmc.cb = sizeof pmc;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc))
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "GetProcessMemoryInfo fehlgeschlagen");
    *out = (uint64_t)pmc.WorkingSetSize;
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_sys_process_v1 table = { sizeof(nhal_sys_process_v1), process_resident_bytes };

const nhal_feature_impl nhal_impl_sys_process = { 1u, feature_init, feature_shutdown, &table };
