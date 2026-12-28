#ifndef ZR_VM_PARSER_TYPE_INFERENCE_FUNCTION_TYPE_H
#define ZR_VM_PARSER_TYPE_INFERENCE_FUNCTION_TYPE_H

#include "zr_vm_parser/compiler.h"
#include "zr_vm_parser/type_inference.h"

SZrString *type_inference_build_callable_type_name_from_signature(
        SZrState *state, const SZrInferredType *returnType,
        const SZrArray *paramTypes, const SZrArray *parameterPassingModes);
TZrBool type_inference_infer_function_type_signature(
        SZrCompilerState *cs, const SZrFunctionType *funcType,
        SZrArray *paramTypes, SZrArray *parameterPassingModes,
        SZrInferredType *returnType);
TZrBool type_inference_is_function_type_name(SZrString *typeName);
typedef SZrString *(*FZrFunctionTypeNameReplace)(SZrState *state, SZrString *typeName, TZrPtr userData);
/** Replaces the type of each parameter and the return type in the name of a function type, for example "T" by "int" in
 *  "fn(ref T, int) -> T". Returns null when the name is not a function type. */
SZrString *type_inference_replace_in_function_type_name(SZrState *state, SZrString *typeName,
                                                        FZrFunctionTypeNameReplace replace, TZrPtr userData);
const SZrFunctionType *type_inference_function_field_type(const SZrTypeMemberInfo *memberInfo);
/** Whether a call after this member calls the value of a property, and not the member itself. */
TZrBool type_inference_property_can_hold_function(const SZrTypeMemberInfo *memberInfo);
/** The signature for a call of a field. A field of an imported class only has the name of its type. Returns false without
 *  an error when the member is not a field with a function type. */
TZrBool type_inference_function_field_signature(SZrCompilerState *cs, const SZrTypeMemberInfo *memberInfo,
                                                const SZrFunctionCall *call, SZrResolvedCallSignature *signature);
/** Reads the signature from the name of a function type, such as "fn(int, ref P) -> string". Returns false without an
 *  error when the name is not a function type or does not say everything about the signature. The arrays and the return
 *  type of a successful call belong to the caller.
 *  The name does not tell that a function takes a variable number of arguments, so a call with a spread argument or with
 *  more arguments than parameters has no signature either. Without a call only the name counts. */
TZrBool type_inference_function_signature_from_type_name(SZrCompilerState *cs, const SZrString *typeName,
                                                         const SZrFunctionCall *call,
                                                         SZrResolvedCallSignature *signature);

#endif
