#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "runtime/cache_storage.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "zr_cache_build.h"
#include "zr_vm_common/zr_io_conf.h"
#include "zr_vm_common/zr_version_info.h"
#include "zr_vm_library/file.h"
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define rm_dir _rmdir
#else
#include <unistd.h>
#define rm_dir rmdir
#endif
#define PATH_CAP ZR_LIBRARY_MAX_PATH_LENGTH
static const char mark[] = "Signature: 8a477f597d28d172789f06886806bc55\n# ZR VM disposable compiler cache\n";
static int fits(int n, size_t size) { return n >= 0 && (size_t) n < size; }
static int join(char *out, size_t n, const char *a, const char *b) { return fits(snprintf(out, n, "%s/%s", a, b), n); }
static int plain(const char *path, int dir) {
#ifdef _WIN32
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_REPARSE_POINT) &&
           !!(a & FILE_ATTRIBUTE_DIRECTORY) == dir;
#else
    struct stat s;
    return lstat(path, &s) == 0 && (dir ? S_ISDIR(s.st_mode) : S_ISREG(s.st_mode));
#endif
}
static int read_limited(const char *path, size_t limit, int text, char **out, size_t *n) {
    *out = NULL;
    *n = 0;
    if (!plain(path, 0))
        return 0;
    FILE *f = fopen(path, text ? "r" : "rb");
    if (!f)
        return 0;
    int ok = 0;
    if (fseek(f, 0, SEEK_END) == 0) {
        long end = ftell(f);
        if (end >= 0 && (unsigned long) end <= limit && !fseek(f, 0, SEEK_SET)) {
            char *p = malloc((size_t) end + 1);
            size_t bytes = p ? fread(p, 1, (size_t) end, f) : 0;
            if (p && (text || bytes == (size_t) end) && fgetc(f) == EOF && !ferror(f)) {
                p[bytes] = 0;
                *out = p;
                *n = bytes;
                ok = 1;
            } else
                free(p);
        }
    }
    fclose(f);
    return ok;
}
int zr_cache_read(const char *path, size_t limit, char **out, size_t *n) {
    return read_limited(path, limit, 0, out, n);
}
int zr_cache_read_text(const char *path, size_t limit, char **out, size_t *n) {
    /* Match the source loader's CRT text mode on Windows. The record and image are always binary. */
    return read_limited(path, limit, 1, out, n);
}
static int marker(const char *root, const char *name, const char *value, int create) {
    char path[PATH_CAP], *data;
    size_t n;
    if (!join(path, sizeof(path), root, name))
        return 0;
    if (create) {
        FILE *f = fopen(path, "wbx");
        if (f) {
            int ok = fputs(value, f) >= 0;
            if (fclose(f) != 0)
                ok = 0;
            if (!ok)
                remove(path);
            return ok;
        }
        if (errno != EEXIST)
            return 0;
    }
    if (!zr_cache_read(path, 256, &data, &n))
        return 0;
    int ok = n == strlen(value) && !memcmp(data, value, n);
    free(data);
    return ok;
}
int zr_cache_location(const char *projectDir, int user, int create, char *root, size_t size) {
#ifdef ZR_CACHE_LSP_READER
    if (create) return 0;
#endif
    char absolute[PATH_CAP], base[PATH_CAP];
    const char *override = getenv("ZR_VM_CACHE_DIR"), *parent;
    if (!ZrLibrary_File_NormalizePath((TZrNativeString) projectDir, absolute, sizeof(absolute)))
        return 0;
    if ((override && *override) || user) {
        if (override && *override) {
            if (!ZrLibrary_File_NormalizePath((TZrNativeString) override, base, sizeof(base)))
                return 0;
        } else {
#ifdef _WIN32
            parent = getenv("LOCALAPPDATA");
            const char *suffix = "zr_vm/Cache";
#elif __APPLE__
            parent = getenv("HOME");
            const char *suffix = "Library/Caches/zr_vm";
#else
            parent = getenv("XDG_CACHE_HOME");
            const char *suffix = "zr_vm";
            if (!parent || *parent != '/') {
                parent = getenv("HOME");
                suffix = ".cache/zr_vm";
            }
#endif
            if (!parent || !*parent || !join(base, sizeof(base), parent, suffix))
                return 0;
        }
        if (!fits(snprintf(root, size, "%s/%016llx", base,
                           (unsigned long long) zr_cache_hash((const TZrByte *) absolute,
                                                                              strlen(absolute))),
                  size))
            return 0;
    } else if (!join(root, size, absolute, ".zrcache"))
        return 0;
    if (create && !ZrLibrary_File_CreateDirectories(root))
        return 0;
    return plain(root, 1) && marker(root, "CACHEDIR.TAG", mark, create) && marker(root, ".gitignore", "*\n", create);
}
int zr_cache_tag(char *out, size_t n) {
    return ZR_CACHE_BUILD_ID[0] &&
           fits(snprintf(out, n, "zr%s-f%u-%.8s-%s-%s-%s", ZR_VM_VERSION, (unsigned) ZR_IO_SOURCE_PATCH_CURRENT,
                         ZR_CACHE_BUILD_ID, ZR_CACHE_OS, ZR_CACHE_ARCH, ZR_CACHE_CONFIG),
                n);
}
int zr_cache_path(char *out, size_t size, const char *root, const char *module, const char *extension) {
    char tag[ZR_CACHE_TAG_BUFFER];
    if (!zr_cache_tag(tag, sizeof(tag)) || !module || !*module)
        return 0;
    int n = snprintf(out, size, "%s/%s/", root, tag);
    if (!fits(n, size))
        return 0;
    size_t pos = (size_t) n;
    int component = 0;
    for (const unsigned char *p = (const unsigned char *) module; *p; ++p) {
        if (pos + 4 >= size)
            return 0;
        if (*p == '.') {
            if (!component)
                return 0;
            out[pos++] = '/';
            component = 0;
            continue;
        }
        component = 1;
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_')
            out[pos++] = (char) *p;
        else {
            snprintf(out + pos, 4, "%%%02x", *p);
            pos += 3;
        }
    }
    return component && fits(snprintf(out + pos, size - pos, "%s", extension), size - pos);
}
/* Walk only marked cache roots and producer directories. Do not follow links
 * or touch unrelated files, including for a user-supplied cache prefix. */
#ifndef ZR_CACHE_LSP_READER
typedef struct CacheFile {
    char *path;
    long long time;
    size_t bytes;
} CacheFile;
typedef struct CacheFiles {
    CacheFile *v;
    size_t count, capacity;
    uint64_t total;
} CacheFiles;
static int suffix(const char *s, const char *end) {
    size_t a = strlen(s), b = strlen(end);
    return a >= b && !strcmp(s + a - b, end);
}
static int inventory(const char *dir, unsigned depth, int clean, CacheFiles *all) {
    SZrLibrary_File_List list = {0};
    if (depth > 64 || !plain(dir, 1) || !ZrLibrary_File_ListDirectory((TZrNativeString) dir, ZR_FALSE, &list))
        return 0;
    int ok = 1;
    for (size_t i = 0; ok && i < list.count; i++) {
        const char *path = list.entries[i].path;
        if (plain(path, 1)) {
            if (!depth && !marker(path, ".zr-producer", "zr bytecode cache v1\n", 0))
                continue;
            ok = inventory(path, depth + 1, clean, all);
            if (clean && ok) {
                char p[PATH_CAP];
                if (!depth && join(p, sizeof(p), path, ".zr-producer"))
                    remove(p);
                rm_dir(path);
            }
        } else if (depth && plain(path, 0) && (suffix(path, ".zro") || suffix(path, ".stamp"))) {
            if (clean) {
                if (remove(path) != 0 && errno != ENOENT)
                    ok = 0;
                continue;
            }
            SZrLibrary_File_Info info;
            if (!ZrLibrary_File_QueryInfo((TZrNativeString) path, &info) || info.size < 0)
                continue;
            if (all->count == all->capacity) {
                size_t cap = all->capacity ? all->capacity * 2 : 16;
                if (cap > 100000) {
                    ok = 0;
                    break;
                }
                void *v = realloc(all->v, cap * sizeof(CacheFile));
                if (!v) {
                    ok = 0;
                    break;
                }
                all->v = v;
                all->capacity = cap;
            }
            char *copy = malloc(strlen(path) + 1);
            if (!copy) {
                ok = 0;
                break;
            }
            strcpy(copy, path);
            all->v[all->count++] = (CacheFile){copy, info.modifiedMilliseconds, (size_t) info.size};
            all->total += (size_t) info.size;
        }
    }
    ZrLibrary_File_List_Free(&list);
    return ok;
}
static int oldest(const void *a, const void *b) {
    const CacheFile *x = a, *y = b;
    return x->time == y->time ? strcmp(x->path, y->path) : x->time < y->time ? -1 : 1;
}
int zr_cache_trim(const char *root, int clean) {
    CacheFiles all = {0};
    int ok = inventory(root, 0, clean, &all);
    if (ok && all.total > ZR_CACHE_LIMIT) {
        qsort(all.v, all.count, sizeof(CacheFile), oldest);
        for (size_t i = 0; i < all.count && all.total > ZR_CACHE_LIMIT; i++)
            if (!remove(all.v[i].path))
                all.total -= all.v[i].bytes;
    }
    for (size_t i = 0; i < all.count; i++)
        free(all.v[i].path);
    free(all.v);
    return ok;
}
#endif
int zr_cache_prepare_tag(const char *root, int create) {
#ifdef ZR_CACHE_LSP_READER
    if (create) return 0;
#endif
    char tag[ZR_CACHE_TAG_BUFFER], dir[PATH_CAP];
    if (!zr_cache_tag(tag, sizeof(tag)) || !join(dir, sizeof(dir), root, tag) ||
        (create && !ZrLibrary_File_CreateDirectories(dir)) || !plain(dir, 1))
        return 0;
#ifndef _WIN32
    if (create && access(dir, W_OK) != 0)
        return 0;
#endif
    return marker(dir, ".zr-producer", "zr bytecode cache v1\n", create);
}
#ifndef ZR_CACHE_LSP_READER
int zr_cache_parents(const char *root, const char *file) {
    char path[PATH_CAP];
    size_t n = strlen(root), length = strlen(file);
    if (length >= sizeof(path) || length <= n || strncmp(root, file, n) || file[n] != '/')
        return 0;
    memcpy(path, file, length + 1);
    for (size_t i = n + 1; i < length; i++)
        if (path[i] == '/') {
            path[i] = 0;
            if (!ZrLibrary_File_CreateDirectorySingle(path) || !plain(path, 1))
                return 0;
            path[i] = '/';
        }
    return 1;
}
int ZrCli_CacheClean(const char *project) {
    SZrLibrary_File_Info info;
    char root[PATH_CAP];
    if (!ZrLibrary_File_QueryInfo((TZrNativeString) project, &info) || !info.exists) {
        fprintf(stderr, "unknown project: %s\n", project);
        return 1;
    }
    const char *dir = info.existence == ZR_LIBRARY_FILE_IS_DIRECTORY ? info.path : info.parentPath;
    for (int user = 0; user < 2; user++)
        if (zr_cache_location(dir, user, 0, root, sizeof(root)) && !zr_cache_trim(root, 1))
            return 1;
    return 0;
}
#endif
