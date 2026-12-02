#ifndef ZR_OS_RANDOM_H
#define ZR_OS_RANDOM_H
#include <stdint.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#endif
/* Fill a fixed-size cryptographic token from the operating system RNG; never fall back to PRNG state. */
static inline TZrBool zr_os_random(TZrByte *buffer, TZrSize length) {
    if (buffer == ZR_NULL || length == 0 || length > UINT32_MAX) {
        return ZR_FALSE;
    }
#if defined(_WIN32)
    {
        typedef LONG(WINAPI * TZrBCryptGenRandom)(void *, unsigned char *, unsigned long, unsigned long);
        HMODULE bcrypt = LoadLibraryExW(L"bcrypt.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        TZrBCryptGenRandom generate =
                bcrypt != ZR_NULL ? (TZrBCryptGenRandom) (void *) GetProcAddress(bcrypt, "BCryptGenRandom") : ZR_NULL;
        TZrBool success = generate != ZR_NULL && generate(ZR_NULL, buffer, (unsigned long) length, 0x00000002L) >= 0
                                  ? ZR_TRUE
                                  : ZR_FALSE;
        if (bcrypt != ZR_NULL) {
            FreeLibrary(bcrypt);
        }
        return success;
    }
#else
    {
        int descriptor = open("/dev/urandom", O_RDONLY);
        TZrSize offset = 0;
        if (descriptor < 0) {
            return ZR_FALSE;
        }
        while (offset < length) {
            ssize_t count = read(descriptor, buffer + offset, length - offset);
            if (count > 0) {
                offset += (TZrSize) count;
            } else if (count < 0 && errno == EINTR) {
                continue;
            } else {
                close(descriptor);
                return ZR_FALSE;
            }
        }
        close(descriptor);
        return ZR_TRUE;
    }
#endif
}

#endif
