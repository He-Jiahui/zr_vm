#ifndef ZR_CLI_CACHE_STORAGE_H
#define ZR_CLI_CACHE_STORAGE_H
#include "project/project.h"
#include "zr_vm_core/function.h"
#define ZR_CACHE_LIMIT (64u * 1024u * 1024u)
#define ZR_CACHE_TAG_BUFFER 192
int zr_cache_location(const char *projectDir, int user, int create, char *root, size_t size);
int zr_cache_parents(const char *root, const char *file);
int zr_cache_prepare_tag(const char *root);
int zr_cache_tag(char *out, size_t size);
int zr_cache_path(char *out, size_t size, const char *root, const char *module, const char *extension);
int zr_cache_read(const char *path, size_t limit, char **out, size_t *n);
int zr_cache_trim(const char *root, int clean);
int ZrCli_CacheClean(const char *project);
void ZrCli_CacheAttach(SZrGlobalState *global);
#endif
