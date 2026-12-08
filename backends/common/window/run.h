/*
 * window.basic run() für Plattformen mit eigener Schleife (alles außer Web).
 *
 * Ruft frame auf, bis es false liefert, dann done, und kehrt zurück. Das Web
 * hat eine eigene Fassung über den Browser-Takt (backends/web/window/basic.c).
 */
#ifndef NHAL_BACKEND_WINDOW_RUN_H
#define NHAL_BACKEND_WINDOW_RUN_H

#include "nhal/features/window/basic.h"
#include "nhal/nhal_backend.h"

static nhal_status nhal_window_run_loop(bool (*frame)(void* user), void (*done)(void* user), void* user) {
    if (!frame) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "frame fehlt");
    while (frame(user)) {
    }
    if (done) done(user);
    return nhal_status_ok();
}

#endif /* NHAL_BACKEND_WINDOW_RUN_H */
