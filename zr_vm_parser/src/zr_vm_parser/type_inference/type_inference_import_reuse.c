//
// Reuses the compiled function of an imported source module between importers.
//
// Without this, every importer compiled its imports again, including their own
// imports, so the work doubled with each layer of a diamond-shaped graph.
//

#include "type_inference_import_reuse.h"
#include "module_init_analysis.h"

#include "zr_vm_core/array.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_library/native_registry.h"

#include <string.h>

#define IMPORT_REUSE_INITIAL_CAPACITY 8u

typedef struct SZrFunction *(*FZrImportCompile)(SZrState *, const TZrChar *, TZrSize, SZrString *);

/* Names are native copies, so the collector does not have to visit them. */
typedef struct SZrImportReuseEntry {
    TZrChar *name;
    SZrFunction *function;
    SZrArray dependencies;
    FZrImportCompile compile;
    TZrUInt64 sourceHash;
    TZrSize sourceLength;
    TZrUInt64 round;
    TZrBool emitCompileTimeRuntimeSupport;
    TZrBool strictProjectTyping;
    TZrBool checking;
} SZrImportReuseEntry;

typedef struct SZrImportReuseCache {
    SZrArray entries;
    SZrArray pending;
    TZrUInt64 round;
    /* Lowest stack index the module now being compiled imported again. */
    TZrSize cycleFloor;
    TZrBool allowReuse;
} SZrImportReuseCache;

static void import_reuse_free_name(SZrGlobalState *global, TZrChar *name) {
    if (name != ZR_NULL) {
        ZrCore_Memory_RawFreeWithType(global, name, strlen(name) + 1u, ZR_MEMORY_NATIVE_TYPE_GLOBAL);
    }
}

static TZrChar *import_reuse_copy_name(SZrGlobalState *global, SZrString *name) {
    const TZrChar *text = name != ZR_NULL ? ZrCore_String_GetNativeString(name) : ZR_NULL;
    TZrChar *copy;
    TZrSize size;

    if (text == ZR_NULL) {
        return ZR_NULL;
    }
    size = strlen(text) + 1u;
    copy = (TZrChar *)ZrCore_Memory_RawMallocWithType(global, size, ZR_MEMORY_NATIVE_TYPE_GLOBAL);
    if (copy != ZR_NULL) {
        memcpy(copy, text, size);
    }
    return copy;
}

static TZrChar *import_reuse_name_at(const SZrArray *names, TZrSize index) {
    return *(TZrChar **)ZrCore_Array_Get((SZrArray *)names, index);
}

static void import_reuse_truncate_names(SZrGlobalState *global, SZrArray *names, TZrSize length) {
    while (names->length > length) {
        import_reuse_free_name(global, import_reuse_name_at(names, names->length - 1u));
        names->length--;
    }
}

static void import_reuse_clear_entry(SZrGlobalState *global, SZrImportReuseEntry *entry) {
    ZrCore_Function_ReleaseHostRoot(global->mainThreadState, entry->function);
    import_reuse_truncate_names(global, &entry->dependencies, 0u);
    ZrCore_Array_Free(global->mainThreadState, &entry->dependencies);
    import_reuse_free_name(global, entry->name);
    memset(entry, 0, sizeof(*entry));
}

void import_reuse_free(SZrGlobalState *global, SZrImportReuseCache *cache) {
    if (global == ZR_NULL || cache == ZR_NULL) {
        return;
    }
    for (TZrSize index = 0; index < cache->entries.length; ++index) {
        import_reuse_clear_entry(global, (SZrImportReuseEntry *)ZrCore_Array_Get(&cache->entries, index));
    }
    import_reuse_truncate_names(global, &cache->pending, 0u);
    ZrCore_Array_Free(global->mainThreadState, &cache->entries);
    ZrCore_Array_Free(global->mainThreadState, &cache->pending);
    ZrCore_Memory_RawFreeWithType(global, cache, sizeof(*cache), ZR_MEMORY_NATIVE_TYPE_GLOBAL);
}

/* Null while reuse is off, so callers need a single check. */
static SZrImportReuseCache *import_reuse_active(SZrGlobalState *global) {
    SZrParserModuleInitCache *owner = global != ZR_NULL
                                              ? (SZrParserModuleInitCache *)global->parserModuleInitState
                                              : ZR_NULL;
    SZrImportReuseCache *cache = owner != ZR_NULL ? owner->importReuse : ZR_NULL;
    return cache != ZR_NULL && cache->allowReuse ? cache : ZR_NULL;
}

static SZrImportReuseCache *import_reuse_create(SZrGlobalState *global) {
    SZrState *state = global->mainThreadState;
    SZrImportReuseCache *cache = (SZrImportReuseCache *)ZrCore_Memory_RawMallocWithType(
            global, sizeof(SZrImportReuseCache), ZR_MEMORY_NATIVE_TYPE_GLOBAL);

    if (cache == ZR_NULL) {
        return ZR_NULL;
    }
    memset(cache, 0, sizeof(*cache));
    if (!ZrCore_Array_TryInit(state, &cache->entries, sizeof(SZrImportReuseEntry), IMPORT_REUSE_INITIAL_CAPACITY) ||
        !ZrCore_Array_TryInit(state, &cache->pending, sizeof(TZrChar *), IMPORT_REUSE_INITIAL_CAPACITY)) {
        import_reuse_free(global, cache);
        return ZR_NULL;
    }
    return cache;
}

void import_reuse_begin_compile(SZrState *state, TZrBool allowReuse) {
    SZrGlobalState *global = state->global;
    SZrParserModuleInitCache *owner = (SZrParserModuleInitCache *)global->parserModuleInitState;
    SZrImportReuseCache *cache = owner != ZR_NULL ? owner->importReuse : ZR_NULL;

    if (!allowReuse) {
        if (cache != ZR_NULL) {
            cache->allowReuse = ZR_FALSE;
        }
        return;
    }
    if (global->importCompileInfoStack.length != 0u || global->mainThreadState == ZR_NULL) {
        return;
    }
    if (cache == ZR_NULL) {
        owner = ZrParser_ModuleInitAnalysis_GetCache(global);
        cache = owner != ZR_NULL ? import_reuse_create(global) : ZR_NULL;
        if (cache == ZR_NULL) {
            return;
        }
        owner->importReuse = cache;
    }
    /* A compile that threw can leave records behind. */
    import_reuse_truncate_names(global, &cache->pending, 0u);
    cache->cycleFloor = ZR_MAX_SIZE;
    cache->allowReuse = ZR_TRUE;
    cache->round++;
}

void import_reuse_note_dependency(SZrState *state, SZrString *moduleName) {
    SZrImportReuseCache *cache = import_reuse_active(state->global);
    TZrChar *name;

    if (cache == ZR_NULL || state->global->importCompileInfoStack.length == 0u) {
        return;
    }
    name = import_reuse_copy_name(state->global, moduleName);
    if (name == ZR_NULL || !ZrCore_Array_TryPush(state, &cache->pending, &name)) {
        /* An incomplete record could hide a change. */
        import_reuse_free_name(state->global, name);
        cache->allowReuse = ZR_FALSE;
    }
}

void import_reuse_note_cycle(SZrGlobalState *global, TZrSize stackIndex) {
    SZrImportReuseCache *cache = import_reuse_active(global);

    if (cache != ZR_NULL && stackIndex < cache->cycleFloor) {
        cache->cycleFloor = stackIndex;
    }
}

static SZrImportReuseEntry *import_reuse_find_entry(SZrImportReuseCache *cache, const TZrChar *name) {
    for (TZrSize index = 0; name != ZR_NULL && index < cache->entries.length; ++index) {
        SZrImportReuseEntry *entry = (SZrImportReuseEntry *)ZrCore_Array_Get(&cache->entries, index);
        if (strcmp(entry->name, name) == 0) {
            return entry;
        }
    }
    return ZR_NULL;
}

static TZrBool import_reuse_settings_match(const SZrGlobalState *global, const SZrImportReuseEntry *entry) {
    return entry->compile == global->compileSource &&
           entry->emitCompileTimeRuntimeSupport == global->emitCompileTimeRuntimeSupport &&
           entry->strictProjectTyping == global->strictProjectTyping;
}

static TZrBool import_reuse_is_current(SZrState *state, SZrImportReuseCache *cache, SZrImportReuseEntry *entry);

static TZrBool import_reuse_name_is_current(SZrState *state, SZrImportReuseCache *cache, const TZrChar *name) {
    SZrImportReuseEntry *entry = import_reuse_find_entry(cache, name);
    return entry != ZR_NULL && import_reuse_is_current(state, cache, entry);
}

static TZrBool import_reuse_imports_are_current(SZrState *state,
                                                SZrImportReuseCache *cache,
                                                const SZrImportReuseEntry *entry) {
    const SZrFunction *function = entry->function;

    for (TZrSize index = 0; index < entry->dependencies.length; ++index) {
        if (!import_reuse_name_is_current(state, cache, import_reuse_name_at(&entry->dependencies, index))) {
            return ZR_FALSE;
        }
    }
    for (TZrUInt32 index = 0; index < function->staticImportLength; ++index) {
        SZrString *import = function->staticImports[index];
        const TZrChar *name = import != ZR_NULL ? ZrCore_String_GetNativeString(import) : ZR_NULL;
        if (name == ZR_NULL) {
            return ZR_FALSE;
        }
        if (ZrLibrary_NativeRegistry_FindModule(state->global, name) == ZR_NULL &&
            !import_reuse_name_is_current(state, cache, name)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

/* Sources are read at most once per round. */
static TZrBool import_reuse_is_current(SZrState *state, SZrImportReuseCache *cache, SZrImportReuseEntry *entry) {
    TZrUInt64 hash = 0u;
    TZrSize length = 0u;
    TZrBool current;

    if (!import_reuse_settings_match(state->global, entry) || entry->checking) {
        return ZR_FALSE;
    }
    if (entry->round == cache->round) {
        return ZR_TRUE;
    }
    if (!import_metadata_hash_source(state, entry->name, &hash, &length) ||
        hash != entry->sourceHash || length != entry->sourceLength) {
        return ZR_FALSE;
    }
    entry->checking = ZR_TRUE;
    current = import_reuse_imports_are_current(state, cache, entry);
    entry->checking = ZR_FALSE;
    if (current) {
        entry->round = cache->round;
    }
    return current;
}

const SZrFunction *import_reuse_find(SZrState *state, SZrString *moduleName) {
    SZrImportReuseCache *cache = import_reuse_active(state->global);
    const SZrParserModuleInitSummary *summary;
    SZrImportReuseEntry *entry;

    if (cache == ZR_NULL) {
        return ZR_NULL;
    }
    entry = import_reuse_find_entry(cache, ZrCore_String_GetNativeString(moduleName));
    if (entry == ZR_NULL || !import_reuse_is_current(state, cache, entry)) {
        return ZR_NULL;
    }
    /* A compile also publishes the module's summary, which importers read. */
    summary = ZrParser_ModuleInitAnalysis_FindSummary(state->global, moduleName);
    if (summary == ZR_NULL || summary->state != ZR_PARSER_MODULE_INIT_SUMMARY_READY ||
        summary->moduleSignatureHash != entry->function->moduleSignatureHash) {
        return ZR_NULL;
    }
    return entry->function;
}

SZrImportReuseScope import_reuse_enter(SZrGlobalState *global) {
    SZrImportReuseCache *cache = import_reuse_active(global);
    SZrImportReuseScope scope;

    scope.dependencyStart = cache != ZR_NULL ? cache->pending.length : 0u;
    scope.stackIndex = global->importCompileInfoStack.length - 1u;
    scope.outerCycleFloor = cache != ZR_NULL ? cache->cycleFloor : ZR_MAX_SIZE;
    if (cache != ZR_NULL) {
        cache->cycleFloor = ZR_MAX_SIZE;
    }
    return scope;
}

static TZrBool import_reuse_store(SZrState *state,
                                  SZrImportReuseCache *cache,
                                  TZrSize dependencyStart,
                                  SZrImportReuseEntry *entry) {
    SZrImportReuseEntry *existing;
    TZrSize count = cache->pending.length - dependencyStart;

    if (!ZrCore_Array_TryInit(state, &entry->dependencies, sizeof(TZrChar *), count > 0u ? count : 1u)) {
        return ZR_FALSE;
    }
    existing = import_reuse_find_entry(cache, entry->name);
    if (existing != ZR_NULL) {
        import_reuse_clear_entry(state->global, existing);
        *existing = *entry;
    } else if (!ZrCore_Array_TryPush(state, &cache->entries, entry)) {
        ZrCore_Array_Free(state, &entry->dependencies);
        return ZR_FALSE;
    } else {
        existing = (SZrImportReuseEntry *)ZrCore_Array_Get(&cache->entries, cache->entries.length - 1u);
    }
    /* Capacity was reserved above, so moving the names cannot fail. */
    for (TZrSize index = dependencyStart; index < cache->pending.length; ++index) {
        ZrCore_Array_Push(state, &existing->dependencies, ZrCore_Array_Get(&cache->pending, index));
    }
    cache->pending.length = dependencyStart;
    return ZR_TRUE;
}

TZrBool import_reuse_leave(SZrState *state,
                           const SZrImportReuseScope *scope,
                           SZrString *moduleName,
                           SZrFunction *function,
                           TZrUInt64 sourceHash,
                           TZrSize sourceLength) {
    SZrGlobalState *global = state->global;
    SZrImportReuseCache *cache = import_reuse_active(global);
    SZrImportReuseEntry entry;
    TZrBool inCycle;
    TZrBool stored = ZR_FALSE;

    if (cache == ZR_NULL || cache->pending.length < scope->dependencyStart) {
        return ZR_FALSE;
    }
    inCycle = cache->cycleFloor <= scope->stackIndex;
    /* A cycle that reaches below this module also contains its importer. */
    if (cache->cycleFloor >= scope->stackIndex || cache->cycleFloor > scope->outerCycleFloor) {
        cache->cycleFloor = scope->outerCycleFloor;
    }
    if (function != ZR_NULL && !inCycle && function->hostRootOwner == function &&
        !state->hasCurrentException && state->threadStatus == ZR_THREAD_STATUS_FINE) {
        memset(&entry, 0, sizeof(entry));
        entry.function = function;
        entry.compile = global->compileSource;
        entry.sourceHash = sourceHash;
        entry.sourceLength = sourceLength;
        entry.round = cache->round;
        entry.emitCompileTimeRuntimeSupport = global->emitCompileTimeRuntimeSupport;
        entry.strictProjectTyping = global->strictProjectTyping;
        entry.name = import_reuse_copy_name(global, moduleName);
        stored = entry.name != ZR_NULL && import_reuse_store(state, cache, scope->dependencyStart, &entry);
        if (!stored) {
            import_reuse_free_name(global, entry.name);
        }
    }
    import_reuse_truncate_names(global, &cache->pending, scope->dependencyStart);
    return stored;
}
