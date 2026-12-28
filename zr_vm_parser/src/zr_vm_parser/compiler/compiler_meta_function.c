//
// Created by Auto on 2025/01/XX.
//

#include "compiler_internal.h"
#include "compiler_child_function_relocation.h"

void compile_meta_function(SZrCompilerState *cs, SZrAstNode *node, EZrMetaType metaType) {
    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    
    SZrStructMetaFunction *metaFunc = ZR_NULL;
    SZrClassMetaFunction *classMetaFunc = ZR_NULL;
    SZrType *declaredReturnType = ZR_NULL;
    
    if (node->type == ZR_AST_STRUCT_META_FUNCTION) {
        metaFunc = &node->data.structMetaFunction;
        declaredReturnType = metaFunc->returnType;
    } else if (node->type == ZR_AST_CLASS_META_FUNCTION) {
        classMetaFunc = &node->data.classMetaFunction;
        declaredReturnType = classMetaFunc->returnType;
    } else {
        ZrParser_Compiler_Error(cs, "Expected meta function node", node->location);
        return;
    }
    
    // 保存当前编译器状态
    SZrFunction *oldFunction = cs->currentFunction;
    TZrSize oldInstructionCount = cs->instructionCount;
    TZrSize oldStackSlotCount = cs->stackSlotCount;
    TZrSize oldMaxStackSlotCount = cs->maxStackSlotCount;
    TZrUInt32 oldLastExpressionSlot = cs->lastExpressionSlot;
    TZrSize oldLocalVarCount = cs->localVarCount;
    TZrSize oldConstantCount = cs->constantCount;
    TZrSize oldClosureVarCount = cs->closureVarCount;
    TZrSize oldChildFunctionLength = cs->childFunctions.length;
    TZrSize oldChildFunctionNameMapLength = cs->childFunctionNameMap.length;
    SZrCompilerArraySnapshot savedParentLocalBindingIdentities = {0};
    SZrCompilerArraySnapshot savedParentClosureBindingIdentities = {0};
    SZrCompilerArraySnapshot savedParentChildFunctionBindingIdentities = {0};
    TZrUInt32 oldCachedNullConstantIndex = cs->cachedNullConstantIndex;
    TZrBool oldHasCachedNullConstantIndex = cs->hasCachedNullConstantIndex;
    TZrBool oldIsInConstructor = cs->isInConstructor;
    EZrCompilerInitializationPhase oldInitializationPhase =
            cs->initializationPhase;
    TZrSize oldStackSlotTypeHintScopeStart = compiler_enter_stack_slot_type_hint_scope(cs);

    if (!compiler_capture_array_snapshot(
                cs, &cs->localBindingIdentities, &savedParentLocalBindingIdentities) ||
        !compiler_capture_array_snapshot(
                cs, &cs->closureBindingIdentities, &savedParentClosureBindingIdentities) ||
        !compiler_capture_array_snapshot(
                cs,
                &cs->childFunctionBindingIdentities,
                &savedParentChildFunctionBindingIdentities)) {
        compiler_release_array_snapshot(cs, &savedParentLocalBindingIdentities);
        compiler_release_array_snapshot(cs, &savedParentClosureBindingIdentities);
        compiler_release_array_snapshot(cs, &savedParentChildFunctionBindingIdentities);
        ZrParser_Compiler_Error(cs, "Failed to backup parent binding identities for meta function", node->location);
        compiler_restore_stack_slot_type_hint_scope(cs, oldStackSlotTypeHintScopeStart);
        return;
    }
    
    // 设置 isInConstructor 标志（如果是构造函数）
    cs->isInConstructor = (metaType == ZR_META_CONSTRUCTOR) ? ZR_TRUE : ZR_FALSE;
    cs->initializationPhase = metaType == ZR_META_CONSTRUCTOR
                                      ? ZR_COMPILER_INITIALIZATION_CONSTRUCTOR
                                      : ZR_COMPILER_INITIALIZATION_NONE;
    cs->currentFunctionNode = node;
    
    // 清空 const 变量跟踪（为新函数）
    cs->constLocalVars.length = 0;
    cs->constParameters.length = 0;
    
    // 创建新的函数对象
    cs->currentFunction = compiler_new_function(cs);
    if (cs->currentFunction == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Failed to create meta function object", node->location);
        cs->isInConstructor = oldIsInConstructor;
        cs->initializationPhase = oldInitializationPhase;
        compiler_restore_stack_slot_type_hint_scope(cs, oldStackSlotTypeHintScopeStart);
        compiler_release_array_snapshot(cs, &savedParentLocalBindingIdentities);
        compiler_release_array_snapshot(cs, &savedParentClosureBindingIdentities);
        compiler_release_array_snapshot(cs, &savedParentChildFunctionBindingIdentities);
        return;
    }
    
    // 重置编译器状态（为新函数）
    cs->instructionCount = 0;
    cs->stackSlotCount = 0;
    cs->maxStackSlotCount = 0;
    cs->lastExpressionSlot = ZR_PARSER_SLOT_NONE;
    cs->localVarCount = 0;
    cs->constantCount = 0;
    cs->closureVarCount = 0;
    
    // 清空数组（但保留已分配的内存）
    cs->instructions.length = 0;
    cs->localVars.length = 0;
    cs->localBindingIdentities.length = 0;
    cs->constants.length = 0;
    cs->closureVars.length = 0;
    cs->closureBindingIdentities.length = 0;
    cs->childFunctions.length = 0;
    cs->childFunctionNameMap.length = 0;
    cs->childFunctionBindingIdentities.length = 0;
    cs->cachedNullConstantIndex = 0;
    cs->hasCachedNullConstantIndex = ZR_FALSE;
    
    // 进入函数作用域
    enter_scope(cs);
    
    // 编译参数列表
    TZrUInt32 parameterCount = 0;
    SZrAstNodeArray *params = ZR_NULL;
    if (metaFunc != ZR_NULL) {
        params = metaFunc->params;
    } else if (classMetaFunc != ZR_NULL) {
        params = classMetaFunc->params;
    }
    
    if (params != ZR_NULL) {
        for (TZrSize i = 0; i < params->count; i++) {
            SZrAstNode *paramNode = params->nodes[i];
            if (paramNode != ZR_NULL && paramNode->type == ZR_AST_PARAMETER) {
                SZrParameter *param = &paramNode->data.parameter;
                if (param->name != ZR_NULL) {
                    SZrString *paramName = param->name->name;
                    if (paramName != ZR_NULL) {
                        // 分配参数槽位
                        TZrUInt32 parameterSlot = allocate_local_var_with_context(
                                cs, paramName, param->name->syntaxContext);
                        parameterCount++;
                        compiler_register_typed_owner_cleanup_slot(
                                cs, parameterSlot, param->typeInfo);
                        
                        compiler_register_readonly_parameter_name(cs, param, paramName);
                        
                        // 注册参数类型到类型环境
                        if (cs->typeEnv != ZR_NULL) {
                            SZrInferredType paramType;
                            if (param->typeInfo != ZR_NULL) {
                                if (ZrParser_AstTypeToInferredType_Convert(cs, param->typeInfo, &paramType)) {
                                    ZrParser_TypeEnvironment_RegisterVariableEx(
                                            cs->state,
                                            cs->typeEnv,
                                            paramName,
                                            &paramType,
                                            paramNode,
                                            paramNode->location);
                                    ZrParser_InferredType_Free(cs->state, &paramType);
                                }
                            } else {
                                ZrParser_InferredType_Init(cs->state, &paramType, ZR_VALUE_TYPE_OBJECT);
                                ZrParser_TypeEnvironment_RegisterVariableEx(
                                        cs->state,
                                        cs->typeEnv,
                                        paramName,
                                        &paramType,
                                        paramNode,
                                        paramNode->location);
                                ZrParser_InferredType_Free(cs->state, &paramType);
                            }
                        }
                    }
                }
            }
        }
    }
    
    // 编译函数体
    SZrAstNode *body = ZR_NULL;
    if (metaFunc != ZR_NULL) {
        body = metaFunc->body;
    } else if (classMetaFunc != ZR_NULL) {
        body = classMetaFunc->body;
    }
    
    compiler_share_captured_parameters(cs, params);
    if (body != ZR_NULL) {
        ZrParser_Statement_Compile(cs, body);
        if (!cs->hasError) {
            compiler_validate_out_parameter_definite_assignment(cs, params, body, node->location);
        }
    }
    
    // 如果没有显式返回，添加隐式返回
    if (!cs->hasError) {
        if (cs->instructions.length == 0) {
            compiler_emit_active_scope_ownership_cleanups(cs);
            TZrUInt32 resultSlot = allocate_stack_slot(cs);
            SZrTypeValue nullValue;
            ZrCore_Value_ResetAsNull(&nullValue);
            TZrUInt32 constantIndex = add_constant(cs, &nullValue);
            TZrInstruction inst = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT), (TZrUInt16) resultSlot,
                                                       (TZrInt32) constantIndex);
            emit_instruction(cs, inst);
            TZrInstruction returnInst =
                    create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1, (TZrUInt16) resultSlot, 0);
            emit_instruction(cs, returnInst);
        } else {
            if (cs->instructions.length > 0) {
                TZrInstruction *lastInst =
                        (TZrInstruction *) ZrCore_Array_Get(&cs->instructions, cs->instructions.length - 1);
                if (lastInst != ZR_NULL) {
                    EZrInstructionCode lastOpcode = (EZrInstructionCode) lastInst->instruction.operationCode;
                    if (lastOpcode != ZR_INSTRUCTION_ENUM(FUNCTION_RETURN)) {
                        compiler_emit_active_scope_ownership_cleanups(cs);
                        TZrUInt32 resultSlot = allocate_stack_slot(cs);
                        SZrTypeValue nullValue;
                        ZrCore_Value_ResetAsNull(&nullValue);
                        TZrUInt32 constantIndex = add_constant(cs, &nullValue);
                        TZrInstruction inst = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT),
                                                                   (TZrUInt16) resultSlot, (TZrInt32) constantIndex);
                        emit_instruction(cs, inst);
                        TZrInstruction returnInst =
                                create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1, (TZrUInt16) resultSlot, 0);
                        emit_instruction(cs, returnInst);
                    }
                }
            }
        }
    }
    
    // 退出函数作用域
    exit_scope(cs);
    if (!cs->hasError) {
        if (!compiler_build_callable_return_type_metadata(cs,
                                                          declaredReturnType,
                                                          body,
                                                          &cs->currentFunction->callableReturnType,
                                                          &cs->currentFunction->hasCallableReturnType)) {
            ZrParser_Compiler_Error(cs, "Failed to build callable return metadata for meta function", node->location);
        }
    }
    if (!cs->hasError) {
        TZrUInt32 typedLocalBindingCount = 0;
        if (!compiler_build_typed_local_bindings(cs, &cs->currentFunction->typedLocalBindings, &typedLocalBindingCount)) {
            ZrParser_Compiler_Error(cs, "Failed to build typed local metadata for meta function", node->location);
        } else {
            cs->currentFunction->typedLocalBindingLength = typedLocalBindingCount;
        }
    }
    if (!cs->hasError) {
        TZrUInt32 typedClosureBindingCount = 0;
        if (!compiler_build_typed_closure_bindings(cs,
                                                   &cs->currentFunction->typedClosureBindings,
                                                   &typedClosureBindingCount)) {
            ZrParser_Compiler_Error(cs, "Failed to build typed closure metadata for meta function", node->location);
        } else {
            cs->currentFunction->typedClosureBindingLength = typedClosureBindingCount;
        }
    }
    
    // 检查是否有编译错误
    if (cs->hasError) {
        // 如果有错误，释放函数对象并恢复状态
        if (cs->currentFunction != ZR_NULL) {
            ZrCore_Function_Free(cs->state, cs->currentFunction);
            cs->currentFunction = ZR_NULL;
        }
        cs->currentFunction = oldFunction;
        cs->instructionCount = oldInstructionCount;
        cs->stackSlotCount = oldStackSlotCount;
        cs->maxStackSlotCount = oldMaxStackSlotCount;
        cs->lastExpressionSlot = oldLastExpressionSlot;
        cs->localVarCount = oldLocalVarCount;
        cs->constantCount = oldConstantCount;
        cs->closureVarCount = oldClosureVarCount;
        cs->cachedNullConstantIndex = oldCachedNullConstantIndex;
        cs->hasCachedNullConstantIndex = oldHasCachedNullConstantIndex;
        cs->isInConstructor = oldIsInConstructor;
        cs->initializationPhase = oldInitializationPhase;
        cs->currentFunctionNode = ZR_NULL;
        cs->constLocalVars.length = 0;
        cs->constParameters.length = 0;
        cs->instructions.length = 0;
        cs->localVars.length = 0;
        compiler_release_array_snapshot(cs, &savedParentLocalBindingIdentities);
        cs->localBindingIdentities.length = 0;
        cs->constants.length = 0;
        cs->closureVars.length = 0;
        compiler_release_array_snapshot(cs, &savedParentClosureBindingIdentities);
        cs->closureBindingIdentities.length = 0;
        cs->childFunctions.length = oldChildFunctionLength;
        cs->childFunctionNameMap.length = oldChildFunctionNameMapLength;
        compiler_restore_array_snapshot(cs,
                                        &cs->childFunctionBindingIdentities,
                                        &savedParentChildFunctionBindingIdentities);
        compiler_restore_stack_slot_type_hint_scope(cs, oldStackSlotTypeHintScopeStart);
        return;
    }
    
    // 清空 const 变量跟踪
    cs->constLocalVars.length = 0;
    cs->constParameters.length = 0;
    cs->currentFunctionNode = ZR_NULL;
    
    // 将编译结果复制到函数对象（类似 compile_function_declaration）
    SZrFunction *newFunc = cs->currentFunction;
    SZrGlobalState *global = cs->state->global;
    
    // 复制指令列表
    if (cs->instructions.length > 0) {
        TZrSize instSize = cs->instructions.length * sizeof(TZrInstruction);
        newFunc->instructionsList =
                (TZrInstruction *) ZrCore_Memory_RawMallocWithType(global, instSize, ZR_MEMORY_NATIVE_TYPE_FUNCTION);
        if (newFunc->instructionsList != ZR_NULL) {
            memcpy(newFunc->instructionsList, cs->instructions.head, instSize);
            newFunc->instructionsLength = (TZrUInt32) cs->instructions.length;
        }
    }
    
    // 复制常量列表
    if (cs->constants.length > 0) {
        TZrSize constSize = cs->constants.length * sizeof(SZrTypeValue);
        newFunc->constantValueList =
                (SZrTypeValue *) ZrCore_Memory_RawMallocWithType(global, constSize, ZR_MEMORY_NATIVE_TYPE_FUNCTION);
        if (newFunc->constantValueList != ZR_NULL) {
            memcpy(newFunc->constantValueList, cs->constants.head, constSize);
            newFunc->constantValueLength = (TZrUInt32) cs->constants.length;
        }
    }
    
    // 复制局部变量列表
    if (cs->localVars.length > 0) {
        TZrSize localVarSize = cs->localVars.length * sizeof(SZrFunctionLocalVariable);
        newFunc->localVariableList = (SZrFunctionLocalVariable *) ZrCore_Memory_RawMallocWithType(
                global, localVarSize, ZR_MEMORY_NATIVE_TYPE_FUNCTION);
        if (newFunc->localVariableList != ZR_NULL) {
            memcpy(newFunc->localVariableList, cs->localVars.head, localVarSize);
            newFunc->localVariableLength = (TZrUInt32) cs->localVars.length;
        }
    }

    if (cs->childFunctions.length > 0) {
        TZrSize childFuncSize = cs->childFunctions.length * sizeof(SZrFunction);
        newFunc->childFunctionList =
                (struct SZrFunction *) ZrCore_Memory_RawMallocWithType(global, childFuncSize, ZR_MEMORY_NATIVE_TYPE_FUNCTION);
        if (newFunc->childFunctionList != ZR_NULL) {
            SZrFunction **srcArray = (SZrFunction **) cs->childFunctions.head;
            for (TZrSize i = 0; i < cs->childFunctions.length; i++) {
                if (srcArray[i] != ZR_NULL) {
                    ZrCore_Function_CopyToInline(&newFunc->childFunctionList[i], srcArray[i]);
                }
            }
            newFunc->childFunctionLength = (TZrUInt32) cs->childFunctions.length;
            compiler_relocate_copied_child_constants(newFunc, srcArray);
            compiler_rebind_moved_child_constants(cs->state, newFunc, srcArray);
            for (TZrSize i = 0; i < cs->childFunctions.length; i++) {
                if (srcArray[i] != ZR_NULL) {
                    ZrCore_Function_DetachOwnedBuffers(srcArray[i]);
                }
            }
        }
    }
    
    // 设置函数元数据
    newFunc->stackSize = (TZrUInt32) cs->maxStackSlotCount;
    newFunc->parameterCount = (TZrUInt16) parameterCount;
    newFunc->hasVariableArguments = ZR_FALSE;
    newFunc->lineInSourceStart = (node->location.start.line > 0) ? (TZrUInt32) node->location.start.line : 0;
    newFunc->lineInSourceEnd = (node->location.end.line > 0) ? (TZrUInt32) node->location.end.line : 0;
    if (!compiler_build_function_frame_layout_metadata(cs, newFunc)) {
        ZrParser_Compiler_Error(cs, "Failed to build meta function frame layout metadata", node->location);
    }
    
    // 将新函数添加到子函数列表
    // 注意：对于元函数，即使 oldFunction 为 ZR_NULL（在类型声明编译时），
    // 也应该将函数添加到当前函数的 childFunctions 中（如果存在）
    // 但如果没有父函数，元函数可能无法正确管理，这里暂时不添加到列表
    // TODO: 需要更完善的元函数管理机制
    if (oldFunction != ZR_NULL) {
        ZrCore_Array_Push(cs->state, &cs->childFunctions, &newFunc);
    } else {
        // 如果没有父函数，元函数暂时不添加到列表
        // 注意：这可能导致元函数无法被正确访问，需要后续完善
        // 但是，如果没有父函数，我们需要释放这个函数对象，避免内存泄漏
        // 因为元函数在类型声明编译时不应该被保留（它们会在运行时通过类型原型创建）
        if (newFunc != ZR_NULL) {
            ZrCore_Function_Free(cs->state, newFunc);
            newFunc = ZR_NULL;
        }
    }
    
    // 恢复编译器状态
    cs->currentFunction = oldFunction;
    cs->instructionCount = oldInstructionCount;
    cs->stackSlotCount = oldStackSlotCount;
    cs->maxStackSlotCount = oldMaxStackSlotCount;
    cs->lastExpressionSlot = oldLastExpressionSlot;
    cs->localVarCount = oldLocalVarCount;
    cs->constantCount = oldConstantCount;
    cs->closureVarCount = oldClosureVarCount;
    cs->cachedNullConstantIndex = oldCachedNullConstantIndex;
    cs->hasCachedNullConstantIndex = oldHasCachedNullConstantIndex;
    cs->childFunctions.length = oldChildFunctionLength;
    cs->childFunctionNameMap.length = oldChildFunctionNameMapLength;
    compiler_restore_array_snapshot(cs,
                                    &cs->childFunctionBindingIdentities,
                                    &savedParentChildFunctionBindingIdentities);
    cs->isInConstructor = oldIsInConstructor;
    cs->initializationPhase = oldInitializationPhase;
    
    // 清空数组（但保留已分配的内存）
    cs->instructions.length = 0;
    cs->localVars.length = 0;
    compiler_release_array_snapshot(cs, &savedParentLocalBindingIdentities);
    cs->localBindingIdentities.length = 0;
    cs->constants.length = 0;
    cs->closureVars.length = 0;
    compiler_release_array_snapshot(cs, &savedParentClosureBindingIdentities);
    cs->closureBindingIdentities.length = 0;
    compiler_restore_stack_slot_type_hint_scope(cs, oldStackSlotTypeHintScopeStart);
}

