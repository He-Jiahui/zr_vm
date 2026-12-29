//
// Reuses the compiled function of an imported source module between importers.
//

#ifndef ZR_VM_PARSER_TYPE_INFERENCE_IMPORT_REUSE_H
#define ZR_VM_PARSER_TYPE_INFERENCE_IMPORT_REUSE_H

#include "compiler_internal.h"

struct SZrImportReuseCache;

/** @brief Where the records of the module now being compiled start. */
typedef struct SZrImportReuseScope {
    TZrSize dependencyStart;
    TZrSize stackIndex;
    TZrSize outerCycleFloor;
} SZrImportReuseScope;

/** @brief Starts a compile. Outside any import it begins a round: older entries must match their sources again.
 *  @note Metadata-only compiles turn reuse off. The language server changes their inputs in place. */
void import_reuse_begin_compile(SZrState *state, TZrBool allowReuse);

/** @brief Records that the module now being compiled depends on moduleName. */
void import_reuse_note_dependency(SZrState *state, SZrString *moduleName);

/** @brief Records that the module at stackIndex was imported again. Members of a cycle are never reused. */
void import_reuse_note_cycle(SZrGlobalState *global, TZrSize stackIndex);

/** @brief Finds the function of an unchanged module. The cache keeps its host root. */
const SZrFunction *import_reuse_find(SZrState *state, SZrString *moduleName);

/** @brief Call right after pushing the module on the import stack. */
SZrImportReuseScope import_reuse_enter(SZrGlobalState *global);

/** @brief Ends the scope; function may be null after a failure.
 *  @return True when the cache took over the function's host root. Otherwise the caller still owns it. */
TZrBool import_reuse_leave(SZrState *state,
                           const SZrImportReuseScope *scope,
                           SZrString *moduleName,
                           SZrFunction *function,
                           TZrUInt64 sourceHash,
                           TZrSize sourceLength);

void import_reuse_free(SZrGlobalState *global, struct SZrImportReuseCache *cache);

/** @brief Reads a source module through the loader. Fails for binary, empty or missing modules. */
TZrBool import_metadata_hash_source(SZrState *state, TZrNativeString name, TZrUInt64 *outHash, TZrSize *outLength);

#endif
