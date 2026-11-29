/*
 * Standard-Allocator – Vorlage für eine externe Plattform.
 * Platzhalter über C11 aligned_alloc; durch den Allocator des SDKs ersetzen.
 */
#include "nhal/nhal_core.h"

#include <stdlib.h>

static void* alloc(void* user, size_t size, size_t align) {
    (void)user;
    if (align < sizeof(void*)) align = sizeof(void*);
    size = (size + align - 1) / align * align; /* aligned_alloc verlangt ein Vielfaches */
    return aligned_alloc(align, size ? size : align);
}

static void release(void* user, void* ptr, size_t size) {
    (void)user;
    (void)size;
    free(ptr);
}

const nhal_allocator nhal_default_allocator = { alloc, release, NULL };
