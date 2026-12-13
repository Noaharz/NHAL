/*
 * Tastennamen (intern, alle Fenster-Backends): feste Namen für Tasten ohne
 * Zeichen, US-Beschriftung als Rückfall und die Ausgabe nach den Regeln von
 * window.basic key_name. Das Backend liefert nur das Zeichen, das eine
 * Zeichentaste im aktuellen Layout tippt.
 */
#ifndef NHAL_COMMON_WINDOW_KEY_NAME_H
#define NHAL_COMMON_WINDOW_KEY_NAME_H

#include "nhal/features/window/basic.h"
#include "nhal/nhal_backend.h"

#include <string.h>

/* Zeichentasten: deren Beschriftung hängt vom Layout ab. */
static inline bool nhal_key_is_layout(nhal_key k) {
    return (k >= NHAL_KEY_A && k <= NHAL_KEY_9) || (k >= NHAL_KEY_MINUS && k <= NHAL_KEY_INTL_BACKSLASH);
}

/* US-Beschriftung einer Zeichentaste. */
static inline const char* nhal_key_us_label(nhal_key k) {
    static const char* const punct[] = { "-", "=", "[", "]", "\\", ";", "'", "`", ",", ".", "/", "\\" };
    static const char* const letters[] = { "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M",
                                           "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z" };
    static const char* const digits[] = { "0", "1", "2", "3", "4", "5", "6", "7", "8", "9" };
    if (k >= NHAL_KEY_A && k <= NHAL_KEY_Z) return letters[k - NHAL_KEY_A];
    if (k >= NHAL_KEY_0 && k <= NHAL_KEY_9) return digits[k - NHAL_KEY_0];
    if (k >= NHAL_KEY_MINUS && k <= NHAL_KEY_INTL_BACKSLASH) return punct[k - NHAL_KEY_MINUS];
    return "";
}

/* Feste Namen aller anderen Tasten (englisch, damit die App sie übersetzen kann). */
static inline const char* nhal_key_fixed_name(nhal_key k) {
    static const char* const fkeys[] = { "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10",
                                         "F11", "F12", "F13", "F14", "F15", "F16", "F17", "F18", "F19", "F20" };
    static const char* const kp[] = { "Keypad 0", "Keypad 1", "Keypad 2", "Keypad 3", "Keypad 4",
                                      "Keypad 5", "Keypad 6", "Keypad 7", "Keypad 8", "Keypad 9" };
    if (k >= NHAL_KEY_F1 && k <= NHAL_KEY_F20) return fkeys[k - NHAL_KEY_F1];
    if (k >= NHAL_KEY_KP_0 && k <= NHAL_KEY_KP_9) return kp[k - NHAL_KEY_KP_0];
    switch (k) {
    case NHAL_KEY_ENTER: return "Enter";
    case NHAL_KEY_ESCAPE: return "Escape";
    case NHAL_KEY_BACKSPACE: return "Backspace";
    case NHAL_KEY_TAB: return "Tab";
    case NHAL_KEY_SPACE: return "Space";
    case NHAL_KEY_CAPS_LOCK: return "Caps Lock";
    case NHAL_KEY_LEFT_SHIFT: return "Left Shift";
    case NHAL_KEY_RIGHT_SHIFT: return "Right Shift";
    case NHAL_KEY_LEFT_CTRL: return "Left Ctrl";
    case NHAL_KEY_RIGHT_CTRL: return "Right Ctrl";
#if defined(__APPLE__)
    case NHAL_KEY_LEFT_ALT: return "Left Option";
    case NHAL_KEY_RIGHT_ALT: return "Right Option";
    case NHAL_KEY_LEFT_SUPER: return "Left Command";
    case NHAL_KEY_RIGHT_SUPER: return "Right Command";
#else
    case NHAL_KEY_LEFT_ALT: return "Left Alt";
    case NHAL_KEY_RIGHT_ALT: return "Right Alt";
#if defined(_WIN32)
    case NHAL_KEY_LEFT_SUPER: return "Left Windows";
    case NHAL_KEY_RIGHT_SUPER: return "Right Windows";
#else
    case NHAL_KEY_LEFT_SUPER: return "Left Super";
    case NHAL_KEY_RIGHT_SUPER: return "Right Super";
#endif
#endif
    case NHAL_KEY_UP: return "Up";
    case NHAL_KEY_DOWN: return "Down";
    case NHAL_KEY_LEFT: return "Left";
    case NHAL_KEY_RIGHT: return "Right";
    case NHAL_KEY_HOME: return "Home";
    case NHAL_KEY_END: return "End";
    case NHAL_KEY_PAGE_UP: return "Page Up";
    case NHAL_KEY_PAGE_DOWN: return "Page Down";
    case NHAL_KEY_INSERT: return "Insert";
    case NHAL_KEY_DELETE: return "Delete";
    case NHAL_KEY_PRINT_SCREEN: return "Print Screen";
    case NHAL_KEY_SCROLL_LOCK: return "Scroll Lock";
    case NHAL_KEY_PAUSE: return "Pause";
    case NHAL_KEY_MENU: return "Menu";
    case NHAL_KEY_NUM_LOCK: return "Num Lock";
    case NHAL_KEY_KP_DECIMAL: return "Keypad .";
    case NHAL_KEY_KP_DIVIDE: return "Keypad /";
    case NHAL_KEY_KP_MULTIPLY: return "Keypad *";
    case NHAL_KEY_KP_SUBTRACT: return "Keypad -";
    case NHAL_KEY_KP_ADD: return "Keypad +";
    case NHAL_KEY_KP_ENTER: return "Keypad Enter";
    case NHAL_KEY_KP_EQUAL: return "Keypad =";
    default: return NULL;
    }
}

/* Ein Zeichen als UTF-8 (höchstens 4 Bytes plus Null in out); 0 = keins. */
static inline size_t nhal_key_utf8(uint32_t c, char out[5]) {
    size_t n = 0;
    if (c < 0x20u || c == 0x7Fu || (c >= 0xD800u && c <= 0xDFFFu) || c > 0x10FFFFu) n = 0;
    else if (c < 0x80u) {
        out[n++] = (char)c;
    } else if (c < 0x800u) {
        out[n++] = (char)(0xC0u | (c >> 6));
        out[n++] = (char)(0x80u | (c & 0x3Fu));
    } else if (c < 0x10000u) {
        out[n++] = (char)(0xE0u | (c >> 12));
        out[n++] = (char)(0x80u | ((c >> 6) & 0x3Fu));
        out[n++] = (char)(0x80u | (c & 0x3Fu));
    } else {
        out[n++] = (char)(0xF0u | (c >> 18));
        out[n++] = (char)(0x80u | ((c >> 12) & 0x3Fu));
        out[n++] = (char)(0x80u | ((c >> 6) & 0x3Fu));
        out[n++] = (char)(0x80u | (c & 0x3Fu));
    }
    out[n] = '\0';
    return n;
}

/* Großbuchstabe für die gängigen Schriften (Latein, Griechisch, Kyrillisch); sonst unverändert. */
static inline uint32_t nhal_key_upper(uint32_t c) {
    if (c >= 'a' && c <= 'z') return c - 0x20u;
    if (c >= 0xE0u && c <= 0xFEu && c != 0xF7u) return c - 0x20u;           /* à–þ */
    /* Latin Extended-A: Paare aus Groß- und Kleinbuchstabe */
    if (((c >= 0x100u && c <= 0x137u) || (c >= 0x14Au && c <= 0x177u)) && (c & 1u) && c != 0x131u) return c - 1u;
    if (((c >= 0x139u && c <= 0x148u) || (c >= 0x179u && c <= 0x17Eu)) && !(c & 1u)) return c - 1u;
    if (c >= 0x3B1u && c <= 0x3C9u && c != 0x3C2u) return c - 0x20u;      /* α–ω */
    if (c >= 0x430u && c <= 0x44Fu) return c - 0x20u;                     /* а–я */
    if (c >= 0x450u && c <= 0x45Fu) return c - 0x50u;                     /* ѐ–џ */
    return c;
}

/* Erstes Zeichen aus UTF-8 lesen; 0 bei leerem oder kaputtem Text. */
static inline uint32_t nhal_key_first_char(const char* s) {
    const unsigned char* u = (const unsigned char*)s;
    if (!u || !u[0]) return 0;
    if (u[0] < 0x80u) return u[0];
    if ((u[0] & 0xE0u) == 0xC0u && (u[1] & 0xC0u) == 0x80u) return ((u[0] & 0x1Fu) << 6) | (u[1] & 0x3Fu);
    if ((u[0] & 0xF0u) == 0xE0u && (u[1] & 0xC0u) == 0x80u && (u[2] & 0xC0u) == 0x80u)
        return ((u[0] & 0x0Fu) << 12) | ((u[1] & 0x3Fu) << 6) | (u[2] & 0x3Fu);
    if ((u[0] & 0xF8u) == 0xF0u && (u[1] & 0xC0u) == 0x80u && (u[2] & 0xC0u) == 0x80u && (u[3] & 0xC0u) == 0x80u)
        return ((u[0] & 0x07u) << 18) | ((u[1] & 0x3Fu) << 12) | ((u[2] & 0x3Fu) << 6) | (u[3] & 0x3Fu);
    return 0;
}

static inline nhal_status nhal_key_name_write(const char* name, char* out, size_t capacity, size_t* out_len) {
    const size_t n = strlen(name);
    if (out_len) *out_len = n;
    if (out && capacity) {
        size_t k = n < capacity - 1u ? n : capacity - 1u;
        /* nicht mitten in einem UTF-8-Zeichen abschneiden */
        while (k > 0 && k < n && ((unsigned char)name[k] & 0xC0u) == 0x80u) --k;
        memcpy(out, name, k);
        out[k] = '\0';
    }
    return nhal_status_ok();
}

/* Gemeinsamer Ablauf von key_name. layout_char liefert das Zeichen einer
 * Zeichentaste im aktuellen Layout (0 = unbekannt, dann gilt die US-Beschriftung). */
static inline nhal_status nhal_key_name_common(nhal_key key, uint32_t (*layout_char)(nhal_key key), char* out,
                                               size_t capacity, size_t* out_len) {
    if (out_len) *out_len = 0;
    if (out && capacity) out[0] = '\0';
    if (out && !capacity) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "capacity ist 0");
    if (key <= NHAL_KEY_UNKNOWN || key >= NHAL_KEY_COUNT) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültige Taste");
    const char* fixed = nhal_key_fixed_name(key);
    if (fixed) return nhal_key_name_write(fixed, out, capacity, out_len);
    const uint32_t c = layout_char ? layout_char(key) : 0u;
    char buf[5];
    if (c && nhal_key_utf8(nhal_key_upper(c), buf)) return nhal_key_name_write(buf, out, capacity, out_len);
    return nhal_key_name_write(nhal_key_us_label(key), out, capacity, out_len);
}

#endif /* NHAL_COMMON_WINDOW_KEY_NAME_H */
