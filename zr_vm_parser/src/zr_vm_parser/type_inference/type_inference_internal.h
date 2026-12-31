#ifndef ZR_VM_PARSER_TYPE_INFERENCE_INTERNAL_H
#define ZR_VM_PARSER_TYPE_INFERENCE_INTERNAL_H

#include "zr_vm_core/object.h"
#include "zr_vm_core/reflection.h"

#include "zr_vm_parser/type_inference.h"
#include "zr_vm_parser/compiler.h"
#include "zr_vm_parser/ast.h"
#include "zr_vm_parser/semantic_facts.h"

typedef struct SZrExpressionTypeCache {
    struct SZrExpressionTypeCacheEntry *entries;
    TZrSize capacity;
    SZrTypeEnvironment *environment;
} SZrExpressionTypeCache;

/* Only literals, identifiers, and pure operators qualify. The scope ends before
 * assignments, calls, branch refinements, or AST destruction can invalidate it. */
void type_inference_cache_begin(SZrCompilerState *cs, SZrAstNode *node,
                                SZrExpressionTypeCache *cache);
void type_inference_cache_end(SZrCompilerState *cs, SZrExpressionTypeCache *cache);

/* Like expression inference, but retain a genuinely unbound bare key as a READ fact. */
TZrBool type_inference_computed_key_infer(SZrCompilerState *cs,
                                         SZrAstNode *node,
                                         SZrInferredType *result);

typedef struct SZrGenericCallBinding {
    const SZrTypeGenericParameterInfo *parameterInfo;
    TZrBool isBound;
    SZrInferredType inferredType;
} SZrGenericCallBinding;

typedef enum EZrGenericCallResolveStatus {
    ZR_GENERIC_CALL_RESOLVE_OK = 0,
    ZR_GENERIC_CALL_RESOLVE_ARITY_MISMATCH,
    ZR_GENERIC_CALL_RESOLVE_KIND_MISMATCH,
    ZR_GENERIC_CALL_RESOLVE_CANNOT_INFER,
    ZR_GENERIC_CALL_RESOLVE_CONFLICTING_INFERENCE,
    ZR_GENERIC_CALL_RESOLVE_CONFLICT
} EZrGenericCallResolveStatus;

const TZrChar *get_base_type_name(EZrValueType baseType);
TZrBool ZrParser_TypeInference_ConvertTupleType(
        SZrCompilerState *cs,
        const SZrType *astType,
        SZrInferredType *result);
void ZrParser_TypeError_Report(SZrCompilerState *cs,
                               const TZrChar *message,
                               const SZrInferredType *expectedType,
                               const SZrInferredType *actualType,
                               SZrFileRange location);
ZR_PARSER_API void free_inferred_type_array(SZrState *state, SZrArray *types);
TZrBool zr_string_equals_cstr(SZrString *value, const TZrChar *literal);
SZrTypeMemberInfo *find_compiler_type_meta_member_inference(
        SZrCompilerState *cs, SZrString *typeName, EZrMetaType metaType);
ZR_PARSER_API SZrTypePrototypeInfo *find_compiler_type_prototype_inference(SZrCompilerState *cs, SZrString *typeName);
SZrTypeMemberInfo *find_compiler_type_member_inference(SZrCompilerState *cs,
                                                       SZrString *typeName,
                                                       SZrString *memberName);
TZrBool find_compiler_type_member_call_inference(SZrCompilerState *cs,
                                                 SZrString *typeName,
                                                 SZrString *memberName,
                                                 SZrFunctionCall *call,
                                                 SZrFileRange location,
                                                 SZrTypeMemberInfo **outMember);
ZR_PARSER_API TZrBool type_name_is_module_prototype_inference(SZrCompilerState *cs, SZrString *typeName);
ZR_PARSER_API TZrBool inferred_type_from_type_name(SZrCompilerState *cs, SZrString *typeName, SZrInferredType *result);
TZrBool inferred_type_from_static_callable_member(SZrCompilerState *cs,
                                                  const SZrTypeMemberInfo *memberInfo,
                                                  SZrInferredType *result);
ZR_PARSER_API TZrBool inferred_type_implements_protocol_mask(SZrCompilerState *cs,
                                                             const SZrInferredType *type,
                                                             TZrUInt64 protocolMask);
ZR_PARSER_API TZrBool infer_member_call_contract_return_type(SZrCompilerState *cs,
                                                             const SZrTypeMemberInfo *memberInfo,
                                                             SZrFunctionCall *call,
                                                             SZrInferredType *result);
ZR_PARSER_API TZrBool type_name_is_explicitly_available_in_context_inference(SZrCompilerState *cs,
                                                                              SZrString *typeName);
TZrBool type_name_is_explicitly_available_with_context_inference(
        SZrCompilerState *cs, SZrString *typeName, SZrSyntaxContext syntaxContext);
TZrBool type_inference_bind_nominal_identity(SZrCompilerState *cs,
        SZrString *typeName, SZrSyntaxContext syntaxContext, SZrInferredType *result);
/* The declaration of a type parameter of the current function or type; ZR_NULL when typeName is not one. */
SZrAstNode *type_inference_generic_parameter_node(SZrCompilerState *cs, SZrString *typeName);
/* A value of type T can be used like a value of the types in "where T: Animal, I". Gives a type that only the compiler
 * knows, which extends Animal and implements I; ZR_NULL when T has no such constraint. */
SZrTypePrototypeInfo *type_inference_type_parameter_prototype(SZrCompilerState *cs, SZrString *typeName);
/* typeName is a type parameter, and this file declares every type that its values are known to have. */
TZrBool type_inference_type_parameter_members_are_known(SZrCompilerState *cs, SZrString *typeName);
TZrBool type_inference_current_generic_context_contains_type_name(
        SZrCompilerState *cs, SZrString *typeName);
/** Tells whether a type uses a type parameter of the code that is compiled, for example "T[]" or "fn(T) -> int". */
TZrBool type_inference_type_name_is_open(SZrCompilerState *cs, SZrString *typeName);
TZrBool type_inference_is_const_generic_parameter_reference(
        SZrCompilerState *cs,
        SZrString *name);
TZrBool inferred_type_try_map_primitive_name(const TZrNativeString nameStr,
                                             TZrSize nameLen,
                                             EZrValueType *outBaseType);
ZR_PARSER_API TZrBool try_parse_generic_instance_type_name(SZrState *state,
                                                           SZrString *typeName,
                                                           SZrString **outBaseName,
                                                           SZrArray *outArgumentTypeNames);
ZR_PARSER_API TZrBool ensure_generic_instance_type_prototype(SZrCompilerState *cs, SZrString *typeName);
void type_inference_refresh_generic_instances(SZrCompilerState *cs, const SZrAstNode *definition);
TZrBool ensure_generic_instance_type_prototype_from_inferred(
        SZrCompilerState *cs,
        const SZrInferredType *type);
ZR_PARSER_API SZrString *build_generic_instance_name(SZrState *state,
                                                     SZrString *baseName,
                                                     const SZrArray *typeArguments);
ZR_PARSER_API EZrGenericCallResolveStatus validate_generic_call_bindings_constraints(
        SZrCompilerState *cs,
        const SZrArray *bindings,
        TZrChar *diagnosticBuffer,
        TZrSize diagnosticBufferSize);
ZR_PARSER_API EZrGenericCallResolveStatus resolve_generic_constructed_type_name(
        SZrCompilerState *cs,
        SZrString *baseTypeName,
        const SZrArray *genericParameters,
        const SZrArray *parameterTypes,
        SZrAstNodeArray *arguments,
        SZrString **outTypeName,
        TZrChar *diagnosticBuffer,
        TZrSize diagnosticBufferSize);
/* Converts a callable annotation without letting caller aliases replace that
 * declaration's hygienically matching type parameters. NULL keeps body rules. */
SZrString *type_inference_script_module_type_name(SZrCompilerState *cs, const SZrType *astType);

TZrBool type_inference_annotation_type_convert(
        SZrCompilerState *cs,
        const SZrType *astType,
        const SZrGenericDeclaration *preferredGeneric,
        SZrInferredType *result);
const SZrParameter *type_inference_function_rest_parameter(const SZrFunctionTypeInfo *function);
TZrBool type_inference_rest_argument_types(SZrCompilerState *cs,
                                          const SZrFunctionCall *call,
                                          TZrSize fixedCount,
                                          TZrSize positionalCount,
                                          const SZrInferredType *spreadType,
                                          SZrArray *argumentTypes);
TZrBool type_inference_rest_argument_types_match(const SZrArray *argumentTypes,
                                                const SZrInferredType *elementType);
TZrBool type_inference_rest_arguments_match(SZrCompilerState *cs,
                                           const SZrFunctionCall *call,
                                           const SZrInferredType *restParameterType,
                                           TZrSize fixedCount,
                                           TZrSize positionalCount,
                                           const SZrInferredType *spreadType);
const SZrInferredType *type_inference_rest_element_type(const SZrInferredType *array);
TZrBool type_inference_member_rest_arguments_match(SZrCompilerState *cs,
                                                  const SZrFunctionCall *call,
                                                  const SZrTypeMemberInfo *member);
TZrBool infer_function_call_argument_types_for_candidate(SZrCompilerState *cs,
                                                         SZrTypeEnvironment *env,
                                                         SZrString *funcName,
                                                         SZrFunctionCall *call,
                                                         const SZrFunctionTypeInfo *funcType,
                                                         SZrArray *argTypes,
                                                         TZrBool *mismatch);
TZrBool validate_call_argument_passing_modes(SZrCompilerState *cs,
                                             const SZrArray *parameterPassingModes,
                                             const SZrArray *parameterTypes,
                                             SZrFunctionCall *call,
                                             const SZrArray *argTypes,
                                             const SZrFunctionTypeInfo *functionType);
const TZrChar *type_inference_ownership_flow_diagnostic_message(const SZrInferredType *targetType,
                                                                const SZrInferredType *sourceType);
TZrBool type_inference_in_parameter_accepts_owner_reborrow(
        EZrParameterPassingMode passingMode,
        const SZrInferredType *parameterType,
        const SZrInferredType *argumentType);
ZR_PARSER_API void free_resolved_call_signature(SZrState *state, SZrResolvedCallSignature *signature);
EZrGenericCallResolveStatus resolve_generic_function_call_signature_detailed(
        SZrCompilerState *cs,
        SZrTypeEnvironment *env,
        SZrString *funcName,
        const SZrFunctionTypeInfo *funcType,
        SZrFunctionCall *call,
        SZrResolvedCallSignature *signature,
        TZrChar *diagnosticBuffer,
        TZrSize diagnosticBufferSize);
TZrBool resolve_generic_function_call_signature(SZrCompilerState *cs,
                                                const SZrFunctionTypeInfo *funcType,
                                                SZrFunctionCall *call,
                                                SZrResolvedCallSignature *signature);
/* The type of the argument for each parameter: named arguments are put in order, and an omitted argument has the type of
 * its parameter. The caller frees *outTypes, which is empty after a mismatch. */
TZrBool type_inference_member_argument_types(SZrCompilerState *cs,
                                             const SZrTypeMemberInfo *memberInfo,
                                             SZrFunctionCall *call,
                                             SZrArray *outTypes,
                                             TZrBool *outMismatch);
/* The parameters in the declaration of a method, constructor or signature; ZR_NULL for other nodes. */
SZrAstNodeArray *type_inference_member_parameter_list(SZrAstNode *declarationNode);
ZR_PARSER_API EZrGenericCallResolveStatus resolve_generic_member_call_signature_detailed(
        SZrCompilerState *cs,
        const SZrTypeMemberInfo *memberInfo,
        SZrFunctionCall *call,
        SZrResolvedCallSignature *signature,
        TZrChar *diagnosticBuffer,
        TZrSize diagnosticBufferSize);
TZrBool resolve_generic_member_call_signature(SZrCompilerState *cs,
                                              const SZrTypeMemberInfo *memberInfo,
                                              SZrFunctionCall *call,
                                              SZrResolvedCallSignature *signature);
ZR_PARSER_API TZrBool resolve_best_function_overload(SZrCompilerState *cs,
                                                     SZrTypeEnvironment *env,
                                                     SZrString *funcName,
                                                     SZrFunctionCall *call,
                                                     SZrFileRange location,
                                                     SZrFunctionTypeInfo **resolvedFunction,
                                                     SZrResolvedCallSignature *resolvedSignature);
ZR_PARSER_API TZrBool resolve_best_function_overload_with_context(
        SZrCompilerState *cs,
        SZrTypeEnvironment *env,
        SZrString *funcName,
        SZrSyntaxContext syntaxContext,
        SZrFunctionCall *call,
        SZrFileRange location,
        SZrFunctionTypeInfo **resolvedFunction,
        SZrResolvedCallSignature *resolvedSignature);
TZrBool inferred_type_can_use_named_constraint_fallback(SZrCompilerState *cs,
                                                        const SZrInferredType *actualType,
                                                        const SZrInferredType *expectedType);
ZR_PARSER_API TZrBool resolve_prototype_target_inference(SZrCompilerState *cs,
                                                         SZrAstNode *node,
                                                         SZrTypePrototypeInfo **outPrototype,
                                                         SZrString **outTypeName);
ZR_PARSER_API TZrBool resolve_source_type_declaration_target_inference(SZrCompilerState *cs,
                                                                       SZrAstNode *node,
                                                                       SZrString **outTypeName,
                                                                       EZrObjectPrototypeType *outPrototypeType,
                                                                       TZrBool *outAllowValueConstruction,
                                                                       TZrBool *outAllowBoxedConstruction);
TZrBool infer_prototype_reference_type(SZrCompilerState *cs,
                                       SZrAstNode *node,
                                       SZrInferredType *result);
ZR_PARSER_API TZrBool infer_construct_expression_type(SZrCompilerState *cs,
                                                      SZrAstNode *node,
                                                      SZrInferredType *result);
TZrBool infer_ownership_intrinsic_expression_type(SZrCompilerState *cs,
                                                  SZrAstNode *node,
                                                  SZrInferredType *result);
TZrBool infer_receiver_guard_for_segment(
        SZrCompilerState *cs,
        SZrAstNode *primaryNode,
        SZrAstNodeArray *segments,
        TZrSize segmentIndex,
        SZrAstNode *segment,
        SZrInferredType *receiverType,
        TZrBool *outResultLifted);
void infer_receiver_guard_finalize_result_lift(
        SZrCompilerState *cs,
        SZrAstNodeArray *segments,
        const SZrInferredType *resultType);
TZrBool infer_struct_init_expression_type(SZrCompilerState *cs,
                                          SZrAstNode *node,
                                          SZrInferredType *result);
TZrBool bind_foreach_element_type_from_inferred_iterable(SZrCompilerState *cs,
                                                         const SZrInferredType *iterableType,
                                                         SZrInferredType *outType);
TZrBool ZrParser_TypeInference_BindProtocolElementType(SZrCompilerState *cs,
                                                        const SZrInferredType *sourceType,
                                                        EZrProtocolId protocolId,
                                                        SZrInferredType *outType);
const TZrChar *receiver_ownership_call_error(EZrOwnershipQualifier receiverQualifier);
SZrString *extract_imported_module_name(SZrFunctionCall *call);
TZrBool ensure_import_module_compile_info(SZrCompilerState *cs, SZrString *moduleName);
ZR_PARSER_API TZrBool ensure_native_module_compile_info(SZrCompilerState *cs, SZrString *moduleName);
void type_inference_publish_property_contracts(
        SZrCompilerState *cs,
        SZrTypePrototypeInfo *prototype);
ZR_PARSER_API void ensure_builtin_reflection_compile_type(SZrCompilerState *cs, SZrString *typeName);
TZrBool infer_import_expression_type(SZrCompilerState *cs,
                                     SZrAstNode *node,
                                     SZrInferredType *result);
TZrBool infer_type_query_expression_type(SZrCompilerState *cs,
                                         SZrAstNode *node,
                                         SZrInferredType *result);
ZR_PARSER_API EZrReflectionTypeCategory ZrParser_ReflectionTypeCategory_FromInferred(
        SZrCompilerState *cs,
        const SZrInferredType *type);
ZR_PARSER_API const TZrChar *ZrParser_ReflectionDescriptorTypeName(
        SZrState *state,
        EZrReflectionTypeCategory category);
TZrBool infer_primary_member_chain_type(SZrCompilerState *cs,
                                        SZrAstNode *primaryNode,
                                        const SZrInferredType *baseType,
                                        SZrAstNodeArray *members,
                                        TZrSize startIndex,
                                        TZrBool baseIsPrototypeReference,
                                        SZrInferredType *result);
TZrBool infer_ffi_member_call_type(SZrCompilerState *cs,
                                   const SZrInferredType *receiverType,
                                   const SZrTypeMemberInfo *memberInfo,
                                   SZrFunctionCall *call,
                                   SZrInferredType *result,
                                   TZrBool *outHandled);
TZrBool ffi_function_call_argument_is_native_boundary_compatible(SZrCompilerState *cs,
                                                                 const SZrFunctionTypeInfo *funcType,
                                                                 TZrSize parameterIndex,
                                                                 const SZrInferredType *argType,
                                                                 const SZrInferredType *paramType);
TZrBool type_inference_reference_argument_type_equal(
        const SZrInferredType *argumentType,
        const SZrInferredType *parameterType);
TZrBool resolve_compile_time_array_size(SZrCompilerState *cs,
                                        const SZrType *astType,
                                        TZrSize *resolvedSize);
TZrBool ZrParser_TypeInference_EvaluateConstIntArgument(
        SZrCompilerState *cs,
        SZrAstNode *node,
        TZrInt64 *outValue);
void type_inference_record_expression_fact(SZrCompilerState *cs,
                                           SZrAstNode *node,
                                           const SZrInferredType *type);
void type_inference_record_numeric_fact(SZrCompilerState *cs,
                                        SZrAstNode *node,
                                        const SZrInferredType *type,
                                        EZrSemanticNumericFactKind kind);
void type_inference_record_expression_and_numeric_facts(SZrCompilerState *cs,
                                                        SZrAstNode *node,
                                                        const SZrInferredType *type,
                                                        EZrSemanticNumericFactKind numericKind);
void type_inference_record_primary_call_reference_fact(SZrCompilerState *cs,
                                                       SZrAstNode *node,
                                                       SZrAstNode *callNode,
                                                       const SZrFunctionTypeInfo *funcTypeInfo,
                                                       const SZrResolvedCallSignature *resolvedSignature);
void type_inference_record_member_call_reference_fact(
        SZrCompilerState *cs,
        SZrAstNode *memberNode,
        SZrAstNode *callOccurrence,
        const SZrInferredType *receiverType,
        SZrTypeMemberInfo *memberInfo,
        const SZrResolvedCallSignature *resolvedSignature);
TZrBool type_inference_validate_field_access(
        SZrCompilerState *cs,
        SZrAstNode *primaryNode,
        SZrAstNode *memberNode,
        const SZrTypeMemberInfo *memberInfo,
        SZrString *receiverTypeName,
        TZrBool receiverIsPrototype);
void type_inference_record_resolved_member_reference_fact(
        SZrCompilerState *cs,
        SZrAstNode *memberNode,
        SZrTypeMemberInfo *memberInfo,
        const SZrInferredType *valueType,
        EZrSemanticReferenceKind kind);
void type_inference_record_unbound_member_reference_fact(
        SZrCompilerState *cs,
        SZrAstNode *memberNode,
        SZrTypeMemberInfo *memberInfo);
TZrBool type_inference_record_external_callable_member_reference_fact(
        SZrCompilerState *cs,
        SZrAstNode *memberNode,
        SZrTypeMemberInfo *memberInfo,
        const SZrInferredType *returnType);

void type_inference_record_external_member_reference_fact(
        SZrCompilerState *cs,
        SZrAstNode *memberNode,
        SZrTypeMemberInfo *memberInfo,
        const SZrInferredType *memberType,
        EZrSemanticExternalTargetKind targetKind);
void type_inference_record_identifier_write_reference_fact(SZrCompilerState *cs,
                                                           SZrAstNode *node,
                                                           const SZrTypeBinding *binding);
TZrBool type_inference_record_member_write_reference_fact(SZrCompilerState *cs, SZrAstNode *node);
/* targetType is the current type of the variable. It becomes the declared type when the value needs that. */
void type_inference_select_assignment_target_type(SZrCompilerState *cs,
                                                  const SZrTypeBinding *binding,
                                                  const SZrInferredType *valueType,
                                                  SZrInferredType *targetType);
/* Records that the variable now holds a value of this type. */
void type_inference_note_assigned_type(SZrCompilerState *cs, SZrString *name, const SZrInferredType *valueType);
SZrString *type_inference_array_type_name(SZrState *state, const SZrInferredType *elementType, TZrBool isFixed,
                                          TZrSize fixedSize);
/* The type of an array literal or a conditional expression depends on the target. */
TZrBool type_inference_expression_adapts(const SZrAstNode *node);
TZrBool type_inference_expression_fits(SZrCompilerState *cs, SZrAstNode *node, const SZrInferredType *targetType);
TZrBool type_inference_adapting_expression_fits(SZrCompilerState *cs, const SZrInferredType *literalType,
                                                const SZrInferredType *targetType);
/* The type of "test ? [1, 2] : []". ZR_FALSE when no branch is an array literal, or when the literal does not fit the
 * other branch. */
TZrBool type_inference_conditional_array_type(SZrCompilerState *cs, const SZrAstNode *node,
                                              const SZrInferredType *thenType, const SZrInferredType *elseType,
                                              SZrInferredType *result);
/* ZR_FALSE when the branches cannot have a common type. Branches that only the target can join give a type for which
 * type_inference_conditional_needs_target is true. */
TZrBool type_inference_conditional_common_type(SZrCompilerState *cs, const SZrAstNode *node,
                                               const SZrInferredType *thenType, const SZrInferredType *elseType,
                                               SZrInferredType *result);
TZrBool type_inference_conditional_needs_target(const SZrInferredType *type);
void type_inference_report_conditional_without_type(SZrCompilerState *cs, const SZrAstNode *node);
TZrInt32 type_inference_argument_match_score(const SZrInferredType *argumentType, const SZrInferredType *parameterType);
void type_inference_set_target_type(SZrAstNode *node, const SZrInferredType *targetType);
/* Sets the target and gives the conversion that the value still needs: none when the branches of a conditional
 * expression convert their own numbers. */
EZrInstructionCode type_inference_set_target_and_select_conversion(SZrAstNode *node, const SZrInferredType *valueType,
                                                                   const SZrInferredType *targetType);
void type_inference_conditional_apply_target_number(const SZrAstNode *node, SZrInferredType *type);
TZrBool infer_function_call_argument_types(SZrCompilerState *cs, SZrAstNodeArray *args, SZrArray *argTypes);
TZrSize type_inference_constructor_parameter_index(const SZrTypeMemberInfo *constructor, const SZrFunctionCall *call,
                                                   TZrSize argumentIndex);
const SZrTypeMemberInfo *type_inference_best_constructor(SZrCompilerState *cs, SZrString *typeName,
                                                         const SZrFunctionCall *call, TZrBool *outIsAmbiguous);
const SZrTypeMemberInfo *type_inference_call_constructor(SZrCompilerState *cs, SZrString *typeName,
                                                         const SZrFunctionCall *call, TZrSize *outCount,
                                                         TZrBool *outIsAmbiguous);
EZrGenericCallResolveStatus type_inference_constructed_generic_type(SZrCompilerState *cs, SZrString *typeName,
                                                                    const SZrTypePrototypeInfo *prototype,
                                                                    SZrAstNodeArray *arguments,
                                                                    SZrString **outTypeName, TZrChar *diagnostic,
                                                                    TZrSize diagnosticSize);
TZrBool type_inference_is_operator(EZrMetaType metaType);
const SZrTypeMemberInfo *type_inference_binary_operator(SZrCompilerState *cs, const TZrChar *op,
                                                        const SZrInferredType *leftType,
                                                        const SZrInferredType *rightType);
const SZrTypeMemberInfo *type_inference_compound_operator(SZrCompilerState *cs, const TZrChar *op,
                                                          const SZrInferredType *leftType,
                                                          const SZrInferredType *rightType);
const SZrTypeMemberInfo *type_inference_unary_operator(SZrCompilerState *cs, const TZrChar *op,
                                                       const SZrInferredType *operandType);
const SZrInferredType *type_inference_operator_parameter(const SZrTypeMemberInfo *operatorMember);
TZrBool type_inference_operator_result(SZrCompilerState *cs, const SZrTypeMemberInfo *operatorMember,
                                       SZrInferredType *result);
TZrBool member_resolution_name_at(const SZrTypeMemberInfo *memberInfo, TZrSize index, SZrString **outName);
/* Copies the type of an argument that is still being matched to its parameter. */
void type_inference_copy_argument_type(SZrState *state, SZrInferredType *dest, const SZrInferredType *src);
void type_inference_record_array_index_bounds_diagnostic_fact(SZrCompilerState *cs,
                                                              SZrAstNode *memberNode,
                                                              const SZrInferredType *elementType,
                                                              TZrInt64 indexValue,
                                                              TZrSize arraySize,
                                                              TZrBool hasFixedSize);
void type_inference_record_array_index_range_bounds_diagnostic_fact(SZrCompilerState *cs,
                                                                    SZrAstNode *memberNode,
                                                                    const SZrInferredType *elementType,
                                                                    TZrInt64 minValue,
                                                                    TZrInt64 maxValue,
                                                                    TZrSize arraySize,
                                                                    TZrBool hasFixedSize);
void type_inference_record_array_index_possible_range_bounds_diagnostic_fact(SZrCompilerState *cs,
                                                                             SZrAstNode *memberNode,
                                                                             const SZrInferredType *elementType,
                                                                             TZrInt64 minValue,
                                                                             TZrInt64 maxValue,
                                                                             TZrSize arraySize,
                                                                             TZrBool hasFixedSize);
void type_inference_record_array_index_type_mismatch_diagnostic_fact(
        SZrCompilerState *cs,
        SZrAstNode *memberNode,
        const SZrInferredType *elementType,
        const SZrInferredType *indexType);
void type_inference_record_constant_conditional_branch_facts(SZrCompilerState *cs,
                                                             SZrAstNode *node,
                                                             TZrBool conditionValue);
void type_inference_apply_literal_numeric_range(SZrAstNode *node,
                                                SZrInferredType *type);
void type_inference_apply_primitive_numeric_range(SZrInferredType *type);
void type_inference_apply_binary_numeric_range(SZrState *state,
                                               const TZrChar *op,
                                               const SZrInferredType *leftType,
                                               const SZrInferredType *rightType,
                                               SZrInferredType *result);
TZrBool type_inference_apply_bitwise_identity_range(SZrCompilerState *cs,
                                                    const TZrChar *op,
                                                    const SZrAstNode *left,
                                                    const SZrAstNode *right,
                                                    SZrInferredType *result);
void type_inference_apply_unary_numeric_range(SZrState *state,
                                              const TZrChar *op,
                                              const SZrInferredType *operandType,
                                              SZrInferredType *result);

#endif // ZR_VM_PARSER_TYPE_INFERENCE_INTERNAL_H
