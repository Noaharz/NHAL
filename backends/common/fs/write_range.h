/*
 * Plattform-Hook für fs.async_write (intern): Daten synchron schreiben.
 * Läuft auf dem Schreib-Thread (Web: in poll()/wait()/drain()).
 */
#ifndef NHAL_COMMON_FS_WRITE_RANGE_H
#define NHAL_COMMON_FS_WRITE_RANGE_H

#include "nhal/features/fs/async_write.h"
#include "nhal/nhal_backend.h"

/* flags: NHAL_WRITE_*; *bytes = geschriebene Bytes. */
nhal_status nhal_platform_write_range(const nhal_allocator* alloc, const char* path, uint64_t offset,
                                      const void* src, size_t size, uint32_t flags, size_t* bytes);

#endif /* NHAL_COMMON_FS_WRITE_RANGE_H */
