/* sys.process: belegter Speicher plausibel und wächst mit beschriebenem Speicher. */
#include "nhal/features/sys/process.h"
#include "check.h"

#include <stdlib.h>

int main(void) {
    const nhal_request req = { NHAL_FEATURE_SYS_PROCESS, 1u, NHAL_REQUIRED };
    const nhal_manifest m = { &req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    const nhal_sys_process_v1* P = nhal_get_sys_process_v1(ctx);
    if (!P) return check_report("sys_process_test");
    CHECK(P->resident_bytes(NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    uint64_t before = 0, after = 0;
    CHECK_OK(P->resident_bytes(&before));
    CHECK(before >= 256u * 1024u);
    const size_t size = 64u << 20;
    /* volatile: sonst streicht der Optimierer malloc, Schreiben und free ganz. */
    volatile char* block = (volatile char*)malloc(size);
    CHECK(block != NULL);
    for (size_t i = 0; block && i < size; i += 4096) block[i] = 1;
    CHECK_OK(P->resident_bytes(&after));
    CHECK(after > before + (32u << 20));
    printf("sys_process_test: %llu MiB -> %llu MiB\n", (unsigned long long)(before >> 20), (unsigned long long)(after >> 20));
    free((void*)block);
    nhal_shutdown(ctx);
    return check_report("sys_process_test");
}
