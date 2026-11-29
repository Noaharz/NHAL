/*
 * thread.basic, Version 1: Threads, Mutex, Bedingungsvariable, Schlafen.
 *
 * Für eigene langlebige Threads (Audio-Streaming, Netzwerk, Lader). Für viele
 * kleine Aufgaben ist thread.scheduler besser.
 *
 * Semantik (gleich auf allen Plattformen):
 *   - Jeder erzeugte Thread wird genau einmal mit join() oder detach()
 *     freigegeben. Der Rückgabewert von fn kommt über join().
 *   - Namen: höchstens 15 Bytes (Grenze von Linux), längere werden gekürzt.
 *     Sie erscheinen im Debugger und in Absturzberichten.
 *   - Mutex nicht rekursiv; Sperren im selben Thread zweimal blockiert.
 *   - cond_wait kann ohne signal aufwachen: Bedingung in einer Schleife prüfen.
 *     cond_wait_ns misst mit einer monotonen Uhr und liefert NHAL_ERR_BUSY,
 *     wenn die Zeit abgelaufen ist.
 *
 * Plattformabhängig:
 *   - Web ohne pthreads: abgelehnt (der Browser hätte Worker nur mit
 *     SharedArrayBuffer und COOP/COEP-Headern).
 */
#ifndef NHAL_FEATURES_THREAD_BASIC_H
#define NHAL_FEATURES_THREAD_BASIC_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_os_thread nhal_os_thread;
typedef struct nhal_os_mutex nhal_os_mutex;
typedef struct nhal_os_cond nhal_os_cond;

typedef int (*nhal_thread_fn)(void* user);

typedef struct nhal_thread_desc {
    const char* name;  /* NULL = ohne Namen */
    size_t stack_size; /* 0 = Standard des Systems; sonst mindestens 64 KiB */
} nhal_thread_desc;

typedef struct nhal_thread_basic_v1 {
    uint32_t struct_size;
    /* desc darf NULL sein. */
    nhal_status (*create)(nhal_thread_fn fn, void* user, const nhal_thread_desc* desc, nhal_os_thread** out);
    nhal_status (*join)(nhal_os_thread* thread, int* result);
    void (*detach)(nhal_os_thread* thread);
    /* Eindeutig je laufendem Thread, nie 0. */
    uint64_t (*current_id)(void);
    void (*set_name)(const char* name); /* für den aufrufenden Thread */
    void (*sleep_ns)(uint64_t ns);
    void (*yield)(void);
    uint32_t (*hardware_threads)(void);

    nhal_status (*mutex_create)(nhal_os_mutex** out);
    void (*mutex_destroy)(nhal_os_mutex* mutex);
    void (*mutex_lock)(nhal_os_mutex* mutex);
    bool (*mutex_try_lock)(nhal_os_mutex* mutex);
    void (*mutex_unlock)(nhal_os_mutex* mutex);

    nhal_status (*cond_create)(nhal_os_cond** out);
    void (*cond_destroy)(nhal_os_cond* cond);
    void (*cond_wait)(nhal_os_cond* cond, nhal_os_mutex* mutex);
    nhal_status (*cond_wait_ns)(nhal_os_cond* cond, nhal_os_mutex* mutex, uint64_t timeout_ns);
    void (*cond_signal)(nhal_os_cond* cond);
    void (*cond_broadcast)(nhal_os_cond* cond);
} nhal_thread_basic_v1;

static inline const nhal_thread_basic_v1* nhal_get_thread_basic_v1(const nhal_context* ctx) {
    return (const nhal_thread_basic_v1*)nhal_get(ctx, NHAL_FEATURE_THREAD_BASIC, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_THREAD_BASIC_H */
