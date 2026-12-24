#ifndef ZR_TESTS_NATIVE_CHECKPOINT_CASES_H
#define ZR_TESTS_NATIVE_CHECKPOINT_CASES_H

#include "zr_vm_core/session_checkpoint.h"

/* A checkpoint is only allowed at the base frame, as in a project session between calls. */
static SZrSessionCheckpoint *checkpoint_between_calls(SZrState *state) {
    SZrSessionCheckpoint *checkpoint = ZR_NULL;
    (void)ZrCore_State_ResetThread(state, ZR_THREAD_STATUS_FINE);
    return ZrCore_SessionCheckpoint_Create(state, &checkpoint) ? checkpoint : ZR_NULL;
}

static SZrClosureNative *leased_export(SZrState *state, const char *moduleName, const char *exportName) {
    const SZrTypeValue *value = ZrLib_Module_GetExport(state, moduleName, exportName);
    if (!value || !value->isNative || value->type != ZR_VALUE_TYPE_CLOSURE || !value->value.object ||
        ZrCore_RawObject_IsPermanent(state, value->value.object) ||
        !ZrCore_GarbageCollector_IsObjectIgnored(state->global, value->value.object)) return ZR_NULL;
    return (SZrClosureNative *)value->value.object;
}

/* The registry roots its closures with a lease, not as permanent objects. A session holding
 * module functions, methods and meta methods must still be able to save and restore them. */
static int test_checkpoint_restores_leased_closures(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrSessionCheckpoint *checkpoint = ZR_NULL;
    int failed = 1;
    if (!state) return 1;
    if (!ZrLibrary_NativeRegistry_RegisterModule(state->global, &kModule) ||
        !ZrLibrary_NativeRegistry_RegisterModule(state->global, &kTypeModule)) goto cleanup;
    SZrClosureNative *probe = leased_export(state, kModule.moduleName, "probe");
    if (!probe || !leased_export(state, kTypeModule.moduleName, "make")) goto cleanup;
    const TZrSize ignored = state->global->garbageCollector->ignoredObjectCount;

    checkpoint = checkpoint_between_calls(state);
    if (!checkpoint) {
        printf("checkpoint rejected registry-leased closures\n");
        goto cleanup;
    }
    SZrObjectModule *module = ZrLib_Module_GetLoaded(state, kModule.moduleName);
    SZrString *name = ZrCore_String_CreateFromNative(state, "probe");
    SZrTypeValue replacement;
    ZrLib_Value_SetInt(state, &replacement, 1);
    if (!module || !name) goto cleanup;
    ZrCore_Module_AddPubExport(state, module, name, &replacement);
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    if (!ZrCore_SessionCheckpoint_Rollback(state, checkpoint)) {
        printf("rollback rejected registry-leased closures\n");
        goto cleanup;
    }
    ZrCore_SessionCheckpoint_Free(state, checkpoint);
    checkpoint = ZR_NULL;
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);

    /* The same closure is back, still callable, and still held only by the registry's lease. */
    SZrTypeValue result = {0};
    if (leased_export(state, kModule.moduleName, "probe") != probe ||
        state->global->garbageCollector->ignoredObjectCount != ignored ||
        !ZrLib_CallModuleExport(state, kModule.moduleName, "probe", ZR_NULL, 0, &result)) goto cleanup;
    failed = !ZR_VALUE_IS_TYPE_SIGNED_INT(result.type) || result.value.nativeObject.nativeInt64 != 7;
cleanup:
    ZrCore_SessionCheckpoint_Free(state, checkpoint);
    ZrTests_Runtime_State_Destroy(state);
    return failed;
}

/* Replacing a provider retires its closures. An older checkpoint must not bring them back,
 * and a session that still holds one cannot be saved. */
static int test_checkpoint_rejects_retired_closures(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrSessionCheckpoint *checkpoint = ZR_NULL;
    SZrGcRootLease heldClosure = {0};
    int failed = 1;
    if (!state) return 1;
    ZrLibModuleDescriptor original = kModule;
    ZrLibModuleDescriptor neighbor = kModule;
    original.moduleName = "zircon.math";
    neighbor.moduleName = "zircon.other";
    ZrLibModuleDescriptor replacement = original;
    if (!ZrLibrary_NativeRegistry_RegisterModule(state->global, &original) ||
        !ZrLibrary_NativeRegistry_RegisterModule(state->global, &neighbor)) goto cleanup;
    SZrClosureNative *old = leased_export(state, original.moduleName, "probe");
    if (!old || !leased_export(state, neighbor.moduleName, "probe") ||
        !ZrCore_Gc_RootLeaseAcquire(state, (SZrRawObject *)old, &heldClosure)) goto cleanup;
    SZrTypeValue stale = *ZrLib_Module_GetExport(state, original.moduleName, "probe");

    checkpoint = checkpoint_between_calls(state);
    if (!checkpoint) {
        printf("checkpoint rejected registry-leased closures\n");
        goto cleanup;
    }
    if (!ZrLibrary_NativeRegistry_RegisterModule(state->global, &replacement)) goto cleanup;
    SZrClosureNative *current = leased_export(state, original.moduleName, "probe");
    if (!current || current == old) goto cleanup;
    (void)ZrCore_State_ResetThread(state, ZR_THREAD_STATUS_FINE);
    if (ZrCore_SessionCheckpoint_Rollback(state, checkpoint)) {
        printf("rollback restored a retired closure\n");
        goto cleanup;
    }
    ZrCore_SessionCheckpoint_Free(state, checkpoint);
    checkpoint = ZR_NULL;
    if (leased_export(state, original.moduleName, "probe") != current) goto cleanup;

    /* The live generation can be saved, until a script value keeps the retired closure. */
    checkpoint = checkpoint_between_calls(state);
    if (!checkpoint) goto cleanup;
    ZrCore_SessionCheckpoint_Free(state, checkpoint);
    checkpoint = ZR_NULL;
    SZrString *name = ZrCore_String_CreateFromNative(state, "stale");
    SZrObjectModule *holder = ZrLib_Module_GetLoaded(state, neighbor.moduleName);
    if (!name || !holder) goto cleanup;
    ZrCore_Module_AddPubExport(state, holder, name, &stale);
    checkpoint = checkpoint_between_calls(state);
    if (checkpoint) printf("checkpoint accepted a retired closure\n");
    failed = checkpoint != ZR_NULL;
cleanup:
    ZrCore_SessionCheckpoint_Free(state, checkpoint);
    ZrCore_Gc_RootLeaseRelease(state->global, &heldClosure);
    ZrTests_Runtime_State_Destroy(state);
    return failed;
}

#endif
