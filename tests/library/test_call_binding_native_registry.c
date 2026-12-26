#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "harness/runtime_support.h"
#include "harness/module_fixture_support.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/artifact_schema.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/module.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/property_reference.h"
#include "zr_vm_library/native_binding.h"
#include "zr_vm_library/native_registry.h"
#include "zr_vm_library/native_binding_call_binding.h"
#include "zr_vm_parser/compiler.h"
#include "zr_vm_parser/writer.h"

/* 同一回调作为模块导出、实例方法及元方法，检验三种入口共享原生目标身份。 */
static TZrBool call_binding_probe(ZrLibCallContext *context, SZrTypeValue *result) {
    if (context == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }
    ZrLib_Value_SetInt(context->state, result, 7);
    return ZR_TRUE;
}

/* 由模块函数创建原生对象，供脚本调用和描述符绑定链使用。 */
static TZrBool call_binding_make(ZrLibCallContext *context, SZrTypeValue *result) {
    SZrObject *object = ZrLib_Type_NewInstance(context->state, "NativeThing");
    SZrTypeValue stored;
    if (object == ZR_NULL) return ZR_FALSE;
    ZrLib_Value_SetInt(context->state, &stored, 19);
    ZrLib_Object_SetFieldCString(context->state, object, "stored", &stored);
    ZrLib_Value_SetObject(context->state, result, object, ZR_VALUE_TYPE_OBJECT);
    return ZR_TRUE;
}

/* 属性 getter 依赖接收者及已登记的 stored 字段，失败时不制造有效结果。 */
static TZrBool call_binding_get_value(ZrLibCallContext *context, SZrTypeValue *result) {
    SZrTypeValue *self = ZrLib_CallContext_Self(context);
    SZrObject *object;
    const SZrTypeValue *value;
    if (self == ZR_NULL || self->value.object == ZR_NULL) return ZR_FALSE;
    object = ZR_CAST_OBJECT(context->state, self->value.object);
    value = ZrLib_Object_GetFieldCString(context->state, object, "stored");
    if (value == ZR_NULL) return ZR_FALSE;
    ZrCore_Value_CopySlow(context->state, result, value);
    return ZR_TRUE;
}

/* IO 借用栈上 fixture 和单独管理的 bytes，不拥有关闭时可释放的资源。 */
static void close_fixture_reader(SZrState *state, TZrPtr data) {
    ZR_UNUSED_PARAMETER(state);
    ZR_UNUSED_PARAMETER(data);
}

/* 两个静态描述符在 State_Destroy 之前保持有效，注册表借用其存储。 */
static const ZrLibFunctionDescriptor kFunctions[] = {
        {
                .name = "probe",
                .minArgumentCount = 0u,
                .maxArgumentCount = 0u,
                .callback = call_binding_probe,
                .returnTypeName = "int",
        },
};

/* 方法、只读属性与元方法刻意共存，用以区别 CALL、GET 和 META 契约。 */
static const ZrLibMethodDescriptor kMethods[] = {
        {
                .name = "read",
                .minArgumentCount = 0u,
                .maxArgumentCount = 0u,
                .callback = call_binding_probe,
                .returnTypeName = "int",
        },
        {
                .name = "__get_value",
                .minArgumentCount = 0u,
                .maxArgumentCount = 0u,
                .callback = call_binding_get_value,
                .returnTypeName = "int",
                .propertyName = "value",
                .propertyReferenceAccess = ZR_LIB_REFERENCE_ACCESS_READONLY,
        },
};

static const ZrLibFieldDescriptor kFields[] = {
        {.name = "stored", .typeName = "int"},
};

static const ZrLibMetaMethodDescriptor kMetaMethods[] = {
        {
                .metaType = ZR_META_CALL,
                .minArgumentCount = 0u,
                .maxArgumentCount = 0u,
                .callback = call_binding_probe,
                .returnTypeName = "int",
        },
};

static const ZrLibTypeDescriptor kTypes[] = {
        {
                .name = "NativeThing",
                .prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_CLASS,
                .fields = kFields,
                .fieldCount = ZR_ARRAY_COUNT(kFields),
                .methods = kMethods,
                .methodCount = ZR_ARRAY_COUNT(kMethods),
                .metaMethods = kMetaMethods,
                .metaMethodCount = ZR_ARRAY_COUNT(kMetaMethods),
        },
};

static const ZrLibFunctionDescriptor kTypeFunctions[] = {
        {.name = "make", .callback = call_binding_make, .returnTypeName = "NativeThing"},
};

/* 模块重注册测试依赖这些 ABI 与签名字段构成可比较的 provider 身份。 */
static const ZrLibModuleDescriptor kModule = {
        .abiVersion = ZR_VM_NATIVE_PLUGIN_ABI_VERSION,
        .moduleName = "call_binding_native_registry",
        .functions = kFunctions,
        .functionCount = 1u,
        .moduleVersion = "1.0.0",
        .minRuntimeAbi = ZR_VM_NATIVE_RUNTIME_ABI_VERSION,
};

static const ZrLibModuleDescriptor kTypeModule = {
        .abiVersion = ZR_VM_NATIVE_PLUGIN_ABI_VERSION,
        .moduleName = "call_binding_native_types",
        .functions = kTypeFunctions,
        .functionCount = ZR_ARRAY_COUNT(kTypeFunctions),
        .types = kTypes,
        .typeCount = ZR_ARRAY_COUNT(kTypes),
        .moduleVersion = "1.0.0",
        .minRuntimeAbi = ZR_VM_NATIVE_RUNTIME_ABI_VERSION,
};

/* Removing a provider shifts later registry entries, but must not change their identities. */
static int test_provider_replacement_keeps_neighbor(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrGcRootLease oldRoot = {0};
    int failed = 1;
    ZrLibModuleDescriptor original = kModule;
    ZrLibModuleDescriptor neighbor = kModule;
    original.moduleName = "zircon.math";
    neighbor.moduleName = "zircon.other";
    ZrLibModuleDescriptor replacement = original;
    if (state == ZR_NULL) return 1;
    if (!ZrLibrary_NativeRegistry_RegisterModule(state->global, &original) ||
        !ZrLibrary_NativeRegistry_RegisterModule(state->global, &neighbor)) goto cleanup;
    const SZrTypeValue *first = ZrLib_Module_GetExport(state, original.moduleName, "probe");
    if (first == ZR_NULL) goto cleanup;
    SZrClosureNative *old = (SZrClosureNative *)first->value.object;
    if (!ZrCore_Gc_RootLeaseAcquire(state, first->value.object, &oldRoot)) goto cleanup;
    const SZrTypeValue *second = ZrLib_Module_GetExport(state, neighbor.moduleName, "probe");
    if (second == ZR_NULL) goto cleanup;
    SZrClosureNative *other = (SZrClosureNative *)second->value.object;
    SZrObjectModule *cached = ZrLib_Module_GetLoaded(state, neighbor.moduleName);
    SZrCallBindingContract contract;
    SZrCallBindingTarget target;
    if (!ZrLibrary_NativeRegistry_GetCallBindingIdentity(state->global, other, &contract)) goto cleanup;
    TZrUInt64 generation = other->callBindingGeneration;
    if (!ZrLibrary_NativeRegistry_RegisterModule(state->global, &original)) goto cleanup;
    first = ZrLib_Module_GetExport(state, original.moduleName, "probe");
    if (first == ZR_NULL || first->value.object != (SZrRawObject *)old) goto cleanup;
    if (!ZrLibrary_NativeRegistry_RegisterModule(state->global, &replacement)) goto cleanup;
    if (ZrLib_Module_GetLoaded(state, original.moduleName) != ZR_NULL || cached == ZR_NULL ||
        ZrLib_Module_GetLoaded(state, neighbor.moduleName) != cached) goto cleanup;
    first = ZrLib_Module_GetExport(state, original.moduleName, "probe");
    if (first == ZR_NULL || first->value.object == (SZrRawObject *)old) goto cleanup;
    if (ZrLibrary_NativeRegistry_ResolveCallBinding(state, &contract, &target, ZR_NULL) != ZR_CALL_BINDING_OK ||
        target.callableObject != (SZrRawObject *)other || target.targetGeneration != generation) goto cleanup;
    SZrTypeValue result = {0};
    if (!ZrLib_CallModuleExport(state, neighbor.moduleName, "probe", ZR_NULL, 0, &result)) goto cleanup;
    failed = !ZR_VALUE_IS_TYPE_SIGNED_INT(result.type) || result.value.nativeObject.nativeInt64 != 7;
cleanup:
    ZrCore_Gc_RootLeaseRelease(state->global, &oldRoot);
    ZrTests_Runtime_State_Destroy(state);
    return failed;
}

enum { MATERIALIZATION_FAILURES = 12 };
static unsigned constructionAttempts;
static unsigned scopedAttempts;

static TZrBool collect_during_construction(SZrState *state, SZrObjectModule *module,
                                           const ZrLibModuleDescriptor *descriptor) {
    ++constructionAttempts;
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    SZrString *name = ZrCore_String_CreateFromNative(state, (TZrNativeString)descriptor->functions[0].name);
    const SZrTypeValue *value = ZrCore_Module_GetPubExport(state, module, name);
    if (!value || !value->isNative || value->type != ZR_VALUE_TYPE_CLOSURE || !value->value.object)
        return ZR_FALSE;
    if (!ZrCore_RawObject_IsPermanent(state, (SZrRawObject *)module) &&
        !ZrCore_RawObject_IsPermanent(state, value->value.object)) ++scopedAttempts;
    return constructionAttempts > MATERIALIZATION_FAILURES;
}

static TZrSize retained_after_collection(SZrState *state) {
    TZrSize count = 0;
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    for (SZrRawObject *object = state->global->garbageCollector->gcObjectList; object; object = object->next)
        ++count;
    return count;
}

static int test_failed_construction_releases_roots(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    if (!state) return 1;
    int failed = 1;
    SZrGarbageCollector *gc = state->global->garbageCollector;
    ZrLibModuleDescriptor original = kModule;
    original.moduleName = "zircon.math";
    ZrLibModuleDescriptor replacement = original;
    replacement.onMaterialize = collect_during_construction;
    SZrCallBindingContract contract;
    SZrCallBindingTarget target;
    if (!ZrLibrary_NativeRegistry_RegisterModule(state->global, &original)) goto cleanup;
    const SZrTypeValue *first = ZrLib_Module_GetExport(state, original.moduleName, "probe");
    if (!first || !ZrLibrary_NativeRegistry_GetCallBindingIdentity(state->global,
            (SZrClosureNative *)first->value.object, &contract)) goto cleanup;
    if (!ZrLibrary_NativeRegistry_RegisterModule(state->global, &replacement)) goto cleanup;

    const TZrSize retained = retained_after_collection(state);
    const TZrSize permanent = gc->permanentRootCount;
    const TZrSize ignored = gc->ignoredObjectCount;
    TZrBool bounded = ZR_TRUE;
    printf("baseline permanent=%zu retained=%zu ignored=%zu\n", (size_t)permanent, (size_t)retained, (size_t)ignored);
    for (unsigned i = 1; i <= MATERIALIZATION_FAILURES; ++i) {
        if (ZrLibrary_NativeRegistry_ResolveCallBinding(state, &contract, &target, ZR_NULL) !=
                ZR_CALL_BINDING_TARGET_NOT_FOUND || target.callableObject || target.native.function ||
                constructionAttempts != i || ZrLib_Module_GetLoaded(state, original.moduleName)) goto cleanup;
        TZrSize live = retained_after_collection(state);
        printf("rollback=%u permanent=%zu retained=%zu ignored=%zu\n", i, (size_t)gc->permanentRootCount,
                (size_t)live, (size_t)gc->ignoredObjectCount);
        if (gc->permanentRootCount != permanent || live != retained || gc->ignoredObjectCount != ignored)
            bounded = ZR_FALSE;
    }
    if (!bounded || scopedAttempts != MATERIALIZATION_FAILURES) goto cleanup;
    if (ZrLibrary_NativeRegistry_ResolveCallBinding(state, &contract, &target, ZR_NULL) != ZR_CALL_BINDING_OK)
        goto cleanup;
    TZrSize live = retained_after_collection(state);
    SZrObjectModule *module = ZrLib_Module_GetLoaded(state, original.moduleName);
    printf("retry permanent=%zu retained=%zu ignored=%zu\n", (size_t)gc->permanentRootCount,
            (size_t)live, (size_t)gc->ignoredObjectCount);
    if (!module || !target.callableObject || scopedAttempts != MATERIALIZATION_FAILURES + 1 ||
        ZrCore_RawObject_IsPermanent(state, (SZrRawObject *)module) ||
        ZrCore_RawObject_IsPermanent(state, target.callableObject) ||
        !ZrCore_GarbageCollector_IsObjectIgnored(state->global, (SZrRawObject *)module) ||
        !ZrCore_GarbageCollector_IsObjectIgnored(state->global, target.callableObject) ||
        gc->permanentRootCount != permanent || gc->ignoredObjectCount != ignored + 2) goto cleanup;
    SZrTypeValue result = {0};
    if (!ZrLib_CallModuleExport(state, original.moduleName, "probe", ZR_NULL, 0, &result)) goto cleanup;
    failed = !ZR_VALUE_IS_TYPE_SIGNED_INT(result.type) || result.value.nativeObject.nativeInt64 != 7 ||
            constructionAttempts != MATERIALIZATION_FAILURES + 1;
cleanup:
    ZrTests_Runtime_State_Destroy(state);
    return failed;
}

#include "native_provider_retirement_cases.h"
#include "native_checkpoint_cases.h"

/* BUG: NDEBUG 会删除含注册、调用、写文件和重载的 assert 表达式，
 * Release 目标因而既不能验证绑定，也可能继续读取未初始化的结果。 */
int main(void) {
    if (test_provider_replacement_keeps_neighbor()) return 1;
    if (test_failed_construction_releases_roots()) return 1;
    if (test_successful_provider_retirement()) return 1;
    if (test_checkpoint_restores_leased_closures()) return 1;
    if (test_checkpoint_rejects_retired_closures()) return 1;
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrString *moduleName;
    SZrObjectModule *module;
    const SZrTypeValue *exportValue;
    SZrClosureNative *closure;
    SZrCallBindingContract contract;
    SZrCallBindingTarget target;
    SZrCallBindingDiagnostic diagnostic;
    EZrCallBindingStatus status;

    assert(state != ZR_NULL);
    assert(ZrLibrary_NativeRegistry_RegisterModule(state->global, &kModule));
    assert(ZrLibrary_NativeRegistry_RegisterModule(state->global, &kTypeModule));
    /* 手工调用、编译脚本及二进制重载应解析到同一原生方法契约。 */
    {
        SZrString *typeModuleName = ZrCore_String_CreateFromNative(state, (TZrNativeString)kTypeModule.moduleName);
        SZrObjectModule *typeModule = ZrCore_Module_ImportByPath(state, typeModuleName);
        assert(typeModule != ZR_NULL);
        {
            SZrObjectPrototype *prototype = ZrLib_Type_FindPrototype(state, "NativeThing");
            SZrObject *instance = ZrLib_Type_NewInstanceWithPrototype(state, prototype);
            SZrString *methodName = ZrCore_String_CreateFromNative(state, (TZrNativeString)"read");
            SZrTypeValue key;
            SZrTypeValue receiver;
            SZrTypeValue result;
            const SZrTypeValue *callable;
            assert(prototype != ZR_NULL && instance != ZR_NULL && methodName != ZR_NULL);
            ZrCore_Value_InitAsRawObject(state, &key, ZR_CAST_RAW_OBJECT_AS_SUPER(methodName));
            key.type = ZR_VALUE_TYPE_STRING;
            callable = ZrCore_Object_GetValue(state, instance, &key);
            assert(callable != ZR_NULL);
            ZrCore_Value_InitAsRawObject(state, &receiver, ZR_CAST_RAW_OBJECT_AS_SUPER(instance));
            receiver.type = ZR_VALUE_TYPE_OBJECT;
            assert(ZrLib_CallValue(state, callable, &receiver, ZR_NULL, 0u, &result));
            assert(ZR_VALUE_IS_TYPE_SIGNED_INT(result.type) && result.value.nativeObject.nativeInt64 == 7);
            {
                SZrMeta *meta = ZrCore_Object_GetMetaRecursively(state->global, instance, ZR_META_CALL);
                SZrTypeValue metaCallable;
                assert(meta != ZR_NULL && meta->function != ZR_NULL);
                ZrCore_Value_InitAsRawObject(state, &metaCallable,
                        ZR_CAST_RAW_OBJECT_AS_SUPER(meta->function));
                assert(ZrLib_CallValue(state, &metaCallable, &receiver, ZR_NULL, 0u, &result));
                assert(ZR_VALUE_IS_TYPE_SIGNED_INT(result.type) && result.value.nativeObject.nativeInt64 == 7);
            }
        }
    }
    /* 编译端必须发布 provider relocation，而非把原生地址写进产物。 */
    {
        const char *source =
                "var nativeModule = import(\"call_binding_native_types\");\n"
                "var thing = nativeModule.make();\n"
                "return thing.read();\n";
        SZrFunction *compiled = ZrParser_Source_Compile(state, source, strlen(source),
                ZrCore_String_CreateFromNative(state, "native_call_binding_pipeline.zr"));
        TZrInt64 result = 0;
        TZrBool sawProviderBinding = ZR_FALSE;
        assert(compiled != ZR_NULL);
        for (TZrUInt32 cacheIndex = 0u; cacheIndex < compiled->callSiteCacheLength; ++cacheIndex) {
            const SZrCallBindingContract *fact = &compiled->callSiteCaches[cacheIndex].binding.contract;
            if (fact->moduleSignatureHash == ZrLibrary_NativeRegistry_ComputeModuleSignatureHash(&kTypeModule)) {
                sawProviderBinding = ZR_TRUE;
                assert(compiled->callSiteCaches[cacheIndex].bindingLocation.kind == ZR_CALL_BINDING_RELOCATION_MODULE);
                SZrArtifactCallBindingRow row = {
                    .schemaVersion = ZR_CALL_BINDING_SCHEMA_VERSION,
                    .functionIndex = 0u,
                    .cacheIndex = cacheIndex,
                    .instructionIndex = compiled->callSiteCaches[cacheIndex].instructionIndex,
                    .contract = *fact,
                    .location = compiled->callSiteCaches[cacheIndex].bindingLocation,
                };
                TZrByte encoded[ZR_ARTIFACT_CALL_BINDING_ROW_ENCODED_SIZE];
                assert(row.location.targetIndex != ZR_CALL_BINDING_SLOT_NONE);
                assert(ZrCore_Artifact_WriteCallBindingRow(&row, encoded,
                        sizeof(encoded), ZR_NULL) == ZR_ARTIFACT_STATUS_OK);
            }
        }
        assert(sawProviderBinding);
        assert(ZrTests_Runtime_Function_ExecuteExpectInt64(state, compiled, &result));
        assert(result == 7);
        {
            const TZrChar *path = "native_call_binding_pipeline.zro";
            TZrByte *bytes;
            TZrSize byteLength = 0u;
            ZrTestsFixtureReader fixture = {0};
            SZrIo *io;
            SZrIoSource *artifact;
            SZrFunction *loaded;
            TZrInt64 loadedResult = 0;
            assert(ZrParser_Writer_WriteBinaryFile(state, compiled, path));
            bytes = ZrTests_Fixture_ReadFileBytes(path, &byteLength);
            assert(bytes != ZR_NULL && byteLength != 0u);
            fixture.bytes = bytes;
            fixture.length = byteLength;
            io = ZrCore_Io_New(state->global);
            assert(io != ZR_NULL);
            ZrCore_Io_Init(state, io, ZrTests_Fixture_ReaderRead,
                    close_fixture_reader, &fixture);
            io->isBinary = ZR_TRUE;
            artifact = ZrCore_Io_ReadSourceNew(io);
            assert(artifact != ZR_NULL);
            loaded = ZrCore_Io_LoadEntryFunctionToRuntime(state, artifact);
            assert(loaded != ZR_NULL);
            assert(ZrTests_Runtime_Function_ExecuteExpectInt64(state, loaded, &loadedResult));
            assert(loadedResult == 7);
            ZrCore_Io_ReadSourceFree(state->global, artifact);
            ZrCore_Io_Free(state->global, io);
            free(bytes);
            remove(path);
        }
    }
    moduleName = ZrCore_String_CreateFromNative(state, (TZrNativeString)kModule.moduleName);
    assert(moduleName != ZR_NULL);
    module = ZrCore_Module_ImportByPath(state, moduleName);
    assert(module != ZR_NULL);
    exportValue = ZrCore_Module_GetPubExport(state, module, ZrCore_String_CreateFromNative(state, "probe"));
    assert(exportValue != ZR_NULL && exportValue->value.object != ZR_NULL);
    closure = (SZrClosureNative *)exportValue->value.object;
    assert(ZrLibrary_NativeRegistry_GetCallBindingIdentity(state->global, closure, &contract));
    assert(contract.targetMetadataToken != 0u && contract.signatureToken != 0u);
    {
        SZrCallBindingContract methodContract;
        SZrCallBindingContract propertyContract;
        SZrCallBindingContract metaContract;
        assert(ZrLibrary_NativeCallBinding_GetDescriptorContract(
                &kTypeModule, &kTypes[0], ZR_NATIVE_CALL_BINDING_METHOD, &kMethods[0], &methodContract));
        assert(ZrLibrary_NativeCallBinding_GetDescriptorContract(
                &kTypeModule, &kTypes[0], ZR_NATIVE_CALL_BINDING_METHOD, &kMethods[1], &propertyContract));
        assert(ZrLibrary_NativeCallBinding_GetDescriptorContract(
                &kTypeModule, &kTypes[0], ZR_NATIVE_CALL_BINDING_META_METHOD, &kMetaMethods[0], &metaContract));
        assert(methodContract.operation == ZR_CALL_BINDING_OPERATION_CALL);
        assert(propertyContract.operation == ZR_CALL_BINDING_OPERATION_GET);
        assert(metaContract.operation == ZR_CALL_BINDING_OPERATION_META);
        assert(methodContract.ownerTypeToken != 0u && methodContract.layoutHash != 0u);
        assert(methodContract.moduleSignatureHash == ZrLibrary_NativeRegistry_ComputeModuleSignatureHash(&kTypeModule));
        /* One cache gives the same contracts, also when a pass goes on to another module and back. */
        {
            SZrNativeContractHashCache cache = {0};
            SZrCallBindingContract cached;
            for (TZrUInt32 pass = 0u; pass < 2u; pass++) {
                assert(ZrLibrary_NativeCallBinding_GetDescriptorContractCached(&kTypeModule, &kTypes[0],
                        ZR_NATIVE_CALL_BINDING_METHOD, &kMethods[0], &cache, &cached));
                assert(memcmp(&cached, &methodContract, sizeof(cached)) == 0);
                assert(ZrLibrary_NativeCallBinding_GetDescriptorContractCached(&kTypeModule, &kTypes[0],
                        ZR_NATIVE_CALL_BINDING_META_METHOD, &kMetaMethods[0], &cache, &cached));
                assert(memcmp(&cached, &metaContract, sizeof(cached)) == 0);
                assert(ZrLibrary_NativeCallBinding_GetDescriptorContractCached(&kModule, ZR_NULL,
                        ZR_NATIVE_CALL_BINDING_FUNCTION, &kModule.functions[0], &cache, &cached));
                assert(memcmp(&cached, &contract, sizeof(cached)) == 0);
            }
        }
    }

    memset(&diagnostic, 0, sizeof(diagnostic));
    status = ZrLibrary_NativeRegistry_ResolveCallBinding(state, &contract, &target, &diagnostic);
    assert(status == ZR_CALL_BINDING_OK);
    assert(target.targetKind == ZR_CALL_BINDING_TARGET_NATIVE);
    assert(target.callableObject == (SZrRawObject *)closure);
    assert(target.native.function == closure->nativeFunction);

    contract.signatureHash ^= 1u;
    status = ZrLibrary_NativeRegistry_ResolveCallBinding(state, &contract, &target, &diagnostic);
    assert(status == ZR_CALL_BINDING_SIGNATURE_MISMATCH);
    assert(diagnostic.status == ZR_CALL_BINDING_SIGNATURE_MISMATCH);
    /* 替换描述符后旧消费端须报告过时代际；静态存储保证注册表借用安全。 */
    {
        const char *source = "var provider = import(\"call_binding_native_registry\"); return provider.probe();";
        SZrFunction *compiled = ZrParser_Source_Compile(state, source, strlen(source),
                ZrCore_String_CreateFromNative(state, "native_call_binding_reload.zr"));
        static ZrLibModuleDescriptor replacement;
        TZrInt64 result = 0;
        assert(compiled != ZR_NULL);
        assert(ZrTests_Runtime_Function_ExecuteExpectInt64(state, compiled, &result));
        assert(result == 7);
        replacement = kModule;
        assert(ZrLibrary_NativeRegistry_RegisterModule(state->global, &replacement));
        ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
        assert(!ZrTests_Runtime_Function_ExecuteExpectInt64(state, compiled, &result));
        assert(state->lastCallBindingError.status == ZR_CALL_BINDING_STALE_GENERATION);
    }
    ZrTests_Runtime_State_Destroy(state);
    return 0;
}
