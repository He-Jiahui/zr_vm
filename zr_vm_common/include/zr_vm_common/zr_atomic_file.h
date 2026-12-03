#ifndef ZR_ATOMIC_FILE_H
#define ZR_ATOMIC_FILE_H

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

/* Private writer state. The destination is borrowed through Finish. Each
 * successful Open must have exactly one Finish, including on encoder errors. */
typedef struct ZrAtomicFile {
    FILE *stream;
    const char *destination;
    char *temporary;
} ZrAtomicFile;

static inline FILE *ZrAtomicFile_Open(ZrAtomicFile *out, const char *destination) {
    size_t length = strlen(destination);
#ifdef _WIN32
    struct _stat info;
    unsigned long pid = GetCurrentProcessId();
    if (_stat(destination, &info) == 0 && (info.st_mode & _S_IFMT) != _S_IFREG) return NULL;
#else
    struct stat info;
    unsigned long pid = (unsigned long)getpid();
    if (stat(destination, &info) == 0 && !S_ISREG(info.st_mode)) return NULL;
#endif
    if (length > SIZE_MAX - 48) return NULL;
    out->temporary = (char *)malloc(length + 48);
    if (out->temporary == NULL) return NULL;
    out->destination = destination;
    for (unsigned attempt = 0; attempt < 128; ++attempt) {
        snprintf(out->temporary, length + 48, "%s.zr-tmp-%lu-%u", destination, pid, attempt);
        out->stream = fopen(out->temporary, "wbx");
        if (out->stream != NULL) return out->stream;
        if (errno != EEXIST) break;
    }
    free(out->temporary);
    return NULL;
}

static inline int ZrAtomicFile_Finish(ZrAtomicFile *out, int publish) {
    int ok = publish && !ferror(out->stream) && fflush(out->stream) == 0;
    if (fclose(out->stream) != 0) ok = 0;
    if (ok) {
#ifdef _WIN32
        ok = MoveFileExA(out->temporary, out->destination,
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
        ok = rename(out->temporary, out->destination) == 0;
#endif
    }
    if (!ok) remove(out->temporary);
    free(out->temporary);
    return ok;
}
#endif
