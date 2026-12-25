/*
 * fs.file – Windows (Win32, UTF-16-Pfade).
 */
#include "nhal/features/fs/file.h"
#include "windows/fs/path.h"

#include <string.h>
#include <wchar.h>
#include <winioctl.h>

/* Aus ntifs.h (nicht im SDK für Anwendungen): Inhalt eines Reparse-Punkts. */
typedef struct nhal_reparse_buffer {
    ULONG tag;
    USHORT data_length;
    USHORT reserved;
    USHORT substitute_offset;
    USHORT substitute_length;
    USHORT print_offset;
    USHORT print_length;
    ULONG flags; /* nur bei IO_REPARSE_TAG_SYMLINK */
    WCHAR path[1];
} nhal_reparse_buffer;

#ifndef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
#define SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE 0x2
#endif

struct nhal_file {
    HANDLE handle;
    bool append;
};

static const nhal_allocator* g_alloc = NULL;

#define INVALID_PATH nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pfad ist leer oder kein gültiges UTF-8")

static nhal_status file_open(const char* path, uint32_t flags, nhal_file** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!path || !*path) return INVALID_PATH;
    const bool r = (flags & NHAL_FILE_READ) != 0;
    const bool w = (flags & (NHAL_FILE_WRITE | NHAL_FILE_APPEND)) != 0;
    if (!r && !w) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Weder READ noch WRITE angegeben");
    if ((flags & (NHAL_FILE_CREATE | NHAL_FILE_TRUNCATE)) && !w) {
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "CREATE/TRUNCATE nur zusammen mit WRITE");
    }
    DWORD access = (r ? GENERIC_READ : 0) | (w ? GENERIC_WRITE : 0);
    DWORD disposition;
    const bool create = (flags & NHAL_FILE_CREATE) != 0;
    const bool trunc = (flags & NHAL_FILE_TRUNCATE) != 0;
    if (create && (flags & NHAL_FILE_EXCLUSIVE)) disposition = CREATE_NEW;
    else if (create && trunc) disposition = CREATE_ALWAYS;
    else if (create) disposition = OPEN_ALWAYS;
    else if (trunc) disposition = TRUNCATE_EXISTING;
    else disposition = OPEN_EXISTING;

    size_t wbytes = 0;
    wchar_t* wpath = nhal_win_wide(g_alloc, path, &wbytes);
    if (!wpath) return INVALID_PATH;
    nhal_file* f = (nhal_file*)g_alloc->alloc(g_alloc->user, sizeof(nhal_file), _Alignof(nhal_file));
    if (!f) {
        nhal_win_free_wide(g_alloc, wpath, wbytes);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Datei");
    }
    const DWORD attr = GetFileAttributesW(wpath);
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) { /* wie POSIX: EISDIR */
        nhal_win_free_wide(g_alloc, wpath, wbytes);
        g_alloc->free(g_alloc->user, f, sizeof(nhal_file));
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pfad ist ein Ordner");
    }
    HANDLE h = CreateFileW(wpath, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           disposition, FILE_ATTRIBUTE_NORMAL, NULL);
    const DWORD err = GetLastError();
    nhal_win_free_wide(g_alloc, wpath, wbytes);
    if (h == INVALID_HANDLE_VALUE) {
        g_alloc->free(g_alloc->user, f, sizeof(nhal_file));
        return nhal_win_error(err);
    }
    f->handle = h;
    f->append = (flags & NHAL_FILE_APPEND) != 0;
    *out = f;
    return nhal_status_ok();
}

static void file_close(nhal_file* f) {
    if (!f) return;
    CloseHandle(f->handle);
    g_alloc->free(g_alloc->user, f, sizeof(nhal_file));
}

static nhal_status file_read(nhal_file* f, void* dst, size_t size, size_t* done) {
    size_t total = 0;
    while (total < size) {
        const size_t left = size - total;
        const DWORD chunk = left > 0x40000000u ? 0x40000000u : (DWORD)left;
        DWORD got = 0;
        if (!ReadFile(f->handle, (unsigned char*)dst + total, chunk, &got, NULL)) {
            if (done) *done = total;
            return nhal_win_error(GetLastError());
        }
        if (got == 0) break;
        total += got;
    }
    if (done) *done = total;
    return nhal_status_ok();
}

static nhal_status file_write(nhal_file* f, const void* src, size_t size) {
    if (f->append) {
        LARGE_INTEGER zero;
        zero.QuadPart = 0;
        if (!SetFilePointerEx(f->handle, zero, NULL, FILE_END)) return nhal_win_error(GetLastError());
    }
    size_t total = 0;
    while (total < size) {
        const size_t left = size - total;
        const DWORD chunk = left > 0x40000000u ? 0x40000000u : (DWORD)left;
        DWORD put = 0;
        if (!WriteFile(f->handle, (const unsigned char*)src + total, chunk, &put, NULL)) {
            return nhal_win_error(GetLastError());
        }
        total += put;
    }
    return nhal_status_ok();
}

static nhal_status file_seek(nhal_file* f, int64_t offset, nhal_seek_origin origin, uint64_t* position) {
    if ((unsigned)origin > NHAL_SEEK_END) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Unbekannter Ursprung");
    const DWORD method = origin == NHAL_SEEK_SET ? FILE_BEGIN : origin == NHAL_SEEK_CUR ? FILE_CURRENT : FILE_END;
    LARGE_INTEGER dist, pos;
    dist.QuadPart = offset;
    if (!SetFilePointerEx(f->handle, dist, &pos, method)) return nhal_win_error(GetLastError());
    if (position) *position = (uint64_t)pos.QuadPart;
    return nhal_status_ok();
}

static nhal_status file_size(nhal_file* f, uint64_t* size) {
    LARGE_INTEGER s;
    if (!GetFileSizeEx(f->handle, &s)) return nhal_win_error(GetLastError());
    *size = (uint64_t)s.QuadPart;
    return nhal_status_ok();
}

static nhal_status file_sync(nhal_file* f) {
    if (!FlushFileBuffers(f->handle)) return nhal_win_error(GetLastError());
    return nhal_status_ok();
}

static nhal_status file_stat(const char* path, nhal_file_stat* out) {
    if (!path || !out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "path oder out ist NULL");
    out->exists = false;
    out->is_dir = false;
    out->size = 0;
    size_t wbytes = 0;
    wchar_t* wpath = nhal_win_wide(g_alloc, path, &wbytes);
    if (!wpath) return INVALID_PATH;
    WIN32_FILE_ATTRIBUTE_DATA data;
    const BOOL ok = GetFileAttributesExW(wpath, GetFileExInfoStandard, &data);
    const DWORD err = GetLastError();
    nhal_win_free_wide(g_alloc, wpath, wbytes);
    if (!ok) {
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return nhal_status_ok();
        return nhal_win_error(err);
    }
    if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        /* Symbolischer Link: wie auf POSIX gilt das Ziel. CreateFileW folgt dem Link. */
        wpath = nhal_win_wide(g_alloc, path, &wbytes);
        if (!wpath) return INVALID_PATH;
        HANDLE h = CreateFileW(wpath, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                               OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        const DWORD herr = GetLastError();
        nhal_win_free_wide(g_alloc, wpath, wbytes);
        if (h == INVALID_HANDLE_VALUE) {
            if (herr == ERROR_FILE_NOT_FOUND || herr == ERROR_PATH_NOT_FOUND) return nhal_status_ok(); /* Ziel fehlt */
            return nhal_win_error(herr);
        }
        BY_HANDLE_FILE_INFORMATION info;
        const BOOL got = GetFileInformationByHandle(h, &info);
        const DWORD ierr = GetLastError();
        CloseHandle(h);
        if (!got) return nhal_win_error(ierr);
        data.dwFileAttributes = info.dwFileAttributes;
        data.nFileSizeHigh = info.nFileSizeHigh;
        data.nFileSizeLow = info.nFileSizeLow;
    }
    out->exists = true;
    out->is_dir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    out->size = out->is_dir ? 0 : ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
    return nhal_status_ok();
}

static nhal_status file_list_dir(const char* path, nhal_dir_fn fn, void* user) {
    if (!path || !fn) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "path oder fn ist NULL");
    size_t wbytes = 0;
    wchar_t* wpath = nhal_win_wide(g_alloc, path, &wbytes);
    if (!wpath) return INVALID_PATH;
    /* "<pfad>\*" bauen */
    const size_t len = wbytes / sizeof(wchar_t) - 1;
    const size_t pbytes = (len + 3) * sizeof(wchar_t);
    wchar_t* pattern = (wchar_t*)g_alloc->alloc(g_alloc->user, pbytes, _Alignof(wchar_t));
    if (!pattern) {
        nhal_win_free_wide(g_alloc, wpath, wbytes);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher");
    }
    size_t n = 0;
    for (; n < len; ++n) pattern[n] = wpath[n];
    if (n == 0 || pattern[n - 1] != L'\\') pattern[n++] = L'\\';
    pattern[n++] = L'*';
    pattern[n] = 0;
    nhal_win_free_wide(g_alloc, wpath, wbytes);

    WIN32_FIND_DATAW data;
    HANDLE h = FindFirstFileW(pattern, &data);
    const DWORD err = GetLastError();
    g_alloc->free(g_alloc->user, pattern, pbytes);
    if (h == INVALID_HANDLE_VALUE) {
        if (err == ERROR_FILE_NOT_FOUND) return nhal_status_ok(); /* leerer Ordner */
        return nhal_win_error(err);
    }
    char name[MAX_PATH * 4];
    do {
        if (data.cFileName[0] == L'.' &&
            (data.cFileName[1] == 0 || (data.cFileName[1] == L'.' && data.cFileName[2] == 0))) {
            continue;
        }
        if (WideCharToMultiByte(CP_UTF8, 0, data.cFileName, -1, name, (int)sizeof(name), NULL, NULL) <= 0) {
            continue;
        }
        nhal_dir_entry entry;
        entry.name = name;
        entry.is_dir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        entry.size = entry.is_dir ? 0 : ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
        if (!fn(user, &entry)) break;
    } while (FindNextFileW(h, &data));
    FindClose(h);
    return nhal_status_ok();
}

static nhal_status file_make_dir(const char* path) {
    if (!path || !*path) return INVALID_PATH;
    size_t wbytes = 0;
    wchar_t* wpath = nhal_win_wide(g_alloc, path, &wbytes);
    if (!wpath) return INVALID_PATH;
    const BOOL ok = CreateDirectoryW(wpath, NULL);
    const DWORD err = GetLastError();
    nhal_win_free_wide(g_alloc, wpath, wbytes);
    return ok ? nhal_status_ok() : nhal_win_error(err);
}

static nhal_status file_rename(const char* from, const char* to) {
    if (!from || !*from || !to || !*to) return INVALID_PATH;
    size_t fbytes = 0, tbytes = 0;
    wchar_t* wfrom = nhal_win_wide(g_alloc, from, &fbytes);
    wchar_t* wto = wfrom ? nhal_win_wide(g_alloc, to, &tbytes) : NULL;
    if (!wfrom || !wto) {
        if (wfrom) nhal_win_free_wide(g_alloc, wfrom, fbytes);
        return INVALID_PATH;
    }
    /* REPLACE_EXISTING: Zieldatei ersetzen; WRITE_THROUGH: erst zurück, wenn es auf dem Datenträger steht. */
    const BOOL ok = MoveFileExW(wfrom, wto, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    const DWORD err = GetLastError();
    nhal_win_free_wide(g_alloc, wto, tbytes);
    nhal_win_free_wide(g_alloc, wfrom, fbytes);
    return ok ? nhal_status_ok() : nhal_win_error(err);
}

static nhal_status file_remove(const char* path) {
    if (!path || !*path) return INVALID_PATH;
    size_t wbytes = 0;
    wchar_t* wpath = nhal_win_wide(g_alloc, path, &wbytes);
    if (!wpath) return INVALID_PATH;
    const DWORD attr = GetFileAttributesW(wpath);
    BOOL ok;
    DWORD err;
    if (attr == INVALID_FILE_ATTRIBUTES) {
        ok = FALSE;
        err = GetLastError();
    } else {
        ok = (attr & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryW(wpath) : DeleteFileW(wpath);
        err = GetLastError();
    }
    nhal_win_free_wide(g_alloc, wpath, wbytes);
    return ok ? nhal_status_ok() : nhal_win_error(err);
}

/* Pfad als UTF-16, Ergebnis über die Hilfsfunktion; spart die Wiederholung. */
#define WITH_WIDE(path, wname, body)                                   \
    do {                                                               \
        size_t wname##_bytes = 0;                                      \
        wchar_t* wname = nhal_win_wide(g_alloc, (path), &wname##_bytes); \
        if (!wname) return INVALID_PATH;                               \
        body;                                                          \
        nhal_win_free_wide(g_alloc, wname, wname##_bytes);             \
    } while (0)

static nhal_status file_sync_dir(const char* path) {
    if (!path || !*path) return INVALID_PATH;
    nhal_status st = nhal_status_ok();
    WITH_WIDE(path, wpath, {
        const DWORD attr = GetFileAttributesW(wpath);
        if (attr == INVALID_FILE_ATTRIBUTES) {
            st = nhal_win_error(GetLastError());
        } else if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            st = nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pfad ist kein Ordner");
        } else {
            /* Ordner lassen sich mit BACKUP_SEMANTICS öffnen; FlushFileBuffers schreibt
             * dann die Einträge des Ordners fest (braucht Schreibzugriff). */
            HANDLE h = CreateFileW(wpath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
            if (h == INVALID_HANDLE_VALUE) {
                st = nhal_win_error(GetLastError());
            } else {
                if (!FlushFileBuffers(h)) st = nhal_win_error(GetLastError());
                CloseHandle(h);
            }
        }
    });
    return st;
}

static nhal_status file_get_mode(const char* path, uint32_t* mode) {
    if (mode) *mode = 0;
    if (!path || !*path || !mode) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pfad und mode sind nötig");
    nhal_status st = nhal_status_ok();
    WITH_WIDE(path, wpath, {
        /* Wie stat(): dem Link folgen. */
        HANDLE h = CreateFileW(wpath, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                               OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        BY_HANDLE_FILE_INFORMATION info;
        if (h == INVALID_HANDLE_VALUE) {
            st = nhal_win_error(GetLastError());
        } else {
            if (!GetFileInformationByHandle(h, &info)) {
                st = nhal_win_error(GetLastError());
            } else {
                const bool ro = (info.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0;
                *mode = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? (ro ? 0555u : 0777u) : (ro ? 0444u : 0666u);
            }
            CloseHandle(h);
        }
    });
    return st;
}

static nhal_status file_set_mode(const char* path, uint32_t mode) {
    if (!path || !*path) return INVALID_PATH;
    if (mode & ~0777u) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "mode: nur die Bits 0777");
    nhal_status st = nhal_status_ok();
    WITH_WIDE(path, wpath, {
        const DWORD attr = GetFileAttributesW(wpath);
        if (attr == INVALID_FILE_ATTRIBUTES) {
            st = nhal_win_error(GetLastError());
        } else {
            DWORD next = (mode & 0200u) ? (attr & ~(DWORD)FILE_ATTRIBUTE_READONLY) : (attr | FILE_ATTRIBUTE_READONLY);
            if (next == 0) next = FILE_ATTRIBUTE_NORMAL;
            if (next != attr && !SetFileAttributesW(wpath, next)) st = nhal_win_error(GetLastError());
        }
    });
    return st;
}

static nhal_status file_make_link(const char* target, const char* link_path) {
    if (!target || !*target || !link_path || !*link_path)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ziel und Pfad des Links sind nötig");
    size_t tbytes = 0, lbytes = 0;
    wchar_t* wtarget = nhal_win_wide(g_alloc, target, &tbytes);
    wchar_t* wlink = wtarget ? nhal_win_wide(g_alloc, link_path, &lbytes) : NULL;
    if (!wtarget || !wlink) {
        if (wtarget) nhal_win_free_wide(g_alloc, wtarget, tbytes);
        return INVALID_PATH;
    }
    /* Zeigt der Link auf einen Ordner, braucht Windows das Flag dafür. Relative
     * Ziele gelten vom Ordner des Links aus. */
    DWORD flags = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
    const bool absolute = (wtarget[0] && wtarget[1] == L':') || wtarget[0] == L'\\';
    DWORD attr = INVALID_FILE_ATTRIBUTES;
    if (absolute) {
        attr = GetFileAttributesW(wtarget);
    } else {
        wchar_t joined[MAX_PATH * 2];
        size_t dir_len = wcslen(wlink);
        while (dir_len > 0 && wlink[dir_len - 1] != L'\\') --dir_len;
        if (dir_len + wcslen(wtarget) + 1 < sizeof joined / sizeof joined[0]) {
            memcpy(joined, wlink, dir_len * sizeof(wchar_t));
            memcpy(joined + dir_len, wtarget, (wcslen(wtarget) + 1) * sizeof(wchar_t));
            attr = GetFileAttributesW(joined);
        }
    }
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) flags |= SYMBOLIC_LINK_FLAG_DIRECTORY;
    BOOLEAN ok = CreateSymbolicLinkW(wlink, wtarget, flags);
    DWORD err = ok ? 0 : GetLastError();
    if (!ok && err == ERROR_INVALID_PARAMETER) { /* ältere Windows kennen das Flag ohne Rechte nicht */
        ok = CreateSymbolicLinkW(wlink, wtarget, flags & ~(DWORD)SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE);
        err = ok ? 0 : GetLastError();
    }
    nhal_win_free_wide(g_alloc, wlink, lbytes);
    nhal_win_free_wide(g_alloc, wtarget, tbytes);
    if (ok) return nhal_status_ok();
    if (err == ERROR_PRIVILEGE_NOT_HELD)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Symbolische Links brauchen den Entwicklermodus oder Administratorrechte");
    return nhal_win_error(err);
}

/* Reparse-Punkt eines Links lesen; *tag bekommt die Art. */
static nhal_status read_reparse(const wchar_t* wpath, unsigned char* buf, DWORD cap, DWORD* tag) {
    *tag = 0;
    HANDLE h = CreateFileW(wpath, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) return nhal_win_error(GetLastError());
    DWORD got = 0;
    const BOOL ok = DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, NULL, 0, buf, cap, &got, NULL);
    const DWORD err = GetLastError();
    CloseHandle(h);
    if (!ok) {
        if (err == ERROR_NOT_A_REPARSE_POINT) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pfad ist kein symbolischer Link");
        return nhal_win_error(err);
    }
    *tag = ((const nhal_reparse_buffer*)buf)->tag;
    return nhal_status_ok();
}

static nhal_status file_read_link(const char* link_path, char* buf, size_t cap, size_t* length) {
    if (length) *length = 0;
    if (buf && cap) buf[0] = '\0';
    if (!link_path || !*link_path || !length || (!buf && cap))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pfad und length sind nötig");
    size_t wbytes = 0;
    wchar_t* wpath = nhal_win_wide(g_alloc, link_path, &wbytes);
    if (!wpath) return INVALID_PATH;
    const DWORD rcap = MAXIMUM_REPARSE_DATA_BUFFER_SIZE;
    unsigned char* rbuf = (unsigned char*)g_alloc->alloc(g_alloc->user, rcap, 8);
    if (!rbuf) {
        nhal_win_free_wide(g_alloc, wpath, wbytes);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher");
    }
    DWORD tag = 0;
    nhal_status st = read_reparse(wpath, rbuf, rcap, &tag);
    nhal_win_free_wide(g_alloc, wpath, wbytes);
    if (nhal_ok(st) && tag != IO_REPARSE_TAG_SYMLINK)
        st = nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pfad ist kein symbolischer Link");
    if (nhal_ok(st)) {
        const nhal_reparse_buffer* r = (const nhal_reparse_buffer*)rbuf;
        /* PrintName ist der Text, wie er angelegt wurde; sonst SubstituteName ohne \??\. */
        const WCHAR* name = (const WCHAR*)((const unsigned char*)r->path + r->print_offset);
        int len = r->print_length / (int)sizeof(WCHAR);
        if (len == 0) {
            name = (const WCHAR*)((const unsigned char*)r->path + r->substitute_offset);
            len = r->substitute_length / (int)sizeof(WCHAR);
            if (len >= 4 && name[0] == L'\\' && name[1] == L'?' && name[2] == L'?' && name[3] == L'\\') {
                name += 4;
                len -= 4;
            }
        }
        const int n = WideCharToMultiByte(CP_UTF8, 0, name, len, NULL, 0, NULL, NULL);
        if (n < 0 || (len > 0 && n == 0)) {
            st = nhal_status_error(NHAL_ERR_IO, "Ziel des Links ist kein gültiger Text");
        } else {
            *length = (size_t)n;
            if ((size_t)n + 1 > cap) {
                st = nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer zu klein (length nennt die Länge)");
            } else {
                WideCharToMultiByte(CP_UTF8, 0, name, len, buf, n, NULL, NULL);
                for (int i = 0; i < n; ++i) {
                    if (buf[i] == '\\') buf[i] = '/';
                }
                buf[n] = '\0';
            }
        }
    }
    g_alloc->free(g_alloc->user, rbuf, rcap);
    return st;
}

static nhal_status file_is_link(const char* path, bool* out) {
    if (out) *out = false;
    if (!path || !*path || !out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pfad und out sind nötig");
    nhal_status st = nhal_status_ok();
    WITH_WIDE(path, wpath, {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(wpath, &fd);
        if (h == INVALID_HANDLE_VALUE) {
            st = nhal_win_error(GetLastError());
        } else {
            *out = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && fd.dwReserved0 == IO_REPARSE_TAG_SYMLINK;
            FindClose(h);
        }
    });
    return st;
}

static nhal_status file_lock(nhal_file* f, bool exclusive, bool wait) {
    if (!f) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Datei fehlt");
    OVERLAPPED ov;
    memset(&ov, 0, sizeof ov);
    const DWORD flags = (exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0) | (wait ? 0 : LOCKFILE_FAIL_IMMEDIATELY);
    if (!LockFileEx(f->handle, flags, 0, MAXDWORD, MAXDWORD, &ov)) {
        const DWORD err = GetLastError();
        if (err == ERROR_LOCK_VIOLATION || err == ERROR_IO_PENDING) return nhal_status_error(NHAL_ERR_BUSY, "Ein anderer sperrt die Datei");
        return nhal_win_error(err);
    }
    return nhal_status_ok();
}

static nhal_status file_unlock(nhal_file* f) {
    if (!f) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Datei fehlt");
    OVERLAPPED ov;
    memset(&ov, 0, sizeof ov);
    if (!UnlockFileEx(f->handle, 0, MAXDWORD, MAXDWORD, &ov)) {
        const DWORD err = GetLastError();
        if (err == ERROR_NOT_LOCKED) return nhal_status_ok(); /* wie flock: nichts zu tun */
        return nhal_win_error(err);
    }
    return nhal_status_ok();
}

static nhal_status init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void shutdown(void) { g_alloc = NULL; }

static const nhal_fs_file_v1 table = {
    sizeof(nhal_fs_file_v1), file_open, file_close, file_read, file_write, file_seek,
    file_size, file_sync, file_stat, file_list_dir, file_make_dir, file_remove, file_rename,
    file_sync_dir, file_get_mode, file_set_mode, file_make_link, file_read_link, file_is_link,
    file_lock, file_unlock,
};

const nhal_feature_impl nhal_impl_fs_file = { 1u, init, shutdown, &table };
