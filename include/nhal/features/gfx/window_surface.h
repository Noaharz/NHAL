/*
 * Brücke zwischen window.basic und gfx.device: Oberfläche für ein NHAL-Fenster.
 *
 *   nhal_gfx_surface* surface;
 *   nhal_status s = nhal_gfx_window_surface(G, W, window, &surface);
 *
 * Das Produkt bleibt damit ohne NSView, HWND, Canvas-Selektor oder
 * Wayland-Zeiger: welches native Objekt dahinter steckt, regelt NHAL.
 */
#ifndef NHAL_FEATURES_GFX_WINDOW_SURFACE_H
#define NHAL_FEATURES_GFX_WINDOW_SURFACE_H

#include "nhal/features/gfx/device.h"
#include "nhal/features/window/basic.h"

#ifdef __cplusplus
extern "C" {
#endif

static inline nhal_status nhal_gfx_window_surface(const nhal_gfx_device_v2* gfx, const nhal_window_basic_v1* win,
                                                  uint32_t window, nhal_gfx_surface** out) {
    nhal_window_native n;
    nhal_status s = win->native(window, &n);
    if (s.code) return s;
    /* nhal_window_native_kind hat dieselben Werte wie nhal_gfx_surface_kind. */
    const nhal_gfx_surface_desc d = { (nhal_gfx_surface_kind)n.kind, n.handle };
    return gfx->surface_create(&d, out);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_GFX_WINDOW_SURFACE_H */
