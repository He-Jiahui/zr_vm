//
// Created by HeJiahui on 2025/6/18.
//

#include "zr_vm_core/stack.h"

#include "zr_vm_core/conversion.h"
#include "zr_vm_core/debug.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/global.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/ownership.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/type_layout.h"

#include <stdint.h>

/*
 * 栈扩容和槽间搬运属于 VM 热路径；本文件将访问器和 value 操作映射到
 * no-profile 版本，避免重复检查 TLS helper。
 */
#define ZrCore_Stack_GetValue ZrCore_Stack_GetValueNoProfile
#define ZrCore_Value_ResetAsNull ZrCore_Value_ResetAsNullNoProfile
#define ZrCore_Value_Copy ZrCore_Value_CopyNoProfile
/* 栈槽指针同样编码为相对 stackBase 的字节偏移，便于搬迁后用新基址恢复。 */
ZR_FORCE_INLINE TZrMemoryOffset ZrStackSaveAsOffset(SZrState *state, TZrStackValuePointer pointer) {
    return (TZrBytePtr) pointer - (TZrBytePtr) state->stackBase.valuePointer;
}
/* offset 必须来自同一 state 的有效栈槽指针；恢复后旧指针不再可用。 */
ZR_FORCE_INLINE TZrStackValuePointer ZrStackLoadAsOffset(SZrState *state, TZrMemoryOffset offset) {
    return ZR_CAST_STACK_VALUE((TZrBytePtr) state->stackBase.valuePointer + offset);
}
/* RootFrame.previous 的最低位临时记录本节点的 frameBase 是否编码为栈偏移。 */
_Static_assert((_Alignof(SZrAotGcRootFrame) % 2u) == 0u,
               "AOT root frame links must leave a low bit available for stack relocation");

/* 只迁移指向当前 VM 栈分配的 frameBase；LOCAL_ADDRESS 通常指向宿主 C 栈，必须保持原址。
 * 用整数地址范围比较可避免拿无关 C 对象间的指针做关系比较。 */
static void stack_mark_aot_root_frame_bases_as_relative(SZrState *state, TZrSize stackByteSize) {
    uintptr_t stackBaseAddress;
    SZrAotGcRootFrame *rootFrame;

    if (state == ZR_NULL || state->stackBase.valuePointer == ZR_NULL) {
        return;
    }

    stackBaseAddress = (uintptr_t)(void *)state->stackBase.valuePointer;
    for (rootFrame = state->aotGcRootFrameStack; rootFrame != ZR_NULL;) {
        SZrAotGcRootFrame *previous = rootFrame->previous;
        uintptr_t frameBaseAddress = (uintptr_t)(void *)rootFrame->frameBase;

        if (rootFrame->frameBase != ZR_NULL && frameBaseAddress >= stackBaseAddress &&
            frameBaseAddress - stackBaseAddress < (uintptr_t)stackByteSize) {
            uintptr_t previousAddress = (uintptr_t)(void *)previous;
            rootFrame->frameBase = ZR_CAST_STACK_VALUE((TZrPtr)(frameBaseAddress - stackBaseAddress));
            rootFrame->previous = (SZrAotGcRootFrame *)(void *)(previousAddress | (uintptr_t)1u);
        }
        rootFrame = previous;
    }
}

/* 分配器可能搬移整段栈，先将栈内借用指针改为相对偏移。 */
static void stack_mark_stack_as_relative(SZrState *state, TZrSize stackByteSize) {
    state->stackTop.reusableValueOffset = ZrStackSaveAsOffset(state, state->stackTop.valuePointer);
    state->toBeClosedValueList.reusableValueOffset =
            ZrStackSaveAsOffset(state, state->toBeClosedValueList.valuePointer);
    // 开放闭包捕获的栈槽地址也随底层数组一起搬移。
    for (SZrClosureValue *closureValue = state->stackClosureValueList; closureValue != ZR_NULL;
         closureValue = closureValue->link.next) {
        closureValue->value.reusableValueOffset = ZrStackSaveAsOffset(state, closureValue->value.valuePointer);
    }
    // 调用帧的边界及可选返回/实参帧地址都必须一并转为偏移。
    for (SZrCallInfo *callInfo = state->callInfoList; callInfo != ZR_NULL; callInfo = callInfo->previous) {
        callInfo->functionBase.reusableValueOffset = ZrStackSaveAsOffset(state, callInfo->functionBase.valuePointer);
        callInfo->functionTop.reusableValueOffset = ZrStackSaveAsOffset(state, callInfo->functionTop.valuePointer);
        if (callInfo->hasReturnDestination) {
            callInfo->returnDestinationReusableOffset = ZrStackSaveAsOffset(state, callInfo->returnDestination);
        }
        if (callInfo->hasArgumentSourceFrame) {
            callInfo->argumentSourceFrameBaseReusableOffset =
                    ZrStackSaveAsOffset(state, callInfo->argumentSourceFrameBase.valuePointer);
        }
    }
    stack_mark_aot_root_frame_bases_as_relative(state, stackByteSize);
}
/* 以新 stackBase 恢复相对化字段；VM 帧设 trap 以退出快速分派路径。 */
static void stack_mark_stack_as_absolute(SZrState *state) {
    state->stackTop.valuePointer = ZrStackLoadAsOffset(state, state->stackTop.reusableValueOffset);
    state->toBeClosedValueList.valuePointer =
            ZrStackLoadAsOffset(state, state->toBeClosedValueList.reusableValueOffset);
    for (SZrClosureValue *closureValue = state->stackClosureValueList; closureValue != ZR_NULL;
         closureValue = closureValue->link.next) {
        closureValue->value.valuePointer = ZrStackLoadAsOffset(state, closureValue->value.reusableValueOffset);
    }
    for (SZrCallInfo *callInfo = state->callInfoList; callInfo != ZR_NULL; callInfo = callInfo->previous) {
        callInfo->functionBase.valuePointer = ZrStackLoadAsOffset(state, callInfo->functionBase.reusableValueOffset);
        callInfo->functionTop.valuePointer = ZrStackLoadAsOffset(state, callInfo->functionTop.reusableValueOffset);
        if (callInfo->hasReturnDestination) {
            callInfo->returnDestination = ZrStackLoadAsOffset(state, callInfo->returnDestinationReusableOffset);
        } else {
            callInfo->returnDestination = ZR_NULL;
        }
        if (callInfo->hasArgumentSourceFrame) {
            callInfo->argumentSourceFrameBase.valuePointer =
                    ZrStackLoadAsOffset(state, callInfo->argumentSourceFrameBaseReusableOffset);
        } else {
            callInfo->argumentSourceFrameBase.valuePointer = ZR_NULL;
        }
        if (!ZrCore_CallInfo_IsNative(callInfo)) {
            callInfo->context.context.trap = 1;
        }
    }
    for (SZrAotGcRootFrame *rootFrame = state->aotGcRootFrameStack; rootFrame != ZR_NULL;) {
        uintptr_t taggedPreviousAddress = (uintptr_t)(void *)rootFrame->previous;
        TZrBool frameBaseIsStackRelative = (TZrBool)((taggedPreviousAddress & (uintptr_t)1u) != 0u);
        SZrAotGcRootFrame *previous =
                (SZrAotGcRootFrame *)(void *)(taggedPreviousAddress & ~(uintptr_t)1u);

        if (frameBaseIsStackRelative) {
            TZrMemoryOffset frameBaseOffset = (TZrMemoryOffset)(uintptr_t)(void *)rootFrame->frameBase;
            rootFrame->frameBase = ZrStackLoadAsOffset(state, frameBaseOffset);
        }
        rootFrame->previous = previous;
        rootFrame = previous;
    }
}
/* Raw allocation cannot collect. The running mutator cannot be scanned until
 * its next safepoint, after all relative stack pointers have been restored. */
static TZrBool stack_realloc_internal(SZrState *state, TZrUInt64 newSize, TZrBool throwError) {
    SZrGlobalState *global = state->global;
    TZrSize previousStackSize = ZrCore_State_StackGetSize(state);
    TZrSize previousStackByteSize =
            sizeof(SZrTypeValueOnStack) * (previousStackSize + ZR_THREAD_STACK_SIZE_EXTRA);
    TZrSize newStackByteSize = sizeof(SZrTypeValueOnStack) * (newSize + ZR_THREAD_STACK_SIZE_EXTRA);
    ZR_ASSERT(newSize <= ZR_VM_MAX_STACK || newSize == ZR_VM_ERROR_STACK);
    stack_mark_stack_as_relative(state, previousStackByteSize);
    TZrStackValuePointer newStackPointer = ZR_CAST_STACK_VALUE(
            ZrCore_Memory_Allocate(global, state->stackBase.valuePointer, previousStackByteSize,
                             newStackByteSize, ZR_MEMORY_NATIVE_TYPE_STACK));
    if (ZR_UNLIKELY(newStackPointer == ZR_NULL)) {
        // TODO: 失败后会用旧 stackBase 恢复指针；FZrAllocator 的失败保留契约未统一，需核验所有当前宿主 allocator。
        stack_mark_stack_as_absolute(state);
        if (throwError) {
            ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_MEMORY_ERROR);
        }
        return ZR_FALSE;
    }
    state->stackBase.valuePointer = newStackPointer;
    stack_mark_stack_as_absolute(state);
    state->stackTail.valuePointer = newStackPointer + newSize;
    /*
     * 初始栈分配在逻辑容量后保留额外尾部空间。
     * 逻辑容量增长时，原来隐藏的槽首次进入可用范围。
     * 因此这些新增槽也要先初始化，避免暴露脏内存。
     */
    for (TZrSize i = previousStackSize; i < newSize + ZR_THREAD_STACK_SIZE_EXTRA; i++) {
        SZrTypeValueOnStack *slot = newStackPointer + i;
        ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(slot));
        slot->toBeClosedValueOffset = 0u;
    }
    return ZR_TRUE;
}
/* 按 stackTop 所在槽计算所需容量，并保留当前逻辑容量以避免意外缩栈。 */
static TZrSize stack_required_size_from_pointer(SZrState *state, TZrStackValuePointer stackPointer, TZrSize extraSpace) {
    TZrSize currentSize = ZrCore_State_StackGetSize(state);
    TZrSize requiredSize = (TZrSize) (stackPointer - state->stackBase.valuePointer) + extraSpace;
    return requiredSize > currentSize ? requiredSize : currentSize;
}
/* 构造失败不发布栈基址，也不对空指针计算尾地址。 */
TZrPtr ZrCore_Stack_Construct(SZrState *state, TZrStackPointer *stack, TZrSize stackLength) {
    ZR_ASSERT(stackLength > 0);
    SZrGlobalState *global = state->global;
    TZrSize stackByteSize;
    stack->valuePointer = ZR_NULL;
    if (stackLength > ZR_MAX_SIZE / sizeof(SZrTypeValueOnStack)) {
        return ZR_NULL;
    }
    stackByteSize = sizeof(SZrTypeValueOnStack) * stackLength;
    stack->valuePointer =
            ZR_CAST_STACK_VALUE(ZrCore_Memory_RawMallocWithType(global, stackByteSize, ZR_MEMORY_NATIVE_TYPE_STACK));
    if (stack->valuePointer == ZR_NULL) {
        return ZR_NULL;
    }
    return ZR_CAST_PTR(stack->valuePointer + stackLength);
}

void ZrCore_Stack_Deconstruct(struct SZrState *state, TZrStackPointer *stack, TZrSize stackLength) {
    SZrGlobalState *global = state->global;
    TZrSize stackByteSize = sizeof(SZrTypeValueOnStack) * stackLength;
    ZrCore_Memory_RawFreeWithType(global, stack->valuePointer, stackByteSize, ZR_MEMORY_NATIVE_TYPE_STACK);
}

TZrStackValuePointer ZrCore_Stack_GetAddressFromOffset(struct SZrState *state, TZrMemoryOffset offset) {
    SZrCallInfo *callInfoTop = state->callInfoList;
    if (offset > 0) {
        TZrStackValuePointer address = callInfoTop->functionBase.valuePointer + offset;
        ZR_CHECK(state, address < state->stackTop.valuePointer, "stack index overflow from function base to stack top");
        return address;
    }
    // 负偏移不允许进入全局模块或闭包保留区。
    ZR_CHECK(state, offset <= ZR_VM_STACK_GLOBAL_MODULE_REGISTRY,
             "cannot access global module registry or closure offset");
    // 负索引从当前 stackTop 向栈底方向计数。
    ZR_CHECK(state,
             offset != 0 && -offset <= state->stackTop.valuePointer - (callInfoTop->functionBase.valuePointer + 1),
             "stack index overflow from stack top to function base");
    return state->stackTop.valuePointer + offset;
}

/* The last slots are kept so that raising this error does not overflow the stack again. */
static TZrBool stack_raise_overflow(SZrState *state) {
    enum { ERROR_SLOT_COUNT = 32 };

    if (ZrCore_State_StackGetSize(state) < ZR_VM_ERROR_STACK &&
        !stack_realloc_internal(state, ZR_VM_ERROR_STACK, ZR_TRUE)) {
        return ZR_FALSE;
    }
    if (state->stackTail.valuePointer - state->stackTop.valuePointer < (TZrMemoryOffset)ERROR_SLOT_COUNT) {
        ZrCore_Debug_ErrorWhenHandlingError(state);
    }
    ZrCore_Debug_RunError(state, "stack overflow");
}

/* Doubles the stack, because moving it visits every call frame. */
static TZrBool stack_grow_at_least(SZrState *state, TZrSize requiredSize, TZrBool throwError) {
    TZrSize newSize = ZrCore_State_StackGetSize(state) * 2u;

    if (requiredSize > ZR_VM_MAX_STACK) {
        return throwError ? stack_raise_overflow(state) : ZR_FALSE;
    }
    if (newSize > ZR_VM_MAX_CALL_STACK) newSize = ZR_VM_MAX_CALL_STACK;
    return stack_realloc_internal(state, newSize > requiredSize ? newSize : requiredSize, throwError);
}

TZrBool ZrCore_Stack_GrowTo(struct SZrState *state, TZrSize requiredSize, TZrBool canThrowError) {
    return stack_grow_at_least(state, requiredSize, canThrowError);
}

TZrBool ZrCore_Stack_Grow(struct SZrState *state, TZrSize space, TZrBool canThrowError) {
    TZrSize requiredSize = stack_required_size_from_pointer(state, state->stackTop.valuePointer, space);
    return stack_grow_at_least(state, requiredSize, canThrowError);
}

TZrBool ZrCore_Stack_CheckFullAndGrow(SZrState *state, TZrSize space, TZrNativeString errorMessage) {
    TZrBool result = ZR_FALSE;
    ZR_THREAD_LOCK(state);
    SZrCallInfo *callInfoTop = state->callInfoList;
    ZR_CHECK(state, space > 0, "stack space to grow must be positive");
    if (state->stackTail.valuePointer - state->stackTop.valuePointer > (TZrMemoryOffset) space) {
        result = ZR_TRUE;
    } else {
        TZrSize requiredSize = stack_required_size_from_pointer(state, state->stackTop.valuePointer, space);
        result = stack_grow_at_least(state, requiredSize, ZR_FALSE);
    }
    if (result && callInfoTop->functionTop.valuePointer < state->stackTop.valuePointer + space) {
        callInfoTop->functionTop.valuePointer = state->stackTop.valuePointer + space;
    }
    ZR_THREAD_UNLOCK(state);
    if (ZR_UNLIKELY(!result)) {
        if (errorMessage) {
            ZrCore_Log_Error(state, "stack overflow: %s", errorMessage);
        } else {
            ZrCore_Log_Error(state, "stack overflow");
        }
    }
    return result;
}

void ZrCore_Stack_SetRawObjectValue(struct SZrState *state, SZrTypeValueOnStack *destination, SZrRawObject *object) {
    SZrTypeValue *destinationValue = ZrCore_Stack_GetValue(destination);
    ZrCore_Value_PrepareDestinationForOverwriteNoProfile(state, destinationValue);
    ZrCore_Value_InitAsRawObject(state, destinationValue, object);
    destinationValue->isGarbageCollectable = ZR_TRUE;
    ZrCore_Gc_ValueStaticAssertIsAlive(state, destinationValue);
}


void ZrCore_Stack_CopyValue(SZrState *state, SZrTypeValueOnStack *destination, const SZrTypeValue *source) {
    SZrTypeValue *destinationValue = ZrCore_Stack_GetValue(destination);
    ZrCore_Value_Copy(state, destinationValue, source);
}

TZrMemoryOffset ZrCore_Stack_SavePointerAsOffset(struct SZrState *state, TZrStackValuePointer stackPointer) {
    return ZrStackSaveAsOffset(state, stackPointer);
}

TZrStackValuePointer ZrCore_Stack_LoadOffsetToPointer(struct SZrState *state, TZrMemoryOffset offset) {
    return ZrStackLoadAsOffset(state, offset);
}

TZrMemoryOffset ZrCore_Stack_SaveByteAddressAsOffset(struct SZrState *state, TZrPtr stackAddress) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(state->stackBase.valuePointer != ZR_NULL);
    ZR_ASSERT(stackAddress != ZR_NULL);
    return (TZrBytePtr)stackAddress - (TZrBytePtr)state->stackBase.valuePointer;
}

TZrPtr ZrCore_Stack_LoadByteOffsetToAddress(struct SZrState *state, TZrMemoryOffset offset) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(state->stackBase.valuePointer != ZR_NULL);
    ZR_ASSERT(offset >= 0);
    return (TZrBytePtr)state->stackBase.valuePointer + offset;
}
/* 只把 stackBase 到逻辑 stackTail 视为可用范围，不含额外尾部缓冲。 */
static TZrBool stack_try_get_byte_size(struct SZrState *state, TZrMemoryOffset *outByteSize) {
    if (state == ZR_NULL || state->stackBase.valuePointer == ZR_NULL || state->stackTail.valuePointer == ZR_NULL ||
        outByteSize == ZR_NULL) {
        return ZR_FALSE;
    }

    *outByteSize = (TZrMemoryOffset)((state->stackTail.valuePointer - state->stackBase.valuePointer) *
                                     (TZrMemoryOffset)sizeof(SZrTypeValueOnStack));
    return ZR_TRUE;
}
/* 以减法比较界限，避免 offset + byteSize 在范围检查时溢出。 */
static TZrBool stack_byte_range_is_available(struct SZrState *state, TZrMemoryOffset offset, TZrUInt32 byteSize) {
    TZrMemoryOffset stackByteSize;

    if (offset < 0 || !stack_try_get_byte_size(state, &stackByteSize)) {
        return ZR_FALSE;
    }

    return (TZrBool)((TZrMemoryOffset)byteSize <= stackByteSize &&
                     offset <= stackByteSize - (TZrMemoryOffset)byteSize);
}
/* 零对齐在 stack-place 接口中按无额外对齐要求处理。 */
static TZrUInt32 stack_normalize_byte_align(TZrUInt32 byteAlign) {
    return byteAlign > 0u ? byteAlign : 1u;
}

TZrBool ZrCore_Stack_MakeFramePlace(struct SZrState *state,
                                    TZrStackValuePointer frameBase,
                                    TZrUInt32 frameByteOffset,
                                    TZrUInt32 byteSize,
                                    TZrUInt32 byteAlign,
                                    SZrStackFramePlace *outPlace) {
    TZrMemoryOffset stackByteSize;
    TZrMemoryOffset frameBaseOffset;
    TZrMemoryOffset absoluteOffset;
    TZrUInt32 normalizedAlign;

    if (frameBase == ZR_NULL || outPlace == ZR_NULL || !stack_try_get_byte_size(state, &stackByteSize)) {
        return ZR_FALSE;
    }

    normalizedAlign = stack_normalize_byte_align(byteAlign);
    if (frameByteOffset % normalizedAlign != 0u) {
        return ZR_FALSE;
    }

    frameBaseOffset = ZrStackSaveAsOffset(state, frameBase);
    if (frameBaseOffset < 0 ||
        frameBaseOffset > stackByteSize ||
        (TZrMemoryOffset)frameByteOffset > stackByteSize - frameBaseOffset) {
        return ZR_FALSE;
    }

    absoluteOffset = frameBaseOffset + (TZrMemoryOffset)frameByteOffset;
    if (!stack_byte_range_is_available(state, absoluteOffset, byteSize)) {
        return ZR_FALSE;
    }

    outPlace->address = ZrCore_Stack_LoadByteOffsetToAddress(state, absoluteOffset);
    outPlace->byteOffset = absoluteOffset;
    outPlace->byteSize = byteSize;
    outPlace->byteAlign = normalizedAlign;
    return ZR_TRUE;
}
/* place 必须仍指向当前栈基址下的同一范围，且容量/对齐覆盖完整布局。 */
static TZrBool stack_place_covers_layout(struct SZrState *state,
                                         const SZrStackFramePlace *place,
                                         const SZrTypeLayout *layout) {
    TZrUInt32 layoutAlign;

    if (place == ZR_NULL || place->address == ZR_NULL || layout == ZR_NULL) {
        return ZR_FALSE;
    }

    layoutAlign = stack_normalize_byte_align(layout->byteAlign);
    if (place->byteSize < layout->byteSize ||
        stack_normalize_byte_align(place->byteAlign) < layoutAlign ||
        !stack_byte_range_is_available(state, place->byteOffset, layout->byteSize)) {
        return ZR_FALSE;
    }

    return (TZrBool)(place->address == ZrCore_Stack_LoadByteOffsetToAddress(state, place->byteOffset));
}

TZrBool ZrCore_Stack_CopyInline(struct SZrState *state,
                                const SZrTypeLayout *layout,
                                TZrMemoryOffset destinationOffset,
                                TZrMemoryOffset sourceOffset) {
    TZrPtr destination;
    TZrPtr source;

    if (layout == ZR_NULL ||
        !stack_byte_range_is_available(state, destinationOffset, layout->byteSize) ||
        !stack_byte_range_is_available(state, sourceOffset, layout->byteSize)) {
        return ZR_FALSE;
    }

    destination = ZrCore_Stack_LoadByteOffsetToAddress(state, destinationOffset);
    source = ZrCore_Stack_LoadByteOffsetToAddress(state, sourceOffset);
    return ZrCore_TypeLayout_CopyInline(state, layout, destination, source);
}

TZrBool ZrCore_Stack_CopyInlinePlace(struct SZrState *state,
                                     const SZrTypeLayout *layout,
                                     const SZrStackFramePlace *destination,
                                     const SZrStackFramePlace *source) {
    if (!stack_place_covers_layout(state, destination, layout) ||
        !stack_place_covers_layout(state, source, layout)) {
        return ZR_FALSE;
    }

    return ZrCore_TypeLayout_CopyInline(state, layout, destination->address, source->address);
}
