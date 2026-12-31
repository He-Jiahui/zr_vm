#ifndef ZR_VM_PARSER_COMPILER_INTERNAL_H
#define ZR_VM_PARSER_COMPILER_INTERNAL_H

#include "zr_vm_parser/compiler.h"
TZrBool compiler_type_prototype_serializes_to_runtime(SZrCompilerState *cs, const SZrTypePrototypeInfo *info);

#include "zr_vm_parser/ast.h"
#include "zr_vm_parser/parser.h"
#include "zr_vm_parser/project_imports.h"
#include "zr_vm_parser/semantic_ir.h"
#include "zr_vm_parser/type_inference.h"
#include "compiler/declaration/compiler_property.h"

#include "zr_vm_core/array.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/global.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/log.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/module.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/raw_object.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"

#include <stdio.h>
#include <string.h>

#ifndef ZR_ARRAY_COUNT
#define ZR_ARRAY_COUNT(value) (sizeof(value) / sizeof((value)[0]))
#endif

TZrBool compiler_submission_seed_context(
        SZrCompilerState *cs,
        const SZrParserSubmissionContext *context);

TZrBool compiler_publish_type_hierarchy_relation(
        SZrCompilerState *cs,
        const SZrAstNode *sourceDeclaration,
        const SZrTypePrototypeInfo *targetPrototype,
        TZrBool isImplementation);
TZrBool compiler_publish_member_override_relation(
        SZrCompilerState *cs,
        const SZrTypeMemberInfo *sourceMember,
        const SZrTypeMemberInfo *targetMember);
TZrBool compiler_publish_member_implementation_relation(
        SZrCompilerState *cs,
        const SZrTypeMemberInfo *sourceMember,
        const SZrTypeMemberInfo *targetMember);
TZrBool compiler_publish_type_constructor_relation(
        SZrCompilerState *cs,
        const SZrAstNode *sourceTypeDeclaration,
        const SZrTypeMemberInfo *constructorMember);
TZrBool compiler_publish_source_constructor_relations(SZrCompilerState *cs);
TZrBool compiler_submission_append_declared_capture(
        SZrCompilerState *cs,
        SZrString *name,
        TZrUInt32 *outCaptureIndex);
TZrBool compiler_submission_append_declared_callable(
        SZrCompilerState *cs,
        SZrAstNode *declarationNode,
        TZrUInt32 *outCaptureIndex);
TZrBool compiler_submission_publish_result(
        SZrCompilerState *cs,
        SZrParserSubmissionResult *outResult);

TZrBool compiler_test_bind_function(
        SZrCompilerState *cs,
        SZrAstNode *functionNode,
        SZrFunction *function,
        TZrUInt32 callableChildIndex,
        TZrBool *isTest);
TZrBool compiler_test_validate_non_module_roles(
        SZrCompilerState *cs,
        SZrAstNode *node);
TZrBool compiler_test_validate_production_reference(
        SZrCompilerState *cs,
        const SZrAstNode *declarationNode,
        SZrFileRange location);
TZrBool compiler_test_finalize_manifest(SZrCompilerState *cs);
void compiler_test_free_entries(SZrCompilerState *cs);

TZrBool compiler_call_has_spread_argument(const SZrFunctionCall *call);
TZrBool compiler_validate_spread_call_signature(
        SZrCompilerState *cs,
        const SZrFunctionCall *call,
        const SZrArray *parameterTypes,
        const SZrArray *parameterPassingModes,
        TZrBool isVariadic,
        SZrFileRange location);
TZrBool compiler_validate_trailing_spread_call(
        SZrCompilerState *cs,
        const SZrFunctionCall *call,
        SZrFileRange location);
typedef struct SZrCompilerSemanticIrSlotIdentity {
    TZrTypeId typeId;
    TZrSymbolId symbolId;
    TZrPlaceId placeId;
    SZrFileRange declarationRange;
} SZrCompilerSemanticIrSlotIdentity;

typedef struct SZrCompilerSemanticIrSlot {
    TZrUInt32 stackSlot;
    TZrPlaceId placeId;
    TZrValueId valueId;
    TZrTypeId typeId;
    TZrSymbolId symbolId;
    TZrLoanId loanId;
    TZrRegionId regionId;
} SZrCompilerSemanticIrSlot;

typedef struct SZrCompilerSemanticIrIsolation {
    SZrSemanticIrFunction function;
    SZrArray slots;
    SZrArray receiverLoanIds;
    TZrBool initialized;
    TZrBool validated;
    TZrBool cfgActive;
    TZrBool cfgStartupSuppressed;
    TZrBool cfgStartupBlocked;
    TZrBool cfgTerminated;
    TZrBool cfgAbruptIsLocal;
    TZrBool cfgCatchUsed;
    TZrUInt32 cfgBlock;
    TZrUInt32 cfgStart;
    TZrUInt32 cfgCatchBlock;
    struct SZrCompilerSemanticFinallyPlan *cfgFinallyPlan;
    TZrBool isActive;
} SZrCompilerSemanticIrIsolation;

typedef struct SZrCompilerSemanticCatchPlanEntry {
    const SZrAstNode *catchClause;
    TZrUInt32 dispatchBlock;
    TZrUInt32 handlerBlock;
    TZrTypeId matchTypeId;
} SZrCompilerSemanticCatchPlanEntry;

typedef struct SZrCompilerSemanticCatchPlan {
    SZrArray entries;
    TZrUInt32 exceptionBlock;
    TZrUInt32 unmatchedBlock;
    TZrUInt32 joinBlock;
    TZrTypeId payloadTypeId;
    TZrValueId payloadValueId;
    TZrBool initialized;
    TZrBool dispatchEmitted;
} SZrCompilerSemanticCatchPlan;

typedef struct SZrCompilerSemanticFinallyPlan {
    TZrUInt32 cleanupBlock;
    TZrUInt32 joinBlock;
    TZrUInt32 completionBlock;
    TZrUInt32 completionTargetBlock;
    TZrUInt32 exceptionBlock;
    TZrValueId completionValueId;
    SZrFileRange completionRange;
    EZrSemanticIrOpcode completionOpcode;
    TZrUInt32 completionSelectorSlot;
    TZrUInt32 completionPayloadSlot;
    TZrBool hasFallthrough;
    TZrBool hasExceptionalEntry;
    TZrBool completionPending;
    TZrBool initialized;
    TZrBool cleanupEntered;
} SZrCompilerSemanticFinallyPlan;

void compiler_semantic_ir_init(SZrCompilerState *cs);
void compiler_semantic_ir_reset(SZrCompilerState *cs);
void compiler_semantic_ir_free(SZrCompilerState *cs);
TZrBool compiler_semantic_ir_isolation_begin(
        SZrCompilerState *cs,
        SZrCompilerSemanticIrIsolation *isolation);
void compiler_semantic_ir_isolation_end(
        SZrCompilerState *cs,
        SZrCompilerSemanticIrIsolation *isolation);
SZrCompilerSemanticIrSlot *compiler_semantic_ir_find_slot(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot);
TZrValueId compiler_semantic_ir_slot_value(SZrCompilerState *cs,
                                           TZrUInt32 stackSlot);
TZrBool compiler_semantic_ir_emit(
        SZrCompilerState *cs,
        const SZrSemanticIrInstructionSpec *spec);
TZrBool compiler_semantic_ir_bind_result_value(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot,
        TZrTypeId typeId,
        TZrValueId valueId,
        SZrFileRange sourceRange);
/* Call for a write that pre-SemIR does not record, so the slot's previous
 * occupant cannot supply the new value's type, symbol or value identity.
 * resultType may be null when the result is dynamic. */
void compiler_semantic_ir_forget_unrecorded_result(
        SZrCompilerState *cs,
        TZrUInt32 resultSlot,
        const SZrInferredType *resultType);
TZrBool compiler_semantic_ir_prepare_optional_merge(
        SZrCompilerState *cs,
        TZrUInt32 mergeSlot,
        const SZrInferredType *resultType,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_wake_optional_receiver(
        SZrCompilerState *cs,
        TZrUInt32 sourceSlot,
        TZrUInt32 wakeSlot,
        const SZrInferredType *guardedType,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_drop_optional_receiver(
        SZrCompilerState *cs,
        TZrUInt32 wakeSlot,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_store_optional_present(
        SZrCompilerState *cs,
        TZrUInt32 mergeSlot,
        TZrUInt32 sourceSlot,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_store_optional_absent(
        SZrCompilerState *cs,
        TZrUInt32 mergeSlot,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_load_optional_merge(
        SZrCompilerState *cs,
        TZrUInt32 mergeSlot,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_lower_optional_field_read(
        SZrCompilerState *cs,
        SZrAstNode *primaryNode,
        SZrAstNode *memberNode,
        const SZrTypeMemberInfo *memberInfo,
        TZrPlaceId receiverPlaceId,
        TZrUInt32 receiverSlot,
        TZrUInt32 resultSlot);
TZrBool compiler_semantic_cfg_begin_if(SZrCompilerState *cs,
                                      TZrUInt32 conditionSlot,
                                      SZrAstNode *node,
                                      TZrUInt32 *thenBlock,
                                      TZrUInt32 *elseBlock,
                                      TZrUInt32 *joinBlock);
TZrBool compiler_semantic_cfg_begin_while(SZrCompilerState *cs,
                                          SZrAstNode *node,
                                          TZrUInt32 *conditionBlock,
                                          TZrUInt32 *bodyBlock,
                                          TZrUInt32 *joinBlock);
TZrBool compiler_semantic_cfg_begin_for(SZrCompilerState *cs,
                                        SZrAstNode *node,
                                        TZrUInt32 *conditionBlock,
                                        TZrUInt32 *bodyBlock,
                                        TZrUInt32 *stepBlock,
                                        TZrUInt32 *joinBlock);
TZrBool compiler_semantic_cfg_begin_short_circuit(
        SZrCompilerState *cs,
        TZrUInt32 conditionSlot,
        SZrAstNode *node,
        TZrUInt32 *rightBlock,
        TZrUInt32 *joinBlock);
TZrBool compiler_semantic_cfg_begin_optional_guard(
        SZrCompilerState *cs,
        TZrUInt32 receiverSlot,
        SZrAstNode *node,
        TZrUInt32 *presentBlock,
        TZrUInt32 *absentBlock,
        TZrUInt32 *joinBlock);
TZrBool compiler_semantic_cfg_abandon(SZrCompilerState *cs);
TZrBool compiler_semantic_cfg_expression_is_linear(
        const SZrAstNode *node);
TZrBool compiler_semantic_cfg_return_expression_is_supported(
        const SZrAstNode *node);
TZrBool compiler_semantic_cfg_short_circuit_is_supported(
        const SZrAstNode *node);
/** @brief 判断循环条件是否可在当前 CFG 条件分支路径中完整 lowering。 */ TZrBool compiler_semantic_cfg_loop_condition_is_supported(
        const SZrAstNode *node);
TZrBool compiler_semantic_cfg_arm_falls_through(
        const SZrAstNode *node);
/** @brief 在写入循环 CFG 前预检 body 控制转移，并报告尾部是否以 break 结束。 */ TZrBool compiler_semantic_cfg_loop_body_analyze(
        const SZrAstNode *node,
        TZrBool allowBreak,
        TZrBool allowContinue,
        TZrBool allowFinallyTransfer,
        TZrBool *endsWithBreak);
/** @brief 准入 for 循环的条件及 body，并通过输出参数标明 body 尾部 break。 */ TZrBool compiler_semantic_cfg_for_is_supported(
        const SZrAstNode *node,
        TZrBool *bodyEndsWithBreak);
/** @brief 在 iterator 指令写入前排除当前 CFG 无法安全表示的 foreach 形态。 */ TZrBool compiler_semantic_cfg_foreach_is_supported(
        SZrCompilerState *cs,
        const SZrAstNode *node);
/** @brief 为已准入的 foreach 增加条件、body 和出口边；失败由调用方清理。 */ TZrBool compiler_semantic_cfg_branch_foreach(
        SZrCompilerState *cs,
        TZrUInt32 conditionSlot,
        SZrAstNode *node,
        TZrUInt32 *currentBlock,
        TZrUInt32 *joinBlock);
/** @brief 将无条件 for 的已建 exitBlock 封为 CFG 出口，并标记活动 CFG 已终结。 */ TZrBool compiler_semantic_cfg_close_infinite_loop(
        SZrCompilerState *cs,
        TZrUInt32 exitBlock);
TZrBool compiler_semantic_cfg_branch_while(SZrCompilerState *cs,
                                           TZrUInt32 conditionSlot,
                                           SZrAstNode *node,
                                           TZrUInt32 bodyBlock,
                                           TZrUInt32 joinBlock);
TZrBool compiler_semantic_cfg_branch_for(SZrCompilerState *cs,
                                         TZrUInt32 conditionSlot,
                                         SZrAstNode *node,
                                         TZrUInt32 bodyBlock,
                                         TZrUInt32 joinBlock);
TZrBool compiler_semantic_cfg_jump(SZrCompilerState *cs,
                                   TZrUInt32 target,
                                   SZrFileRange range);
TZrBool compiler_semantic_cfg_jump_edge(
        SZrCompilerState *cs,
        TZrUInt32 target,
        EZrParserCfgEdgeKind edgeKind,
        SZrAstNode *sourceNode,
        SZrFileRange range);
TZrBool compiler_semantic_cfg_jump_abrupt(SZrCompilerState *cs,
                                          TZrUInt32 target,
                                          SZrFileRange range);
TZrBool compiler_semantic_cfg_branch_value(
        SZrCompilerState *cs,
        TZrValueId condition,
        TZrUInt32 trueBlock,
        TZrUInt32 falseBlock,
        SZrAstNode *sourceNode,
        SZrFileRange range);
TZrBool compiler_semantic_cfg_cleanup_dispatch(
        SZrCompilerState *cs,
        TZrValueId selector,
        TZrUInt32 completionBlock,
        TZrUInt32 joinBlock,
        SZrAstNode *sourceNode,
        SZrFileRange range);
TZrBool compiler_semantic_cfg_begin_invoke(
        SZrCompilerState *cs,
        SZrAstNode *callNode,
        SZrFileRange range);
TZrBool compiler_semantic_cfg_split_invoke(
        SZrCompilerState *cs,
        SZrAstNode *callNode,
        SZrFileRange range);
TZrBool compiler_semantic_cfg_ensure_active(SZrCompilerState *cs);
TZrBool compiler_semantic_cfg_finalize(SZrCompilerState *cs);
TZrBool compiler_semantic_cfg_try_catch_is_supported(
        SZrCompilerState *cs,
        const SZrAstNode *node);
TZrBool compiler_semantic_cfg_try_catch_handler_terminates(
        const SZrAstNode *node,
        TZrSize catchIndex);
const SZrAstNode *compiler_semantic_cfg_supported_direct_call(
        const SZrAstNode *node);
const SZrAstNode *compiler_semantic_cfg_supported_local_assignment_call(
        SZrCompilerState *cs, const SZrAstNode *expression);
TZrBool compiler_semantic_cfg_emit_exception_payload(
        SZrCompilerState *cs,
        SZrFileRange sourceRange,
        TZrTypeId *outTypeId,
        TZrValueId *outValueId);
TZrBool compiler_semantic_cfg_catch_type_is_resolvable(
        SZrCompilerState *cs,
        const SZrType *typeInfo);
TZrBool compiler_semantic_cfg_try_call_arguments_are_exact(
        SZrCompilerState *cs,
        const SZrFunctionCall *call,
        const SZrResolvedCallSignature *resolvedSignature,
        TZrUInt32 firstArgumentSlot);
TZrBool compiler_semantic_cfg_begin_try_catch(
        SZrCompilerState *cs,
        SZrAstNode *node,
        SZrCompilerSemanticCatchPlan *plan,
        SZrArray *entrySlots);
TZrBool compiler_semantic_cfg_enter_try_catch_handler(
        SZrCompilerState *cs,
        SZrAstNode *node,
        SZrCompilerSemanticCatchPlan *plan,
        TZrSize catchIndex,
        TZrUInt32 bindingSlot,
        SZrArray *entrySlots,
        TZrBool *outEntered);
TZrBool compiler_semantic_cfg_complete_try_catch(
        SZrCompilerState *cs,
        SZrAstNode *node,
        SZrCompilerSemanticCatchPlan *plan,
        TZrSize catchIndex,
        TZrBool handlerTerminates,
        SZrArray *entrySlots);
TZrBool compiler_semantic_cfg_try_finally_is_supported(
        SZrCompilerState *cs,
        const SZrAstNode *node);
TZrBool compiler_semantic_cfg_begin_try_finally(
        SZrCompilerState *cs,
        SZrAstNode *node,
        SZrCompilerSemanticFinallyPlan *plan);
TZrBool compiler_semantic_cfg_enter_try_finally_cleanup(
        SZrCompilerState *cs,
        SZrAstNode *node,
        SZrCompilerSemanticFinallyPlan *plan);
TZrBool compiler_semantic_cfg_complete_try_finally(
        SZrCompilerState *cs,
        SZrAstNode *node,
        SZrCompilerSemanticFinallyPlan *plan);
TZrBool compiler_semantic_cfg_return_through_finally_is_active(
        const SZrCompilerState *cs);
TZrBool compiler_semantic_cfg_redirect_return_through_finally(
        SZrCompilerState *cs,
        TZrUInt32 valueSlot,
        SZrFileRange range);
TZrBool compiler_semantic_cfg_throw_through_finally_is_active(
        const SZrCompilerState *cs);
TZrBool compiler_semantic_cfg_redirect_throw_through_finally(
        SZrCompilerState *cs,
        TZrUInt32 valueSlot,
        SZrFileRange range);
TZrBool compiler_semantic_cfg_break_through_finally_is_active(
        const SZrCompilerState *cs,
        TZrUInt32 targetBlock);
TZrBool compiler_semantic_cfg_redirect_break_through_finally(
        SZrCompilerState *cs,
        TZrUInt32 targetBlock,
        SZrFileRange range);
TZrBool compiler_semantic_cfg_continue_through_finally_is_active(
        const SZrCompilerState *cs,
        TZrUInt32 targetBlock);
TZrBool compiler_semantic_cfg_redirect_continue_through_finally(
        SZrCompilerState *cs,
        TZrUInt32 targetBlock,
        SZrFileRange range);
TZrBool compiler_semantic_cfg_terminate_throw(
        SZrCompilerState *cs,
        TZrUInt32 valueSlot,
        SZrFileRange range);
TZrBool compiler_semantic_cfg_terminate_throw_value(
        SZrCompilerState *cs,
        TZrValueId valueId,
        SZrFileRange range);
TZrBool compiler_semantic_cfg_terminate_return(
        SZrCompilerState *cs,
        TZrUInt32 valueSlot,
        SZrFileRange range);
TZrBool compiler_semantic_cfg_terminate_return_value(
        SZrCompilerState *cs,
        TZrValueId valueId,
        SZrFileRange range);
void compiler_semantic_cfg_enter(SZrCompilerState *cs, TZrUInt32 block);
TZrBool compiler_semantic_cfg_capture_slots(SZrCompilerState *cs,
                                            SZrArray *snapshot);
TZrBool compiler_semantic_cfg_restore_slots(SZrCompilerState *cs,
                                            const SZrArray *snapshot);
void compiler_semantic_cfg_free_slots(SZrCompilerState *cs,
                                      SZrArray *snapshot);
TZrBool compiler_semantic_cfg_finish(SZrCompilerState *cs);
TZrBool compiler_semantic_ir_get_slot_identity(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot,
        SZrCompilerSemanticIrSlotIdentity *outIdentity);
TZrBool compiler_semantic_ir_register_local(SZrCompilerState *cs,
                                             SZrString *name,
                                             SZrSyntaxContext syntaxContext,
                                             TZrUInt32 stackSlot,
                                             SZrFileRange sourceRange,
                                             TZrBool initialized);
TZrBool compiler_semantic_ir_lower_load(SZrCompilerState *cs,
                                        TZrUInt32 stackSlot,
                                        TZrUInt32 resultSlot,
                                        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_lower_literal(SZrCompilerState *cs,
                                           TZrUInt32 resultSlot,
                                           TZrUInt32 constantPoolIndex,
                                           EZrValueType valueType,
                                           SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_lower_binary(
        SZrCompilerState *cs,
        EZrInstructionCode opcode,
        TZrUInt32 leftSlot,
        TZrUInt32 rightSlot,
        TZrUInt32 resultSlot,
        const SZrInferredType *resultType,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_transfer_expression_result(
        SZrCompilerState *cs,
        TZrUInt32 sourceSlot,
        TZrUInt32 destinationSlot,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_lower_store(SZrCompilerState *cs,
                                         TZrUInt32 stackSlot,
                                         TZrUInt32 valueSlot,
                                         SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_lower_ownership(
        SZrCompilerState *cs,
        EZrOwnershipBuiltinKind builtinKind,
        TZrUInt32 sourceSlot,
        TZrUInt32 resultSlot,
        SZrAstNode *sourceExpression,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_lower_constructed_ownership(
        SZrCompilerState *cs,
        EZrOwnershipBuiltinKind builtinKind,
        TZrUInt32 sourceSlot,
        TZrUInt32 resultSlot,
        SZrAstNode *constructExpression,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_lower_call(
        SZrCompilerState *cs,
        EZrSemanticIrOpcode opcode,
        TZrUInt32 callableSlot,
        TZrLoanId receiverLoanId,
        TZrUInt32 firstArgumentSlot,
        TZrUInt32 argumentCount,
        TZrUInt32 resultSlot,
        const SZrInferredType *resultType,
        TZrSymbolId symbolId,
        SZrAstNode *callNode,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_lower_value_construct(
        SZrCompilerState *cs,
        TZrUInt32 destinationSlot,
        TZrTypeId typeId,
        TZrSymbolId constructorId,
        const TZrUInt32 *argumentSlots,
        TZrSize argumentCount,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_lower_value_construct_to_place(
        SZrCompilerState *cs,
        TZrUInt32 destinationSlot,
        TZrPlaceId destinationPlaceId,
        TZrTypeId typeId,
        TZrSymbolId constructorId,
        const TZrUInt32 *argumentSlots,
        TZrSize argumentCount,
        SZrFileRange sourceRange);
TZrLoanId compiler_semantic_ir_begin_receiver_call(
        SZrCompilerState *cs,
        TZrUInt32 receiverSlot,
        EZrCanonicalReceiverEffect receiverEffect,
        SZrFileRange sourceRange);
TZrPlaceId compiler_semantic_ir_place_for_slot(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_bind_slot_to_place(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot,
        TZrPlaceId placeId);
const SZrSemanticContiguousViewFact *
compiler_semantic_ir_contiguous_view_fact_for_slot(
        SZrCompilerState *cs,
        TZrUInt32 viewSlot,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_record_contiguous_view(
        SZrCompilerState *cs,
        TZrUInt32 viewSlot,
        TZrPlaceId sourcePlaceId,
        TZrUInt32 startSlot,
        TZrUInt32 lengthSlot,
        EZrSemanticContiguousSourceKind sourceKind,
        TZrRegionId regionId,
        TZrBool isReadOnly,
        TZrBool hasKnownStart,
        TZrInt64 knownStart,
        TZrBool hasKnownLength,
        TZrInt64 knownLength,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_record_bounds_fact(
        SZrCompilerState *cs,
        TZrUInt32 viewSlot,
        TZrUInt32 indexSlot,
        TZrUInt32 lengthSlot,
        TZrBool hasKnownIndex,
        TZrInt64 knownIndex,
        SZrFileRange sourceRange,
        TZrBool *outCheckElided);
TZrPlaceId compiler_semantic_ir_project_field(
        SZrCompilerState *cs,
        TZrPlaceId parentPlaceId,
        TZrSymbolId fieldIdentity,
        SZrFileRange sourceRange);
TZrPlaceId compiler_semantic_ir_project_index(
        SZrCompilerState *cs,
        TZrPlaceId parentPlaceId,
        TZrUInt32 indexStackSlot,
        SZrFileRange sourceRange);
TZrLoanId compiler_semantic_ir_begin_receiver_call_place(
        SZrCompilerState *cs,
        TZrPlaceId receiverPlaceId,
        EZrCanonicalReceiverEffect receiverEffect,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_activate_receiver_call(
        SZrCompilerState *cs,
        TZrLoanId loanId,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_project_receiver_call_result(
        SZrCompilerState *cs,
        TZrLoanId loanId,
        TZrUInt32 resultSlot,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_record_property_ref_get(
        SZrCompilerState *cs,
        TZrUInt32 receiverSlot,
        TZrUInt32 resultSlot,
        const SZrTypeMemberInfo *propertyMember,
        const SZrTypeMemberInfo *getterAccessor,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_record_property_ref_load(
        SZrCompilerState *cs,
        TZrUInt32 referenceSlot,
        TZrUInt32 targetSlot,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_record_property_ref_store(
        SZrCompilerState *cs,
        TZrUInt32 referenceSlot,
        TZrUInt32 sourceSlot,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_end_receiver_call(
        SZrCompilerState *cs,
        TZrLoanId loanId,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_record_iterator_yield(
        SZrCompilerState *cs,
        TZrTypeId elementTypeId,
        SZrFileRange sourceRange);
TZrBool compiler_semantic_ir_record_iterator_complete(
        SZrCompilerState *cs,
        SZrFileRange sourceRange);
TZrBool compiler_iterator_function_contains_yield(const SZrAstNode *body);
TZrBool compile_type_has_protocol_mask(SZrCompilerState *cs, SZrString *typeName, TZrUInt64 protocolMask);
TZrBool compiler_iterator_current_function_contains_yield(
        const SZrCompilerState *cs);
void compiler_iterator_compile_yield(SZrCompilerState *cs, SZrAstNode *node);

static ZR_FORCE_INLINE EZrMetaType compiler_resolve_meta_type_name(SZrString *metaName) {
    TZrNativeString metaNameText;

    if (metaName == ZR_NULL) {
        return ZR_META_ENUM_MAX;
    }

    metaNameText = ZrCore_String_GetNativeStringShort(metaName);
    if (metaNameText == ZR_NULL) {
        return ZR_META_ENUM_MAX;
    }

    if (strcmp(metaNameText, "constructor") == 0) {
        return ZR_META_CONSTRUCTOR;
    }
    if (strcmp(metaNameText, "destructor") == 0) {
        return ZR_META_DESTRUCTOR;
    }
    if (strcmp(metaNameText, "add") == 0) {
        return ZR_META_ADD;
    }
    if (strcmp(metaNameText, "sub") == 0) {
        return ZR_META_SUB;
    }
    if (strcmp(metaNameText, "mul") == 0) {
        return ZR_META_MUL;
    }
    if (strcmp(metaNameText, "div") == 0) {
        return ZR_META_DIV;
    }
    if (strcmp(metaNameText, "mod") == 0) {
        return ZR_META_MOD;
    }
    if (strcmp(metaNameText, "pow") == 0) {
        return ZR_META_POW;
    }
    if (strcmp(metaNameText, "neg") == 0) {
        return ZR_META_NEG;
    }
    if (strcmp(metaNameText, "compare") == 0) {
        return ZR_META_COMPARE;
    }
    if (strcmp(metaNameText, "toBool") == 0) {
        return ZR_META_TO_BOOL;
    }
    if (strcmp(metaNameText, "toString") == 0) {
        return ZR_META_TO_STRING;
    }
    if (strcmp(metaNameText, "toInt") == 0) {
        return ZR_META_TO_INT;
    }
    if (strcmp(metaNameText, "toUInt") == 0) {
        return ZR_META_TO_UINT;
    }
    if (strcmp(metaNameText, "toFloat") == 0) {
        return ZR_META_TO_FLOAT;
    }
    if (strcmp(metaNameText, "call") == 0) {
        return ZR_META_CALL;
    }
    if (strcmp(metaNameText, "getter") == 0) {
        return ZR_META_GETTER;
    }
    if (strcmp(metaNameText, "setter") == 0) {
        return ZR_META_SETTER;
    }
    if (strcmp(metaNameText, "shiftLeft") == 0) {
        return ZR_META_SHIFT_LEFT;
    }
    if (strcmp(metaNameText, "shiftRight") == 0) {
        return ZR_META_SHIFT_RIGHT;
    }
    if (strcmp(metaNameText, "bitAnd") == 0) {
        return ZR_META_BIT_AND;
    }
    if (strcmp(metaNameText, "bitOr") == 0) {
        return ZR_META_BIT_OR;
    }
    if (strcmp(metaNameText, "bitXor") == 0) {
        return ZR_META_BIT_XOR;
    }
    if (strcmp(metaNameText, "bitNot") == 0) {
        return ZR_META_BIT_NOT;
    }
    if (strcmp(metaNameText, "getItem") == 0) {
        return ZR_META_GET_ITEM;
    }
    if (strcmp(metaNameText, "setItem") == 0) {
        return ZR_META_SET_ITEM;
    }
    if (strcmp(metaNameText, "close") == 0) {
        return ZR_META_CLOSE;
    }
    return ZR_META_ENUM_MAX;
}

typedef struct ZrExternCompilerTempRoot {
    SZrState *state;
    SZrFunctionStackAnchor savedStackTopAnchor;
    SZrFunctionStackAnchor slotAnchor;
    TZrBool active;
} ZrExternCompilerTempRoot;

typedef struct SZrCompilerArraySnapshot {
    TZrPtr data;
    TZrSize length;
    TZrSize elementSize;
} SZrCompilerArraySnapshot;

#pragma pack(push, 1)
typedef struct SZrCompiledPrototypeInfo {
    TZrUInt32 nameStringIndex;
    TZrUInt32 type;
    TZrUInt32 accessModifier;
    TZrUInt32 inheritsCount;
    TZrUInt32 membersCount;
    TZrUInt64 protocolMask;
    TZrUInt32 hasDecoratorMetadata;
    TZrUInt32 decoratorMetadataConstantIndex;
    TZrUInt32 decoratorsCount;
    TZrUInt32 modifierFlags;
    TZrUInt32 nextVirtualSlotIndex;
    TZrUInt32 nextPropertyIdentity;
    TZrUInt32 layoutByteSize;
    TZrUInt32 layoutByteAlign;
} SZrCompiledPrototypeInfo;

typedef struct SZrCompiledMemberInfo {
    TZrUInt32 memberType;
    TZrUInt32 nameStringIndex;
    TZrUInt32 accessModifier;
    TZrUInt32 isStatic;
    TZrUInt32 isConst;
    TZrUInt32 fieldTypeNameStringIndex;
    TZrUInt32 fieldOffset;
    TZrUInt32 fieldSize;
    TZrUInt32 isMetaMethod;
    TZrUInt32 metaType;
    TZrUInt32 functionConstantIndex;
    TZrUInt32 parameterCount;
    TZrUInt32 returnTypeNameStringIndex;
    TZrUInt32 reservedRemovedUsingManaged;
    TZrUInt32 ownershipQualifier;
    TZrUInt32 callsClose;
    TZrUInt32 callsDestructor;
    TZrUInt32 declarationOrder;
    TZrUInt32 contractRole;
    TZrUInt32 hasDecoratorMetadata;
    TZrUInt32 decoratorMetadataConstantIndex;
    TZrUInt32 hasDecoratorNames;
    TZrUInt32 decoratorNamesConstantIndex;
    TZrUInt32 modifierFlags;
    TZrUInt32 ownerTypeNameStringIndex;
    TZrUInt32 baseDefinitionOwnerTypeNameStringIndex;
    TZrUInt32 baseDefinitionNameStringIndex;
    TZrUInt32 virtualSlotIndex;
    TZrUInt32 interfaceContractSlot;
    TZrUInt32 propertyIdentity;
    TZrUInt32 accessorRole;                 // EZrPropertyAccessorRole numeric payload
} SZrCompiledMemberInfo;
#pragma pack(pop)

typedef char ZrCompilerCompiledMemberInfoV34LayoutMustRemainStable[
        sizeof(SZrCompiledMemberInfo) == 31U * sizeof(TZrUInt32) ? 1 : -1];

EZrOwnershipQualifier get_member_receiver_qualifier(SZrAstNode *node) ;

EZrCanonicalReceiverEffect get_member_receiver_effect(SZrAstNode *node) ;

TZrBool compiler_receiver_effect_can_implement(
        EZrCanonicalReceiverEffect requiredEffect,
        EZrCanonicalReceiverEffect implementationEffect) ;

TZrBool compiler_validate_receiver_call(
        SZrCompilerState *cs,
        SZrAstNode *receiverNode,
        SZrString *receiverTypeName,
        EZrOwnershipQualifier receiverQualifier,
        const SZrTypeMemberInfo *memberInfo,
        TZrBool receiverIsAddressable,
        SZrFileRange location) ;

EZrOwnershipQualifier get_implicit_this_ownership_qualifier(EZrOwnershipQualifier receiverQualifier) ;

void ZrParser_CompilerState_Init(SZrCompilerState *cs, SZrState *state) ;

void ZrParser_CompilerState_Free(SZrCompilerState *cs) ;

SZrFunction *compiler_new_function(SZrCompilerState *cs);

void print_error_suggestion(const TZrChar *msg) ;

void ZrParser_CompileTime_Error(SZrCompilerState *cs, EZrCompileTimeErrorLevel level, const TZrChar *message, SZrFileRange location) ;

void ZrParser_Compiler_Error(SZrCompilerState *cs, const TZrChar *msg, SZrFileRange location) ;

ZR_PARSER_API TZrInstruction create_instruction_0(EZrInstructionCode opcode, TZrUInt16 operandExtra) ;

ZR_PARSER_API TZrInstruction create_instruction_1(EZrInstructionCode opcode, TZrUInt16 operandExtra, TZrInt32 operand) ;

ZR_PARSER_API TZrInstruction create_instruction_2(EZrInstructionCode opcode, TZrUInt16 operandExtra, TZrUInt16 operand1,
                                    TZrUInt16 operand2) ;

ZR_PARSER_API TZrInstruction create_instruction_4(EZrInstructionCode opcode, TZrUInt16 operandExtra, TZrUInt8 op0, TZrUInt8 op1,
                                    TZrUInt8 op2, TZrUInt8 op3) ;

TZrBool compiler_copy_range_to_raw(SZrCompilerState *cs,
                                          TZrPtr *outMemory,
                                          const TZrPtr source,
                                          TZrSize count,
                                          TZrSize elementSize) ;

TZrBool compiler_capture_array_snapshot(SZrCompilerState *cs,
                                               const SZrArray *source,
                                               SZrCompilerArraySnapshot *snapshot) ;

void compiler_restore_array_snapshot(SZrCompilerState *cs,
                                            SZrArray *target,
                                            SZrCompilerArraySnapshot *snapshot) ;

void compiler_release_array_snapshot(SZrCompilerState *cs,
                                            SZrCompilerArraySnapshot *snapshot) ;

TZrBool compiler_copy_function_exception_metadata_slice(SZrCompilerState *cs,
                                                                SZrFunction *function,
                                                                TZrSize executionStart,
                                                                TZrSize catchStart,
                                                                TZrSize handlerStart,
                                                                SZrAstNode *sourceNode) ;

ZR_PARSER_API TZrBool compiler_assemble_final_function(SZrCompilerState *cs,
                                                       SZrFunction *function,
                                                       SZrAstNode *sourceNode,
                                                       TZrBool copyCurrentFunctionBuffers,
                                                       TZrBool preserveExistingSignature);

void compiler_rebind_moved_child_constants(SZrState *state, SZrFunction *function,
                                           SZrFunction *const *sourceChildren);

TZrBool compiler_attach_detached_function_prototype_context(SZrState *state,
                                                                   SZrFunction *detachedFunction,
                                                                   SZrFunction *entryFunction) ;

void emit_instruction(SZrCompilerState *cs, TZrInstruction instruction) ;

TZrUInt32 add_constant(SZrCompilerState *cs, SZrTypeValue *value) ;

TZrBool compiler_value_is_compile_time_function_pointer(SZrCompilerState *cs, const SZrTypeValue *value) ;

TZrBool compiler_is_runtime_safe_compile_time_value_internal(SZrCompilerState *cs,
                                                                  const SZrTypeValue *value,
                                                                  SZrRawObject **visitedObjects,
                                                                  TZrSize visitedCount,
                                                                  TZrUInt32 depth) ;

TZrUInt32 allocate_local_var(SZrCompilerState *cs, SZrString *name) ;
TZrBool compiler_binding_contexts_equal(
        SZrSyntaxContext left,
        SZrSyntaxContext right,
        EZrSyntaxNamespace namespaceKind);
TZrUInt32 allocate_local_var_with_context(
        SZrCompilerState *cs,
        SZrString *name,
        SZrSyntaxContext syntaxContext) ;

TZrSize ZrParser_Compiler_GetLocalStackFloor(const SZrCompilerState *cs) ;

TZrUInt32 compiler_get_cached_null_constant_index(SZrCompilerState *cs) ;

TZrUInt32 compiler_get_or_add_member_entry(SZrCompilerState *cs, SZrString *memberName) ;
TZrBool compiler_property_reference_load(
        SZrCompilerState *cs,
        TZrUInt32 referenceSlot,
        TZrUInt32 targetSlot,
        SZrFileRange location);
TZrBool compiler_property_reference_store(
        SZrCompilerState *cs,
        TZrUInt32 referenceSlot,
        TZrUInt32 sourceSlot,
        SZrFileRange location);
TZrUInt32 compiler_get_or_add_member_entry_with_flags(SZrCompilerState *cs,
                                                      SZrString *memberName,
                                                      TZrUInt8 flags) ;
TZrUInt32 compiler_get_or_add_member_entry_bound_with_flags(SZrCompilerState *cs,
                                                            SZrString *memberName,
                                                            TZrUInt32 prototypeIndex,
                                                            TZrUInt32 descriptorIndex,
                                                            TZrUInt8 flags) ;

void ZrParser_Compiler_TrimStackToCount(SZrCompilerState *cs, TZrSize targetCount) ;

void ZrParser_Compiler_TrimStackToSlot(SZrCompilerState *cs, TZrUInt32 slot) ;

void ZrParser_Compiler_TrimStackBy(SZrCompilerState *cs, TZrSize amount) ;

TZrUInt32 find_local_var(SZrCompilerState *cs, SZrString *name) ;
TZrUInt32 find_local_var_with_context(
        SZrCompilerState *cs,
        SZrString *name,
        SZrSyntaxContext syntaxContext) ;

TZrUInt32 find_closure_var(SZrCompilerState *cs, SZrString *name) ;
TZrUInt32 find_closure_var_with_context(
        SZrCompilerState *cs,
        SZrString *name,
        SZrSyntaxContext syntaxContext) ;

TZrUInt32 allocate_closure_var(SZrCompilerState *cs, SZrString *name, TZrBool inStack) ;
TZrUInt32 allocate_closure_var_with_context(
        SZrCompilerState *cs,
        SZrString *name,
        SZrSyntaxContext syntaxContext,
        TZrBool inStack) ;

TZrUInt32 find_child_function_index(SZrCompilerState *cs, SZrString *name) ;
TZrUInt32 find_child_function_index_with_context(
        SZrCompilerState *cs,
        SZrString *name,
        SZrSyntaxContext syntaxContext) ;
SZrAstNode *find_function_declaration(SZrCompilerState *cs, SZrString *funcName);

TZrUInt32 generate_function_reference_path_constant(SZrCompilerState *cs, TZrUInt32 childFunctionIndex) ;

TZrUInt32 allocate_stack_slot(SZrCompilerState *cs) ;

void compiler_advance_stack_to_fresh_slot(SZrCompilerState *cs) ;
void compiler_keep_nullable_struct_slots(SZrCompilerState *cs);
void compiler_step_over_nullable_struct_slots(SZrCompilerState *cs);

SZrString *extract_simple_type_name_from_type_node(SZrAstNode *typeNode) ;

TZrBool compiler_type_has_constructor(SZrCompilerState *cs, SZrString *typeName) ;
TZrBool compiler_type_has_parameterless_constructor(SZrCompilerState *cs, SZrString *typeName);
SZrString *compile_expression_build_qualified_module_member_type_name(SZrCompilerState *cs,
                                                                      SZrString *moduleName,
                                                                      SZrString *memberName);
/* The name that an imported type has in its own module, or null for a type of this module. */
SZrString *compiler_imported_type_export_name(SZrCompilerState *cs, const SZrTypePrototypeInfo *info);
/* Load the prototype of a base class. An imported one comes from its module. */
TZrUInt32 emit_load_base_prototype(SZrCompilerState *cs, SZrString *typeName, SZrFileRange location);
TZrBool compiler_struct_register_imported_definition(SZrCompilerState *cs, SZrTypePrototypeInfo *info);
TZrBool compiler_member_is_imported_struct_method(const SZrTypeMemberInfo *member);
TZrUInt32 emit_load_imported_struct_method(SZrCompilerState *cs,
                                           SZrString *structName,
                                           const SZrTypeMemberInfo *member,
                                           SZrFileRange location);
/* Add the default values an imported constructor has for the arguments after argCount, which includes the receiver. */
TZrBool emit_missing_constructor_defaults(SZrCompilerState *cs,
                                          SZrString *typeName,
                                          TZrUInt32 constructorOrder,
                                          TZrUInt32 receiverSlot,
                                          TZrUInt32 *argCount);

void emit_constant_to_slot(SZrCompilerState *cs, TZrUInt32 slot, const SZrTypeValue *value) ;

void emit_string_constant_to_slot(SZrCompilerState *cs, TZrUInt32 slot, SZrString *value) ;

void compiler_register_function_type_binding(SZrCompilerState *cs, SZrFunctionDeclaration *funcDecl) ;
TZrBool compiler_refine_member_callable_variable_binding(
        SZrCompilerState *cs,
        SZrString *name,
        SZrSyntaxContext syntaxContext,
        SZrAstNode *declarationNode,
        const SZrInferredType *type);
TZrBool compiler_refine_function_type_binding_return(
        SZrCompilerState *cs,
        SZrAstNode *declarationNode,
        const SZrInferredType *returnType);
TZrBool compiler_publish_lambda_callable_binding_identity(
        SZrCompilerState *cs,
        SZrTypeEnvironment *env,
        TZrSize bindingIndex,
        SZrAstNode *lambdaNode);

void compiler_register_named_value_binding_to_env(SZrCompilerState *cs,
                                                         SZrTypeEnvironment *env,
                                                         SZrString *name,
                                                         SZrString *typeName) ;

void compiler_register_extern_function_type_binding_to_env(SZrCompilerState *cs,
                                                           SZrAstNode *declarationNode,
                                                           SZrTypeEnvironment *env,
                                                           SZrExternFunctionDeclaration *functionDecl) ;

TZrUInt32 find_local_var_in_current_scope(SZrCompilerState *cs, SZrString *name) ;
TZrUInt32 find_local_var_in_current_scope_with_context(
        SZrCompilerState *cs,
        SZrString *name,
        SZrSyntaxContext syntaxContext) ;

ZR_PARSER_API void ZrParser_Compiler_PredeclareFunctionBindings(SZrCompilerState *cs, SZrAstNodeArray *statements) ;

TZrBool compiler_is_compile_tool_import_declaration(const SZrState *state,
                                                     const SZrAstNode *node) ;

TZrUInt32 emit_load_global_identifier(SZrCompilerState *cs, SZrString *name) ;
void compile_identifier_variable(SZrCompilerState *cs, SZrAstNode *node, SZrString *name);
SZrString *compiler_runtime_method_name(SZrCompilerState *cs, const SZrTypeMemberInfo *member);
/* The name under which the loaded type has the constructor with this declaration order. */
SZrString *compiler_constructor_runtime_name(SZrCompilerState *cs, SZrString *typeName, TZrUInt32 constructorOrder);
TZrUInt32 emit_load_announced_member(SZrCompilerState *cs, const SZrTypeMemberInfo *member);
void emit_object_field_assignment_from_expression(SZrCompilerState *cs,
                                                         TZrUInt32 objectSlot,
                                                         SZrString *fieldName,
                                                         const SZrType *fieldType,
                                                         SZrAstNode *expression,
                                                         TZrUInt8 memberFlags);

void emit_class_static_field_initializers(SZrCompilerState *cs, SZrAstNode *classNode) ;
void emit_struct_static_field_initializers(SZrCompilerState *cs, SZrAstNode *structNode);
void emit_class_instance_field_initializers(SZrCompilerState *cs, SZrAstNode *classNode);

/* ref/out parameters carry a managed reference to caller storage. */
TZrBool compiler_stack_slot_is_reference_parameter(SZrCompilerState *cs, TZrUInt32 stackSlot);
/* Whether the slot holds a reference to a variable that nested functions share. */
TZrBool compiler_local_slot_is_shared(const SZrCompilerState *cs, TZrUInt32 stackSlot);
/* Records the type of the struct variable that was just declared in the slot. */
void compiler_note_struct_variable(SZrCompilerState *cs, TZrUInt32 stackSlot, const SZrInferredType *type);
/* Whether a variant of the union has a payload with an owner, such as Unique<T>. */
TZrBool compiler_union_owns_payload(SZrCompilerState *cs, SZrString *typeName);
/* Call after a variable is declared in valueSlot. When a nested function uses a struct, or passes another variable on
 * by reference, the name stands for a shared copy from here on. Returns the slot of the reference to it, or none. */
TZrUInt32 compiler_share_captured_variable(SZrCompilerState *cs, SZrString *name, SZrSyntaxContext syntaxContext,
                                           TZrUInt32 valueSlot, const SZrInferredType *type, SZrFileRange location);
/* The same for a variable whose type is already known by its name. */
void compiler_share_captured_binding(SZrCompilerState *cs, const SZrIdentifier *name, SZrFileRange location);
/* The same for the parameters of a function, before its body. */
void compiler_share_captured_parameters(SZrCompilerState *cs, const SZrAstNodeArray *params);
/* Gives each shared variable and `ref` parameter that this function captured a local with the reference. */
void compiler_bind_captured_references(SZrCompilerState *cs, SZrFileRange location);
/* Importing modules read an exported variable from a plain slot when the module has run. A struct variable has frame
 * storage, or is shared, so it gets a slot of its own for that and is stored there before the module returns. */
TZrUInt32 compiler_reserve_struct_export_slot(SZrCompilerState *cs);
void compiler_store_struct_exports(SZrCompilerState *cs, SZrFileRange location);
TZrBool compiler_check_reference_argument_is_writable(SZrCompilerState *cs, SZrAstNode *argument);

TZrUInt32 compile_property_reference_place(
        SZrCompilerState *cs, SZrAstNode *expression, SZrFileRange location);

void compiler_begin_constructor_const_field_tracking(SZrCompilerState *cs) ;

void compiler_end_constructor_const_field_tracking(SZrCompilerState *cs) ;

TZrBool compiler_record_constructor_const_field_assignment(SZrCompilerState *cs,
                                                                  SZrString *fieldName,
                                                                  const TZrChar *op,
                                                                  SZrFileRange location) ;

TZrBool compiler_validate_constructor_const_field_initialization(SZrCompilerState *cs,
                                                                 SZrAstNode *body,
                                                                 SZrFileRange location) ;

TZrBool compiler_validate_init_accessor_const_field_writes(SZrCompilerState *cs,
                                                            SZrAstNode *body,
                                                            SZrFileRange location) ;

void compiler_type_members_restore_declaration_order(SZrArray *members) ;

SZrString *compiler_create_hidden_property_accessor_name(SZrCompilerState *cs, SZrString *propertyName,
                                                         TZrBool isSetter) ;

void emit_super_constructor_call(SZrCompilerState *cs,
                                 SZrString *superTypeName,
                                 SZrAstNodeArray *superArgs,
                                 SZrArray *argumentMarkers);

SZrString *create_hidden_extern_local_name(SZrCompilerState *cs, const TZrChar *prefix) ;

TZrBool extern_compiler_string_equals(SZrString *value, const TZrChar *literal) ;

TZrBool extern_compiler_identifier_equals(SZrAstNode *node, const TZrChar *literal) ;

TZrBool extern_compiler_make_string_value(SZrCompilerState *cs, const TZrChar *text, SZrTypeValue *outValue) ;

TZrBool extern_compiler_temp_root_begin(SZrCompilerState *cs, ZrExternCompilerTempRoot *root) ;

SZrTypeValue *extern_compiler_temp_root_value(ZrExternCompilerTempRoot *root) ;

TZrBool extern_compiler_temp_root_set_value(ZrExternCompilerTempRoot *root, const SZrTypeValue *value) ;

TZrBool extern_compiler_temp_root_set_object(ZrExternCompilerTempRoot *root,
                                                    SZrObject *object,
                                                    EZrValueType type) ;

void extern_compiler_temp_root_end(ZrExternCompilerTempRoot *root) ;

TZrBool extern_compiler_set_object_field(SZrCompilerState *cs,
                                                SZrObject *object,
                                                const TZrChar *fieldName,
                                                const SZrTypeValue *value) ;

TZrBool extern_compiler_push_array_value(SZrCompilerState *cs, SZrObject *array, const SZrTypeValue *value) ;

SZrObject *extern_compiler_new_object_constant(SZrCompilerState *cs) ;

SZrObject *extern_compiler_new_array_constant(SZrCompilerState *cs) ;

TZrBool extern_compiler_match_decorator_path(SZrAstNode *decoratorNode,
                                                    const TZrChar *leafName,
                                                    TZrBool requireCall,
                                                    SZrFunctionCall **outCall) ;

SZrAstNode *extern_compiler_decorators_find_call(SZrAstNodeArray *decorators,
                                                        const TZrChar *leafName,
                                                        SZrFunctionCall **outCall) ;

TZrBool extern_compiler_decorators_has_flag(SZrAstNodeArray *decorators, const TZrChar *leafName) ;

TZrBool extern_compiler_extract_string_argument(SZrFunctionCall *call, SZrString **outString) ;

TZrBool extern_compiler_extract_int_argument(SZrFunctionCall *call, TZrInt64 *outValue) ;

SZrString *extern_compiler_decorators_get_string_arg(SZrAstNodeArray *decorators, const TZrChar *leafName) ;

TZrBool extern_compiler_decorators_get_int_arg(SZrAstNodeArray *decorators,
                                                      const TZrChar *leafName,
                                                      TZrInt64 *outValue) ;

/* 枚举自动值游标：在取值为 memberValue 的成员之后推进。memberValue 为 INT64_MAX 时
 * 不执行有符号加一，只置 *autoValueExhausted；否则写入后继并清除该标志。 */
void extern_compiler_enum_advance_auto_value(TZrInt64 memberValue,
                                                    TZrInt64 *nextAutoValue,
                                                    TZrBool *autoValueExhausted) ;

SZrAstNode *extern_compiler_find_named_declaration(SZrExternBlock *externBlock, SZrString *name) ;

TZrBool extern_compiler_is_precise_ffi_primitive_name(SZrString *name) ;

TZrBool extern_compiler_wrap_pointer_descriptor(SZrCompilerState *cs,
                                                       SZrTypeValue *baseValue,
                                                       const TZrChar *directionText) ;

TZrBool extern_compiler_descriptor_set_string_field(SZrCompilerState *cs,
                                                           SZrObject *object,
                                                           const TZrChar *fieldName,
                                                           const TZrChar *text) ;

TZrBool extern_compiler_descriptor_set_string_object_field(SZrCompilerState *cs,
                                                                  SZrObject *object,
                                                                  const TZrChar *fieldName,
                                                                  SZrString *text) ;

TZrBool extern_compiler_descriptor_set_int_field(SZrCompilerState *cs,
                                                        SZrObject *object,
                                                        const TZrChar *fieldName,
                                                        TZrInt64 value) ;

const TZrChar *extern_compiler_direction_from_decorators(SZrAstNodeArray *decorators) ;

TZrBool extern_compiler_apply_string_charset(SZrCompilerState *cs,
                                                    SZrTypeValue *descriptorValue,
                                                    SZrString *charsetName) ;

TZrBool extern_compiler_build_type_descriptor_value(SZrCompilerState *cs,
                                                           SZrExternBlock *externBlock,
                                                           SZrType *type,
                                                           SZrAstNodeArray *decorators,
                                                           SZrFileRange location,
                                                           SZrTypeValue *outValue) ;

TZrBool extern_compiler_build_signature_descriptor_value(SZrCompilerState *cs,
                                                                SZrExternBlock *externBlock,
                                                                SZrAstNodeArray *params,
                                                                SZrParameter *args,
                                                                SZrType *returnType,
                                                                SZrAstNodeArray *decorators,
                                                                TZrBool includeKind,
                                                                SZrFileRange location,
                                                                SZrTypeValue *outValue) ;

TZrBool extern_compiler_build_struct_descriptor_value(SZrCompilerState *cs,
                                                             SZrExternBlock *externBlock,
                                                             SZrAstNode *declarationNode,
                                                             SZrTypeValue *outValue) ;

TZrBool extern_compiler_build_enum_descriptor_value(SZrCompilerState *cs,
                                                           SZrAstNode *declarationNode,
                                                           SZrTypeValue *outValue) ;

TZrBool extern_compiler_build_delegate_descriptor_value(SZrCompilerState *cs,
                                                               SZrExternBlock *externBlock,
                                                               SZrAstNode *declarationNode,
                                                               TZrBool includeKind,
                                                               SZrTypeValue *outValue) ;

TZrBool extern_compiler_emit_get_member_to_slot(SZrCompilerState *cs,
                                                       TZrUInt32 destSlot,
                                                       TZrUInt32 objectSlot,
                                                       SZrString *memberName) ;

TZrBool extern_compiler_emit_import_module_to_local(SZrCompilerState *cs,
                                                           SZrString *moduleName,
                                                           TZrUInt32 localSlot,
                                                           SZrFileRange location) ;

TZrBool extern_compiler_emit_module_function_call_to_local(SZrCompilerState *cs,
                                                                  TZrUInt32 moduleSlot,
                                                                  SZrString *functionName,
                                                                  const SZrTypeValue *argumentValues,
                                                                  TZrUInt32 argumentCount,
                                                                  TZrUInt32 localSlot,
                                                                  SZrFileRange location) ;

TZrBool extern_compiler_emit_method_call_to_local(SZrCompilerState *cs,
                                                         TZrUInt32 receiverSlot,
                                                         SZrString *methodName,
                                                         const SZrTypeValue *argumentValues,
                                                         TZrUInt32 argumentCount,
                                                         TZrUInt32 localSlot,
                                                         SZrFileRange location) ;

ZR_PARSER_API void enter_scope(SZrCompilerState *cs) ;

ZR_PARSER_API void exit_scope(SZrCompilerState *cs) ;

TZrBool compiler_has_active_scope_ownership_cleanups(SZrCompilerState *cs) ;

TZrBool compiler_inferred_type_requires_scope_cleanup(
        SZrCompilerState *cs,
        const SZrInferredType *typeInfo);

void compiler_emit_active_scope_ownership_cleanups(SZrCompilerState *cs) ;

TZrBool compiler_has_scope_ownership_cleanups_above_depth(SZrCompilerState *cs,
                                                          TZrSize targetScopeStackDepth) ;

/* The scopes from scopeStackDepth down to targetScopeStackDepth, which stays open. */
TZrBool compiler_has_scope_cleanups_between(SZrCompilerState *cs, TZrSize targetScopeStackDepth,
                                            TZrSize scopeStackDepth);
void compiler_emit_scope_cleanups_between(SZrCompilerState *cs, TZrSize targetScopeStackDepth,
                                          TZrSize scopeStackDepth);
TZrSize current_function_scope_depth(const SZrCompilerState *cs);

void compiler_register_scope_cleanup_slot(SZrCompilerState *cs,
                                          TZrUInt32 slot,
                                          EZrOwnershipBuiltinKind ownershipBuiltinKind,
                                          TZrUInt32 sourceSlot) ;

TZrBool compiler_current_scope_has_cleanup_for_source(SZrCompilerState *cs,
                                                       TZrUInt32 sourceSlot) ;

/* Each round of a loop has its own variables, so the functions that a round creates must not share them with the next
 * round. When the body contains a function, reserve a slot below the variables of a round and begin each round with it.
 * All ways out of the scope then close the captured variables. Without such a function both do nothing. */
TZrUInt32 compiler_reserve_loop_round_slot(SZrCompilerState *cs, SZrAstNode *body);
TZrBool compiler_begin_loop_round(SZrCompilerState *cs, TZrUInt32 roundSlot);

TZrBool compiler_register_scope_close_proxy(SZrCompilerState *cs,
                                             TZrUInt32 proxySlot,
                                             TZrUInt32 sourceSlot) ;

void compiler_register_owner_cleanup_slot(SZrCompilerState *cs,
                                          TZrUInt32 slot,
                                          EZrOwnershipQualifier ownershipQualifier) ;

void compiler_register_typed_owner_cleanup_slot(SZrCompilerState *cs,
                                                 TZrUInt32 slot,
                                                 const SZrType *typeInfo) ;

void compiler_register_inferred_close_cleanup_slot(
        SZrCompilerState *cs,
        TZrUInt32 slot,
        const SZrInferredType *typeInfo) ;

void enter_type_scope(SZrCompilerState *cs) ;

void exit_type_scope(SZrCompilerState *cs) ;

typedef struct SZrCompilerCallableTypeScope {
    SZrTypeEnvironment *parent;
    SZrTypeEnvironment *child;
    TZrSize stackDepth;
} SZrCompilerCallableTypeScope;

TZrBool compiler_callable_type_scope_begin(
        SZrCompilerState *cs, SZrCompilerCallableTypeScope *scope);
TZrBool compiler_callable_type_scope_end(
        SZrCompilerState *cs, SZrCompilerCallableTypeScope *scope);

TZrSize create_label(SZrCompilerState *cs) ;

void resolve_label(SZrCompilerState *cs, TZrSize labelId) ;

void add_pending_jump(SZrCompilerState *cs, TZrSize instructionIndex, TZrSize labelId) ;

void add_pending_absolute_patch(SZrCompilerState *cs, TZrSize instructionIndex, TZrSize labelId) ;

TZrInstruction compiler_create_jump_if_false_for_condition(SZrCompilerState *cs,
                                                           SZrAstNode *conditionExpression,
                                                           TZrUInt32 conditionSlot) ;

void record_external_var_reference(SZrCompilerState *cs, SZrString *name) ;

void collect_identifiers_from_array(SZrCompilerState *cs, SZrAstNodeArray *nodes, SZrArray *identifierNames) ;

void collect_identifiers_from_node(SZrCompilerState *cs, SZrAstNode *node, SZrArray *identifierNames) ;

void compiler_analyze_callable_captures(SZrCompilerState *cs, SZrAstNode *body,
        SZrFunctionLocalVariable *locals, TZrSize localCount, const SZrCompilerArraySnapshot *localIds,
        SZrFunctionClosureVariable *captures, TZrSize captureCount, const SZrCompilerArraySnapshot *captureIds,
        const SZrCompilerCallableTypeScope *types, const SZrCompilerSemanticIrIsolation *ir);
void ZrParser_ExternalVariables_Analyze(SZrCompilerState *cs, SZrAstNode *node, SZrCompilerState *parentCompiler) ;

void compress_instructions(SZrCompilerState *cs) ;

void eliminate_redundant_instructions(SZrCompilerState *cs) ;

void optimize_jumps(SZrCompilerState *cs) ;

ZR_PARSER_API void optimize_instructions(SZrCompilerState *cs) ;

void compiler_compile_async_body(SZrCompilerState *cs, SZrAstNode *body);
void compile_function_declaration(SZrCompilerState *cs, SZrAstNode *node) ;

SZrString *get_type_name_from_inferred_type(SZrCompilerState *cs, const SZrInferredType *inferredType) ;

SZrString *extract_generic_argument_name_string(SZrCompilerState *cs, SZrAstNode *node) ;

SZrString *extract_type_name_string(SZrCompilerState *cs, SZrType *type) ;

void compiler_collect_generic_parameter_info(SZrCompilerState *cs,
                                             SZrArray *genericParameters,
                                             SZrGenericDeclaration *genericDeclaration) ;
TZrBool compiler_member_body_returns_value(const SZrAstNode *node);
void compiler_collect_member_parameter_types(SZrCompilerState *cs, SZrArray *parameterTypes, SZrAstNodeArray *params,
                                             SZrAstNode *functionNode);
SZrParameter *compiler_member_rest_parameter(const SZrAstNode *declaration);
SZrArray compiler_member_rest_parameter_types(const SZrTypeMemberInfo *memberInfo);
void compiler_collect_member_rest_parameter(SZrCompilerState *cs, SZrTypeMemberInfo *memberInfo,
                                            SZrAstNode *declaration);
void compiler_struct_collect_parameter_metadata(SZrCompilerState *cs, SZrTypeMemberInfo *memberInfo,
                                                SZrAstNodeArray *params);
void compiler_collect_parameter_passing_modes(SZrState *state,
                                              SZrArray *parameterPassingModes,
                                              SZrAstNodeArray *params) ;
TZrBool compiler_parameter_is_readonly(const SZrParameter *parameter);
void compiler_register_readonly_parameter_name(SZrCompilerState *cs,
                                               const SZrParameter *parameter,
                                               SZrString *parameterName);
TZrBool compiler_expression_is_assignable_storage_location(const SZrAstNode *node);
TZrBool compiler_validate_call_argument_passing_contract(
        SZrCompilerState *cs,
        const SZrArray *parameterPassingModes,
        const SZrAstNodeArray *parameterList,
        const SZrArray *parameterNames,
        const SZrFunctionCall *call);
ZR_PARSER_API TZrBool compiler_validate_out_parameter_definite_assignment(
        SZrCompilerState *cs,
        SZrAstNodeArray *params,
        SZrAstNode *body,
        SZrFileRange fallbackLocation);
TZrBool compiler_validate_interface_variance_rules(SZrCompilerState *cs,
                                                   SZrAstNode *interfaceNode);

TZrUInt32 calculate_type_size(SZrCompilerState *cs, SZrType *type) ;

TZrUInt32 align_offset(TZrUInt32 offset, TZrUInt32 align) ;

TZrUInt32 get_type_alignment(SZrCompilerState *cs, SZrType *type) ;

void compiler_struct_field_select_reference_storage(SZrCompilerState *cs, SZrTypeMemberInfo *field);

TZrUInt32 compiler_struct_field_alignment(SZrCompilerState *cs, const SZrTypeMemberInfo *field);

void compile_struct_declaration(SZrCompilerState *cs, SZrAstNode *node) ;
/* The two halves of compile_struct_declaration. Types that use each other all get their signatures first. */
void compile_struct_signature(SZrCompilerState *cs, SZrAstNode *node);
void compile_struct_bodies(SZrCompilerState *cs, SZrAstNode *node);
/* Places the fields of a struct whose layout is not known yet. */
void compiler_finalize_current_struct_inline_layout(SZrCompilerState *cs, SZrTypePrototypeInfo *prototypeInfo);


void extern_compiler_register_struct_prototype(SZrCompilerState *cs, SZrAstNode *declarationNode) ;

void extern_compiler_register_enum_prototype(SZrCompilerState *cs, SZrAstNode *declarationNode) ;

void compile_enum_declaration(SZrCompilerState *cs, SZrAstNode *node) ;

void compile_union_declaration(SZrCompilerState *cs, SZrAstNode *node) ;

void compiler_register_extern_block_bindings(SZrCompilerState *cs, SZrExternBlock *externBlock) ;

void ZrParser_Compiler_PredeclareExternBindings(SZrCompilerState *cs, SZrAstNodeArray *statements) ;

void compile_extern_block_declaration(SZrCompilerState *cs, SZrAstNode *node) ;

void ZrParser_Compiler_CompileExternBlock(SZrCompilerState *cs, SZrAstNode *node) ;

void compile_meta_function(SZrCompilerState *cs, SZrAstNode *node, EZrMetaType metaType) ;

SZrFunction *compile_class_member_function(SZrCompilerState *cs, SZrAstNode *node,
                                                  SZrString *superTypeName,
                                                  TZrBool injectThis, TZrUInt32 *outParameterCount,
                                                  SZrString **outInferredReturnTypeName) ;
SZrFunction *compile_property_accessor_function(
        SZrCompilerState *cs,
        SZrAstNode *propertyNode,
        SZrAstNode *accessorNode,
        SZrString *superTypeName,
        TZrBool injectThis,
        EZrCanonicalReceiverEffect receiverEffect,
        TZrUInt32 *outParameterCount);

void compile_class_declaration(SZrCompilerState *cs, SZrAstNode *node) ;
void compile_class_signature(SZrCompilerState *cs, SZrAstNode *node);
void compile_class_bodies(SZrCompilerState *cs, SZrAstNode *node);
void compiler_class_lint_process_local_shared_cycles(SZrCompilerState *cs,
                                                     SZrTypePrototypeInfo *info);

void compile_interface_declaration(SZrCompilerState *cs, SZrAstNode *node) ;
void compiler_finalize_interface_decorators(
        SZrCompilerState *cs,
        SZrAstNode *node);
TZrBool compiler_type_member_capture_structured_return_type(
        SZrCompilerState *cs,
        SZrTypeMemberInfo *memberInfo,
        SZrType *returnType);
TZrBool compiler_type_member_register_function_symbol(
        SZrCompilerState *cs,
        SZrTypeMemberInfo *memberInfo);
TZrBool compiler_type_member_register_field_symbol(
        SZrCompilerState *cs,
        SZrTypeMemberInfo *memberInfo);

TZrBool serialize_prototype_info_to_binary(SZrCompilerState *cs, SZrTypePrototypeInfo *info, 
                                                 TZrByte **outData, TZrSize *outSize) ;

TZrBool compiler_build_typed_local_bindings(SZrCompilerState *cs,
                                            SZrFunctionTypedLocalBinding **outBindings,
                                            TZrUInt32 *outCount);
/** @brief The ZR_FUNCTION_TYPED_LOCAL_ROLE_PARAMETER_PASSING_* flag for the way a parameter is declared. */
TZrUInt32 compiler_parameter_passing_role(EZrParameterSourcePassingForm form);

void compiler_typed_type_ref_from_inferred(SZrFunctionTypedTypeRef *dest,
                                           const SZrInferredType *src);
TZrBool compiler_build_typed_closure_bindings(SZrCompilerState *cs,
                                              SZrFunctionTypedClosureBinding **outBindings,
                                              TZrUInt32 *outCount);
TZrBool compiler_build_function_frame_layout_metadata(SZrCompilerState *cs, SZrFunction *function);
void compiler_advance_stack_to_struct_slot(SZrCompilerState *cs);
void compiler_advance_stack_past_struct_slot(SZrCompilerState *cs, TZrUInt32 slot);
/* Whether the type is a struct or union that can also be null. Such a value is an object. */
TZrBool compiler_type_is_nullable_struct(SZrCompilerState *cs, const SZrInferredType *type);
TZrBool compiler_stack_slot_has_direct_inline_frame_storage(SZrCompilerState *cs, TZrUInt32 stackSlot);
TZrBool compiler_register_stack_slot_type_hint(SZrCompilerState *cs,
                                               TZrUInt32 stackSlot,
                                               const SZrInferredType *type);
void compiler_forget_stack_slot_struct_type_hint(SZrCompilerState *cs, TZrUInt32 stackSlot);
TZrBool compiler_stack_slot_needs_struct_storage(SZrCompilerState *cs, TZrUInt32 stackSlot, SZrString *structName);
TZrBool compiler_stack_slot_is_receiver_view(SZrCompilerState *cs, TZrUInt32 stackSlot);
/* Whether the slot belongs to a variable or a field of one. Another expression can use the slot of a temporary for a
 * different type, so nothing can refer to the storage of a temporary later. */
TZrBool compiler_stack_slot_keeps_struct_storage(SZrCompilerState *cs, TZrUInt32 stackSlot);
TZrBool compiler_register_stack_slot_inline_receiver_argument_alias(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot,
        TZrUInt32 receiverStackSlot);
TZrBool compiler_register_stack_slot_readonly_aggregate_argument(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot);
TZrBool compiler_register_isolated_call_window_slot(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot,
        TZrUInt32 callableSlot,
        TZrUInt32 argumentCount);
TZrBool compiler_register_stack_slot_field_alias(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot,
        TZrUInt32 parentStackSlot,
        TZrUInt32 memberEntryIndex);
TZrBool compiler_register_stack_slot_array_element_alias(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot,
        TZrUInt32 arrayStackSlot);
TZrBool compiler_find_inline_type_layout_for_inferred(
        SZrCompilerState *cs,
        const SZrInferredType *type,
        TZrUInt32 *outLayoutId,
        TZrUInt32 *outSize,
        TZrUInt32 *outAlign);
void compiler_clear_stack_slot_type_hints_from(SZrCompilerState *cs, TZrSize startIndex);
TZrSize compiler_enter_stack_slot_type_hint_scope(SZrCompilerState *cs);
void compiler_restore_stack_slot_type_hint_scope(SZrCompilerState *cs, TZrSize previousScopeStart);
TZrBool compiler_build_function_parameter_metadata(SZrCompilerState *cs,
                                                   SZrAstNodeArray *params,
                                                   TZrBool includeDefaultValues,
                                                   SZrFunctionMetadataParameter **outParameters,
                                                   TZrUInt32 *outParameterCount);
void compiler_free_function_parameter_metadata(
        SZrState *state,
        SZrFunctionMetadataParameter *parameters,
        TZrUInt32 parameterCount);
TZrBool compiler_build_callable_return_type_metadata(SZrCompilerState *cs,
                                                     SZrType *declaredReturnType,
                                                     SZrAstNode *bodyNode,
                                                     SZrFunctionTypedTypeRef *outType,
                                                     TZrBool *outHasType);
TZrBool compiler_build_callable_return_type_metadata_with_inferred(
        SZrCompilerState *cs,
        SZrType *declaredReturnType,
        SZrAstNode *bodyNode,
        SZrFunctionTypedTypeRef *outType,
        TZrBool *outHasType,
        SZrInferredType *outInferredType);

TZrBool compiler_build_script_typed_metadata(SZrCompilerState *cs);
TZrBool ZrParser_Compiler_PublishSemanticQueryDiagnostics(SZrCompilerState *cs);
ZR_PARSER_API TZrBool compiler_build_function_metadata_tokens(SZrCompilerState *cs, SZrFunction *function);
TZrBool compiler_scheduler_artifact_record_resolved_call(
        SZrCompilerState *cs,
        const SZrInferredType *receiverType,
        const SZrTypeMemberInfo *memberInfo,
        const SZrResolvedCallSignature *resolvedSignature);

ZR_PARSER_API TZrBool compiler_build_function_semir_metadata(SZrState *state, SZrFunction *function);
ZR_PARSER_API TZrBool compiler_build_function_semir_metadata_shallow(SZrState *state, SZrFunction *function);

ZR_PARSER_API TZrBool compiler_quicken_execbc_function(SZrState *state, SZrFunction *function);
ZR_PARSER_API TZrBool compiler_quicken_execbc_function_shallow(SZrState *state, SZrFunction *function);

ZR_PARSER_API void compile_script(SZrCompilerState *cs, SZrAstNode *node);

TZrBool compiler_validate_task_effects(SZrCompilerState *cs, SZrAstNode *node);
ZR_PARSER_API TZrBool compiler_validate_reference_escapes(
        SZrCompilerState *cs,
        SZrAstNode *node);
ZR_PARSER_API TZrBool compiler_validate_ref_struct_rules(
        SZrCompilerState *cs,
        SZrAstNode *node);

typedef struct SZrRefStructTypeSet {
    SZrArray refLikeTypeNames; /* SZrString * */
    SZrArray interfaceTypeNames; /* SZrString * */
    SZrSemanticContext *semanticContext;
} SZrRefStructTypeSet;

TZrBool compiler_ref_struct_type_set_init(
        SZrRefStructTypeSet *typeSet,
        SZrState *state,
        SZrSemanticContext *semanticContext,
        SZrAstNode *root);
void compiler_ref_struct_type_set_free(
        SZrRefStructTypeSet *typeSet,
        SZrState *state);
TZrBool compiler_ref_struct_type_is_ref_like(
        const SZrRefStructTypeSet *typeSet,
        const SZrType *type);
TZrBool compiler_ref_struct_type_is_boxing_target(
        const SZrRefStructTypeSet *typeSet,
        const SZrType *type);

SZrFunction *ZrParser_Compiler_Compile(SZrState *state, SZrAstNode *ast) ;

void ZrParser_ToGlobalState_Register(struct SZrState *state) ;

ZR_PARSER_API TZrUInt32 ZrParser_Compiler_EmitImportModuleExpression(SZrCompilerState *cs,
                                                                     SZrString *moduleName,
                                                                     SZrFileRange location);
ZR_PARSER_API TZrUInt32 ZrParser_Compiler_EmitImportGuardModuleExpression(SZrCompilerState *cs,
                                                                          SZrString *moduleName,
                                                                          SZrFileRange location);
ZR_PARSER_API TZrUInt32 ZrParser_Compiler_EmitTypeQueryExpression(SZrCompilerState *cs,
                                                                  SZrAstNode *operand,
                                                                  SZrFileRange location);

TZrUInt32 compile_scalar_argument_into_slot(SZrCompilerState *cs, SZrAstNode *node, TZrUInt32 targetSlot);
/** The function or method whose type parameters are visible, which is the containing one inside a lambda. */
SZrAstNode *compiler_generic_function_node(const SZrCompilerState *cs);
void compiler_typing_error(SZrCompilerState *cs, const SZrAstNode *node, const TZrChar *code,
                           const TZrChar *message, const TZrChar *help);
TZrBool compiler_check_strict_parameters(SZrCompilerState *cs, SZrAstNode *root);

#endif // ZR_VM_PARSER_COMPILER_INTERNAL_H
