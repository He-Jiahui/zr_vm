//
// Created by Codex on 2026/5/17.
//

#include "zr_vm_core/function.h"
#include "function/function_argument_staging.h"
#include "execution/execution_union_storage.h"

#include "zr_vm_core/closure.h"
#include "zr_vm_core/conversion.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/global.h"
#include "zr_vm_core/metadata_runtime.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/profile.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/type_layout.h"

#include <string.h>
#include <stdlib.h>

static TZrSize function_frame_byte_storage_slot_count(TZrUInt32 byteSize) {
    TZrSize slotByteSize = sizeof(SZrTypeValueOnStack);

    if (byteSize == 0u) {
        return 0u;
    }

    return ((TZrSize)byteSize + slotByteSize - 1u) / slotByteSize;
}

TZrSize ZrCore_Function_GetFrameStorageSlotCount(const SZrFunction *function) {
    TZrSize storageSlotCount;
    TZrSize byteStorageSlotCount;

    if (function == ZR_NULL) {
        return 0u;
    }

    storageSlotCount = ZrCore_Function_GetGeneratedFrameSlotCount(function);
    byteStorageSlotCount = function_frame_byte_storage_slot_count(function->frameByteSize);
    return byteStorageSlotCount > storageSlotCount ? byteStorageSlotCount : storageSlotCount;
}

TZrBool ZrCore_Function_FrameStackSlotIntersectsInlineStruct(const SZrFunction *function,
                                                             TZrStackValuePointer frameBase,
                                                             TZrStackValuePointer stackSlot) {
    const TZrByte *slotStart;
    const TZrByte *slotEnd;

    if (function == ZR_NULL || frameBase == ZR_NULL || stackSlot == ZR_NULL ||
        function->frameSlotLayouts == ZR_NULL) {
        return ZR_FALSE;
    }

    slotStart = (const TZrByte *)stackSlot;
    slotEnd = slotStart + sizeof(SZrTypeValueOnStack);
    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout = &function->frameSlotLayouts[index];
        const TZrByte *inlineStart;
        const TZrByte *inlineEnd;

        if (slotLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT ||
            slotLayout->byteSize == 0u) {
            continue;
        }

        inlineStart = (const TZrByte *)frameBase + slotLayout->byteOffset;
        inlineEnd = inlineStart + slotLayout->byteSize;
        if (slotStart < inlineEnd && inlineStart < slotEnd) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool function_frame_gc_summary_valid(const SZrFunction *function) {
    return function != ZR_NULL && function->frameGcSummaryValid &&
           function->frameGcSummaryLayouts == function->frameSlotLayouts &&
           function->frameGcSummaryLength == function->frameSlotLayoutLength &&
           function->frameGcSummaryByteSize == function->frameByteSize;
}

static TZrBool function_frame_layout_has_gc(const SZrFunctionFrameSlotLayout *layout) {
    return (layout->slotKind == ZR_FUNCTION_FRAME_SLOT_KIND_VALUE &&
            layout->byteSize >= sizeof(SZrTypeValue)) ||
           (layout->slotKind == ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT && layout->byteSize != 0u);
}

void ZrCore_Function_FinalizeFrameGcCoverage(SZrFunction *function) {
    TZrBool packed;
    TZrSize slots;
    if (function == ZR_NULL) return;
    free(function->frameGcSlotBitmap);
    function->frameGcSlotBitmap = ZR_NULL;
    function->frameGcSummaryValid = ZR_FALSE;
    function->frameGcLayoutsPresent = ZR_FALSE;
    function->frameGcInlineLayoutsPresent = ZR_FALSE;
    function->frameGcFirstSlot = 0u;
    function->frameGcEndSlot = 0u;
    function->frameGcSummaryLayouts = function->frameSlotLayouts;
    function->frameGcSummaryLength = function->frameSlotLayoutLength;
    function->frameGcSummaryByteSize = function->frameByteSize;
    if (function->frameSlotLayouts == ZR_NULL) {
        function->frameGcSummaryValid = function->frameSlotLayoutLength == 0u;
        return;
    }
    slots = ((TZrSize)function->frameByteSize + sizeof(SZrTypeValueOnStack) - 1u) /
            sizeof(SZrTypeValueOnStack);
    packed = function->frameSlotLayoutLength == function->stackSize;
    for (TZrUInt32 i = 0u; i < function->frameSlotLayoutLength; ++i) {
        const SZrFunctionFrameSlotLayout *layout = &function->frameSlotLayouts[i];
        if (layout->slotKind != ZR_FUNCTION_FRAME_SLOT_KIND_VALUE ||
            layout->byteSize != sizeof(SZrTypeValue) ||
            (TZrUInt64)layout->byteOffset !=
                    ((TZrUInt64)function->stackSize + i) * sizeof(SZrTypeValueOnStack)) packed = ZR_FALSE;
        if (!function_frame_layout_has_gc(layout)) continue;
        function->frameGcLayoutsPresent = ZR_TRUE;
        if (layout->slotKind == ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT)
            function->frameGcInlineLayoutsPresent = ZR_TRUE;
        if (layout->byteOffset > function->frameByteSize ||
            layout->byteSize > function->frameByteSize - layout->byteOffset) return;
    }
    if (packed) {
        function->frameGcFirstSlot = function->stackSize;
        function->frameGcEndSlot = function->stackSize + function->frameSlotLayoutLength;
    } else if (function->frameGcLayoutsPresent) {
        function->frameGcSlotBitmap = (TZrUInt8 *)calloc((slots + 7u) / 8u, 1u);
        if (function->frameGcSlotBitmap == ZR_NULL) return; /* Checked fallback on OOM. */
        function->frameGcEndSlot = (TZrUInt32)slots;
        for (TZrUInt32 i = 0u; i < function->frameSlotLayoutLength; ++i) {
            const SZrFunctionFrameSlotLayout *layout = &function->frameSlotLayouts[i];
            if (!function_frame_layout_has_gc(layout)) continue;
            TZrSize first = layout->byteOffset / sizeof(SZrTypeValueOnStack);
            TZrSize end = ((TZrSize)layout->byteOffset + layout->byteSize +
                          sizeof(SZrTypeValueOnStack) - 1u) / sizeof(SZrTypeValueOnStack);
            for (TZrSize slot = first; slot < end; ++slot)
                function->frameGcSlotBitmap[slot / 8u] |= (TZrUInt8)(1u << (slot % 8u));
        }
    }
    function->frameGcSummaryValid = ZR_TRUE;
}

TZrBool ZrCore_Function_HasFrameGcLayouts(const SZrFunction *function) {
    if (function_frame_gc_summary_valid(function)) return function->frameGcLayoutsPresent;
    if (function == ZR_NULL || function->frameSlotLayouts == ZR_NULL) return ZR_FALSE;
    for (TZrUInt32 i = 0u; i < function->frameSlotLayoutLength; ++i)
        if (function_frame_layout_has_gc(&function->frameSlotLayouts[i])) return ZR_TRUE;
    return ZR_FALSE;
}

static TZrBool function_frame_gc_intersects_linear(const SZrFunction *function,
                                                             TZrStackValuePointer frameBase,
                                                             TZrStackValuePointer stackSlot) {
    const TZrByte *slotStart;
    const TZrByte *slotEnd;

    if (function == ZR_NULL || frameBase == ZR_NULL || stackSlot == ZR_NULL ||
        function->frameSlotLayouts == ZR_NULL) {
        return ZR_FALSE;
    }

    slotStart = (const TZrByte *)stackSlot;
    slotEnd = slotStart + sizeof(SZrTypeValueOnStack);
    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout = &function->frameSlotLayouts[index];
        const TZrByte *layoutStart;
        const TZrByte *layoutEnd;

        if (slotLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE) {
            if (slotLayout->byteSize < (TZrUInt32)sizeof(SZrTypeValue)) {
                continue;
            }
        } else if (slotLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT ||
                   slotLayout->byteSize == 0u) {
            continue;
        }

        layoutStart = (const TZrByte *)frameBase + slotLayout->byteOffset;
        layoutEnd = layoutStart + slotLayout->byteSize;
        if (slotStart < layoutEnd && layoutStart < slotEnd) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

TZrBool ZrCore_Function_FrameStackSlotIntersectsFrameGcValue(const SZrFunction *function,
                                                             TZrStackValuePointer frameBase,
                                                             TZrStackValuePointer stackSlot) {
    TZrBool covered = ZR_FALSE;
    if (frameBase == ZR_NULL || stackSlot == ZR_NULL) return ZR_FALSE;
    if (!function_frame_gc_summary_valid(function))
        return function_frame_gc_intersects_linear(function, frameBase, stackSlot);
    if (stackSlot >= frameBase) {
        TZrSize slot = (TZrSize)(stackSlot - frameBase);
        if (slot >= function->frameGcFirstSlot && slot < function->frameGcEndSlot) {
            covered = function->frameGcSlotBitmap == ZR_NULL ||
                      (function->frameGcSlotBitmap[slot / 8u] & (1u << (slot % 8u))) != 0u;
        }
    }
#ifdef ZR_DEBUG
    ZR_ASSERT(covered == function_frame_gc_intersects_linear(function, frameBase, stackSlot));
#endif
    return covered;
}

static TZrBool function_frame_slot_matches_layout_kind(const SZrFunctionFrameSlotLayout *slotLayout,
                                                       const SZrTypeLayout *layout) {
    if (slotLayout == ZR_NULL || layout == ZR_NULL) {
        return ZR_FALSE;
    }

    switch ((EZrTypeLayoutKind)layout->kind) {
        case ZR_TYPE_LAYOUT_KIND_VALUE:
            return (TZrBool)(slotLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE);
        case ZR_TYPE_LAYOUT_KIND_STRUCT:
        case ZR_TYPE_LAYOUT_KIND_UNION:
            return (TZrBool)(slotLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT);
        default:
            return ZR_FALSE;
    }
}

static void function_frame_reset_value_parameter_destination(struct SZrState *state, SZrTypeValue *value) {
    if (value == ZR_NULL) {
        return;
    }

    /*
     * Value-frame parameter slots are overwritten during frame setup before the
     * callee owns them. Stack-frame storage can be reused under an inline frame,
     * so release any staged owner before normalizing both byte-frame and dense
     * mirrors for the copied parameter.
     */
    if (ZrCore_Value_HasReleasableOwnershipNoProfile(value)) {
        ZrCore_Ownership_ReleaseValue(state, value);
        return;
    }
    ZrCore_Value_ResetAsNull(value);
}

static void function_frame_drop_value_slot_if_owner(struct SZrState *state, SZrTypeValue *value) {
    if (!ZrCore_Value_HasReleasableOwnershipNoProfile(value)) {
        return;
    }

    ZrCore_Ownership_ReleaseValue(state, value);
}

enum {
    ZR_DIRECT_VALUE_DROP_OWNERSHIP_BATCH_SIZE = 4u
};

static ZR_FORCE_INLINE void function_frame_drop_packed_direct_value_pair_if_owner(
        struct SZrState *state,
        SZrTypeValue *byteValue,
        SZrTypeValue *denseValue) {
    if (ZR_LIKELY(
                byteValue->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_NONE &&
                denseValue->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_NONE)) {
        return;
    }

    function_frame_drop_value_slot_if_owner(state, byteValue);
    function_frame_drop_value_slot_if_owner(state, denseValue);
}

static TZrBool function_frame_value_is_struct_object(const SZrTypeValue *value, SZrObject **outObject) {
    SZrObject *object;

    if (outObject != ZR_NULL) {
        *outObject = ZR_NULL;
    }
    if (value == ZR_NULL ||
        value->type != ZR_VALUE_TYPE_OBJECT ||
        value->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    object = ZR_CAST_OBJECT(ZR_NULL, value->value.object);
    if (object == ZR_NULL || object->internalType != ZR_OBJECT_INTERNAL_TYPE_STRUCT) {
        return ZR_FALSE;
    }
    if (outObject != ZR_NULL) {
        *outObject = object;
    }
    return ZR_TRUE;
}

static const SZrTypeValue *function_frame_get_object_member_value(SZrState *state,
                                                                  SZrObject *object,
                                                                  SZrString *memberName) {
    SZrTypeValue key;

    if (state == ZR_NULL || object == ZR_NULL || memberName == ZR_NULL) {
        return ZR_NULL;
    }

    ZrCore_Value_InitAsRawObject(state, &key, ZR_CAST_RAW_OBJECT_AS_SUPER(memberName));
    key.type = ZR_VALUE_TYPE_STRING;
    return ZrCore_Object_GetValue(state, object, &key);
}

static TZrBool function_frame_load_signed_int(const TZrByte *address,
                                              TZrUInt32 byteSize,
                                              TZrInt64 *outValue) {
    if (address == ZR_NULL || outValue == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (byteSize) {
        case sizeof(TZrInt8): {
            TZrInt8 value;
            memcpy(&value, address, sizeof(value));
            *outValue = value;
            return ZR_TRUE;
        }
        case sizeof(TZrInt16): {
            TZrInt16 value;
            memcpy(&value, address, sizeof(value));
            *outValue = value;
            return ZR_TRUE;
        }
        case sizeof(TZrInt32): {
            TZrInt32 value;
            memcpy(&value, address, sizeof(value));
            *outValue = value;
            return ZR_TRUE;
        }
        case sizeof(TZrInt64): {
            TZrInt64 value;
            memcpy(&value, address, sizeof(value));
            *outValue = value;
            return ZR_TRUE;
        }
        default:
            return ZR_FALSE;
    }
}

static TZrBool function_frame_load_unsigned_int(const TZrByte *address,
                                                TZrUInt32 byteSize,
                                                TZrUInt64 *outValue) {
    if (address == ZR_NULL || outValue == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (byteSize) {
        case sizeof(TZrUInt8): {
            TZrUInt8 value;
            memcpy(&value, address, sizeof(value));
            *outValue = value;
            return ZR_TRUE;
        }
        case sizeof(TZrUInt16): {
            TZrUInt16 value;
            memcpy(&value, address, sizeof(value));
            *outValue = value;
            return ZR_TRUE;
        }
        case sizeof(TZrUInt32): {
            TZrUInt32 value;
            memcpy(&value, address, sizeof(value));
            *outValue = value;
            return ZR_TRUE;
        }
        case sizeof(TZrUInt64): {
            TZrUInt64 value;
            memcpy(&value, address, sizeof(value));
            *outValue = value;
            return ZR_TRUE;
        }
        default:
            return ZR_FALSE;
    }
}

static TZrBool function_frame_store_signed_int(TZrByte *address,
                                               TZrUInt32 byteSize,
                                               TZrInt64 value) {
    if (address == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (byteSize) {
        case sizeof(TZrInt8): {
            TZrInt8 storedValue = (TZrInt8)value;
            memcpy(address, &storedValue, sizeof(storedValue));
            return ZR_TRUE;
        }
        case sizeof(TZrInt16): {
            TZrInt16 storedValue = (TZrInt16)value;
            memcpy(address, &storedValue, sizeof(storedValue));
            return ZR_TRUE;
        }
        case sizeof(TZrInt32): {
            TZrInt32 storedValue = (TZrInt32)value;
            memcpy(address, &storedValue, sizeof(storedValue));
            return ZR_TRUE;
        }
        case sizeof(TZrInt64): {
            TZrInt64 storedValue = value;
            memcpy(address, &storedValue, sizeof(storedValue));
            return ZR_TRUE;
        }
        default:
            return ZR_FALSE;
    }
}

static TZrBool function_frame_store_unsigned_int(TZrByte *address,
                                                 TZrUInt32 byteSize,
                                                 TZrUInt64 value) {
    if (address == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (byteSize) {
        case sizeof(TZrUInt8): {
            TZrUInt8 storedValue = (TZrUInt8)value;
            memcpy(address, &storedValue, sizeof(storedValue));
            return ZR_TRUE;
        }
        case sizeof(TZrUInt16): {
            TZrUInt16 storedValue = (TZrUInt16)value;
            memcpy(address, &storedValue, sizeof(storedValue));
            return ZR_TRUE;
        }
        case sizeof(TZrUInt32): {
            TZrUInt32 storedValue = (TZrUInt32)value;
            memcpy(address, &storedValue, sizeof(storedValue));
            return ZR_TRUE;
        }
        case sizeof(TZrUInt64): {
            TZrUInt64 storedValue = value;
            memcpy(address, &storedValue, sizeof(storedValue));
            return ZR_TRUE;
        }
        default:
            return ZR_FALSE;
    }
}

static TZrBool function_frame_load_primitive_field(SZrState *state,
                                                   const SZrFunctionFrameFieldLayout *fieldLayout,
                                                   const TZrByte *fieldAddress,
                                                   SZrTypeValue *result) {
    if (fieldLayout == ZR_NULL || !fieldLayout->isPrimitivePod ||
        fieldAddress == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (fieldLayout->valueType) {
        ZR_VALUE_CASES_SIGNED_INT {
            TZrInt64 value;
            if (!function_frame_load_signed_int(fieldAddress, fieldLayout->byteSize, &value)) {
                return ZR_FALSE;
            }
            ZR_VALUE_FAST_SET(result, nativeInt64, value, ZR_VALUE_TYPE_INT64);
            return ZR_TRUE;
        }
        ZR_VALUE_CASES_UNSIGNED_INT {
            TZrUInt64 value;
            if (!function_frame_load_unsigned_int(fieldAddress, fieldLayout->byteSize, &value)) {
                return ZR_FALSE;
            }
            ZR_VALUE_FAST_SET(result, nativeUInt64, value, ZR_VALUE_TYPE_UINT64);
            return ZR_TRUE;
        }
        case ZR_VALUE_TYPE_BOOL: {
            TZrBool value;
            if (fieldLayout->byteSize != sizeof(value)) {
                return ZR_FALSE;
            }
            memcpy(&value, fieldAddress, sizeof(value));
            ZrCore_Value_InitAsBool(state, result, value);
            return ZR_TRUE;
        }
        case ZR_VALUE_TYPE_FLOAT: {
            TZrFloat32 value;
            if (fieldLayout->byteSize != sizeof(value)) {
                return ZR_FALSE;
            }
            memcpy(&value, fieldAddress, sizeof(value));
            ZR_VALUE_FAST_SET(result, nativeDouble, (TZrDouble)value, ZR_VALUE_TYPE_DOUBLE);
            return ZR_TRUE;
        }
        case ZR_VALUE_TYPE_DOUBLE: {
            TZrDouble value;
            if (fieldLayout->byteSize != sizeof(value)) {
                return ZR_FALSE;
            }
            memcpy(&value, fieldAddress, sizeof(value));
            ZR_VALUE_FAST_SET(result, nativeDouble, value, ZR_VALUE_TYPE_DOUBLE);
            return ZR_TRUE;
        }
        default:
            return ZR_FALSE;
    }
}

static TZrBool function_frame_store_primitive_field(const SZrFunctionFrameFieldLayout *fieldLayout,
                                                    TZrByte *fieldAddress,
                                                    const SZrTypeValue *value) {
    if (fieldLayout == ZR_NULL || !fieldLayout->isPrimitivePod ||
        fieldAddress == ZR_NULL || value == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (fieldLayout->valueType) {
        ZR_VALUE_CASES_SIGNED_INT
            if (!ZR_VALUE_IS_TYPE_INT(value->type)) {
                return ZR_FALSE;
            }
            if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(value->type)) {
                return function_frame_store_signed_int(fieldAddress,
                                                       fieldLayout->byteSize,
                                                       (TZrInt64)value->value.nativeObject.nativeUInt64);
            }
            return function_frame_store_signed_int(fieldAddress,
                                                   fieldLayout->byteSize,
                                                   value->value.nativeObject.nativeInt64);
        ZR_VALUE_CASES_UNSIGNED_INT
            if (!ZR_VALUE_IS_TYPE_INT(value->type)) {
                return ZR_FALSE;
            }
            if (ZR_VALUE_IS_TYPE_SIGNED_INT(value->type)) {
                return function_frame_store_unsigned_int(fieldAddress,
                                                         fieldLayout->byteSize,
                                                         (TZrUInt64)value->value.nativeObject.nativeInt64);
            }
            return function_frame_store_unsigned_int(fieldAddress,
                                                     fieldLayout->byteSize,
                                                     value->value.nativeObject.nativeUInt64);
        case ZR_VALUE_TYPE_BOOL:
            if (value->type != ZR_VALUE_TYPE_BOOL || fieldLayout->byteSize != sizeof(TZrBool)) {
                return ZR_FALSE;
            }
            {
                TZrBool storedValue = value->value.nativeObject.nativeBool != 0u;
                memcpy(fieldAddress, &storedValue, sizeof(storedValue));
            }
            return ZR_TRUE;
        case ZR_VALUE_TYPE_FLOAT: {
            TZrFloat32 storedValue;
            if (!ZR_VALUE_IS_TYPE_FLOAT(value->type) || fieldLayout->byteSize != sizeof(storedValue)) {
                return ZR_FALSE;
            }
            storedValue = (TZrFloat32)value->value.nativeObject.nativeDouble;
            memcpy(fieldAddress, &storedValue, sizeof(storedValue));
            return ZR_TRUE;
        }
        case ZR_VALUE_TYPE_DOUBLE:
            if (!ZR_VALUE_IS_TYPE_FLOAT(value->type) || fieldLayout->byteSize != sizeof(TZrDouble)) {
                return ZR_FALSE;
            }
            memcpy(fieldAddress, &value->value.nativeObject.nativeDouble, sizeof(TZrDouble));
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static TZrBool function_frame_load_field(SZrState *state,
                                         const SZrFunction *function,
                                         const SZrFunctionFrameFieldLayout *fieldLayout,
                                         const TZrByte *fieldAddress,
                                         SZrTypeValue *result);

static TZrBool function_frame_store_field(SZrState *state,
                                          const SZrFunction *function,
                                          const SZrFunctionFrameFieldLayout *fieldLayout,
                                          TZrByte *fieldAddress,
                                          const SZrTypeValue *value);

static TZrBool function_frame_load_value_slot_field(SZrState *state,
                                                    const SZrFunctionFrameFieldLayout *fieldLayout,
                                                    const TZrByte *fieldAddress,
                                                    SZrTypeValue *result) {
    if (fieldLayout == ZR_NULL ||
        !fieldLayout->isValueSlot ||
        fieldLayout->byteSize < sizeof(SZrTypeValue) ||
        fieldAddress == ZR_NULL ||
        result == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrCore_Value_Copy(state, result, (const SZrTypeValue *)fieldAddress);
    return ZR_TRUE;
}

static TZrBool function_frame_store_value_slot_field(SZrState *state,
                                                     const SZrFunctionFrameFieldLayout *fieldLayout,
                                                     TZrByte *fieldAddress,
                                                     const SZrTypeValue *value) {
    if (fieldLayout == ZR_NULL ||
        !fieldLayout->isValueSlot ||
        fieldLayout->byteSize < sizeof(SZrTypeValue) ||
        fieldAddress == ZR_NULL ||
        value == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrCore_Value_Copy(state, (SZrTypeValue *)fieldAddress, value);
    return ZR_TRUE;
}

static TZrBool function_frame_load_field(SZrState *state,
                                         const SZrFunction *function,
                                         const SZrFunctionFrameFieldLayout *fieldLayout,
                                         const TZrByte *fieldAddress,
                                         SZrTypeValue *result) {
    if (fieldLayout != ZR_NULL &&
        fieldLayout->typeLayoutId != ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE) {
        return ZrCore_Function_CopyInlineStorageToObjectValue(state,
                                                              function,
                                                              fieldLayout->typeLayoutId,
                                                              fieldAddress,
                                                              fieldLayout->byteSize,
                                                              result);
    }

    if (function_frame_load_primitive_field(state, fieldLayout, fieldAddress, result)) {
        return ZR_TRUE;
    }

    return function_frame_load_value_slot_field(state, fieldLayout, fieldAddress, result);
}

static TZrBool function_frame_store_nested_object_field(SZrState *state,
                                                        const SZrFunction *function,
                                                        const SZrFunctionFrameFieldLayout *fieldLayout,
                                                        TZrByte *fieldAddress,
                                                        const SZrTypeValue *value) {
    if (fieldLayout == ZR_NULL ||
        fieldLayout->typeLayoutId == ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE ||
        fieldAddress == ZR_NULL) {
        return ZR_FALSE;
    }

    return ZrCore_Function_CopyObjectValueToInlineStorage(state,
                                                          function,
                                                          fieldLayout->typeLayoutId,
                                                          fieldAddress,
                                                          fieldLayout->byteSize,
                                                          value);
}

static TZrBool function_frame_store_field(SZrState *state,
                                          const SZrFunction *function,
                                          const SZrFunctionFrameFieldLayout *fieldLayout,
                                          TZrByte *fieldAddress,
                                          const SZrTypeValue *value) {
    if (function_frame_store_nested_object_field(state, function, fieldLayout, fieldAddress, value)) {
        return ZR_TRUE;
    }

    if (function_frame_store_primitive_field(fieldLayout, fieldAddress, value)) {
        return ZR_TRUE;
    }

    return function_frame_store_value_slot_field(state, fieldLayout, fieldAddress, value);
}

typedef struct SZrFunctionFrameInlineToObjectContext {
    const TZrByte *sourceAddress;
    TZrUInt32 sourceByteSize;
    SZrObject *object;
    TZrBool failed;
} SZrFunctionFrameInlineToObjectContext;

typedef struct SZrFunctionFrameObjectToInlineContext {
    TZrByte *destinationAddress;
    TZrUInt32 destinationByteSize;
    SZrObject *sourceObject;
    TZrBool failed;
} SZrFunctionFrameObjectToInlineContext;

typedef struct SZrFunctionFrameInlineInitContext {
    TZrByte *address;
    TZrUInt32 byteSize;
    TZrBool failed;
} SZrFunctionFrameInlineInitContext;

static TZrBool function_frame_copy_inline_field_to_object(SZrState *state,
                                                          const SZrFunction *function,
                                                          TZrUInt32 typeLayoutId,
                                                          SZrString *fieldName,
                                                          const SZrFunctionFrameFieldLayout *fieldLayout,
                                                          TZrPtr userData) {
    SZrFunctionFrameInlineToObjectContext *context = (SZrFunctionFrameInlineToObjectContext *)userData;
    const TZrByte *fieldAddress;
    SZrTypeValue key;
    SZrTypeValue fieldValue;

    ZR_UNUSED_PARAMETER(typeLayoutId);
    if (context == ZR_NULL ||
        fieldName == ZR_NULL ||
        fieldLayout == ZR_NULL ||
        fieldLayout->byteOffset > context->sourceByteSize ||
        fieldLayout->byteSize > context->sourceByteSize - fieldLayout->byteOffset) {
        if (context != ZR_NULL) {
            context->failed = ZR_TRUE;
        }
        return ZR_FALSE;
    }

    fieldAddress = context->sourceAddress + fieldLayout->byteOffset;
    ZrCore_Value_ResetAsNull(&fieldValue);
    if (!function_frame_load_field(state, function, fieldLayout, fieldAddress, &fieldValue)) {
        context->failed = ZR_TRUE;
        return ZR_FALSE;
    }

    ZrCore_Value_InitAsRawObject(state, &key, ZR_CAST_RAW_OBJECT_AS_SUPER(fieldName));
    key.type = ZR_VALUE_TYPE_STRING;
    ZrCore_Object_SetValue(state, context->object, &key, &fieldValue);
    if (state->threadStatus != ZR_THREAD_STATUS_FINE) {
        context->failed = ZR_TRUE;
        return ZR_FALSE;
    }

    return ZR_TRUE;
}

static TZrBool function_frame_copy_object_field_to_inline(SZrState *state,
                                                          const SZrFunction *function,
                                                          TZrUInt32 typeLayoutId,
                                                          SZrString *fieldName,
                                                          const SZrFunctionFrameFieldLayout *fieldLayout,
                                                          TZrPtr userData) {
    SZrFunctionFrameObjectToInlineContext *context = (SZrFunctionFrameObjectToInlineContext *)userData;
    const SZrTypeValue *sourceFieldValue;
    TZrByte *fieldAddress;

    ZR_UNUSED_PARAMETER(typeLayoutId);
    if (context == ZR_NULL ||
        fieldName == ZR_NULL ||
        fieldLayout == ZR_NULL ||
        fieldLayout->byteOffset > context->destinationByteSize ||
        fieldLayout->byteSize > context->destinationByteSize - fieldLayout->byteOffset) {
        return ZR_FALSE;
    }

    sourceFieldValue = function_frame_get_object_member_value(state, context->sourceObject, fieldName);
    if (sourceFieldValue == ZR_NULL) {
        return ZR_TRUE;
    }

    fieldAddress = context->destinationAddress + fieldLayout->byteOffset;
    if (!function_frame_store_field(state, function, fieldLayout, fieldAddress, sourceFieldValue)) {
        context->failed = ZR_TRUE;
        return ZR_FALSE;
    }
    return ZR_TRUE;
}

static TZrBool function_frame_init_inline_field(SZrState *state,
                                                const SZrFunction *function,
                                                TZrUInt32 typeLayoutId,
                                                SZrString *fieldName,
                                                const SZrFunctionFrameFieldLayout *fieldLayout,
                                                TZrPtr userData) {
    SZrFunctionFrameInlineInitContext *context = (SZrFunctionFrameInlineInitContext *)userData;
    TZrByte *fieldAddress;

    ZR_UNUSED_PARAMETER(typeLayoutId);
    ZR_UNUSED_PARAMETER(fieldName);
    if (context == ZR_NULL ||
        fieldLayout == ZR_NULL ||
        fieldLayout->byteOffset > context->byteSize ||
        fieldLayout->byteSize > context->byteSize - fieldLayout->byteOffset) {
        if (context != ZR_NULL) {
            context->failed = ZR_TRUE;
        }
        return ZR_FALSE;
    }

    fieldAddress = context->address + fieldLayout->byteOffset;
    if (fieldLayout->typeLayoutId != ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE) {
        if (!ZrCore_Function_InitInlineStorage(state,
                                               function,
                                               fieldLayout->typeLayoutId,
                                               fieldAddress,
                                               fieldLayout->byteSize)) {
            context->failed = ZR_TRUE;
            return ZR_FALSE;
        }
        return ZR_TRUE;
    }

    if (fieldLayout->isValueSlot && fieldLayout->byteSize >= sizeof(SZrTypeValue)) {
        ZrCore_Value_ResetAsNull((SZrTypeValue *)fieldAddress);
    }
    return ZR_TRUE;
}

TZrBool ZrCore_Function_CopyInlineStorageToObjectValue(
        SZrState *state,
        const SZrFunction *sourceFunction,
        TZrUInt32 sourceTypeLayoutId,
        const void *sourceAddress,
        TZrUInt32 sourceByteSize,
        SZrTypeValue *outValue) {
    SZrObjectPrototype *prototype;
    SZrObject *object;
    const SZrTypeLayout *typeLayout;
    SZrFunctionFrameInlineToObjectContext context;
    TZrBool objectIgnored = ZR_FALSE;

    if (outValue != ZR_NULL) {
        ZrCore_Value_ResetAsNull(outValue);
    }
    if (state == ZR_NULL ||
        sourceFunction == ZR_NULL ||
        sourceAddress == ZR_NULL ||
        outValue == ZR_NULL ||
        sourceTypeLayoutId == ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE) {
        return ZR_FALSE;
    }

    typeLayout = ZrCore_Function_ResolvePrototypeFrameTypeLayout(sourceFunction, sourceTypeLayoutId, state);
    if (typeLayout != ZR_NULL && typeLayout->kind == (TZrUInt8)ZR_TYPE_LAYOUT_KIND_UNION) {
        return execution_inline_frame_materialize_union_storage_to_carrier(
                state, sourceFunction, sourceTypeLayoutId, sourceAddress, sourceByteSize, outValue);
    }
    prototype = ZrCore_Function_ResolvePrototypeFrameStructPrototype(state, sourceFunction, sourceTypeLayoutId);
    if (typeLayout == ZR_NULL ||
        prototype == ZR_NULL ||
        typeLayout->byteSize > sourceByteSize) {
        return ZR_FALSE;
    }

    object = ZrCore_Object_NewCustomized(state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_STRUCT);
    if (object == ZR_NULL) {
        return ZR_FALSE;
    }
    object->prototype = prototype;
    ZrCore_Object_Init(state, object);

    if (state->global != ZR_NULL &&
        !ZrCore_GarbageCollector_IgnoreObjectIfNeededFast(state->global,
                                                          state,
                                                          ZR_CAST_RAW_OBJECT_AS_SUPER(object),
                                                          &objectIgnored)) {
        return ZR_FALSE;
    }

    context.sourceAddress = (const TZrByte *)sourceAddress;
    context.sourceByteSize = sourceByteSize;
    context.object = object;
    context.failed = ZR_FALSE;
    if (!ZrCore_Function_VisitPrototypeFrameFieldLayouts(state,
                                                         sourceFunction,
                                                         sourceTypeLayoutId,
                                                         function_frame_copy_inline_field_to_object,
                                                         &context)) {
        context.failed = ZR_TRUE;
    }

    if (objectIgnored && state->global != ZR_NULL) {
        ZrCore_GarbageCollector_UnignoreObject(state->global, ZR_CAST_RAW_OBJECT_AS_SUPER(object));
    }
    if (context.failed) {
        ZrCore_Value_ResetAsNull(outValue);
        return ZR_FALSE;
    }

    ZrCore_Value_InitAsRawObject(state, outValue, ZR_CAST_RAW_OBJECT_AS_SUPER(object));
    outValue->type = ZR_VALUE_TYPE_OBJECT;
    return ZR_TRUE;
}

TZrBool ZrCore_Function_CopyObjectValueToInlineStorage(SZrState *state,
                                                       const SZrFunction *destinationFunction,
                                                       TZrUInt32 destinationTypeLayoutId,
                                                       TZrPtr destinationAddress,
                                                       TZrUInt32 destinationByteSize,
                                                       const SZrTypeValue *sourceValue) {
    const SZrTypeLayout *typeLayout;
    SZrFunctionFrameObjectToInlineContext context;
    SZrObject *sourceObject;

    if (state == ZR_NULL ||
        destinationFunction == ZR_NULL ||
        destinationAddress == ZR_NULL ||
        sourceValue == ZR_NULL ||
        destinationTypeLayoutId == ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE) {
        return ZR_FALSE;
    }

    typeLayout = ZrCore_Function_ResolvePrototypeFrameTypeLayout(destinationFunction, destinationTypeLayoutId, state);
    if (typeLayout == ZR_NULL || typeLayout->byteSize > destinationByteSize) {
        return ZR_FALSE;
    }

    if (typeLayout->kind == (TZrUInt8)ZR_TYPE_LAYOUT_KIND_UNION) {
        if (sourceValue->type != ZR_VALUE_TYPE_OBJECT || sourceValue->isNative ||
            sourceValue->value.object == ZR_NULL) {
            return ZR_FALSE;
        }
        return execution_inline_frame_materialize_union_carrier_to_inline_storage(
                state, destinationFunction, destinationTypeLayoutId,
                destinationAddress, destinationByteSize,
                ZR_CAST_OBJECT(state, sourceValue->value.object));
    }
    if (!function_frame_value_is_struct_object(sourceValue, &sourceObject) ||
        sourceObject->prototype == ZR_NULL) {
        return ZR_FALSE;
    }

    context.destinationAddress = (TZrByte *)destinationAddress;
    context.destinationByteSize = destinationByteSize;
    context.sourceObject = sourceObject;
    context.failed = ZR_FALSE;
    if (!ZrCore_Function_VisitPrototypeFrameFieldLayouts(state,
                                                         destinationFunction,
                                                         destinationTypeLayoutId,
                                                         function_frame_copy_object_field_to_inline,
                                                         &context)) {
        context.failed = ZR_TRUE;
    }
    return (TZrBool)(!context.failed);
}

TZrBool ZrCore_Function_InitInlineStorage(SZrState *state,
                                          const SZrFunction *function,
                                          TZrUInt32 typeLayoutId,
                                          TZrPtr address,
                                          TZrUInt32 byteSize) {
    const SZrTypeLayout *typeLayout;
    SZrTypeLayoutRegistryView registry;
    SZrFunctionFrameInlineInitContext context;

    if (state == ZR_NULL ||
        function == ZR_NULL ||
        address == ZR_NULL ||
        typeLayoutId == ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE) {
        return ZR_FALSE;
    }

    typeLayout = ZrCore_MetadataRuntime_ResolveFunctionTypeLayout(
            function, typeLayoutId);
    if (typeLayout != ZR_NULL &&
        ZrCore_MetadataRuntime_GetFunctionTypeLayoutRegistry(
                function, &registry)) {
        return (TZrBool)(typeLayout->byteSize <= byteSize &&
                         ZrCore_TypeLayout_InitializeStorageWithRegistry(
                                 state, typeLayout, &registry, address));
    }
    typeLayout = ZrCore_Function_ResolvePrototypeFrameTypeLayout(
            function, typeLayoutId, state);
    if (typeLayout == ZR_NULL || typeLayout->byteSize > byteSize) {
        return ZR_FALSE;
    }

    memset(address, 0, typeLayout->byteSize);
    context.address = (TZrByte *)address;
    context.byteSize = byteSize;
    context.failed = ZR_FALSE;
    if (!ZrCore_Function_VisitPrototypeFrameFieldLayouts(state,
                                                         function,
                                                         typeLayoutId,
                                                         function_frame_init_inline_field,
                                                         &context)) {
        context.failed = ZR_TRUE;
    }
    return (TZrBool)(!context.failed);
}

static ZR_FORCE_INLINE TZrBool function_direct_frame_span_fits_stack(
        struct SZrState *state,
        TZrStackValuePointer frameBase,
        TZrUInt32 frameByteSize) {
    TZrMemoryOffset stackByteSize;
    TZrMemoryOffset frameBaseOffset;

    if (state == ZR_NULL || frameBase == ZR_NULL ||
        state->stackBase.valuePointer == ZR_NULL ||
        state->stackTail.valuePointer == ZR_NULL ||
        state->stackTail.valuePointer < state->stackBase.valuePointer) {
        return ZR_FALSE;
    }

    stackByteSize =
            (TZrMemoryOffset)(state->stackTail.valuePointer -
                              state->stackBase.valuePointer) *
            (TZrMemoryOffset)sizeof(SZrTypeValueOnStack);
    frameBaseOffset = (TZrByte *)frameBase -
                      (TZrByte *)state->stackBase.valuePointer;
    return (TZrBool)(frameBaseOffset >= 0 &&
                     frameBaseOffset <= stackByteSize &&
                     (TZrMemoryOffset)frameByteSize <=
                             stackByteSize - frameBaseOffset);
}

static ZR_FORCE_INLINE void function_record_value_parameter_copy(
        SZrProfileRuntime *profileRuntime,
        TZrBool direct) {
    if (ZR_UNLIKELY(profileRuntime != ZR_NULL &&
                    profileRuntime->recordHelpers)) {
        profileRuntime->helperCounts[
                direct
                        ? ZR_PROFILE_HELPER_FRAME_VALUE_PARAMETER_COPY_DIRECT
                        : ZR_PROFILE_HELPER_FRAME_VALUE_PARAMETER_COPY_CHECKED]++;
    }
}

TZrBool ZrCore_Function_MakeFrameSlotPlace(struct SZrState *state,
                                           const SZrFunction *function,
                                           TZrStackValuePointer frameBase,
                                           TZrUInt32 stackSlot,
                                           SZrStackFramePlace *outPlace) {
    const SZrFunctionFrameSlotLayout *slotLayout = ZR_NULL;

    if (function != ZR_NULL && function->frameSlotLayouts != ZR_NULL &&
        stackSlot < function->frameSlotLayoutLength &&
        function->frameSlotLayouts[stackSlot].stackSlot == stackSlot) {
        slotLayout = &function->frameSlotLayouts[stackSlot];
    } else {
        slotLayout = ZrCore_Function_FindFrameSlotLayout(function, stackSlot);
    }

    if (slotLayout == ZR_NULL || outPlace == ZR_NULL) {
        return ZR_FALSE;
    }

    if (ZR_LIKELY(ZrCore_Function_IsDirectFrameValueSlotLayout(
                function, slotLayout))) {
        return function_make_direct_frame_value_slot_place(
                state, frameBase, slotLayout, outPlace);
    }

    if ((slotLayout->reserved0 &
         ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS) != 0u) {
        SZrStackFramePlace bindingPlace;
        SZrFunctionFrameBorrowedAliasBinding binding;
        SZrFunction *sourceFunction;
        TZrStackValuePointer sourceFrameBase;
        const SZrFunctionFrameSlotLayout *sourceLayout;
        SZrStackFramePlace sourcePlace;

        if ((slotLayout->reserved0 &
             (ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS |
              ZR_FUNCTION_FRAME_SLOT_FLAG_INDIRECT_ALIAS)) !=
                    (ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS |
                     ZR_FUNCTION_FRAME_SLOT_FLAG_INDIRECT_ALIAS) ||
            !ZrCore_Stack_MakeFramePlace(
                    state,
                    frameBase,
                    slotLayout->byteOffset,
                    (TZrUInt32)sizeof(binding),
                    (TZrUInt32)_Alignof(SZrFunctionFrameBorrowedAliasBinding),
                    &bindingPlace)) {
            return ZR_FALSE;
        }
        memcpy(&binding, bindingPlace.address, sizeof(binding));
        if (binding.sourceCallInfo == ZR_NULL) {
            return ZR_FALSE;
        }
        sourceFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(
                state, binding.sourceCallInfo);
        sourceFrameBase = ZrCore_Function_StackAnchorRestore(
                state, &binding.sourceFrameBase);
        if (sourceFunction == ZR_NULL || sourceFrameBase == ZR_NULL) {
            return ZR_FALSE;
        }
        sourceLayout = ZrCore_Function_FindFrameSlotLayout(
                sourceFunction, binding.sourceStackSlot);
        if (sourceLayout == ZR_NULL ||
            sourceLayout->slotKind !=
                    (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT ||
            sourceLayout->byteSize != slotLayout->byteSize ||
            sourceLayout->byteAlign < slotLayout->byteAlign ||
            !ZrCore_Function_MakeFrameSlotPlace(
                    state,
                    sourceFunction,
                    sourceFrameBase,
                    binding.sourceStackSlot,
                    &sourcePlace)) {
            return ZR_FALSE;
        }
        *outPlace = sourcePlace;
        outPlace->byteOffset = (TZrMemoryOffset)-1;
        outPlace->byteSize = slotLayout->byteSize;
        outPlace->byteAlign = slotLayout->byteAlign;
        return ZR_TRUE;
    }

    if ((slotLayout->reserved0 & ZR_FUNCTION_FRAME_SLOT_FLAG_INDIRECT_ALIAS) != 0u) {
        SZrStackFramePlace bindingPlace;
        SZrFunctionFrameIndirectAliasBinding binding;
        const SZrFunctionFrameSlotLayout *ownerLayout;
        SZrStackFramePlace ownerPlace;
        const SZrTypeValue *ownerValue;
        SZrObject *ownerObject;

        if (!ZrCore_Stack_MakeFramePlace(
                    state,
                    frameBase,
                    slotLayout->byteOffset,
                    (TZrUInt32)sizeof(binding),
                    (TZrUInt32)_Alignof(SZrFunctionFrameIndirectAliasBinding),
                    &bindingPlace)) {
            return ZR_FALSE;
        }
        memcpy(&binding, bindingPlace.address, sizeof(binding));
        ownerLayout = ZrCore_Function_FindFrameSlotLayout(
                function, binding.ownerStackSlot);
        if (ownerLayout == ZR_NULL ||
            ownerLayout->slotKind != ZR_FUNCTION_FRAME_SLOT_KIND_VALUE ||
            ownerLayout->byteSize < (TZrUInt32)sizeof(SZrTypeValue) ||
            !ZrCore_Function_MakeFrameSlotPlace(
                    state,
                    function,
                    frameBase,
                    binding.ownerStackSlot,
                    &ownerPlace)) {
            return ZR_FALSE;
        }
        ownerValue = (const SZrTypeValue *)ownerPlace.address;
        if (ownerValue == ZR_NULL || ownerValue->type != ZR_VALUE_TYPE_ARRAY ||
            ownerValue->value.object == ZR_NULL) {
            return ZR_FALSE;
        }
        ownerObject = ZR_CAST_OBJECT(state, ownerValue->value.object);
        if (ownerObject == ZR_NULL ||
            ownerObject->internalType != ZR_OBJECT_INTERNAL_TYPE_ARRAY ||
            binding.ownerByteOffset < ownerObject->inlineArrayElementByteOffset ||
            binding.ownerByteOffset > ownerObject->inlineArrayObjectByteSize ||
            slotLayout->byteSize >
                    ownerObject->inlineArrayObjectByteSize - binding.ownerByteOffset) {
            return ZR_FALSE;
        }

        outPlace->address = (TZrByte *)ownerObject + binding.ownerByteOffset;
        outPlace->byteOffset = (TZrMemoryOffset)-1;
        outPlace->byteSize = slotLayout->byteSize;
        outPlace->byteAlign = slotLayout->byteAlign;
        return ZR_TRUE;
    }

    return ZrCore_Stack_MakeFramePlace(state,
                                       frameBase,
                                       slotLayout->byteOffset,
                                       slotLayout->byteSize,
                                       slotLayout->byteAlign,
                                       outPlace);
}

static TZrBool function_resolve_frame_slot_reference_anchor(
        SZrState *state,
        const SZrFunction *function,
        TZrStackValuePointer frameBase,
        TZrUInt32 stackSlot,
        const SZrFunction **outFunction,
        SZrFunctionStackAnchor *outFrameBase,
        TZrUInt32 *outStackSlot,
        TZrUInt32 depth) {
    const SZrFunctionFrameSlotLayout *slotLayout;

    if (state == ZR_NULL || function == ZR_NULL || frameBase == ZR_NULL ||
        outFunction == ZR_NULL || outFrameBase == ZR_NULL ||
        outStackSlot == ZR_NULL || depth > 32u) {
        return ZR_FALSE;
    }
    slotLayout = ZrCore_Function_FindFrameSlotLayout(function, stackSlot);
    if (slotLayout == ZR_NULL ||
        slotLayout->slotKind !=
                (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
        return ZR_FALSE;
    }
    if ((slotLayout->reserved0 &
         ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS) != 0u) {
        SZrStackFramePlace bindingPlace;
        SZrFunctionFrameBorrowedAliasBinding binding;
        SZrFunction *sourceFunction;
        TZrStackValuePointer sourceFrameBase;

        if ((slotLayout->reserved0 &
             (ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS |
              ZR_FUNCTION_FRAME_SLOT_FLAG_INDIRECT_ALIAS)) !=
                    (ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS |
                     ZR_FUNCTION_FRAME_SLOT_FLAG_INDIRECT_ALIAS) ||
            !ZrCore_Stack_MakeFramePlace(
                    state,
                    frameBase,
                    slotLayout->byteOffset,
                    (TZrUInt32)sizeof(binding),
                    (TZrUInt32)_Alignof(
                            SZrFunctionFrameBorrowedAliasBinding),
                    &bindingPlace)) {
            return ZR_FALSE;
        }
        memcpy(&binding, bindingPlace.address, sizeof(binding));
        if (binding.sourceCallInfo == ZR_NULL) {
            return ZR_FALSE;
        }
        sourceFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(
                state, binding.sourceCallInfo);
        sourceFrameBase = ZrCore_Function_StackAnchorRestore(
                state, &binding.sourceFrameBase);
        return function_resolve_frame_slot_reference_anchor(
                state,
                sourceFunction,
                sourceFrameBase,
                binding.sourceStackSlot,
                outFunction,
                outFrameBase,
                outStackSlot,
                depth + 1u);
    }

    *outFunction = function;
    ZrCore_Function_StackAnchorInit(state, frameBase, outFrameBase);
    *outStackSlot = stackSlot;
    return ZR_TRUE;
}

TZrBool ZrCore_Function_ResolveFrameSlotReferenceAnchor(
        SZrState *state,
        const SZrFunction *function,
        TZrStackValuePointer frameBase,
        TZrUInt32 stackSlot,
        const SZrFunction **outFunction,
        SZrFunctionStackAnchor *outFrameBase,
        TZrUInt32 *outStackSlot) {
    if (outFunction != ZR_NULL) {
        *outFunction = ZR_NULL;
    }
    if (outFrameBase != ZR_NULL) {
        outFrameBase->offset = (TZrMemoryOffset)-1;
    }
    if (outStackSlot != ZR_NULL) {
        *outStackSlot = 0u;
    }
    return function_resolve_frame_slot_reference_anchor(
            state,
            function,
            frameBase,
            stackSlot,
            outFunction,
            outFrameBase,
            outStackSlot,
            0u);
}

TZrBool ZrCore_Function_BindFrameSlotInlineArrayElement(
        SZrState *state,
        const SZrFunction *function,
        TZrStackValuePointer frameBase,
        TZrUInt32 aliasStackSlot,
        TZrUInt32 arrayStackSlot,
        TZrInt64 elementIndex) {
    const SZrFunctionFrameSlotLayout *aliasLayout;
    const SZrFunctionFrameSlotLayout *arrayLayout;
    const SZrTypeValue *arrayValue;
    SZrObject *arrayObject;
    SZrStackFramePlace bindingPlace;
    SZrStackFramePlace arrayPlace;
    SZrFunctionFrameIndirectAliasBinding binding;

    if (state == ZR_NULL || function == ZR_NULL || frameBase == ZR_NULL ||
        aliasStackSlot == arrayStackSlot) {
        return ZR_FALSE;
    }
    aliasLayout = ZrCore_Function_FindFrameSlotLayout(function, aliasStackSlot);
    arrayLayout = ZrCore_Function_FindFrameSlotLayout(function, arrayStackSlot);
    if (aliasLayout == ZR_NULL || arrayLayout == ZR_NULL ||
        aliasLayout->slotKind != ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT ||
        (aliasLayout->reserved0 &
         (ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS |
          ZR_FUNCTION_FRAME_SLOT_FLAG_INDIRECT_ALIAS)) !=
                (ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS |
                 ZR_FUNCTION_FRAME_SLOT_FLAG_INDIRECT_ALIAS) ||
        arrayLayout->slotKind != ZR_FUNCTION_FRAME_SLOT_KIND_VALUE ||
        arrayLayout->byteSize < (TZrUInt32)sizeof(SZrTypeValue) ||
        aliasLayout->typeLayoutId == ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE ||
        !ZrCore_Stack_MakeFramePlace(
                state,
                frameBase,
                aliasLayout->byteOffset,
                (TZrUInt32)sizeof(binding),
                (TZrUInt32)_Alignof(SZrFunctionFrameIndirectAliasBinding),
                &bindingPlace) ||
        !ZrCore_Function_MakeFrameSlotPlace(
                state,
                function,
                frameBase,
                arrayStackSlot,
                &arrayPlace)) {
        return ZR_FALSE;
    }

    arrayValue = (const SZrTypeValue *)arrayPlace.address;
    if (arrayValue == ZR_NULL || arrayValue->type != ZR_VALUE_TYPE_ARRAY ||
        arrayValue->value.object == ZR_NULL) {
        return ZR_FALSE;
    }
    arrayObject = ZR_CAST_OBJECT(state, arrayValue->value.object);
    if (arrayObject == ZR_NULL ||
        !ZrCore_Object_TryGetInlineArrayElementOffset(
                state,
                arrayObject,
                function,
                aliasLayout->typeLayoutId,
                elementIndex,
                &binding.ownerByteOffset)) {
        return ZR_FALSE;
    }
    binding.ownerStackSlot = arrayStackSlot;
    memcpy(bindingPlace.address, &binding, sizeof(binding));
    return ZR_TRUE;
}

TZrBool ZrCore_Function_BindFrameSlotBorrowedAlias(
        SZrState *state,
        const SZrFunction *function,
        TZrStackValuePointer frameBase,
        TZrUInt32 aliasStackSlot,
        SZrCallInfo *sourceCallInfo,
        TZrStackValuePointer sourceFrameBase,
        TZrUInt32 sourceStackSlot) {
    const SZrFunctionFrameSlotLayout *aliasLayout;
    SZrFunction *sourceFunction;
    const SZrFunctionFrameSlotLayout *sourceLayout;
    SZrStackFramePlace bindingPlace;
    SZrStackFramePlace sourcePlace;
    SZrFunctionFrameBorrowedAliasBinding binding;

    if (state == ZR_NULL || function == ZR_NULL || frameBase == ZR_NULL ||
        sourceCallInfo == ZR_NULL || sourceFrameBase == ZR_NULL) {
        return ZR_FALSE;
    }
    aliasLayout = ZrCore_Function_FindFrameSlotLayout(function, aliasStackSlot);
    sourceFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(
            state, sourceCallInfo);
    if (sourceFunction == ZR_NULL) {
        return ZR_FALSE;
    }
    sourceLayout = ZrCore_Function_FindFrameSlotLayout(
            sourceFunction, sourceStackSlot);
    if (aliasLayout == ZR_NULL || sourceLayout == ZR_NULL ||
        aliasLayout->slotKind !=
                (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT ||
        sourceLayout->slotKind !=
                (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT ||
        (aliasLayout->reserved0 &
         (ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS |
          ZR_FUNCTION_FRAME_SLOT_FLAG_INDIRECT_ALIAS |
          ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS)) !=
                (ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS |
                 ZR_FUNCTION_FRAME_SLOT_FLAG_INDIRECT_ALIAS |
                 ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS) ||
        aliasLayout->byteSize != sourceLayout->byteSize ||
        sourceLayout->byteAlign < aliasLayout->byteAlign ||
        !ZrCore_Stack_MakeFramePlace(
                state,
                frameBase,
                aliasLayout->byteOffset,
                (TZrUInt32)sizeof(binding),
                (TZrUInt32)_Alignof(SZrFunctionFrameBorrowedAliasBinding),
                &bindingPlace) ||
        !ZrCore_Function_MakeFrameSlotPlace(
                state,
                sourceFunction,
                sourceFrameBase,
                sourceStackSlot,
                &sourcePlace)) {
        return ZR_FALSE;
    }

    memset(&binding, 0, sizeof(binding));
    binding.sourceCallInfo = sourceCallInfo;
    binding.sourceStackSlot = sourceStackSlot;
    ZrCore_Function_StackAnchorInit(
            state, sourceFrameBase, &binding.sourceFrameBase);
    memcpy(bindingPlace.address, &binding, sizeof(binding));
    return ZR_TRUE;
}

TZrBool ZrCore_Function_CopyFrameSlotInline(struct SZrState *state,
                                            const SZrTypeLayout *layout,
                                            const SZrFunction *destinationFunction,
                                            TZrStackValuePointer destinationFrameBase,
                                            TZrUInt32 destinationStackSlot,
                                            const SZrFunction *sourceFunction,
                                            TZrStackValuePointer sourceFrameBase,
                                            TZrUInt32 sourceStackSlot) {
    const SZrFunctionFrameSlotLayout *destinationLayout =
            ZrCore_Function_FindFrameSlotLayout(destinationFunction, destinationStackSlot);
    const SZrFunctionFrameSlotLayout *sourceLayout =
            ZrCore_Function_FindFrameSlotLayout(sourceFunction, sourceStackSlot);
    SZrStackFramePlace destinationPlace;
    SZrStackFramePlace sourcePlace;
    SZrTypeLayoutRegistryView registry;
    TZrBool hasRegistry;

    if (!function_frame_slot_matches_layout_kind(destinationLayout, layout) ||
        !function_frame_slot_matches_layout_kind(sourceLayout, layout)) {
        return ZR_FALSE;
    }

    if (!ZrCore_Function_MakeFrameSlotPlace(state,
                                            destinationFunction,
                                            destinationFrameBase,
                                            destinationStackSlot,
                                            &destinationPlace) ||
        !ZrCore_Function_MakeFrameSlotPlace(state,
                                            sourceFunction,
                                            sourceFrameBase,
                                            sourceStackSlot,
                                            &sourcePlace) ||
        destinationPlace.byteSize < layout->byteSize ||
        sourcePlace.byteSize < layout->byteSize ||
        destinationPlace.byteAlign < layout->byteAlign ||
        sourcePlace.byteAlign < layout->byteAlign) {
        return ZR_FALSE;
    }

    hasRegistry = ZrCore_Function_GetNestedTypeLayoutRegistry(
            state, destinationFunction, destinationLayout->typeLayoutId, layout, &registry);
    if (!hasRegistry) {
        hasRegistry = ZrCore_Function_GetNestedTypeLayoutRegistry(
                state, sourceFunction, sourceLayout->typeLayoutId, layout, &registry);
    }
    if (hasRegistry) {
        return ZrCore_TypeLayout_CopyInlineWithRegistry(
                state,
                layout,
                &registry,
                destinationPlace.address,
                sourcePlace.address);
    }
    return ZrCore_TypeLayout_CopyInline(
            state, layout, destinationPlace.address, sourcePlace.address);
}

TZrBool ZrCore_Function_CopyObjectValueToFrameSlotInline(struct SZrState *state,
                                                         const SZrFunction *destinationFunction,
                                                         TZrStackValuePointer destinationFrameBase,
                                                         TZrUInt32 destinationStackSlot,
                                                         const struct SZrTypeValue *sourceValue) {
    const SZrFunctionFrameSlotLayout *destinationLayout =
            ZrCore_Function_FindFrameSlotLayout(destinationFunction, destinationStackSlot);
    SZrStackFramePlace destinationPlace;

    if (destinationLayout == ZR_NULL ||
        destinationLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT ||
        !ZrCore_Function_MakeFrameSlotPlace(state,
                                            destinationFunction,
                                            destinationFrameBase,
                                            destinationStackSlot,
                                            &destinationPlace)) {
        return ZR_FALSE;
    }

    return ZrCore_Function_CopyObjectValueToInlineStorage(state,
                                                          destinationFunction,
                                                          destinationLayout->typeLayoutId,
                                                          destinationPlace.address,
                                                          destinationPlace.byteSize,
                                                          sourceValue);
}

TZrBool ZrCore_Function_CopyFrameSlotInlineToObjectValue(struct SZrState *state,
                                                         const SZrFunction *sourceFunction,
                                                         TZrStackValuePointer sourceFrameBase,
                                                         TZrUInt32 sourceStackSlot,
                                                         struct SZrTypeValue *outValue) {
    const SZrFunctionFrameSlotLayout *sourceLayout =
            ZrCore_Function_FindFrameSlotLayout(sourceFunction, sourceStackSlot);
    SZrStackFramePlace sourcePlace;

    if (sourceLayout == ZR_NULL ||
        sourceLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT ||
        !ZrCore_Function_MakeFrameSlotPlace(state,
                                            sourceFunction,
                                            sourceFrameBase,
                                            sourceStackSlot,
                                            &sourcePlace)) {
        if (outValue != ZR_NULL) {
            ZrCore_Value_ResetAsNull(outValue);
        }
        return ZR_FALSE;
    }

    return ZrCore_Function_CopyInlineStorageToObjectValue(state,
                                                          sourceFunction,
                                                          sourceLayout->typeLayoutId,
                                                          (const TZrByte *)sourcePlace.address,
                                                          sourcePlace.byteSize,
                                                          outValue);
}

TZrBool ZrCore_Function_CopyInlineFrameParameters(struct SZrState *state,
                                                  const SZrFunction *calleeFunction,
                                                  TZrStackValuePointer calleeFrameBase,
                                                  const SZrFunction *callerFunction,
                                                  TZrStackValuePointer callerFrameBase,
                                                  TZrUInt32 callerArgumentStartSlot,
                                                  FZrFunctionFrameTypeLayoutResolver resolver,
                                                  TZrPtr resolverUserData) {
    if (calleeFunction == ZR_NULL || callerFunction == ZR_NULL ||
        calleeFrameBase == ZR_NULL || callerFrameBase == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrUInt32 index = 0u; index < calleeFunction->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *parameterLayout = &calleeFunction->frameSlotLayouts[index];
        const SZrFunctionFrameSlotLayout *sourceLayout;
        const SZrTypeLayout *typeLayout;
        const SZrTypeValue *sourceValue;
        TZrUInt32 sourceArgumentIndex;
        TZrUInt32 sourceStackSlot;

        if (!parameterLayout->isParameter ||
            (parameterLayout->reserved0 &
             ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS) != 0u ||
            parameterLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
            continue;
        }

        sourceArgumentIndex = function_frame_parameter_index_for_stack_slot(calleeFunction, parameterLayout->stackSlot);
        if (resolver == ZR_NULL || callerArgumentStartSlot > UINT32_MAX - sourceArgumentIndex) {
            return ZR_FALSE;
        }

        typeLayout = resolver(calleeFunction, parameterLayout->typeLayoutId, resolverUserData);
        if (!function_frame_slot_matches_layout_kind(parameterLayout, typeLayout)) {
            return ZR_FALSE;
        }

        sourceStackSlot = callerArgumentStartSlot + sourceArgumentIndex;
        if (ZrCore_Function_CopyFrameSlotInline(state,
                                                typeLayout,
                                                calleeFunction,
                                                calleeFrameBase,
                                                parameterLayout->stackSlot,
                                                callerFunction,
                                                callerFrameBase,
                                                sourceStackSlot)) {
            continue;
        }

        sourceLayout = ZrCore_Function_FindFrameSlotLayout(callerFunction, sourceStackSlot);
        sourceValue = ZR_NULL;
        if (sourceLayout == ZR_NULL) {
            sourceValue = ZrCore_Stack_GetValue(callerFrameBase + sourceStackSlot);
        } else if (sourceLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE &&
                   sourceLayout->byteSize >= (TZrUInt32)sizeof(SZrTypeValue)) {
            SZrStackFramePlace sourcePlace;
            if (!ZrCore_Function_MakeFrameSlotPlace(state,
                                                    callerFunction,
                                                    callerFrameBase,
                                                    sourceStackSlot,
                                                    &sourcePlace)) {
                return ZR_FALSE;
            }
            sourceValue = (const SZrTypeValue *)sourcePlace.address;
        }

        if (sourceValue == ZR_NULL ||
            !ZrCore_Function_CopyObjectValueToFrameSlotInline(state,
                                                              calleeFunction,
                                                              calleeFrameBase,
                                                              parameterLayout->stackSlot,
                                                              sourceValue)) {
            return ZR_FALSE;
        }
    }

    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool function_copy_direct_value_frame_parameters(
        struct SZrState *state,
        const SZrFunction *calleeFunction,
        TZrStackValuePointer calleeFrameBase,
        TZrStackValuePointer argumentBase,
        TZrSize argumentsCount,
        SZrProfileRuntime *profileRuntime) {
    TZrUInt32 parameterIndex = 0u;

    if (!function_direct_frame_span_fits_stack(
                state, calleeFrameBase, calleeFunction->frameByteSize)) {
        return ZR_FALSE;
    }

    for (TZrUInt32 index = 0u;
         index < calleeFunction->directValueParameterScanLength;
         index++) {
        const SZrFunctionFrameSlotLayout *parameterLayout =
                &calleeFunction->frameSlotLayouts[index];
        const SZrTypeValue *sourceValue;
        SZrTypeValue *byteDestination;
        SZrTypeValue *denseDestination;

        if (ZR_UNLIKELY(profileRuntime != ZR_NULL &&
                        profileRuntime->recordHelpers)) {
            profileRuntime->helperCounts[
                    ZR_PROFILE_HELPER_FRAME_VALUE_PARAMETER_LAYOUT_VISIT]++;
        }
        if (!parameterLayout->isParameter) {
            continue;
        }
        if (parameterIndex >= argumentsCount) {
            break;
        }

        sourceValue = ZrCore_Stack_GetValue(argumentBase + parameterIndex);
        byteDestination =
                (SZrTypeValue *)((TZrByte *)calleeFrameBase +
                                 parameterLayout->byteOffset);
        denseDestination = ZrCore_Stack_GetValue(
                calleeFrameBase + parameterLayout->stackSlot);
        function_record_value_parameter_copy(profileRuntime, ZR_TRUE);

        if (byteDestination != sourceValue) {
            ZrCore_Value_Copy(state, byteDestination, sourceValue);
        }
        if (denseDestination != sourceValue) {
            ZrCore_Value_Copy(state, denseDestination, byteDestination);
        }

        parameterIndex++;
        if (parameterIndex >= argumentsCount) {
            break;
        }
    }

    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool function_copy_packed_direct_value_frame_parameters(
        struct SZrState *state,
        const SZrFunction *calleeFunction,
        TZrStackValuePointer calleeFrameBase,
        TZrStackValuePointer argumentBase,
        TZrSize argumentsCount,
        SZrProfileRuntime *profileRuntime) {
    TZrSize parameterCount = calleeFunction->parameterCount;
    TZrByte *byteValueBase;

    if (!function_direct_frame_span_fits_stack(
                state, calleeFrameBase, calleeFunction->frameByteSize)) {
        return ZR_FALSE;
    }
    if (argumentsCount < parameterCount) {
        parameterCount = argumentsCount;
    }
    byteValueBase =
            (TZrByte *)calleeFrameBase +
            calleeFunction->stackSize * sizeof(SZrTypeValueOnStack);

    for (TZrUInt32 index = 0u; index < parameterCount; index++) {
        const SZrTypeValue *sourceValue =
                ZrCore_Stack_GetValue(argumentBase + index);
        SZrTypeValue *byteDestination =
                (SZrTypeValue *)(byteValueBase +
                                 index * sizeof(SZrTypeValueOnStack));
        SZrTypeValue *denseDestination =
                ZrCore_Stack_GetValue(calleeFrameBase + index);

        if (ZR_UNLIKELY(profileRuntime != ZR_NULL &&
                        profileRuntime->recordHelpers)) {
            profileRuntime->helperCounts[
                    ZR_PROFILE_HELPER_FRAME_VALUE_PARAMETER_LAYOUT_VISIT]++;
        }
        function_record_value_parameter_copy(profileRuntime, ZR_TRUE);
        if (byteDestination != sourceValue) {
            ZrCore_Value_Copy(state, byteDestination, sourceValue);
        }
        if (denseDestination != sourceValue) {
            ZrCore_Value_Copy(state, denseDestination, byteDestination);
        }
    }

    return ZR_TRUE;
}

TZrBool ZrCore_Function_CopyValueFrameParameters(struct SZrState *state,
                                                 const SZrFunction *calleeFunction,
                                                 TZrStackValuePointer calleeFrameBase,
                                                 TZrStackValuePointer argumentBase,
                                                 TZrSize argumentsCount) {
    SZrProfileRuntime *profileRuntime;
    TZrBool directParameterSummary;

    if (state == ZR_NULL || calleeFunction == ZR_NULL ||
        calleeFrameBase == ZR_NULL || argumentBase == ZR_NULL) {
        return ZR_FALSE;
    }
    profileRuntime = state->global != ZR_NULL
                             ? state->global->profileRuntime
                             : ZR_NULL;
    if (argumentsCount == 0u) {
        if (ZR_UNLIKELY(profileRuntime != ZR_NULL &&
                        profileRuntime->recordHelpers)) {
            profileRuntime->helperCounts[
                    ZR_PROFILE_HELPER_FRAME_VALUE_PARAMETER_COPY_EMPTY]++;
        }
        return ZR_TRUE;
    }
    directParameterSummary =
            function_has_direct_value_parameter_summary(calleeFunction);
    if (directParameterSummary) {
        if (ZrCore_Function_HasDirectValueFrameSlotSummary(calleeFunction)) {
            return function_copy_packed_direct_value_frame_parameters(
                    state,
                    calleeFunction,
                    calleeFrameBase,
                    argumentBase,
                    argumentsCount,
                    profileRuntime);
        }
        return function_copy_direct_value_frame_parameters(
                state,
                calleeFunction,
                calleeFrameBase,
                argumentBase,
                argumentsCount,
                profileRuntime);
    }
    for (TZrUInt32 index = 0u;
         index < calleeFunction->frameSlotLayoutLength;
         index++) {
        const SZrFunctionFrameSlotLayout *parameterLayout = &calleeFunction->frameSlotLayouts[index];
        TZrUInt32 parameterIndex;
        SZrStackFramePlace destinationPlace;
        TZrBool direct;

        if (ZR_UNLIKELY(profileRuntime != ZR_NULL &&
                        profileRuntime->recordHelpers)) {
            profileRuntime->helperCounts[
                    ZR_PROFILE_HELPER_FRAME_VALUE_PARAMETER_LAYOUT_VISIT]++;
        }

        if (!parameterLayout->isParameter) {
            continue;
        }

        parameterIndex = function_frame_parameter_index_for_stack_slot(
                calleeFunction, parameterLayout->stackSlot);
        if (parameterIndex >= argumentsCount) {
            continue;
        }

        if (parameterLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE ||
            parameterLayout->byteSize < (TZrUInt32)sizeof(SZrTypeValue)) {
            continue;
        }

        if (!function_make_value_parameter_place(state,
                                                 calleeFunction,
                                                 calleeFrameBase,
                                                 parameterLayout,
                                                 &destinationPlace,
                                                 &direct)) {
            return ZR_FALSE;
        }
        function_record_value_parameter_copy(profileRuntime, direct);

        {
            const SZrTypeValue *sourceValue = ZrCore_Stack_GetValue(argumentBase + parameterIndex);
            SZrTypeValue *byteDestination = (SZrTypeValue *)destinationPlace.address;
            SZrTypeValue *denseDestination = ZrCore_Stack_GetValue(calleeFrameBase + parameterLayout->stackSlot);

            function_frame_reset_value_parameter_destination(state, byteDestination);
            ZrCore_Value_Copy(state, byteDestination, sourceValue);
            if (denseDestination != byteDestination &&
                !ZrCore_Value_SlotsOverlapNoProfile(byteDestination, denseDestination)) {
                function_frame_reset_value_parameter_destination(state, denseDestination);
                ZrCore_Value_Copy(state, denseDestination, byteDestination);
            }
        }
    }

    return ZR_TRUE;
}

static TZrBool function_copy_value_frame_parameters_legacy(struct SZrState *state,
                                                          const SZrFunction *calleeFunction,
                                                          TZrStackValuePointer calleeFrameBase,
                                                          const SZrFunction *sourceFunction,
                                                          TZrStackValuePointer sourceFrameBase,
                                                          TZrUInt32 sourceArgumentStartSlot,
                                                          TZrSize argumentsCount) {
    SZrProfileRuntime *profileRuntime;
    TZrBool directParameterSummary;
    TZrUInt32 summaryParameterIndex = 0u;
    TZrUInt32 layoutScanLength;

    if (state == ZR_NULL || calleeFunction == ZR_NULL || sourceFunction == ZR_NULL ||
        calleeFrameBase == ZR_NULL || sourceFrameBase == ZR_NULL) {
        return ZR_FALSE;
    }
    profileRuntime = state->global != ZR_NULL
                             ? state->global->profileRuntime
                             : ZR_NULL;
    if (argumentsCount == 0u) {
        if (ZR_UNLIKELY(profileRuntime != ZR_NULL &&
                        profileRuntime->recordHelpers)) {
            profileRuntime->helperCounts[
                    ZR_PROFILE_HELPER_FRAME_VALUE_PARAMETER_COPY_EMPTY]++;
        }
        return ZR_TRUE;
    }
    directParameterSummary =
            function_has_direct_value_parameter_summary(calleeFunction);
    layoutScanLength = directParameterSummary
                               ? calleeFunction->directValueParameterScanLength
                               : calleeFunction->frameSlotLayoutLength;

    for (TZrUInt32 index = 0u; index < layoutScanLength; index++) {
        const SZrFunctionFrameSlotLayout *parameterLayout = &calleeFunction->frameSlotLayouts[index];
        const SZrFunctionFrameSlotLayout *sourceLayout;
        const SZrTypeValue *denseSourceValue;
        const SZrTypeValue *sourceValue = ZR_NULL;
        TZrUInt32 parameterIndex;
        TZrUInt32 sourceStackSlot;
        SZrStackFramePlace destinationPlace;
        TZrBool direct;

        if (ZR_UNLIKELY(profileRuntime != ZR_NULL &&
                        profileRuntime->recordHelpers)) {
            profileRuntime->helperCounts[
                    ZR_PROFILE_HELPER_FRAME_VALUE_PARAMETER_LAYOUT_VISIT]++;
        }

        if (!parameterLayout->isParameter) {
            continue;
        }

        parameterIndex = directParameterSummary
                                 ? summaryParameterIndex++
                                 : function_frame_parameter_index_for_stack_slot(
                                           calleeFunction,
                                           parameterLayout->stackSlot);
        if (parameterIndex >= argumentsCount || sourceArgumentStartSlot > UINT32_MAX - parameterIndex) {
            if (directParameterSummary && parameterIndex >= argumentsCount) {
                break;
            }
            continue;
        }

        if (parameterLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE ||
            parameterLayout->byteSize < (TZrUInt32)sizeof(SZrTypeValue)) {
            continue;
        }

        if (!function_make_value_parameter_place(state,
                                                 calleeFunction,
                                                 calleeFrameBase,
                                                 parameterLayout,
                                                 &destinationPlace,
                                                 &direct)) {
            return ZR_FALSE;
        }

        sourceStackSlot = sourceArgumentStartSlot + parameterIndex;
        denseSourceValue = ZrCore_Stack_GetValue(sourceFrameBase + sourceStackSlot);
        sourceLayout = ZrCore_Function_FindFrameSlotLayout(sourceFunction, sourceStackSlot);
        if (sourceLayout == ZR_NULL) {
            sourceValue = denseSourceValue;
        } else if (sourceLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE &&
                   sourceLayout->byteSize >= (TZrUInt32)sizeof(SZrTypeValue)) {
            SZrStackFramePlace sourcePlace;
            TZrBool sourceDirect;
            if (!function_make_value_parameter_place(state,
                                                     sourceFunction,
                                                     sourceFrameBase,
                                                     sourceLayout,
                                                     &sourcePlace,
                                                     &sourceDirect)) {
                return ZR_FALSE;
            }
            direct = (TZrBool)(direct && sourceDirect);
            sourceValue = function_value_argument_source(
                    state, sourceFrameBase, (const SZrTypeValue *)sourcePlace.address, denseSourceValue);
        }

        if (sourceValue == ZR_NULL) {
            return ZR_FALSE;
        }
        function_record_value_parameter_copy(profileRuntime, direct);

        {
            SZrTypeValue *byteDestination = (SZrTypeValue *)destinationPlace.address;
            SZrTypeValue *denseDestination = ZrCore_Stack_GetValue(calleeFrameBase + parameterLayout->stackSlot);

            function_frame_reset_value_parameter_destination(state, byteDestination);
            ZrCore_Value_Copy(state, byteDestination, sourceValue);
            if (denseDestination != byteDestination &&
                !ZrCore_Value_SlotsOverlapNoProfile(byteDestination, denseDestination)) {
                function_frame_reset_value_parameter_destination(state, denseDestination);
                ZrCore_Value_Copy(state, denseDestination, byteDestination);
            }
        }
        if (directParameterSummary &&
            summaryParameterIndex >= argumentsCount) {
            break;
        }
    }

    return ZR_TRUE;
}

TZrBool ZrCore_Function_CopyValueFrameParametersFromFrame(
        struct SZrState *state, const SZrFunction *calleeFunction,
        TZrStackValuePointer calleeFrameBase, const SZrFunction *sourceFunction,
        TZrStackValuePointer sourceFrameBase, TZrUInt32 sourceArgumentStartSlot,
        TZrSize argumentsCount) {
    EZrExecutionTransferStatus status = ZrCore_Function_StageValueFrameParameters(
            state, calleeFunction, calleeFrameBase, sourceFunction, sourceFrameBase,
            sourceArgumentStartSlot, argumentsCount, ZR_NULL);
    if (status == ZR_EXECUTION_TRANSFER_UNSUPPORTED) {
        return function_copy_value_frame_parameters_legacy(state, calleeFunction,
                calleeFrameBase, sourceFunction, sourceFrameBase,
                sourceArgumentStartSlot, argumentsCount);
    }
    return (TZrBool)(status == ZR_EXECUTION_TRANSFER_OK);
}

static TZrBool function_visit_frame_gc_values(struct SZrState *state,
                                              const SZrFunction *function,
                                              TZrStackValuePointer frameBase,
                                              FZrFunctionFrameTypeLayoutResolver resolver,
                                              TZrPtr resolverUserData,
                                              FZrFunctionFrameGcValueVisitor visitor,
                                              TZrPtr visitorUserData,
                                              TZrBool includeValueSlots) {
    SZrTypeLayoutRegistryView registry;
    TZrBool hasRegistry;

    if (function == ZR_NULL || frameBase == ZR_NULL || visitor == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout = &function->frameSlotLayouts[index];
        const SZrTypeLayout *typeLayout;
        SZrStackFramePlace place;

        if ((slotLayout->reserved0 & ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS) != 0u) {
            continue;
        }
        if (includeValueSlots &&
            slotLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE) {
            if (slotLayout->byteSize < (TZrUInt32)sizeof(SZrTypeValue)) {
                continue;
            }
            if (!ZrCore_Function_MakeFrameSlotPlace(state, function, frameBase, slotLayout->stackSlot, &place)) {
                return ZR_FALSE;
            }
            visitor(state, (SZrTypeValue *)place.address, visitorUserData);
            continue;
        }

        if ((slotLayout->reserved0 & ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS) != 0u ||
            slotLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
            continue;
        }

        if (resolver == ZR_NULL) {
            return ZR_FALSE;
        }

        typeLayout = resolver(function, slotLayout->typeLayoutId, resolverUserData);
        if (!function_frame_slot_matches_layout_kind(slotLayout, typeLayout) ||
            !ZrCore_Function_MakeFrameSlotPlace(state, function, frameBase, slotLayout->stackSlot, &place)) {
            return ZR_FALSE;
        }

        hasRegistry = ZrCore_Function_GetNestedTypeLayoutRegistry(
                state, function, slotLayout->typeLayoutId, typeLayout, &registry);
        if (hasRegistry) {
            if (!ZrCore_TypeLayout_VisitGcValuesWithRegistry(
                        state,
                        typeLayout,
                        &registry,
                        place.address,
                        visitor,
                        visitorUserData)) {
                return ZR_FALSE;
            }
        } else {
            ZrCore_TypeLayout_VisitGcValues(
                    state, typeLayout, place.address, visitor, visitorUserData);
        }
    }

    return ZR_TRUE;
}

TZrBool ZrCore_Function_VisitInlineFrameGcValues(struct SZrState *state,
                                                 const SZrFunction *function,
                                                 TZrStackValuePointer frameBase,
                                                 FZrFunctionFrameTypeLayoutResolver resolver,
                                                 TZrPtr resolverUserData,
                                                 FZrFunctionFrameGcValueVisitor visitor,
                                                 TZrPtr visitorUserData) {
    return function_visit_frame_gc_values(state,
                                          function,
                                          frameBase,
                                          resolver,
                                          resolverUserData,
                                          visitor,
                                          visitorUserData,
                                          ZR_FALSE);
}

TZrBool ZrCore_Function_VisitFrameGcValues(struct SZrState *state,
                                           const SZrFunction *function,
                                           TZrStackValuePointer frameBase,
                                           FZrFunctionFrameTypeLayoutResolver resolver,
                                           TZrPtr resolverUserData,
                                           FZrFunctionFrameGcValueVisitor visitor,
                                           TZrPtr visitorUserData) {
    return function_visit_frame_gc_values(state,
                                          function,
                                          frameBase,
                                          resolver,
                                          resolverUserData,
                                          visitor,
                                          visitorUserData,
                                          ZR_TRUE);
}

static TZrBool function_frame_is_constructor(const SZrFunction *function) {
    TZrNativeString name;

    if (function == ZR_NULL || function->functionName == ZR_NULL) {
        return ZR_FALSE;
    }
    name = ZrCore_String_GetNativeString(function->functionName);
    return (TZrBool)(name != ZR_NULL &&
                     ZrCore_NativeString_Compare(name, "constructor") == 0);
}

static TZrBool function_frame_get_constructor_initialized_field_bitmap_layout(
        const SZrFunction *function,
        FZrFunctionFrameTypeLayoutResolver resolver,
        TZrPtr resolverUserData,
        TZrBool requireCanonicalLayoutIdentity,
        TZrUInt32 *outBitmapByteOffset,
        TZrUInt32 *outInitializedFieldWordCount) {
    const SZrFunctionFrameSlotLayout *receiverLayout;
    const SZrTypeLayout *receiverTypeLayout;
    TZrUInt32 wordCount;
    TZrUInt32 byteCount;
    TZrUInt32 bitmapOffset;

    if (outBitmapByteOffset != ZR_NULL) {
        *outBitmapByteOffset = 0u;
    }
    if (outInitializedFieldWordCount != ZR_NULL) {
        *outInitializedFieldWordCount = 0u;
    }
    if (function == ZR_NULL || resolver == ZR_NULL ||
        outBitmapByteOffset == ZR_NULL ||
        outInitializedFieldWordCount == ZR_NULL ||
        !function_frame_is_constructor(function)) {
        return ZR_FALSE;
    }

    receiverLayout = ZrCore_Function_FindFrameSlotLayout(function, 0u);
    if (receiverLayout == ZR_NULL || !receiverLayout->isParameter ||
        receiverLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT ||
        (receiverLayout->reserved0 &
         ZR_FUNCTION_FRAME_SLOT_FLAG_CONSTRUCTOR_INITIALIZATION_BITMAP) == 0u) {
        return ZR_FALSE;
    }
    receiverTypeLayout = resolver(function, receiverLayout->typeLayoutId, resolverUserData);
    if (!function_frame_slot_matches_layout_kind(receiverLayout, receiverTypeLayout) ||
        !ZrCore_TypeLayout_Validate(receiverTypeLayout) ||
        (receiverTypeLayout->byteSize != receiverLayout->byteSize &&
         (resolver != ZrCore_Function_ResolvePrototypeFrameTypeLayout ||
          !ZrCore_Function_ValidatePrototypeFrameTypeLayoutStorage(
                  function, receiverLayout->typeLayoutId,
                  receiverLayout->byteSize, receiverLayout->byteAlign,
                  (SZrState *)resolverUserData))) ||
        receiverTypeLayout->byteAlign != receiverLayout->byteAlign ||
        (requireCanonicalLayoutIdentity &&
         receiverTypeLayout->cTypeId != receiverLayout->typeLayoutId) ||
        receiverTypeLayout->fieldCount == 0u ||
        receiverTypeLayout->fieldCount > UINT32_MAX - 63u) {
        return ZR_FALSE;
    }

    wordCount = (receiverTypeLayout->fieldCount + 63u) / 64u;
    if (wordCount > UINT32_MAX / (TZrUInt32)sizeof(TZrUInt64)) {
        return ZR_FALSE;
    }
    byteCount = wordCount * (TZrUInt32)sizeof(TZrUInt64);
    if (function->frameByteAlign < (TZrUInt32)_Alignof(TZrUInt64) ||
        function->frameByteSize < byteCount) {
        return ZR_FALSE;
    }
    bitmapOffset = function->frameByteSize - byteCount;
    if ((bitmapOffset % (TZrUInt32)_Alignof(TZrUInt64)) != 0u) {
        return ZR_FALSE;
    }

    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout = &function->frameSlotLayouts[index];
        TZrUInt32 storageSize = slotLayout->byteSize;

        if ((slotLayout->reserved0 & ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS) != 0u) {
            storageSize = (TZrUInt32)sizeof(SZrFunctionFrameBorrowedAliasBinding);
        } else if ((slotLayout->reserved0 &
                    ZR_FUNCTION_FRAME_SLOT_FLAG_INDIRECT_ALIAS) != 0u) {
            storageSize = (TZrUInt32)sizeof(SZrFunctionFrameIndirectAliasBinding);
        }
        if (storageSize == 0u ||
            slotLayout->byteOffset > bitmapOffset ||
            storageSize > bitmapOffset - slotLayout->byteOffset) {
            return ZR_FALSE;
        }
    }

    *outBitmapByteOffset = bitmapOffset;
    *outInitializedFieldWordCount = wordCount;
    return ZR_TRUE;
}

TZrBool ZrCore_Function_GetInlineConstructorInitializedFieldBitmapLayout(
        struct SZrState *state,
        const SZrFunction *function,
        TZrUInt32 *outBitmapByteOffset,
        TZrUInt32 *outInitializedFieldWordCount) {
    return function_frame_get_constructor_initialized_field_bitmap_layout(
            function,
            ZrCore_Function_ResolvePrototypeFrameTypeLayout,
            state,
            ZR_TRUE,
            outBitmapByteOffset,
            outInitializedFieldWordCount);
}

static TZrBool function_frame_get_constructor_initialized_field_bitmap(
        const SZrFunction *function,
        TZrStackValuePointer frameBase,
        FZrFunctionFrameTypeLayoutResolver resolver,
        TZrPtr resolverUserData,
        TZrBool requireCanonicalLayoutIdentity,
        const TZrUInt64 **outInitializedFieldWords,
        TZrUInt32 *outInitializedFieldWordCount) {
    TZrUInt32 bitmapOffset;

    if (outInitializedFieldWords != ZR_NULL) {
        *outInitializedFieldWords = ZR_NULL;
    }
    if (outInitializedFieldWordCount != ZR_NULL) {
        *outInitializedFieldWordCount = 0u;
    }
    if (frameBase == ZR_NULL || outInitializedFieldWords == ZR_NULL ||
        outInitializedFieldWordCount == ZR_NULL ||
        !function_frame_get_constructor_initialized_field_bitmap_layout(
                function,
                resolver,
                resolverUserData,
                requireCanonicalLayoutIdentity,
                &bitmapOffset,
                outInitializedFieldWordCount)) {
        return ZR_FALSE;
    }

    *outInitializedFieldWords =
            (const TZrUInt64 *)((const TZrByte *)frameBase + bitmapOffset);
    return ZR_TRUE;
}

TZrBool ZrCore_Function_GetInlineConstructorInitializedFieldBitmap(
        struct SZrState *state,
        const SZrFunction *function,
        TZrStackValuePointer frameBase,
        const TZrUInt64 **outInitializedFieldWords,
        TZrUInt32 *outInitializedFieldWordCount) {
    return function_frame_get_constructor_initialized_field_bitmap(
            function,
            frameBase,
            ZrCore_Function_ResolvePrototypeFrameTypeLayout,
            state,
            ZR_TRUE,
            outInitializedFieldWords,
            outInitializedFieldWordCount);
}

TZrBool ZrCore_Function_MarkInlineConstructorFieldInitialized(
        struct SZrState *state,
        const SZrFunction *function,
        TZrStackValuePointer frameBase,
        TZrUInt32 receiverStackSlot,
        struct SZrString *memberName) {
    const TZrUInt64 *initializedFieldWords;
    TZrUInt32 initializedFieldWordCount;
    const SZrFunctionFrameSlotLayout *rootLayout;
    const SZrFunctionFrameSlotLayout *receiverLayout;
    const SZrTypeLayout *rootTypeLayout;
    SZrFunctionFrameFieldLayout fieldLayout;
    SZrStackFramePlace rootPlace;
    SZrStackFramePlace receiverPlace;
    TZrUInt32 relativeReceiverOffset;
    TZrUInt32 writeOffset;
    TZrUInt32 writeEnd;

    if (state == ZR_NULL || memberName == ZR_NULL ||
        !ZrCore_Function_GetInlineConstructorInitializedFieldBitmap(
                state,
                function,
                frameBase,
                &initializedFieldWords,
                &initializedFieldWordCount)) {
        return ZR_FALSE;
    }
    rootLayout = ZrCore_Function_FindFrameSlotLayout(function, 0u);
    receiverLayout = ZrCore_Function_FindFrameSlotLayout(function, receiverStackSlot);
    if (rootLayout == ZR_NULL || receiverLayout == ZR_NULL) {
        return ZR_FALSE;
    }
    rootTypeLayout = ZrCore_Function_ResolvePrototypeFrameTypeLayout(
            function, rootLayout->typeLayoutId, state);
    if (rootTypeLayout == ZR_NULL || rootTypeLayout->fields == ZR_NULL ||
        !ZrCore_Function_MakeFrameSlotPlace(state, function, frameBase, 0u, &rootPlace) ||
        !ZrCore_Function_MakeFrameSlotPlace(
                state, function, frameBase, receiverStackSlot, &receiverPlace) ||
        !ZrCore_Function_ResolvePrototypeFrameFieldLayout(
                state,
                function,
                receiverLayout->typeLayoutId,
                memberName,
                &fieldLayout)) {
        return ZR_FALSE;
    }
    if ((const TZrByte *)receiverPlace.address < (const TZrByte *)rootPlace.address ||
        (const TZrByte *)receiverPlace.address - (const TZrByte *)rootPlace.address > UINT32_MAX) {
        return ZR_FALSE;
    }
    relativeReceiverOffset = (TZrUInt32)(
            (const TZrByte *)receiverPlace.address - (const TZrByte *)rootPlace.address);
    if (relativeReceiverOffset > UINT32_MAX - fieldLayout.byteOffset) {
        return ZR_FALSE;
    }
    writeOffset = relativeReceiverOffset + fieldLayout.byteOffset;
    if (fieldLayout.byteSize > UINT32_MAX - writeOffset) {
        return ZR_FALSE;
    }
    writeEnd = writeOffset + fieldLayout.byteSize;

    for (TZrUInt32 index = 0u; index < rootTypeLayout->fieldCount; index++) {
        const SZrTypeLayoutField *field = &rootTypeLayout->fields[index];
        TZrUInt32 fieldEnd;

        if (field->byteSize > UINT32_MAX - field->byteOffset) {
            continue;
        }
        fieldEnd = field->byteOffset + field->byteSize;
        if (writeOffset >= field->byteOffset && writeEnd <= fieldEnd) {
            TZrUInt64 *mutableWords = (TZrUInt64 *)initializedFieldWords;
            TZrUInt32 wordIndex = index / 64u;
            if (wordIndex >= initializedFieldWordCount) {
                return ZR_FALSE;
            }
            mutableWords[wordIndex] |= UINT64_C(1) << (index % 64u);
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

static TZrBool function_drop_inline_frame_values(
        struct SZrState *state,
        const SZrFunction *function,
        TZrStackValuePointer frameBase,
        FZrFunctionFrameTypeLayoutResolver resolver,
        TZrPtr resolverUserData,
        TZrBool unwind) {
    SZrTypeLayoutRegistryView registry;
    TZrBool hasRegistry;
    const TZrUInt64 *initializedFieldWords = ZR_NULL;
    TZrUInt32 initializedFieldWordCount = 0u;
    TZrUInt32 constructorBitmapLayoutCount = 0u;
    TZrBool hasConstructorBitmap = ZR_FALSE;

    if (function == ZR_NULL || frameBase == ZR_NULL) {
        return ZR_FALSE;
    }
    if (ZrCore_Function_HasDirectValueFrameSlotSummary(function)) {
        TZrByte *byteValueBase;
        TZrUInt32 index = 0u;
        const TZrUInt32 layoutCount = function->frameSlotLayoutLength;

        if (!function_direct_frame_span_fits_stack(
                    state, frameBase, function->frameByteSize)) {
            return ZR_FALSE;
        }
        byteValueBase =
                (TZrByte *)frameBase +
                function->stackSize * sizeof(SZrTypeValueOnStack);
        ZrCore_Profile_RecordHelperCurrent(
                ZR_PROFILE_HELPER_FRAME_VALUE_DROP_DIRECT);
        for (;
             layoutCount - index >= ZR_DIRECT_VALUE_DROP_OWNERSHIP_BATCH_SIZE;
             index += ZR_DIRECT_VALUE_DROP_OWNERSHIP_BATCH_SIZE) {
            SZrTypeValue *byteValue0 =
                    (SZrTypeValue *)(byteValueBase +
                                     index * sizeof(SZrTypeValueOnStack));
            SZrTypeValue *byteValue1 =
                    (SZrTypeValue *)((TZrByte *)byteValue0 +
                                     sizeof(SZrTypeValueOnStack));
            SZrTypeValue *byteValue2 =
                    (SZrTypeValue *)((TZrByte *)byteValue1 +
                                     sizeof(SZrTypeValueOnStack));
            SZrTypeValue *byteValue3 =
                    (SZrTypeValue *)((TZrByte *)byteValue2 +
                                     sizeof(SZrTypeValueOnStack));
            SZrTypeValue *denseValue0 =
                    ZrCore_Stack_GetValueNoProfile(frameBase + index);
            SZrTypeValue *denseValue1 =
                    ZrCore_Stack_GetValueNoProfile(frameBase + index + 1u);
            SZrTypeValue *denseValue2 =
                    ZrCore_Stack_GetValueNoProfile(frameBase + index + 2u);
            SZrTypeValue *denseValue3 =
                    ZrCore_Stack_GetValueNoProfile(frameBase + index + 3u);
            TZrUInt32 ownershipKinds =
                    (TZrUInt32)byteValue0->ownershipKind |
                    (TZrUInt32)byteValue1->ownershipKind |
                    (TZrUInt32)byteValue2->ownershipKind |
                    (TZrUInt32)byteValue3->ownershipKind |
                    (TZrUInt32)denseValue0->ownershipKind |
                    (TZrUInt32)denseValue1->ownershipKind |
                    (TZrUInt32)denseValue2->ownershipKind |
                    (TZrUInt32)denseValue3->ownershipKind;

            if (ZR_LIKELY(ownershipKinds == ZR_OWNERSHIP_VALUE_KIND_NONE)) {
                continue;
            }
            function_frame_drop_packed_direct_value_pair_if_owner(
                    state, byteValue0, denseValue0);
            function_frame_drop_packed_direct_value_pair_if_owner(
                    state, byteValue1, denseValue1);
            function_frame_drop_packed_direct_value_pair_if_owner(
                    state, byteValue2, denseValue2);
            function_frame_drop_packed_direct_value_pair_if_owner(
                    state, byteValue3, denseValue3);
        }
        for (; index < layoutCount; index++) {
            SZrTypeValue *byteValue =
                    (SZrTypeValue *)(byteValueBase +
                                     index * sizeof(SZrTypeValueOnStack));
            SZrTypeValue *denseValue =
                    ZrCore_Stack_GetValueNoProfile(frameBase + index);

            function_frame_drop_packed_direct_value_pair_if_owner(
                    state, byteValue, denseValue);
        }
        return ZR_TRUE;
    }

    ZrCore_Profile_RecordHelperCurrent(
            ZR_PROFILE_HELPER_FRAME_VALUE_DROP_CHECKED);
    if (unwind) {
        for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
            if ((function->frameSlotLayouts[index].reserved0 &
                 ZR_FUNCTION_FRAME_SLOT_FLAG_CONSTRUCTOR_INITIALIZATION_BITMAP) != 0u) {
                constructorBitmapLayoutCount++;
            }
        }
        hasConstructorBitmap = function_frame_get_constructor_initialized_field_bitmap(
                function,
                frameBase,
                resolver,
                resolverUserData,
                ZR_FALSE,
                &initializedFieldWords,
                &initializedFieldWordCount);
        if (constructorBitmapLayoutCount != (hasConstructorBitmap ? 1u : 0u)) {
            return ZR_FALSE;
        }
    }

    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout = &function->frameSlotLayouts[index];
        const SZrTypeLayout *typeLayout;

        if ((slotLayout->reserved0 & ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS) != 0u ||
            slotLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
            continue;
        }

        if (resolver == ZR_NULL) {
            return ZR_FALSE;
        }

        typeLayout = resolver(function, slotLayout->typeLayoutId, resolverUserData);
        if (!function_frame_slot_matches_layout_kind(slotLayout, typeLayout)) {
            return ZR_FALSE;
        }
    }

    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout = &function->frameSlotLayouts[index];
        const SZrTypeLayout *typeLayout;
        SZrStackFramePlace place;

        if ((slotLayout->reserved0 & ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS) != 0u ||
            slotLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
            continue;
        }

        if (resolver == ZR_NULL) {
            return ZR_FALSE;
        }

        typeLayout = resolver(function, slotLayout->typeLayoutId, resolverUserData);
        if (!function_frame_slot_matches_layout_kind(slotLayout, typeLayout) ||
            !ZrCore_Function_MakeFrameSlotPlace(state, function, frameBase, slotLayout->stackSlot, &place)) {
            return ZR_FALSE;
        }

        hasRegistry = ZrCore_Function_GetNestedTypeLayoutRegistry(
                state, function, slotLayout->typeLayoutId, typeLayout, &registry);
        if (hasConstructorBitmap && slotLayout->stackSlot == 0u) {
            if (!ZrCore_TypeLayout_DropPartialInlineWithRegistry(
                        state,
                        typeLayout,
                        hasRegistry ? &registry : ZR_NULL,
                        place.address,
                        initializedFieldWords,
                        initializedFieldWordCount)) {
                return ZR_FALSE;
            }
        } else if (hasRegistry) {
            if (!ZrCore_TypeLayout_DropInlineWithRegistry(
                        state, typeLayout, &registry, place.address)) {
                return ZR_FALSE;
            }
        } else {
            ZrCore_TypeLayout_DropInline(state, typeLayout, place.address);
        }
    }

    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout = &function->frameSlotLayouts[index];
        SZrStackFramePlace place;
        SZrTypeValue *byteValue;
        SZrTypeValue *denseValue;

        if (slotLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE ||
            slotLayout->byteSize < (TZrUInt32)sizeof(SZrTypeValue)) {
            continue;
        }
        if (ZrCore_Function_IsDirectFrameValueSlotLayout(function, slotLayout)) {
            if (!function_make_direct_frame_value_slot_place(
                        state, frameBase, slotLayout, &place)) {
                continue;
            }
        } else if (!ZrCore_Function_MakeFrameSlotPlace(
                           state,
                           function,
                           frameBase,
                           slotLayout->stackSlot,
                           &place)) {
            continue;
        }

        byteValue = (SZrTypeValue *)place.address;
        denseValue = ZrCore_Stack_GetValue(frameBase + slotLayout->stackSlot);
        function_frame_drop_value_slot_if_owner(state, byteValue);
        if (denseValue != byteValue &&
            !ZrCore_Value_SlotsOverlapNoProfile(byteValue, denseValue)) {
            function_frame_drop_value_slot_if_owner(state, denseValue);
        }
    }

    return ZR_TRUE;
}

TZrBool ZrCore_Function_DropInlineFrameValues(struct SZrState *state,
                                              const SZrFunction *function,
                                              TZrStackValuePointer frameBase,
                                              FZrFunctionFrameTypeLayoutResolver resolver,
                                              TZrPtr resolverUserData) {
    return function_drop_inline_frame_values(
            state, function, frameBase, resolver, resolverUserData, ZR_FALSE);
}

TZrBool ZrCore_Function_DropInlineFrameValuesOnUnwind(
        struct SZrState *state,
        const SZrFunction *function,
        TZrStackValuePointer frameBase,
        FZrFunctionFrameTypeLayoutResolver resolver,
        TZrPtr resolverUserData) {
    return function_drop_inline_frame_values(
            state, function, frameBase, resolver, resolverUserData, ZR_TRUE);
}
