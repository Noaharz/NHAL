/*
 * sys.info – POSIX (macOS über sysctl, Linux über uname, sysconf, /proc;
 * Xernel über uname und sysconf aus xlibc, CPU-Name steht dort in uname.version).
 */
#if defined(__linux__)
#define _GNU_SOURCE
#endif

#include "nhal/features/sys/info.h"
#include "nhal/nhal_backend.h"

#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif

static void put(char* dst, size_t cap, const char* src) {
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
    while (n > 0 && (dst[n - 1] == ' ' || dst[n - 1] == '\n')) dst[--n] = '\0';
}

#if defined(__APPLE__)
static void sysctl_str(const char* name, char* dst, size_t cap) {
    size_t len = cap;
    if (sysctlbyname(name, dst, &len, NULL, 0) != 0) dst[0] = '\0';
    dst[cap - 1] = '\0';
}

static uint64_t sysctl_u64(const char* name) {
    uint64_t v64 = 0;
    size_t len = sizeof v64;
    if (sysctlbyname(name, &v64, &len, NULL, 0) != 0) return 0;
    if (len == sizeof(uint32_t)) {
        uint32_t v32;
        memcpy(&v32, &v64, sizeof v32);
        return v32;
    }
    return v64;
}
#endif

#if defined(__linux__)
/* Erste Zeile in /proc/cpuinfo, die mit key beginnt; Wert nach dem Doppelpunkt. */
static void cpuinfo(const char* key, char* dst, size_t cap) {
    FILE* f = fopen("/proc/cpuinfo", "r");
    if (!f) return;
    char line[512];
    const size_t klen = strlen(key);
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, key, klen) != 0) continue;
        const char* colon = strchr(line, ':');
        if (colon) {
            colon += 1;
            while (*colon == ' ' || *colon == '\t') ++colon;
            put(dst, cap, colon);
        }
        break;
    }
    fclose(f);
}
#endif

static nhal_status info_get(nhal_sys_info_data* out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    memset(out, 0, sizeof *out);
    struct utsname u;
    const bool have_uname = uname(&u) == 0;
    if (have_uname) put(out->arch, sizeof out->arch, u.machine);
    const long page = sysconf(_SC_PAGESIZE);
    out->page_size = page > 0 ? (uint32_t)page : 0u;
#if defined(__APPLE__)
    put(out->os_name, sizeof out->os_name, "macOS");
    sysctl_str("kern.osproductversion", out->os_version, sizeof out->os_version);
    sysctl_str("machdep.cpu.brand_string", out->cpu_name, sizeof out->cpu_name);
    out->logical_cores = (uint32_t)sysctl_u64("hw.logicalcpu");
    out->physical_cores = (uint32_t)sysctl_u64("hw.physicalcpu");
    out->memory_bytes = sysctl_u64("hw.memsize");
    out->cache_line = (uint32_t)sysctl_u64("hw.cachelinesize");
#else
    put(out->os_name, sizeof out->os_name, have_uname ? u.sysname : "POSIX");
    if (have_uname) put(out->os_version, sizeof out->os_version, u.release);
    const long cores = sysconf(_SC_NPROCESSORS_ONLN);
    out->logical_cores = cores > 0 ? (uint32_t)cores : 0u;
#if defined(_SC_PHYS_PAGES)
    const long pages = sysconf(_SC_PHYS_PAGES);
    if (pages > 0 && page > 0) out->memory_bytes = (uint64_t)pages * (uint64_t)page;
#endif
#if defined(_SC_LEVEL1_DCACHE_LINESIZE)
    const long line = sysconf(_SC_LEVEL1_DCACHE_LINESIZE);
    out->cache_line = line > 0 ? (uint32_t)line : 0u;
#endif
    if (have_uname && !strcmp(u.sysname, "Xernel")) put(out->cpu_name, sizeof out->cpu_name, u.version);
#if defined(__linux__)
    cpuinfo("model name", out->cpu_name, sizeof out->cpu_name);
    if (!out->cpu_name[0]) cpuinfo("Model", out->cpu_name, sizeof out->cpu_name); /* manche ARM-Boards */
#endif
#endif
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_sys_info_v1 table = { sizeof(nhal_sys_info_v1), info_get };

const nhal_feature_impl nhal_impl_sys_info = { 1u, feature_init, feature_shutdown, &table };
