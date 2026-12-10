/*
 * sys.process – POSIX (macOS über task_info, Linux über /proc/self/statm).
 */
#include "nhal/features/sys/process.h"
#include "nhal/nhal_backend.h"

#include <stdio.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <mach/mach.h>
#endif

static nhal_status process_resident_bytes(uint64_t* out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out fehlt");
#if defined(__APPLE__)
    task_vm_info_data_t info;
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) != KERN_SUCCESS)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "task_info fehlgeschlagen");
    *out = (uint64_t)info.phys_footprint;
    return nhal_status_ok();
#elif defined(__linux__)
    FILE* f = fopen("/proc/self/statm", "r");
    if (!f) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "/proc/self/statm nicht lesbar");
    unsigned long size = 0, resident = 0;
    const int n = fscanf(f, "%lu %lu", &size, &resident);
    fclose(f);
    if (n != 2) return nhal_status_error(NHAL_ERR_IO, "/proc/self/statm unerwartet");
    const long page = sysconf(_SC_PAGESIZE);
    *out = (uint64_t)resident * (uint64_t)(page > 0 ? page : 4096);
    return nhal_status_ok();
#else
    return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Speicher des Prozesses auf diesem System unbekannt");
#endif
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_sys_process_v1 table = { sizeof(nhal_sys_process_v1), process_resident_bytes };

const nhal_feature_impl nhal_impl_sys_process = { 1u, feature_init, feature_shutdown, &table };
