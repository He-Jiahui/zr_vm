/* Variables that nested functions share by reference.
 *
 * A struct or union variable normally lives in the frame. A closure can only hold plain values, so a variable that a nested
 * function uses is moved to an array of one element. The declaring function and the closures each keep a reference to
 * that element, and use it as they use a `ref` parameter.
 *
 * Other variables are captured by their slot. They are only moved when a nested function passes them on with `ref` or
 * `out`, because a reference cannot point to a captured slot.
 *
 * Any variable is moved when it is passed by reference to a function that returns a function. The returned function can
 * keep the reference, and the frame of the variable can end before it is called. */
#include "compiler_internal.h"
#include "expression/compile_expression_internal.h"
#include "zr_vm_parser/parser.h"

static SZrCompilerBindingIdentity *shared_variable_identity(const SZrCompilerState *cs, TZrUInt32 stackSlot) {
    for (TZrSize index = cs->localVars.length; index > 0u; index--) {
        const SZrFunctionLocalVariable *local =
                (const SZrFunctionLocalVariable *)ZrCore_Array_Get((SZrArray *)&cs->localVars, index - 1u);

        if (local->stackSlot == stackSlot && index <= cs->localBindingIdentities.length) {
            return (SZrCompilerBindingIdentity *)ZrCore_Array_Get(
                    (SZrArray *)&cs->localBindingIdentities, index - 1u);
        }
    }
    return ZR_NULL;
}

TZrBool compiler_local_slot_is_shared(const SZrCompilerState *cs, TZrUInt32 stackSlot) {
    const SZrCompilerBindingIdentity *identity = shared_variable_identity(cs, stackSlot);

    return (TZrBool)(identity != ZR_NULL && identity->isSharedReference);
}

/* Reserves a slot for the reference and lets the name stand for it. */
static TZrUInt32 shared_variable_declare_reference(SZrCompilerState *cs, SZrString *name, SZrSyntaxContext syntaxContext) {
    TZrUInt32 slot;

    compiler_advance_stack_to_fresh_slot(cs);
    slot = allocate_local_var_with_context(cs, name, syntaxContext);
    if (slot != ZR_PARSER_SLOT_NONE) {
        shared_variable_identity(cs, slot)->isSharedReference = ZR_TRUE;
    }
    return slot;
}

/* Most functions have no such calls, so do not search them again for each variable. */
static void find_reference_uses(SZrCompilerState *cs, SZrAstNode *root) {
    if (cs->sharedReferenceRoot != root) {
        cs->sharedReferenceRoot = root;
        cs->nestedFunctionPassesReference = ZrParser_Ast_NestedFunctionPassesReference(root, ZR_NULL);
        cs->returnedFunctionKeepsReference =
                ZrParser_Ast_ReturnedFunctionCanKeepReference(root, cs->scriptAst, ZR_NULL);
    }
}

static TZrBool returned_function_keeps_reference(SZrCompilerState *cs, SZrAstNode *root, SZrString *name) {
    find_reference_uses(cs, root);
    return (TZrBool)(cs->returnedFunctionKeepsReference &&
                     ZrParser_Ast_ReturnedFunctionCanKeepReference(root, cs->scriptAst, name));
}

static TZrBool nested_function_passes_reference(SZrCompilerState *cs, SZrAstNode *root, SZrString *name) {
    find_reference_uses(cs, root);
    return (TZrBool)(cs->nestedFunctionPassesReference && ZrParser_Ast_NestedFunctionPassesReference(root, name));
}

TZrBool compiler_union_owns_payload(SZrCompilerState *cs, SZrString *typeName) {
    const SZrTypePrototypeInfo *prototype = typeName != ZR_NULL ? find_compiler_type_prototype(cs, typeName) : ZR_NULL;

    if (prototype == ZR_NULL || prototype->type != ZR_OBJECT_PROTOTYPE_TYPE_UNION) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0u; index < prototype->members.length; index++) {
        const SZrTypeMemberInfo *variant =
                (const SZrTypeMemberInfo *)ZrCore_Array_Get((SZrArray *)&prototype->members, index);

        for (TZrSize payload = 0u; payload < variant->parameterTypes.length; payload++) {
            const SZrInferredType *type =
                    (const SZrInferredType *)ZrCore_Array_Get((SZrArray *)&variant->parameterTypes, payload);

            if (type->ownershipQualifier != ZR_OWNERSHIP_QUALIFIER_NONE) {
                return ZR_TRUE;
            }
        }
    }
    return ZR_FALSE;
}

static TZrBool captured_variable_is_shared(SZrCompilerState *cs, SZrAstNode *root, SZrString *name,
                                           const SZrInferredType *type) {
    const SZrTypePrototypeInfo *prototype =
            type->typeName != ZR_NULL ? find_compiler_type_prototype(cs, type->typeName) : ZR_NULL;

    if (type->referenceAccess != ZR_REFERENCE_ACCESS_NONE) {
        return ZR_FALSE;
    }
    if (compiler_find_inline_type_layout_for_inferred(cs, type, ZR_NULL, ZR_NULL, ZR_NULL) ||
        compiler_type_is_nullable_struct(cs, type)) {
        /* Unions move owned payloads when they are loaded, so these unions cannot be shared this way. */
        return (TZrBool)(prototype != ZR_NULL &&
                         (prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT ||
                          (prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_UNION &&
                           !compiler_union_owns_payload(cs, type->typeName))) &&
                         (ZrParser_Ast_NestedFunctionUsesName(root, name) ||
                          returned_function_keeps_reference(cs, root, name)));
    }
    /* A value that is closed at the end of its block must stay in its slot. */
    return (TZrBool)(type->ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_NONE &&
                     !compiler_inferred_type_requires_scope_cleanup(cs, type) &&
                     (nested_function_passes_reference(cs, root, name) ||
                      returned_function_keeps_reference(cs, root, name)));
}

TZrUInt32 compiler_share_captured_variable(SZrCompilerState *cs, SZrString *name, SZrSyntaxContext syntaxContext,
                                           TZrUInt32 valueSlot, const SZrInferredType *type, SZrFileRange location) {
    SZrAstNode *root = cs->currentFunctionNode != ZR_NULL ? cs->currentFunctionNode : cs->scriptAst;
    SZrTypeValue zero;
    TZrUInt32 referenceSlot;
    TZrUInt32 arraySlot;
    TZrUInt32 indexSlot;

    if (cs->hasError || root == ZR_NULL ||
        (cs->submissionContext != ZR_NULL && cs->currentFunction == cs->submissionEntryFunction) ||
        !captured_variable_is_shared(cs, root, name, type)) {
        return ZR_PARSER_SLOT_NONE;
    }

    referenceSlot = shared_variable_declare_reference(cs, name, syntaxContext);
    arraySlot = allocate_stack_slot(cs);
    indexSlot = allocate_stack_slot(cs);
    if (referenceSlot == ZR_PARSER_SLOT_NONE || arraySlot == ZR_PARSER_SLOT_NONE || indexSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_PARSER_SLOT_NONE;
    }
    emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(CREATE_ARRAY), (TZrUInt16)arraySlot, 1));
    ZrCore_Value_InitAsInt(cs->state, &zero, 0);
    emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT), (TZrUInt16)indexSlot,
                                              (TZrInt32)add_constant(cs, &zero)));
    emit_instruction(cs, create_instruction_2(ZR_INSTRUCTION_ENUM(SET_BY_INDEX), (TZrUInt16)valueSlot,
                                              (TZrUInt16)arraySlot, (TZrUInt16)indexSlot));
    emit_instruction(cs, create_instruction_2(ZR_INSTRUCTION_ENUM(PROPERTY_REF_CREATE_INDEX), (TZrUInt16)referenceSlot,
                                              (TZrUInt16)arraySlot, (TZrUInt16)indexSlot));
    ZrParser_Compiler_TrimStackToSlot(cs, referenceSlot);
    if (!compiler_semantic_ir_register_local(cs, name, syntaxContext, referenceSlot, location, ZR_TRUE)) {
        ZrParser_Compiler_Error(cs, "Failed to register a shared variable", location);
        return ZR_PARSER_SLOT_NONE;
    }
    return referenceSlot;
}

void compiler_share_captured_binding(SZrCompilerState *cs, const SZrIdentifier *name, SZrFileRange location) {
    const TZrUInt32 slot = find_local_var_with_context(cs, name->name, name->syntaxContext);
    const SZrTypeBinding *binding =
            ZrParser_TypeEnvironment_FindVariableBindingWithContext(cs->typeEnv, name->name, name->syntaxContext);

    if (slot != ZR_PARSER_SLOT_NONE && binding != ZR_NULL) {
        const SZrInferredType type = binding->type;

        (void)compiler_share_captured_variable(cs, name->name, name->syntaxContext, slot, &type, location);
    }
}

void compiler_share_captured_parameters(SZrCompilerState *cs, const SZrAstNodeArray *params) {
    for (TZrSize index = 0; params != ZR_NULL && index < params->count && !cs->hasError; index++) {
        const SZrAstNode *node = params->nodes[index];

        if (node != ZR_NULL && node->type == ZR_AST_PARAMETER && node->data.parameter.name != ZR_NULL &&
            node->data.parameter.name->name != ZR_NULL &&
            node->data.parameter.passingMode == ZR_PARAMETER_PASSING_MODE_VALUE) {
            compiler_share_captured_binding(cs, node->data.parameter.name, node->location);
        }
    }
}

void compiler_bind_captured_references(SZrCompilerState *cs, SZrFileRange location) {
    if (cs->hasError) {
        return;
    }
    for (TZrSize index = 0; index < cs->closureVars.length; index++) {
        const SZrFunctionClosureVariable closureVar =
                *(const SZrFunctionClosureVariable *)ZrCore_Array_Get(&cs->closureVars, index);
        const SZrCompilerBindingIdentity identity =
                *(const SZrCompilerBindingIdentity *)ZrCore_Array_Get(&cs->closureBindingIdentities, index);
        TZrUInt32 slot;

        if (!identity.isSharedReference) {
            continue;
        }
        slot = shared_variable_declare_reference(cs, closureVar.name, identity.syntaxContext);
        if (slot == ZR_PARSER_SLOT_NONE) {
            return;
        }
        emit_instruction(cs, create_instruction_2(closureVar.inStack ? ZR_INSTRUCTION_ENUM(GETUPVAL)
                                                                     : ZR_INSTRUCTION_ENUM(GET_CLOSURE),
                                                  (TZrUInt16)slot, (TZrUInt16)index, 0));
        if (!compiler_semantic_ir_register_local(
                    cs, closureVar.name, identity.syntaxContext, slot, location, ZR_TRUE)) {
            ZrParser_Compiler_Error(cs, "Failed to register a captured variable", location);
            return;
        }
    }
}

TZrUInt32 compiler_reserve_struct_export_slot(SZrCompilerState *cs) {
    static const TZrChar exportName[] = "__zr_structExport";
    SZrString *name = ZrCore_String_Create(cs->state, exportName, sizeof(exportName) - 1u);

    if (name == ZR_NULL) {
        return ZR_PARSER_SLOT_NONE;
    }
    compiler_advance_stack_to_fresh_slot(cs);
    return allocate_local_var(cs, name);
}

void compiler_store_struct_exports(SZrCompilerState *cs, SZrFileRange location) {
    for (TZrSize index = 0; index < cs->proVariables.length && !cs->hasError; index++) {
        const SZrExportedVariable *exported =
                (const SZrExportedVariable *)ZrCore_Array_Get(&cs->proVariables, index);

        if (exported->structSlot == ZR_PARSER_SLOT_NONE) {
            continue;
        }
        if (exported->sharedStructSlot != ZR_PARSER_SLOT_NONE &&
            !compiler_property_reference_load(cs, exported->sharedStructSlot, exported->structSlot, location)) {
            ZrParser_Compiler_Error(cs, "Failed to export a shared struct variable", location);
        }
        emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)exported->stackSlot,
                                                  (TZrInt32)exported->structSlot));
    }
}
