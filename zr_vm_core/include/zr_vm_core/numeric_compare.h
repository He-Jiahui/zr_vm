#ifndef ZR_VM_CORE_NUMERIC_COMPARE_H
#define ZR_VM_CORE_NUMERIC_COMPARE_H

#include "zr_vm_core/value.h"

/* Dynamic relational operators can receive two integers. Compare them before
 * converting to double so adjacent values above 2^53 remain distinguishable. */
static inline TZrInt32 ZrCore_NumericCompare_IntegerOrder(const SZrTypeValue *left,
                                                        const SZrTypeValue *right) {
    TZrBool leftNegative = ZR_VALUE_IS_TYPE_SIGNED_INT(left->type) && left->value.nativeObject.nativeInt64 < 0;
    TZrBool rightNegative = ZR_VALUE_IS_TYPE_SIGNED_INT(right->type) && right->value.nativeObject.nativeInt64 < 0;
    if (leftNegative != rightNegative) {
        return leftNegative ? -1 : 1;
    }
    /* Within either sign, unsigned bit patterns preserve the order. */
    TZrUInt64 a = left->value.nativeObject.nativeUInt64;
    TZrUInt64 b = right->value.nativeObject.nativeUInt64;
    return (a > b) - (a < b);
}

/* Numeric promotion belongs to the language operator. Constant pooling and
 * storage keys still distinguish values with different runtime tags. */
static inline TZrBool ZrCore_Value_LogicalEqual(struct SZrState *state, SZrTypeValue *left, SZrTypeValue *right) {
    if ((ZR_VALUE_IS_TYPE_FLOAT(left->type) && ZR_VALUE_IS_TYPE_INT(right->type)) ||
        (ZR_VALUE_IS_TYPE_INT(left->type) && ZR_VALUE_IS_TYPE_FLOAT(right->type))) {
        const SZrTypeValue *integer = ZR_VALUE_IS_TYPE_INT(left->type) ? left : right;
        const SZrTypeValue *floating = integer == left ? right : left;
        TZrFloat64 promoted = ZR_VALUE_IS_TYPE_UNSIGNED_INT(integer->type)
                ? (TZrFloat64)integer->value.nativeObject.nativeUInt64
                : (TZrFloat64)integer->value.nativeObject.nativeInt64;
        return (TZrBool)(promoted == floating->value.nativeObject.nativeDouble);
    }
    return ZrCore_Value_Equal(state, left, right);
}

#endif
