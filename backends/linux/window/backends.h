/*
 * window.basic unter Linux: zwei Backends (X11, Wayland) hinter einer
 * Tabelle. basic.c wählt beim Start; beide teilen die Tastentabelle (evdev).
 */
#ifndef NHAL_BACKEND_LINUX_WINDOW_BACKENDS_H
#define NHAL_BACKEND_LINUX_WINDOW_BACKENDS_H

#include "nhal/features/window/basic.h"
#include "nhal/nhal_backend.h"

/* evdev-Code (physische Position) ↔ nhal_key, aus x11.c */
nhal_key nhal_linux_key_from_evdev(unsigned code);
unsigned nhal_linux_evdev_from_key(nhal_key key);

/* Zeichen eines Keysyms für key_name (beide Backends, über xkbcommon);
 * Tottasten liefern ihr eigenständiges Zeichen. 0 = keins. */
uint32_t nhal_linux_keysym_char(uint32_t keysym);

extern const nhal_window_basic_v1 nhal_linux_x11_window;
nhal_status nhal_linux_x11_init(const nhal_allocator* allocator);
void nhal_linux_x11_shutdown(void);

extern const nhal_window_basic_v1 nhal_linux_wayland_window;
nhal_status nhal_linux_wayland_init(const nhal_allocator* allocator);
void nhal_linux_wayland_shutdown(void);
bool nhal_linux_wayland_available(void);

#endif /* NHAL_BACKEND_LINUX_WINDOW_BACKENDS_H */
