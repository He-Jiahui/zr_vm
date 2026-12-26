#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "aot_runtime_internal.h"

#include <stdint.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__linux__) || defined(__APPLE__)
#include <pthread.h>
#endif

/* Left free for raising the error, for the runtime below a call and for a compiled integer function, which
 * may use 256 KiB without asking. */
#define NATIVE_STACK_RESERVE_BYTES ((uintptr_t)384u * 1024u)

/* Finds the lowest address and the size of the calling thread's stack. */
static TZrBool find_thread_stack(uintptr_t *outLowest, uintptr_t *outSize) {
#if defined(_WIN32)
    MEMORY_BASIC_INFORMATION region;

    if (VirtualQuery(&region, &region, sizeof(region)) == 0u) return ZR_FALSE;
    *outLowest = (uintptr_t)region.AllocationBase;
    *outSize = (uintptr_t)region.BaseAddress + (uintptr_t)region.RegionSize - *outLowest;
    return ZR_TRUE;
#elif defined(__APPLE__)
    pthread_t thread = pthread_self();

    *outSize = (uintptr_t)pthread_get_stacksize_np(thread);
    *outLowest = (uintptr_t)pthread_get_stackaddr_np(thread) - *outSize;
    return ZR_TRUE;
#elif defined(__linux__)
    pthread_attr_t attributes;
    void *lowest = ZR_NULL;
    size_t size = 0u;
    TZrBool found;

    if (pthread_getattr_np(pthread_self(), &attributes) != 0) return ZR_FALSE;
    found = (TZrBool)(pthread_attr_getstack(&attributes, &lowest, &size) == 0);
    pthread_attr_destroy(&attributes);
    *outLowest = (uintptr_t)lowest;
    *outSize = (uintptr_t)size;
    return found;
#else
    (void)outLowest;
    (void)outSize;
    return ZR_FALSE;
#endif
}

TZrBool aot_runtime_native_stack_is_low(void) {
    static ZR_THREAD_LOCAL TZrBool known = ZR_FALSE;
    static ZR_THREAD_LOCAL uintptr_t lowest = 0u;
    static ZR_THREAD_LOCAL uintptr_t reserve = 0u;
    volatile TZrByte here = 0u;

    if (ZR_UNLIKELY(!known)) {
        uintptr_t size = 0u;

        if (find_thread_stack(&lowest, &size)) {
            reserve = size / 2u < NATIVE_STACK_RESERVE_BYTES ? size / 2u : NATIVE_STACK_RESERVE_BYTES;
        }
        known = ZR_TRUE;
    }
    /* An address below the thread's stack belongs to a host fiber, whose size is unknown. */
    return (TZrBool)((uintptr_t)&here - lowest < reserve);
}
