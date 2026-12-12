#ifndef ZR_VM_CORE_IMPORT_SCOPE_H
#define ZR_VM_CORE_IMPORT_SCOPE_H

#include "zr_vm_core/conf.h"

struct SZrState;
struct SZrString;

/* Loader-supplied runtime context for imports in a compiled function graph.
 * The token belongs to the host for the lifetime of this VM. Neither field is serialized. */
typedef struct SZrImportScope {
    struct SZrString *(*resolve)(struct SZrState *state, TZrSize token, struct SZrString *key);
    TZrSize token;
} SZrImportScope;

#endif
