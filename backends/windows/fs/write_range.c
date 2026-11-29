/*
 * fs.async_write – Schreiben, Windows (WriteFile mit Offset, FILE_APPEND_DATA, FlushFileBuffers).
 */
#include "common/fs/write_range.h"
#include "windows/fs/path.h"

nhal_status nhal_platform_write_range(const nhal_allocator* alloc, const char* path, uint64_t offset,
                                      const void* src, size_t size, uint32_t flags, size_t* bytes) {
    *bytes = 0;
    size_t wbytes = 0;
    wchar_t* wpath = nhal_win_wide(alloc, path, &wbytes);
    if (!wpath) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pfad ist kein gültiges UTF-8");
    const bool create = (flags & NHAL_WRITE_CREATE) != 0, trunc = (flags & NHAL_WRITE_TRUNCATE) != 0;
    const DWORD disposition = create ? (trunc ? CREATE_ALWAYS : OPEN_ALWAYS) : (trunc ? TRUNCATE_EXISTING : OPEN_EXISTING);
    const DWORD access = (flags & NHAL_WRITE_APPEND) ? FILE_APPEND_DATA : GENERIC_WRITE;
    HANDLE h = CreateFileW(wpath, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, disposition,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    const DWORD open_err = GetLastError();
    nhal_win_free_wide(alloc, wpath, wbytes);
    if (h == INVALID_HANDLE_VALUE) return nhal_win_error(open_err);

    size_t total = 0;
    nhal_status status = nhal_status_ok();
    while (total < size) {
        const size_t left = size - total;
        const DWORD chunk = left > 0x40000000u ? 0x40000000u : (DWORD)left;
        DWORD put = 0;
        BOOL ok;
        if (flags & NHAL_WRITE_APPEND) {
            ok = WriteFile(h, (const unsigned char*)src + total, chunk, &put, NULL);
        } else {
            const uint64_t at = offset + total;
            OVERLAPPED ov;
            ZeroMemory(&ov, sizeof ov);
            ov.Offset = (DWORD)(at & 0xffffffffu);
            ov.OffsetHigh = (DWORD)(at >> 32);
            ok = WriteFile(h, (const unsigned char*)src + total, chunk, &put, &ov);
        }
        if (!ok) {
            status = nhal_win_error(GetLastError());
            break;
        }
        total += put;
    }
    if (status.code == NHAL_OK && (flags & NHAL_WRITE_SYNC) && !FlushFileBuffers(h)) status = nhal_win_error(GetLastError());
    CloseHandle(h);
    *bytes = total;
    return status;
}
