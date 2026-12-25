/*
 * proc.spawn – Windows (CreateProcessW im Job-Objekt).
 *
 * Der Prozess startet angehalten, kommt in ein eigenes Job-Objekt und läuft
 * erst dann los; so gehören auch seine Kinder zur Gruppe. Ohne KEEP_RUNNING
 * hat der Job JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE: Endet die App – auch durch
 * einen Absturz –, beendet Windows die Gruppe. Vererbt werden nur die drei
 * Standard-Griffe (PROC_THREAD_ATTRIBUTE_HANDLE_LIST). Ausgaben liest NHAL
 * mit PeekNamedPipe nicht blockierend; die Eingabe läuft im Modus PIPE_NOWAIT.
 * wait() prüft im Millisekundentakt.
 *
 * NHAL_PROC_PTY: ConPTY (CreatePseudoConsole, zur Laufzeit geholt, ab
 * Windows 10 1809). Ein- und Ausgabe laufen über zwei Leitungen zur
 * Pseudokonsole. Sie hält die Ausgabe offen, bis sie geschlossen wird; nach
 * dem Ende des Programms schließt NHAL sie auf einem eigenen Thread (ältere
 * Windows warten dabei, bis die letzte Ausgabe gelesen ist).
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "nhal/features/proc/spawn.h"
#include "nhal/nhal_backend.h"
#include "windows/fs/path.h"

#include <string.h>
#include <wchar.h>

typedef void* nhal_hpcon;
typedef HRESULT(WINAPI* create_pc_fn)(COORD, HANDLE, HANDLE, DWORD, nhal_hpcon*);
typedef HRESULT(WINAPI* resize_pc_fn)(nhal_hpcon, COORD);
typedef void(WINAPI* close_pc_fn)(nhal_hpcon);
#define NHAL_ATTR_PSEUDOCONSOLE ((DWORD_PTR)0x00020016) /* PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE */

static create_pc_fn g_create_pc;
static resize_pc_fn g_resize_pc;
static close_pc_fn g_close_pc;

struct nhal_proc {
    HANDLE process, job;
    nhal_hpcon pty;          /* ConPTY, NULL = ohne */
    HANDLE pty_closer;       /* Thread, der die Pseudokonsole schließt */
    DWORD pid;
    uint32_t flags;
    HANDLE in, out, err; /* Seite der App, NULL = keine Leitung */
    bool out_eof, err_eof;
    bool exited;
    nhal_proc_exit exit;
    struct nhal_proc* next;
};

static const nhal_allocator* g_alloc;
static SRWLOCK g_lock = SRWLOCK_INIT;
static struct nhal_proc* g_all;

static nhal_status bad(const char* why) { return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, why); }

static void close_h(HANDLE* h) {
    if (*h && *h != INVALID_HANDLE_VALUE) CloseHandle(*h);
    *h = NULL;
}

/* ── Breite Texte ───────────────────────────────────────────────────────── */

typedef struct wbuf {
    wchar_t* p;
    size_t len, cap; /* Zeichen */
    bool fail;
} wbuf;

static void wb_put(wbuf* b, const wchar_t* s, size_t n) {
    if (b->fail) return;
    if (b->len + n + 1u > b->cap) {
        size_t cap = b->cap ? b->cap * 2u : 256u;
        while (cap < b->len + n + 1u) cap *= 2u;
        wchar_t* q = (wchar_t*)g_alloc->alloc(g_alloc->user, cap * sizeof(wchar_t), _Alignof(wchar_t));
        if (!q) {
            b->fail = true;
            return;
        }
        if (b->p) {
            memcpy(q, b->p, b->len * sizeof(wchar_t));
            g_alloc->free(g_alloc->user, b->p, b->cap * sizeof(wchar_t));
        }
        b->p = q;
        b->cap = cap;
    }
    memcpy(b->p + b->len, s, n * sizeof(wchar_t));
    b->len += n;
    b->p[b->len] = 0;
}

static void wb_free(wbuf* b) {
    if (b->p) g_alloc->free(g_alloc->user, b->p, b->cap * sizeof(wchar_t));
    b->p = NULL;
    b->len = b->cap = 0;
}

/* UTF-8 an b anhängen (ohne Umbau von '/'). false = kein gültiges UTF-8. */
static bool wb_utf8(wbuf* b, const char* s) {
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (n <= 0) return false;
    if (n == 1) return true; /* leer */
    wchar_t small[256];
    wchar_t* w = small;
    size_t bytes = 0;
    if (n > 256) {
        bytes = (size_t)n * sizeof(wchar_t);
        w = (wchar_t*)g_alloc->alloc(g_alloc->user, bytes, _Alignof(wchar_t));
        if (!w) {
            b->fail = true;
            return true;
        }
    }
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n);
    wb_put(b, w, (size_t)n - 1u);
    if (w != small) g_alloc->free(g_alloc->user, w, bytes);
    return true;
}

/* Ein Argument nach den Regeln von CommandLineToArgvW bzw. der C-Laufzeit. */
static bool wb_arg(wbuf* b, const char* arg) {
    wbuf a = { 0 };
    if (!wb_utf8(&a, arg)) return false;
    const wchar_t* s = a.p ? a.p : L"";
    const bool plain = a.len && !wcspbrk(s, L" \t\n\v\"");
    if (plain) {
        wb_put(b, s, a.len);
    } else {
        wb_put(b, L"\"", 1);
        size_t slashes = 0;
        for (size_t i = 0; i < a.len; ++i) {
            if (s[i] == L'\\') {
                ++slashes;
                continue;
            }
            if (s[i] == L'"') { /* Backslashes davor verdoppeln, dann \" */
                for (size_t k = 0; k < slashes * 2u + 1u; ++k) wb_put(b, L"\\", 1);
            } else {
                for (size_t k = 0; k < slashes; ++k) wb_put(b, L"\\", 1);
            }
            slashes = 0;
            wb_put(b, s + i, 1);
        }
        for (size_t k = 0; k < slashes * 2u; ++k) wb_put(b, L"\\", 1); /* vor dem schließenden " */
        wb_put(b, L"\"", 1);
    }
    wb_free(&a);
    return true;
}

/* ── Umgebung ───────────────────────────────────────────────────────────── */

static size_t wname_len(const wchar_t* e) {
    const wchar_t* eq = wcschr(e[0] == L'=' ? e + 1 : e, L'='); /* "=C:=C:\..." beginnt mit = */
    return eq ? (size_t)(eq - e) : wcslen(e);
}

/* Block "A=1\0B=2\0\0": geerbte ohne die genannten Namen (Groß/klein egal), dann die mit '='. */
static bool build_env(const char* const* env, wbuf* out) {
    wbuf names[64];
    size_t count = 0;
    bool ok = true;
    for (size_t i = 0; env[i] && ok; ++i) {
        if (count == 64) {
            ok = false;
            break;
        }
        memset(&names[count], 0, sizeof names[count]);
        if (!wb_utf8(&names[count], env[i]) || names[count].fail) ok = false;
        ++count;
    }
    wchar_t* block = ok ? GetEnvironmentStringsW() : NULL;
    if (ok && !block) ok = false;
    for (const wchar_t* e = block; ok && *e; e += wcslen(e) + 1u) {
        const size_t n = wname_len(e);
        bool skip = false;
        for (size_t i = 0; i < count && !skip; ++i) {
            const size_t m = names[i].p ? wname_len(names[i].p) : 0u;
            skip = m == n && _wcsnicmp(names[i].p, e, n) == 0;
        }
        if (!skip) wb_put(out, e, wcslen(e) + 1u);
    }
    for (size_t i = 0; ok && i < count; ++i) {
        if (names[i].p && wcschr(names[i].p, L'=')) wb_put(out, names[i].p, names[i].len + 1u);
    }
    if (ok) wb_put(out, L"\0", 1); /* Abschluss (zweites 0 hängt wb_put an) */
    if (block) FreeEnvironmentStringsW(block);
    for (size_t i = 0; i < count; ++i) wb_free(&names[i]);
    return ok && !out->fail;
}

/* ── Starten ────────────────────────────────────────────────────────────── */

static HANDLE inheritable_copy(HANDLE h) {
    HANDLE dup = NULL;
    if (!h || h == INVALID_HANDLE_VALUE) return NULL;
    if (!DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &dup, 0, TRUE, DUPLICATE_SAME_ACCESS)) return NULL;
    return dup;
}

static HANDLE open_nul(bool write) {
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE h = CreateFileW(L"NUL", write ? GENERIC_WRITE : GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                           OPEN_EXISTING, 0, NULL);
    return h == INVALID_HANDLE_VALUE ? NULL : h;
}

static nhal_status open_append(const char* path, HANDLE* out) {
    size_t bytes = 0;
    wchar_t* w = nhal_win_wide(g_alloc, path, &bytes);
    if (!w) return bad("Pfad ist kein gültiges UTF-8");
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE h = CreateFileW(w, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    const DWORD e = GetLastError();
    nhal_win_free_wide(g_alloc, w, bytes);
    if (h == INVALID_HANDLE_VALUE) return nhal_win_error(e);
    *out = h;
    return nhal_status_ok();
}

/* Leitung; child_reads: Kind liest (stdin). Seite des Kindes vererbbar, Seite der App nicht. */
static bool make_pipe(HANDLE* app, HANDLE* child, bool child_reads) {
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, FALSE };
    HANDLE r = NULL, w = NULL;
    if (!CreatePipe(&r, &w, &sa, 64u * 1024u)) return false;
    *app = child_reads ? w : r;
    *child = child_reads ? r : w;
    SetHandleInformation(*child, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    if (child_reads) {
        DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT; /* Schreiben der App kehrt sofort zurück */
        SetNamedPipeHandleState(*app, &mode, NULL, NULL);
    }
    return true;
}

static bool has_slash(const char* s) { return strchr(s, '/') || strchr(s, '\\') || strchr(s, ':'); }

/* Programm auflösen: Pfad (relativ zum Ordner der App) oder Suche im PATH. */
static nhal_status resolve_program(const char* program, bool search, wbuf* out) {
    size_t bytes = 0;
    wchar_t* w = nhal_win_wide(g_alloc, program, &bytes);
    if (!w) return bad("program ist kein gültiges UTF-8");
    wchar_t buf[MAX_PATH * 4];
    DWORD n = 0;
    if (search && !has_slash(program)) {
        n = SearchPathW(NULL, w, L".exe", (DWORD)(sizeof buf / sizeof buf[0]), buf, NULL);
    } else {
        n = GetFullPathNameW(w, (DWORD)(sizeof buf / sizeof buf[0]), buf, NULL);
        if (n && n < sizeof buf / sizeof buf[0]) {
            const DWORD a = GetFileAttributesW(buf);
            if (a == INVALID_FILE_ATTRIBUTES) n = 0;
            else if (a & FILE_ATTRIBUTE_DIRECTORY) {
                nhal_win_free_wide(g_alloc, w, bytes);
                return bad("program ist ein Ordner");
            }
        }
    }
    nhal_win_free_wide(g_alloc, w, bytes);
    if (!n || n >= sizeof buf / sizeof buf[0]) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Programm nicht gefunden");
    wb_put(out, buf, n);
    return out->fail ? nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher") : nhal_status_ok();
}

static DWORD WINAPI close_pty_main(LPVOID arg) {
    g_close_pc((nhal_hpcon)arg);
    return 0;
}

/* Pseudokonsole schließen, ohne die App aufzuhalten: danach bricht die Ausgabeleitung ab. */
static void close_pty_async(nhal_proc* p) {
    if (!p->pty || p->pty_closer) return;
    p->pty_closer = CreateThread(NULL, 0, close_pty_main, p->pty, 0, NULL);
    if (!p->pty_closer) g_close_pc(p->pty);
    p->pty = NULL;
}

static nhal_status pw_resize(nhal_proc* p, uint16_t cols, uint16_t rows) {
    if (!p) return bad("p ist NULL");
    if (!(p->flags & NHAL_PROC_PTY)) return bad("Ohne NHAL_PROC_PTY gestartet");
    if (!cols || !rows || cols > 32767 || rows > 32767) return bad("cols und rows: 1 … 32767");
    if (!p->pty) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Pseudokonsole ist schon zu");
    COORD size = { (SHORT)cols, (SHORT)rows };
    if (FAILED(g_resize_pc(p->pty, size))) return nhal_status_error(NHAL_ERR_IO, "ResizePseudoConsole schlug fehl");
    return nhal_status_ok();
}

static nhal_status pw_spawn(const nhal_proc_desc* d, nhal_proc** out) {
    if (!out) return bad("out ist NULL");
    *out = NULL;
    if (!d || d->struct_size < NHAL_PROC_DESC_MIN_SIZE) return bad("desc fehlt oder struct_size zu klein");
    if (!d->program || !d->program[0]) return bad("program fehlt");
    const uint32_t f = d->flags;
    const bool use_pty = (f & NHAL_PROC_PTY) != 0;
    if (use_pty && ((f & (NHAL_PROC_PIPE_STDIN | NHAL_PROC_PIPE_STDOUT | NHAL_PROC_PIPE_STDERR | NHAL_PROC_MERGE_STDERR)) ||
                    d->stdout_file || d->stderr_file))
        return bad("NHAL_PROC_PTY nicht zusammen mit Leitungen oder Dateien");
    if (use_pty && (!g_create_pc || !g_resize_pc || !g_close_pc))
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Pseudo-Terminal braucht ConPTY (ab Windows 10 1809)");
    if ((f & NHAL_PROC_PIPE_STDOUT) && d->stdout_file) return bad("PIPE_STDOUT und stdout_file schließen sich aus");
    if ((f & NHAL_PROC_PIPE_STDERR) && (f & NHAL_PROC_MERGE_STDERR)) return bad("PIPE_STDERR und MERGE_STDERR schließen sich aus");
    if (d->stderr_file && (f & (NHAL_PROC_PIPE_STDERR | NHAL_PROC_MERGE_STDERR)))
        return bad("stderr_file mit PIPE_STDERR oder MERGE_STDERR");

    wbuf app = { 0 }, cmd = { 0 }, dir = { 0 }, envb = { 0 };
    nhal_status st = resolve_program(d->program, (f & NHAL_PROC_SEARCH_PATH) != 0, &app);
    if (!st.code && d->cwd) {
        size_t bytes = 0;
        wchar_t* w = nhal_win_wide(g_alloc, d->cwd, &bytes);
        if (!w) st = bad("cwd ist kein gültiges UTF-8");
        else {
            const DWORD a = GetFileAttributesW(w);
            if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY))
                st = nhal_status_error(NHAL_ERR_NOT_FOUND, "Arbeitsordner gibt es nicht");
            else wb_put(&dir, w, wcslen(w));
            nhal_win_free_wide(g_alloc, w, bytes);
        }
    }
    if (!st.code) {
        bool ok = wb_arg(&cmd, d->program);
        for (size_t i = 0; ok && d->args && d->args[i]; ++i) {
            wb_put(&cmd, L" ", 1);
            ok = wb_arg(&cmd, d->args[i]);
        }
        if (!ok) st = bad("Argument ist kein gültiges UTF-8");
        else if (cmd.fail) st = nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher");
        else if (cmd.len >= 32767u) st = bad("Befehlszeile zu lang (Windows: 32767 Zeichen)");
    }
    if (!st.code && d->env && !build_env(d->env, &envb)) st = bad("env ungültig (UTF-8, höchstens 64 Einträge)");

    nhal_proc* p = NULL;
    HANDLE c_in = NULL, c_out = NULL, c_err = NULL, a_in = NULL, a_out = NULL, a_err = NULL;
    if (!st.code) {
        p = (nhal_proc*)g_alloc->alloc(g_alloc->user, sizeof *p, _Alignof(nhal_proc));
        if (!p) st = nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Prozess");
        else memset(p, 0, sizeof *p);
    }
    nhal_hpcon hpc = NULL;
    if (!st.code && use_pty) {
        /* Zwei Leitungen: App schreibt → Konsole liest; Konsole schreibt → App liest. */
        SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, FALSE };
        HANDLE in_r = NULL, out_w = NULL;
        if (!CreatePipe(&in_r, &a_in, &sa, 0) || !CreatePipe(&a_out, &out_w, &sa, 0)) {
            st = nhal_win_error(GetLastError());
        } else {
            const uint16_t cols = d->struct_size >= offsetof(nhal_proc_desc, pty_cols) + sizeof d->pty_cols && d->pty_cols ? d->pty_cols : 80;
            const uint16_t rows = d->struct_size >= offsetof(nhal_proc_desc, pty_rows) + sizeof d->pty_rows && d->pty_rows ? d->pty_rows : 24;
            COORD size = { (SHORT)cols, (SHORT)rows };
            if (FAILED(g_create_pc(size, in_r, out_w, 0, &hpc))) st = nhal_status_error(NHAL_ERR_UNAVAILABLE, "CreatePseudoConsole schlug fehl");
            DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
            SetNamedPipeHandleState(a_in, &mode, NULL, NULL);
        }
        close_h(&in_r); /* die Konsole hat eigene Kopien */
        close_h(&out_w);
    }
    /* Standard-Griffe des Kindes */
    if (!st.code && !use_pty) {
        if (f & NHAL_PROC_PIPE_STDIN) {
            if (!make_pipe(&a_in, &c_in, true)) st = nhal_win_error(GetLastError());
        } else if (!(c_in = open_nul(false))) st = nhal_win_error(GetLastError());
    }
    if (!st.code && !use_pty) {
        if (f & NHAL_PROC_PIPE_STDOUT) {
            if (!make_pipe(&a_out, &c_out, false)) st = nhal_win_error(GetLastError());
        } else if (d->stdout_file) st = open_append(d->stdout_file, &c_out);
        else if (!(c_out = inheritable_copy(GetStdHandle(STD_OUTPUT_HANDLE))) && !(c_out = open_nul(true)))
            st = nhal_win_error(GetLastError());
    }
    if (!st.code && !use_pty) {
        if (f & NHAL_PROC_MERGE_STDERR) c_err = NULL; /* gleich c_out, siehe unten */
        else if (f & NHAL_PROC_PIPE_STDERR) {
            if (!make_pipe(&a_err, &c_err, false)) st = nhal_win_error(GetLastError());
        } else if (d->stderr_file) st = open_append(d->stderr_file, &c_err);
        else if (!(c_err = inheritable_copy(GetStdHandle(STD_ERROR_HANDLE))) && !(c_err = open_nul(true)))
            st = nhal_win_error(GetLastError());
    }

    LPPROC_THREAD_ATTRIBUTE_LIST attrs = NULL;
    SIZE_T attr_bytes = 0;
    HANDLE list[3];
    DWORD nlist = 0;
    if (!st.code) {
        if (!use_pty) {
            list[nlist++] = c_in;
            list[nlist++] = c_out;
            if (c_err && c_err != c_out) list[nlist++] = c_err;
        }
        InitializeProcThreadAttributeList(NULL, 1, 0, &attr_bytes);
        attrs = (LPPROC_THREAD_ATTRIBUTE_LIST)g_alloc->alloc(g_alloc->user, attr_bytes, 16);
        const bool ok = attrs && InitializeProcThreadAttributeList(attrs, 1, 0, &attr_bytes) &&
                        (use_pty ? UpdateProcThreadAttribute(attrs, 0, NHAL_ATTR_PSEUDOCONSOLE, hpc, sizeof hpc, NULL, NULL)
                                 : UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, list, nlist * sizeof(HANDLE), NULL, NULL));
        if (!ok) st = nhal_status_error(NHAL_ERR_UNAVAILABLE, "Attributliste für CreateProcessW");
    }
    if (!st.code) {
        p->job = CreateJobObjectW(NULL, NULL);
        if (p->job) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
            memset(&li, 0, sizeof li);
            if (!(f & NHAL_PROC_KEEP_RUNNING)) li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(p->job, JobObjectExtendedLimitInformation, &li, sizeof li);
        }
        STARTUPINFOEXW si;
        memset(&si, 0, sizeof si);
        si.StartupInfo.cb = sizeof si;
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        if (use_pty) {
            /* Keine geerbten Griffe: Das Kind bekommt seine Standard-Griffe von der Pseudokonsole. */
            si.StartupInfo.hStdInput = si.StartupInfo.hStdOutput = si.StartupInfo.hStdError = INVALID_HANDLE_VALUE;
        } else {
            si.StartupInfo.hStdInput = c_in;
            si.StartupInfo.hStdOutput = c_out;
            si.StartupInfo.hStdError = c_err ? c_err : c_out;
        }
        si.lpAttributeList = attrs;
        PROCESS_INFORMATION pi;
        memset(&pi, 0, sizeof pi);
        const DWORD create = CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT |
                             (use_pty ? 0 : (CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP));
        if (!CreateProcessW(app.p, cmd.p, NULL, NULL, use_pty ? FALSE : TRUE, create, envb.p, dir.p, &si.StartupInfo, &pi)) {
            const DWORD e = GetLastError();
            st = e == ERROR_BAD_EXE_FORMAT ? bad("Datei ist kein Programm") : nhal_win_error(e);
            if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND)
                st = nhal_status_error(NHAL_ERR_NOT_FOUND, "Programm nicht gefunden");
        } else {
            if (p->job && !AssignProcessToJobObject(p->job, pi.hProcess)) close_h(&p->job); /* dann ohne Gruppe */
            ResumeThread(pi.hThread);
            CloseHandle(pi.hThread);
            p->process = pi.hProcess;
            p->pid = pi.dwProcessId;
        }
    }
    if (attrs) {
        DeleteProcThreadAttributeList(attrs);
        g_alloc->free(g_alloc->user, attrs, attr_bytes);
    }
    close_h(&c_in);
    close_h(&c_out);
    close_h(&c_err);
    wb_free(&app);
    wb_free(&cmd);
    wb_free(&dir);
    wb_free(&envb);
    if (st.code) {
        close_h(&a_in);
        close_h(&a_out);
        close_h(&a_err);
        if (hpc) g_close_pc(hpc);
        if (p) {
            close_h(&p->job);
            g_alloc->free(g_alloc->user, p, sizeof *p);
        }
        return st;
    }
    p->flags = f;
    p->in = a_in;
    p->out = a_out;
    p->err = a_err;
    p->pty = hpc;
    AcquireSRWLockExclusive(&g_lock);
    p->next = g_all;
    g_all = p;
    ReleaseSRWLockExclusive(&g_lock);
    *out = p;
    return nhal_status_ok();
}

static uint64_t pw_pid(const nhal_proc* p) { return p ? (uint64_t)p->pid : 0u; }

/* ── Ende ───────────────────────────────────────────────────────────────── */

static bool poll_exit(nhal_proc* p) {
    if (p->exited) return true;
    if (WaitForSingleObject(p->process, 0) != WAIT_OBJECT_0) return false;
    DWORD code = 0;
    GetExitCodeProcess(p->process, &code);
    p->exited = true;
    p->exit.exit_code = (int32_t)code;
    p->exit.signal = 0;
    return true;
}

static nhal_status pw_status(nhal_proc* p, nhal_proc_exit* out) {
    if (!p) return bad("p ist NULL");
    if (!poll_exit(p)) return nhal_status_error(NHAL_ERR_BUSY, "Läuft noch");
    if (out) *out = p->exit;
    return nhal_status_ok();
}

/* ── Leitungen ──────────────────────────────────────────────────────────── */

static nhal_status pw_write(nhal_proc* p, const void* data, size_t size, size_t* written) {
    if (written) *written = 0;
    if (!p || (!data && size)) return bad("p oder data fehlt");
    if (!p->in) return bad("Ohne NHAL_PROC_PIPE_STDIN oder Eingabe schon geschlossen");
    if (!size) return nhal_status_ok();
    DWORD n = 0;
    const DWORD want = size > 0x10000u ? 0x10000u : (DWORD)size;
    if (!WriteFile(p->in, data, want, &n, NULL)) {
        const DWORD e = GetLastError();
        if (e == ERROR_NO_DATA || e == ERROR_BROKEN_PIPE || e == ERROR_PIPE_NOT_CONNECTED)
            return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Programm liest nicht mehr (beendet)");
        return nhal_win_error(e);
    }
    if (!n) return nhal_status_error(NHAL_ERR_BUSY, "Leitung gerade voll");
    if (written) *written = n;
    return nhal_status_ok();
}

static nhal_status pw_close_stdin(nhal_proc* p) {
    if (!p) return bad("p ist NULL");
    if (p->flags & NHAL_PROC_PTY) return bad("Mit NHAL_PROC_PTY: Dateiende als Strg+Z und Enter schreiben");
    if (!p->in && !(p->flags & NHAL_PROC_PIPE_STDIN)) return bad("Ohne NHAL_PROC_PIPE_STDIN");
    close_h(&p->in);
    return nhal_status_ok();
}

/* 1 = Daten da, 0 = nichts, -1 = zu und leer */
static int peek(HANDLE h, DWORD* avail) {
    DWORD a = 0;
    if (!PeekNamedPipe(h, NULL, 0, NULL, &a, NULL)) return -1;
    if (avail) *avail = a;
    return a ? 1 : 0;
}

static nhal_status pw_read(nhal_proc* p, nhal_proc_stream s, void* buffer, size_t capacity, size_t* received) {
    if (received) *received = 0;
    if (!p || (!buffer && capacity)) return bad("p oder buffer fehlt");
    if (s != NHAL_PROC_STDOUT && s != NHAL_PROC_STDERR) return bad("Unbekannte Leitung");
    if ((p->flags & NHAL_PROC_PTY) && s == NHAL_PROC_STDERR) return bad("Mit NHAL_PROC_PTY kommt alles über NHAL_PROC_STDOUT");
    HANDLE* h = s == NHAL_PROC_STDOUT ? &p->out : &p->err;
    bool* eof = s == NHAL_PROC_STDOUT ? &p->out_eof : &p->err_eof;
    if (!*h) {
        if (*eof) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Leitung zu und leer");
        return bad(s == NHAL_PROC_STDOUT ? "Ohne NHAL_PROC_PIPE_STDOUT" : "Ohne NHAL_PROC_PIPE_STDERR");
    }
    if (!capacity) return nhal_status_ok();
    DWORD avail = 0;
    const int r = peek(*h, &avail);
    if (r < 0) {
        close_h(h);
        *eof = true;
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Leitung zu und leer");
    }
    if (!r) {
        if (p->pty && poll_exit(p)) close_pty_async(p); /* Programm fort: Konsole zu, dann bricht die Leitung ab */
        return nhal_status_error(NHAL_ERR_BUSY, "Gerade nichts da");
    }
    DWORD n = 0;
    const DWORD want = (DWORD)(capacity < avail ? capacity : avail); /* blockiert nicht: so viel ist da */
    if (!ReadFile(*h, buffer, want, &n, NULL)) return nhal_win_error(GetLastError());
    if (received) *received = n;
    return nhal_status_ok();
}

static nhal_status pw_wait(nhal_proc* p, uint32_t events, uint64_t timeout_ns, uint32_t* ready) {
    if (ready) *ready = 0;
    if (!p) return bad("p ist NULL");
    const uint32_t known = NHAL_PROC_READABLE_STDOUT | NHAL_PROC_READABLE_STDERR | NHAL_PROC_EXITED;
    if (!events || (events & ~known)) return bad("events leer oder unbekannt");
    if ((events & NHAL_PROC_READABLE_STDOUT) && !p->out && !p->out_eof) return bad("Ohne NHAL_PROC_PIPE_STDOUT");
    if ((events & NHAL_PROC_READABLE_STDERR) && !p->err && !p->err_eof) return bad("Ohne NHAL_PROC_PIPE_STDERR");
    const ULONGLONG start = GetTickCount64();
    const bool pipes = (events & (NHAL_PROC_READABLE_STDOUT | NHAL_PROC_READABLE_STDERR)) != 0;
    for (;;) {
        uint32_t r = 0;
        if (events & NHAL_PROC_READABLE_STDOUT) {
            if (p->out_eof || (p->out && peek(p->out, NULL) != 0)) r |= NHAL_PROC_READABLE_STDOUT;
        }
        if (events & NHAL_PROC_READABLE_STDERR) {
            if (p->err_eof || (p->err && peek(p->err, NULL) != 0)) r |= NHAL_PROC_READABLE_STDERR;
        }
        if ((events & NHAL_PROC_EXITED) && poll_exit(p)) r |= NHAL_PROC_EXITED;
        if (p->pty && (events & NHAL_PROC_READABLE_STDOUT) && poll_exit(p)) close_pty_async(p);
        if (r) {
            if (ready) *ready = r;
            return nhal_status_ok();
        }
        const uint64_t spent = (uint64_t)(GetTickCount64() - start) * 1000000ull;
        if (spent >= timeout_ns) return nhal_status_error(NHAL_ERR_BUSY, "Zeit um");
        const uint64_t left_ms = (timeout_ns - spent + 999999u) / 1000000u;
        DWORD slice = left_ms > 1000u ? 1000u : (DWORD)left_ms;
        if (pipes && slice > 1u) slice = 1u; /* Leitungen im Millisekundentakt prüfen */
        if (events & NHAL_PROC_EXITED) WaitForSingleObject(p->process, slice);
        else Sleep(slice);
    }
}

/* ── Beenden ────────────────────────────────────────────────────────────── */

typedef struct close_ctx {
    const DWORD* pids;
    DWORD count;
    int posted;
} close_ctx;

static BOOL CALLBACK post_close(HWND h, LPARAM lp) {
    close_ctx* c = (close_ctx*)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    for (DWORD i = 0; i < c->count; ++i) {
        if (c->pids[i] == pid && IsWindowVisible(h)) {
            PostMessageW(h, WM_CLOSE, 0, 0);
            ++c->posted;
        }
    }
    return TRUE;
}

static nhal_status pw_terminate(nhal_proc* p, bool force) {
    if (!p) return bad("p ist NULL");
    if (force) {
        if (p->job) TerminateJobObject(p->job, 1);
        else if (!poll_exit(p)) TerminateProcess(p->process, 1);
        return nhal_status_ok();
    }
    if (poll_exit(p)) return nhal_status_ok();
    /* Höflich: WM_CLOSE an die Fenster aller Prozesse der Gruppe. */
    struct {
        JOBOBJECT_BASIC_PROCESS_ID_LIST head;
        ULONG_PTR more[255];
    } ids;
    memset(&ids, 0, sizeof ids);
    DWORD pids[256];
    DWORD count = 0;
    if (p->job && QueryInformationJobObject(p->job, JobObjectBasicProcessIdList, &ids, sizeof ids, NULL)) {
        for (DWORD i = 0; i < ids.head.NumberOfProcessIdsInList && count < 256; ++i)
            pids[count++] = (DWORD)ids.head.ProcessIdList[i];
    } else {
        pids[count++] = p->pid;
    }
    close_ctx c = { pids, count, 0 };
    EnumWindows(post_close, (LPARAM)&c);
    if (!c.posted) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Programm hat kein Fenster – nur hart beenden geht");
    return nhal_status_ok();
}

static void unlink_proc(nhal_proc* p) {
    AcquireSRWLockExclusive(&g_lock);
    for (nhal_proc** q = &g_all; *q; q = &(*q)->next) {
        if (*q == p) {
            *q = p->next;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

static void finish(nhal_proc* p) {
    close_h(&p->in);
    close_h(&p->out); /* zuerst die Leitungen: dann wartet ClosePseudoConsole auf niemanden */
    close_h(&p->err);
    if (p->pty) g_close_pc(p->pty);
    p->pty = NULL;
    if (p->pty_closer) {
        WaitForSingleObject(p->pty_closer, 5000);
        close_h(&p->pty_closer);
    }
    if (!(p->flags & NHAL_PROC_KEEP_RUNNING)) {
        pw_terminate(p, true);
        WaitForSingleObject(p->process, 5000);
    }
    close_h(&p->job); /* KEEP_RUNNING: Job ohne KILL_ON_JOB_CLOSE, die Gruppe läuft weiter */
    close_h(&p->process);
    g_alloc->free(g_alloc->user, p, sizeof *p);
}

static void pw_close(nhal_proc* p) {
    if (!p) return;
    unlink_proc(p);
    finish(p);
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    g_all = NULL;
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    g_create_pc = k32 ? (create_pc_fn)(void*)GetProcAddress(k32, "CreatePseudoConsole") : NULL;
    g_resize_pc = k32 ? (resize_pc_fn)(void*)GetProcAddress(k32, "ResizePseudoConsole") : NULL;
    g_close_pc = k32 ? (close_pc_fn)(void*)GetProcAddress(k32, "ClosePseudoConsole") : NULL;
    return nhal_status_ok();
}

static void feature_shutdown(void) {
    AcquireSRWLockExclusive(&g_lock);
    nhal_proc* p = g_all;
    g_all = NULL;
    ReleaseSRWLockExclusive(&g_lock);
    while (p) {
        nhal_proc* next = p->next;
        finish(p);
        p = next;
    }
}

static const nhal_proc_spawn_v1 table = {
    sizeof(nhal_proc_spawn_v1), pw_spawn, pw_pid, pw_write, pw_close_stdin, pw_read, pw_wait, pw_status, pw_terminate, pw_close,
    pw_resize,
};

const nhal_feature_impl nhal_impl_proc_spawn = { 1u, feature_init, feature_shutdown, &table };
