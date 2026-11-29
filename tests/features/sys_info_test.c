/* sys.info: Pflichtfelder gefüllt, Werte plausibel, Ausgabe zur Kontrolle. */
#include "nhal/features/sys/info.h"
#include "check.h"

#include <string.h>

int main(void) {
    const nhal_request req = { NHAL_FEATURE_SYS_INFO, 1u, NHAL_REQUIRED };
    const nhal_manifest m = { &req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    const nhal_sys_info_v1* I = nhal_get_sys_info_v1(ctx);
    if (!I) return check_report("sys_info_test");
    CHECK(I->get(NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    nhal_sys_info_data d;
    CHECK_OK(I->get(&d));
    CHECK(d.os_name[0] != '\0' && d.arch[0] != '\0');
    CHECK(d.page_size >= 4096u && (d.page_size & (d.page_size - 1u)) == 0);
#ifndef __EMSCRIPTEN__
    CHECK(d.logical_cores >= 1);
    CHECK(d.memory_bytes >= 64ull * 1024 * 1024 && !d.memory_is_estimate);
    CHECK(d.os_version[0] != '\0');
#endif
    CHECK(d.physical_cores <= d.logical_cores || d.logical_cores == 0);
    printf("sys_info_test: %s %.40s, %s, \"%s\", %u/%u Kerne, %llu MiB%s, Seite %u, Cache-Zeile %u\n", d.os_name,
           d.os_version, d.arch, d.cpu_name, d.physical_cores, d.logical_cores,
           (unsigned long long)(d.memory_bytes >> 20), d.memory_is_estimate ? " (geschätzt)" : "", d.page_size,
           d.cache_line);
    nhal_shutdown(ctx);
    return check_report("sys_info_test");
}
