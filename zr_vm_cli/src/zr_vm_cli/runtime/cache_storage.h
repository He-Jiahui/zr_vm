#ifndef ZR_CLI_CACHE_STORAGE_H
#define ZR_CLI_CACHE_STORAGE_H
#include "zr_vm_common/zr_hash_conf.h"
#include "zr_vm_library/project.h"
#include "zr_vm_core/function.h"
static inline uint64_t zr_cache_hash(const void *data, size_t length) {
    const unsigned char *bytes = data;
    uint64_t hash = ZR_STABLE_HASH_FNV1A64_OFFSET_BASIS;
    for (size_t i = 0; i < length; ++i)
        hash = (hash ^ bytes[i]) * ZR_STABLE_HASH_FNV1A64_PRIME;
    return hash;
}
#define ZR_CACHE_LIMIT (64u * 1024u * 1024u)
#define ZR_CACHE_TAG_BUFFER 192
int zr_cache_location(const char *projectDir, int user, int create, char *root, size_t size);
int zr_cache_parents(const char *root, const char *file);
int zr_cache_prepare_tag(const char *root, int create);
int zr_cache_tag(char *out, size_t size);
int zr_cache_path(char *out, size_t size, const char *root, const char *module, const char *extension);
int zr_cache_read(const char *path, size_t limit, char **out, size_t *n);
int zr_cache_read_text(const char *path, size_t limit, char **out, size_t *n);
int zr_cache_trim(const char *root, int clean);
int ZrCli_CacheClean(const char *project);
void ZrCli_CacheAttach(SZrGlobalState *global);
typedef int (*ZrCacheDiskSourceAllowed)(void *context, const char *path);
int zr_cache_read_metadata(SZrState *state, const SZrLibrary_Project *project, const char *module,
                           ZrCacheDiskSourceAllowed allowed, void *context, char signature[17], size_t *exportCount);
#endif
