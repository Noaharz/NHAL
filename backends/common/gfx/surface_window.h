/*
 * NHAL_GFX_SURFACE_WINDOW in die native Art des Fensters übersetzen
 * (gemeinsam für alle gfx-Backends). window.basic liefert über native()
 * dieselben Werte wie nhal_gfx_surface_kind; die Handles gehören dem Fenster.
 */
#ifndef NHAL_BACKENDS_COMMON_GFX_SURFACE_WINDOW_H
#define NHAL_BACKENDS_COMMON_GFX_SURFACE_WINDOW_H

#include "nhal/features/gfx/device.h"
#include "nhal/features/window/basic.h"
#include "nhal/nhal_backend.h"

#include <stddef.h>

static inline nhal_status nhal_gfx_resolve_window(const nhal_gfx_surface_desc* d, nhal_gfx_surface_desc* out) {
    if (!d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc fehlt");
    *out = *d;
    if (d->kind != NHAL_GFX_SURFACE_WINDOW) return nhal_status_ok();
    const nhal_gfx_window_ref* r = (const nhal_gfx_window_ref*)d->handle;
    if (!r || !r->windows) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "nhal_gfx_window_ref oder windows fehlt");
    if (r->windows->struct_size < offsetof(nhal_window_basic_v1, native) + sizeof r->windows->native || !r->windows->native)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "windows ist keine window.basic-Tabelle");
    nhal_window_native n = { (nhal_window_native_kind)0, NULL };
    const nhal_status s = r->windows->native(r->window, &n);
    if (s.code) return s; /* z. B. NHAL_ERR_NOT_FOUND für ein unbekanntes Fenster */
    out->kind = (nhal_gfx_surface_kind)n.kind;
    out->handle = n.handle;
    return nhal_status_ok();
}

#endif /* NHAL_BACKENDS_COMMON_GFX_SURFACE_WINDOW_H */
