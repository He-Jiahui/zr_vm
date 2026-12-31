#ifndef ZR_VM_PARSER_COMPILE_EXPRESSION_INTERNAL_H
#define ZR_VM_PARSER_COMPILE_EXPRESSION_INTERNAL_H

#include "zr_vm_parser/compiler.h"
#include "compiler/compiler_internal.h"
#include "compiler/compiler_type_declaration.h"
#include "zr_vm_parser/ast.h"
#include "zr_vm_parser/type_inference.h"

#include "zr_vm_core/function.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/ownership.h"
#include "zr_vm_core/reflection.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"
#include "zr_vm_common/zr_instruction_conf.h"
#include "zr_vm_common/zr_vm_conf.h"

#include <stdio.h>
#include <string.h>

#ifndef ZR_COMPILE_SLOT_U32
#define ZR_COMPILE_SLOT_U32(value) ((TZrUInt32)(value))
#endif

#ifndef ZR_COMPILE_SLOT_U16
#define ZR_COMPILE_SLOT_U16(value) ((TZrUInt16)(value))
#endif

void compile_template_string_literal(SZrCompilerState *cs, SZrAstNode *node);
void compile_literal(SZrCompilerState *cs, SZrAstNode *node);
void compile_identifier(SZrCompilerState *cs, SZrAstNode *node);
void compile_function_call(SZrCompilerState *cs, SZrAstNode *node);
void compile_member_expression(SZrCompilerState *cs, SZrAstNode *node);
void compile_import_expression(SZrCompilerState *cs, SZrAstNode *node);
void compile_type_query_expression(SZrCompilerState *cs, SZrAstNode *node);
TZrBool compiler_build_type_identity_value(SZrCompilerState *cs,
                                           SZrType *typeOperand,
                                           SZrFileRange location,
                                           SZrTypeValue *outValue);
TZrBool compiler_expression_consume_auto_loaded_property_reference(
        const SZrAstNode *expression,
        SZrInferredType *inferredType);
void compile_type_literal_expression(SZrCompilerState *cs, SZrAstNode *node);
void compile_primary_expression(SZrCompilerState *cs, SZrAstNode *node);
TZrUInt32 compile_primary_expression_into_slot(SZrCompilerState *cs, SZrAstNode *node, TZrUInt32 targetSlot);
void compile_prototype_reference_expression(SZrCompilerState *cs, SZrAstNode *node);
void compile_construct_expression(SZrCompilerState *cs, SZrAstNode *node);
void compile_ownership_intrinsic_expression(SZrCompilerState *cs, SZrAstNode *node);
TZrUInt32 compile_ownership_construct_expression_into_slot(SZrCompilerState *cs,
                                                            SZrAstNode *node,
                                                            TZrUInt32 targetSlot);
void compile_struct_init_expression(SZrCompilerState *cs, SZrAstNode *node);
TZrUInt32 compile_struct_init_expression_into_slot(
        SZrCompilerState *cs,
        SZrAstNode *node,
        TZrUInt32 targetSlot);
TZrUInt32 compile_struct_init_expression_into_slot_and_place(
        SZrCompilerState *cs,
        SZrAstNode *node,
        TZrUInt32 targetSlot,
        TZrPlaceId destinationPlaceId);
void compile_array_literal(SZrCompilerState *cs, SZrAstNode *node);
void compile_object_literal(SZrCompilerState *cs, SZrAstNode *node);
void compile_lambda_expression(SZrCompilerState *cs, SZrAstNode *node);
void compile_block_as_expression(SZrCompilerState *cs, SZrAstNode *blockNode);
void compile_if_expression(SZrCompilerState *cs, SZrAstNode *node);
void compile_switch_expression(SZrCompilerState *cs, SZrAstNode *node);

TZrBool construct_expression_is_ownership_builtin(const SZrConstructExpression *constructExpr);
EZrInstructionCode compiler_ownership_builtin_opcode_from_kind(EZrOwnershipBuiltinKind builtinKind);
TZrBool compile_ownership_builtin_expression(SZrCompilerState *cs,
                                             SZrConstructExpression *constructExpr,
                                             TZrUInt32 targetSlot,
                                             SZrFileRange location);
TZrBool wrap_constructed_result_with_ownership_builtin(SZrCompilerState *cs,
                                                       SZrConstructExpression *constructExpr,
                                                       TZrUInt32 targetSlot,
                                                       SZrAstNode *constructNode,
                                                       SZrFileRange location);
EZrOwnershipQualifier infer_expression_ownership_qualifier_local(SZrCompilerState *cs, SZrAstNode *node);
TZrBool compiler_is_super_identifier_node(SZrAstNode *node);
TZrBool compiler_resolve_super_member_context(SZrCompilerState *cs,
                                              SZrFileRange location,
                                              SZrString **outSuperTypeName,
                                              TZrUInt32 *outReceiverSlot,
                                              EZrOwnershipQualifier *outReceiverOwnershipQualifier);
TZrBool emit_member_function_constant_to_slot(SZrCompilerState *cs,
                                              TZrUInt32 targetSlot,
                                              const SZrTypeMemberInfo *memberInfo,
                                              SZrFileRange location);
TZrBool emit_super_accessor_call_from_prototype(SZrCompilerState *cs,
                                                TZrUInt32 prototypeSlot,
                                                TZrUInt32 receiverSlot,
                                                SZrString *accessorName,
                                                const TZrUInt32 *argumentSlots,
                                                TZrUInt32 argumentCount,
                                                SZrFileRange location);
TZrBool emit_super_property_getter_call(SZrCompilerState *cs,
                                        TZrUInt32 resultSlot,
                                        TZrUInt32 prototypeSlot,
                                        TZrUInt32 receiverSlot,
                                        const SZrTypeMemberInfo *propertyMember,
                                        const SZrTypeMemberInfo *getterAccessor,
                                        SZrFileRange location);
TZrBool emit_member_slot_get(SZrCompilerState *cs,
                             TZrUInt32 destinationSlot,
                             TZrUInt32 receiverSlot,
                             TZrUInt32 memberEntryIndex,
                             SZrFileRange location);
TZrBool reserve_member_slot_get_cache(SZrCompilerState *cs,
                                      TZrUInt32 memberEntryIndex,
                                      const SZrTypeMemberInfo *memberInfo,
                                      TZrUInt32 argumentCount,
                                      TZrUInt16 *outCacheIndex,
                                      SZrFileRange location);
TZrBool reserve_meta_call_binding_cache(SZrCompilerState *cs,
                                        TZrUInt32 memberEntryIndex,
                                        const SZrTypeMemberInfo *memberInfo,
                                        TZrUInt32 argumentCount,
                                        TZrUInt16 *outCacheIndex,
                                        SZrFileRange location);
TZrBool compiler_record_known_call_binding(SZrCompilerState *cs,
        const SZrTypeMemberInfo *memberInfo, TZrUInt32 argumentCount, SZrFileRange location);
TZrBool emit_known_vm_member_call_cached(SZrCompilerState *cs,
                                         TZrUInt32 destinationSlot,
                                         TZrUInt16 cacheIndex,
                                         SZrFileRange location);
TZrBool emit_known_native_member_call_cached(SZrCompilerState *cs,
                                             TZrUInt32 destinationSlot,
                                             TZrUInt16 cacheIndex,
                                             TZrUInt32 argumentCount,
                                             SZrFileRange location);
TZrBool emit_member_slot_set(SZrCompilerState *cs,
                             TZrUInt32 valueSlot,
                             TZrUInt32 receiverSlot,
                             TZrUInt32 memberEntryIndex,
                             SZrFileRange location);
TZrBool emit_member_slot_set_null(SZrCompilerState *cs,
                                  TZrUInt32 receiverSlot,
                                  TZrUInt32 memberEntryIndex,
                                  SZrFileRange location);
TZrBool resolve_declared_field_member_access(SZrCompilerState *cs,
                                             SZrString *ownerTypeName,
                                             SZrString *memberName,
                                             SZrString **outFieldTypeName,
                                             TZrBool *outIsStatic,
                                             EZrOwnershipQualifier *outOwnershipQualifier);
TZrUInt32 compiler_get_or_add_member_entry_for_type_member(SZrCompilerState *cs,
                                                           SZrString *memberName,
                                                           const SZrTypeMemberInfo *memberInfo,
                                                           TZrUInt8 flags);
TZrBool emit_null_reset_to_identifier_binding_local(SZrCompilerState *cs,
                                                    SZrString *name,
                                                    SZrFileRange location);
TZrBool emit_null_reset_to_identifier_binding_local_with_context(
        SZrCompilerState *cs,
        SZrString *name,
        SZrSyntaxContext syntaxContext,
        SZrFileRange location);
TZrBool try_emit_compile_time_function_call(SZrCompilerState *cs, SZrAstNode *node);
void emit_constant_to_slot_local(SZrCompilerState *cs,
                                 TZrUInt32 slot,
                                 const SZrTypeValue *value,
                                 SZrFileRange location);
TZrBool receiver_ownership_can_call_member_local(EZrOwnershipQualifier receiverQualifier,
                                                 EZrOwnershipQualifier memberQualifier);
const TZrChar *receiver_ownership_call_error_local(EZrOwnershipQualifier receiverQualifier);
TZrBool conversion_keeps_null(const SZrInferredType *valueType, const SZrInferredType *targetType);
void emit_value_conversion(SZrCompilerState *cs, TZrUInt32 destSlot, TZrUInt32 srcSlot,
                           EZrInstructionCode conversionOpcode, TZrBool keepsNull);
void emit_type_conversion(SZrCompilerState *cs,
                          TZrUInt32 destSlot,
                          TZrUInt32 srcSlot,
                          EZrInstructionCode conversionOpcode);
void emit_type_conversion_with_prototype(SZrCompilerState *cs,
                                         TZrUInt32 destSlot,
                                         TZrUInt32 srcSlot,
                                         EZrInstructionCode conversionOpcode,
                                         TZrUInt32 prototypeConstantIndex);
EZrValueType binary_expression_effective_type_after_conversion(EZrValueType originalType,
                                                               EZrInstructionCode conversionOpcode);
TZrBool binary_expression_type_is_float_like(EZrValueType type);
TZrBool compiler_try_infer_expression_base_type(SZrCompilerState *cs, SZrAstNode *expression, EZrValueType *outType);
EZrInstructionCode compiler_select_binary_arithmetic_opcode(const TZrChar *op,
                                                            TZrBool hasTypeInfo,
                                                            EZrValueType resultType,
                                                            EZrValueType leftType,
                                                            EZrValueType rightType);
EZrInstructionCode compiler_select_binary_equality_opcode(TZrBool isNotEqual,
                                                          TZrBool hasTypeInfo,
                                                          EZrValueType leftType,
                                                          EZrValueType rightType);
void update_identifier_assignment_type_environment(SZrCompilerState *cs,
                                                   SZrString *name,
                                                   SZrAstNode *right);
SZrString *create_hidden_property_accessor_name(SZrCompilerState *cs,
                                                SZrString *propertyName,
                                                TZrBool isSetter);
void collapse_stack_to_slot(SZrCompilerState *cs, TZrUInt32 slot);
TZrBool type_name_is_inline_struct_or_union_prototype(SZrCompilerState *cs, SZrString *typeName);
void compiler_ensure_stack_slot_available(SZrCompilerState *cs, TZrUInt32 stackSlot);
TZrUInt32 allocate_fresh_stack_slot_after(SZrCompilerState *cs, TZrUInt32 lowerBoundSlot);
void reserve_argument_window(SZrCompilerState *cs, TZrUInt32 firstSlot, TZrSize slotCount);
TZrBool argument_can_contain_call(const SZrAstNode *argument);
TZrBool compile_constructor_arguments(
        SZrCompilerState *cs,
        SZrString *typeName,
        TZrUInt32 constructorOrder,
        SZrAstNodeArray *constructorArgs,
        TZrUInt32 receiverSlot);
/* Whether the argument for this parameter is a reference to the caller's variable instead of its value. */
TZrBool constructor_parameter_is_reference(const SZrTypeMemberInfo *constructor, TZrSize index);
TZrBool compile_constructor_argument_into_slot(SZrCompilerState *cs,
                                               const SZrTypeMemberInfo *constructor,
                                               TZrSize index,
                                               SZrAstNode *argument,
                                               TZrUInt32 targetSlot);
TZrUInt32 normalize_top_result_to_slot(SZrCompilerState *cs, TZrUInt32 targetSlot);
void compile_expression_non_tail(SZrCompilerState *cs, SZrAstNode *node);
void compile_logical_expression(SZrCompilerState *cs, SZrAstNode *node);
TZrUInt32 emit_string_constant(SZrCompilerState *cs, SZrString *value);
TZrUInt32 compile_expression_into_slot(SZrCompilerState *cs, SZrAstNode *node, TZrUInt32 targetSlot);
TZrBool note_inline_struct_result_slot(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot,
        SZrString *typeName);
TZrBool compile_expression_try_get_inline_union_identifier_slot_for_type(SZrCompilerState *cs,
                                                                         SZrAstNode *node,
                                                                         const SZrInferredType *expectedType,
                                                                         TZrUInt32 *outSlot);
TZrBool emit_property_getter_call(SZrCompilerState *cs,
                                  TZrUInt32 resultSlot,
                                  TZrUInt32 receiverSlot,
                                  TZrUInt32 semanticReceiverSlot,
                                  SZrString *receiverTypeName,
                                  SZrString *propertyName,
                                  const SZrTypeMemberInfo *propertyMember,
                                  const SZrTypeMemberInfo *getterAccessor,
                                  SZrFileRange location);
TZrBool emit_module_plain_share_helper_call(SZrCompilerState *cs,
                                            TZrUInt32 sourceSlot,
                                            TZrUInt32 resultSlot,
                                            SZrFileRange location);
TZrUInt32 emit_property_setter_call(SZrCompilerState *cs,
                                    TZrUInt32 objectSlot,
                                    SZrString *receiverTypeName,
                                    SZrString *propertyName,
                                    const SZrTypeMemberInfo *setterAccessor,
                                    TZrUInt32 assignedValueSlot,
                                    SZrFileRange location);
TZrUInt32 compile_member_key_into_slot(SZrCompilerState *cs,
                                       SZrMemberExpression *memberExpr,
                                       TZrUInt32 targetSlot);
SZrString *resolve_member_expression_symbol(SZrCompilerState *cs,
                                            SZrMemberExpression *memberExpr);
TZrBool expression_uses_dynamic_object_access(SZrAstNode *node);
TZrBool try_compile_union_variant_constructor_expression(SZrCompilerState *cs,
                                                         SZrAstNode *node,
                                                         TZrUInt32 *outSlot);
TZrBool try_resolve_union_variant_reference_expression(SZrCompilerState *cs,
                                                       SZrAstNode *node,
                                                       SZrString **outVariantName);
ZR_PARSER_API TZrBool try_resolve_union_variant_pattern_expression(SZrCompilerState *cs,
                                                                   SZrAstNode *node,
                                                                   SZrString **outVariantName,
                                                                   SZrAstNodeArray **outBindings,
                                                                   SZrAstNode **outVariant);
ZR_PARSER_API TZrBool try_resolve_union_variant_pattern_for_type(SZrCompilerState *cs,
                                                                 SZrAstNode *node,
                                                                 SZrString *typeName,
                                                                 SZrString **outVariantName,
                                                                 SZrAstNodeArray **outBindings,
                                                                 SZrAstNode **outVariant);
ZR_PARSER_API TZrBool try_resolve_union_variant_pattern_with_type_annotation(SZrCompilerState *cs,
                                                                             SZrAstNode *pattern,
                                                                             SZrType *variantTypeInfo,
                                                                             SZrString *resourceTypeName,
                                                                             SZrString **outVariantName,
                                                                             SZrAstNodeArray **outBindings,
                                                                             SZrAstNode **outVariant);
TZrBool try_resolve_union_variant_pattern_annotation(SZrCompilerState *cs,
                                                     SZrAstNode *pattern,
                                                     SZrType *variantTypeInfo,
                                                     SZrString **outUnionTypeName,
                                                     SZrString **outVariantName,
                                                     SZrAstNodeArray **outBindings,
                                                     SZrAstNode **outVariant);
/* targetType can be null. With checkType, a value that does not fit is a compile error. */
TZrUInt32 compile_value_of_type_into_slot(SZrCompilerState *cs,
                                          SZrAstNode *value,
                                          TZrUInt32 targetSlot,
                                          const SZrInferredType *targetType,
                                          TZrBool checkType);
void register_union_variant_payload_binding_type(SZrCompilerState *cs,
                                                 SZrAstNode *variant,
                                                 SZrString *resourceTypeName,
                                                 TZrSize payloadIndex,
                                                 SZrString *bindingName,
                                                 TZrBool moveBinding);
EZrOwnershipQualifier union_variant_payload_default_binding_qualifier(SZrAstNode *variant,
                                                                      TZrSize payloadIndex,
                                                                      TZrBool moveBinding);
TZrBool union_variant_payload_binding_defaults_to_borrow(SZrAstNode *variant,
                                                         TZrSize payloadIndex,
                                                         TZrBool moveBinding);
SZrAstNode *try_find_union_declaration_for_type_name(SZrCompilerState *cs, SZrString *typeName);

TZrBool find_type_member_is_const(SZrCompilerState *cs, SZrString *typeName, SZrString *memberName);
TZrBool find_current_type_field_metadata(SZrCompilerState *cs,
                                                SZrString *typeName,
                                                SZrString *memberName,
                                                TZrBool *outIsConst,
                                                TZrBool *outIsStatic);
SZrTypePrototypeInfo *find_compiler_type_prototype(SZrCompilerState *cs, SZrString *typeName);
SZrTypeMemberInfo *find_compiler_type_member(SZrCompilerState *cs,
                                             SZrString *typeName,
                                             SZrString *memberName);
TZrBool resolve_expression_root_type(SZrCompilerState *cs,
                                     SZrAstNode *node,
                                     SZrString **outTypeName,
                                     TZrBool *outIsTypeReference);
SZrString *resolve_construct_target_type_name(SZrCompilerState *cs,
                                              SZrAstNode *target,
                                              EZrObjectPrototypeType *outPrototypeType);
TZrUInt32 emit_shorthand_constructor_instance(SZrCompilerState *cs,
                                              const TZrChar *op,
                                              SZrString *typeName,
                                              SZrAstNodeArray *constructorArgs,
                                              SZrArray *argumentMarkers,
                                              SZrFileRange location);
SZrTypeMemberInfo *find_hidden_property_accessor_member(SZrCompilerState *cs,
                                                               SZrString *typeName,
                                                               SZrString *propertyName,
                                                               EZrPropertyAccessorRole expectedRole);
TZrBool can_use_property_accessor(TZrBool rootIsTypeReference, SZrTypeMemberInfo *accessorMember);
void compile_primary_member_chain(SZrCompilerState *cs,
                                  SZrAstNode *primaryNode,
                                  SZrAstNode *propertyNode,
                                  SZrAstNodeArray *members,
                                  TZrSize memberStartIndex,
                                  TZrUInt32 *ioCurrentSlot,
                                  SZrString **ioRootTypeName,
                                  TZrBool *ioRootIsTypeReference,
                                  EZrOwnershipQualifier *ioRootOwnershipQualifier,
                                  TZrBool rootUsesSuperLookup,
                                  TZrUInt32 superReceiverSlot,
                                  TZrUInt32 preferredDirectMemberCallResultSlot);

typedef struct SZrReceiverGuardLoweringContext {
    SZrArray frames;
    SZrAstNode *primaryNode;
    SZrAstNode *propertyNode;
    SZrAstNodeArray *segments;
    TZrSize chainSegmentCount;
} SZrReceiverGuardLoweringContext;

void compiler_receiver_guard_lowering_init(
        SZrCompilerState *cs,
        SZrReceiverGuardLoweringContext *context,
        SZrAstNode *primaryNode,
        SZrAstNode *propertyNode,
        SZrAstNodeArray *segments);
void compiler_receiver_guard_lowering_free(
        SZrCompilerState *cs,
        SZrReceiverGuardLoweringContext *context);
TZrBool compiler_receiver_guard_prepare_facts(
        SZrCompilerState *cs,
        SZrAstNode *primaryNode,
        SZrAstNode *propertyNode,
        SZrAstNodeArray *members,
        EZrOwnershipQualifier rootOwnershipQualifier);
TZrBool compiler_receiver_guard_begin_segment(
        SZrCompilerState *cs,
        SZrAstNode *segment,
        TZrSize segmentIndex,
        TZrUInt32 *ioCurrentSlot,
        SZrString **ioRootTypeName,
        TZrBool *ioRootIsTypeReference,
        EZrOwnershipQualifier *ioRootOwnershipQualifier,
        SZrReceiverGuardLoweringContext *context,
        TZrBool *outChangedSlot,
        TZrBool *outGuarded);
TZrBool compiler_names_one_edit_apart(const char *a, const char *b);
/* Reports a compile error and returns true when a native module cannot have this member. */
TZrBool compiler_report_missing_native_module_member(SZrCompilerState *cs,
                                                     SZrString *moduleName,
                                                     SZrString *memberName,
                                                     SZrFileRange location);

TZrBool compiler_receiver_guard_allows_runtime_missing_member(
        SZrCompilerState *cs,
        const SZrReceiverGuardLoweringContext *context,
        SZrAstNode *member,
        TZrSize segmentIndex,
        TZrBool segmentGuarded);
TZrBool compiler_receiver_guard_finish(
        SZrCompilerState *cs,
        TZrUInt32 *ioCurrentSlot,
        SZrReceiverGuardLoweringContext *context,
        TZrSize chainSegmentEnd);

SZrAstNode *find_function_declaration(SZrCompilerState *cs, SZrString *funcName);
/* Like match_named_arguments, but also reports a missing argument or a default value that is not a constant. With
 * takesRemaining, arguments after the last parameter are allowed. */
SZrAstNodeArray *compiler_match_member_arguments(SZrCompilerState *cs,
                                                 SZrFunctionCall *call,
                                                 SZrAstNodeArray *paramList,
                                                 TZrBool takesRemaining,
                                                 SZrFileRange location);
/* Selects the constructor of typeName that takes the arguments and gives one argument for each of its parameters. Returns
 * ZR_FALSE after reporting an error. *outConstructor is the declaration order of the constructor. The caller frees
 * *outArguments when it differs from arguments. */
TZrBool compiler_match_constructor_arguments(SZrCompilerState *cs,
                                             SZrString *typeName,
                                             SZrAstNodeArray *arguments,
                                             SZrArray *argumentMarkers,
                                             SZrFileRange location,
                                             SZrAstNodeArray **outArguments,
                                             TZrUInt32 *outConstructor);
SZrAstNodeArray *match_named_arguments(SZrCompilerState *cs,
                                       SZrFunctionCall *call,
                                       SZrAstNodeArray *paramList);

#endif // ZR_VM_PARSER_COMPILE_EXPRESSION_INTERNAL_H
