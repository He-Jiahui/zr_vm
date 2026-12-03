#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"

#include "aot_source_contract_match.h"

#define ARRAY_COUNT(array_) (sizeof(array_) / sizeof((array_)[0]))

/* 本套件按模块读取源码，守住 C AOT lowering 的分工和已移除路径。 */
/* TODO: 文本匹配可命中注释或死代码，源码合同需由执行测试补足。 */
/* BUG: 失败断言会跳过各用例末尾已读源码的释放。 */

/* 完整读取源码文件，失败返回 NULL；成功缓冲区由测试释放。 */
static char *read_text_file_owned(const char *path) {
    FILE *file;
    long fileSize;
    char *buffer;

    if (path == NULL) {
        return NULL;
    }

    file = fopen(path, "rb");
    if (file == NULL) {
        return NULL;
    }

    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return NULL;
    }

    fileSize = ftell(file);
    if (fileSize < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }

    buffer = (char *)malloc((size_t)fileSize + 1);
    if (buffer == NULL) {
        fclose(file);
        return NULL;
    }

    if (fileSize > 0 && fread(buffer, 1, (size_t)fileSize, file) != (size_t)fileSize) {
        free(buffer);
        fclose(file);
        return NULL;
    }

    buffer[fileSize] = '\0';
    fclose(file);
    return buffer;
}

/* 从 __FILE__ 定位仓库根，以适应构建目录中的测试运行。 */
static char *read_repo_text_file_owned(const char *relativePath) {
    const char *sourceFile = __FILE__;
    const char *marker;
    char path[1024];
    size_t rootLength;
    size_t relativeLength;

    if (relativePath == NULL) {
        return NULL;
    }

    marker = strstr(sourceFile, "tests/parser/test_aot_c_source_contracts.c");
    if (marker == NULL) {
        marker = strstr(sourceFile, "tests\\parser\\test_aot_c_source_contracts.c");
    }
    if (marker == NULL) {
        return read_text_file_owned(relativePath);
    }

    rootLength = (size_t)(marker - sourceFile);
    relativeLength = strlen(relativePath);
    if (rootLength + relativeLength + 1 >= sizeof(path)) {
        return NULL;
    }

    memcpy(path, sourceFile, rootLength);
    memcpy(path + rootLength, relativePath, relativeLength + 1);
    return read_text_file_owned(path);
}

/* 必需片段允许空白差异；此检查只证明源码形态存在。 */
static void assert_text_contains_all(const char *text, const char *const *needles, size_t needleCount) {
    size_t index;
    int missing = 0;

    for (index = 0; index < needleCount; index++) {
        if (!zr_test_aot_source_contract_contains(text, needles[index])) {
            printf("Missing source contract text: %s\n", needles[index]);
            missing = 1;
        }
    }
    TEST_ASSERT_FALSE_MESSAGE(missing, "missing required source contract text");
}

/* 逐字排除已迁移的旧实现片段。 */
static void assert_text_contains_none(const char *text, const char *const *needles, size_t needleCount) {
    size_t index;

    for (index = 0; index < needleCount; index++) {
        if (strstr(text, needles[index]) != NULL) {
            printf("Unexpected source contract text: %s\n", needles[index]);
            TEST_FAIL_MESSAGE("found forbidden source contract text");
        }
    }
}

/* 检查值 SemIR lowering 通过 frame layout 和对应 emitter 入口生成代码。 */
static void test_aot_c_source_lowers_value_semir_with_frame_layout(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_value_semir_for_function(",
            "SZrState *state",
            "const SZrAotExecIrFunction *functionIr",
            "const SZrAotExecIrFrameLayout *frameLayout",
            "backend_aot_try_write_c_value_semir_for_exec_instruction(",
    };
    static const char *const sourceNeedles[] = {
            "#include \"backend_aot/backend_aot_c_value_semir_calls.h\"",
            "#include \"backend_aot/backend_aot_c_value_semir_fields.h\"",
            "backend_aot_c_find_frame_slot_layout(",
            "backend_aot_c_value_semir_register_frame_bytes(",
            "frameLayout->slotLayouts",
            "ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT",
            "layout->typeLayoutId != ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE",
            "valueFrameBytes = backend_aot_c_value_semir_register_frame_bytes(frameLayout);",
            "(unsigned)valueFrameBytes",
            "ZR_SEMIR_OPCODE_FIELD_ADDR",
            "ZR_SEMIR_OPCODE_LOAD_VALUE",
            "ZR_SEMIR_OPCODE_STORE_VALUE",
            "ZR_SEMIR_OPCODE_COPY_VALUE",
            "ZR_SEMIR_OPCODE_CALL_TYPED",
            "ZR_SEMIR_OPCODE_RETURN_TYPED",
            "zr_aot_value_copy",
            "zr_aot_value_expr_inline_copy",
            "memmove((TZrByte *)frame.slotBase +",
            "zr_aot_value_exec_inline_copy",
            "zr_aot_value_exec_inline_field_copy",
            "const SZrTypeLayout *zr_aot_copy_layout =",
            "ZrCore_MetadataRuntime_ResolveFunctionTypeLayout(frame.function",
            "ZrCore_TypeLayout_CanRawCopy(zr_aot_copy_layout)",
            "ZrCore_TypeLayout_CopyInlineWithRegistry(state,",
            "backend_aot_write_c_value_semir_field_addr(file, state, functionIr, frameLayout, instruction);",
            "backend_aot_write_c_value_semir_load(file, state, functionIr, frameLayout, instruction);",
            "backend_aot_write_c_value_semir_store(file, state, functionIr, frameLayout, instruction);",
            "backend_aot_try_write_c_value_semir_field_load_exec(",
            "backend_aot_try_write_c_value_semir_field_store_exec(",
            "case ZR_SEMIR_OPCODE_COPY_VALUE",
            "case ZR_SEMIR_OPCODE_LOAD_VALUE",
            "case ZR_SEMIR_OPCODE_STORE_VALUE",
            "case ZR_SEMIR_OPCODE_CALL_TYPED",
            "case ZR_SEMIR_OPCODE_RETURN_TYPED",
            "backend_aot_write_c_value_semir_call_typed(file, frameLayout, instruction);",
            "backend_aot_write_c_value_semir_return_typed(file, frameLayout, instruction);",
            "backend_aot_try_write_c_value_semir_call_typed_exec(",
            "backend_aot_try_write_c_value_semir_return_typed_exec(",
    };
    static const char *const callHeaderNeedles[] = {
            "backend_aot_write_c_value_semir_call_typed(",
            "backend_aot_write_c_value_semir_return_typed(",
            "backend_aot_try_write_c_value_semir_call_typed_exec(",
            "backend_aot_try_write_c_value_semir_return_typed_exec(",
    };
    static const char *const callSourceNeedles[] = {
            "backend_aot_c_value_call_find_frame_slot_layout(",
            "backend_aot_c_value_call_layout_can_inline_struct(",
            "zr_aot_value_call_typed",
            "zr_aot_value_return_typed",
            "zr_aot_value_exec_call_typed",
            "zr_aot_value_exec_return_typed",
            "ZrLibrary_AotRuntime_CallInlineStruct(state,",
            "zr_aot_fn_%u",
            "PostCall routes the callee inline source through ZrCore_Function_TryCopyInlineFrameReturnValue(state, ...).",
            "ZrLibrary_AotRuntime_ReturnInlineStruct(state,",
            "&zr_aot_skip_drop_slot",
    };
    static const char *const callSourceForbiddenNeedles[] = {
            "SZrCallInfo *zr_aot_call_info;",
            "SZrFunction *zr_aot_metadata_function;",
            "SZrTypeValue *zr_aot_callable_value;",
            "ZrCore_Function_GetCallInfoFrameStorageTop(state, frame.callInfo);",
            "ZrCore_Function_CheckStackAndGc(state, 1u + %u, zr_aot_call_base);",
            "ZrCore_Closure_GetMetadataFunctionFromValue(state, zr_aot_callable_value);",
            "zr_aot_materialize_argument_source_slot",
            "ZrCore_Function_PreCallPreparedResolvedVmFunctionWithArgumentSource(",
            "ZrCore_Function_PostCall(state, zr_aot_call_info, 1);",
    };
    static const char *const fieldHeaderNeedles[] = {
            "backend_aot_write_c_value_semir_field_addr(",
            "backend_aot_write_c_value_semir_load(",
            "backend_aot_write_c_value_semir_store(",
            "backend_aot_try_write_c_value_semir_field_load_exec(",
            "backend_aot_try_write_c_value_semir_field_store_exec(",
    };
    static const char *const fieldSourceNeedles[] = {
            "backend_aot_c_value_field_resolve_layout(",
            "ZrCore_Function_ResolvePrototypeFrameFieldLayout(state",
            "zr_aot_value_field_addr",
            "zr_aot_value_load",
            "zr_aot_value_store",
            "zr_aot_value_expr_field_load",
            "zr_aot_value_expr_field_store",
            "fieldLayout.byteOffset",
            "zr_aot_value_exec_field_load",
            "zr_aot_value_exec_field_store",
            "backend_aot_c_value_field_layout_can_value_slot_exec",
            "backend_aot_c_value_field_layout_can_value_slot_destination_exec",
            "backend_aot_c_value_field_layout_can_value_slot_source_exec",
            "zr_aot_value_exec_field_value_slot_load",
            "zr_aot_value_exec_field_value_slot_store",
            "SZrTypeValue *zr_aot_destination = (SZrTypeValue *)((TZrByte *)frame.slotBase + %u);",
            "SZrTypeValue *zr_aot_dense_destination = ZrCore_Stack_GetValue(frame.slotBase + %u);",
            "const SZrTypeValue *zr_aot_dense_source = ZrCore_Stack_GetValue(frame.slotBase + %u);",
            "const SZrTypeValue *zr_aot_source = (const SZrTypeValue *)((const TZrByte *)frame.slotBase + %u);",
            "ZrCore_Value_Copy(state, zr_aot_destination, (const SZrTypeValue *)zr_aot_field);",
            "ZrCore_Value_Copy(state, zr_aot_dense_destination, (const SZrTypeValue *)zr_aot_field);",
            "ZrCore_Value_Copy(state, zr_aot_dense_destination, zr_aot_destination);",
            "if (!ZR_VALUE_IS_TYPE_NULL(zr_aot_dense_source->type))",
            "ZrCore_Value_Copy(state, (SZrTypeValue *)zr_aot_field, zr_aot_source);",
            "backend_aot_c_value_field_layout_can_inline_struct_exec",
            "zr_aot_value_exec_field_inline_struct_load",
            "zr_aot_value_exec_field_inline_struct_store",
            "const SZrTypeLayout *zr_aot_field_layout =",
            "ZrCore_MetadataRuntime_ResolveFunctionTypeLayout(frame.function, %u);",
            "ZrCore_TypeLayout_CanRawCopy(zr_aot_field_layout)",
            "zr_aot_value_exec_field_inline_struct_copy",
            "ZrCore_TypeLayout_CopyInlineWithRegistry(state,",
            "memmove((TZrByte *)frame.slotBase + %u, (const TZrByte *)frame.slotBase + %u + %u, %u);",
            "memmove((TZrByte *)frame.slotBase + %u + %u, (const TZrByte *)frame.slotBase + %u, %u);",
            "zr_aot_value_unsupported_field_load",
            "zr_aot_value_unsupported_field_store",
            "unsupported AOT value SemIR field load",
            "unsupported AOT value SemIR field store",
            "fieldLayout.isPrimitivePod",
            "fieldLayout.isValueSlot",
            "fieldLayout.typeLayoutId",
            "const TZrByte *zr_aot_field = (const TZrByte *)frame.slotBase + %u + %u;",
            "SZrTypeValue *zr_aot_destination = (SZrTypeValue *)((TZrByte *)frame.slotBase + %u);",
            "memcpy(&zr_aot_field_value, zr_aot_field, sizeof(zr_aot_field_value));",
            "ZR_VALUE_FAST_SET(zr_aot_destination,",
            "TZrByte *zr_aot_field = (TZrByte *)frame.slotBase + %u + %u;",
            "const SZrTypeValue *zr_aot_source = (const SZrTypeValue *)((const TZrByte *)frame.slotBase + %u);",
            "memcpy(zr_aot_field, &zr_aot_stored_value, sizeof(zr_aot_stored_value));",
    };
    static const char *const valueSourceForbiddenNeedles[] = {
            "ZrAotGeneratedDirectCall zr_aot_direct_call;",
            "ZrLibrary_AotRuntime_PrepareStaticDirectCall(state,",
            "ZrLibrary_AotRuntime_FinishDirectCall(state, &frame, &zr_aot_direct_call, 1)",
            "(unsigned)frameLayout->frameByteSize",
            "ZrCore_Function_ResolvePrototypeFrameTypeLayout(frame.function",
    };
    static const char *const fieldSourceForbiddenNeedles[] = {
            "ZrCore_Function_ResolvePrototypeFrameTypeLayout(frame.function",
    };
    static const char *const functionBodyNeedles[] = {
            "#include \"backend_aot/backend_aot_c_value_semir.h\"",
            "backend_aot_write_c_value_semir_for_function(",
            "backend_aot_write_c_value_semir_for_function(file, state, module",
            "&functionIr->frameLayout",
            "backend_aot_try_write_c_value_semir_for_exec_instruction(",
            "backend_aot_write_c_direct_stack_copy(file,",
            "instructionIndex,",
            "(TZrBool)(destinationIsNextCallCallable ||",
            "destinationIsNextOwnershipSource));",
            "case ZR_INSTRUCTION_ENUM(GET_MEMBER_SLOT):",
            "case ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT):",
            "case ZR_INSTRUCTION_ENUM(FUNCTION_CALL):",
            "case ZR_INSTRUCTION_ENUM(KNOWN_VM_CALL):",
            "case ZR_INSTRUCTION_ENUM(SUPER_FUNCTION_CALL_NO_ARGS):",
            "case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_CALL_NO_ARGS):",
            "case ZR_INSTRUCTION_ENUM(FUNCTION_RETURN):",
    };
    char *valueLoweringHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_value_semir.h");
    char *valueLoweringSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_value_semir.c");
    char *callLoweringHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_value_semir_calls.h");
    char *callLoweringSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_value_semir_calls.c");
    char *fieldLoweringHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_value_semir_fields.h");
    char *fieldLoweringSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_value_semir_fields.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");

    TEST_ASSERT_NOT_NULL(valueLoweringHeaderText);
    TEST_ASSERT_NOT_NULL(valueLoweringSourceText);
    TEST_ASSERT_NOT_NULL(callLoweringHeaderText);
    TEST_ASSERT_NOT_NULL(callLoweringSourceText);
    TEST_ASSERT_NOT_NULL(fieldLoweringHeaderText);
    TEST_ASSERT_NOT_NULL(fieldLoweringSourceText);
    TEST_ASSERT_NOT_NULL(functionBodyText);

    assert_text_contains_all(valueLoweringHeaderText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(valueLoweringSourceText, sourceNeedles, ARRAY_COUNT(sourceNeedles));
    assert_text_contains_all(callLoweringHeaderText, callHeaderNeedles, ARRAY_COUNT(callHeaderNeedles));
    assert_text_contains_all(callLoweringSourceText, callSourceNeedles, ARRAY_COUNT(callSourceNeedles));
    assert_text_contains_none(callLoweringSourceText,
                              callSourceForbiddenNeedles,
                              ARRAY_COUNT(callSourceForbiddenNeedles));
    assert_text_contains_all(fieldLoweringHeaderText, fieldHeaderNeedles, ARRAY_COUNT(fieldHeaderNeedles));
    assert_text_contains_all(fieldLoweringSourceText, fieldSourceNeedles, ARRAY_COUNT(fieldSourceNeedles));
    assert_text_contains_none(valueLoweringSourceText,
                              valueSourceForbiddenNeedles,
                              ARRAY_COUNT(valueSourceForbiddenNeedles));
    assert_text_contains_none(fieldLoweringSourceText,
                              fieldSourceForbiddenNeedles,
                              ARRAY_COUNT(fieldSourceForbiddenNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));

    free(valueLoweringHeaderText);
    free(valueLoweringSourceText);
    free(callLoweringHeaderText);
    free(callLoweringSourceText);
    free(fieldLoweringHeaderText);
    free(fieldLoweringSourceText);
    free(functionBodyText);
}

/* 检查原始常量直写与对象常量边界的分流。 */
static void test_aot_c_source_lowers_primitive_constants_to_direct_value_writes(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_primitive_constant",
            "const SZrAotExecIrFunction *functionIr",
            "backend_aot_write_c_direct_set_constant",
    };
    static const char *const valueSourceNeedles[] = {
            "#include \"backend_aot/backend_aot_c_scalar_locals.h\"",
            "zr_aot_value_exec_primitive_constant",
            "backend_aot_c_write_direct_null_value",
            "backend_aot_c_write_direct_plain_value_replace_guard",
            "backend_aot_c_scalar_locals_has_bool_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_u64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_f64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_bool_constant_can_skip_value_slot(",
            "zr_aot_scalar_constant_bool_local",
            "zr_aot_b%u = %s;",
            "zr_aot_s%u = %s;",
            "zr_aot_u%u = %s;",
            "zr_aot_f%u = %s;",
            "backend_aot_write_c_direct_reset_stack_null(FILE *file, TZrUInt32 destinationSlot)",
            "backend_aot_write_c_direct_reset_stack_null2(FILE *file, TZrUInt32 firstSlot, TZrUInt32 secondSlot)",
            "zr_aot_value_exec_reset_stack_null",
            "zr_aot_value_exec_reset_stack_null2",
            "ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_ResetStackNull(state, &frame, %u));",
            "ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_ResetStackNull2(state, &frame, %u, %u));",
            "ZrCore_Ownership_ReleaseValue(state, zr_aot_destination);",
            "backend_aot_c_write_direct_plain_value_scalar_assign",
            "zr_aot_destination->ownershipWeakRef = ZR_NULL;",
            "nativeBool",
            "nativeInt64",
            "nativeUInt64",
            "nativeDouble",
            "zr_aot_value_exec_set_constant",
            "*zr_aot_constant = *zr_aot_source;",
            "zr_aot_value_exec_copy_stack",
            "backend_aot_write_c_direct_stack_copy_scalar_local_sync(\n"
            "        FILE *file,\n"
            "        const SZrAotExecIrFunction *functionIr,\n"
            "        TZrUInt32 destinationSlot,\n"
            "        TZrUInt32 sourceSlot,\n"
            "        TZrUInt32 execInstructionIndex)",
            "backend_aot_c_scalar_stack_copy_source_reaching_runtime_scalar_kind_mask_before(",
            "sourceKindMask & ZR_AOT_RUNTIME_SCALAR_KIND_BOOL",
            "sourceKindMask & ZR_AOT_RUNTIME_SCALAR_KIND_I64",
            "sourceKindMask & ZR_AOT_RUNTIME_SCALAR_KIND_U64",
            "sourceKindMask & ZR_AOT_RUNTIME_SCALAR_KIND_F64",
            "TZrBool skipScalarLocalSync)",
            "if (!skipScalarLocalSync) {",
            ("backend_aot_write_c_direct_stack_copy_scalar_local_sync(\n"
             "                file, functionIr, destinationSlot, sourceSlot, execInstructionIndex);"),
            "zr_aot_direct_stack_copy_sync_bool_local_boundary",
            "ZrLibrary_AotRuntime_SyncBoolLocal(state, &frame, %u, &zr_aot_b%u)",
            "zr_aot_direct_stack_copy_sync_i64_local_boundary",
            "ZrLibrary_AotRuntime_SyncSignedIntLocal(state, &frame, %u, &zr_aot_s%u)",
            "zr_aot_direct_stack_copy_sync_u64_local_boundary",
            "ZrLibrary_AotRuntime_SyncUnsignedIntLocal(state, &frame, %u, &zr_aot_u%u)",
            "zr_aot_direct_stack_copy_sync_f64_local_boundary",
            "ZrLibrary_AotRuntime_SyncFloatLocal(state, &frame, %u, &zr_aot_f%u)",
            "backend_aot_write_c_gc_safepoint(file, \"        \", \"zr_aot_gc_safepoint_reference_local\");",
    };
    static const char *const functionBodyNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(GET_CONSTANT):",
            "backend_aot_write_c_direct_primitive_constant(",
            "file, functionIr, destinationSlot",
            "case ZR_INSTRUCTION_ENUM(SET_CONSTANT):",
            "backend_aot_write_c_direct_set_constant(file, destinationSlot, (TZrUInt32)operandA2);",
            "case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL):",
            "backend_aot_write_c_direct_reset_stack_null(file, destinationSlot);",
            "case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL2):",
            "backend_aot_write_c_direct_reset_stack_null2(file, destinationSlot, operandA1);",
    };
    static const char *const runtimeHeaderNeedles[] = {
            "ZrLibrary_AotRuntime_CopyStack(struct SZrState *state,",
            "ZrLibrary_AotRuntime_SyncSignedIntLocal(struct SZrState *state,",
            "ZrLibrary_AotRuntime_SyncUnsignedIntLocal(struct SZrState *state,",
            "ZrLibrary_AotRuntime_SyncFloatLocal(struct SZrState *state,",
            "ZrLibrary_AotRuntime_SyncBoolLocal(struct SZrState *state,",
            "ZrLibrary_AotRuntime_ResetStackNull(struct SZrState *state,",
            "ZrLibrary_AotRuntime_ResetStackNull2(struct SZrState *state,",
    };
    static const char *const runtimeSourceNeedles[] = {
            "#include \"zr_vm_core/metadata_runtime.h\"",
            "TZrBool ZrLibrary_AotRuntime_CopyStack(SZrState *state,",
            "COPY_STACK: invalid stack slot",
            "ZrCore_MetadataRuntime_ResolveFunctionTypeLayout(frame->function,",
            "ZrCore_Function_CopyFrameSlotInline(",
            "ZrCore_Function_CopyObjectValueToFrameSlotInline(",
            "ZrCore_Value_AssignMaterializedStackValue(",
            "TZrBool ZrLibrary_AotRuntime_ResetStackNull(SZrState *state,",
            "TZrBool ZrLibrary_AotRuntime_ResetStackNull2(SZrState *state,",
            "RESET_STACK_NULL: invalid destination slot",
            "RESET_STACK_NULL2: invalid stack slot",
    };
    static const char *const runtimeSyncSourceNeedles[] = {
            "TZrBool ZrLibrary_AotRuntime_SyncSignedIntLocal(SZrState *state,",
            "TZrBool ZrLibrary_AotRuntime_SyncUnsignedIntLocal(SZrState *state,",
            "TZrBool ZrLibrary_AotRuntime_SyncFloatLocal(SZrState *state,",
            "TZrBool ZrLibrary_AotRuntime_SyncBoolLocal(SZrState *state,",
            "ZR_VALUE_IS_TYPE_SIGNED_INT(sourceValue->type)",
            "ZR_VALUE_IS_TYPE_UNSIGNED_INT(sourceValue->type)",
            "ZR_VALUE_IS_TYPE_FLOAT(sourceValue->type)",
            "ZR_VALUE_IS_TYPE_BOOL(sourceValue->type)",
    };
    static const char *const forbiddenRuntimeSourceNeedles[] = {
            "ZrCore_Function_ResolvePrototypeFrameTypeLayout(frame->function",
    };
    static const char *const forbiddenValueSourceNeedles[] = {
            "ZrCore_Value_Copy(state, zr_aot_destination, &zr_aot_constant)",
            "zr_aot_source_place",
            "/* zr_aot_value_exec_reset_stack_null */\n"
            "        SZrTypeValue *zr_aot_destination = ZR_NULL;",
            "/* zr_aot_value_exec_reset_stack_null2 */\n"
            "        SZrTypeValue *zr_aot_first = ZR_NULL;",
            "ZrCore_Value_ResetAsNull(zr_aot_first);",
            "ZrCore_Value_ResetAsNull(zr_aot_second);",
            "/* zr_aot_direct_stack_copy */",
            "const SZrFunctionFrameSlotLayout *zr_aot_source_layout =",
            "zr_aot_source_layout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT",
            "ZR_AOT_C_GUARD(ZrCore_Function_CopyFrameSlotInline(",
            "ZR_AOT_C_GUARD(ZrCore_Function_CopyObjectValueToFrameSlotInline(",
            "ZrCore_Value_AssignMaterializedStackValue(\n"
            "                    state, zr_aot_dense_destination",
            "zr_aot_dense_destination->type",
            "zr_aot_direct_stack_copy_sync_destination",
            "ZR_VALUE_IS_TYPE_BOOL(zr_aot_direct_stack_copy_sync_destination->type)",
            "ZR_VALUE_IS_TYPE_SIGNED_INT(zr_aot_direct_stack_copy_sync_destination->type)",
            "ZR_VALUE_IS_TYPE_UNSIGNED_INT(zr_aot_direct_stack_copy_sync_destination->type)",
            "ZR_VALUE_IS_TYPE_FLOAT(zr_aot_direct_stack_copy_sync_destination->type)",
    };
    static const char *const forbiddenFunctionBodyNeedles[] = {
            "ZrLibrary_AotRuntime_SetConstant(state, &frame",
    };
    char *emitterHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *valueLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_values.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");
    char *runtimeHeaderText = read_repo_text_file_owned("zr_vm_library/include/zr_vm_library/aot_runtime.h");
    char *runtimeSourceText = read_repo_text_file_owned(
            "zr_vm_library/src/zr_vm_library/aot_runtime/aot_runtime_values.c");
    char *runtimeSyncSourceText = read_repo_text_file_owned(
            "zr_vm_library/src/zr_vm_library/aot_runtime/aot_runtime_sync.c");

    TEST_ASSERT_NOT_NULL(emitterHeaderText);
    TEST_ASSERT_NOT_NULL(valueLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);
    TEST_ASSERT_NOT_NULL(runtimeHeaderText);
    TEST_ASSERT_NOT_NULL(runtimeSourceText);
    TEST_ASSERT_NOT_NULL(runtimeSyncSourceText);

    assert_text_contains_all(emitterHeaderText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(valueLoweringText, valueSourceNeedles, ARRAY_COUNT(valueSourceNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_all(runtimeHeaderText, runtimeHeaderNeedles, ARRAY_COUNT(runtimeHeaderNeedles));
    assert_text_contains_all(runtimeSourceText, runtimeSourceNeedles, ARRAY_COUNT(runtimeSourceNeedles));
    assert_text_contains_all(runtimeSyncSourceText, runtimeSyncSourceNeedles, ARRAY_COUNT(runtimeSyncSourceNeedles));
    assert_text_contains_none(runtimeSourceText, forbiddenRuntimeSourceNeedles, ARRAY_COUNT(forbiddenRuntimeSourceNeedles));
    assert_text_contains_none(valueLoweringText, forbiddenValueSourceNeedles, ARRAY_COUNT(forbiddenValueSourceNeedles));
    assert_text_contains_none(functionBodyText, forbiddenFunctionBodyNeedles, ARRAY_COUNT(forbiddenFunctionBodyNeedles));

    free(emitterHeaderText);
    free(valueLoweringText);
    free(functionBodyText);
    free(runtimeHeaderText);
    free(runtimeSourceText);
    free(runtimeSyncSourceText);
}

/* 约束旧 int 算术指令仍走直接 C 表达式的源码路径。 */
static void test_aot_c_source_lowers_legacy_int_arithmetic_to_direct_c_expressions(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_add_int",
            "backend_aot_write_c_direct_add_int_const",
            "backend_aot_write_c_direct_sub_int",
            "backend_aot_write_c_direct_sub_int_const",
    };
    static const char *const legacyIntLoweringNeedles[] = {
            "void backend_aot_write_c_direct_add_int(FILE *file,",
            "zr_aot_arith_exec_int",
            "zr_aot_arith_exec_int_const",
            "backend_aot_c_format_integer_like_literal",
            "ZrCore_Integer_Add(state, zr_aot_left_int, zr_aot_right_int)",
            "ZrCore_Integer_Add(state, zr_aot_left_int, zr_aot_right_literal)",
            "ZrCore_Integer_Subtract(state, zr_aot_left_int, zr_aot_right_int)",
            "ZrCore_Integer_Subtract(state, zr_aot_left_int, zr_aot_right_literal)",
            "unsupported AOT ADD_INT_CONST constant",
            "unsupported AOT SUB_INT_CONST constant",
            "ZR_AOT_C_FAIL();",
    };
    static const char *const functionBodyNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(ADD_INT):",
            "backend_aot_write_c_direct_add_int(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_add_int_const(file, entry->function, destinationSlot, operandA1, operandB1);",
            "case ZR_INSTRUCTION_ENUM(SUB_INT):",
            "backend_aot_write_c_direct_sub_int(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_sub_int_const(file, entry->function, destinationSlot, operandA1, operandB1);",
    };
    static const char *const forbiddenLegacyIntLoweringNeedles[] = {
            "ZrLibrary_AotRuntime_AddIntConst(state, &frame",
            "ZrLibrary_AotRuntime_SubInt(state, &frame",
            "ZrLibrary_AotRuntime_SubIntConst(state, &frame",
            "zr_aot_left_int + zr_aot_right_int",
            "zr_aot_left_int + zr_aot_right_literal",
            "zr_aot_left_int - zr_aot_right_int",
            "zr_aot_left_int - zr_aot_right_literal",
    };
    char *emitterHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *legacyIntLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_legacy_int_arithmetic.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");

    TEST_ASSERT_NOT_NULL(emitterHeaderText);
    TEST_ASSERT_NOT_NULL(legacyIntLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);

    assert_text_contains_all(emitterHeaderText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(legacyIntLoweringText, legacyIntLoweringNeedles, ARRAY_COUNT(legacyIntLoweringNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_none(legacyIntLoweringText,
                              forbiddenLegacyIntLoweringNeedles,
                              ARRAY_COUNT(forbiddenLegacyIntLoweringNeedles));

    free(emitterHeaderText);
    free(legacyIntLoweringText);
    free(functionBodyText);
}

/* 核对泛型数值运算经运行时边界处理，而非误用 typed 快路径。 */
static void test_aot_c_source_lowers_generic_numeric_arithmetic_to_boundary_helpers(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_add",
            "backend_aot_write_c_direct_sub",
            "backend_aot_write_c_direct_mul",
            "backend_aot_write_c_direct_div",
            "backend_aot_write_c_direct_mod",
            "backend_aot_write_c_direct_neg",
    };
    static const char *const genericNumericNeedles[] = {
            "void backend_aot_write_c_direct_add(FILE *file,",
            "const SZrAotExecIrFunction *functionIr,",
            "zr_aot_arith_exec_generic_numeric_binary_boundary",
            "zr_aot_arith_exec_generic_numeric_unary_boundary",
            "ZrLibrary_AotRuntime_GenericNumericAdd",
            "ZrLibrary_AotRuntime_GenericNumericSub",
            "ZrLibrary_AotRuntime_GenericNumericMul",
            "ZrLibrary_AotRuntime_GenericNumericDiv",
            "ZrLibrary_AotRuntime_GenericNumericMod",
            "ZrLibrary_AotRuntime_GenericNumericNeg",
            "ZR_AOT_C_GUARD(%s(state, &frame, %u, %u, %u));",
            "ZR_AOT_C_GUARD(%s(state, &frame, %u, %u));",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_u64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_f64_slot(functionIr, destinationSlot)",
            "backend_aot_c_write_generic_numeric_i64_binary_scalar_local(",
            "backend_aot_c_write_generic_numeric_u64_binary_scalar_local(",
            "backend_aot_c_write_generic_numeric_mixed_i64_u64_binary_scalar_local(",
            "backend_aot_c_write_generic_numeric_mixed_i64_u64_div_scalar_local(",
            "backend_aot_c_write_generic_numeric_mixed_i64_u64_mod_scalar_local(",
            "backend_aot_c_write_generic_numeric_mixed_f64_binary_scalar_local(",
            "backend_aot_c_write_generic_numeric_mixed_f64_div_scalar_local(",
            "backend_aot_c_write_generic_numeric_mixed_f64_mod_scalar_local(",
            "backend_aot_c_generic_numeric_scalar_kinds_form_mixed_i64_u64(",
            "backend_aot_c_generic_numeric_i64_expression_prefix(",
            "zr_aot_generic_numeric_i64_add_scalar_local",
            "zr_aot_generic_numeric_i64_sub_scalar_local",
            "zr_aot_generic_numeric_i64_mul_scalar_local",
            "zr_aot_generic_numeric_u64_add_scalar_local",
            "zr_aot_generic_numeric_u64_sub_scalar_local",
            "zr_aot_generic_numeric_u64_mul_scalar_local",
            "backend_aot_c_write_generic_numeric_u64_div_scalar_local(",
            "zr_aot_generic_numeric_u64_div_scalar_local",
            "backend_aot_c_write_generic_numeric_u64_mod_scalar_local(",
            "zr_aot_generic_numeric_u64_mod_scalar_local",
            "zr_aot_s%u = %s(state, zr_aot_s%u, zr_aot_s%u);",
            "zr_aot_u%u = zr_aot_u%u %s zr_aot_u%u;",
            "backend_aot_c_write_generic_numeric_i64_div_scalar_local(",
            "zr_aot_generic_numeric_i64_div_scalar_local",
            "backend_aot_c_write_generic_numeric_i64_mod_scalar_local(",
            "zr_aot_generic_numeric_i64_mod_scalar_local",
            "if (zr_aot_s%u == (TZrInt64)0)",
            "if (zr_aot_u%u == (TZrUInt64)0u)",
            "zr_aot_s%u = zr_aot_s%u / zr_aot_s%u;",
            "zr_aot_s%u = zr_aot_s%u %% zr_aot_s%u;",
            "zr_aot_u%u = zr_aot_u%u / zr_aot_u%u;",
            "zr_aot_u%u = zr_aot_u%u %% zr_aot_u%u;",
            "backend_aot_c_write_generic_numeric_i64_neg_scalar_local(",
            "zr_aot_generic_numeric_i64_neg_scalar_local",
            "zr_aot_s%u = ZrCore_Integer_Negate(state, zr_aot_s%u);",
            "backend_aot_c_write_generic_numeric_u64_neg_to_i64_scalar_local(",
            "zr_aot_generic_numeric_u64_neg_to_i64_scalar_local",
            "zr_aot_s%u = ZrCore_Integer_NegateUnsigned(state, zr_aot_u%u);",
            "zr_aot_generic_numeric_mixed_i64_u64_add_scalar_local",
            "zr_aot_generic_numeric_mixed_i64_u64_sub_scalar_local",
            "zr_aot_generic_numeric_mixed_i64_u64_mul_scalar_local",
            "zr_aot_generic_numeric_mixed_i64_u64_div_scalar_local",
            "zr_aot_generic_numeric_mixed_i64_u64_mod_scalar_local",
            "zr_aot_s%u = %s%u %s %s%u;",
            "(TZrInt64)zr_aot_u",
            "zr_aot_generic_numeric_mixed_f64_add_scalar_local",
            "zr_aot_generic_numeric_mixed_f64_sub_scalar_local",
            "zr_aot_generic_numeric_mixed_f64_mul_scalar_local",
            "zr_aot_generic_numeric_mixed_f64_div_scalar_local",
            "zr_aot_generic_numeric_mixed_f64_mod_scalar_local",
            "zr_aot_f%u = %s%u %s %s%u;",
            "if (%s%u == (TZrFloat64)0.0)",
            "zr_aot_f%u = %s%u / %s%u;",
            "zr_aot_f%u = fmod(%s%u, %s%u);",
            "backend_aot_c_write_generic_numeric_f64_neg_scalar_local(",
            "zr_aot_generic_numeric_f64_neg_scalar_local",
            "zr_aot_f%u = -zr_aot_f%u;",
            "zr_aot_generic_numeric_sync_i64_local_boundary",
            "ZrLibrary_AotRuntime_SyncSignedIntLocal(state, &frame, %u, &zr_aot_s%u)",
            "zr_aot_generic_numeric_sync_u64_local_boundary",
            "ZrLibrary_AotRuntime_SyncUnsignedIntLocal(state, &frame, %u, &zr_aot_u%u)",
            "zr_aot_generic_numeric_sync_f64_local_boundary",
            "ZrLibrary_AotRuntime_SyncFloatLocal(state, &frame, %u, &zr_aot_f%u)",
            "operatorToken[0] == '+' ? \"ZrCore_Integer_Add\" :",
            "operatorToken[0] == '-' ? \"ZrCore_Integer_Subtract\" : \"ZrCore_Integer_Multiply\"",
            "zr_aot_s%u = %s(state, %s%u, %s%u);",
    };
    static const char *const runtimeHeaderNeedles[] = {
            "ZrLibrary_AotRuntime_GenericNumericAdd(struct SZrState *state,",
            "ZrLibrary_AotRuntime_GenericNumericSub(struct SZrState *state,",
            "ZrLibrary_AotRuntime_GenericNumericMul(struct SZrState *state,",
            "ZrLibrary_AotRuntime_GenericNumericDiv(struct SZrState *state,",
            "ZrLibrary_AotRuntime_GenericNumericMod(struct SZrState *state,",
            "ZrLibrary_AotRuntime_GenericNumericNeg(struct SZrState *state,",
    };
    static const char *const runtimeValuesNeedles[] = {
            "aot_runtime_generic_numeric_values(SZrState *state,",
            "aot_runtime_generic_numeric_extract_float64(",
            "aot_runtime_generic_numeric_extract_int64(",
            "aot_runtime_generic_numeric_binary(",
            "ZrLibrary_AotRuntime_GenericNumericAdd(SZrState *state,",
            "ZrLibrary_AotRuntime_GenericNumericSub(SZrState *state,",
            "ZrLibrary_AotRuntime_GenericNumericMul(SZrState *state,",
            "ZrLibrary_AotRuntime_GenericNumericDiv(SZrState *state,",
            "ZrLibrary_AotRuntime_GenericNumericMod(SZrState *state,",
            "ZrLibrary_AotRuntime_GenericNumericNeg(SZrState *state,",
            "unsupported AOT generic numeric arithmetic",
            "ZR_AOT_ARITHMETIC_DIVIDE_ZERO",
            "ZR_AOT_ARITHMETIC_MODULO_ZERO",
            "fmod(leftFloat, rightFloat)",
            "ZR_VALUE_FAST_SET(destinationValue, nativeDouble",
            "ZR_VALUE_FAST_SET(destinationValue, nativeInt64",
            "ZR_VALUE_FAST_SET(destinationValue, nativeUInt64",
    };
    static const char *const functionBodyNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(ADD):",
            "backend_aot_write_c_direct_add(",
            "file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);",
            "case ZR_INSTRUCTION_ENUM(SUB):",
            "backend_aot_write_c_direct_sub(",
            "file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);",
            "case ZR_INSTRUCTION_ENUM(MUL):",
            "backend_aot_write_c_direct_mul(",
            "file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);",
            "case ZR_INSTRUCTION_ENUM(DIV):",
            "backend_aot_write_c_direct_div(",
            "file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);",
            "case ZR_INSTRUCTION_ENUM(MOD):",
            "backend_aot_write_c_direct_mod(",
            "file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);",
            "case ZR_INSTRUCTION_ENUM(NEG):",
            "backend_aot_write_c_direct_neg(file, functionIr, destinationSlot, operandA1, instructionIndex);",
    };
    static const char *const forbiddenGenericNumericNeedles[] = {
            "backend_aot_c_write_generic_numeric_unsupported",
            "backend_aot_c_write_generic_numeric_zero_guard",
            "backend_aot_c_write_generic_numeric_float_binary",
            "backend_aot_c_write_generic_numeric_int_binary",
            "backend_aot_c_write_generic_numeric_uint_binary",
            "backend_aot_c_write_generic_numeric_extract_float64",
            "backend_aot_c_write_generic_numeric_extract_int64",
            "SZrTypeValue *zr_aot_destination = ZrCore_Stack_GetValue(frame.slotBase + %u);",
            "const SZrTypeValue *zr_aot_left = ZrCore_Stack_GetValue(frame.slotBase + %u);",
            "ZR_VALUE_IS_TYPE_NUMBER(zr_aot_left->type)",
            "zr_aot_left_float + zr_aot_right_float",
            "ZrCore_Integer_Add(state, zr_aot_left_int, zr_aot_right_int)",
            "zr_aot_left_uint + zr_aot_right_uint",
            "-zr_aot_source->value.nativeObject.nativeInt64",
            "zr_aot_s%u = zr_aot_s%u %s zr_aot_s%u;",
            "zr_aot_s%u = -zr_aot_s%u;",
            "zr_aot_s%u = -(TZrInt64)zr_aot_u%u;",
    };
    char *emitterHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *genericNumericLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_generic_numeric_arithmetic.c");
    char *runtimeHeaderText = read_repo_text_file_owned("zr_vm_library/include/zr_vm_library/aot_runtime.h");
    char *runtimeValuesText = read_repo_text_file_owned(
            "zr_vm_library/src/zr_vm_library/aot_runtime/aot_runtime_values.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");

    TEST_ASSERT_NOT_NULL(emitterHeaderText);
    TEST_ASSERT_NOT_NULL(genericNumericLoweringText);
    TEST_ASSERT_NOT_NULL(runtimeHeaderText);
    TEST_ASSERT_NOT_NULL(runtimeValuesText);
    TEST_ASSERT_NOT_NULL(functionBodyText);

    assert_text_contains_all(emitterHeaderText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(genericNumericLoweringText,
                             genericNumericNeedles,
                             ARRAY_COUNT(genericNumericNeedles));
    assert_text_contains_all(runtimeHeaderText, runtimeHeaderNeedles, ARRAY_COUNT(runtimeHeaderNeedles));
    assert_text_contains_all(runtimeValuesText, runtimeValuesNeedles, ARRAY_COUNT(runtimeValuesNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_none(genericNumericLoweringText,
                              forbiddenGenericNumericNeedles,
                              ARRAY_COUNT(forbiddenGenericNumericNeedles));

    free(emitterHeaderText);
    free(genericNumericLoweringText);
    free(runtimeHeaderText);
    free(runtimeValuesText);
    free(functionBodyText);
}

/* 核对泛型原始类型转换调用边界 helper 的源码合同。 */
static void test_aot_c_source_lowers_generic_primitive_conversions_to_boundary_helpers(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_to_bool",
            "backend_aot_write_c_direct_to_int",
            "backend_aot_write_c_direct_to_uint",
            "backend_aot_write_c_direct_to_float",
            "const SZrAotExecIrFunction *functionIr",
    };
    static const char *const genericConversionNeedles[] = {
            "void backend_aot_write_c_direct_to_bool(FILE *file,",
            "#include \"backend_aot/backend_aot_c_scalar_locals.h\"",
            "backend_aot_write_c_scalar_to_bool(",
            "backend_aot_c_scalar_locals_bool_result_can_skip_value_slot(",
            "backend_aot_c_scalar_locals_i64_written_before(functionIr, sourceSlot, execInstructionIndex)",
            "backend_aot_c_scalar_locals_u64_written_before(functionIr, sourceSlot, execInstructionIndex)",
            "backend_aot_c_scalar_locals_f64_written_before(functionIr, sourceSlot, execInstructionIndex)",
            "backend_aot_c_scalar_locals_bool_written_before(functionIr, sourceSlot, execInstructionIndex)",
            "zr_aot_scalar_exec_to_bool",
            "zr_aot_convert_generic_to_bool",
            "zr_aot_convert_generic_to_int",
            "zr_aot_convert_generic_to_uint",
            "zr_aot_convert_generic_to_float",
            "ZrLibrary_AotRuntime_ConvertGenericToBool(state, &frame, %u, %u)",
            "ZrLibrary_AotRuntime_ConvertGenericToInt(state, &frame, %u, %u)",
            "ZrLibrary_AotRuntime_ConvertGenericToUInt(state, &frame, %u, %u)",
            "ZrLibrary_AotRuntime_ConvertGenericToFloat(state, &frame, %u, %u)",
            "backend_aot_c_scalar_locals_has_bool_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_u64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_f64_slot(functionIr, destinationSlot)",
            "zr_aot_convert_generic_sync_bool_local_boundary",
            "ZrLibrary_AotRuntime_SyncBoolLocal(state, &frame, %u, &zr_aot_b%u)",
            "zr_aot_convert_generic_sync_i64_local_boundary",
            "ZrLibrary_AotRuntime_SyncSignedIntLocal(state, &frame, %u, &zr_aot_s%u)",
            "zr_aot_convert_generic_sync_u64_local_boundary",
            "ZrLibrary_AotRuntime_SyncUnsignedIntLocal(state, &frame, %u, &zr_aot_u%u)",
            "zr_aot_convert_generic_sync_f64_local_boundary",
            "ZrLibrary_AotRuntime_SyncFloatLocal(state, &frame, %u, &zr_aot_f%u)",
    };
    static const char *const functionBodyNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(TO_BOOL):",
            "backend_aot_write_c_direct_to_bool(file, functionIr, destinationSlot, operandA1, instructionIndex);",
            "case ZR_INSTRUCTION_ENUM(TO_INT):",
            "backend_aot_write_c_direct_to_int(file, functionIr, destinationSlot, operandA1);",
            "case ZR_INSTRUCTION_ENUM(TO_UINT):",
            "backend_aot_write_c_direct_to_uint(file, functionIr, destinationSlot, operandA1);",
            "case ZR_INSTRUCTION_ENUM(TO_FLOAT):",
            "backend_aot_write_c_direct_to_float(file, functionIr, destinationSlot, operandA1);",
    };
    static const char *const runtimeHeaderNeedles[] = {
            "ZrLibrary_AotRuntime_ConvertGenericToBool(struct SZrState *state,",
            "ZrLibrary_AotRuntime_ConvertGenericToInt(struct SZrState *state,",
            "ZrLibrary_AotRuntime_ConvertGenericToUInt(struct SZrState *state,",
            "ZrLibrary_AotRuntime_ConvertGenericToFloat(struct SZrState *state,",
    };
    static const char *const runtimeValuesNeedles[] = {
            "aot_runtime_generic_conversion_values(SZrState *state,",
            "TZrBool ZrLibrary_AotRuntime_ConvertGenericToBool(SZrState *state,",
            "TZrBool ZrLibrary_AotRuntime_ConvertGenericToInt(SZrState *state,",
            "TZrBool ZrLibrary_AotRuntime_ConvertGenericToUInt(SZrState *state,",
            "TZrBool ZrLibrary_AotRuntime_ConvertGenericToFloat(SZrState *state,",
            "unsupported AOT generic primitive conversion",
    };
    static const char *const scalarLocalsNeedles[] = {
            "backend_aot_c_scalar_locals_kind_from_conversion_opcode(",
            "case ZR_INSTRUCTION_OP_TO_BOOL:",
            "return ZR_AOT_SCALAR_LOCAL_KIND_BOOL;",
    };
    static const char *const forbiddenGenericConversionNeedles[] = {
            "backend_aot_c_write_generic_conversion_unsupported",
            "unsupported AOT generic primitive conversion",
            "SZrTypeValue *zr_aot_destination = ZrCore_Stack_GetValue(frame.slotBase + %u);",
            "const SZrTypeValue *zr_aot_source = ZrCore_Stack_GetValue(frame.slotBase + %u);",
            "ZR_VALUE_IS_TYPE_NULL(zr_aot_source->type)",
            "ZR_VALUE_IS_TYPE_BOOL(zr_aot_source->type)",
            "ZR_VALUE_IS_TYPE_SIGNED_INT(zr_aot_source->type)",
            "ZR_VALUE_IS_TYPE_UNSIGNED_INT(zr_aot_source->type)",
            "ZR_VALUE_IS_TYPE_FLOAT(zr_aot_source->type)",
            "*zr_aot_destination = *zr_aot_source",
            "ZR_VALUE_FAST_SET(zr_aot_destination",
            "ZrLibrary_AotRuntime_ToBool(state, &frame",
            "ZrLibrary_AotRuntime_ToInt(state, &frame",
            "ZrLibrary_AotRuntime_ToUInt(state, &frame",
            "ZrLibrary_AotRuntime_ToFloat(state, &frame",
            "ZrCore_Value_Copy(state, zr_aot_destination, zr_aot_source)",
    };
    char *emitterHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *genericConversionLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_generic_conversion.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");
    char *scalarLocalsText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_scalar_locals.c");
    char *runtimeHeaderText = read_repo_text_file_owned("zr_vm_library/include/zr_vm_library/aot_runtime.h");
    char *runtimeValuesText =
            read_repo_text_file_owned("zr_vm_library/src/zr_vm_library/aot_runtime/aot_runtime_values.c");

    TEST_ASSERT_NOT_NULL(emitterHeaderText);
    TEST_ASSERT_NOT_NULL(genericConversionLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);
    TEST_ASSERT_NOT_NULL(scalarLocalsText);
    TEST_ASSERT_NOT_NULL(runtimeHeaderText);
    TEST_ASSERT_NOT_NULL(runtimeValuesText);

    assert_text_contains_all(emitterHeaderText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(genericConversionLoweringText,
                             genericConversionNeedles,
                             ARRAY_COUNT(genericConversionNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_all(scalarLocalsText, scalarLocalsNeedles, ARRAY_COUNT(scalarLocalsNeedles));
    assert_text_contains_all(runtimeHeaderText, runtimeHeaderNeedles, ARRAY_COUNT(runtimeHeaderNeedles));
    assert_text_contains_all(runtimeValuesText, runtimeValuesNeedles, ARRAY_COUNT(runtimeValuesNeedles));
    assert_text_contains_none(genericConversionLoweringText,
                              forbiddenGenericConversionNeedles,
                              ARRAY_COUNT(forbiddenGenericConversionNeedles));

    free(emitterHeaderText);
    free(genericConversionLoweringText);
    free(functionBodyText);
    free(scalarLocalsText);
    free(runtimeHeaderText);
    free(runtimeValuesText);
}

/* 检查逻辑布尔同步表达式的括号，防止 C 优先级改变值流。 */
static void test_aot_c_source_parenthesizes_generic_logical_bool_sync_expressions(void) {
    static const char *const genericLogicalNeedles[] = {
            "static void backend_aot_c_write_bool_local_sync(FILE *file,",
            "backend_aot_c_write_string_bool_scalar_local(",
            "backend_aot_c_write_bool_local_sync(",
            "zr_aot_b%u = (TZrBool)((%s) != 0u);",
    };
    static const char *const forbiddenGenericLogicalNeedles[] = {
            "zr_aot_b%u = (TZrBool)(%s != 0u);",
    };
    char *genericLogicalText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_generic_logical.c");

    TEST_ASSERT_NOT_NULL(genericLogicalText);
    assert_text_contains_all(genericLogicalText, genericLogicalNeedles, ARRAY_COUNT(genericLogicalNeedles));
    assert_text_contains_none(genericLogicalText,
                              forbiddenGenericLogicalNeedles,
                              ARRAY_COUNT(forbiddenGenericLogicalNeedles));

    free(genericLogicalText);
}

/* 约束有符号、无符号及浮点 typed 算术发射原生 C 表达式。 */
static void test_aot_c_source_lowers_typed_arithmetic_to_c_expressions(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_add_signed",
            "backend_aot_write_c_direct_add_unsigned",
            "backend_aot_write_c_direct_sub_signed",
            "backend_aot_write_c_direct_sub_unsigned",
            "backend_aot_write_c_direct_mul_signed",
            "backend_aot_write_c_direct_mul_unsigned",
            "backend_aot_write_c_direct_div_signed",
            "backend_aot_write_c_direct_div_unsigned",
            "backend_aot_write_c_direct_add_float",
            "backend_aot_write_c_direct_sub_float",
            "backend_aot_write_c_direct_mul_float",
            "backend_aot_write_c_direct_div_float",
            "backend_aot_write_c_direct_add_signed_const",
            "backend_aot_write_c_direct_add_unsigned_const",
            "backend_aot_write_c_direct_sub_signed_const",
            "backend_aot_write_c_direct_sub_unsigned_const",
            "backend_aot_write_c_direct_mul_signed_const",
            "backend_aot_write_c_direct_mul_unsigned_const",
            "backend_aot_write_c_direct_div_signed_const",
            "backend_aot_write_c_direct_div_unsigned_const",
            "backend_aot_write_c_direct_neg_signed",
            "backend_aot_write_c_direct_neg_float",
            "backend_aot_write_c_direct_mod_signed",
            "backend_aot_write_c_direct_mod_unsigned",
            "backend_aot_write_c_direct_mod_signed_const",
            "backend_aot_write_c_direct_mod_unsigned_const",
            "backend_aot_write_c_direct_add_signed_mod_const",
            "backend_aot_write_c_direct_logical_equal_signed",
            "backend_aot_write_c_direct_logical_not_equal_signed",
            "backend_aot_write_c_direct_logical_equal_unsigned",
            "backend_aot_write_c_direct_logical_not_equal_unsigned",
            "backend_aot_write_c_direct_logical_equal_float",
            "backend_aot_write_c_direct_logical_not_equal_float",
            "backend_aot_write_c_direct_logical_greater_unsigned",
            "backend_aot_write_c_direct_logical_greater_float",
            "backend_aot_write_c_direct_logical_less_unsigned",
            "backend_aot_write_c_direct_logical_less_float",
            "backend_aot_write_c_direct_logical_greater_equal_unsigned",
            "backend_aot_write_c_direct_logical_greater_equal_float",
            "backend_aot_write_c_direct_logical_less_equal_unsigned",
            "backend_aot_write_c_direct_logical_less_equal_float",
    };
    static const char *const sourceNeedles[] = {
            "#include \"backend_aot/backend_aot_c_scalar_locals.h\"",
            "zr_aot_arith_exec_signed",
            "zr_aot_arith_exec_unsigned",
            "zr_aot_arith_exec_float",
            "zr_aot_arith_exec_signed_unary",
            "zr_aot_arith_exec_float_unary",
            "backend_aot_c_direct_signed_binary_can_use_scalar_operands",
            "zr_aot_arith_exec_signed_scalar_operands",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_i64_written_before(functionIr, sourceSlot, execInstructionIndex)",
            "backend_aot_c_scalar_locals_i64_written_before(",
            "functionIr, leftSlot, execInstructionIndex)",
            "backend_aot_c_scalar_locals_i64_result_can_skip_value_slot(functionIr, destinationSlot, execInstructionIndex)",
            "zr_aot_scalar_exec_i64_unary",
            "backend_aot_c_scalar_locals_has_f64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_f64_written_before(functionIr, sourceSlot, execInstructionIndex)",
            "backend_aot_c_scalar_locals_f64_result_can_skip_value_slot(functionIr, destinationSlot, execInstructionIndex)",
            "zr_aot_scalar_exec_f64_unary",
            "zr_aot_arith_exec_signed_const",
            "zr_aot_arith_exec_unsigned_const",
            "backend_aot_c_format_signed_integer_literal",
            "backend_aot_c_format_unsigned_integer_literal",
            "ZrCore_Integer_Add(state, zr_aot_left_scalar, zr_aot_right_scalar)",
            "zr_aot_left_scalar - zr_aot_right_scalar",
            "ZrCore_Integer_Multiply(state, zr_aot_left_scalar, zr_aot_right_scalar)",
            "ZrCore_Integer_Divide(state, zr_aot_left_scalar, zr_aot_right_scalar)",
            "ZrCore_Integer_Add(state, zr_aot_left_scalar, zr_aot_right_literal)",
            "ZrCore_Integer_Subtract(state, zr_aot_left_scalar, zr_aot_right_literal)",
            "ZrCore_Integer_Multiply(state, zr_aot_left_scalar, zr_aot_right_literal)",
            "ZrCore_Integer_Divide(state, zr_aot_left_scalar, zr_aot_right_literal)",
            "-zr_aot_source_scalar",
            "zr_aot_s%u = %s;",
            "zr_aot_left_scalar = zr_aot_s%u;",
            "zr_aot_s%u = zr_aot_result;",
            "zr_aot_f%u = %s;",
            "zr_aot_s%u = ZrCore_Integer_Negate(state, zr_aot_s%u);",
            "zr_aot_f%u = -zr_aot_f%u;",
            "zr_aot_arith_exec_signed_mod",
            "zr_aot_arith_exec_unsigned_mod",
            "zr_aot_left_scalar % zr_aot_right_scalar",
            "zr_aot_left_scalar % zr_aot_right_literal",
            "ZrCore_Integer_Modulo(state, ZrCore_Integer_Add(state, zr_aot_left_scalar, zr_aot_right_scalar), zr_aot_mod_literal)",
            "zr_aot_arith_exec_signed_add_mod_const",
            "ZR_AOT_ARITH_FAULT(ZR_AOT_ARITHMETIC_DIVIDE_ZERO)",
            "ZR_AOT_ARITH_FAULT(ZR_AOT_ARITHMETIC_MODULO_ZERO)",
            "ZR_AOT_C_FAIL();",
            "zr_aot_compare_exec_signed",
            "zr_aot_compare_exec_unsigned",
            "zr_aot_compare_exec_float",
            "zr_aot_left_scalar == zr_aot_right_scalar",
            "zr_aot_left_scalar != zr_aot_right_scalar",
            "zr_aot_left_scalar > zr_aot_right_scalar",
            "zr_aot_left_scalar < zr_aot_right_scalar",
            "zr_aot_left_scalar >= zr_aot_right_scalar",
            "zr_aot_left_scalar <= zr_aot_right_scalar",
            "ZrCore_Integer_Add(state, zr_aot_left_scalar, zr_aot_right_scalar)",
            "ZrCore_Integer_Subtract(state, zr_aot_left_scalar, zr_aot_right_scalar)",
            "ZrCore_Integer_Multiply(state, zr_aot_left_scalar, zr_aot_right_scalar)",
            "ZrCore_Integer_Add(state, zr_aot_left_scalar, zr_aot_right_literal)",
            "ZrCore_Integer_Subtract(state, zr_aot_left_scalar, zr_aot_right_literal)",
            "ZrCore_Integer_Multiply(state, zr_aot_left_scalar, zr_aot_right_literal)",
            "ZrCore_Integer_Negate(state, zr_aot_source_scalar)",
    };
    static const char *const functionBodyNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(ADD_SIGNED):",
            "backend_aot_write_c_direct_add_signed(",
            "file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);",
            "backend_aot_write_c_direct_add_unsigned(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_sub_signed(",
            "file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);",
            "backend_aot_write_c_direct_sub_unsigned(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_mul_signed(",
            "file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);",
            "backend_aot_write_c_direct_mul_unsigned(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_div_signed(",
            "file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);",
            "backend_aot_write_c_direct_div_unsigned(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_add_float(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_sub_float(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_mul_float(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_div_float(file, destinationSlot, operandA1, operandB1);",
            "case ZR_INSTRUCTION_ENUM(NEG_SIGNED):",
            "backend_aot_write_c_direct_neg_signed(file, functionIr, destinationSlot, operandA1, instructionIndex);",
            "case ZR_INSTRUCTION_ENUM(NEG_FLOAT):",
            "backend_aot_write_c_direct_neg_float(file, functionIr, destinationSlot, operandA1, instructionIndex);",
            "backend_aot_write_c_direct_add_signed_const(",
            "backend_aot_write_c_direct_add_unsigned_const(file, entry->function, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_sub_signed_const(",
            "backend_aot_write_c_direct_sub_unsigned_const(file, entry->function, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_mul_signed_const(",
            "backend_aot_write_c_direct_mul_unsigned_const(file, entry->function, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_div_signed_const(",
            "backend_aot_write_c_direct_div_unsigned_const(file, entry->function, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_mod_signed(",
            "file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);",
            "backend_aot_write_c_direct_mod_unsigned(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_mod_signed_const(",
            "file, functionIr, entry->function, destinationSlot, operandA1, operandB1, instructionIndex);",
            "backend_aot_write_c_direct_mod_unsigned_const(file, entry->function, destinationSlot, operandA1, operandB1);",
            "case ZR_INSTRUCTION_ENUM(ADD_SIGNED_MOD_CONST):",
            "backend_aot_write_c_direct_add_signed_mod_const(",
            "backend_aot_write_c_direct_logical_equal_signed(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_logical_not_equal_signed(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_logical_equal_unsigned(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_logical_not_equal_unsigned(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_logical_equal_float(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_logical_not_equal_float(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_logical_greater_unsigned(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_logical_greater_float(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_logical_less_unsigned(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_logical_less_float(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_logical_greater_equal_unsigned(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_logical_greater_equal_float(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_logical_less_equal_unsigned(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_logical_less_equal_float(file, destinationSlot, operandA1, operandB1);",
    };
    static const char *const forbiddenFunctionBodyNeedles[] = {
            "ZrLibrary_AotRuntime_AddSigned(state, &frame",
            "ZrLibrary_AotRuntime_AddUnsigned(state, &frame",
            "ZrLibrary_AotRuntime_SubSigned(state, &frame",
            "ZrLibrary_AotRuntime_SubUnsigned(state, &frame",
            "ZrLibrary_AotRuntime_MulSigned(state, &frame",
            "ZrLibrary_AotRuntime_MulUnsigned(state, &frame",
            "ZrLibrary_AotRuntime_DivSigned(state, &frame",
            "ZrLibrary_AotRuntime_DivUnsigned(state, &frame",
            "ZrLibrary_AotRuntime_AddFloat(state, &frame",
            "ZrLibrary_AotRuntime_SubFloat(state, &frame",
            "ZrLibrary_AotRuntime_MulFloat(state, &frame",
            "ZrLibrary_AotRuntime_DivFloat(state, &frame",
            "ZrLibrary_AotRuntime_Neg(state, &frame",
            "ZrLibrary_AotRuntime_AddSignedConst(state, &frame",
            "ZrLibrary_AotRuntime_AddUnsignedConst(state, &frame",
            "ZrLibrary_AotRuntime_SubSignedConst(state, &frame",
            "ZrLibrary_AotRuntime_SubUnsignedConst(state, &frame",
            "ZrLibrary_AotRuntime_MulSignedConst(state, &frame",
            "ZrLibrary_AotRuntime_MulUnsignedConst(state, &frame",
            "ZrLibrary_AotRuntime_DivSignedConst(state, &frame",
            "ZrLibrary_AotRuntime_DivUnsignedConst(state, &frame",
            "ZrLibrary_AotRuntime_ModSigned(state, &frame",
            "ZrLibrary_AotRuntime_ModUnsigned(state, &frame",
            "ZrLibrary_AotRuntime_ModSignedConst(state, &frame",
            "ZrLibrary_AotRuntime_ModUnsignedConst(state, &frame",
            "ZrLibrary_AotRuntime_LogicalEqualSigned(state, &frame",
            "ZrLibrary_AotRuntime_LogicalNotEqualSigned(state, &frame",
            "ZrLibrary_AotRuntime_LogicalEqualUnsigned(state, &frame",
            "ZrLibrary_AotRuntime_LogicalNotEqualUnsigned(state, &frame",
            "ZrLibrary_AotRuntime_LogicalEqualFloat(state, &frame",
            "ZrLibrary_AotRuntime_LogicalNotEqualFloat(state, &frame",
            "ZrLibrary_AotRuntime_LogicalGreaterSigned(state, &frame",
            "ZrLibrary_AotRuntime_LogicalGreaterUnsigned(state, &frame",
            "ZrLibrary_AotRuntime_LogicalGreaterFloat(state, &frame",
            "ZrLibrary_AotRuntime_LogicalLessSigned(state, &frame",
            "ZrLibrary_AotRuntime_LogicalLessUnsigned(state, &frame",
            "ZrLibrary_AotRuntime_LogicalLessFloat(state, &frame",
            "ZrLibrary_AotRuntime_LogicalGreaterEqualSigned(state, &frame",
            "ZrLibrary_AotRuntime_LogicalGreaterEqualUnsigned(state, &frame",
            "ZrLibrary_AotRuntime_LogicalGreaterEqualFloat(state, &frame",
            "ZrLibrary_AotRuntime_LogicalLessEqualSigned(state, &frame",
            "ZrLibrary_AotRuntime_LogicalLessEqualUnsigned(state, &frame",
            "ZrLibrary_AotRuntime_LogicalLessEqualFloat(state, &frame",
    };
    static const char *const scalarSemirNeedles[] = {
            "#include \"backend_aot/backend_aot_c_scalar_binary.h\"",
            "#include \"backend_aot/backend_aot_c_scalar_locals.h\"",
            "backend_aot_c_scalar_locals_has_bool_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, leftSlot)",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, rightSlot)",
            "backend_aot_c_scalar_locals_has_u64_slot(functionIr, leftSlot)",
            "backend_aot_c_scalar_locals_has_u64_slot(functionIr, rightSlot)",
            "backend_aot_c_scalar_locals_has_f64_slot(functionIr, leftSlot)",
            "backend_aot_c_scalar_locals_has_f64_slot(functionIr, rightSlot)",
            "backend_aot_try_write_c_scalar_binary(file, functionIr, semIrInstruction, execInstruction, staticCType)",
            "backend_aot_c_scalar_f64_compare_operator(",
            "backend_aot_c_scalar_decode_float_compare_operands(",
            "backend_aot_write_c_scalar_u64_compare(FILE *file,",
            "backend_aot_write_c_scalar_f64_compare(FILE *file,",
            "TZrBool useScalarDestination",
            "backend_aot_c_scalar_locals_f64_written_before(functionIr, leftSlot, execInstructionIndex)",
            "backend_aot_c_scalar_locals_f64_written_before(functionIr, rightSlot, execInstructionIndex)",
            "backend_aot_c_scalar_locals_bool_result_can_skip_value_slot(",
            "zr_aot_s%u = frame.slotBase[%u].value.value.nativeObject.nativeInt64;",
            "zr_aot_b%u = (TZrBool)(zr_aot_s%u %s zr_aot_s%u);",
            "zr_aot_s_result = zr_aot_b%u;",
            "zr_aot_b%u = zr_aot_s_result;",
            "zr_aot_u%u = frame.slotBase[%u].value.value.nativeObject.nativeUInt64;",
            "zr_aot_u_result = (TZrBool)(zr_aot_u%u %s zr_aot_u%u);",
            "zr_aot_b%u = zr_aot_u_result;",
            "zr_aot_b%u = (TZrBool)(zr_aot_f%u %s zr_aot_f%u);",
    };
    static const char *const scalarSemirForbiddenNeedles[] = {
            "zr_aot_s%u = zr_aot_s_left;",
            "zr_aot_s%u = zr_aot_s_right;",
            "zr_aot_u%u = zr_aot_u_left;",
            "zr_aot_u%u = zr_aot_u_right;",
    };
    static const char *const scalarBinaryNeedles[] = {
            "#include \"backend_aot/backend_aot_c_scalar_binary.h\"",
            "#include \"backend_aot/backend_aot_c_scalar_locals.h\"",
            "backend_aot_try_write_c_scalar_binary(FILE *file,",
            "backend_aot_c_scalar_locals_has_f64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_f64_slot(functionIr, leftSlot)",
            "backend_aot_c_scalar_locals_has_f64_slot(functionIr, rightSlot)",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, leftSlot)",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, rightSlot)",
            "backend_aot_c_scalar_locals_i64_written_before(functionIr, leftSlot, semIrInstruction->execInstructionIndex)",
            "backend_aot_c_scalar_locals_i64_written_before(functionIr, rightSlot, semIrInstruction->execInstructionIndex)",
            ("hasRightLiteral ||\n"
             "                backend_aot_c_scalar_locals_i64_written_before(functionIr, rightSlot, semIrInstruction->execInstructionIndex)"),
            "TZrBool leftLocalWrittenBefore",
            "TZrBool rightLocalWrittenBefore",
            "if (!leftLocalWrittenBefore)",
            "if (!rightLocalWrittenBefore)",
            "case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_CONST):",
            "case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_CONST):",
            "case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_CONST):",
            "case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_CONST):",
            "case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_CONST):",
            "case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_CONST):",
            "case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_STACK_CONST):",
            "case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK_CONST):",
            "case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_STACK_CONST):",
            "case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_STACK_CONST):",
            "case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_LOAD_CONST):",
            "*outLeftSlot = instruction->instruction.operand.operand0[0];",
            "constantIndex = instruction->instruction.operand.operand1[1];",
            "hasRightLiteral ? 0u : (unsigned)rightSlot",
            "zr_aot_s%u = %s(state, zr_aot_s%u, (TZrInt64)%lld);",
            "backend_aot_c_scalar_locals_has_u64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_u64_slot(functionIr, leftSlot)",
            "backend_aot_c_scalar_locals_has_u64_slot(functionIr, rightSlot)",
            "TZrBool useScalarDestination",
            "zr_aot_s%u = frame.slotBase[%u].value.value.nativeObject.nativeInt64;",
            "zr_aot_s%u = %s(state, zr_aot_s%u, zr_aot_s%u);",
            "zr_aot_s_result = zr_aot_s%u;",
            "zr_aot_s%u = zr_aot_s_result;",
            "zr_aot_u%u = frame.slotBase[%u].value.value.nativeObject.nativeUInt64;",
            "zr_aot_u%u = zr_aot_u%u %s zr_aot_u%u;",
            "zr_aot_u_result = zr_aot_u%u;",
            "zr_aot_u%u = zr_aot_u_result;",
            "zr_aot_f%u = frame.slotBase[%u].value.value.nativeObject.nativeDouble;",
            "zr_aot_f%u = zr_aot_f%u %s zr_aot_f%u;",
            "zr_aot_f_result = zr_aot_f%u;",
            "zr_aot_f%u = zr_aot_f_result;",
            "operatorText[0] == '+' ? \"ZrCore_Integer_Add\" :",
            "operatorText[0] == '-' ? \"ZrCore_Integer_Subtract\" :",
            "operatorText[0] == '*' ? \"ZrCore_Integer_Multiply\" :",
            "operatorText[0] == '/' ? \"ZrCore_Integer_Divide\" : \"ZrCore_Integer_Modulo\"",
            "zr_aot_s_result = %s(state, zr_aot_s_left, zr_aot_s_right);",
    };
    static const char *const scalarLocalsNeedles[] = {
            "case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_CONST:",
            "case ZR_INSTRUCTION_OP_SUB_SIGNED_LOAD_CONST:",
            "case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_CONST:",
            "case ZR_INSTRUCTION_OP_DIV_SIGNED_LOAD_CONST:",
            "case ZR_INSTRUCTION_OP_MOD_SIGNED_LOAD_CONST:",
            "case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK_CONST:",
            "case ZR_INSTRUCTION_OP_SUB_SIGNED_LOAD_STACK_CONST:",
            "case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_STACK_CONST:",
            "case ZR_INSTRUCTION_OP_DIV_SIGNED_LOAD_STACK_CONST:",
            "case ZR_INSTRUCTION_OP_MOD_SIGNED_LOAD_STACK_CONST:",
            "case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK_LOAD_CONST:",
            "return (TZrBool)(instruction->instruction.operand.operand0[0] == slot);",
            ("return backend_aot_c_scalar_locals_has_i64_slot(\n"
             "                    functionIr, instruction->instruction.operand.operand0[0]);"),
    };
    static const char *const forbiddenSignedArithmeticNeedles[] = {
            "zr_aot_s%u = -zr_aot_s%u;",
            "(zr_aot_left_scalar + zr_aot_right_scalar) % zr_aot_mod_literal",
    };
    static const char *const forbiddenScalarSignedBinaryNeedles[] = {
            "zr_aot_s%u = zr_aot_s%u %s (TZrInt64)%lld;",
            "zr_aot_s%u = zr_aot_s%u %s zr_aot_s%u;",
    };
    char *emitterHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *typedArithmeticLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_typed_arithmetic.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");
    char *scalarSemirText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_scalar_semir.c");
    char *scalarBinaryText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_scalar_binary.c");
    char *scalarLocalsText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_scalar_locals.c");

    TEST_ASSERT_NOT_NULL(emitterHeaderText);
    TEST_ASSERT_NOT_NULL(typedArithmeticLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);
    TEST_ASSERT_NOT_NULL(scalarSemirText);
    TEST_ASSERT_NOT_NULL(scalarBinaryText);
    TEST_ASSERT_NOT_NULL(scalarLocalsText);

    assert_text_contains_all(emitterHeaderText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(typedArithmeticLoweringText, sourceNeedles, ARRAY_COUNT(sourceNeedles));
    assert_text_contains_none(typedArithmeticLoweringText, forbiddenSignedArithmeticNeedles, ARRAY_COUNT(forbiddenSignedArithmeticNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_none(functionBodyText, forbiddenFunctionBodyNeedles, ARRAY_COUNT(forbiddenFunctionBodyNeedles));
    assert_text_contains_all(scalarSemirText, scalarSemirNeedles, ARRAY_COUNT(scalarSemirNeedles));
    assert_text_contains_none(scalarSemirText, scalarSemirForbiddenNeedles, ARRAY_COUNT(scalarSemirForbiddenNeedles));
    assert_text_contains_all(scalarBinaryText, scalarBinaryNeedles, ARRAY_COUNT(scalarBinaryNeedles));
    assert_text_contains_none(scalarBinaryText, forbiddenScalarSignedBinaryNeedles, ARRAY_COUNT(forbiddenScalarSignedBinaryNeedles));
    assert_text_contains_all(scalarLocalsText, scalarLocalsNeedles, ARRAY_COUNT(scalarLocalsNeedles));

    free(emitterHeaderText);
    free(typedArithmeticLoweringText);
    free(functionBodyText);
    free(scalarSemirText);
    free(scalarBinaryText);
    free(scalarLocalsText);
}

/* 检查带有常量加载的有符号 typed 算术融合形态。 */
static void test_aot_c_source_lowers_typed_signed_load_const_arithmetic_to_c_expressions(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_add_signed_load_const",
            "backend_aot_write_c_direct_sub_signed_load_const",
            "backend_aot_write_c_direct_mul_signed_load_const",
            "backend_aot_write_c_direct_div_signed_load_const",
            "backend_aot_write_c_direct_mod_signed_load_const",
    };
    static const char *const loadConstSourceNeedles[] = {
            "backend_aot_c_lowering_typed_arithmetic_load_const.c",
            "zr_aot_arith_exec_signed_load_const",
            "backend_aot_c_format_signed_load_const_integer_literal",
            "backend_aot_c_signed_load_const_value_type_literal",
            "zr_aot_materialized_constant",
            "ZR_VALUE_FAST_SET(zr_aot_materialized_constant",
            "ZrCore_Integer_Add(state, zr_aot_left_scalar, zr_aot_right_literal)",
            "ZrCore_Integer_Subtract(state, zr_aot_left_scalar, zr_aot_right_literal)",
            "ZrCore_Integer_Multiply(state, zr_aot_left_scalar, zr_aot_right_literal)",
            "ZrCore_Integer_Divide(state, zr_aot_left_scalar, zr_aot_right_literal)",
            "zr_aot_left_scalar % zr_aot_right_literal",
            "ZR_AOT_ARITH_FAULT(ZR_AOT_ARITHMETIC_DIVIDE_ZERO)",
            "ZR_AOT_ARITH_FAULT(ZR_AOT_ARITHMETIC_MODULO_ZERO)",
            "zr_aot_load_const_result_type",
            "ZR_VALUE_TYPE_INT64",
    };
    static const char *const functionBodyNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_CONST):",
            "backend_aot_write_c_direct_add_signed_load_const(",
            "case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_CONST):",
            "backend_aot_write_c_direct_sub_signed_load_const(",
            "case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_CONST):",
            "backend_aot_write_c_direct_mul_signed_load_const(",
            "case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_CONST):",
            "backend_aot_write_c_direct_div_signed_load_const(",
            "case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_CONST):",
            "backend_aot_write_c_direct_mod_signed_load_const(",
    };
    static const char *const backendSupportNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_CONST):",
            "case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_CONST):",
            "case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_CONST):",
            "case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_CONST):",
            "case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_CONST):",
    };
    static const char *const forbiddenLoadConstArithmeticNeedles[] = {
            "zr_aot_left_scalar + zr_aot_right_literal",
            "zr_aot_left_scalar - zr_aot_right_literal",
            "zr_aot_left_scalar * zr_aot_right_literal",
    };
    char *emitterHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *loadConstLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_typed_arithmetic_load_const.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");
    char *backendSupportText =
            read_repo_text_file_owned("zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot.c");

    TEST_ASSERT_NOT_NULL(emitterHeaderText);
    TEST_ASSERT_NOT_NULL(loadConstLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);
    TEST_ASSERT_NOT_NULL(backendSupportText);

    assert_text_contains_all(emitterHeaderText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(loadConstLoweringText, loadConstSourceNeedles, ARRAY_COUNT(loadConstSourceNeedles));
    assert_text_contains_none(loadConstLoweringText, forbiddenLoadConstArithmeticNeedles, ARRAY_COUNT(forbiddenLoadConstArithmeticNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_all(backendSupportText, backendSupportNeedles, ARRAY_COUNT(backendSupportNeedles));

    free(emitterHeaderText);
    free(loadConstLoweringText);
    free(functionBodyText);
    free(backendSupportText);
}

/* 检查栈加载加常量的有符号 typed 算术融合形态。 */
static void test_aot_c_source_lowers_typed_signed_load_stack_const_arithmetic_to_c_expressions(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_add_signed_load_stack_const",
            "backend_aot_write_c_direct_sub_signed_load_stack_const",
            "backend_aot_write_c_direct_mul_signed_load_stack_const",
            "backend_aot_write_c_direct_div_signed_load_stack_const",
            "backend_aot_write_c_direct_mod_signed_load_stack_const",
    };
    static const char *const loadConstSourceNeedles[] = {
            "zr_aot_arith_exec_signed_load_stack_const",
            "zr_aot_materialized_left",
            "*zr_aot_materialized_left = *zr_aot_source;",
            "ZrCore_Integer_Add(state, zr_aot_left_scalar, zr_aot_right_literal)",
            "ZrCore_Integer_Subtract(state, zr_aot_left_scalar, zr_aot_right_literal)",
            "ZrCore_Integer_Multiply(state, zr_aot_left_scalar, zr_aot_right_literal)",
            "ZrCore_Integer_Divide(state, zr_aot_left_scalar, zr_aot_right_literal)",
            "zr_aot_left_scalar % zr_aot_right_literal",
            "ZR_AOT_ARITH_FAULT(ZR_AOT_ARITHMETIC_DIVIDE_ZERO)",
            "ZR_AOT_ARITH_FAULT(ZR_AOT_ARITHMETIC_MODULO_ZERO)",
            "zr_aot_load_stack_const_result_type",
    };
    static const char *const functionBodyNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_CONST):",
            "backend_aot_write_c_direct_add_signed_load_stack_const(",
            "case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_STACK_CONST):",
            "backend_aot_write_c_direct_sub_signed_load_stack_const(",
            "case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK_CONST):",
            "backend_aot_write_c_direct_mul_signed_load_stack_const(",
            "case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_STACK_CONST):",
            "backend_aot_write_c_direct_div_signed_load_stack_const(",
            "case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_STACK_CONST):",
            "backend_aot_write_c_direct_mod_signed_load_stack_const(",
    };
    static const char *const backendSupportNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_CONST):",
            "case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_STACK_CONST):",
            "case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK_CONST):",
            "case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_STACK_CONST):",
            "case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_STACK_CONST):",
    };
    static const char *const forbiddenLoadConstArithmeticNeedles[] = {
            "zr_aot_left_scalar + zr_aot_right_literal",
            "zr_aot_left_scalar - zr_aot_right_literal",
            "zr_aot_left_scalar * zr_aot_right_literal",
    };
    char *emitterHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *loadConstLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_typed_arithmetic_load_const.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");
    char *backendSupportText =
            read_repo_text_file_owned("zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot.c");

    TEST_ASSERT_NOT_NULL(emitterHeaderText);
    TEST_ASSERT_NOT_NULL(loadConstLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);
    TEST_ASSERT_NOT_NULL(backendSupportText);

    assert_text_contains_all(emitterHeaderText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(loadConstLoweringText, loadConstSourceNeedles, ARRAY_COUNT(loadConstSourceNeedles));
    assert_text_contains_none(loadConstLoweringText, forbiddenLoadConstArithmeticNeedles, ARRAY_COUNT(forbiddenLoadConstArithmeticNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_all(backendSupportText, backendSupportNeedles, ARRAY_COUNT(backendSupportNeedles));

    free(emitterHeaderText);
    free(loadConstLoweringText);
    free(functionBodyText);
    free(backendSupportText);
}

/* 检查栈值与常量加载组合的有符号算术融合形态。 */
static void test_aot_c_source_lowers_typed_signed_load_stack_load_const_arithmetic_to_c_expressions(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_add_signed_load_stack_load_const",
    };
    static const char *const loadConstSourceNeedles[] = {
            "zr_aot_arith_exec_signed_load_stack_load_const",
            "zr_aot_materialized_left",
            "zr_aot_materialized_constant",
            "*zr_aot_materialized_left = *zr_aot_source;",
            "ZR_VALUE_FAST_SET(zr_aot_materialized_constant",
            "ZrCore_Integer_Add(state, zr_aot_left_scalar, zr_aot_right_literal)",
            "zr_aot_load_stack_load_const_result_type",
    };
    static const char *const functionBodyNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_LOAD_CONST):",
            "backend_aot_write_c_direct_add_signed_load_stack_load_const(",
    };
    static const char *const backendSupportNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_LOAD_CONST):",
    };
    static const char *const forbiddenLoadConstArithmeticNeedles[] = {
            "zr_aot_left_scalar + zr_aot_right_literal",
    };
    char *emitterHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *loadConstLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_typed_arithmetic_load_const.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");
    char *backendSupportText =
            read_repo_text_file_owned("zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot.c");

    TEST_ASSERT_NOT_NULL(emitterHeaderText);
    TEST_ASSERT_NOT_NULL(loadConstLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);
    TEST_ASSERT_NOT_NULL(backendSupportText);

    assert_text_contains_all(emitterHeaderText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(loadConstLoweringText, loadConstSourceNeedles, ARRAY_COUNT(loadConstSourceNeedles));
    assert_text_contains_none(loadConstLoweringText, forbiddenLoadConstArithmeticNeedles, ARRAY_COUNT(forbiddenLoadConstArithmeticNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_all(backendSupportText, backendSupportNeedles, ARRAY_COUNT(backendSupportNeedles));

    free(emitterHeaderText);
    free(loadConstLoweringText);
    free(functionBodyText);
    free(backendSupportText);
}

/* 检查有符号栈值直接参与 typed 算术的发射形态。 */
static void test_aot_c_source_lowers_typed_signed_load_stack_arithmetic_to_c_expressions(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_add_signed_load_stack",
            "backend_aot_write_c_direct_mul_signed_load_stack",
    };
    static const char *const loadStackSourceNeedles[] = {
            "backend_aot_c_lowering_typed_arithmetic_load_stack.c",
            "zr_aot_arith_exec_signed_load_stack",
            "ZrCore_Integer_Add(state, zr_aot_left_scalar, zr_aot_right_scalar)",
            "ZrCore_Integer_Multiply(state, zr_aot_left_scalar, zr_aot_right_scalar)",
            "zr_aot_load_stack_result_type",
            "ZR_VALUE_TYPE_INT64",
    };
    static const char *const functionBodyNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK):",
            "backend_aot_write_c_direct_add_signed_load_stack(",
            "case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK):",
            "backend_aot_write_c_direct_mul_signed_load_stack(",
    };
    static const char *const backendSupportNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK):",
            "case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK):",
    };
    static const char *const forbiddenLoadStackArithmeticNeedles[] = {
            "zr_aot_left_scalar + zr_aot_right_scalar",
            "zr_aot_left_scalar * zr_aot_right_scalar",
    };
    char *emitterHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *loadStackLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_typed_arithmetic_load_stack.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");
    char *backendSupportText =
            read_repo_text_file_owned("zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot.c");

    TEST_ASSERT_NOT_NULL(emitterHeaderText);
    TEST_ASSERT_NOT_NULL(loadStackLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);
    TEST_ASSERT_NOT_NULL(backendSupportText);

    assert_text_contains_all(emitterHeaderText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(loadStackLoweringText, loadStackSourceNeedles, ARRAY_COUNT(loadStackSourceNeedles));
    assert_text_contains_none(loadStackLoweringText, forbiddenLoadStackArithmeticNeedles, ARRAY_COUNT(forbiddenLoadStackArithmeticNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_all(backendSupportText, backendSupportNeedles, ARRAY_COUNT(backendSupportNeedles));

    free(emitterHeaderText);
    free(loadStackLoweringText);
    free(functionBodyText);
    free(backendSupportText);
}

/* 检查 typed 位运算发射原生 C 表达式及保护条件。 */
static void test_aot_c_source_lowers_typed_bitwise_to_c_expressions(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_bitwise_not",
            "backend_aot_write_c_direct_bitwise_and",
            "backend_aot_write_c_direct_bitwise_or",
            "backend_aot_write_c_direct_bitwise_xor",
            "backend_aot_write_c_direct_shift_left_int",
            "backend_aot_write_c_direct_shift_right_int",
            "backend_aot_write_c_direct_bitwise_shift_left",
            "backend_aot_write_c_direct_bitwise_shift_right",
    };
    static const char *const sourceNeedles[] = {
            "zr_aot_bitwise_exec_unary",
            "zr_aot_bitwise_exec_binary",
            "zr_aot_shift_exec_generic_right",
            "~zr_aot_source_scalar",
            "zr_aot_left_scalar & zr_aot_right_scalar",
            "zr_aot_left_scalar | zr_aot_right_scalar",
            "zr_aot_left_scalar ^ zr_aot_right_scalar",
            "ZrCore_Integer_FromBits(zr_aot_left_unsigned << zr_aot_shift_count)",
            "ZrCore_Integer_ShiftRight(zr_aot_left_scalar, (TZrUInt64)zr_aot_shift_count)",
            "%s = (TZrInt64)((TZrUInt64)%s & 63u);",
            "ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_BitwiseShiftRight(state, &frame, %u, %u, %u));",
            "zr_aot_shift_exec_generic_left",
            "ZrCore_Integer_ShiftLeft(zr_aot_left_scalar, (TZrUInt64)zr_aot_shift_count)",
            "ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_BitwiseShiftLeft(state, &frame, %u, %u, %u));",
    };
    static const char *const functionBodyNeedles[] = {
            "backend_aot_write_c_direct_bitwise_not(file, destinationSlot, operandA1);",
            "backend_aot_write_c_direct_bitwise_and(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_bitwise_or(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_bitwise_xor(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_shift_left_int(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_shift_right_int(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_bitwise_shift_left(file, destinationSlot, operandA1, operandB1);",
            "backend_aot_write_c_direct_bitwise_shift_right(file, destinationSlot, operandA1, operandB1);",
    };
    static const char *const forbiddenFunctionBodyNeedles[] = {
            "ZrLibrary_AotRuntime_BitwiseNot(state, &frame",
            "ZrLibrary_AotRuntime_BitwiseAnd(state, &frame",
            "ZrLibrary_AotRuntime_BitwiseOr(state, &frame",
            "ZrLibrary_AotRuntime_BitwiseXor(state, &frame",
            "ZrLibrary_AotRuntime_BitwiseShiftLeft(state, &frame",
            "ZrLibrary_AotRuntime_BitwiseShiftRight(state, &frame",
            "ZrLibrary_AotRuntime_ShiftLeftInt(state, &frame",
            "ZrLibrary_AotRuntime_ShiftRightInt(state, &frame",
    };
    static const char *const scalarBitwiseNeedles[] = {
            "#include \"backend_aot/backend_aot_c_scalar_locals.h\"",
            "const SZrAotExecIrFunction *functionIr",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, leftSlot)",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, rightSlot)",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, sourceSlot)",
            "backend_aot_c_scalar_locals_has_u64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_u64_slot(functionIr, leftSlot)",
            "backend_aot_c_scalar_locals_has_u64_slot(functionIr, rightSlot)",
            "backend_aot_c_scalar_locals_has_u64_slot(functionIr, sourceSlot)",
            "backend_aot_write_c_scalar_i64_shift(FILE *file,",
            "backend_aot_write_c_scalar_u64_shift(FILE *file,",
            "zr_aot_s%u = frame.slotBase[%u].value.value.nativeObject.nativeInt64;",
            "zr_aot_u%u = frame.slotBase[%u].value.value.nativeObject.nativeUInt64;",
            "zr_aot_s%u = zr_aot_s%u %s zr_aot_s%u;",
            "zr_aot_u%u = zr_aot_u%u %s zr_aot_u%u;",
            "zr_aot_s_result = zr_aot_s%u;",
            "zr_aot_u_result = zr_aot_u%u;",
            "zr_aot_u%u = ~zr_aot_u%u;",
            "zr_aot_u_result = ~zr_aot_u%u;",
            "zr_aot_u%u = zr_aot_u%u << ((TZrUInt64)zr_aot_s%u & 63u);",
            "zr_aot_u_result = zr_aot_u%u << ((TZrUInt64)zr_aot_s%u & 63u);",
            "ZrCore_Integer_ShiftLeft",
            "ZrCore_Integer_ShiftRight",
            "zr_aot_u%u = zr_aot_u%u >> ((TZrUInt64)zr_aot_s%u & 63u);",
            "TZrBool useScalarOperands",
            "TZrBool useScalarDestination",
            "zr_aot_s%u = zr_aot_s_result;",
            "zr_aot_u%u = zr_aot_u_result;",
            "zr_aot_s%u = ZrCore_Integer_ShiftLeft(zr_aot_s%u, (TZrUInt64)zr_aot_s%u);",
            "zr_aot_s_result = ZrCore_Integer_ShiftLeft(zr_aot_s%u, (TZrUInt64)zr_aot_s%u);",
            "zr_aot_s%u = ~zr_aot_s%u;",
            "zr_aot_s_result = ~zr_aot_s%u;",
            "zr_aot_s%u = ZrCore_Integer_ShiftRight(zr_aot_s%u, (TZrUInt64)zr_aot_s%u);",
            "zr_aot_s_result = ZrCore_Integer_ShiftRight(zr_aot_s%u, (TZrUInt64)zr_aot_s%u);",
            "zr_aot_s_result = ZrCore_Integer_ShiftLeft(zr_aot_s_left, (TZrUInt64)zr_aot_s_shift);",
            "zr_aot_s_result = ZrCore_Integer_ShiftRight(zr_aot_s_left, (TZrUInt64)zr_aot_s_shift);",
    };
    static const char *const scalarBitwiseForbiddenNeedles[] = {
            "zr_aot_s%u = zr_aot_s_left;",
            "zr_aot_s%u = zr_aot_s_shift;",
            "zr_aot_s%u = zr_aot_s_source;",
            "zr_aot_u%u = zr_aot_u%u << zr_aot_s%u;",
            "zr_aot_u_result = zr_aot_u%u << zr_aot_s%u;",
            "if (ZR_UNLIKELY(zr_aot_s%u < 0 || zr_aot_s%u >= 64)) {",
            "zr_aot_s%u = (TZrInt64)((TZrUInt64)zr_aot_s%u << zr_aot_s%u);",
            "zr_aot_s_result = (TZrInt64)((TZrUInt64)zr_aot_s%u << zr_aot_s%u);",
    };
    static const char *const forbiddenTypedShiftNeedles[] = {
            "(TZrInt64)(zr_aot_left_unsigned << zr_aot_shift_count)",
            "zr_aot_left_scalar >> zr_aot_shift_count",
            "(TZrInt64)(zr_aot_left_unsigned >> zr_aot_shift_count)",
            "shift count out of range",
    };
    char *emitterHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *typedBitwiseLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_typed_bitwise.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");
    char *scalarBitwiseText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_scalar_bitwise.c");

    TEST_ASSERT_NOT_NULL(emitterHeaderText);
    TEST_ASSERT_NOT_NULL(typedBitwiseLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);
    TEST_ASSERT_NOT_NULL(scalarBitwiseText);

    assert_text_contains_all(emitterHeaderText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(typedBitwiseLoweringText, sourceNeedles, ARRAY_COUNT(sourceNeedles));
    assert_text_contains_none(typedBitwiseLoweringText, forbiddenTypedShiftNeedles, ARRAY_COUNT(forbiddenTypedShiftNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_none(functionBodyText, forbiddenFunctionBodyNeedles, ARRAY_COUNT(forbiddenFunctionBodyNeedles));
    assert_text_contains_all(scalarBitwiseText, scalarBitwiseNeedles, ARRAY_COUNT(scalarBitwiseNeedles));
    assert_text_contains_none(scalarBitwiseText,
                              scalarBitwiseForbiddenNeedles,
                              ARRAY_COUNT(scalarBitwiseForbiddenNeedles));

    free(emitterHeaderText);
    free(typedBitwiseLoweringText);
    free(functionBodyText);
    free(scalarBitwiseText);
}

/* 检查标量栈复制同步 C 局部变量，同时保留通用值槽回退。 */
static void test_aot_c_source_mirrors_scalar_stack_copy_to_c_locals(void) {
    static const char *const stackCopyNeedles[] = {
            "#include \"backend_aot/backend_aot_c_scalar_locals.h\"",
            "backend_aot_c_scalar_locals_has_bool_slot(functionIr, sourceSlot)",
            "backend_aot_c_scalar_locals_has_bool_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, sourceSlot)",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_u64_slot(functionIr, sourceSlot)",
            "backend_aot_c_scalar_locals_has_u64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_f64_slot(functionIr, sourceSlot)",
            "backend_aot_c_scalar_locals_has_f64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_stack_copy_static_type_from_locals(",
            "backend_aot_c_scalar_stack_copy_static_type_from_locals(functionIr, sourceSlot)",
            "if (!hasSourceLocal) {",
            "TZrBool hasSourceLocal",
            "TZrBool hasDestinationLocal",
            "TZrBool forceValueSlotWrite",
            "TZrBool sourceIsParameter",
            "backend_aot_c_scalar_stack_copy_source_local_written_before(",
            "backend_aot_c_scalar_stack_copy_source_slot_is_parameter(",
            "backend_aot_c_scalar_stack_copy_source_local_is_available(",
            "backend_aot_c_scalar_stack_copy_source_reaching_runtime_scalar_kind_mask_before(",
            "backend_aot_c_scalar_stack_copy_destination_local_is_available(",
            "backend_aot_c_scalar_stack_copy_prefer_available_source_type(",
            "backend_aot_c_scalar_stack_copy_try_prefer_available_source_type(",
            "backend_aot_c_scalar_stack_copy_instruction_is_call_result_write(",
            "backend_aot_c_scalar_stack_copy_source_is_previous_call_result(",
            "backend_aot_c_scalar_locals_i64_written_before(functionIr, sourceSlot, execInstructionIndex)",
            "backend_aot_c_scalar_stack_copy_can_use_local_only(const SZrAotExecIrFunction *functionIr",
            "TZrUInt32 execInstructionIndex)",
            "hasSourceLocal = backend_aot_c_scalar_stack_copy_source_local_is_available(",
            "if (forceValueSlotWrite) {",
            "candidateType == ZR_STATIC_C_TYPE_BOOL",
            "backend_aot_c_scalar_locals_has_bool_slot(functionIr, sourceSlot)",
            "ZR_STATIC_C_TYPE_U64",
            "sourceIsParameter = backend_aot_c_scalar_stack_copy_source_slot_is_parameter(",
            "sourceStaticCType = backend_aot_c_scalar_stack_copy_static_type_for_slot(functionIr->function, sourceSlot)",
            "sourceLocalStaticCType = backend_aot_c_scalar_stack_copy_static_type_from_locals(functionIr, sourceSlot)",
            "sourceLocalStaticCType != ZR_STATIC_C_TYPE_DYNAMIC",
            "staticCType = sourceLocalStaticCType;",
            "b->roleFlags & ZR_FUNCTION_TYPED_LOCAL_ROLE_PARAMETER_PASSING_MASK",
            "if (!forceValueSlotWrite && hasSourceLocal && hasDestinationLocal)",
            "zr_aot_b_value = zr_aot_b%u;",
            "zr_aot_b%u = (TZrBool)(zr_aot_b_value != 0u);",
            "zr_aot_s_value = zr_aot_s%u;",
            "zr_aot_s%u = zr_aot_s_value;",
            "zr_aot_u_value = zr_aot_u%u;",
            "zr_aot_u%u = zr_aot_u_value;",
            "zr_aot_f_value = zr_aot_f%u;",
            "zr_aot_f%u = zr_aot_f_value;",
    };
    static const char *const functionBodyNeedles[] = {
            "backend_aot_instruction_is_call_with_stack_arguments(",
            "backend_aot_stack_copy_find_upcoming_call(",
            "backend_aot_instruction_may_write_stack_slot(",
            "for (scanIndex = instructionIndex + 1u; scanIndex < function->instructionsLength; scanIndex++)",
            "case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_CALL_NO_ARGS):",
            "case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_NATIVE_CALL_NO_ARGS):",
            "case ZR_INSTRUCTION_ENUM(SUPER_DYN_CALL_CACHED):",
            "case ZR_INSTRUCTION_ENUM(SUPER_META_CALL_CACHED):",
            "case ZR_INSTRUCTION_ENUM(SUPER_DYN_TAIL_CALL_CACHED):",
            "case ZR_INSTRUCTION_ENUM(SUPER_META_TAIL_CALL_CACHED):",
            "backend_aot_stack_copy_destination_is_next_call_argument(",
            "backend_aot_stack_copy_destination_is_next_call_callable(",
            "backend_aot_c_scalar_stack_copy_destination_is_next_ownership_source(",
            "backend_aot_call_argument_count(",
            "backend_aot_find_exec_ir_instruction(module, functionIr, instructionIndex)",
            "backend_aot_exec_ir_instruction_has_stable_call_arguments(execIrInstruction)",
            "return execIrInstruction->operand1;",
            "backend_aot_instruction_reads_bool_value_operand(",
            "backend_aot_stack_copy_destination_has_upcoming_bool_value_operand(",
            "case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_BOOL):",
            "instruction->instruction.operand.operand1[0] == stackSlot",
            "destinationSlot - callBaseSlot <= argumentCount",
            "backend_aot_try_write_c_scalar_stack_copy(file,",
            "instructionIndex,",
            "backend_aot_stack_copy_destination_is_next_call_argument(",
            "destinationIsNextCallCallable = backend_aot_stack_copy_destination_is_next_call_callable(",
            "destinationIsNextOwnershipSource =",
            "if (!destinationIsNextCallCallable && !destinationIsNextOwnershipSource &&",
            "backend_aot_write_c_direct_stack_copy(file,",
            "instructionIndex,",
            "(TZrBool)(destinationIsNextCallCallable ||",
            "destinationIsNextOwnershipSource));",
    };
    static const char *const forbiddenFunctionBodyNeedles[] = {
            "backend_aot_stack_copy_destination_is_next_bool_condition(",
            "nextInstruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE)",
    };
    static const char *const scalarLocalsNeedles[] = {
            "backend_aot_c_scalar_locals_kind_from_stack_copy_destination_consumers(",
            "backend_aot_c_scalar_locals_stack_copy_operand_consumer_kind(",
            "sourceKind = backend_aot_c_scalar_locals_semir_kind_for_exec_destination(",
            "sourceKind = slotKinds[sourceSlot];",
            "sourceKind = declaredSlotKinds[sourceSlot];",
            "narrowedKind = (EZrAotScalarLocalKind)(sourceKind & consumerKind);",
            "case ZR_INSTRUCTION_OP_TO_INT:",
            "return candidateKind;",
            "case ZR_INSTRUCTION_OP_TO_INT_UNSIGNED:",
            "return ZR_AOT_SCALAR_LOCAL_KIND_U64;",
            "backend_aot_c_scalar_locals_record_call_result_destinations(",
            "backend_aot_c_scalar_locals_kind_from_call_result_consumers(",
            "opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE)",
            "backend_aot_c_scalar_locals_record_call_result_destinations(slotKinds, slotCount, function);",
    };
    static const char *const frameDescriptorNeedles[] = {
            "backend_aot_c_scalar_stack_copy_can_use_local_only(",
            "functionIr, destinationSlot, (TZrUInt32)operandA2, instructionIndex",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, leftSlot)",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, rightSlot)",
    };
    char *stackCopyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_scalar_stack_copy.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");
    char *scalarLocalsText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_scalar_locals.c");
    char *frameDescriptorText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_frame_descriptor.c");

    TEST_ASSERT_NOT_NULL(stackCopyText);
    TEST_ASSERT_NOT_NULL(functionBodyText);
    TEST_ASSERT_NOT_NULL(scalarLocalsText);
    TEST_ASSERT_NOT_NULL(frameDescriptorText);
    assert_text_contains_all(stackCopyText, stackCopyNeedles, ARRAY_COUNT(stackCopyNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_none(functionBodyText,
                              forbiddenFunctionBodyNeedles,
                              ARRAY_COUNT(forbiddenFunctionBodyNeedles));
    assert_text_contains_all(scalarLocalsText, scalarLocalsNeedles, ARRAY_COUNT(scalarLocalsNeedles));
    assert_text_contains_all(frameDescriptorText, frameDescriptorNeedles, ARRAY_COUNT(frameDescriptorNeedles));

    free(stackCopyText);
    free(functionBodyText);
    free(scalarLocalsText);
    free(frameDescriptorText);
}

/* 检查 typed 布尔相等比较的直接 C 路径。 */
static void test_aot_c_source_lowers_typed_bool_equality_to_c_expressions(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_logical_equal_bool",
            "backend_aot_write_c_direct_logical_not_equal_bool",
            "backend_aot_write_c_direct_logical_not_bool",
            "backend_aot_write_c_direct_jump_if_bool_false",
    };
    static const char *const sourceNeedles[] = {
            "#include \"backend_aot/backend_aot_c_scalar_locals.h\"",
            "zr_aot_bool_compare_exec",
            "zr_aot_bool_not_exec",
            "zr_aot_bool_compare_scalar_local",
            "zr_aot_bool_not_scalar_local",
            "zr_aot_left_bool == zr_aot_right_bool",
            "zr_aot_left_bool != zr_aot_right_bool",
            "!zr_aot_source_bool",
            "backend_aot_c_scalar_locals_has_bool_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_bool_result_can_skip_value_slot(functionIr, destinationSlot, execInstructionIndex)",
            "backend_aot_c_scalar_locals_bool_written_before(functionIr, leftSlot, execInstructionIndex)",
            "backend_aot_c_scalar_locals_bool_written_before(functionIr, rightSlot, execInstructionIndex)",
            "backend_aot_c_scalar_locals_bool_written_before(functionIr, sourceSlot, execInstructionIndex)",
            "zr_aot_b%u = (TZrBool)((zr_aot_b%u %s zr_aot_b%u) != 0u);",
            "zr_aot_b%u = (TZrBool)((!zr_aot_b%u) != 0u);",
            "zr_aot_b%u = (TZrBool)((%s) != 0u);",
            "zr_aot_b%u = (TZrBool)((!zr_aot_source_bool) != 0u);",
    };
    static const char *const controlNeedles[] = {
            "zr_aot_jump_if_bool_false",
            "zr_aot_jump_if_bool_false_scalar_local",
            "zr_aot_condition = &frame.slotBase[%u].value",
            "backend_aot_c_scalar_locals_bool_written_before(functionIr, conditionSlot, execInstructionIndex)",
            "if (!zr_aot_b%u) {",
            "if (!zr_aot_condition_bool)",
    };
    static const char *const functionBodyNeedles[] = {
            "backend_aot_write_c_direct_logical_equal_bool(file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);",
            "backend_aot_write_c_direct_logical_not_equal_bool(file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);",
            "case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_BOOL):",
            "backend_aot_write_c_direct_logical_not_bool(file, functionIr, destinationSlot, operandA1, instructionIndex);",
            "case ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE):",
            "backend_aot_write_c_direct_jump_if_bool_false(",
    };
    static const char *const scalarLocalNeedles[] = {
            "backend_aot_c_scalar_locals_kind_from_result_opcode(",
            "case ZR_INSTRUCTION_OP_NEG_SIGNED:",
            "case ZR_INSTRUCTION_OP_NEG_FLOAT:",
            "backend_aot_c_scalar_locals_instruction_is_signed_local_consumer(",
            "case ZR_INSTRUCTION_OP_NEG_SIGNED:\n"
            "            return (TZrBool)(leftSlot == slot);",
            "case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST):\n"
            "            return (TZrBool)(leftSlot == slot);",
            "case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED):\n"
            "        case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED):\n"
            "        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED):\n"
            "            return (TZrBool)(instruction->instruction.operandExtra == slot || leftSlot == slot);",
            "backend_aot_c_scalar_locals_signed_consumer_destination_kind(",
            "*outKind = ZR_AOT_SCALAR_LOCAL_KIND_I64;",
            "case ZR_INSTRUCTION_OP_NEG_SIGNED:\n"
            "            return backend_aot_c_scalar_locals_has_i64_slot(functionIr, leftSlot);",
            "backend_aot_c_scalar_locals_has_i64_slot(\n"
            "                                     functionIr, instruction->instruction.operandExtra) &&\n"
            "                             backend_aot_c_scalar_locals_has_i64_slot(functionIr, leftSlot)",
            "case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_FLOAT:",
            "case ZR_INSTRUCTION_OP_LOGICAL_GREATER_FLOAT:",
            "case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_BOOL):",
            "case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_BOOL):",
            "case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_BOOL):",
            "case ZR_INSTRUCTION_OP_TO_INT:",
            "case ZR_INSTRUCTION_OP_TO_UINT:",
            "case ZR_INSTRUCTION_OP_TO_FLOAT:",
            "case ZR_INSTRUCTION_OP_TO_FLOAT_UNSIGNED:",
            "return ZR_AOT_SCALAR_LOCAL_KIND_BOOL;",
            "backend_aot_c_scalar_locals_instruction_mentions_slot_as_operand(",
            "case ZR_INSTRUCTION_OP_TO_BOOL:",
            "return (TZrBool)(instruction->instruction.operand.operand1[0] == slot);",
            "backend_aot_c_scalar_locals_instruction_is_f64_local_consumer(",
            "backend_aot_c_scalar_locals_f64_consumer_reads_slot(",
            "backend_aot_c_scalar_locals_f64_consumer_mentions_slot(",
            "backend_aot_c_scalar_locals_instruction_overwrites_slot_as_any_scalar(functionIr, instruction, slot)",
            "backend_aot_c_scalar_locals_record_result_destinations(",
            "backend_aot_c_scalar_locals_record_slot(slotKinds,",
    };
    static const char *const forbiddenFunctionBodyNeedles[] = {
            "ZrLibrary_AotRuntime_LogicalEqualBool(state, &frame",
            "ZrLibrary_AotRuntime_LogicalNotEqualBool(state, &frame",
    };
    static const char *const forbiddenControlNeedles[] = {
            "const SZrTypeValue *zr_aot_dense_condition = ZrCore_Stack_GetValue",
            "ZrCore_Function_MakeFrameSlotPlace(",
            "useScalarCondition = backend_aot_c_scalar_locals_has_bool_slot(functionIr, conditionSlot);",
            "zr_aot_b%u = (TZrBool)(zr_aot_condition->value.nativeObject.nativeBool != 0u);",
    };
    char *emitterHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *typedLogicalLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_typed_logical.c");
    char *controlLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_control.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");
    char *scalarLocalsText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_scalar_locals.c");

    TEST_ASSERT_NOT_NULL(emitterHeaderText);
    TEST_ASSERT_NOT_NULL(typedLogicalLoweringText);
    TEST_ASSERT_NOT_NULL(controlLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);
    TEST_ASSERT_NOT_NULL(scalarLocalsText);

    assert_text_contains_all(emitterHeaderText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(typedLogicalLoweringText, sourceNeedles, ARRAY_COUNT(sourceNeedles));
    assert_text_contains_all(controlLoweringText, controlNeedles, ARRAY_COUNT(controlNeedles));
    assert_text_contains_none(controlLoweringText, forbiddenControlNeedles, ARRAY_COUNT(forbiddenControlNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_none(functionBodyText, forbiddenFunctionBodyNeedles, ARRAY_COUNT(forbiddenFunctionBodyNeedles));
    assert_text_contains_all(scalarLocalsText, scalarLocalNeedles, ARRAY_COUNT(scalarLocalNeedles));

    free(emitterHeaderText);
    free(typedLogicalLoweringText);
    free(controlLoweringText);
    free(functionBodyText);
    free(scalarLocalsText);
}

/* 检查有符号 typed 条件跳转发射 C 比较而非泛型比较。 */
static void test_aot_c_source_lowers_typed_signed_branch_to_c_comparisons(void) {
    static const char *const headerNeedles[] = {
            "typedef struct SZrAotExecIrFunction SZrAotExecIrFunction;",
            "backend_aot_write_c_direct_jump_if_greater_signed",
            "const SZrAotExecIrFunction *functionIr",
            "backend_aot_write_c_direct_jump_if_less_equal_signed",
            "backend_aot_write_c_direct_jump_if_not_equal_signed",
            "backend_aot_write_c_direct_jump_if_not_equal_signed_const",
    };
    static const char *const controlNeedles[] = {
            "#include \"backend_aot/backend_aot_c_scalar_locals.h\"",
            "zr_aot_jump_if_signed_compare",
            "zr_aot_left = &frame.slotBase[%u].value",
            "zr_aot_right = &frame.slotBase[%u].value",
            "backend_aot_c_signed_branch_operand_has_i64_local(",
            "backend_aot_c_scalar_locals_i64_written_before(functionIr, slot, execInstructionIndex)",
            "leftUseScalar = backend_aot_c_signed_branch_operand_has_i64_local(",
            "rightUseScalar = backend_aot_c_signed_branch_operand_has_i64_local(",
            "zr_aot_left_scalar = zr_aot_s%u;",
            "zr_aot_right_scalar = zr_aot_s%u;",
            "if (zr_aot_s%u %s zr_aot_s%u) {",
            "zr_aot_left_scalar > zr_aot_right_scalar",
            "zr_aot_left_scalar <= zr_aot_right_scalar",
            "zr_aot_left_scalar != zr_aot_right_scalar",
            "zr_aot_left_scalar != zr_aot_right_literal",
            "backend_aot_c_format_signed_branch_const_literal",
    };
    static const char *const functionBodyNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED):",
            "backend_aot_write_c_direct_jump_if_greater_signed(",
            "case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED):",
            "backend_aot_write_c_direct_jump_if_less_equal_signed(",
            "case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED):",
            "backend_aot_write_c_direct_jump_if_not_equal_signed(",
            "case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST):",
            "backend_aot_write_c_direct_jump_if_not_equal_signed_const(",
    };
    static const char *const backendSupportNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED):",
            "case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED):",
            "case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED):",
            "case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST):",
    };
    static const char *const execIrNeedles[] = {
            "#include \"backend_aot/backend_aot_exec_ir_source_location.h\"",
            "case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED):",
            "case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED):",
            "case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED):",
            "case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST):",
            "backend_aot_exec_ir_debug_column_for_instruction(",
            "backend_aot_exec_ir_debug_column_end_for_instruction(",
            "destinationInstruction->debugColumn =",
            "destinationInstruction->debugColumnEnd =",
    };
    static const char *const execIrSourceLocationNeedles[] = {
            "backend_aot_exec_ir_debug_line_for_instruction(",
            "backend_aot_exec_ir_debug_line_end_for_instruction(",
            "backend_aot_exec_ir_debug_column_for_instruction(",
            "backend_aot_exec_ir_debug_column_end_for_instruction(",
            "columnInSourceStart",
            "columnInSourceEnd",
    };
    static const char *const forbiddenControlNeedles[] = {
            "ZrLibrary_AotRuntime_ShouldJumpIfGreaterSigned",
            "const SZrTypeValue *zr_aot_left = ZrCore_Stack_GetValue",
            "const SZrTypeValue *zr_aot_right = ZrCore_Stack_GetValue",
            "zr_aot_s%u = zr_aot_left->value.nativeObject.nativeInt64;",
            "zr_aot_s%u = zr_aot_right->value.nativeObject.nativeInt64;",
    };
    char *emitterHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *controlLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_control.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");
    char *backendSupportText =
            read_repo_text_file_owned("zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot.c");
    char *execIrText =
            read_repo_text_file_owned("zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_exec_ir.c");
    char *execIrSourceLocationText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_exec_ir_source_location.c");

    TEST_ASSERT_NOT_NULL(emitterHeaderText);
    TEST_ASSERT_NOT_NULL(controlLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);
    TEST_ASSERT_NOT_NULL(backendSupportText);
    TEST_ASSERT_NOT_NULL(execIrText);
    TEST_ASSERT_NOT_NULL(execIrSourceLocationText);

    assert_text_contains_all(emitterHeaderText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(controlLoweringText, controlNeedles, ARRAY_COUNT(controlNeedles));
    assert_text_contains_none(controlLoweringText, forbiddenControlNeedles, ARRAY_COUNT(forbiddenControlNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_all(backendSupportText, backendSupportNeedles, ARRAY_COUNT(backendSupportNeedles));
    assert_text_contains_all(execIrText, execIrNeedles, ARRAY_COUNT(execIrNeedles));
    assert_text_contains_all(execIrSourceLocationText,
                             execIrSourceLocationNeedles,
                             ARRAY_COUNT(execIrSourceLocationNeedles));

    free(emitterHeaderText);
    free(controlLoweringText);
    free(functionBodyText);
    free(backendSupportText);
    free(execIrText);
    free(execIrSourceLocationText);
}

/* 检查 typed 数值转换发射 C cast 和必要边界处理。 */
static void test_aot_c_source_lowers_typed_numeric_conversion_to_c_casts(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_to_float_signed",
            "backend_aot_write_c_direct_to_float_unsigned",
            "backend_aot_write_c_direct_to_int_float",
            "backend_aot_write_c_direct_to_int_unsigned",
            "backend_aot_write_c_direct_to_uint_float",
            "backend_aot_write_c_direct_to_uint_signed",
    };
    static const char *const sourceNeedles[] = {
            "zr_aot_convert_signed_to_float",
            "zr_aot_convert_unsigned_to_float",
            "zr_aot_convert_float_to_signed",
            "zr_aot_convert_unsigned_to_signed",
            "zr_aot_unsigned_to_signed_limit",
            "zr_aot_convert_float_to_unsigned",
            "zr_aot_convert_signed_to_unsigned",
            "(TZrFloat64)zr_aot_source_scalar",
            "(TZrInt64)zr_aot_source_scalar",
            "(TZrUInt64)zr_aot_source_scalar",
    };
    static const char *const functionBodyNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(TO_FLOAT_SIGNED):",
            "backend_aot_write_c_direct_to_float_signed(file, destinationSlot, operandA1);",
            "case ZR_INSTRUCTION_ENUM(TO_FLOAT_UNSIGNED):",
            "backend_aot_write_c_direct_to_float_unsigned(file, destinationSlot, operandA1);",
            "case ZR_INSTRUCTION_ENUM(TO_INT_FLOAT):",
            "backend_aot_write_c_direct_to_int_float(file, destinationSlot, operandA1);",
            "case ZR_INSTRUCTION_ENUM(TO_INT_UNSIGNED):",
            "backend_aot_write_c_direct_to_int_unsigned(file, destinationSlot, operandA1);",
            "case ZR_INSTRUCTION_ENUM(TO_UINT_FLOAT):",
            "backend_aot_write_c_direct_to_uint_float(file, destinationSlot, operandA1);",
            "case ZR_INSTRUCTION_ENUM(TO_UINT_SIGNED):",
            "backend_aot_write_c_direct_to_uint_signed(file, destinationSlot, operandA1);",
    };
    static const char *const scalarConversionNeedles[] = {
            "#include \"backend_aot/backend_aot_c_scalar_locals.h\"",
            "backend_aot_try_write_c_scalar_conversion(FILE *file,",
            "backend_aot_write_c_scalar_to_u64(FILE *file,",
            "const SZrAotExecIrFunction *functionIr",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, sourceSlot)",
            "backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_u64_slot(functionIr, sourceSlot)",
            "backend_aot_c_scalar_locals_has_u64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_f64_slot(functionIr, sourceSlot)",
            "backend_aot_c_scalar_locals_has_f64_slot(functionIr, destinationSlot)",
            "backend_aot_c_scalar_locals_has_bool_slot(functionIr, sourceSlot)",
            "backend_aot_c_scalar_locals_bool_written_before(functionIr, sourceSlot, execInstructionIndex)",
            "zr_aot_f%u = zr_aot_source->value.nativeObject.nativeDouble;",
            "zr_aot_s_result = (TZrInt64)zr_aot_f%u;",
            "zr_aot_s%u = zr_aot_source->value.nativeObject.nativeInt64;",
            "zr_aot_u%u = zr_aot_source->value.nativeObject.nativeUInt64;",
            "zr_aot_s_result = zr_aot_b%u ? (TZrInt64)1 : (TZrInt64)0;",
            "zr_aot_u%u = zr_aot_b%u ? (TZrUInt64)1u : (TZrUInt64)0u;",
            "zr_aot_f%u = zr_aot_b%u ? (TZrFloat64)1.0 : (TZrFloat64)0.0;",
            "zr_aot_u_result = zr_aot_u%u;",
            "zr_aot_u_result = (TZrUInt64)zr_aot_s%u;",
            "zr_aot_u_result = (TZrUInt64)zr_aot_f%u;",
            "zr_aot_s_result = (TZrInt64)zr_aot_u%u;",
            "zr_aot_f_result = (TZrFloat64)zr_aot_s%u;",
            "zr_aot_f_result = (TZrFloat64)zr_aot_u%u;",
            "zr_aot_s%u = zr_aot_s_result;",
            "zr_aot_u%u = zr_aot_u_result;",
            "zr_aot_f%u = zr_aot_f_result;",
    };
    char *emitterHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *typedConversionLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_typed_conversion.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");
    char *scalarConversionText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_scalar_conversion.c");

    TEST_ASSERT_NOT_NULL(emitterHeaderText);
    TEST_ASSERT_NOT_NULL(typedConversionLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);
    TEST_ASSERT_NOT_NULL(scalarConversionText);

    assert_text_contains_all(emitterHeaderText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(typedConversionLoweringText, sourceNeedles, ARRAY_COUNT(sourceNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_all(scalarConversionText, scalarConversionNeedles, ARRAY_COUNT(scalarConversionNeedles));

    free(emitterHeaderText);
    free(typedConversionLoweringText);
    free(functionBodyText);
    free(scalarConversionText);
}

/* 检查标量局部变量声明与初始化代码由对应模块生成。 */
static void test_aot_c_source_emits_typed_scalar_local_declarations(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_scalar_locals(",
            "backend_aot_c_scalar_locals_has_bool_slot(",
            "backend_aot_c_scalar_locals_has_f64_slot(",
            "backend_aot_c_scalar_locals_has_u64_slot(",
            "const SZrAotExecIrFunction *functionIr",
    };
    static const char *const referenceLocalsHeaderNeedles[] = {
            "backend_aot_c_reference_locals_has_locals(",
            "backend_aot_write_c_reference_local_structs(",
            "backend_aot_write_c_reference_local_root_maps(",
            "backend_aot_write_c_reference_locals(",
            "backend_aot_write_c_reference_local_root_frame_declaration(",
            "backend_aot_write_c_reference_local_root_frame_push(",
            "backend_aot_write_c_reference_local_root_frame_cleanup(",
            "const SZrAotFunctionTable *table",
            "const SZrAotExecIrFunction *functionIr",
    };
    static const char *const sourceNeedles[] = {
            "ZR_AOT_SCALAR_LOCAL_KIND_BOOL",
            "ZR_AOT_SCALAR_LOCAL_KIND_I64",
            "ZR_AOT_SCALAR_LOCAL_KIND_U64",
            "ZR_AOT_SCALAR_LOCAL_KIND_F64",
            "ZR_AOT_SCALAR_LOCAL_KIND_BOOL = 1u << 0",
            "backend_aot_c_scalar_locals_record_slot_changed(",
            "nextKind = (EZrAotScalarLocalKind)(previousKind | kind);",
            "slotKinds[slot] = nextKind;",
            "(kind & ZR_AOT_SCALAR_LOCAL_KIND_I64) != 0",
            "(kind & expectedKind) == expectedKind",
            "backend_aot_c_scalar_locals_record_typed_locals(",
            "backend_aot_c_scalar_locals_record_semir(",
            "backend_aot_c_scalar_locals_kind_from_result_opcode(",
            "backend_aot_c_scalar_locals_record_result_destinations(",
            "backend_aot_c_scalar_locals_instruction_is_stack_copy(",
            "backend_aot_c_scalar_locals_record_stack_copy_destinations(",
            "function->typedLocalBindings",
            "function->semIrInstructions",
            "case ZR_INSTRUCTION_OP_GET_STACK:",
            "case ZR_INSTRUCTION_OP_SET_STACK:",
            "backend_aot_c_scalar_locals_kind_from_stack_copy_destination_consumers(",
            "backend_aot_c_scalar_locals_stack_copy_operand_consumer_kind(",
            "sourceKind = backend_aot_c_scalar_locals_semir_kind_for_exec_destination(",
            "sourceKind = slotKinds[sourceSlot];",
            "narrowedKind = (EZrAotScalarLocalKind)(sourceKind & consumerKind);",
            "case ZR_INSTRUCTION_OP_TO_INT:",
            "return candidateKind;",
            "case ZR_INSTRUCTION_OP_TO_INT_UNSIGNED:",
            "return ZR_AOT_SCALAR_LOCAL_KIND_U64;",
            "backend_aot_c_scalar_locals_record_slot(slotKinds, slotCount, destinationSlot, sourceKind);",
            "backend_aot_c_scalar_locals_compute_block_entry_state(",
            "EZrAotScalarLocalKind *blockInKinds;",
            "EZrAotScalarLocalKind *blockOutKinds;",
            "mergedKinds[slotIndex] & predecessorOut[slotIndex]",
            "/* zr_aot_scalar_locals_begin */",
            "TZrBool zr_aot_b%u = ZR_FALSE;",
            "TZrInt64 zr_aot_s%u = (TZrInt64)0;",
            "TZrUInt64 zr_aot_u%u = (TZrUInt64)0u;",
            "TZrFloat64 zr_aot_f%u = 0.0;",
            "/* zr_aot_scalar_locals_end */",
    };
    static const char *const referenceLocalsSourceNeedles[] = {
            "backend_aot_c_reference_locals_instruction_writes_reference(",
            "case ZR_INSTRUCTION_ENUM(TO_STRING):",
            "case ZR_INSTRUCTION_ENUM(TO_OBJECT):",
            "typedef struct SZrAotReferenceLocals_%u {",
            "SZrRawObject *o%u;",
            "} SZrAotReferenceLocals_%u;",
            "static const SZrAotGcRootSlot zr_aot_ref_root_slots_%u[] = {",
            ".frameByteOffset = (TZrUInt32)offsetof(SZrAotReferenceLocals_%u, o%u),",
            ".locationKind = (TZrUInt8)ZR_AOT_GC_ROOT_LOCATION_LOCAL_ADDRESS,",
            "static const SZrAotGcRootMap zr_aot_ref_root_map_%u = {",
            "SZrAotReferenceLocals_%u zr_aot_ref_locals = { ZR_NULL };",
            "SZrAotGcRootFrame zr_aot_ref_gc_root_frame;",
            "TZrBool zr_aot_has_ref_gc_root_frame = ZR_FALSE;",
            "/* zr_aot_reference_local_root_frame_push */",
            "(TZrStackValuePointer)(void *)&zr_aot_ref_locals,",
            "&zr_aot_ref_root_map_%u",
            "ZrCore_Gc_AotRootFramePop(state, &zr_aot_ref_gc_root_frame);",
    };
    static const char *const forbiddenSourceNeedles[] = {
            "ZrCore_Stack_GetValue(",
            "ZR_VALUE_FAST_SET(",
    };
    static const char *const emitterNeedles[] = {
            "#include \"backend_aot/backend_aot_c_reference_locals.h\"",
            "backend_aot_write_c_function_forward_decls(file, &functionTable);",
            "backend_aot_write_c_reference_local_structs(file, &functionTable);",
            "backend_aot_write_c_reference_local_root_maps(file, &functionTable);",
            "backend_aot_write_c_generic_monomorphization_entries(file, &functionTable, stripGeneratedSymbols);",
    };
    static const char *const functionBodyNeedles[] = {
            "#include \"backend_aot/backend_aot_c_scalar_locals.h\"",
            "#include \"backend_aot/backend_aot_c_reference_locals.h\"",
            "needsReferenceLocalRootFrame",
            "backend_aot_c_reference_locals_has_locals(functionIr)",
            "backend_aot_write_c_reference_local_root_frame_declaration(file);",
            "backend_aot_write_c_scalar_locals(file, functionIr);",
            "backend_aot_write_c_reference_locals(file, functionIr);",
            "backend_aot_write_c_reference_local_root_frame_push(file, functionIr);",
            "backend_aot_write_c_value_semir_for_function(file, state, module, functionIr, &functionIr->frameLayout);",
            "backend_aot_write_c_reference_local_root_frame_cleanup(file);",
    };
    char *scalarLocalsHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_scalar_locals.h");
    char *scalarLocalsSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_scalar_locals.c");
    char *referenceLocalsHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_reference_locals.h");
    char *referenceLocalsSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_reference_locals.c");
    char *emitterText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");

    TEST_ASSERT_NOT_NULL(scalarLocalsHeaderText);
    TEST_ASSERT_NOT_NULL(scalarLocalsSourceText);
    TEST_ASSERT_NOT_NULL(referenceLocalsHeaderText);
    TEST_ASSERT_NOT_NULL(referenceLocalsSourceText);
    TEST_ASSERT_NOT_NULL(emitterText);
    TEST_ASSERT_NOT_NULL(functionBodyText);

    assert_text_contains_all(scalarLocalsHeaderText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(scalarLocalsSourceText, sourceNeedles, ARRAY_COUNT(sourceNeedles));
    assert_text_contains_all(referenceLocalsHeaderText,
                             referenceLocalsHeaderNeedles,
                             ARRAY_COUNT(referenceLocalsHeaderNeedles));
    assert_text_contains_all(referenceLocalsSourceText,
                             referenceLocalsSourceNeedles,
                             ARRAY_COUNT(referenceLocalsSourceNeedles));
    assert_text_contains_none(scalarLocalsSourceText, forbiddenSourceNeedles, ARRAY_COUNT(forbiddenSourceNeedles));
    assert_text_contains_all(emitterText, emitterNeedles, ARRAY_COUNT(emitterNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));

    free(scalarLocalsHeaderText);
    free(scalarLocalsSourceText);
    free(referenceLocalsHeaderText);
    free(referenceLocalsSourceText);
    free(emitterText);
    free(functionBodyText);
}

/* 检查值帧正常及异常退出经过 cleanup 发射路径。 */
static void test_aot_c_source_emits_value_frame_cleanup_exit(void) {
    static const char *const emitterNeedles[] = {
            "#include \\\"zr_vm_core/function.h\\\"",
            "#include \\\"zr_vm_core/exception.h\\\"",
            "#include \\\"zr_vm_core/execution_control.h\\\"",
            "#include \\\"zr_vm_core/metadata_runtime.h\\\"",
            "#include \\\"zr_vm_core/type_layout.h\\\"",
            "#define ZR_AOT_C_RETURN(expr)",
            "zr_aot_return_value = (expr);",
            "goto zr_aot_function_exit;",
            "#define ZR_AOT_C_FAIL()",
            "ZR_AOT_C_RETURN(ZrLibrary_AotRuntime_FailGeneratedFunctionAt(",
            "state, zr_aot_failure_frame, zr_aot_function_index)",
    };
    static const char *const emitterForbiddenNeedles[] = {
            "ZrCore_Debug_RunError(state,",
            "generated AOT function failed: functionIndex=%%u instructionIndex=%%u",
    };
    static const char *const cleanupHeaderNeedles[] = {
            "backend_aot_c_frame_cleanup_would_emit_for_function(",
            "SZrState *state",
            "const SZrAotExecIrFunction *functionIr",
            "backend_aot_write_c_frame_cleanup(",
            "SZrState *state",
            "const SZrAotExecIrFunction *functionIr",
    };
    static const char *const cleanupSourceNeedles[] = {
            "#include \"backend_aot/backend_aot_c_frame_cleanup.h\"",
            "backend_aot_c_frame_cleanup_resolve_layout(",
            "ZrCore_Function_ResolvePrototypeFrameTypeLayout(functionIr->function,",
            "typeLayout->dropKind != (TZrUInt8)ZR_TYPE_LAYOUT_DROP_KIND_NONE",
            "zr_aot_value_frame_drop",
            "ZrCore_MetadataRuntime_ResolveFunctionTypeLayout(frame.function",
            "zr_aot_drop_layout->dropKind != ZR_TYPE_LAYOUT_DROP_KIND_NONE",
            "ZrCore_TypeLayout_DropInlineWithRegistry(state,",
            "(TZrByte *)frame.slotBase +",
            "layout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT",
            "zr_aot_skip_drop_slot != %u",
    };
    static const char *const cleanupForbiddenNeedles[] = {
            "ZrCore_Function_ResolvePrototypeFrameTypeLayout(frame.function",
    };
    static const char *const functionBodyNeedles[] = {
            "backend_aot_write_c_begin_instruction(",
            "#include \"backend_aot/backend_aot_c_frame_cleanup.h\"",
            "if (entry->function->callBindingInstructionMap != ZR_NULL && "
            "instructionIndex < entry->function->callBindingInstructionMapLength && "
            "entry->function->callBindingInstructionMap[instructionIndex] != 0u) { "
            "backend_aot_write_c_begin_instruction(file, instructionIndex, "
            "backend_aot_c_step_flags_for_instruction(entry->function, instruction));",
            "ZrAotGeneratedFrame frame = {0};",
            "const TZrUInt32 zr_aot_function_index = %uu;",
            "const ZrAotGeneratedFrame *zr_aot_failure_frame = %s;",
            "includeFrameDescriptor ? \"&frame\" : \"ZR_NULL\"",
            "entry->flatIndex",
            "TZrInt64 zr_aot_return_value = 0;",
            "TZrBool zr_aot_frame_started = ZR_FALSE;",
            "TZrUInt32 zr_aot_skip_drop_slot = ZR_AOT_RUNTIME_RESUME_FALLTHROUGH;",
            "zr_aot_frame_started = ZR_TRUE;",
            "zr_aot_function_exit:",
            "if (zr_aot_frame_started) {",
            "return zr_aot_return_value;",
            "backend_aot_c_frame_cleanup_would_emit_for_function(state, functionIr);",
            "backend_aot_write_c_frame_cleanup(file, state, functionIr);",
            "backend_aot_write_c_publish_exports(file);",
            "backend_aot_write_c_direct_return(file, operandA1);",
            "backend_aot_try_write_c_scalar_semir_for_exec_instruction(file,",
            "backend_aot_write_c_unsupported_instruction(file,",
    };
    static const char *const controlNeedles[] = {
            "backend_aot_write_c_begin_instruction(FILE *file,",
            "zr_aot_begin_instruction",
            "SZrCallInfo *zr_aot_call_info = frame.callInfo;",
            "frame.currentInstructionIndex = %u;",
            "zr_aot_publish_all_instructions",
            "frame.observationMask & (",
            "frame.function->instructionsList + %u;",
            "ZrCore_Exception_FindSourceLine(frame.function, (TZrMemoryOffset)%u);",
            "ZrCore_Debug_Hook(state, ZR_DEBUG_HOOK_EVENT_LINE, zr_aot_source_line, 0, 0);",
            "backend_aot_write_c_unsupported_instruction(FILE *file,",
            "backend_aot_write_c_unsupported_instruction_expr(FILE *file,",
            "zr_aot_unsupported_instruction",
            "ZR_AOT_C_RETURN(ZrLibrary_AotRuntime_ReportUnsupportedInstruction(state,",
            "backend_aot_write_c_unsupported_instruction_expr(file,",
            "/* zr_aot_direct_return */",
            "ZR_AOT_C_RETURN(ZrLibrary_AotRuntime_Return(state, &frame, %u, ZR_FALSE));",
            "zr_aot_pending_return",
            "ZrLibrary_AotRuntime_SetPendingReturn(state, &frame, %u, %u, &zr_aot_next_instruction)",
            "zr_aot_pending_break",
            "ZrLibrary_AotRuntime_SetPendingBreak(state, &frame, %u, &zr_aot_next_instruction)",
            "zr_aot_pending_continue",
            "ZrLibrary_AotRuntime_SetPendingContinue(state, &frame, %u, &zr_aot_next_instruction)",
            "/* zr_aot_try_direct */",
            "ZrLibrary_AotRuntime_Try(state, &frame, %u)",
            "/* zr_aot_end_try_direct */",
            "ZrLibrary_AotRuntime_EndTry(state, &frame, %u)",
            "/* zr_aot_throw_direct */",
            "ZrLibrary_AotRuntime_Throw(state, &frame, %u, &zr_aot_next_instruction)",
            "if (zr_aot_next_instruction != ZR_AOT_RUNTIME_RESUME_FALLTHROUGH)",
            "/* zr_aot_catch_direct */",
            "ZrLibrary_AotRuntime_Catch(state, &frame, %u)",
            "/* zr_aot_end_finally_direct */",
            "ZrLibrary_AotRuntime_EndFinally(state, &frame, %u, &zr_aot_next_instruction)",
    };
    static const char *const exportNeedles[] = {
            "backend_aot_write_c_publish_exports(FILE *file)",
            "/* zr_aot_publish_exports_boundary */",
            "ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_PublishModuleExports(state, &frame));",
    };
    static const char *const valueSemirNeedles[] = {
            "ZrLibrary_AotRuntime_ReturnInlineStruct(state,",
            "&zr_aot_skip_drop_slot",
            "ZR_AOT_C_RETURN(1);",
    };
    static const char *const forbiddenEmitterNeedles[] = {
            "#define ZR_AOT_C_FAIL() return",
    };
    static const char *const forbiddenGeneratedReturnNeedles[] = {
            "\"    return ZrLibrary_AotRuntime_ReportUnsupportedInstruction",
            "\"    return ZrLibrary_AotRuntime_Return",
            "\"        return 1;\\n\"",
    };
    static const char *const forbiddenFunctionBodyNeedles[] = {
            "publishExports || entry->function->exceptionHandlerCount > 0",
            "ZrLibrary_AotRuntime_Return(state, &frame, %u, %s)",
            "ZrLibrary_AotRuntime_Return(state, &frame, %u, ZR_TRUE)",
    };
    static const char *const forbiddenUnsupportedNeedles[] = {
            "ZrLibrary_AotRuntime_BeginInstruction(state, &frame",
            "const TZrUInt32 zr_aot_instruction_index = %s;",
            "const TZrUInt32 zr_aot_opcode = %s;",
            "ZrCore_Debug_RunError(state, \"unsupported AOT instruction\");",
            "SZrTypeValue *zr_aot_pending_value = ZR_NULL;",
            "execution_set_pending_control(state,",
            "execution_resume_pending_via_outer_finally(state, &zr_aot_call_info)",
            "execution_jump_to_instruction_offset(state,",
            "state->pendingControl.targetInstructionOffset",
            "zr_aot_next_instruction = (TZrUInt32)(zr_aot_call_info->context.context.programCounter - frame.function->instructionsList);",
            "execution_push_exception_handler(state, zr_aot_call_info",
            "generated AOT TRY failed to push exception handler",
            "generated AOT END_TRY has invalid handler index",
            "handlerInfo = &frame.function->exceptionHandlerList[%u];",
            "handlerState->phase = ZR_VM_EXCEPTION_HANDLER_PHASE_FINALLY;",
            "SZrCallInfo *resumeCallInfo;",
            "SZrVmExceptionHandlerState *handlerState;",
            "TZrStackValuePointer targetSlot;",
            "switch (state->pendingControl.kind)",
            "generated AOT END_FINALLY is missing call frame",
            "ZrCore_Value_Copy(state, &targetSlot->value, &state->pendingControl.value);",
            "ZrCore_Exception_NormalizeStatus(state, ZR_THREAD_STATUS_EXCEPTION_ERROR)",
            "SZrTypeValue *zr_aot_destination;",
            "generated AOT CATCH has invalid destination slot",
            "ZrCore_Value_Copy(state, zr_aot_destination, &state->currentException);",
            "ZrCore_Exception_ClearCurrent(state);",
            "ZrCore_Value_ResetAsNull(zr_aot_destination);",
            "SZrTypeValue *zr_aot_source_value;",
            "SZrTypeValue zr_aot_payload;",
            "ZrCore_Exception_NormalizeThrownValue(state,",
            "generated AOT THROW has invalid payload slot",
            "generated AOT THROW has missing payload value",
            "generated AOT THROW failed to normalize exception",
    };
    static const char *const forbiddenControlNeedles[] = {
            "backend_aot_write_c_publish_exports(FILE *file)",
            "ZrLibrary_AotRuntime_MaterializeModuleExportValue(state, &frame, zr_aot_export_value, &zr_aot_published_value)",
            "TZrStackValuePointer zr_aot_result_slot;",
            "SZrTypeValue *zr_aot_result_value;",
            "SZrTypeValue *zr_aot_caller_result_value;",
            "zr_aot_caller_result_value = &zr_aot_call_info->functionBase.valuePointer->value;",
            "execution_discard_exception_handlers_for_callinfo(state, zr_aot_call_info);",
            "ZrCore_Function_ApplyReturnEscape(state, frame.function, %u, zr_aot_result_value);",
            "ZrCore_Function_TryCopyInlineConstructorReceiverBack(state, zr_aot_call_info);",
            "ZrCore_Value_Copy(state,\n                              zr_aot_caller_result_value,",
    };
    static const char *const forbiddenExportNeedles[] = {
            "ZrLibrary_AotRuntime_MaterializeModuleExportValue(state, &frame, zr_aot_export_value, &zr_aot_published_value)",
            "/* zr_aot_publish_exports_direct */",
            "frame.module == ZR_NULL || frame.moduleExecuted == ZR_NULL",
            "TZrStackValuePointer zr_aot_exported_values_top = frame.slotBase + frame.function->stackSize;",
            "const SZrFunctionExportedVariable *zr_aot_export = &frame.function->exportedVariables[zr_aot_export_index];",
            "ZrCore_Value_Copy(state, &zr_aot_published_value, zr_aot_export_value);",
            "SZrClosureNative *zr_aot_export_closure = ZrCore_ClosureNative_New(state, 0);",
            "ZrCore_Closure_FindOrCreateValue(state, frame.slotBase + zr_aot_closure_variable->index);",
            "ZrCore_Module_AddPubExport(state, frame.module, zr_aot_export->name, &zr_aot_published_value);",
            "*frame.moduleExecuted = ZR_TRUE;",
    };
    char *emitterText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.c");
    char *cleanupHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_frame_cleanup.h");
    char *cleanupSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_frame_cleanup.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");
    char *controlText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_control.c");
    char *exportText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_exports.c");
    char *valueSemirCallText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_value_semir_calls.c");

    TEST_ASSERT_NOT_NULL(emitterText);
    TEST_ASSERT_NOT_NULL(cleanupHeaderText);
    TEST_ASSERT_NOT_NULL(cleanupSourceText);
    TEST_ASSERT_NOT_NULL(functionBodyText);
    TEST_ASSERT_NOT_NULL(controlText);
    TEST_ASSERT_NOT_NULL(exportText);
    TEST_ASSERT_NOT_NULL(valueSemirCallText);

    assert_text_contains_all(emitterText, emitterNeedles, ARRAY_COUNT(emitterNeedles));
    assert_text_contains_none(emitterText, emitterForbiddenNeedles, ARRAY_COUNT(emitterForbiddenNeedles));
    assert_text_contains_all(cleanupHeaderText, cleanupHeaderNeedles, ARRAY_COUNT(cleanupHeaderNeedles));
    assert_text_contains_all(cleanupSourceText, cleanupSourceNeedles, ARRAY_COUNT(cleanupSourceNeedles));
    assert_text_contains_none(cleanupSourceText, cleanupForbiddenNeedles, ARRAY_COUNT(cleanupForbiddenNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_all(controlText, controlNeedles, ARRAY_COUNT(controlNeedles));
    assert_text_contains_all(exportText, exportNeedles, ARRAY_COUNT(exportNeedles));
    assert_text_contains_all(valueSemirCallText, valueSemirNeedles, ARRAY_COUNT(valueSemirNeedles));
    assert_text_contains_none(emitterText, forbiddenEmitterNeedles, ARRAY_COUNT(forbiddenEmitterNeedles));
    assert_text_contains_none(functionBodyText,
                              forbiddenGeneratedReturnNeedles,
                              ARRAY_COUNT(forbiddenGeneratedReturnNeedles));
    assert_text_contains_none(functionBodyText,
                              forbiddenFunctionBodyNeedles,
                              ARRAY_COUNT(forbiddenFunctionBodyNeedles));
    assert_text_contains_none(functionBodyText,
                              forbiddenUnsupportedNeedles,
                              ARRAY_COUNT(forbiddenUnsupportedNeedles));
    assert_text_contains_none(controlText, forbiddenControlNeedles, ARRAY_COUNT(forbiddenControlNeedles));
    assert_text_contains_none(exportText, forbiddenExportNeedles, ARRAY_COUNT(forbiddenExportNeedles));
    assert_text_contains_none(controlText, forbiddenGeneratedReturnNeedles, ARRAY_COUNT(forbiddenGeneratedReturnNeedles));
    assert_text_contains_none(controlText, forbiddenUnsupportedNeedles, ARRAY_COUNT(forbiddenUnsupportedNeedles));
    assert_text_contains_none(valueSemirCallText,
                              forbiddenGeneratedReturnNeedles,
                              ARRAY_COUNT(forbiddenGeneratedReturnNeedles));

    free(emitterText);
    free(cleanupHeaderText);
    free(cleanupSourceText);
    free(functionBodyText);
    free(controlText);
    free(exportText);
    free(valueSemirCallText);
}

/* 核对 ZRP 元数据大小统计与二进制布局的源码职责分离。 */
static void test_aot_c_source_separates_zrp_metadata_size_accounting(void) {
    static const char *const emitterNeedles[] = {
            "#include \"backend_aot/backend_aot_c_zrp_metadata_prune.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_size.h\"",
            "SZrAotCEmbeddedZrpMetadata embeddedZrpMetadata;",
            "backend_aot_collect_zrp_metadata_size_stats(options, &zrpMetadataSizeBeforeStripping);",
            "backend_aot_c_prepare_embedded_zrp_metadata(options,",
            "backend_aot_collect_zrp_metadata_size_stats_from_blob(embeddedZrpMetadata.blob,",
            "backend_aot_write_code_stripping_zrp_metadata_size_deltas(file,",
            "descriptor.embeddedModuleBlobLength = %llu",
            "embeddedZrpMetadata.length",
            "backend_aot_write_embedded_blob_c(file,",
            "backend_aot_c_release_embedded_zrp_metadata(&embeddedZrpMetadata);",
            "backend_aot_write_zrp_metadata_size_stats(file, &zrpMetadataSizeAfterStripping);",
    };
    static const char *const emitterForbiddenNeedles[] = {
            "#include \"zr_vm_core/zrp_metadata.h\"",
            "ZrCore_ZrpMetadata_ReadHeader(",
            "static unsigned long long backend_aot_zrp_section_bytes(",
            "static void backend_aot_collect_zrp_metadata_size_stats(",
            "static void backend_aot_write_zrp_metadata_size_stats(",
            "static void backend_aot_write_code_stripping_zrp_metadata_size_deltas(",
    };
    static const char *const metadataHeaderNeedles[] = {
            "ZR_VM_PARSER_BACKEND_AOT_C_ZRP_METADATA_SIZE_H",
            "typedef struct SZrAotZrpMetadataSizeStats",
            "backend_aot_collect_zrp_metadata_size_stats(",
            "backend_aot_collect_zrp_metadata_size_stats_from_blob(",
            "backend_aot_write_zrp_metadata_size_stats(",
            "backend_aot_write_code_stripping_zrp_metadata_size_deltas(",
    };
    static const char *const metadataSourceNeedles[] = {
            "#include \"backend_aot/backend_aot_c_zrp_metadata_size.h\"",
            "#include \"zr_vm_core/zrp_metadata.h\"",
            "ZrCore_ZrpMetadata_ReadHeader(",
            "backend_aot_zrp_section_bytes(",
            "backend_aot_collect_zrp_metadata_size_stats(",
            "backend_aot_collect_zrp_metadata_size_stats_from_blob(",
            "backend_aot_write_zrp_metadata_size_stats(",
            "backend_aot_write_code_stripping_zrp_metadata_size_deltas(",
            "code_stripping.%sBefore",
            "zrpMetadataSectionBytes.methodDefs",
            "zrpMetadataSectionCounts.methodDefs",
            "aot_size.%s",
    };
    static const char *const pruneHeaderNeedles[] = {
            "ZR_VM_PARSER_BACKEND_AOT_C_ZRP_METADATA_PRUNE_H",
            "typedef struct SZrAotCEmbeddedZrpMetadata",
            "const TZrByte *blob;",
            "TZrSize length;",
            "TZrByte *ownedBlob;",
            "typedef struct SZrAotCZrpMemberTokenRemapEntry",
            "TZrMetadataToken sourceToken;",
            "TZrMetadataToken targetToken;",
            "memberTokenRemapEntries;",
            "memberTokenRemapCount;",
            "ownedMemberTokenRemapEntries;",
            "manifestExportEntries;",
            "manifestExportCount;",
            "ownedManifestExportEntries;",
            "backend_aot_c_prepare_embedded_zrp_metadata(",
            "backend_aot_c_release_embedded_zrp_metadata(",
    };
    static const char *const pruneSourceNeedles[] = {
            "#include \"backend_aot/backend_aot_c_zrp_metadata_prune.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_constant_pool.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_member_token.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_module_ref.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_remap.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_sections.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_signature.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_string_pool.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_type_def.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_type_spec.h\"",
            "#include \"zr_vm_core/zrp_metadata.h\"",
            "backend_aot_c_zrp_can_prune_method_defs(",
            "backend_aot_c_zrp_build_pruned_header(",
            "backend_aot_c_zrp_build_constant_pool_remap(",
            "backend_aot_c_zrp_build_signature_blob_remap(",
            "backend_aot_c_zrp_build_string_pool_remap(",
            "backend_aot_c_zrp_count_retained_type_defs(",
            "backend_aot_c_zrp_count_retained_type_specs(",
            "backend_aot_c_zrp_count_retained_module_refs(",
            "backend_aot_c_zrp_count_retained_token_records_for_pruning(",
            "backend_aot_c_zrp_remap_retained_token_record(",
            "backend_aot_c_zrp_copy_string_pool(",
            "backend_aot_c_zrp_copy_signature_blob_pool(",
            "backend_aot_c_zrp_copy_constant_pool(",
            "backend_aot_c_zrp_rewrite_retained_method_spec_signature_blobs(",
            "backend_aot_c_zrp_copy_token_records(",
            "backend_aot_c_zrp_copy_type_defs(",
            "backend_aot_c_zrp_copy_method_defs(",
            "backend_aot_c_zrp_copy_field_defs(",
            "backend_aot_c_zrp_copy_generic_params(",
            "backend_aot_c_zrp_copy_generic_param_constraints(",
            "backend_aot_c_zrp_remap_type_spec_token(&row.constraintTypeToken,",
            "backend_aot_c_zrp_copy_type_specs(",
            "backend_aot_c_zrp_copy_method_specs(",
            "backend_aot_c_zrp_copy_module_refs(",
            "backend_aot_c_zrp_copy_section_if_needed(",
            "backend_aot_c_zrp_member_token_remap_build(",
            "backend_aot_c_zrp_member_token_remap_destroy(metadata);",
            "backend_aot_c_zrp_manifest_export_table_destroy(metadata);",
            "!backend_aot_c_prune_method_def_metadata_blob(options, functionTable, outMetadata))",
            "backend_aot_c_release_embedded_zrp_metadata(outMetadata);",
            "ZrCore_ZrpMetadata_WriteHeader(",
            "malloc(prunedLength)",
            "free(metadata->ownedBlob);",
    };
    static const char *const remapHeaderNeedles[] = {
            "ZR_VM_PARSER_BACKEND_AOT_C_ZRP_METADATA_REMAP_H",
            "backend_aot_c_zrp_method_def_row_is_retained(",
            "backend_aot_c_zrp_count_retained_method_defs(",
            "backend_aot_c_zrp_compacted_method_def_token(",
            "backend_aot_c_zrp_compacted_field_def_token(",
            "backend_aot_c_zrp_remap_token_record(",
            "backend_aot_c_zrp_remap_retained_token_record(",
            "backend_aot_c_zrp_remap_export_member_token(",
            "backend_aot_c_zrp_remap_retained_export_member_token(",
            "backend_aot_c_zrp_count_retained_token_records(",
            "backend_aot_c_zrp_remap_method_spec_row(",
            "backend_aot_c_zrp_count_retained_method_specs(",
            "backend_aot_c_zrp_remap_generic_param_owner_token(",
            "backend_aot_c_zrp_generic_param_row_is_retained(",
            "backend_aot_c_zrp_count_retained_generic_params(",
            "backend_aot_c_zrp_remap_generic_param_constraint_row(",
            "backend_aot_c_zrp_count_retained_generic_param_constraints(",
            "backend_aot_c_zrp_adjust_generic_param_range(",
            "backend_aot_c_zrp_adjust_generic_param_constraint_range(",
            "backend_aot_c_zrp_adjust_type_def_method_range(",
    };
    static const char *const remapSourceNeedles[] = {
            "#include \"backend_aot/backend_aot_c_zrp_metadata_remap.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_type_def.h\"",
            "#include \"backend_aot/backend_aot_internal.h\"",
            "backend_aot_c_function_table_contains_flat_index(",
            "backend_aot_c_zrp_find_field_def_index_for_token(",
            "backend_aot_c_zrp_retained_method_def_count_matches(",
            "actualRetainedMethodDefCount == retainedMethodDefCount",
            "backend_aot_c_zrp_remap_member_def_token(",
            "backend_aot_c_zrp_remap_retained_member_def_token(",
            "backend_aot_c_zrp_field_def_row_is_retained(",
            "backend_aot_c_zrp_compacted_retained_field_def_token(",
            "backend_aot_c_zrp_remap_export_member_token(",
            "backend_aot_c_zrp_remap_retained_export_member_token(",
            "backend_aot_c_zrp_remap_method_spec_row(",
            "backend_aot_c_zrp_count_retained_method_specs(",
            "backend_aot_c_zrp_remap_generic_param_owner_token(",
            "backend_aot_c_zrp_count_retained_generic_params(",
            "backend_aot_c_zrp_compacted_generic_param_index(",
            "backend_aot_c_zrp_remap_generic_param_constraint_row(",
            "backend_aot_c_zrp_count_retained_generic_param_constraints(",
            "backend_aot_c_zrp_adjust_generic_param_range(",
            "backend_aot_c_zrp_adjust_generic_param_constraint_range(",
            "backend_aot_c_zrp_remap_token_record(",
            "backend_aot_c_zrp_remap_retained_token_record(",
            "backend_aot_c_zrp_count_retained_token_records(",
            "backend_aot_c_zrp_count_retained_method_defs(",
            "backend_aot_c_zrp_adjust_type_def_method_range(",
    };
    static const char *const memberTokenHeaderNeedles[] = {
            "ZR_VM_PARSER_BACKEND_AOT_C_ZRP_METADATA_MEMBER_TOKEN_H",
            "backend_aot_c_zrp_member_token_remap_build(",
            "backend_aot_c_zrp_member_token_remap_destroy(",
            "backend_aot_c_embedded_zrp_metadata_remap_member_token(",
            "backend_aot_c_zrp_manifest_export_table_build(",
            "backend_aot_c_zrp_manifest_export_table_destroy(",
    };
    static const char *const memberTokenSourceNeedles[] = {
            "#include \"backend_aot/backend_aot_c_zrp_metadata_member_token.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_remap.h\"",
            "backend_aot_c_zrp_member_token_remap_append(",
            "ZR_METADATA_TOKEN_RID(token) != 0u",
            "!backend_aot_c_zrp_member_token_is_member_def(sourceToken)",
            "!backend_aot_c_zrp_member_token_is_member_def(targetToken)",
            "actualRetainedMethodDefCount != retainedMethodDefCount",
            "entries[index].sourceToken == sourceToken",
            "backend_aot_c_zrp_method_def_row_is_retained(",
            "backend_aot_c_zrp_compacted_method_def_token(",
            "backend_aot_c_zrp_compacted_retained_field_def_token(",
            "memberTokenRemapEntries",
            "ownedMemberTokenRemapEntries",
            "manifestExportEntries",
            "ownedManifestExportEntries",
            "ZR_AOT_MANIFEST_EXPORT_ENTRY_FLAG_HAS_TYPE_TOKEN",
            "ZR_AOT_MANIFEST_EXPORT_ENTRY_FLAG_HAS_MEMBER_TOKEN",
    };
    static const char *const sectionsHeaderNeedles[] = {
            "ZR_VM_PARSER_BACKEND_AOT_C_ZRP_METADATA_SECTIONS_H",
            "backend_aot_c_zrp_metadata_section(",
            "backend_aot_c_zrp_metadata_mutable_section(",
            "backend_aot_c_zrp_set_section_layout(",
            "backend_aot_c_zrp_copy_section_if_needed(",
    };
    static const char *const sectionsSourceNeedles[] = {
            "#include \"backend_aot/backend_aot_c_zrp_metadata_sections.h\"",
            "case ZR_ZRP_METADATA_SECTION_TOKEN_RECORDS:",
            "case ZR_ZRP_METADATA_SECTION_STRING_POOL:",
            "case ZR_ZRP_METADATA_SECTION_CONSTANT_POOL:",
            "memcpy(targetBlob + targetSection->offset",
    };
    static const char *const constantPoolHeaderNeedles[] = {
            "ZR_VM_PARSER_BACKEND_AOT_C_ZRP_METADATA_CONSTANT_POOL_H",
            "typedef struct SZrAotCZrpConstantPoolRemap",
            "backend_aot_c_zrp_constant_pool_remap_init(",
            "backend_aot_c_zrp_constant_pool_remap_destroy(",
            "backend_aot_c_zrp_constant_pool_remap_is_identity(",
            "backend_aot_c_zrp_build_constant_pool_remap(",
            "backend_aot_c_zrp_copy_constant_pool(",
            "backend_aot_c_zrp_remap_field_def_default_value_constant_pool_slice(",
    };
    static const char *const constantPoolSourceNeedles[] = {
            "#include \"backend_aot/backend_aot_c_zrp_metadata_constant_pool.h\"",
            "backend_aot_c_zrp_constant_pool_remap_add(",
            "backend_aot_c_zrp_constant_pool_remap_lookup(",
            "defaultValueConstantPoolOffset",
            "defaultValueConstantPoolLength",
            "memcpy(targetPool + entry->newOffset",
    };
    static const char *const signatureHeaderNeedles[] = {
            "ZR_VM_PARSER_BACKEND_AOT_C_ZRP_METADATA_SIGNATURE_H",
            "typedef struct SZrAotCZrpSignatureBlobRemap",
            "backend_aot_c_zrp_signature_blob_remap_init(",
            "backend_aot_c_zrp_signature_blob_remap_destroy(",
            "backend_aot_c_zrp_build_signature_blob_remap(",
            "backend_aot_c_zrp_remap_retained_signature_token(",
            "backend_aot_c_zrp_remap_retained_signature_tokens_in_record(",
            "backend_aot_c_zrp_copy_signature_blob_pool(",
            "backend_aot_c_zrp_rewrite_retained_method_spec_signature_blobs(",
            "const SZrZrpMetadataModuleRefRow *moduleRefRows,",
            "backend_aot_c_zrp_remap_signature_blob_offset(",
            "backend_aot_c_zrp_recomputed_signature_hash(",
    };
    static const char *const signatureSourceNeedles[] = {
            "#include \"backend_aot/backend_aot_c_zrp_metadata_signature.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_module_ref.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_remap.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_type_spec.h\"",
            "#include \"zr_vm_core/hash.h\"",
            "CZrAotCZrpSignatureHashV1Prefix",
            "backend_aot_c_zrp_signature_blob_remap_add(",
            "backend_aot_c_zrp_token_record_is_retained_for_signature_pruning(",
            "backend_aot_c_zrp_token_is_signature(",
            "if (tokenRecords == ZR_NULL)",
            "ZR_METADATA_TABLE_SIGNATURE",
            "ZR_METADATA_TOKEN_MAKE(ZR_METADATA_TABLE_SIGNATURE",
            "backend_aot_c_zrp_remap_module_ref_tokens_in_record(",
            "backend_aot_c_zrp_rewrite_signature_module_ref_token(",
            "backend_aot_c_zrp_remap_module_ref_token(&token,",
            "backend_aot_c_zrp_rewrite_signature_member_ref_token(",
            "backend_aot_c_zrp_remap_retained_token_record(&record,",
            "backend_aot_c_zrp_add_retained_type_spec_signature_blobs(",
            "backend_aot_c_zrp_add_retained_method_spec_signature_blobs(",
            "backend_aot_c_zrp_rewrite_method_spec_signature_blob(",
            "ZrCore_ZrpMetadata_ValidateSignatureBlob(",
            "backend_aot_c_zrp_recomputed_signature_hash(",
    };
    static const char *const stringPoolHeaderNeedles[] = {
            "ZR_VM_PARSER_BACKEND_AOT_C_ZRP_METADATA_STRING_POOL_H",
            "typedef struct SZrAotCZrpStringPoolRemap",
            "backend_aot_c_zrp_string_pool_remap_init(",
            "backend_aot_c_zrp_string_pool_remap_destroy(",
            "backend_aot_c_zrp_build_string_pool_remap(",
            "const SZrZrpMetadataManifestExportRow *manifestExportRows",
            "backend_aot_c_zrp_copy_string_pool(",
            "backend_aot_c_zrp_remap_type_def_string_offsets(",
            "backend_aot_c_zrp_remap_method_def_string_offsets(",
            "backend_aot_c_zrp_remap_module_ref_string_offsets(",
    };
    static const char *const stringPoolSourceNeedles[] = {
            "#include \"backend_aot/backend_aot_c_zrp_metadata_string_pool.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_manifest_export.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_module_ref.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_remap.h\"",
            "backend_aot_c_zrp_string_pool_slice_length(",
            "backend_aot_c_zrp_string_pool_remap_add(",
            "backend_aot_c_zrp_add_string_offset(",
            "backend_aot_c_zrp_remap_string_offset(",
            "backend_aot_c_zrp_generic_param_row_is_retained(",
            "backend_aot_c_zrp_module_ref_row_is_retained(",
            "backend_aot_c_zrp_manifest_export_row_is_retained(",
            "manifestExportRows[index].targetStringOffset",
    };
    static const char *const moduleRefHeaderNeedles[] = {
            "ZR_VM_PARSER_BACKEND_AOT_C_ZRP_METADATA_MODULE_REF_H",
            "backend_aot_c_zrp_module_ref_row_is_retained(",
            "backend_aot_c_zrp_count_retained_module_refs(",
            "backend_aot_c_zrp_compacted_module_ref_token(",
            "backend_aot_c_zrp_remap_module_ref_token(",
            "backend_aot_c_zrp_remap_module_ref_tokens_in_record(",
    };
    static const char *const moduleRefSourceNeedles[] = {
            "#include \"backend_aot/backend_aot_c_zrp_metadata_module_ref.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_remap.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_signature.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_type_spec.h\"",
            "ZR_METADATA_TABLE_ASSEMBLY_REF",
            "ZR_METADATA_SIGNATURE_NODE_ASSEMBLY_REF",
            "backend_aot_c_zrp_token_record_is_import_ref_root(",
            "backend_aot_c_zrp_retained_signature_blobs_reference_module_ref(",
            "backend_aot_c_zrp_find_module_ref_index_for_token(",
            "backend_aot_c_zrp_count_retained_module_refs_before(",
    };
    static const char *const typeDefHeaderNeedles[] = {
            "ZR_VM_PARSER_BACKEND_AOT_C_ZRP_METADATA_TYPE_DEF_H",
            "backend_aot_c_zrp_count_retained_type_defs(",
    };
    static const char *const typeDefSourceNeedles[] = {
            "#include \"backend_aot/backend_aot_c_zrp_metadata_type_def.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_remap.h\"",
            "ZR_METADATA_TABLE_TYPE_DEF",
            "backend_aot_c_zrp_token_record_references_type_def(",
            "backend_aot_c_zrp_retained_token_record_references_type_def(",
            "backend_aot_c_zrp_retained_method_def_references_type_def(",
            "backend_aot_c_zrp_type_def_row_has_retained_root(",
    };
    static const char *const typeSpecHeaderNeedles[] = {
            "ZR_VM_PARSER_BACKEND_AOT_C_ZRP_METADATA_TYPE_SPEC_H",
            "backend_aot_c_zrp_type_spec_row_is_retained(",
            "backend_aot_c_zrp_compacted_type_spec_token(",
            "backend_aot_c_zrp_remap_type_spec_token(",
            "backend_aot_c_zrp_remap_type_spec_tokens_in_record(",
            "backend_aot_c_zrp_count_retained_type_specs(",
            "backend_aot_c_zrp_copy_type_specs(",
    };
    static const char *const typeSpecSourceNeedles[] = {
            "#include \"backend_aot/backend_aot_c_zrp_metadata_type_spec.h\"",
            "#include \"backend_aot/backend_aot_c_zrp_metadata_remap.h\"",
            "ZR_METADATA_TABLE_TYPE_SPEC",
            "backend_aot_c_zrp_remap_retained_token_record(",
            "backend_aot_c_zrp_remap_generic_param_constraint_row(&constraintRow,",
            "backend_aot_c_zrp_find_type_spec_index_for_token(",
            "backend_aot_c_zrp_count_retained_type_specs_before(",
            "backend_aot_c_zrp_recomputed_signature_hash(",
    };
    char *emitterText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.c");
    char *metadataHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_size.h");
    char *metadataSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_size.c");
    char *pruneHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_prune.h");
    char *pruneSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_prune.c");
    char *remapHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_remap.h");
    char *remapSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_remap.c");
    char *memberTokenHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_member_token.h");
    char *memberTokenSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_member_token.c");
    char *sectionsHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_sections.h");
    char *sectionsSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_sections.c");
    char *constantPoolHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_constant_pool.h");
    char *constantPoolSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_constant_pool.c");
    char *signatureHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_signature.h");
    char *signatureSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_signature.c");
    char *stringPoolHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_string_pool.h");
    char *stringPoolSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_string_pool.c");
    char *moduleRefHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_module_ref.h");
    char *moduleRefSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_module_ref.c");
    char *typeDefHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_type_def.h");
    char *typeDefSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_type_def.c");
    char *typeSpecHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_type_spec.h");
    char *typeSpecSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_zrp_metadata_type_spec.c");

    TEST_ASSERT_NOT_NULL(emitterText);
    TEST_ASSERT_NOT_NULL(metadataHeaderText);
    TEST_ASSERT_NOT_NULL(metadataSourceText);
    TEST_ASSERT_NOT_NULL(pruneHeaderText);
    TEST_ASSERT_NOT_NULL(pruneSourceText);
    TEST_ASSERT_NOT_NULL(remapHeaderText);
    TEST_ASSERT_NOT_NULL(remapSourceText);
    TEST_ASSERT_NOT_NULL(memberTokenHeaderText);
    TEST_ASSERT_NOT_NULL(memberTokenSourceText);
    TEST_ASSERT_NOT_NULL(sectionsHeaderText);
    TEST_ASSERT_NOT_NULL(sectionsSourceText);
    TEST_ASSERT_NOT_NULL(constantPoolHeaderText);
    TEST_ASSERT_NOT_NULL(constantPoolSourceText);
    TEST_ASSERT_NOT_NULL(signatureHeaderText);
    TEST_ASSERT_NOT_NULL(signatureSourceText);
    TEST_ASSERT_NOT_NULL(stringPoolHeaderText);
    TEST_ASSERT_NOT_NULL(stringPoolSourceText);
    TEST_ASSERT_NOT_NULL(moduleRefHeaderText);
    TEST_ASSERT_NOT_NULL(moduleRefSourceText);
    TEST_ASSERT_NOT_NULL(typeDefHeaderText);
    TEST_ASSERT_NOT_NULL(typeDefSourceText);
    TEST_ASSERT_NOT_NULL(typeSpecHeaderText);
    TEST_ASSERT_NOT_NULL(typeSpecSourceText);

    assert_text_contains_all(emitterText, emitterNeedles, ARRAY_COUNT(emitterNeedles));
    assert_text_contains_none(emitterText, emitterForbiddenNeedles, ARRAY_COUNT(emitterForbiddenNeedles));
    assert_text_contains_all(metadataHeaderText, metadataHeaderNeedles, ARRAY_COUNT(metadataHeaderNeedles));
    assert_text_contains_all(metadataSourceText, metadataSourceNeedles, ARRAY_COUNT(metadataSourceNeedles));
    assert_text_contains_all(pruneHeaderText, pruneHeaderNeedles, ARRAY_COUNT(pruneHeaderNeedles));
    assert_text_contains_all(pruneSourceText, pruneSourceNeedles, ARRAY_COUNT(pruneSourceNeedles));
    assert_text_contains_all(remapHeaderText, remapHeaderNeedles, ARRAY_COUNT(remapHeaderNeedles));
    assert_text_contains_all(remapSourceText, remapSourceNeedles, ARRAY_COUNT(remapSourceNeedles));
    assert_text_contains_all(memberTokenHeaderText,
                             memberTokenHeaderNeedles,
                             ARRAY_COUNT(memberTokenHeaderNeedles));
    assert_text_contains_all(memberTokenSourceText,
                             memberTokenSourceNeedles,
                             ARRAY_COUNT(memberTokenSourceNeedles));
    assert_text_contains_all(sectionsHeaderText, sectionsHeaderNeedles, ARRAY_COUNT(sectionsHeaderNeedles));
    assert_text_contains_all(sectionsSourceText, sectionsSourceNeedles, ARRAY_COUNT(sectionsSourceNeedles));
    assert_text_contains_all(constantPoolHeaderText,
                             constantPoolHeaderNeedles,
                             ARRAY_COUNT(constantPoolHeaderNeedles));
    assert_text_contains_all(constantPoolSourceText,
                             constantPoolSourceNeedles,
                             ARRAY_COUNT(constantPoolSourceNeedles));
    assert_text_contains_all(signatureHeaderText, signatureHeaderNeedles, ARRAY_COUNT(signatureHeaderNeedles));
    assert_text_contains_all(signatureSourceText, signatureSourceNeedles, ARRAY_COUNT(signatureSourceNeedles));
    assert_text_contains_all(stringPoolHeaderText, stringPoolHeaderNeedles, ARRAY_COUNT(stringPoolHeaderNeedles));
    assert_text_contains_all(stringPoolSourceText, stringPoolSourceNeedles, ARRAY_COUNT(stringPoolSourceNeedles));
    assert_text_contains_all(moduleRefHeaderText, moduleRefHeaderNeedles, ARRAY_COUNT(moduleRefHeaderNeedles));
    assert_text_contains_all(moduleRefSourceText, moduleRefSourceNeedles, ARRAY_COUNT(moduleRefSourceNeedles));
    assert_text_contains_all(typeDefHeaderText, typeDefHeaderNeedles, ARRAY_COUNT(typeDefHeaderNeedles));
    assert_text_contains_all(typeDefSourceText, typeDefSourceNeedles, ARRAY_COUNT(typeDefSourceNeedles));
    assert_text_contains_all(typeSpecHeaderText, typeSpecHeaderNeedles, ARRAY_COUNT(typeSpecHeaderNeedles));
    assert_text_contains_all(typeSpecSourceText, typeSpecSourceNeedles, ARRAY_COUNT(typeSpecSourceNeedles));

    free(emitterText);
    free(metadataHeaderText);
    free(metadataSourceText);
    free(pruneHeaderText);
    free(pruneSourceText);
    free(remapHeaderText);
    free(remapSourceText);
    free(memberTokenHeaderText);
    free(memberTokenSourceText);
    free(sectionsHeaderText);
    free(sectionsSourceText);
    free(constantPoolHeaderText);
    free(constantPoolSourceText);
    free(signatureHeaderText);
    free(signatureSourceText);
    free(stringPoolHeaderText);
    free(stringPoolSourceText);
    free(moduleRefHeaderText);
    free(moduleRefSourceText);
    free(typeDefHeaderText);
    free(typeDefSourceText);
    free(typeSpecHeaderText);
    free(typeSpecSourceText);
}

/* 检查方法元数据输出继续累计生成字节增量。 */
static void test_aot_c_source_tracks_method_metadata_generated_byte_deltas(void) {
    static const char *const emitterNeedles[] = {
            "methodMetadataGeneratedBytesBeforeStripping",
            "methodMetadataGeneratedBytesAfterStripping",
            "methodMetadataGeneratedBytesRemovedByStripping",
            "TZrUInt8 reflectionMetadataLevel",
            "reflectionMetadataLevel = backend_aot_option_reflection_metadata_level(options);",
            "backend_aot_c_method_metadata_generated_bytes_referenced(state,",
            "reflectionMetadataLevel);",
            "metadata_policy.reflectionLevel = %u",
            "code_stripping.methodMetadataGeneratedBytesBefore = %llu",
            "code_stripping.methodMetadataGeneratedBytesAfter = %llu",
            "code_stripping.methodMetadataGeneratedBytesRemoved = %llu",
    };
    static const char *const methodMetadataHeaderNeedles[] = {
            "backend_aot_c_method_metadata_generated_bytes_referenced(",
    };
    static const char *const methodMetadataSourceNeedles[] = {
            "backend_aot_c_method_metadata_generated_bytes_referenced(",
            "tmpfile()",
            "backend_aot_c_reflection_metadata_level_name(",
            "ZR_AOT_REFLECTION_METADATA_NONE",
            "backend_aot_write_c_method_infos(scratchFile, state, table, module, reflectionMetadataLevel);",
    };
    char *emitterText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.c");
    char *methodMetadataHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_method_metadata.h");
    char *methodMetadataSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_method_metadata.c");

    TEST_ASSERT_NOT_NULL(emitterText);
    TEST_ASSERT_NOT_NULL(methodMetadataHeaderText);
    TEST_ASSERT_NOT_NULL(methodMetadataSourceText);

    assert_text_contains_all(emitterText, emitterNeedles, ARRAY_COUNT(emitterNeedles));
    assert_text_contains_all(methodMetadataHeaderText,
                             methodMetadataHeaderNeedles,
                             ARRAY_COUNT(methodMetadataHeaderNeedles));
    assert_text_contains_all(methodMetadataSourceText,
                             methodMetadataSourceNeedles,
                             ARRAY_COUNT(methodMetadataSourceNeedles));

    free(emitterText);
    free(methodMetadataHeaderText);
    free(methodMetadataSourceText);
}

/* 核对生成 ABI 头文件的公开接口与内部引用边界。 */
static void test_aot_c_generated_abi_header_is_public(void) {
    static const char *const abiHeaderNeedles[] = {
            "ZR_VM_COMMON_ZR_AOT_ABI_H",
            "ZR_VM_AOT_ABI_VERSION",
            "EZrAotBackendKind",
            "ZR_AOT_BACKEND_KIND_C",
            "ZR_AOT_BACKEND_KIND_LLVM",
            "EZrAotInputKind",
            "ZR_AOT_INPUT_KIND_SOURCE",
            "ZR_AOT_INPUT_KIND_BINARY",
            "FZrAotEntryThunk",
            "EZrAotGenericSlotKind",
            "ZR_AOT_GENERIC_SLOT_TYPE_LAYOUT",
            "ZR_AOT_GENERIC_SLOT_METHOD",
            "ZR_AOT_GENERIC_SLOT_SIZEOF",
            "SZrAotGenericSlot",
            "SZrAotGenericResolvedSlot",
            "SZrAotGenericDictionary",
            "SZrAotMethodInfo",
            "const SZrAotGenericDictionary *genericDictionary;",
            "SZrAotCodeRegistration",
            "const FZrAotEntryThunk *functionPointers;",
            "const FZrAotReflectionInvoker *invokers;",
            "TZrUInt32 invokerCount;",
            "const SZrAotCodeRegistration *codeRegistration;",
            "const SZrAotMethodInfo *const *methodInfos;",
            "TZrUInt32 methodInfoCount;",
            "const TZrUInt32 *methodTokens;",
            "TZrUInt32 methodTokenCount;",
            "SZrAotMemberTokenRemap",
            "TZrUInt32 sourceToken;",
            "TZrUInt32 targetToken;",
            "const SZrAotMemberTokenRemap *memberTokenRemaps;",
            "TZrUInt32 memberTokenRemapCount;",
            "ZR_AOT_MANIFEST_EXPORT_ENTRY_KIND_TYPE",
            "ZR_AOT_MANIFEST_EXPORT_ENTRY_KIND_METHOD",
            "ZR_AOT_MANIFEST_EXPORT_ENTRY_KIND_FIELD",
            "ZR_AOT_MANIFEST_EXPORT_ENTRY_FLAG_HAS_TYPE_TOKEN",
            "ZR_AOT_MANIFEST_EXPORT_ENTRY_FLAG_HAS_MEMBER_TOKEN",
            "SZrAotManifestExportEntry",
            "TZrUInt32 kind;",
            "TZrUInt32 flags;",
            "const TZrChar *target;",
            "TZrUInt32 typeToken;",
            "TZrUInt32 memberToken;",
            "const SZrAotManifestExportEntry *manifestExports;",
            "TZrUInt32 manifestExportCount;",
            "const struct SZrTypeLayout *const *typeLayouts;",
            "TZrUInt32 typeLayoutCount;",
            "const TZrUInt32 *typeLayoutTokens;",
            "TZrUInt32 typeLayoutTokenCount;",
            "SZrAotGcDescriptor",
            "const SZrAotGcDescriptor *const *gcDescriptors;",
            "TZrUInt32 gcDescriptorCount;",
            "ZrAotCompiledModule",
            "FZrVmGetAotCompiledModule",
            "ZR_VM_AOT_EXPORT",
    };
    static const char *const emitterNeedles[] = {
            "#include \"zr_vm_common/zr_aot_abi.h\"",
            "static const SZrAotCodeRegistration zr_aot_code_registration",
            "static const ZrAotCompiledModule zr_aot_module",
            ".codeRegistration = &zr_aot_code_registration,",
            "ZR_VM_AOT_EXPORT const ZrAotCompiledModule *ZrVm_GetAotCompiledModule(void)",
            "ZR_AOT_BACKEND_KIND_C",
            "ZR_VM_AOT_ABI_VERSION",
            "backend_aot_c_type_layout_index_space(state,",
            "annotationTypeLayoutRoots",
            "annotationTypeLayoutRootCount",
            "backend_aot_write_c_type_layout_registration_table(file,",
            "backend_aot_write_c_type_layout_token_table(file,",
            "embeddedZrpMetadata.blob",
            "backend_aot_write_c_method_token_table(file,\n                                           &functionTable,\n                                           &embeddedZrpMetadata,\n                                           functionIndexSpace);",
            "backend_aot_write_member_token_remap_markers(file, &embeddedZrpMetadata);",
            "backend_aot_write_member_token_remap_table(file, &embeddedZrpMetadata);",
            "backend_aot_c_zrp_manifest_export_table_build(",
            "backend_aot_write_manifest_export_table_markers(file, &embeddedZrpMetadata);",
            "backend_aot_write_manifest_export_table(file, &embeddedZrpMetadata);",
            "static const SZrAotMemberTokenRemap zr_aot_member_token_remaps[]",
            "static const SZrAotManifestExportEntry zr_aot_manifest_exports[]",
            "code_stripping.memberTokenRemaps = %u",
            "manifest.exportTableEntries = %u",
            ".methodTokens = zr_aot_method_tokens,",
            ".methodTokenCount = %u,",
            ".memberTokenRemaps = %s,",
            ".memberTokenRemapCount = %uu,",
            ".manifestExports = %s,",
            ".manifestExportCount = %uu,",
            ".typeLayouts = ",
            ".typeLayoutCount = %u,",
            ".typeLayoutTokens = ",
            ".typeLayoutTokenCount = %u,",
            "backend_aot_write_c_generic_dictionary_macros(file);",
            "TZrBool stripGeneratedSymbols;",
            "stripGeneratedSymbols = backend_aot_option_strip_generated_symbols(options);",
            "/* symbol_stripping.generatedSymbols = %u */",
            "backend_aot_write_c_generic_monomorphization_entries(file, &functionTable, stripGeneratedSymbols);",
            "backend_aot_write_c_generic_sharing_entries(file, &functionTable, stripGeneratedSymbols);",
    };
    static const char *const runtimeNeedles[] = {
            "#include \"zr_vm_core/metadata_token.h\"",
            "descriptor->codeRegistration->memberTokenRemaps != descriptor->memberTokenRemaps",
            "descriptor->codeRegistration->memberTokenRemapCount != descriptor->memberTokenRemapCount",
            "descriptor->codeRegistration->manifestExports != descriptor->manifestExports",
            "descriptor->codeRegistration->manifestExportCount != descriptor->manifestExportCount",
            "member token remap table mismatch",
            "manifest export table mismatch",
            "aot_runtime_member_token_remap_entry_is_valid(",
            "aot_runtime_manifest_export_entry_is_valid(",
            "ZR_METADATA_TOKEN_TABLE(entry->sourceToken) != ZR_METADATA_TABLE_MEMBER_DEF",
            "ZR_METADATA_TOKEN_TABLE(entry->targetToken) != ZR_METADATA_TABLE_MEMBER_DEF",
            "ZR_METADATA_TOKEN_RID(entry->sourceToken) == 0u",
            "ZR_METADATA_TOKEN_RID(entry->targetToken) == 0u",
            "ZR_AOT_MANIFEST_EXPORT_ENTRY_FLAG_KNOWN_MASK",
            "aot_runtime_metadata_token_is_type_def(entry->typeToken)",
            "aot_runtime_metadata_token_is_member_def(entry->memberToken)",
            "manifest export entry invalid",
            "member token remap entry invalid",
            "previousIndex < index",
            "previous->sourceToken == entry->sourceToken",
            "member token remap duplicate sourceToken",
            "previous->targetToken == entry->targetToken",
            "member token remap duplicate targetToken",
    };
    char *abiHeaderText = read_repo_text_file_owned("zr_vm_common/include/zr_vm_common/zr_aot_abi.h");
    char *emitterText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.c");
    char *runtimeText = read_repo_text_file_owned("zr_vm_library/src/zr_vm_library/aot_runtime/aot_runtime.c");
    char *aotRuntimeText = read_repo_text_file_owned(
            "zr_vm_aot/zr_vm_library/src/zr_vm_library/aot_runtime.c");

    TEST_ASSERT_NOT_NULL(abiHeaderText);
    TEST_ASSERT_NOT_NULL(emitterText);
    TEST_ASSERT_NOT_NULL(runtimeText);
    TEST_ASSERT_NOT_NULL(aotRuntimeText);

    assert_text_contains_all(abiHeaderText, abiHeaderNeedles, ARRAY_COUNT(abiHeaderNeedles));
    assert_text_contains_all(emitterText, emitterNeedles, ARRAY_COUNT(emitterNeedles));
    assert_text_contains_all(runtimeText, runtimeNeedles, ARRAY_COUNT(runtimeNeedles));
    assert_text_contains_all(aotRuntimeText, runtimeNeedles, ARRAY_COUNT(runtimeNeedles));

    free(abiHeaderText);
    free(emitterText);
    free(runtimeText);
    free(aotRuntimeText);
}

/* 检查 writer 的 C AOT 选项向外暴露并传入实际写入路径。 */
static void test_aot_c_writer_options_are_public(void) {
    static const char *const writerHeaderNeedles[] = {
            "#include \"zr_vm_common/zr_aot_abi.h\"",
            "typedef struct SZrAotWriterOptions",
            "const TZrChar *moduleName;",
            "const TZrChar *sourceHash;",
            "const TZrChar *zroHash;",
            "TZrUInt32 inputKind;",
            "const TZrChar *inputHash;",
            "const TZrByte *embeddedModuleBlob;",
            "TZrSize embeddedModuleBlobLength;",
            "TZrBool requireExecutableLowering;",
            "TZrBool stripGeneratedSymbols;",
            "TZrBool suppressRuntimeFallbackWarnings;",
            "TZrUInt32 suppressRuntimeFallbackWarningReasonMask;",
            "TZrBool suppressAnnotationWarnings;",
            "typedef struct SZrAotManifestExportDeclaration",
            "TZrBool hasTypeTokenBinding;",
            "TZrMetadataToken typeToken;",
            "TZrBool hasMemberTokenBinding;",
            "TZrMetadataToken memberToken;",
            "const SZrAotManifestExportDeclaration *manifestExportDeclarations;",
            "TZrUInt32 manifestExportDeclarationCount;",
            "ZR_AOT_RUNTIME_FALLBACK_WARNING_DYNAMIC_CALL",
            "ZrParser_Writer_WriteAotCFileWithOptions(",
            "const SZrAotWriterOptions *options",
            "ZrParser_Writer_WriteAotLlvmFileWithOptions(",
    };
    static const char *const internalHeaderNeedles[] = {
            "#include \"zr_vm_parser/writer.h\"",
            "backend_aot_option_text(const SZrAotWriterOptions *options",
            "backend_aot_option_input_kind(const SZrAotWriterOptions *options)",
            "backend_aot_option_input_hash(const SZrAotWriterOptions *options",
            "backend_aot_option_strip_generated_symbols(const SZrAotWriterOptions *options)",
            "backend_aot_option_suppress_runtime_fallback_warnings(const SZrAotWriterOptions *options)",
            "backend_aot_option_runtime_fallback_warning_suppression_mask(const SZrAotWriterOptions *options)",
            "backend_aot_option_suppress_annotation_warnings(const SZrAotWriterOptions *options)",
    };
    static const char *const emitterNeedles[] = {
            "suppressAnnotationWarnings = backend_aot_option_suppress_annotation_warnings(options);",
            "backend_aot_c_count_suppressed_annotation_warnings(state, &functionTable)",
            "trimAnnotationSuppressedCount = trimAnnotationWarningTotal;",
            "backend_aot_write_manifest_export_declarations(file, options);",
            "backend_aot_write_manifest_export_table_markers(file, &embeddedZrpMetadata);",
            "/* manifest.exports = %u */",
            "/* manifest.exportTableEntries = %u */",
            "/* manifest.export[%u].typeToken = 0x%08x */",
            "/* manifest.export[%u].memberToken = 0x%08x */",
            "/* trim_warnings.annotationSuppressedCount = %u */",
            "if (enableCodeStripping && !suppressAnnotationWarnings)",
    };
    static const char *const annotationWarningNeedles[] = {
            "\"suppressRequiresUnreferencedCodeWarning\"",
            "backend_aot_c_annotation_source_file",
            "backend_aot_exec_ir_debug_line_for_instruction",
            "sourceFile=",
            "sourceLine=%u sourceLineEnd=%u sourceColumn=%u sourceColumnEnd=%u",
            "backend_aot_c_count_suppressed_annotation_warnings",
            "scanSuppressedWarnings",
    };
    char *writerHeaderText = read_repo_text_file_owned("zr_vm_parser/include/zr_vm_parser/writer.h");
    char *internalHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_internal.h");
    char *emitterText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.c");
    char *annotationWarningText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_annotation_warnings.c");

    TEST_ASSERT_NOT_NULL(writerHeaderText);
    TEST_ASSERT_NOT_NULL(internalHeaderText);
    TEST_ASSERT_NOT_NULL(emitterText);
    TEST_ASSERT_NOT_NULL(annotationWarningText);

    assert_text_contains_all(writerHeaderText, writerHeaderNeedles, ARRAY_COUNT(writerHeaderNeedles));
    assert_text_contains_all(internalHeaderText, internalHeaderNeedles, ARRAY_COUNT(internalHeaderNeedles));
    assert_text_contains_all(emitterText, emitterNeedles, ARRAY_COUNT(emitterNeedles));
    assert_text_contains_all(annotationWarningText, annotationWarningNeedles, ARRAY_COUNT(annotationWarningNeedles));

    free(writerHeaderText);
    free(internalHeaderText);
    free(emitterText);
    free(annotationWarningText);
}

/* 检查 DynamicDependency 方法 token 成为裁剪保留根的源码路径。 */
static void test_aot_c_dynamic_dependency_method_token_roots_are_source_guarded(void) {
    static const char *const reachabilityNeedles[] = {
            "#include \"zr_vm_core/metadata_token.h\"",
            "\"dynamicDependencyMethodToken\"",
            "\"dynamicDependencyMethodName\"",
            "\"dynamicDependencyMethodSignatureHash\"",
            "backend_aot_function_metadata_uint64_field(",
            "backend_aot_function_metadata_string_field(",
            "ZR_METADATA_TOKEN_TABLE(rawToken) != ZR_METADATA_TABLE_MEMBER_DEF",
            "backend_aot_resolve_dynamic_dependency_method_token(",
            "backend_aot_resolve_dynamic_dependency_method_name(",
            "rootFunction->typedExportedSymbols == ZR_NULL",
            "backend_aot_typed_function_symbol_matches_method_token(",
            "symbol->symbolKind != ZR_FUNCTION_TYPED_SYMBOL_FUNCTION",
            "symbol->metadataToken != methodToken",
            "ZR_METADATA_TOKEN_TABLE(symbol->metadataToken) != ZR_METADATA_TABLE_MEMBER_DEF",
            "matchedMethodTokenSymbolCount++",
            "hasDynamicDependencyMethodSignatureHash =",
            "backend_aot_typed_export_symbol_matches_name(symbol,",
            "hasMethodSignatureHash && symbol->signatureHash != methodSignatureHash",
            "symbol->signatureHash != methodSignatureHash",
            "matchedSymbolCount++",
            "symbol->callableChildIndex >= rootFunction->childFunctionLength",
            "backend_aot_find_function_table_index(table, childFunction)",
    };
    char *reachabilityText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_reachability_function_graph.c");

    TEST_ASSERT_NOT_NULL(reachabilityText);
    assert_text_contains_all(reachabilityText, reachabilityNeedles, ARRAY_COUNT(reachabilityNeedles));
    free(reachabilityText);
}

/* 检查动态依赖的类型布局根在类型元数据生成中保留。 */
static void test_aot_c_dynamic_dependency_type_layout_roots_are_source_guarded(void) {
    static const char *const emitterNeedles[] = {
            "annotationTypeLayoutRoots",
            "annotationTypeLayoutRootCount",
            "backend_aot_c_type_layout_collect_dynamic_dependency_roots(state,",
            "backend_aot_c_type_layout_count_referenced(state,",
            "backend_aot_c_type_layout_payload_bytes_referenced(state,",
            "backend_aot_c_type_layout_generated_bytes_referenced(state,",
            "code_stripping.annotationTypeLayoutRoots = %u",
            "code_stripping.annotationTypeLayoutRoot[%u] = %u",
            "backend_aot_write_c_type_layout_declarations(file,",
            "backend_aot_write_c_type_layout_gc_descriptor_table(file,",
            "backend_aot_write_c_type_layout_registration_table(file,",
            "backend_aot_write_c_type_layout_token_table(file,",
    };
    static const char *const typeLayoutHeaderNeedles[] = {
            "backend_aot_c_type_layout_collect_dynamic_dependency_roots(",
            "const TZrByte *metadataBlob",
            "TZrSize metadataBlobLength",
            "const TZrUInt32 *typeLayoutRoots",
            "TZrUInt32 typeLayoutRootCount",
    };
    static const char *const typeLayoutSourceNeedles[] = {
            "#include \"backend_aot/backend_aot_c_type_layout_metadata_roots.h\"",
            "#include \"zr_vm_core/object.h\"",
            "#include \"zr_vm_core/string.h\"",
            "\"dynamicDependencyTypeLayoutId\"",
            "\"dynamicDependencyTypeToken\"",
            "\"dynamicDependencyFieldToken\"",
            "backend_aot_c_type_layout_metadata_type_token_roots(",
            "backend_aot_c_type_layout_metadata_field_token_roots(",
            "backend_aot_c_type_layout_function_metadata_uint32_field(",
            "backend_aot_c_type_layout_append_root(",
            "backend_aot_c_type_layout_append_metadata_roots(",
            "backend_aot_c_type_layout_is_rooted(",
            "backend_aot_c_type_layout_resolve_rooted(",
            "backend_aot_c_type_layout_find_root_resolver_function(",
            "backend_aot_c_type_layout_has_frame_reference(table, typeLayoutId)",
            "backend_aot_c_type_layout_root_seen_before(typeLayoutRoots, rootIndex, typeLayoutId)",
    };
    static const char *const metadataRootSourceNeedles[] = {
            "#include \"backend_aot/backend_aot_c_type_layout_metadata_roots.h\"",
            "#include \"zr_vm_core/metadata_token.h\"",
            "#include \"zr_vm_core/zrp_metadata.h\"",
            "ZR_AOT_C_TYPE_LAYOUT_METADATA_ROOT_CAPACITY",
            "backend_aot_c_type_layout_metadata_type_token_roots(",
            "backend_aot_c_type_layout_metadata_field_token_roots(",
            "ZR_METADATA_TOKEN_TABLE(typeToken) == ZR_METADATA_TABLE_TYPE_DEF",
            "ZR_METADATA_TOKEN_TABLE(typeToken) == ZR_METADATA_TABLE_TYPE_REF",
            "ZR_METADATA_TOKEN_TABLE(typeToken) == ZR_METADATA_TABLE_TYPE_SPEC",
            "ZR_METADATA_TOKEN_TABLE(fieldToken) != ZR_METADATA_TABLE_MEMBER_DEF",
            "ZrCore_ZrpMetadata_GetSectionView(",
            "ZR_ZRP_METADATA_SECTION_TOKEN_RECORDS",
            "SZrMetadataTokenRecord",
            "record->targetMetadataToken",
            "SZrZrpMetadataTypeDefRow",
            "SZrZrpMetadataTypeSpecRow",
            "SZrZrpMetadataFieldDefRow",
            "ownerRow->typeLayoutId",
            "fieldRow->typeLayoutId",
            "fieldRowIndex - row->firstFieldDefIndex >= row->fieldDefCount",
    };
    char *emitterText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.c");
    char *typeLayoutHeaderText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_type_layouts.h");
    char *typeLayoutSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_type_layouts.c");
    char *metadataRootSourceText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_type_layout_metadata_roots.c");

    TEST_ASSERT_NOT_NULL(emitterText);
    TEST_ASSERT_NOT_NULL(typeLayoutHeaderText);
    TEST_ASSERT_NOT_NULL(typeLayoutSourceText);
    TEST_ASSERT_NOT_NULL(metadataRootSourceText);

    assert_text_contains_all(emitterText, emitterNeedles, ARRAY_COUNT(emitterNeedles));
    assert_text_contains_all(typeLayoutHeaderText,
                             typeLayoutHeaderNeedles,
                             ARRAY_COUNT(typeLayoutHeaderNeedles));
    assert_text_contains_all(typeLayoutSourceText,
                             typeLayoutSourceNeedles,
                             ARRAY_COUNT(typeLayoutSourceNeedles));
    assert_text_contains_all(metadataRootSourceText,
                             metadataRootSourceNeedles,
                             ARRAY_COUNT(metadataRootSourceNeedles));

    free(emitterText);
    free(typeLayoutHeaderText);
    free(typeLayoutSourceText);
    free(metadataRootSourceText);
}

/* 共用本文件的源码读取 helper 执行静态直调身份校验合同。 */
#include "test_aot_static_direct_call_identity_source_contract_cases.h"

/* Unity 每例初始化钩子；本套件不保留跨例状态。 */
void setUp(void) {}

/* Unity 每例收尾钩子；当前不执行自动资源回收。 */
void tearDown(void) {}

/* 注册 C AOT 源码生成形态及公开 ABI 合同用例。 */
int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_aot_c_source_lowers_value_semir_with_frame_layout);
    RUN_TEST(test_aot_c_source_lowers_primitive_constants_to_direct_value_writes);
    RUN_TEST(test_aot_c_source_lowers_legacy_int_arithmetic_to_direct_c_expressions);
    RUN_TEST(test_aot_c_source_lowers_generic_numeric_arithmetic_to_boundary_helpers);
    RUN_TEST(test_aot_c_source_lowers_generic_primitive_conversions_to_boundary_helpers);
    RUN_TEST(test_aot_c_source_parenthesizes_generic_logical_bool_sync_expressions);
    RUN_TEST(test_aot_c_source_lowers_typed_arithmetic_to_c_expressions);
    RUN_TEST(test_aot_c_source_lowers_typed_signed_load_const_arithmetic_to_c_expressions);
    RUN_TEST(test_aot_c_source_lowers_typed_signed_load_stack_const_arithmetic_to_c_expressions);
    RUN_TEST(test_aot_c_source_lowers_typed_signed_load_stack_load_const_arithmetic_to_c_expressions);
    RUN_TEST(test_aot_c_source_lowers_typed_signed_load_stack_arithmetic_to_c_expressions);
    RUN_TEST(test_aot_c_source_lowers_typed_bitwise_to_c_expressions);
    RUN_TEST(test_aot_c_source_mirrors_scalar_stack_copy_to_c_locals);
    RUN_TEST(test_aot_c_source_lowers_typed_bool_equality_to_c_expressions);
    RUN_TEST(test_aot_c_source_lowers_typed_signed_branch_to_c_comparisons);
    RUN_TEST(test_aot_c_source_lowers_typed_numeric_conversion_to_c_casts);
    RUN_TEST(test_aot_c_source_emits_typed_scalar_local_declarations);
    RUN_TEST(test_aot_c_source_emits_value_frame_cleanup_exit);
    RUN_TEST(test_aot_c_source_separates_zrp_metadata_size_accounting);
    RUN_TEST(test_aot_c_source_tracks_method_metadata_generated_byte_deltas);
    RUN_TEST(test_aot_c_generated_abi_header_is_public);
    RUN_TEST(test_aot_c_writer_options_are_public);
    RUN_TEST(test_aot_c_dynamic_dependency_method_token_roots_are_source_guarded);
    RUN_TEST(test_aot_c_dynamic_dependency_type_layout_roots_are_source_guarded);
    RUN_TEST(test_aot_static_direct_call_checks_frame_identity_before_preparation);
    RUN_TEST(test_aot_direct_core_checks_frame_identity_before_stack_growth);
    return UNITY_END();
}
