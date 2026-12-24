use super::bridge;
use crate::*;
use std::ffi::c_char;

bridge! {
    ZrRustBinding_Value_NewNull(
        outValue: *mut *mut ZrRustBindingValue as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Value_NewBool(
        boolValue: TZrBool as raw,
        outValue: *mut *mut ZrRustBindingValue as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Value_NewInt(
        intValue: TZrInt64 as raw,
        outValue: *mut *mut ZrRustBindingValue as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Value_NewFloat(
        floatValue: TZrFloat64 as raw,
        outValue: *mut *mut ZrRustBindingValue as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Value_NewString(
        stringValue: *const c_char as text,
        outValue: *mut *mut ZrRustBindingValue as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Value_NewArray(
        outValue: *mut *mut ZrRustBindingValue as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Value_NewObject(
        outValue: *mut *mut ZrRustBindingValue as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Value_Free(value: *mut ZrRustBindingValue as raw) -> ZrRustBindingStatus;
    ZrRustBinding_Value_GetKind(value: *const ZrRustBindingValue as raw) -> ZrRustBindingValueKind;
    ZrRustBinding_Value_GetOwnershipKind(
        value: *const ZrRustBindingValue as raw,
    ) -> ZrRustBindingOwnershipKind;
    ZrRustBinding_Value_ReadBool(
        value: *const ZrRustBindingValue as raw,
        outBoolValue: *mut TZrBool as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Value_ReadInt(
        value: *const ZrRustBindingValue as raw,
        outIntValue: *mut TZrInt64 as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Value_ReadFloat(
        value: *const ZrRustBindingValue as raw,
        outFloatValue: *mut TZrFloat64 as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Value_ReadString(
        value: *const ZrRustBindingValue as raw,
        buffer: *mut c_char as text_buffer [bufferSize],
        bufferSize: TZrSize as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Value_Array_Length(
        value: *const ZrRustBindingValue as raw,
        outLength: *mut TZrSize as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Value_Array_Get(
        value: *const ZrRustBindingValue as raw,
        index: TZrSize as raw,
        outElement: *mut *mut ZrRustBindingValue as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Value_Array_Push(
        value: *mut ZrRustBindingValue as raw,
        element: *const ZrRustBindingValue as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Value_Object_Get(
        value: *const ZrRustBindingValue as raw,
        fieldName: *const c_char as text,
        outFieldValue: *mut *mut ZrRustBindingValue as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Value_Object_Set(
        value: *mut ZrRustBindingValue as raw,
        fieldName: *const c_char as text,
        fieldValue: *const ZrRustBindingValue as raw,
    ) -> ZrRustBindingStatus;
}
