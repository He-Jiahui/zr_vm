#include "backend_aot/backend_aot_function_table.h"

#include "backend_aot/backend_aot_internal.h"
#include "backend_aot/backend_aot_reachability.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/function_identity.h"

static const SZrFunction *backend_aot_function_from_constant_value(SZrState *state, const SZrTypeValue *value) {
    return ZrCore_Closure_GetMetadataFunctionFromValue(state, value);
}

static TZrUInt32 backend_aot_count_function_graph_capacity(SZrState *state, const SZrFunction *function) {
    TZrUInt32 childIndex;
    TZrUInt32 constantIndex;
    TZrUInt32 count = ZR_AOT_COUNT_NONE;

    if (state == ZR_NULL || function == ZR_NULL) {
        return ZR_AOT_COUNT_NONE;
    }

    /* BUG: constantValueList 若含指向自身的函数值，本预扫描会无限递归并
     * 最终栈溢出；展平阶段的去重到不了。test_aot_reachability.c 已使用
     * ZrCore_Value_InitAsRawObject 构造函数常量，换成 owner 后经
     * ZrCore_Closure_GetMetadataFunctionFromValue 可解析回自身；无子函数时
     * RebindConstantFunctionValuesToChildren 不会移除该自引用。 */
    count = ZR_AOT_FUNCTION_TREE_ROOT_INDEX + 1U;
    for (constantIndex = 0; constantIndex < function->constantValueLength; constantIndex++) {
        const SZrFunction *constantFunction =
                backend_aot_function_from_constant_value(state, &function->constantValueList[constantIndex]);
        if (constantFunction != ZR_NULL) {
            count += backend_aot_count_function_graph_capacity(state, constantFunction);
        }
    }

    for (childIndex = 0; childIndex < function->childFunctionLength; childIndex++) {
        count += backend_aot_count_function_graph_capacity(state, &function->childFunctionList[childIndex]);
    }

    return count;
}

static TZrBool backend_aot_functions_equivalent(const SZrFunction *left, const SZrFunction *right) {
    return ZrCore_Function_HasSameDefinition(left, right);
}

static TZrBool backend_aot_function_table_contains(const SZrAotFunctionEntry *entries,
                                                   TZrUInt32 count,
                                                   const SZrFunction *function) {
    TZrUInt32 index;

    if (entries == ZR_NULL || function == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 0; index < count; index++) {
        if (entries[index].function == function ||
            backend_aot_functions_equivalent(entries[index].function, function)) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static void backend_aot_flatten_function_graph(SZrState *state,
                                               const SZrFunction *function,
                                               SZrAotFunctionEntry *entries,
                                               TZrUInt32 capacity,
                                               TZrUInt32 *ioIndex) {
    TZrUInt32 childIndex;
    TZrUInt32 constantIndex;

    if (state == ZR_NULL || function == ZR_NULL || entries == ZR_NULL || ioIndex == ZR_NULL) {
        return;
    }

    if (backend_aot_function_table_contains(entries, *ioIndex, function)) {
        return;
    }
    if (*ioIndex >= capacity) {
        return;
    }

    entries[*ioIndex].function = function;
    entries[*ioIndex].flatIndex = *ioIndex;
    (*ioIndex)++;

    for (constantIndex = 0; constantIndex < function->constantValueLength; constantIndex++) {
        const SZrFunction *constantFunction =
                backend_aot_function_from_constant_value(state, &function->constantValueList[constantIndex]);
        if (constantFunction != ZR_NULL) {
            backend_aot_flatten_function_graph(state, constantFunction, entries, capacity, ioIndex);
        }
    }

    for (childIndex = 0; childIndex < function->childFunctionLength; childIndex++) {
        backend_aot_flatten_function_graph(state, &function->childFunctionList[childIndex], entries, capacity, ioIndex);
    }
}

TZrBool backend_aot_build_function_table(SZrState *state,
                                         const SZrFunction *function,
                                         SZrAotFunctionTable *outTable) {
    TZrUInt32 capacity;
    TZrUInt32 writeIndex = 0;

    if (state == ZR_NULL || state->global == ZR_NULL || function == ZR_NULL || outTable == ZR_NULL) {
        return ZR_FALSE;
    }

    outTable->entries = ZR_NULL;
    outTable->count = ZR_AOT_COUNT_NONE;
    outTable->capacity = ZR_AOT_COUNT_NONE;
    outTable->indexSpace = ZR_AOT_COUNT_NONE;

    /* 先将常量里的函数值绑定到最终子函数对象，保证按定义身份去重与
     * 后续可达性扫描解析出的是同一批 SZrFunction 指针。 */
    ZrCore_Function_RebindConstantFunctionValuesToChildren((SZrFunction *)function);
    capacity = backend_aot_count_function_graph_capacity(state, function);
    if (capacity == 0) {
        return ZR_TRUE;
    }

    outTable->entries = (SZrAotFunctionEntry *)ZrCore_Memory_RawMallocWithType(
            state->global,
            sizeof(SZrAotFunctionEntry) * capacity,
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    if (outTable->entries == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrCore_Memory_RawSet(outTable->entries, 0, sizeof(SZrAotFunctionEntry) * capacity);
    backend_aot_flatten_function_graph(state, function, outTable->entries, capacity, &writeIndex);
    outTable->count = writeIndex;
    outTable->capacity = capacity;
    outTable->indexSpace = writeIndex;
    return ZR_TRUE;
}

static TZrUInt32 backend_aot_find_function_index(const SZrAotFunctionTable *table, const SZrFunction *function) {
    TZrUInt32 index;

    if (table == ZR_NULL || table->entries == ZR_NULL || function == ZR_NULL) {
        return ZR_AOT_INVALID_FUNCTION_INDEX;
    }

    for (index = 0; index < table->count; index++) {
        if (table->entries[index].function == function ||
            backend_aot_functions_equivalent(table->entries[index].function, function)) {
            return table->entries[index].flatIndex;
        }
    }

    return ZR_AOT_INVALID_FUNCTION_INDEX;
}

void backend_aot_release_function_table(SZrState *state, SZrAotFunctionTable *table) {
    if (state == ZR_NULL || state->global == ZR_NULL || table == ZR_NULL) {
        return;
    }

    if (table->entries != ZR_NULL && table->capacity > 0) {
        ZrCore_Memory_RawFreeWithType(state->global,
                                      table->entries,
                                      sizeof(SZrAotFunctionEntry) * table->capacity,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }

    table->entries = ZR_NULL;
    table->count = ZR_AOT_COUNT_NONE;
    table->capacity = ZR_AOT_COUNT_NONE;
    table->indexSpace = ZR_AOT_COUNT_NONE;
}

TZrBool backend_aot_filter_function_table_by_reachability(SZrAotFunctionTable *table,
                                                           const SZrAotReachabilityMark *marks,
                                                           TZrUInt32 markCount) {
    TZrUInt32 writeIndex = 0u;

    if (table == ZR_NULL || table->entries == ZR_NULL || marks == ZR_NULL || table->count > table->capacity) {
        return ZR_FALSE;
    }

    /* 先验证所有原索引，避免扫描到后半段坏项时已覆盖前面的表项。 */
    for (TZrUInt32 readIndex = 0u; readIndex < table->count; readIndex++) {
        const SZrAotFunctionEntry *entry = &table->entries[readIndex];
        if (entry->flatIndex >= markCount) {
            return ZR_FALSE;
        }
    }

    for (TZrUInt32 readIndex = 0u; readIndex < table->count; readIndex++) {
        SZrAotFunctionEntry *entry = &table->entries[readIndex];
        if (marks[entry->flatIndex].state == ZR_AOT_REACHABILITY_STATE_UNMARKED) {
            continue;
        }
        if (writeIndex != readIndex) {
            table->entries[writeIndex] = *entry;
        }
        writeIndex++;
    }

    table->count = writeIndex;
    return ZR_TRUE;
}

TZrUInt32 backend_aot_function_table_index_space(const SZrAotFunctionTable *table) {
    TZrUInt32 indexSpace = 0u;

    if (table == ZR_NULL || table->entries == ZR_NULL ||
        table->count > table->capacity || table->indexSpace > table->capacity) {
        return ZR_AOT_COUNT_NONE;
    }

    if (table->indexSpace > 0u) {
        for (TZrUInt32 index = 0u; index < table->count; index++) {
            const SZrAotFunctionEntry *entry = &table->entries[index];
            if (entry->flatIndex == ZR_AOT_INVALID_FUNCTION_INDEX || entry->flatIndex >= table->indexSpace) {
                return ZR_AOT_COUNT_NONE;
            }
        }
        return table->indexSpace;
    }

    for (TZrUInt32 index = 0u; index < table->count; index++) {
        const SZrAotFunctionEntry *entry = &table->entries[index];
        if (entry->flatIndex == ZR_AOT_INVALID_FUNCTION_INDEX ||
            entry->flatIndex >= table->capacity) {
            return ZR_AOT_COUNT_NONE;
        }
        if (entry->flatIndex >= indexSpace) {
            indexSpace = entry->flatIndex + 1u;
        }
    }

    return indexSpace;
}

TZrBool backend_aot_resolve_callable_constant_function_index(const SZrAotFunctionTable *table,
                                                             SZrState *state,
                                                             const SZrFunction *function,
                                                             TZrInt32 constantIndex,
                                                             TZrUInt32 *outFunctionIndex) {
    const SZrTypeValue *constantValue;
    const SZrFunction *constantFunction;
    TZrUInt32 functionIndex;

    if (outFunctionIndex != ZR_NULL) {
        *outFunctionIndex = ZR_AOT_INVALID_FUNCTION_INDEX;
    }

    if (table == ZR_NULL || state == ZR_NULL || function == ZR_NULL || function->constantValueList == ZR_NULL ||
        constantIndex < 0 || (TZrUInt32)constantIndex >= function->constantValueLength) {
        return ZR_FALSE;
    }

    constantValue = &function->constantValueList[(TZrUInt32)constantIndex];
    constantFunction = backend_aot_function_from_constant_value(state, constantValue);
    if (constantFunction == ZR_NULL) {
        return ZR_FALSE;
    }

    functionIndex = backend_aot_find_function_index(table, constantFunction);
    if (functionIndex == ZR_AOT_INVALID_FUNCTION_INDEX) {
        return ZR_FALSE;
    }

    if (outFunctionIndex != ZR_NULL) {
        *outFunctionIndex = functionIndex;
    }
    return ZR_TRUE;
}

TZrUInt32 backend_aot_find_function_table_index(const SZrAotFunctionTable *table, const SZrFunction *function) {
    return backend_aot_find_function_index(table, function);
}

TZrBool backend_aot_function_table_has_exception_handler(const SZrAotFunctionTable *table) {
    TZrUInt32 index;

    if (table == ZR_NULL || table->entries == ZR_NULL) {
        return ZR_FALSE;
    }
    for (index = 0u; index < table->count; index++) {
        if (table->entries[index].function != ZR_NULL &&
            table->entries[index].function->exceptionHandlerCount > 0) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}
