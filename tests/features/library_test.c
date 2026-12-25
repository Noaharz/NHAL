/* sys.library: eigene Hilfsbibliothek laden, Funktion und Variable holen, Fehlerwege, Dateinamen. */
#include "nhal/features/sys/library.h"
#include "check.h"

#include <string.h>

#ifndef NHAL_LIBRARY_PLUGIN
#error "NHAL_LIBRARY_PLUGIN (Pfad zur Hilfsbibliothek) fehlt"
#endif

typedef int (*add_fn)(int, int);

int main(void) {
    const nhal_request req[] = { { NHAL_FEATURE_SYS_LIBRARY, 1u, NHAL_REQUIRED } };
    const nhal_manifest m = { req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    const nhal_sys_library_v1* L = nhal_get_sys_library_v1(ctx);
    CHECK(L != NULL);
    if (L) {
        nhal_library* lib = NULL;
        CHECK_OK(L->open(NHAL_LIBRARY_PLUGIN, &lib));
        if (lib) {
            void* p = NULL;
            CHECK_OK(L->symbol(lib, "nhal_plugin_add", &p));
            add_fn add = NULL;
            memcpy(&add, &p, sizeof add);
            CHECK(add && add(1, 2) == 1003);
            CHECK_OK(L->symbol(lib, "nhal_plugin_value", &p));
            CHECK(p && *(int*)p == 42);
            CHECK(L->symbol(lib, "gibt_es_nicht", &p).code == NHAL_ERR_NOT_FOUND && !p);
            nhal_library* again = NULL;
            CHECK_OK(L->open(NHAL_LIBRARY_PLUGIN, &again)); /* zählt mit */
            L->close(again);
            CHECK_OK(L->symbol(lib, "nhal_plugin_add", &p));
            L->close(lib);
        }
        CHECK(L->open("gibt-es-nicht/libnichts.so", &lib).code == NHAL_ERR_NOT_FOUND && !lib);
        CHECK(L->open("nhal_gibt_es_nicht_42", &lib).code == NHAL_ERR_NOT_FOUND && !lib);
        CHECK(L->open(NULL, &lib).code == NHAL_ERR_INVALID_ARGUMENT);
        char name[64];
        size_t len = 0;
        CHECK_OK(L->file_name("foo", name, sizeof name, &len));
#if defined(_WIN32)
        CHECK(strcmp(name, "foo.dll") == 0 && len == 7);
#elif defined(__APPLE__)
        CHECK(strcmp(name, "libfoo.dylib") == 0 && len == 12);
#else
        CHECK(strcmp(name, "libfoo.so") == 0 && len == 9);
#endif
        printf("library_test: laden, Funktion und Variable, Fehlerwege, Dateiname %s\n", name);
        CHECK(L->file_name("foo", name, 4, &len).code == NHAL_ERR_INVALID_ARGUMENT && len > 4);
    }
    nhal_shutdown(ctx);
    return check_report("library_test");
}
