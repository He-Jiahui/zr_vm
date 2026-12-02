#include <inttypes.h>
#include "runtime/cache_storage.h"
#include "zr_cache_build.h"
#include "zr_vm_common/zr_abi_conf.h"
#include "zr_vm_common/zr_atomic_file.h"
#include "zr_vm_core/exception.h"
#include "zr_vm_core/io.h"
#include "zr_vm_core/string.h"
#include "zr_vm_library/file.h"
#include "zr_vm_library/native_registry.h"
#include "zr_vm_parser/compiler.h"
#include "zr_vm_parser/writer.h"

/* Records are deliberately bounded; a program exceeding a cache budget still
 * compiles normally. Source bytes and ordinary CLI builds are never limited. */
#define PATH_CAP ZR_LIBRARY_MAX_PATH_LENGTH
#define RECORD_LIMIT 65536u
#define MAX_EDGES 256u
#define MAX_DEPTH 32u
typedef struct CacheProbe {
    SZrState *state;
    const SZrLibrary_Project *project;
    char root[PATH_CAP];
    uint64_t options;
    unsigned remaining;
    size_t bytesLeft;
    ZrCacheDiskSourceAllowed allowed;
    void *context;
} CacheProbe;
typedef struct CacheRecord {
    uint64_t key, interfaceHash, imageHash;
} CacheRecord;
static uint64_t mix(uint64_t h, const void *bytes, size_t length) {
    uint64_t field = zr_cache_hash(bytes, length);
    return (h ^ field ^ ((uint64_t) length << 32)) * UINT64_C(1099511628211);
}
static uint64_t text(uint64_t h, const char *s) { return mix(h, s ? s : "", s ? strlen(s) : 0); }
static int valid_key(const char *name) {
    return name && *name && strlen(name) < PATH_CAP && !strchr(name, '\n') && !strchr(name, '\r');
}
static int setup(CacheProbe *p, SZrState *state, const SZrLibrary_Project *project, int user, int create) {
    char projectFile[PATH_CAP];
    p->state = state;
    p->project = project;
    p->remaining = MAX_EDGES;
    p->bytesLeft = ZR_CACHE_LIMIT;
    if (!project || !project->file || !project->directory || project->memoryPolicy == ZR_LIBRARY_PROJECT_MEMORY_POLICY_STRICT_NO_GC ||
        !ZrLibrary_File_NormalizePath(ZrCore_String_GetNativeString(project->file), projectFile, sizeof(projectFile)) ||
        !zr_cache_location(ZrCore_String_GetNativeString(project->directory), user, create, p->root, sizeof(p->root)) ||
        !zr_cache_prepare_tag(p->root, create))
        return 0;
    uint64_t h = text(1, ZR_CACHE_BUILD_ID);
    h = text(h, projectFile);
    h = mix(h, &p->project->compileManifestHash, sizeof(p->project->compileManifestHash));
    p->options = h;
    return 1;
}
static int current(CacheProbe *, const char *, const char *, size_t, unsigned, CacheRecord *);
static int dependency(CacheProbe *p, const char *parent, const char *name, unsigned depth, uint64_t *hash) {
    if (!valid_key(name) || depth >= MAX_DEPTH || !p->remaining)
        return 0;
    p->remaining--;
    char key[PATH_CAP], path[PATH_CAP];
    if (!ZrLibrary_Project_ResolveImportModuleKey(p->project, parent, name, key, sizeof(key), NULL, 0))
        return 0;
    uint64_t h = text(*hash, key);
    if (ZrLibrary_Project_ResolveSourcePath(p->project, key, path, sizeof(path)) &&
        ZrLibrary_File_Exist(path) == ZR_LIBRARY_FILE_IS_FILE) {
        CacheRecord child;
        char *source;
        size_t n;
        if ((p->allowed && !p->allowed(p->context, path)) || !zr_cache_read_text(path, p->bytesLeft, &source, &n))
            return 0;
        p->bytesLeft -= n;
        int ok = current(p, key, source, n, depth + 1, &child);
        free(source);
        if (!ok)
            return 0;
        /* The transitive key also protects compile-time reads of an unchanged
         * interface whose definition or upstream value was edited. */
        h = mix(h, &child.interfaceHash, sizeof(child.interfaceHash));
        h = mix(h, &child.key, sizeof(child.key));
    } else {
        const char *native = !strncmp(key, "native:", 7) ? key + 7 : key;
        ZrLibRegisteredModuleInfo info;
        if (!ZrLibrary_NativeRegistry_GetModuleInfo(p->state->global, native, &info) || !info.descriptor)
            return 0;
        const ZrLibModuleDescriptor *d = info.descriptor;
        if (info.isDescriptorPlugin && (!d->moduleVersion || !d->publicContractHash))
            return 0;
        uint32_t runtime = ZR_VM_NATIVE_RUNTIME_ABI_VERSION;
        h = mix(h, &runtime, sizeof(runtime));
        h = mix(h, &d->abiVersion, sizeof(d->abiVersion));
        h = text(text(text(h, d->moduleName), d->moduleVersion), d->publicContractHash);
    }
    *hash = h;
    return 1;
}
static uint64_t source_key(CacheProbe *p, const char *module, const char *source, size_t size) {
    return mix(text(p->options, module), source, size);
}
/* Stamp: header with three fixed-width hex fields, followed by one canonical
 * import spelling per line. On any parse, source or dependency error: miss. */
static int current(CacheProbe *p, const char *module, const char *source, size_t size, unsigned depth, CacheRecord *r) {
    char path[PATH_CAP], *stamp;
    size_t n;
    if (!zr_cache_path(path, sizeof(path), p->root, module, ".stamp") || !zr_cache_read(path, RECORD_LIMIT, &stamp, &n))
        return 0;
    int used = 0, ok = 0;
    if (n < 55 || memchr(stamp, 0, n) ||
        sscanf(stamp, "ZR1 %16" SCNx64 " %16" SCNx64 " %16" SCNx64 "%n", &r->key, &r->interfaceHash, &r->imageHash,
               &used) != 3 ||
        used != 54 || stamp[used] != '\n')
        goto done;
    uint64_t h = source_key(p, module, source, size);
    for (char *line = stamp + used + 1; *line;) {
        char *end = strchr(line, '\n');
        if (!end)
            goto done;
        *end = 0;
        if (!dependency(p, module, line, depth, &h))
            goto done;
        line = end + 1;
    }
    ok = r->key == h;
done:
    free(stamp);
    return ok;
}
typedef struct ReadBuffer {
    unsigned char *bytes;
    size_t length;
} ReadBuffer;
static TZrBytePtr read_buffer(SZrState *state, TZrPtr data, TZrSize *n) {
    ReadBuffer *b = data;
    (void) state;
    *n = b->length;
    b->length = 0;
    return *n ? b->bytes : NULL;
}
static SZrIoSource *read_image(CacheProbe *p, const char *module, const CacheRecord *r) {
    char path[PATH_CAP], *bytes;
    size_t n;
    if (!zr_cache_path(path, sizeof(path), p->root, module, ".zro") || !zr_cache_read(path, ZR_CACHE_LIMIT, &bytes, &n))
        return NULL;
    SZrIoSource *result = NULL;
    if (zr_cache_hash(bytes, n) == r->imageHash) {
        SZrIo io;
        ReadBuffer buffer = {(unsigned char *) bytes, n};
        ZrCore_Io_Init(p->state, &io, read_buffer, NULL, &buffer);
        SZrIoSource *bin = ZrCore_Io_TryReadCachedSource(&io);
        char hash[17];
        snprintf(hash, sizeof(hash), "%016" PRIx64, r->key);
        if (bin && bin->modulesLength == 1 && bin->modules && bin->modules[0].name && bin->modules[0].md5 &&
            bin->modules[0].entryFunction && !strcmp(ZrCore_String_GetNativeString(bin->modules[0].name), module) &&
            !strcmp(ZrCore_String_GetNativeString(bin->modules[0].md5), hash) &&
            bin->modules[0].entryFunction->moduleSignatureHash == r->interfaceHash)
            result = bin;
        else
            ZrCore_Io_ReadSourceFree(p->state->global, bin);
    }
    free(bytes);
    return result;
}
#ifdef ZR_CACHE_LSP_READER
typedef struct MetadataAttempt {
    CacheProbe probe;
    const char *module, *source;
    size_t size, exportCount;
    char signature[17];
} MetadataAttempt;

static void read_metadata(SZrState *state, void *data) {
    MetadataAttempt *a = data;
    CacheRecord r;
    if (!current(&a->probe, a->module, a->source, a->size, 0, &r))
        return;
    SZrIoSource *image = read_image(&a->probe, a->module, &r);
    if (!image)
        return;
    a->exportCount = image->modules[0].entryFunction->typedExportedSymbolsLength;
    snprintf(a->signature, sizeof(a->signature), "%016" PRIx64, r.interfaceHash);
    ZrCore_Io_ReadSourceFree(state->global, image);
}

int zr_cache_read_metadata(SZrState *state, const SZrLibrary_Project *project, const char *module,
                           ZrCacheDiskSourceAllowed allowed, void *context, char signature[17], size_t *exportCount) {
    char path[PATH_CAP], *source, *manifest;
    size_t n;
    const char *disabled = getenv("ZR_VM_NO_CACHE");
    MetadataAttempt a = {.probe = {.allowed = allowed, .context = context}, .module = module};
    if (!state || !project || !module || !allowed || state->threadStatus != ZR_THREAD_STATUS_FINE ||
        state->hasCurrentException || (disabled && !strcmp(disabled, "1")) ||
        (!setup(&a.probe, state, project, 0, 0) && !setup(&a.probe, state, project, 1, 0)) ||
        !ZrLibrary_Project_ResolveSourcePath(project, module, path, sizeof(path)) || !allowed(context, path) ||
        !zr_cache_read_text(ZrCore_String_GetNativeString(project->file), RECORD_LIMIT, &manifest, &n))
        return 0;
    int manifestMatches = !memchr(manifest, 0, n) && ZrLibrary_Project_HashManifest(manifest) == project->compileManifestHash;
    free(manifest);
    if (!manifestMatches || !zr_cache_read_text(path, ZR_CACHE_LIMIT, &source, &n))
        return 0;
    a.source = source;
    a.size = n;
    for (int user = 0; user < 2 && !a.signature[0]; ++user) {
        if (!setup(&a.probe, state, project, user, 0))
            continue;
        a.probe.bytesLeft -= n;
        ZrCore_Exception_TryRun(state, read_metadata, &a);
        if (state->hasCurrentException)
            ZrCore_Exception_ClearCurrent(state);
        state->threadStatus = ZR_THREAD_STATUS_FINE;
    }
    free(source);
    if (!a.signature[0])
        return 0;
    memcpy(signature, a.signature, sizeof(a.signature));
    *exportCount = a.exportCount;
    return 1;
}
#else
static int cmp_name(const void *a, const void *b) { return strcmp(*(const char *const *) a, *(const char *const *) b); }
static void save(CacheProbe *p, const char *module, const char *source, size_t size, SZrFunction *fn) {
    if (fn->staticImportLength > MAX_EDGES || fn->compileTimeFunctionInfoLength || fn->compileTimeVariableInfoLength)
        return;
    const char *names[MAX_EDGES];
    size_t stampBytes = 55;
    uint64_t h = source_key(p, module, source, size);
    for (unsigned i = 0; i < fn->staticImportLength; i++) {
        if (!fn->staticImports[i])
            return;
        names[i] = ZrCore_String_GetNativeString(fn->staticImports[i]);
        if (!valid_key(names[i]))
            return;
        stampBytes += strlen(names[i]) + 1;
        if (stampBytes > RECORD_LIMIT)
            return;
    }
    qsort(names, fn->staticImportLength, sizeof(names[0]), cmp_name);
    for (unsigned i = 0; i < fn->staticImportLength; i++)
        if (!dependency(p, module, names[i], 0, &h))
            return;
    char path[PATH_CAP], stamp[PATH_CAP], hash[17];
    if (!zr_cache_path(path, sizeof(path), p->root, module, ".zro") ||
        !zr_cache_path(stamp, sizeof(stamp), p->root, module, ".stamp") || !zr_cache_parents(p->root, path))
        return;
    snprintf(hash, sizeof(hash), "%016" PRIx64, h);
    SZrBinaryWriterOptions options = {module, hash};
    /* Copy import text before entering the VM writer; it may allocate. */
    char *imports = malloc(stampBytes);
    if (!imports)
        return;
    size_t used = 0;
    for (unsigned i = 0; i < fn->staticImportLength; i++) {
        size_t n = strlen(names[i]);
        memcpy(imports + used, names[i], n);
        used += n;
        imports[used++] = '\n';
    }
    uint64_t signature = fn->moduleSignatureHash;
    if (ZrParser_Writer_WriteBinaryFileWithOptions(p->state, fn, path, &options)) {
        char *bytes;
        size_t n;
        if (zr_cache_read(path, ZR_CACHE_LIMIT, &bytes, &n)) {
            uint64_t digest = zr_cache_hash(bytes, n);
            free(bytes);
            ZrAtomicFile out;
            FILE *f = ZrAtomicFile_Open(&out, stamp);
            if (f) {
                fprintf(f, "ZR1 %016" PRIx64 " %016" PRIx64 " %016" PRIx64 "\n", h, signature, digest);
                ZrAtomicFile_Finish(&out, fwrite(imports, 1, used, f) == used);
            }
        }
        zr_cache_trim(p->root, 0);
    }
    free(imports);
}
typedef struct CacheAttempt {
    CacheProbe *probe;
    const char *module;
    const char *source;
    size_t size;
    CacheRecord record;
    SZrFunction *fn;
} CacheAttempt;
static void attempt_load(SZrState *state, void *data) {
    CacheAttempt *a = data;
    (void) state;
    if (current(a->probe, a->module, a->source, a->size, 0, &a->record)) {
        SZrIoSource *image = read_image(a->probe, a->module, &a->record);
        if (image) {
            a->fn = ZrCore_Io_LoadEntryFunctionToRuntime(state, image);
            ZrCore_Io_ReadSourceFree(state->global, image);
        }
    }
}
static void attempt_save(SZrState *state, void *data) {
    CacheAttempt *a = data;
    (void) state;
    save(a->probe, a->module, a->source, a->size, a->fn);
}
/* Best-effort work starts only with a healthy state. Do not let an encoder or
 * decoder failure replace the source compiler's status or exception. */
static void attempt(SZrState *state, FZrTryFunction work, CacheAttempt *a) {
    ZrCore_Exception_TryRun(state, work, a);
    if (state->hasCurrentException)
        ZrCore_Exception_ClearCurrent(state);
    state->threadStatus = ZR_THREAD_STATUS_FINE;
}
static SZrFunction *cached_compile(SZrState *state, const char *source, TZrSize length, SZrString *name) {
    CacheProbe p = {0};
    char module[PATH_CAP];
    int use = state && state == state->global->mainThreadState && name &&
              state->threadStatus == ZR_THREAD_STATUS_FINE && !state->hasCurrentException &&
              (setup(&p, state, ZrLibrary_Project_GetFromGlobal(state->global), 0, 1) ||
               setup(&p, state, ZrLibrary_Project_GetFromGlobal(state->global), 1, 1)) &&
              ZrLibrary_Project_DeriveCurrentModuleKey(p.project, ZrCore_String_GetNativeString(name), NULL, module,
                                                       sizeof(module), NULL, 0);
    CacheAttempt a = {.probe = &p, .module = module, .source = source, .size = length};
    if (use) {
        attempt(state, attempt_load, &a);
        if (a.fn) {
            if (getenv("ZR_VM_TRACE_PROJECT_STARTUP"))
                fprintf(stderr, "bytecode cache hit: %s\n", module);
            return a.fn;
        }
    }
    SZrFunction *fn = ZrParser_Source_Compile(state, source, length, name);
    if (fn && use && !state->hasCurrentException && state->threadStatus == ZR_THREAD_STATUS_FINE) {
        a.fn = fn;
        p.remaining = MAX_EDGES;
        p.bytesLeft = ZR_CACHE_LIMIT;
        attempt(state, attempt_save, &a);
    }
    return fn;
}
void ZrCli_CacheAttach(SZrGlobalState *global) {
    if (global && global->compileSource == ZrParser_Source_Compile)
        global->compileSource = cached_compile;
}
#endif
