#ifndef ZR_LIBRARY_ASSEMBLY_POLICY_H
#define ZR_LIBRARY_ASSEMBLY_POLICY_H

#include "cJSON/cJSON.h"
#include "zr_vm_library/conf.h"
#include <string.h>

/* .zrp and .zrm use the same opt-in. Never select a truthy string or the
 * first of two conflicting declarations. Missing policy is a valid refusal. */
static TZrBool library_read_assembly_hot_update(const cJSON *manifest, TZrBool *allowed) {
    const cJSON *assembly = ZR_NULL, *flag = ZR_NULL, *field;
    *allowed = ZR_FALSE;
    cJSON_ArrayForEach(field, manifest) {
        if (field->string && strcmp(field->string, "assembly") == 0) {
            if (assembly || !cJSON_IsObject(field)) return ZR_FALSE;
            assembly = field;
        }
    }
    cJSON_ArrayForEach(field, assembly) {
        if (field->string && strcmp(field->string, "allowHotUpdate") == 0) {
            if (flag || !cJSON_IsBool(field)) return ZR_FALSE;
            flag = field;
        }
    }
    *allowed = cJSON_IsTrue(flag) ? ZR_TRUE : ZR_FALSE;
    return ZR_TRUE;
}
#endif
