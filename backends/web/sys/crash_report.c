/*
 * sys.crash_report – Web: window "error"/"unhandledrejection" (auch Wasm-Traps).
 * Berichte gehen ins virtuelle FS und in den localStorage, damit previous()
 * sie nach dem Neuladen der Seite findet. Prozessnummer ist eine Sitzungsnummer.
 */
#include "nhal/features/sys/crash_report.h"
#include "nhal/nhal_backend.h"

#include <emscripten.h>
#include <string.h>
#include <sys/stat.h>

/* clang-format off */
EM_JS_DEPS(nhal_crash_web, "$FS,$UTF8ToString,$stringToUTF8,$lengthBytesUTF8")

EM_JS(void, crash_js_install, (const char* dir, const char* app, const char* version), {
    const c = (globalThis.nhalCrash = globalThis.nhalCrash || {
        session: Math.floor(Math.random() * 1e9) + 1, listening: false, sequence: 0
    });
    c.dir = UTF8ToString(dir); c.app = UTF8ToString(app); c.version = UTF8ToString(version); c.active = true;
    c.write = (reason, stack) => {
        const t = Math.floor(Date.now() / 1000);
        const name = c.app + "-crash-" + t + "-" + c.session + "-" + (++c.sequence) + ".txt";
        const text = "NHAL-Absturzbericht\napp: " + c.app + (c.version ? " " + c.version : "") +
                     "\nzeit: " + t + " (Unix)\nprozess: " + c.session + " (Sitzung)\ngrund: " + reason +
                     "\nbrowser: " + (typeof navigator !== "undefined" ? navigator.userAgent : "") +
                     "\nstack:\n" + (stack || "(kein Stack)") + "\n";
        const path = c.dir + "/" + name;
        try { FS.writeFile(path, text); } catch (e) {}
        return { path: path, name: name, text: text };
    };
    if (c.listening || typeof addEventListener === "undefined") return;
    c.listening = true;
    const fatal = (reason, stack) => {
        if (!c.active) return;
        const r = c.write(reason, stack);
        try {
            if (typeof localStorage !== "undefined")
                localStorage.setItem("nhal.crash." + c.app, JSON.stringify({ session: c.session, name: r.name, text: r.text }));
        } catch (e) {}
        console.error("NHAL: Absturzbericht geschrieben – " + r.path);
    };
    addEventListener("error", (e) => fatal("Fehler: " + (e.message || "unbekannt"), e.error && e.error.stack));
    addEventListener("unhandledrejection", (e) => {
        const r = e.reason;
        fatal("Unbehandelte Ablehnung: " + (r && r.message ? r.message : String(r)), r && r.stack);
    });
})

EM_JS(void, crash_js_uninstall, (void), { if (globalThis.nhalCrash) globalThis.nhalCrash.active = false; })

EM_JS(void, crash_js_write, (const char* reason, char* path, int cap), {
    const r = globalThis.nhalCrash.write(UTF8ToString(reason), new Error().stack);
    if (cap > 0) stringToUTF8(r.path, path, cap);
})

/* 0 = gefunden, 1 = keiner, 2 = Puffer zu klein */
EM_JS(int, crash_js_previous, (char* path, int cap), {
    const c = globalThis.nhalCrash;
    let entry = null;
    try { entry = typeof localStorage !== "undefined" ? JSON.parse(localStorage.getItem("nhal.crash." + c.app)) : null; }
    catch (e) { entry = null; }
    if (!entry || entry.session === c.session || !entry.name) return 1;
    const p = c.dir + "/" + entry.name;
    if (lengthBytesUTF8(p) + 1 > cap) return 2;
    try { FS.writeFile(p, entry.text); } catch (e) { return 1; }
    stringToUTF8(p, path, cap);
    return 0;
})
/* clang-format on */

static bool g_installed;

static bool valid_app(const char* n) {
    if (!n || !n[0] || strlen(n) > 48) return false;
    for (const char* p = n; *p; ++p) {
        const char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
              c == '-'))
            return false;
    }
    return true;
}

static nhal_status cr_install(const nhal_crash_desc* d) {
    if (!d || !d->directory || !d->directory[0]) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "directory fehlt");
    if (!valid_app(d->app_name)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "app_name: 1–48 Zeichen aus A–Z, a–z, 0–9, . _ -");
    struct stat st;
    if (stat(d->directory, &st) != 0 || !S_ISDIR(st.st_mode))
        return nhal_status_error(NHAL_ERR_NOT_FOUND, "directory gibt es nicht");
    crash_js_install(d->directory, d->app_name, d->app_version ? d->app_version : "");
    g_installed = true;
    return nhal_status_ok();
}

static void cr_uninstall(void) {
    if (g_installed) crash_js_uninstall();
    g_installed = false;
}

static nhal_status cr_write_report(const char* reason, char* path, size_t cap) {
    if (path && cap) path[0] = '\0';
    if (!g_installed) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "install() fehlt");
    crash_js_write(reason && reason[0] ? reason : "(ohne Grund)", path, path ? (int)cap : 0);
    return nhal_status_ok();
}

static nhal_status cr_previous(char* path, size_t cap) {
    if (path && cap) path[0] = '\0';
    if (!g_installed) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "install() fehlt");
    if (!path || !cap) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer fehlt");
    const int r = crash_js_previous(path, (int)cap);
    if (r == 2) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer zu klein für den Pfad");
    if (r) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Kein Bericht eines früheren Laufs");
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    g_installed = false;
    return nhal_status_ok();
}

static void feature_shutdown(void) { cr_uninstall(); }

/* Keine Speicherabzüge auf dieser Plattform. */
static nhal_status cr_set_core_dump(nhal_crash_core_dump mode) {
    if (mode == NHAL_CRASH_CORE_DUMP_SYSTEM) return nhal_status_ok();
    if (mode != NHAL_CRASH_CORE_DUMP_OFF && mode != NHAL_CRASH_CORE_DUMP_ON)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Unbekannter Modus");
    return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Keine Speicherabzüge auf dieser Plattform");
}

static nhal_status cr_core_dump_info(bool* enabled, char* location, size_t capacity) {
    if (enabled) *enabled = false;
    if (location && capacity) location[0] = '\0';
    return nhal_status_ok();
}

static const nhal_sys_crash_report_v1 table = {
    sizeof(nhal_sys_crash_report_v1), cr_install, cr_uninstall, cr_write_report, cr_previous, cr_set_core_dump,
    cr_core_dump_info,
};

const nhal_feature_impl nhal_impl_sys_crash_report = { 1u, feature_init, feature_shutdown, &table };
