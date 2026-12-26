#include "unity.h"

#include <stdlib.h>
#include <string.h>

#include "zr_vm_core/call_binding.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/global.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/string.h"

void setUp(void) {}
void tearDown(void) {}

// 各测试共用同一份合法的直接调用契约，再逐项改变签名、布局或代际来隔离拒绝原因。
static SZrCallBindingContract contract(void) {
    SZrCallBindingContract value = {0};
    value.bindingKind = ZR_CALL_BINDING_DIRECT;
    value.targetMetadataToken = ZR_METADATA_TOKEN_MAKE(ZR_METADATA_TABLE_MEMBER_DEF, 7u);
    value.signatureToken = ZR_METADATA_TOKEN_MAKE(ZR_METADATA_TABLE_SIGNATURE, 9u);
    value.signatureHash = 0x1020304050607080ULL;
    value.moduleSignatureHash = 0x9080706050403020ULL;
    value.dispatchSlot = ZR_CALL_BINDING_SLOT_NONE;
    return value;
}

static TZrInt64 native_entry(struct SZrState *state) { (void)state; return 13; }
static TZrInt64 aot_entry(struct SZrState *state) { (void)state; return 19; }
static void aot_invoke(struct SZrState *state, FZrAotEntryThunk target,
        const struct SZrAotMethodInfo *method, struct SZrTypeValue *self,
        struct SZrTypeValue *args, struct SZrTypeValue *result) {
    (void)state; (void)target; (void)method; (void)self; (void)args; (void)result;
}

// 解析层必须保留目标表示形式；后续分派分别按 VM、native 和 AOT 入口消费这些联合体字段。
static void test_resolve_vm_native_and_aot_targets(void) {
    SZrCallBindingContract expected = contract();
    SZrCallBindingCandidate candidate = {0};
    SZrCallBinding binding = {0};
    SZrFunction function = {0};
    SZrAotMethodInfo method = {0};

    candidate.contract = expected;
    candidate.generation = 1u;
    candidate.target.targetKind = ZR_CALL_BINDING_TARGET_VM;
    candidate.target.vm.function = &function;
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_OK,
            ZrCore_CallBinding_Resolve(&expected, &candidate, 1u, 1u, &binding, ZR_NULL));
    TEST_ASSERT_EQUAL_PTR(&function, binding.target.vm.function);
    candidate.target.targetKind = ZR_CALL_BINDING_TARGET_NATIVE;
    candidate.target.native.function = native_entry;
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_OK,
            ZrCore_CallBinding_Resolve(&expected, &candidate, 1u, 1u, &binding, ZR_NULL));
    TEST_ASSERT_EQUAL_INT64(13, binding.target.native.function(ZR_NULL));
    memset(&candidate.target, 0, sizeof(candidate.target));
    candidate.target.targetKind = ZR_CALL_BINDING_TARGET_AOT;
    candidate.target.aot.thunk = aot_entry;
    candidate.target.aot.methodInfo = &method;
    candidate.target.aot.invoker = aot_invoke;
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_OK,
            ZrCore_CallBinding_Resolve(&expected, &candidate, 1u, 1u, &binding, ZR_NULL));
    TEST_ASSERT_EQUAL_INT64(19, binding.target.aot.thunk(ZR_NULL));
}

// 重载或契约漂移后不能继续使用旧入口；Validate 与再次 Resolve 都需清掉已解析目标。
static void test_contract_mismatch_and_reload_clear_resolved_target(void) {
    SZrCallBindingContract expected = contract();
    SZrCallBindingCandidate candidate = {0};
    SZrCallBinding binding = {0};
    SZrCallBindingDiagnostic diagnostic = {0};
    candidate.contract = expected;
    candidate.generation = 2u;
    candidate.target.targetKind = ZR_CALL_BINDING_TARGET_NATIVE;
    candidate.target.native.function = native_entry;
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_OK,
            ZrCore_CallBinding_Resolve(&expected, &candidate, 1u, 2u, &binding, &diagnostic));
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_STALE_GENERATION,
            ZrCore_CallBinding_Validate(&binding, 3u, &diagnostic));
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_TARGET_NONE, binding.target.targetKind);
    TEST_ASSERT_EQUAL_UINT64(2u, diagnostic.expected);
    TEST_ASSERT_EQUAL_UINT64(3u, diagnostic.actual);
    candidate.contract.signatureHash++;
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_SIGNATURE_MISMATCH,
            ZrCore_CallBinding_Resolve(&expected, &candidate, 1u, 2u, &binding, &diagnostic));
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_TARGET_NONE, binding.target.targetKind);
    candidate.contract = expected;
    candidate.contract.moduleSignatureHash++;
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_MODULE_MISMATCH,
            ZrCore_CallBinding_Resolve(&expected, &candidate, 1u, 2u, &binding, &diagnostic));
}

// 缺目标、重复目标或缺失签名证据均不可退化为任意一个可调用入口。
static void test_missing_ambiguous_and_illegal_contracts_fail(void) {
    SZrCallBindingContract expected = contract();
    SZrCallBindingCandidate candidates[2] = {0};
    SZrCallBinding binding = {0};
    candidates[0].contract = expected;
    candidates[0].generation = 1u;
    candidates[0].target.targetKind = ZR_CALL_BINDING_TARGET_NATIVE;
    candidates[0].target.native.function = native_entry;
    candidates[1] = candidates[0];
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_TARGET_NOT_FOUND,
            ZrCore_CallBinding_Resolve(&expected, ZR_NULL, 0u, 1u, &binding, ZR_NULL));
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_AMBIGUOUS_TARGET,
            ZrCore_CallBinding_Resolve(&expected, candidates, 2u, 1u, &binding, ZR_NULL));
    expected.signatureHash = 0u;
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_MISSING_CONTRACT,
            ZrCore_CallBinding_Resolve(&expected, candidates, 1u, 1u, &binding, ZR_NULL));
    expected = contract();
    expected.signatureToken = ZR_METADATA_TOKEN_MAKE(ZR_METADATA_TABLE_TYPE_DEF, 1u);
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_INVALID_TOKEN,
            ZrCore_CallBinding_CheckContract(&expected, ZR_NULL));
}

// 虚调用额外依赖拥有者布局和槽范围，类型化函数值则允许不绑定固定的成员定义 token。
static void test_virtual_interface_and_typed_function_keep_signature_contract(void) {
    SZrCallBindingContract expected = contract();
    SZrCallBindingCandidate candidate = {0};
    SZrCallBinding binding = {0};
    expected.ownerTypeToken = ZR_METADATA_TOKEN_MAKE(ZR_METADATA_TABLE_TYPE_DEF, 2u);
    expected.layoutVersion = 1u;
    expected.layoutHash = 123u;
    expected.dispatchSlot = 3u;
    candidate.generation = 1u;
    candidate.target.targetKind = ZR_CALL_BINDING_TARGET_NATIVE;
    candidate.target.native.function = native_entry;
    candidate.target.dispatchSlotCount = 4u;
    for (TZrUInt32 kind = ZR_CALL_BINDING_VIRTUAL; kind <= ZR_CALL_BINDING_INTERFACE; ++kind) {
        expected.bindingKind = kind;
        candidate.contract = expected;
        TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_OK,
                ZrCore_CallBinding_Resolve(&expected, &candidate, 1u, 1u, &binding, ZR_NULL));
        candidate.contract.layoutHash++;
        TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_LAYOUT_MISMATCH,
                ZrCore_CallBinding_Resolve(&expected, &candidate, 1u, 1u, &binding, ZR_NULL));
    }
    candidate.contract = expected;
    candidate.target.dispatchSlotCount = 3u;
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_INVALID_SLOT,
            ZrCore_CallBinding_Resolve(&expected, &candidate, 1u, 1u, &binding, ZR_NULL));
    expected = contract();
    expected.bindingKind = ZR_CALL_BINDING_TYPED_FUNCTION;
    expected.targetMetadataToken = 0u;
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_OK, ZrCore_CallBinding_CheckContract(&expected, ZR_NULL));
}

// provider 可独立于函数代际更新，闭包目标自身的代际也必须参与有效性检查。
static void test_native_provider_generation_invalidates_resolved_closure(void) {
    SZrCallBindingContract expected = contract();
    SZrCallBindingCandidate candidate = {0};
    SZrCallBinding binding = {0};
    SZrClosureNative closure = {0};
    candidate.contract = expected;
    candidate.generation = 1u;
    candidate.target.targetKind = ZR_CALL_BINDING_TARGET_NATIVE;
    candidate.target.native.function = native_entry;
    candidate.target.targetGeneration = 1u;
    candidate.target.callableObject = (SZrRawObject *)&closure;
    closure.super.type = ZR_RAW_OBJECT_TYPE_CLOSURE;
    closure.super.isNative = ZR_TRUE;
    closure.callBindingGeneration = 1u;
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_OK,
            ZrCore_CallBinding_Resolve(&expected, &candidate, 1u, 1u, &binding, ZR_NULL));
    ++closure.callBindingGeneration;
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_STALE_GENERATION,
            ZrCore_CallBinding_Validate(&binding, 1u, ZR_NULL));
    TEST_ASSERT_EQUAL_UINT32(ZR_CALL_BINDING_TARGET_NONE, binding.target.targetKind);
}

// 模块重载递增函数图代际；共享常量和反向引用不能导致重复递增或无限遍历。
static void test_generation_walk_visits_shared_constant_and_cycle_once(void) {
    SZrFunction root = {0}, child = {0}, method = {0};
    SZrTypeValue constants[2] = {0}, backEdge = {0};
    root.super.type = ZR_RAW_OBJECT_TYPE_FUNCTION;
    method.super.type = ZR_RAW_OBJECT_TYPE_FUNCTION;
    root.childFunctionLength = 1u;
    root.childFunctionList = &child;
    root.constantValueLength = 2u;
    root.constantValueList = constants;
    for (TZrUInt32 index = 0u; index < 2u; ++index) {
        constants[index].type = ZR_VALUE_TYPE_FUNCTION;
        constants[index].value.object = (SZrRawObject *)&method;
    }
    method.constantValueLength = 1u;
    method.constantValueList = &backEdge;
    backEdge.type = ZR_VALUE_TYPE_FUNCTION;
    backEdge.value.object = (SZrRawObject *)&root;
    root.callBindingGeneration = child.callBindingGeneration = method.callBindingGeneration = 1u;
    TEST_ASSERT_TRUE(ZrCore_CallBinding_AdvanceGeneration(&root));
    TEST_ASSERT_EQUAL_UINT64(2u, root.callBindingGeneration);
    TEST_ASSERT_EQUAL_UINT64(2u, child.callBindingGeneration);
    TEST_ASSERT_EQUAL_UINT64(2u, method.callBindingGeneration);
}

// LinkFunction 可分配指令索引映射；此夹具提供与全局状态契约一致的可释放分配器。
static TZrPtr site_allocator(TZrPtr context, TZrPtr pointer, TZrSize oldSize,
                            TZrSize newSize, TZrInt64 type) {
    (void)context; (void)oldSize; (void)type;
    if (newSize == 0u) {
        free(pointer);
        return ZR_NULL;
    }
    return realloc(pointer, newSize);
}

// 构造一个未解析的调用点，经真实链接入口检查指令、操作和缓存槽是否属于同一调用契约。
static TZrBool link_deferred_site(TZrUInt32 kind, EZrInstructionCode opcode,
        TZrUInt32 operation, TZrUInt16 operandCacheIndex, TZrMetadataToken ownerToken,
        SZrCallBindingDiagnostic *diagnostic) {
    SZrGlobalState global = {0};
    SZrState state = {0};
    SZrFunction function = {0};
    SZrFunctionCallSiteCacheEntry entry = {0};
    TZrInstruction instructions[2] = {0};
    SZrString moduleName = {0};
    SZrTypeValue moduleConstant = {0};
    TZrBool linked;
    global.allocator = site_allocator;
    state.global = &global;
    function.instructionsList = instructions;
    function.instructionsLength = 2u;
    function.callSiteCaches = &entry;
    function.callSiteCacheLength = 1u;
    moduleConstant.type = ZR_VALUE_TYPE_STRING;
    moduleConstant.value.object = ZR_CAST_RAW_OBJECT_AS_SUPER(&moduleName);
    function.constantValueList = &moduleConstant;
    function.constantValueLength = 1u;
    entry.kind = kind;
    entry.instructionIndex = 1u;
    entry.memberEntryIndex = ZR_CALL_BINDING_SLOT_NONE;
    entry.binding.contract = contract();
    entry.binding.contract.operation = operation;
    entry.binding.contract.ownerTypeToken = ownerToken;
    if (ownerToken != 0u) {
        entry.binding.contract.layoutHash = 1u;
        entry.binding.contract.layoutVersion = ZR_CALL_BINDING_SCHEMA_VERSION;
    }
    entry.bindingLocation.kind = ZR_CALL_BINDING_RELOCATION_VM_MODULE;
    instructions[1].instruction.operationCode = (TZrUInt16)opcode;
    instructions[1].instruction.operand.operand1[1] = operandCacheIndex;
    linked = ZrCore_CallBinding_LinkFunction(&state, &function, diagnostic);
    free(function.callBindingInstructionMap);
    if (!linked) TEST_ASSERT_EQUAL_UINT32(ZR_CALL_BINDING_TARGET_NONE, entry.binding.target.targetKind);
    return linked;
}

// 无效调用点必须在链接时拒绝，避免运行时将错误的缓存记录解释为另一个指令族。
static void test_deferred_binding_rejects_operation_cache_and_instruction_mismatches(void) {
    const struct {
        TZrUInt32 kind;
        EZrInstructionCode opcode;
        TZrUInt32 operation;
        TZrUInt16 cacheIndex;
    } cases[] = {
        {ZR_FUNCTION_CALLSITE_CACHE_KIND_KNOWN_CALL, ZR_INSTRUCTION_ENUM(FUNCTION_CALL),
         ZR_CALL_BINDING_OPERATION_GET, 0u},
        {ZR_FUNCTION_CALLSITE_CACHE_KIND_META_GET, ZR_INSTRUCTION_ENUM(SUPER_META_GET_CACHED),
         ZR_CALL_BINDING_OPERATION_CALL, 0u},
        {ZR_FUNCTION_CALLSITE_CACHE_KIND_META_GET, ZR_INSTRUCTION_ENUM(SUPER_META_GET_CACHED),
         ZR_CALL_BINDING_OPERATION_SET, 0u},
        {ZR_FUNCTION_CALLSITE_CACHE_KIND_META_GET, ZR_INSTRUCTION_ENUM(FUNCTION_CALL),
         ZR_CALL_BINDING_OPERATION_GET, 0u},
        {ZR_FUNCTION_CALLSITE_CACHE_KIND_META_GET, ZR_INSTRUCTION_ENUM(SUPER_META_GET_CACHED),
         ZR_CALL_BINDING_OPERATION_GET, 1u},
        {ZR_FUNCTION_CALLSITE_CACHE_KIND_NONE, ZR_INSTRUCTION_ENUM(FUNCTION_CALL),
         ZR_CALL_BINDING_OPERATION_CALL, 0u}
    };
    SZrCallBindingDiagnostic diagnostic = {0};
    TEST_ASSERT_TRUE(link_deferred_site(ZR_FUNCTION_CALLSITE_CACHE_KIND_KNOWN_CALL,
            ZR_INSTRUCTION_ENUM(FUNCTION_CALL), ZR_CALL_BINDING_OPERATION_CALL, 0u, 0u, &diagnostic));
    for (TZrSize index = 0u; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        TEST_ASSERT_FALSE(link_deferred_site(cases[index].kind, cases[index].opcode,
                cases[index].operation, cases[index].cacheIndex, 0u, &diagnostic));
        TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_INVALID_RELOCATION, diagnostic.status);
        TEST_ASSERT_EQUAL_UINT32(1u, diagnostic.instructionIndex);
        TEST_ASSERT_EQUAL_UINT32(contract().targetMetadataToken, diagnostic.targetMetadataToken);
    }
}

// 链接产物中的 owner 必须指向定义实体，引用 token 不足以证明布局归属。
static void test_imported_binding_owner_must_be_a_definition_token(void) {
    SZrCallBindingDiagnostic diagnostic = {0};
    TEST_ASSERT_FALSE(link_deferred_site(ZR_FUNCTION_CALLSITE_CACHE_KIND_KNOWN_CALL,
            ZR_INSTRUCTION_ENUM(FUNCTION_CALL), ZR_CALL_BINDING_OPERATION_CALL, 0u,
            ZR_METADATA_TOKEN_MAKE(ZR_METADATA_TABLE_TYPE_REF, 1u), &diagnostic));
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_INVALID_RELOCATION, diagnostic.status);
    TEST_ASSERT_EQUAL_UINT32(1u, diagnostic.instructionIndex);
}

/* A virtual site remembers the method of the classes it has seen, until one of the classes or the method changes. */
static void test_virtual_site_remembers_methods_until_a_class_changes(void) {
    enum { LEAF_COUNT = 6 };
    SZrGlobalState global = {0};
    SZrState state = {0};
    SZrFunction caller = {0};
    SZrFunction baseMethod = {0};
    SZrFunction middleMethod = {0};
    SZrFunctionCallSiteCacheEntry entry = {0};
    SZrMemberDescriptor baseDescriptor = {0};
    SZrMemberDescriptor middleDescriptor = {0};
    SZrObjectPrototype base = {0};
    SZrObjectPrototype middle = {0};
    SZrObjectPrototype leaves[LEAF_COUNT] = {0};
    SZrObject objects[LEAF_COUNT] = {0};
    SZrTypeValue receivers[LEAF_COUNT] = {0};
    SZrTypeValue callable = {0};
    SZrCallBindingDiagnostic diagnostic = {0};

    global.allocator = site_allocator;
    state.global = &global;
    baseMethod.super.type = ZR_RAW_OBJECT_TYPE_FUNCTION;
    baseMethod.callBindingGeneration = 1u;
    baseMethod.hasCallableReturnType = ZR_TRUE;
    middleMethod = baseMethod;
    baseDescriptor.methodFunction = &baseMethod;
    middleDescriptor.methodFunction = &middleMethod;
    base.shapeId = 1u;
    base.layoutGeneration = 1u;
    base.memberDescriptors = &baseDescriptor;
    base.memberDescriptorCount = 1u;
    base.nextVirtualSlotIndex = 1u;
    middle.shapeId = 2u;
    middle.layoutGeneration = 1u;
    middle.superPrototype = &base;
    for (TZrUInt32 index = 0u; index < LEAF_COUNT; ++index) {
        leaves[index].shapeId = 3u + index;
        leaves[index].layoutGeneration = 1u;
        leaves[index].superPrototype = index == 0u ? &middle : &base;
        objects[index].super.type = ZR_RAW_OBJECT_TYPE_OBJECT;
        objects[index].prototype = &leaves[index];
        receivers[index].type = ZR_VALUE_TYPE_OBJECT;
        receivers[index].value.object = ZR_CAST_RAW_OBJECT_AS_SUPER(&objects[index]);
    }
    caller.super.type = ZR_RAW_OBJECT_TYPE_FUNCTION;
    caller.callBindingGeneration = 1u;
    caller.callSiteCaches = &entry;
    caller.callSiteCacheLength = 1u;
    entry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET;
    entry.picSlotCount = 1u;
    entry.picSlots[0].cachedOwnerPrototype = &base;
    entry.picSlots[0].cachedOwnerShapeId = base.shapeId;
    entry.binding.generation = 1u;
    entry.binding.contract = contract();
    entry.binding.contract.bindingKind = ZR_CALL_BINDING_VIRTUAL;
    entry.binding.contract.dispatchSlot = 0u;
    entry.binding.contract.ownerTypeToken = ZR_METADATA_TOKEN_MAKE(ZR_METADATA_TABLE_TYPE_DEF, 1u);
    entry.binding.contract.layoutHash = 1u;
    entry.binding.contract.layoutVersion = ZR_CALL_BINDING_SCHEMA_VERSION;
    entry.binding.contract.signatureHash = ZrCore_CallBinding_FunctionSignatureHash(&baseMethod);

    TEST_ASSERT_FALSE(ZrCore_CallBinding_TryRepeatDispatch(&state, &caller, 0u, &receivers[0], &callable));
    TEST_ASSERT_TRUE(ZrCore_CallBinding_PrepareMember(&state, &caller, 0u, &receivers[0], &callable, &diagnostic));
    TEST_ASSERT_EQUAL_PTR(&baseMethod, callable.value.object);
    callable.value.object = ZR_NULL;
    TEST_ASSERT_TRUE(ZrCore_CallBinding_TryRepeatDispatch(&state, &caller, 0u, &receivers[0], &callable));
    TEST_ASSERT_EQUAL_PTR(&baseMethod, callable.value.object);

    /* The class between the receiver's class and the base class gets its own version. */
    middle.memberDescriptors = &middleDescriptor;
    middle.memberDescriptorCount = 1u;
    ++middle.layoutGeneration;
    TEST_ASSERT_FALSE(ZrCore_CallBinding_TryRepeatDispatch(&state, &caller, 0u, &receivers[0], &callable));
    TEST_ASSERT_TRUE(ZrCore_CallBinding_PrepareMember(&state, &caller, 0u, &receivers[0], &callable, &diagnostic));
    TEST_ASSERT_EQUAL_PTR(&middleMethod, callable.value.object);

    /* More classes than the site can remember. */
    for (TZrUInt32 round = 0u; round < 3u; ++round) {
        for (TZrUInt32 index = 0u; index < LEAF_COUNT; ++index) {
            TEST_ASSERT_TRUE(ZrCore_CallBinding_PrepareMember(
                    &state, &caller, 0u, &receivers[index], &callable, &diagnostic));
            TEST_ASSERT_EQUAL_PTR(index == 0u ? &middleMethod : &baseMethod, callable.value.object);
            TEST_ASSERT_EQUAL_PTR(callable.value.object, entry.binding.target.vm.function);
            TEST_ASSERT_TRUE(entry.picSlotCount <= ZR_FUNCTION_CALLSITE_CACHE_PIC_CAPACITY);
            TEST_ASSERT_EQUAL_PTR(&base, entry.picSlots[0].cachedOwnerPrototype);
        }
    }

    /* A changed method, an unloaded caller and a changed owner need a new selection. */
    TEST_ASSERT_TRUE(ZrCore_CallBinding_TryRepeatDispatch(
            &state, &caller, 0u, &receivers[LEAF_COUNT - 1], &callable));
    ++baseMethod.callBindingGeneration;
    TEST_ASSERT_FALSE(ZrCore_CallBinding_TryRepeatDispatch(
            &state, &caller, 0u, &receivers[LEAF_COUNT - 1], &callable));
    --baseMethod.callBindingGeneration;
    ++caller.callBindingGeneration;
    TEST_ASSERT_FALSE(ZrCore_CallBinding_TryRepeatDispatch(
            &state, &caller, 0u, &receivers[LEAF_COUNT - 1], &callable));
    --caller.callBindingGeneration;
    ++base.layoutGeneration;
    TEST_ASSERT_FALSE(ZrCore_CallBinding_TryRepeatDispatch(
            &state, &caller, 0u, &receivers[LEAF_COUNT - 1], &callable));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_resolve_vm_native_and_aot_targets);
    RUN_TEST(test_contract_mismatch_and_reload_clear_resolved_target);
    RUN_TEST(test_missing_ambiguous_and_illegal_contracts_fail);
    RUN_TEST(test_virtual_interface_and_typed_function_keep_signature_contract);
    RUN_TEST(test_native_provider_generation_invalidates_resolved_closure);
    RUN_TEST(test_generation_walk_visits_shared_constant_and_cycle_once);
    RUN_TEST(test_deferred_binding_rejects_operation_cache_and_instruction_mismatches);
    RUN_TEST(test_imported_binding_owner_must_be_a_definition_token);
    RUN_TEST(test_virtual_site_remembers_methods_until_a_class_changes);
    return UNITY_END();
}
