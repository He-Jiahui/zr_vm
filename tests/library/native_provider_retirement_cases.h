#ifndef ZR_TESTS_NATIVE_PROVIDER_RETIREMENT_CASES_H
#define ZR_TESTS_NATIVE_PROVIDER_RETIREMENT_CASES_H

/* Check dispatch by descriptor, not just by the result shared across generations. */
static const ZrLibModuleDescriptor *lastProvider;
static unsigned providerCalls;

static TZrBool generation_probe(ZrLibCallContext *context, SZrTypeValue *result) {
    lastProvider = context->moduleDescriptor;
    ++providerCalls;
    return call_binding_probe(context, result);
}

static TZrBool retired_export_rejected(SZrState *state, const SZrTypeValue *value) {
    SZrCallBindingContract identity;
    SZrTypeValue result = {0};
    unsigned before = providerCalls;
    if (!value || !value->isNative || value->type != ZR_VALUE_TYPE_CLOSURE) return ZR_FALSE;
    SZrClosureNative *closure = (SZrClosureNative *)value->value.object;
    if (!closure || closure->nativeBindingDescriptor || closure->nativeBindingModuleDescriptor ||
        ZrLibrary_NativeRegistry_GetCallBindingIdentity(state->global, closure, &identity)) return ZR_FALSE;
    state->lastCallBindingError = (SZrCallBindingDiagnostic){0};
    return !ZrLib_CallValue(state, value, ZR_NULL, ZR_NULL, 0, &result) && providerCalls == before &&
           state->lastCallBindingError.status == ZR_CALL_BINDING_STALE_GENERATION;
}

static int test_successful_provider_retirement(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    if (!state) return 1;
    int failed = 1;
    SZrGarbageCollector *gc = state->global->garbageCollector;
    SZrGcRootLease heldModule = {0}, heldClosure = {0};
    SZrTypeValue staleValue = {0};
    SZrCallBinding staleBinding = {0};
    ZrLibModuleDescriptor providers[13];
    ZrLibFunctionDescriptor probe = kFunctions[0];
    probe.callback = generation_probe;
    providers[0] = kModule;
    providers[0].functions = &probe;
    providers[0].moduleName = "zircon.math";
    ZrLibModuleDescriptor neighbor = kModule;
    neighbor.moduleName = "zircon.other";
    SZrCallBindingContract contract, otherContract;
    if (!ZrLibrary_NativeCallBinding_GetDescriptorContract(&providers[0], ZR_NULL,
            ZR_NATIVE_CALL_BINDING_FUNCTION, &probe, &contract)) goto cleanup;
    if (!ZrLibrary_NativeCallBinding_GetDescriptorContract(&neighbor, ZR_NULL,
            ZR_NATIVE_CALL_BINDING_FUNCTION, neighbor.functions, &otherContract)) goto cleanup;
    if (!ZrLibrary_NativeRegistry_RegisterModule(state->global, &neighbor)) goto cleanup;

    SZrCallBindingTarget other = {0};
    SZrObjectModule *otherModule = ZR_NULL;
    TZrSize permanent = 0, retained = 0, ignored = 0, withBoth = 0;
    TZrBool bounded = ZR_TRUE;
    for (unsigned i = 0; i < ZR_ARRAY_COUNT(providers); ++i) {
        SZrCallBindingTarget current, adjacent;
        SZrTypeValue result = {0};
        if (i) providers[i] = providers[0];
        if (!ZrLibrary_NativeRegistry_RegisterModule(state->global, &providers[i])) goto cleanup;
        if (ZrLibrary_NativeRegistry_ResolveCallBinding(state, &contract, &current, ZR_NULL) != ZR_CALL_BINDING_OK ||
            current.targetGeneration != i + 1) goto cleanup;
        if (ZrLibrary_NativeRegistry_ResolveCallBinding(state, &otherContract, &adjacent, ZR_NULL) != ZR_CALL_BINDING_OK)
            goto cleanup;
        if (i == 0) {
            other = adjacent;
            otherModule = ZrLib_Module_GetLoaded(state, neighbor.moduleName);
        }
        TZrSize live = retained_after_collection(state);
        printf("replacement=%u permanent=%zu retained=%zu ignored=%zu\n", i, (size_t)gc->permanentRootCount,
                (size_t)live, (size_t)gc->ignoredObjectCount);
        if (!otherModule || ZrLib_Module_GetLoaded(state, neighbor.moduleName) != otherModule ||
            other.callableObject != adjacent.callableObject || other.targetGeneration != adjacent.targetGeneration)
            goto cleanup;
        if (!ZrLib_CallModuleExport(state, neighbor.moduleName, "probe", ZR_NULL, 0, &result) ||
            !ZR_VALUE_IS_TYPE_SIGNED_INT(result.type) || result.value.nativeObject.nativeInt64 != 7) goto cleanup;
        if (!ZrLib_CallModuleExport(state, providers[i].moduleName, "probe", ZR_NULL, 0, &result) ||
            lastProvider != &providers[i] || providerCalls != i + 1) goto cleanup;

        if (i == 0) {
            permanent = gc->permanentRootCount;
            retained = live;
            ignored = gc->ignoredObjectCount;
            SZrObjectModule *module = ZrLib_Module_GetLoaded(state, providers[i].moduleName);
            if (!module || !ZrCore_Gc_RootLeaseAcquire(state, (SZrRawObject *)module, &heldModule)) goto cleanup;
        } else if (i == 1) {
            const SZrTypeValue *value = ZrLib_Module_GetExport(state, providers[i].moduleName, "probe");
            if (!value || value->value.object != current.callableObject ||
                !ZrCore_Gc_RootLeaseAcquire(state, current.callableObject, &heldClosure)) goto cleanup;
            staleValue = *value;
            staleBinding = (SZrCallBinding){.contract = contract, .generation = 1, .target = current};
            if (ZrCore_CallBinding_Validate(&staleBinding, 1, ZR_NULL) != ZR_CALL_BINDING_OK) goto cleanup;
        } else {
            if (i == 2) withBoth = live;
            if (live != withBoth || gc->permanentRootCount != permanent || gc->ignoredObjectCount != ignored + 2)
                bounded = ZR_FALSE;
        }
    }

    SZrString *name = ZrCore_String_CreateFromNative(state, "probe");
    const SZrTypeValue *oldExport = ZrCore_Module_GetPubExport(state, (SZrObjectModule *)heldModule.object, name);
    if (ZrCore_CallBinding_Validate(&staleBinding, 1, ZR_NULL) != ZR_CALL_BINDING_STALE_GENERATION ||
        staleBinding.target.callableObject || staleBinding.target.native.function) goto cleanup;
    if (!retired_export_rejected(state, oldExport)) bounded = ZR_FALSE;
    ZrCore_Gc_RootLeaseRelease(state->global, &heldModule);
    TZrSize onlyClosure = retained_after_collection(state);
    printf("closure-only permanent=%zu retained=%zu ignored=%zu\n", (size_t)gc->permanentRootCount,
            (size_t)onlyClosure, (size_t)gc->ignoredObjectCount);
    if (onlyClosure != retained + 1 || withBoth <= onlyClosure || gc->ignoredObjectCount != ignored + 1)
        bounded = ZR_FALSE;
    if (!retired_export_rejected(state, &staleValue)) bounded = ZR_FALSE;
    ZrCore_Gc_RootLeaseRelease(state->global, &heldClosure);
    TZrSize released = retained_after_collection(state);
    printf("released permanent=%zu retained=%zu ignored=%zu\n", (size_t)gc->permanentRootCount,
            (size_t)released, (size_t)gc->ignoredObjectCount);
    failed = !bounded || released != retained || gc->permanentRootCount != permanent || gc->ignoredObjectCount != ignored;
    /* A cache miss is not a replacement: reuse the live generation and its roots. */
    SZrObjectModule *active = ZrLib_Module_GetLoaded(state, providers[0].moduleName);
    if (!active) failed = 1;
    else {
        SZrCallBindingTarget reloaded;
        ZrCore_Module_RemoveFromCache(state, active->moduleName);
        if (ZrLib_Module_GetLoaded(state, providers[0].moduleName) ||
            ZrLibrary_NativeRegistry_ResolveCallBinding(state, &contract, &reloaded, ZR_NULL) != ZR_CALL_BINDING_OK ||
            ZrLib_Module_GetLoaded(state, providers[0].moduleName) != active ||
            reloaded.targetGeneration != ZR_ARRAY_COUNT(providers) || retained_after_collection(state) != retained ||
            gc->ignoredObjectCount != ignored) failed = 1;
    }
cleanup:
    ZrCore_Gc_RootLeaseRelease(state->global, &heldModule);
    ZrCore_Gc_RootLeaseRelease(state->global, &heldClosure);
    ZrTests_Runtime_State_Destroy(state);
    return failed;
}

#endif
