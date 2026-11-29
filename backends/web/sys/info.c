/*
 * sys.info – Web: was der Browser preisgibt (navigator).
 */
#include "nhal/features/sys/info.h"
#include "nhal/nhal_backend.h"

#include <emscripten.h>
#include <string.h>

/* clang-format off */
EM_JS_DEPS(nhal_info_web, "$stringToUTF8")

EM_JS(int, info_js_cores, (void), {
    return typeof navigator !== "undefined" && navigator.hardwareConcurrency ? navigator.hardwareConcurrency | 0 : 0;
})
EM_JS(double, info_js_memory_gib, (void), {
    return typeof navigator !== "undefined" && navigator.deviceMemory ? navigator.deviceMemory : 0;
})
EM_JS(void, info_js_agent, (char* out, int cap), {
    const ua = typeof navigator !== "undefined" && navigator.userAgent ? navigator.userAgent : "";
    stringToUTF8(ua, out, cap);
})
/* clang-format on */

static nhal_status info_get(nhal_sys_info_data* out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    memset(out, 0, sizeof *out);
    strcpy(out->os_name, "Web");
    strcpy(out->arch, sizeof(void*) == 8 ? "wasm64" : "wasm32");
    info_js_agent(out->os_version, (int)sizeof out->os_version);
    out->logical_cores = (uint32_t)info_js_cores();
    const double gib = info_js_memory_gib();
    if (gib > 0) {
        out->memory_bytes = (uint64_t)(gib * 1073741824.0);
        out->memory_is_estimate = true;
    }
    out->page_size = 65536u;
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_sys_info_v1 table = { sizeof(nhal_sys_info_v1), info_get };

const nhal_feature_impl nhal_impl_sys_info = { 1u, feature_init, feature_shutdown, &table };
