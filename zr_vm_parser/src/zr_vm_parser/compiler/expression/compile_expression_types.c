//
// Created by Auto on 2025/01/XX.
//

#include "compiler/expression/compile_expression_internal.h"
#include "zr_vm_common/zr_ast_constants.h"
#include "compiler/expression/compile_expression_contiguous_view.h"
#include "type_inference/type_inference_internal.h"
#include "type_inference/type_inference_function_type.h"
#include "compiler/compiler_native_call_binding.h"
#include "compiler/compiler_call_binding.h"
#include "compiler/compiler_typed_call_binding.h"
#include "compiler/compiler_type_prototype_lookup.h"
#include "zr_vm_library/native_registry.h"

static TZrBool compile_expression_is_testing_throws_call(
        const SZrTypeMemberInfo *memberInfo,
        const SZrFunctionCall *call) {
    const TZrChar *ownerName;
    const TZrChar *memberName;
    SZrAstNode *genericArgument;

    if (memberInfo == ZR_NULL || call == ZR_NULL ||
        memberInfo->ownerTypeName == ZR_NULL || memberInfo->name == ZR_NULL ||
        call->genericArguments == ZR_NULL || call->genericArguments->count != 1U) {
        return ZR_FALSE;
    }
    ownerName = ZrCore_String_GetNativeString(memberInfo->ownerTypeName);
    memberName = ZrCore_String_GetNativeString(memberInfo->name);
    genericArgument = call->genericArguments->nodes[0];
    return ownerName != ZR_NULL && memberName != ZR_NULL &&
           strcmp(ownerName, "zr.testing") == 0 && strcmp(memberName, "throws") == 0 &&
           genericArgument != ZR_NULL && genericArgument->type == ZR_AST_TYPE;
}

static TZrBool compile_expression_type_inherits_error(
        SZrCompilerState *cs,
        SZrString *typeName,
        TZrUInt32 depth) {
    SZrTypePrototypeInfo *prototype;
    const TZrChar *typeNameText;

    if (cs == ZR_NULL || typeName == ZR_NULL ||
        depth > ZR_PARSER_RECURSIVE_MEMBER_LOOKUP_MAX_DEPTH) {
        return ZR_FALSE;
    }
    typeNameText = ZrCore_String_GetNativeString(typeName);
    if (typeNameText != ZR_NULL && strcmp(typeNameText, "Error") == 0) {
        return ZR_TRUE;
    }
    prototype = find_compiler_type_prototype(cs, typeName);
    if (prototype == ZR_NULL ||
        prototype->type != ZR_OBJECT_PROTOTYPE_TYPE_CLASS) {
        return ZR_FALSE;
    }
    typeNameText = prototype->name != ZR_NULL
                           ? ZrCore_String_GetNativeString(prototype->name)
                           : ZR_NULL;
    if (typeNameText != ZR_NULL && strcmp(typeNameText, "Error") == 0) {
        return ZR_TRUE;
    }
    return prototype->extendsTypeName != ZR_NULL &&
           compile_expression_type_inherits_error(
                   cs, prototype->extendsTypeName, depth + 1U);
}

static TZrBool compile_expression_validate_testing_throws_action(
        SZrCompilerState *cs,
        const SZrFunctionCall *call,
        SZrFileRange callLocation) {
    SZrInferredType actionType;
    SZrInferredType expectedType;
    const TZrChar *actionTypeName;
    TZrBool isValid;
    SZrAstNode *genericArgument;

    if (cs == ZR_NULL || call == ZR_NULL || call->args == ZR_NULL ||
        call->args->count != 1U || call->args->nodes[0] == ZR_NULL) {
        ZrParser_Compiler_Error(
                cs,
                "zr.testing.throws<E> expects exactly one fn() -> void action",
                callLocation);
        return ZR_FALSE;
    }

    genericArgument = call->genericArguments->nodes[0];
    ZrParser_InferredType_Init(cs->state, &expectedType, ZR_VALUE_TYPE_OBJECT);
    if (!ZrParser_AstTypeToInferredType_Convert(
                cs, &genericArgument->data.type, &expectedType)) {
        ZrParser_InferredType_Free(cs->state, &expectedType);
        return ZR_FALSE;
    }
    isValid = expectedType.baseType == ZR_VALUE_TYPE_OBJECT &&
              expectedType.typeName != ZR_NULL &&
              compile_expression_type_inherits_error(
                      cs, expectedType.typeName, 0U);
    ZrParser_InferredType_Free(cs->state, &expectedType);
    if (!isValid) {
        ZrParser_Compiler_Error(
                cs,
                "zr.testing.throws<E> requires E to inherit Error",
                genericArgument->location);
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(cs->state, &actionType, ZR_VALUE_TYPE_OBJECT);
    if (!ZrParser_ExpressionType_Infer(cs, call->args->nodes[0], &actionType)) {
        ZrParser_InferredType_Free(cs->state, &actionType);
        return ZR_FALSE;
    }
    actionTypeName = actionType.typeName != ZR_NULL
                             ? ZrCore_String_GetNativeString(actionType.typeName)
                             : ZR_NULL;
    isValid = actionType.baseType == ZR_VALUE_TYPE_CLOSURE &&
              actionTypeName != ZR_NULL &&
              strcmp(actionTypeName, "fn() -> null") == 0;
    ZrParser_InferredType_Free(cs->state, &actionType);

    if (!isValid) {
        ZrParser_Compiler_Error(
                cs,
                "zr.testing.throws<E> action must have signature fn() -> void",
                call->args->nodes[0]->location);
        return ZR_FALSE;
    }
    return ZR_TRUE;
}

static TZrBool compile_inferred_type_is_task_handle(SZrCompilerState *cs, const SZrInferredType *type) {
    if (cs == ZR_NULL || type == ZR_NULL) {
        return ZR_FALSE;
    }

    return inferred_type_implements_protocol_mask(cs,
                                                  type,
                                                  ZR_PROTOCOL_BIT(ZR_PROTOCOL_ID_TASK_HANDLE));
}

static void compile_expression_ensure_imported_module_runtime_metadata(SZrCompilerState *cs, SZrString *moduleName) {
    if (cs == ZR_NULL || moduleName == ZR_NULL) {
        return;
    }

    ensure_builtin_reflection_compile_type(cs, moduleName);
    if (find_compiler_type_prototype(cs, moduleName) == ZR_NULL) {
        ensure_import_module_compile_info(cs, moduleName);
    }
}

static SZrString *compile_expression_build_qualified_module_member_field_type_name(SZrCompilerState *cs,
                                                                                   SZrString *moduleTypeName,
                                                                                   SZrString *memberTypeName) {
    TZrNativeString moduleTypeText;
    TZrNativeString memberTypeText;
    const TZrChar *memberGenericStart;
    const TZrChar *memberRootDot;
    TZrChar buffer[ZR_PARSER_TYPE_NAME_BUFFER_LENGTH];
    TZrInt32 written;

    if (cs == ZR_NULL || moduleTypeName == ZR_NULL || memberTypeName == ZR_NULL) {
        return ZR_NULL;
    }

    moduleTypeText = ZrCore_String_GetNativeString(moduleTypeName);
    memberTypeText = ZrCore_String_GetNativeString(memberTypeName);
    memberGenericStart = memberTypeText != ZR_NULL ? strchr(memberTypeText, '<') : ZR_NULL;
    memberRootDot = memberTypeText != ZR_NULL
                            ? memchr(memberTypeText,
                                     '.',
                                     memberGenericStart != ZR_NULL ? (size_t)(memberGenericStart - memberTypeText)
                                                                   : strlen(memberTypeText))
                            : ZR_NULL;
    if (moduleTypeText == ZR_NULL || memberTypeText == ZR_NULL || memberRootDot != ZR_NULL) {
        return ZR_NULL;
    }

    written = snprintf(buffer, sizeof(buffer), "%s.%s", moduleTypeText, memberTypeText);
    if (written <= 0 || (TZrSize)written >= sizeof(buffer)) {
        return ZR_NULL;
    }

    return ZrCore_String_Create(cs->state, buffer, (TZrSize)written);
}

TZrBool find_current_type_field_metadata(SZrCompilerState *cs,
                                                SZrString *typeName,
                                                SZrString *memberName,
                                                TZrBool *outIsConst,
                                                TZrBool *outIsStatic) {
    SZrAstNodeArray *members = ZR_NULL;

    if (outIsConst != ZR_NULL) {
        *outIsConst = ZR_FALSE;
    }
    if (outIsStatic != ZR_NULL) {
        *outIsStatic = ZR_FALSE;
    }

    if (cs == ZR_NULL || cs->currentTypeNode == ZR_NULL || typeName == ZR_NULL || memberName == ZR_NULL ||
        cs->currentTypeName == ZR_NULL || !ZrCore_String_Equal(cs->currentTypeName, typeName)) {
        return ZR_FALSE;
    }

    if (cs->currentTypeNode->type == ZR_AST_CLASS_DECLARATION) {
        members = cs->currentTypeNode->data.classDeclaration.members;
    } else if (cs->currentTypeNode->type == ZR_AST_STRUCT_DECLARATION) {
        members = cs->currentTypeNode->data.structDeclaration.members;
    }

    if (members == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < members->count; index++) {
        SZrAstNode *member = members->nodes[index];

        if (member == ZR_NULL) {
            continue;
        }

        if (member->type == ZR_AST_CLASS_FIELD &&
            member->data.classField.name != ZR_NULL &&
            member->data.classField.name->name != ZR_NULL &&
            ZrCore_String_Equal(member->data.classField.name->name, memberName)) {
            if (outIsConst != ZR_NULL) {
                *outIsConst = member->data.classField.isConst;
            }
            if (outIsStatic != ZR_NULL) {
                *outIsStatic = member->data.classField.isStatic;
            }
            return ZR_TRUE;
        }

        if (member->type == ZR_AST_STRUCT_FIELD &&
            member->data.structField.name != ZR_NULL &&
            member->data.structField.name->name != ZR_NULL &&
            ZrCore_String_Equal(member->data.structField.name->name, memberName)) {
            if (outIsConst != ZR_NULL) {
                *outIsConst = member->data.structField.isConst;
            }
            if (outIsStatic != ZR_NULL) {
                *outIsStatic = member->data.structField.isStatic;
            }
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

TZrBool find_type_member_is_const(SZrCompilerState *cs, SZrString *typeName, SZrString *memberName) {
    TZrBool isConst = ZR_FALSE;

    if (cs == ZR_NULL || typeName == ZR_NULL || memberName == ZR_NULL) {
        return ZR_FALSE;
    }

    SZrTypeMemberInfo *memberInfo = find_compiler_type_member(cs, typeName, memberName);
    if (memberInfo != ZR_NULL &&
        (memberInfo->memberType == ZR_AST_STRUCT_FIELD || memberInfo->memberType == ZR_AST_CLASS_FIELD) &&
        memberInfo->isConst) {
        return ZR_TRUE;
    }

    if (find_current_type_field_metadata(cs, typeName, memberName, &isConst, ZR_NULL)) {
        return isConst;
    }

    return ZR_FALSE;
}

static SZrTypeMemberInfo *find_compiler_type_member_recursive(
        SZrCompilerState *cs,
        SZrString *typeName,
        SZrString *memberName,
        TZrUInt32 depth,
        TZrBool includePropertyAccessors) {
    SZrTypePrototypeInfo *info;
    SZrArray membersSnapshot;
    SZrArray inheritsSnapshot;

    if (cs == ZR_NULL || typeName == ZR_NULL || memberName == ZR_NULL ||
        depth > ZR_PARSER_RECURSIVE_MEMBER_LOOKUP_MAX_DEPTH) {
        return ZR_NULL;
    }

    info = find_compiler_type_prototype(cs, typeName);
    if (info == ZR_NULL) {
        return ZR_NULL;
    }

    /* Generic prototype materialization may grow cs->typePrototypes, so keep shallow snapshots of the
     * member/inheritance arrays instead of dereferencing info after recursive lookups. */
    membersSnapshot = info->members;
    inheritsSnapshot = info->inherits;

    for (TZrSize i = 0; i < membersSnapshot.length; i++) {
        SZrTypeMemberInfo *memberInfo = (SZrTypeMemberInfo *)ZrCore_Array_Get(&membersSnapshot, i);
        if (memberInfo != ZR_NULL && memberInfo->name != ZR_NULL &&
            (includePropertyAccessors ||
             memberInfo->accessorRole == ZR_PROPERTY_ACCESSOR_ROLE_NONE) &&
            ZrCore_String_Equal(memberInfo->name, memberName)) {
            return memberInfo;
        }
    }

    /* The base class comes first: its member goes before the interface member that it implements. */
    for (TZrSize i = 0; i < inheritsSnapshot.length * 2u; i++) {
        SZrString **inheritTypeNamePtr =
                (SZrString **)ZrCore_Array_Get(&inheritsSnapshot, i % inheritsSnapshot.length);
        const SZrTypePrototypeInfo *inheritedPrototype;
        SZrTypeMemberInfo *inheritedMember;

        if (inheritTypeNamePtr == ZR_NULL || *inheritTypeNamePtr == ZR_NULL) {
            continue;
        }

        if (ZrCore_String_Equal(*inheritTypeNamePtr, typeName)) {
            continue;
        }

        inheritedPrototype = find_compiler_type_prototype(cs, *inheritTypeNamePtr);
        if (inheritedPrototype == ZR_NULL ||
            (inheritedPrototype->type == ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE) != (i >= inheritsSnapshot.length)) {
            continue;
        }

        inheritedMember = find_compiler_type_member_recursive(
                cs,
                *inheritTypeNamePtr,
                memberName,
                depth + 1,
                includePropertyAccessors);
        if (inheritedMember != ZR_NULL) {
            return inheritedMember;
        }
    }

    return ZR_NULL;
}

static void report_unknown_static_member(SZrCompilerState *cs,
                                         const char *kind,
                                         SZrString *ownerName,
                                         SZrString *memberName,
                                         SZrFileRange location) {
    TZrChar diagnostic[ZR_PARSER_ERROR_BUFFER_LENGTH];
    const char *owner = ZrCore_String_GetNativeString(ownerName);
    const char *wanted = ZrCore_String_GetNativeString(memberName);
    const char *suggestion = ZR_NULL;
    SZrTypePrototypeInfo *prototype = find_compiler_type_prototype(cs, ownerName);

    for (TZrSize index = 0; prototype != ZR_NULL && index < prototype->members.length; ++index) {
        const SZrTypeMemberInfo *candidate = ZrCore_Array_Get(&prototype->members, index);
        const char *text;
        if (candidate == ZR_NULL || candidate->name == ZR_NULL || !candidate->isStatic ||
            candidate->accessModifier != ZR_ACCESS_PUBLIC || candidate->isMetaMethod ||
            candidate->accessorRole != ZR_PROPERTY_ACCESSOR_ROLE_NONE) {
            continue;
        }
        text = ZrCore_String_GetNativeString(candidate->name);
        if (text == ZR_NULL || !compiler_names_one_edit_apart(wanted, text)) {
            continue;
        }
        if (suggestion != ZR_NULL && strcmp(suggestion, text) != 0) {
            suggestion = ZR_NULL;
            break;
        }
        suggestion = text;
    }
    if (suggestion != ZR_NULL) {
        snprintf(diagnostic, sizeof(diagnostic), "Unknown %s member '%s.%s'\nhelp: did you mean '%s'?",
                 kind, owner, wanted, suggestion);
    } else {
        snprintf(diagnostic, sizeof(diagnostic), "Unknown %s member '%s.%s'", kind, owner, wanted);
    }
    ZrParser_Compiler_Error(cs, diagnostic, location);
}

/* The registry describes every export of a native module, so a name that it does not have can only
 * fail when the script runs. A module with onMaterialize may add exports when it loads, as zr.task
 * does. "zr" has a synthetic prototype, and script modules may have partial metadata. */
TZrBool compiler_report_missing_native_module_member(SZrCompilerState *cs,
                                                     SZrString *moduleName,
                                                     SZrString *memberName,
                                                     SZrFileRange location) {
    const SZrTypePrototypeInfo *prototype;
    const ZrLibModuleDescriptor *descriptor;
    const char *moduleText;

    if (cs == ZR_NULL || moduleName == ZR_NULL || memberName == ZR_NULL) {
        return ZR_FALSE;
    }
    prototype = find_compiler_type_prototype(cs, moduleName);
    moduleText = ZrCore_String_GetNativeString(moduleName);
    if (prototype == ZR_NULL || prototype->type != ZR_OBJECT_PROTOTYPE_TYPE_MODULE ||
        !prototype->isNativeRuntime || moduleText == ZR_NULL || strcmp(moduleText, "zr") == 0 ||
        find_compiler_type_member(cs, moduleName, memberName) != ZR_NULL) {
        return ZR_FALSE;
    }
    descriptor = ZrLibrary_NativeRegistry_FindModule(cs->state->global, moduleText);
    if (descriptor == ZR_NULL || descriptor->onMaterialize != ZR_NULL) {
        return ZR_FALSE;
    }
    report_unknown_static_member(cs, "module", moduleName, memberName, location);
    return ZR_TRUE;
}

SZrTypeMemberInfo *find_compiler_type_member(SZrCompilerState *cs, SZrString *typeName, SZrString *memberName) {
    if (typeName == ZR_NULL || memberName == ZR_NULL) {
        return ZR_NULL;
    }

    return find_compiler_type_member_recursive(
            cs, typeName, memberName, 0, ZR_FALSE);
}

static SZrTypeMemberInfo *find_compiler_type_member_including_property_accessors(
        SZrCompilerState *cs,
        SZrString *typeName,
        SZrString *memberName) {
    return find_compiler_type_member_recursive(
            cs, typeName, memberName, 0, ZR_TRUE);
}

static TZrBool type_name_is_registered_prototype(SZrCompilerState *cs, SZrString *typeName) {
    SZrTypePrototypeInfo *info = find_compiler_type_prototype(cs, typeName);
    return info != ZR_NULL && info->type != ZR_OBJECT_PROTOTYPE_TYPE_MODULE;
}

TZrBool type_name_is_inline_struct_or_union_prototype(SZrCompilerState *cs, SZrString *typeName) {
    SZrTypePrototypeInfo *info = find_compiler_type_prototype(cs, typeName);
    return (TZrBool)(info != ZR_NULL &&
                     (info->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT ||
                      info->type == ZR_OBJECT_PROTOTYPE_TYPE_UNION));
}

TZrBool emit_module_plain_share_helper_call(SZrCompilerState *cs,
                                            TZrUInt32 sourceSlot,
                                            TZrUInt32 resultSlot,
                                            SZrFileRange location) {
    SZrClosureNative *helperClosure;
    SZrTypeValue helperValue;
    TZrUInt32 helperSlot;
    TZrUInt32 argumentSlot;

    if (cs == ZR_NULL || cs->hasError || sourceSlot == ZR_PARSER_SLOT_NONE ||
        resultSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_FALSE;
    }

    helperClosure = ZrCore_ClosureNative_New(cs->state, 0);
    if (helperClosure == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "failed to create plugin module share helper", location);
        return ZR_FALSE;
    }
    helperClosure->nativeFunction = ZrCore_Ownership_NativeSharePlain;
    ZrCore_RawObject_MarkAsPermanent(cs->state, ZR_CAST_RAW_OBJECT_AS_SUPER(helperClosure));

    ZrCore_Value_InitAsRawObject(cs->state, &helperValue, ZR_CAST_RAW_OBJECT_AS_SUPER(helperClosure));
    helperValue.isNative = ZR_TRUE;

    helperSlot = resultSlot;
    argumentSlot = helperSlot + 1u;
    while ((TZrUInt32)cs->stackSlotCount <= argumentSlot) {
        if (allocate_stack_slot(cs) == ZR_PARSER_SLOT_NONE) {
            return ZR_FALSE;
        }
    }

    emit_constant_to_slot(cs, helperSlot, &helperValue);

    emit_instruction(cs,
                     create_instruction_1(ZR_INSTRUCTION_ENUM(GET_STACK),
                                          (TZrUInt16)argumentSlot,
                                          (TZrInt32)sourceSlot));

    emit_instruction(cs,
                     create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_CALL),
                                          (TZrUInt16)resultSlot,
                                          (TZrUInt16)helperSlot,
                                          1));
    ZrParser_Compiler_TrimStackToSlot(cs, resultSlot);
    return !cs->hasError;
}

TZrBool note_inline_struct_result_slot(SZrCompilerState *cs,
                                      TZrUInt32 stackSlot,
                                      SZrString *typeName) {
    SZrTypePrototypeInfo *prototypeInfo;
    SZrInferredType resultType;
    TZrBool ok;

    if (cs == ZR_NULL || stackSlot == ZR_PARSER_SLOT_NONE || typeName == ZR_NULL) {
        return ZR_TRUE;
    }

    prototypeInfo = find_compiler_type_prototype(cs, typeName);
    if (prototypeInfo == ZR_NULL ||
        (prototypeInfo->type != ZR_OBJECT_PROTOTYPE_TYPE_STRUCT &&
         prototypeInfo->type != ZR_OBJECT_PROTOTYPE_TYPE_UNION)) {
        return ZR_TRUE;
    }

    /* The layout of an imported type is stored under the name of the type, without the module. */
    ZrParser_InferredType_InitFull(cs->state, &resultType, ZR_VALUE_TYPE_OBJECT, ZR_FALSE,
                                   prototypeInfo->importModuleName != ZR_NULL ? prototypeInfo->name : typeName);
    ok = compiler_register_stack_slot_type_hint(cs, stackSlot, &resultType);
    ZrParser_InferredType_Free(cs->state, &resultType);
    return ok;
}

static TZrBool note_inline_struct_member_result_slot(SZrCompilerState *cs,
                                                     TZrUInt32 stackSlot,
                                                     SZrString *fieldTypeName) {
    return note_inline_struct_result_slot(cs, stackSlot, fieldTypeName);
}

static const SZrTypeMemberInfo *find_compiler_type_meta_member_recursive(SZrCompilerState *cs,
                                                                         SZrString *typeName,
                                                                         EZrMetaType metaType,
                                                                         TZrUInt32 depth) {
    SZrTypePrototypeInfo *info;
    SZrArray membersSnapshot;
    SZrArray inheritsSnapshot;

    if (cs == ZR_NULL || typeName == ZR_NULL || metaType >= ZR_META_ENUM_MAX ||
        depth > ZR_PARSER_RECURSIVE_MEMBER_LOOKUP_MAX_DEPTH) {
        return ZR_NULL;
    }

    info = find_compiler_type_prototype(cs, typeName);
    if (info == ZR_NULL) {
        return ZR_NULL;
    }

    membersSnapshot = info->members;
    inheritsSnapshot = info->inherits;

    for (TZrSize i = 0; i < membersSnapshot.length; i++) {
        SZrTypeMemberInfo *memberInfo = (SZrTypeMemberInfo *)ZrCore_Array_Get(&membersSnapshot, i);
        if (memberInfo != ZR_NULL && memberInfo->isMetaMethod && memberInfo->metaType == metaType) {
            return memberInfo;
        }
    }

    for (TZrSize i = 0; i < inheritsSnapshot.length; i++) {
        SZrString **inheritTypeNamePtr = (SZrString **)ZrCore_Array_Get(&inheritsSnapshot, i);
        const SZrTypeMemberInfo *inheritedMember;

        if (inheritTypeNamePtr == ZR_NULL || *inheritTypeNamePtr == ZR_NULL) {
            continue;
        }

        if (ZrCore_String_Equal(*inheritTypeNamePtr, typeName)) {
            continue;
        }

        inheritedMember = find_compiler_type_meta_member_recursive(cs, *inheritTypeNamePtr, metaType, depth + 1);
        if (inheritedMember != ZR_NULL) {
            return inheritedMember;
        }
    }

    return ZR_NULL;
}

static const SZrTypeMemberInfo *find_compiler_type_meta_member(SZrCompilerState *cs,
                                                               SZrString *typeName,
                                                               EZrMetaType metaType) {
    if (typeName == ZR_NULL) {
        return ZR_NULL;
    }

    return find_compiler_type_meta_member_recursive(cs, typeName, metaType, 0);
}

/* The constructor that compiler_match_constructor_arguments selected, or the first one. Compiling the arguments can move
 * the type table, so a constructor is known by its declaration order. */
static const SZrTypeMemberInfo *find_compiler_type_constructor_member(SZrCompilerState *cs, SZrString *typeName,
                                                                      TZrUInt32 declarationOrder) {
    SZrTypePrototypeInfo *info = find_compiler_type_prototype(cs, typeName);
    const SZrTypeMemberInfo *first = ZR_NULL;

    if (info == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize i = 0; i < info->members.length; i++) {
        SZrTypeMemberInfo *memberInfo = (SZrTypeMemberInfo *)ZrCore_Array_Get(&info->members, i);
        if (memberInfo != ZR_NULL && memberInfo->isMetaMethod && memberInfo->metaType == ZR_META_CONSTRUCTOR) {
            if (memberInfo->declarationOrder == declarationOrder) {
                return memberInfo;
            }
            first = first != ZR_NULL ? first : memberInfo;
        }
    }

    return first;
}

SZrString *compiler_constructor_runtime_name(SZrCompilerState *cs, SZrString *typeName, TZrUInt32 constructorOrder) {
    const SZrTypeMemberInfo *constructor = find_compiler_type_constructor_member(cs, typeName, constructorOrder);
    const SZrTypePrototypeInfo *info = find_compiler_type_prototype(cs, typeName);

    return constructor != ZR_NULL && !info->isNativeRuntime
                   ? compiler_runtime_method_name(cs, constructor)
                   : ZrCore_String_CreateFromNative(cs->state, "__constructor");
}

static TZrBool type_is_struct_constructor_member(SZrCompilerState *cs,
                                                 SZrString *typeName,
                                                 const SZrTypeMemberInfo *memberInfo) {
    SZrTypePrototypeInfo *prototypeInfo;

    if (cs == ZR_NULL || typeName == ZR_NULL || memberInfo == ZR_NULL ||
        !memberInfo->isMetaMethod || memberInfo->metaType != ZR_META_CONSTRUCTOR) {
        return ZR_FALSE;
    }
    if (memberInfo->compiledFunction == ZR_NULL && !memberInfo->isAnnounced) {
        return ZR_FALSE;
    }

    prototypeInfo = find_compiler_type_prototype(cs, typeName);
    return (TZrBool)(prototypeInfo != ZR_NULL && prototypeInfo->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT);
}

static SZrString *resolve_expression_type_name(SZrCompilerState *cs, SZrAstNode *node) {
    if (cs == ZR_NULL || node == ZR_NULL) {
        return ZR_NULL;
    }

    SZrInferredType inferredType;
    ZrParser_InferredType_Init(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
    if (!ZrParser_ExpressionType_Infer(cs, node, &inferredType)) {
        return ZR_NULL;
    }

    SZrString *typeName = inferredType.typeName;
    ZrParser_InferredType_Free(cs->state, &inferredType);
    return typeName;
}

static TZrBool resolve_member_segment_names(SZrCompilerState *cs,
                                            SZrAstNode *propertyNode,
                                            SZrString **outLookupName,
                                            SZrString **outResolvedTypeName) {
    if (outLookupName != ZR_NULL) {
        *outLookupName = ZR_NULL;
    }
    if (outResolvedTypeName != ZR_NULL) {
        *outResolvedTypeName = ZR_NULL;
    }
    if (cs == ZR_NULL || propertyNode == ZR_NULL || outLookupName == ZR_NULL || outResolvedTypeName == ZR_NULL) {
        return ZR_FALSE;
    }

    if (propertyNode->type == ZR_AST_IDENTIFIER_LITERAL) {
        *outLookupName = propertyNode->data.identifier.name;
        *outResolvedTypeName = propertyNode->data.identifier.name;
        return *outLookupName != ZR_NULL;
    }

    if (propertyNode->type == ZR_AST_TYPE) {
        SZrType *propertyType = &propertyNode->data.type;

        if (propertyType->name == ZR_NULL) {
            return ZR_FALSE;
        }

        if (propertyType->name->type == ZR_AST_IDENTIFIER_LITERAL) {
            *outLookupName = propertyType->name->data.identifier.name;
        } else if (propertyType->name->type == ZR_AST_GENERIC_TYPE &&
                   propertyType->name->data.genericType.name != ZR_NULL) {
            *outLookupName = propertyType->name->data.genericType.name->name;
        }

        if (*outLookupName == ZR_NULL) {
            return ZR_FALSE;
        }

        *outResolvedTypeName = extract_type_name_string(cs, propertyType);
        return *outResolvedTypeName != ZR_NULL;
    }

    return ZR_FALSE;
}

SZrString *compile_expression_build_qualified_module_member_type_name(SZrCompilerState *cs,
                                                                             SZrString *moduleTypeName,
                                                                             SZrString *memberResolvedTypeName) {
    TZrNativeString moduleTypeText;
    TZrNativeString memberTypeText;
    const TZrChar *memberGenericStart;
    const TZrChar *memberRootDot;
    TZrChar buffer[ZR_PARSER_TYPE_NAME_BUFFER_LENGTH];
    TZrInt32 written;

    if (cs == ZR_NULL || moduleTypeName == ZR_NULL || memberResolvedTypeName == ZR_NULL) {
        return ZR_NULL;
    }

    moduleTypeText = ZrCore_String_GetNativeString(moduleTypeName);
    memberTypeText = ZrCore_String_GetNativeString(memberResolvedTypeName);
    memberGenericStart = memberTypeText != ZR_NULL ? strchr(memberTypeText, '<') : ZR_NULL;
    memberRootDot = memberTypeText != ZR_NULL
                            ? memchr(memberTypeText,
                                     '.',
                                     memberGenericStart != ZR_NULL ? (size_t)(memberGenericStart - memberTypeText)
                                                                   : strlen(memberTypeText))
                            : ZR_NULL;
    if (moduleTypeText == ZR_NULL || memberTypeText == ZR_NULL || memberRootDot != ZR_NULL) {
        return ZR_NULL;
    }

    written = snprintf(buffer, sizeof(buffer), "%s.%s", moduleTypeText, memberTypeText);
    if (written <= 0 || (TZrSize)written >= sizeof(buffer)) {
        return ZR_NULL;
    }

    return ZrCore_String_Create(cs->state, buffer, (TZrSize)written);
}

static TZrBool resolve_primary_expression_root_type(SZrCompilerState *cs,
                                                    SZrPrimaryExpression *primary,
                                                    SZrString **outTypeName,
                                                    TZrBool *outIsTypeReference) {
    SZrString *currentTypeName = ZR_NULL;
    TZrBool currentIsTypeReference = ZR_FALSE;

    if (cs == ZR_NULL || primary == ZR_NULL || outTypeName == ZR_NULL || outIsTypeReference == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!resolve_expression_root_type(cs, primary->property, &currentTypeName, &currentIsTypeReference) ||
        currentTypeName == ZR_NULL) {
        return ZR_FALSE;
    }

    if (primary->members != ZR_NULL) {
        for (TZrSize i = 0; i < primary->members->count; i++) {
            SZrAstNode *memberNode = primary->members->nodes[i];
            SZrMemberExpression *memberExpr;
            SZrString *memberLookupName;
            SZrString *memberResolvedTypeName;
            SZrTypeMemberInfo *memberInfo;
            SZrString *nextTypeName = ZR_NULL;
            SZrTypePrototypeInfo *currentTypeInfo = ZR_NULL;
            SZrTypePrototypeInfo *nextTypeInfo = ZR_NULL;

            if (memberNode == ZR_NULL) {
                continue;
            }
            if (memberNode->type != ZR_AST_MEMBER_EXPRESSION) {
                break;
            }

            memberExpr = &memberNode->data.memberExpression;
            if (memberExpr->computed || memberExpr->property == ZR_NULL || currentTypeName == ZR_NULL ||
                !resolve_member_segment_names(cs,
                                              memberExpr->property,
                                              &memberLookupName,
                                              &memberResolvedTypeName)) {
                break;
            }

            memberInfo = find_compiler_type_member(cs, currentTypeName, memberLookupName);
            if (memberInfo == ZR_NULL) {
                compile_expression_ensure_imported_module_runtime_metadata(cs, currentTypeName);
                memberInfo = find_compiler_type_member(cs, currentTypeName, memberLookupName);
            }
            if (memberInfo == ZR_NULL) {
                break;
            }

            currentTypeInfo = find_compiler_type_prototype(cs, currentTypeName);
            if ((memberInfo->memberType == ZR_AST_STRUCT_FIELD || memberInfo->memberType == ZR_AST_CLASS_FIELD) &&
                memberInfo->fieldTypeName != ZR_NULL) {
                if (memberExpr->property->type == ZR_AST_TYPE &&
                    currentTypeInfo != ZR_NULL &&
                    currentTypeInfo->type == ZR_OBJECT_PROTOTYPE_TYPE_MODULE &&
                    memberResolvedTypeName != ZR_NULL) {
                    SZrString *canonicalMemberTypeName =
                            compile_expression_build_canonical_module_member_type_name(cs,
                                                                                        memberInfo->fieldTypeName,
                                                                                        memberResolvedTypeName);
                    nextTypeName = canonicalMemberTypeName != ZR_NULL ? canonicalMemberTypeName
                                                                      : memberInfo->fieldTypeName;
                } else {
                    nextTypeName = memberInfo->fieldTypeName;
                }
            } else if ((memberInfo->memberType == ZR_AST_STRUCT_METHOD ||
                        memberInfo->memberType == ZR_AST_CLASS_METHOD ||
                        memberInfo->memberType == ZR_AST_STRUCT_META_FUNCTION ||
                        memberInfo->memberType == ZR_AST_CLASS_META_FUNCTION) &&
                       memberInfo->returnTypeName != ZR_NULL) {
                nextTypeName = memberInfo->returnTypeName;
            }

            if (nextTypeName == ZR_NULL) {
                break;
            }

            currentTypeName = nextTypeName;
            nextTypeInfo = find_compiler_type_prototype(cs, currentTypeName);
            /* Only a module has members that are types. A field of an object holds a value. */
            currentIsTypeReference =
                    currentTypeInfo != ZR_NULL && currentTypeInfo->type == ZR_OBJECT_PROTOTYPE_TYPE_MODULE &&
                    nextTypeInfo != ZR_NULL && nextTypeInfo->type != ZR_OBJECT_PROTOTYPE_TYPE_MODULE;
        }
    }

    *outTypeName = currentTypeName;
    *outIsTypeReference = currentIsTypeReference;
    return currentTypeName != ZR_NULL;
}

TZrBool resolve_expression_root_type(SZrCompilerState *cs, SZrAstNode *node, SZrString **outTypeName,
                                          TZrBool *outIsTypeReference) {
    if (outTypeName == ZR_NULL || outIsTypeReference == ZR_NULL) {
        return ZR_FALSE;
    }

    *outTypeName = ZR_NULL;
    *outIsTypeReference = ZR_FALSE;
    if (cs == ZR_NULL || node == ZR_NULL) {
        return ZR_FALSE;
    }

    if (node->type == ZR_AST_IDENTIFIER_LITERAL) {
        SZrString *candidateType = node->data.identifier.name;
        SZrInferredType aliasType;
        if (candidateType != ZR_NULL && cs->currentTypeName != ZR_NULL) {
            const TZrChar *candidateText = ZrCore_String_GetNativeStringShort(candidateType);
            if (candidateText != ZR_NULL && strcmp(candidateText, "this") == 0) {
                *outTypeName = cs->currentTypeName;
                *outIsTypeReference = ZR_FALSE;
                return ZR_TRUE;
            }
        }
        SZrTypePrototypeInfo *prototype = find_compiler_type_prototype(cs, candidateType);
        if (prototype != ZR_NULL) {
            *outTypeName = candidateType;
            *outIsTypeReference = prototype->type != ZR_OBJECT_PROTOTYPE_TYPE_MODULE;
            return ZR_TRUE;
        }

        if (candidateType != ZR_NULL && cs->typeEnv != ZR_NULL) {
            SZrTypePrototypeInfo *aliasPrototype = ZR_NULL;

            ZrParser_InferredType_Init(cs->state, &aliasType, ZR_VALUE_TYPE_OBJECT);
            if (ZrParser_TypeEnvironment_LookupVariable(cs->state, cs->typeEnv, candidateType, &aliasType) &&
                aliasType.typeName != ZR_NULL &&
                !ZrCore_String_Equal(aliasType.typeName, candidateType)) {
                aliasPrototype = find_compiler_type_prototype(cs, aliasType.typeName);
            }
            if (aliasPrototype != ZR_NULL) {
                *outTypeName = aliasType.typeName;
                *outIsTypeReference = ZR_FALSE;
                ZrParser_InferredType_Free(cs->state, &aliasType);
                return ZR_TRUE;
            }
            ZrParser_InferredType_Free(cs->state, &aliasType);
        }

    }

    if (node->type == ZR_AST_PRIMARY_EXPRESSION) {
        return resolve_primary_expression_root_type(cs, &node->data.primaryExpression, outTypeName, outIsTypeReference);
    }

    *outTypeName = resolve_expression_type_name(cs, node);
    return *outTypeName != ZR_NULL;
}

SZrString *resolve_construct_target_type_name(SZrCompilerState *cs, SZrAstNode *target,
                                                     EZrObjectPrototypeType *outPrototypeType) {
    SZrString *typeName = ZR_NULL;
    TZrBool isTypeReference = ZR_FALSE;
    SZrTypePrototypeInfo *prototypeInfo = ZR_NULL;
    SZrAstNode *typeDecl = ZR_NULL;

    if (outPrototypeType != ZR_NULL) {
        *outPrototypeType = ZR_OBJECT_PROTOTYPE_TYPE_INVALID;
    }
    if (cs == ZR_NULL || target == ZR_NULL) {
        return ZR_NULL;
    }

    if (resolve_prototype_target_inference(cs, target, &prototypeInfo, &typeName)) {
        if (outPrototypeType != ZR_NULL && prototypeInfo != ZR_NULL) {
            *outPrototypeType = prototypeInfo->type;
        }
        return typeName;
    }
    if (cs->hasError) {
        return ZR_NULL;
    }

    if (target->type == ZR_AST_PROTOTYPE_REFERENCE_EXPRESSION) {
        target = target->data.prototypeReferenceExpression.target;
        if (target == ZR_NULL) {
            return ZR_NULL;
        }
    }

    if (target->type == ZR_AST_TYPE) {
        SZrInferredType inferredType;
        ZrParser_InferredType_Init(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
        if (!ZrParser_AstTypeToInferredType_Convert(cs, &target->data.type, &inferredType)) {
            ZrParser_InferredType_Free(cs->state, &inferredType);
            return ZR_NULL;
        }
        typeName = inferredType.typeName;
        if (!ensure_generic_instance_type_prototype(cs, typeName) && cs->hasError) {
            ZrParser_InferredType_Free(cs->state, &inferredType);
            return ZR_NULL;
        }
        prototypeInfo = find_compiler_type_prototype(cs, typeName);
        ZrParser_InferredType_Free(cs->state, &inferredType);
        if (prototypeInfo != ZR_NULL) {
            if (outPrototypeType != ZR_NULL) {
                *outPrototypeType = prototypeInfo->type;
            }
            return typeName;
        }
    }

    if (!resolve_expression_root_type(cs, target, &typeName, &isTypeReference) || typeName == ZR_NULL) {
        return ZR_NULL;
    }

    prototypeInfo = find_compiler_type_prototype(cs, typeName);
    if (prototypeInfo != ZR_NULL) {
        if (outPrototypeType != ZR_NULL) {
            *outPrototypeType = prototypeInfo->type;
        }
        return typeName;
    }

    typeDecl = find_type_declaration(cs, typeName);
    if (typeDecl != ZR_NULL) {
        if (outPrototypeType != ZR_NULL) {
            if (typeDecl->type == ZR_AST_STRUCT_DECLARATION) {
                *outPrototypeType = ZR_OBJECT_PROTOTYPE_TYPE_STRUCT;
            } else if (typeDecl->type == ZR_AST_CLASS_DECLARATION) {
                *outPrototypeType = ZR_OBJECT_PROTOTYPE_TYPE_CLASS;
            }
        }
        return typeName;
    }

    return ZR_NULL;
}

static TZrBool member_call_parameter_has_default_at(const SZrTypeMemberInfo *memberInfo, TZrSize index);
static TZrUInt32 member_call_min_argument_count(const SZrTypeMemberInfo *memberInfo);
static const SZrTypeValue *member_call_parameter_default_value_at(const SZrTypeMemberInfo *memberInfo, TZrSize index);
static TZrBool emit_default_constant_argument(SZrCompilerState *cs,
                                              TZrUInt32 targetSlot,
                                              const SZrTypeValue *defaultValue);

TZrBool compiler_match_constructor_arguments(SZrCompilerState *cs,
                                             SZrString *typeName,
                                             SZrAstNodeArray *arguments,
                                             SZrArray *argumentMarkers,
                                             SZrFileRange location,
                                             SZrAstNodeArray **outArguments,
                                             TZrUInt32 *outConstructor) {
    const SZrTypeMemberInfo *constructor;
    SZrAstNodeArray *parameters;
    SZrFunctionCall call;
    TZrSize constructorCount;
    TZrBool isAmbiguous;

    *outArguments = arguments;
    *outConstructor = 0u;
    memset(&call, 0, sizeof(call));
    call.args = arguments;
    call.argumentMarkers = argumentMarkers;
    constructor = type_inference_call_constructor(cs, typeName, &call, &constructorCount, &isAmbiguous);
    if (cs->hasError) {
        return ZR_FALSE;
    }
    if (constructor == ZR_NULL && constructorCount > 0u) {
        ZrParser_Compiler_Error(cs,
                                isAmbiguous ? "Several constructors take these arguments equally well"
                                            : "No constructor takes these arguments",
                                location);
        return ZR_FALSE;
    }
    if (constructor != ZR_NULL) {
        *outConstructor = constructor->declarationOrder;
    }
    constructor = find_compiler_type_constructor_member(cs, typeName, *outConstructor);
    parameters = constructor != ZR_NULL ? type_inference_member_parameter_list(constructor->declarationNode) : ZR_NULL;
    if (constructor != ZR_NULL &&
        !compiler_validate_call_argument_passing_contract(
                cs, &constructor->parameterPassingModes, parameters, &constructor->parameterNames, &call)) {
        return ZR_FALSE;
    }
    if (parameters == ZR_NULL) {
        /* An imported constructor has no declaration here, only the metadata of its parameters. */
        const TZrSize count = arguments != ZR_NULL ? arguments->count : 0U;

        if (constructor != ZR_NULL && constructor->parameterHasDefaultValues.length > 0U &&
            constructor->parameterCount == constructor->parameterHasDefaultValues.length &&
            ((count > constructor->parameterCount && !constructor->hasRestParameter) ||
             count < member_call_min_argument_count(constructor))) {
            ZrParser_Compiler_Error(cs, "Wrong number of constructor arguments", location);
            return ZR_FALSE;
        }
        return ZR_TRUE;
    }
    *outArguments =
            compiler_match_member_arguments(cs, &call, parameters, constructor->hasRestParameter, location);
    if (cs->hasError && *outArguments != arguments) {
        ZrParser_AstNodeArray_Free(cs->state, *outArguments);
        *outArguments = arguments;
    }
    return (TZrBool)!cs->hasError;
}

TZrBool emit_missing_constructor_defaults(SZrCompilerState *cs,
                                          SZrString *typeName,
                                          TZrUInt32 constructorOrder,
                                          TZrUInt32 receiverSlot,
                                          TZrUInt32 *argCount) {
    const SZrTypeMemberInfo *constructor = find_compiler_type_constructor_member(cs, typeName, constructorOrder);

    while (constructor != ZR_NULL && constructor->declarationNode == ZR_NULL &&
           member_call_parameter_has_default_at(constructor, *argCount - 1U)) {
        if (!emit_default_constant_argument(cs,
                                            receiverSlot + *argCount,
                                            member_call_parameter_default_value_at(constructor, *argCount - 1U))) {
            return ZR_FALSE;
        }
        (*argCount)++;
    }
    return ZR_TRUE;
}

static TZrBool emit_hidden_constructor_call(SZrCompilerState *cs,
                                            TZrUInt32 instanceSlot,
                                            SZrAstNodeArray *constructorArgs,
                                            SZrString *typeName,
                                            TZrUInt32 constructorOrder,
                                            TZrBool splitStructValueResult,
                                            TZrBool preferConstructorResult,
                                            TZrUInt32 *outResultSlot,
                                            SZrFileRange location) {
    TZrUInt32 functionSlot;
    TZrUInt32 receiverSlot;
    TZrUInt32 resultSlot = instanceSlot;
    TZrUInt32 argCount = 1;
    TZrBool syncStructReceiver = ZR_FALSE;
    TZrBool constructorReturnsReceiver = ZR_FALSE;
    const SZrTypeMemberInfo *constructorMemberInfo;

    if (outResultSlot != ZR_NULL) {
        *outResultSlot = instanceSlot;
    }
    if (cs == ZR_NULL || cs->hasError || typeName == ZR_NULL ||
        (constructorMemberInfo = find_compiler_type_constructor_member(cs, typeName, constructorOrder)) == ZR_NULL) {
        return ZR_TRUE;
    }
    constructorReturnsReceiver =
            constructorMemberInfo != ZR_NULL &&
            !preferConstructorResult;

    {
        SZrTypePrototypeInfo *prototypeInfo = find_compiler_type_prototype(cs, typeName);
        if (prototypeInfo != ZR_NULL) {
            syncStructReceiver =
                    constructorReturnsReceiver &&
                    prototypeInfo->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT;
        } else {
            SZrAstNode *typeDecl = find_type_declaration(cs, typeName);
            syncStructReceiver =
                    constructorReturnsReceiver &&
                    typeDecl != ZR_NULL &&
                    typeDecl->type == ZR_AST_STRUCT_DECLARATION;
        }
    }

    functionSlot = allocate_stack_slot(cs);
    if (constructorMemberInfo != ZR_NULL &&
        constructorMemberInfo->compiledFunction != ZR_NULL &&
        constructorMemberInfo->compiledFunction->closureValueLength == 0u) {
        if (!emit_member_function_constant_to_slot(cs, functionSlot, constructorMemberInfo, location)) {
            return ZR_FALSE;
        }
    } else {
        TZrUInt32 constructorMemberId;
        SZrString *constructorName = compiler_constructor_runtime_name(cs, typeName, constructorOrder);
        constructorMemberId = constructorName != ZR_NULL ? compiler_get_or_add_member_entry(cs, constructorName)
                                                         : ZR_PARSER_MEMBER_ID_NONE;
        if (constructorMemberId == ZR_PARSER_MEMBER_ID_NONE) {
            return ZR_FALSE;
        }
        emit_instruction(cs,
                         create_instruction_2(ZR_INSTRUCTION_ENUM(GET_MEMBER),
                                              (TZrUInt16)functionSlot,
                                              (TZrUInt16)instanceSlot,
                                              (TZrUInt16)constructorMemberId));
    }

    receiverSlot = allocate_stack_slot(cs);
    if (syncStructReceiver && !note_inline_struct_result_slot(cs, receiverSlot, typeName)) {
        return ZR_FALSE;
    }
    emit_instruction(cs,
                     create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                          (TZrUInt16)receiverSlot,
                                          (TZrInt32)instanceSlot));

    if (constructorArgs != ZR_NULL) {
        if (!compile_constructor_arguments(cs, typeName, constructorOrder, constructorArgs, receiverSlot)) {
            return ZR_FALSE;
        }
        argCount += (TZrUInt32)constructorArgs->count;
    }
    if (!emit_missing_constructor_defaults(cs, typeName, constructorOrder, receiverSlot, &argCount)) {
        return ZR_FALSE;
    }

    emit_instruction(cs,
                     create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_CALL),
                                          (TZrUInt16)functionSlot,
                                          (TZrUInt16)functionSlot,
                                          (TZrUInt16)argCount));
    if (syncStructReceiver) {
        /* Struct value construction keeps the object seed separate from the inline result slot. */
        if (splitStructValueResult) {
            resultSlot = allocate_stack_slot(cs);
            if (!note_inline_struct_result_slot(cs, resultSlot, typeName)) {
                return ZR_FALSE;
            }
        }
        emit_instruction(cs,
                         create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                              (TZrUInt16)resultSlot,
                                              (TZrInt32)receiverSlot));
    } else {
        emit_instruction(cs,
                         create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                              (TZrUInt16)resultSlot,
                                              (TZrInt32)(constructorReturnsReceiver ? receiverSlot : functionSlot)));
    }
    collapse_stack_to_slot(cs, resultSlot);
    if (outResultSlot != ZR_NULL) {
        *outResultSlot = resultSlot;
    }
    if (cs->hasError) {
        ZrParser_Compiler_Error(cs, "Failed to invoke prototype constructor", location);
        return ZR_FALSE;
    }
    return ZR_TRUE;
}

/* The number of fields of an instance, including those of its base classes. */
static TZrInt32 construct_instance_field_count(SZrCompilerState *cs, SZrString *typeName) {
    TZrInt32 count = 0;

    for (TZrUInt32 depth = 0u; typeName != ZR_NULL && depth < ZR_PARSER_RECURSIVE_MEMBER_LOOKUP_MAX_DEPTH; depth++) {
        const SZrTypePrototypeInfo *info = find_compiler_type_prototype(cs, typeName);

        if (info == ZR_NULL) {
            break;
        }
        for (TZrSize index = 0u; index < info->members.length; index++) {
            const SZrTypeMemberInfo *member =
                    (const SZrTypeMemberInfo *)ZrCore_Array_Get((SZrArray *)&info->members, index);

            if (member != ZR_NULL && !member->isStatic &&
                (member->memberType == ZR_AST_CLASS_FIELD || member->memberType == ZR_AST_STRUCT_FIELD)) {
                count++;
            }
        }
        typeName = info->extendsTypeName;
    }
    return count;
}

static TZrBool emit_construct_seed_instance(SZrCompilerState *cs,
                                            SZrString *typeName,
                                            TZrUInt32 destSlot,
                                            EZrObjectPrototypeType prototypeType,
                                            TZrUInt32 typeNameConstantIndex,
                                            SZrFileRange location) {
    if (cs == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    emit_instruction(cs,
                     create_instruction_1(ZR_INSTRUCTION_ENUM(CREATE_OBJECT),
                                          (TZrUInt16)destSlot,
                                          construct_instance_field_count(cs, typeName)));

    if (prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT) {
        emit_instruction(cs,
                         create_instruction_2(ZR_INSTRUCTION_ENUM(TO_STRUCT),
                                              (TZrUInt16)destSlot,
                                              (TZrUInt16)destSlot,
                                              (TZrUInt16)typeNameConstantIndex));
        return ZR_TRUE;
    }

    if (prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_CLASS) {
        emit_instruction(cs,
                         create_instruction_2(ZR_INSTRUCTION_ENUM(TO_OBJECT),
                                              (TZrUInt16)destSlot,
                                              (TZrUInt16)destSlot,
                                              (TZrUInt16)typeNameConstantIndex));
        return ZR_TRUE;
    }

    if (prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_ENUM) {
        ZrParser_Compiler_Error(cs, "Enum construction is not implemented yet", location);
    } else {
        ZrParser_Compiler_Error(cs, "Unsupported construct target prototype kind", location);
    }
    return ZR_FALSE;
}

TZrUInt32 emit_shorthand_constructor_instance(SZrCompilerState *cs, const TZrChar *op, SZrString *typeName,
                                              SZrAstNodeArray *constructorArgs, SZrArray *argumentMarkers,
                                              SZrFileRange location) {
    TZrUInt32 destSlot;
    TZrUInt32 resultSlot;
    SZrTypePrototypeInfo *prototypeInfo;
    SZrAstNode *typeDecl = ZR_NULL;
    EZrObjectPrototypeType prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_INVALID;
    TZrBool allowValueConstruction = ZR_FALSE;
    TZrBool allowBoxedConstruction = ZR_FALSE;
    TZrBool splitStructValueResult = ZR_FALSE;
    TZrBool preferConstructorResult = ZR_FALSE;
    TZrBool isResourceConstruction = ZR_FALSE;
    SZrTypeValue typeNameValue;
    TZrUInt32 typeNameConstantIndex;
    SZrAstNodeArray *matchedArgs;
    TZrUInt32 constructorOrder;
    TZrBool constructed;

    if (cs == ZR_NULL || op == ZR_NULL || typeName == ZR_NULL) {
        return ZR_PARSER_SLOT_NONE;
    }

    prototypeInfo = find_compiler_type_prototype(cs, typeName);
    if (prototypeInfo != ZR_NULL) {
        prototypeType = prototypeInfo->type;
        allowValueConstruction = prototypeInfo->allowValueConstruction;
        allowBoxedConstruction = prototypeInfo->allowBoxedConstruction;
        isResourceConstruction =
                (prototypeInfo->modifierFlags & ZR_DECLARATION_MODIFIER_RESOURCE) != 0;
    } else {
        typeDecl = find_type_declaration(cs, typeName);
        if (typeDecl != ZR_NULL) {
            if (typeDecl->type == ZR_AST_STRUCT_DECLARATION) {
                prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_STRUCT;
            } else if (typeDecl->type == ZR_AST_CLASS_DECLARATION) {
                prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_CLASS;
                isResourceConstruction =
                        (typeDecl->data.classDeclaration.modifierFlags &
                         ZR_DECLARATION_MODIFIER_RESOURCE) != 0;
            }
        }
        allowValueConstruction = prototypeType != ZR_OBJECT_PROTOTYPE_TYPE_INVALID &&
                                 prototypeType != ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE &&
                                 prototypeType != ZR_OBJECT_PROTOTYPE_TYPE_MODULE &&
                                 (typeDecl == ZR_NULL || typeDecl->type != ZR_AST_CLASS_DECLARATION ||
                                  (typeDecl->data.classDeclaration.modifierFlags & ZR_DECLARATION_MODIFIER_ABSTRACT) == 0);
        allowBoxedConstruction = allowValueConstruction;
    }

    if (prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_INVALID ||
        prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE ||
        prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_MODULE) {
        ZrParser_Compiler_Error(cs, "Construct target must resolve to a registered constructible prototype", location);
        return ZR_PARSER_SLOT_NONE;
    }

    if (strcmp(op, "$") == 0 && !allowValueConstruction) {
        ZrParser_Compiler_Error(cs, "Prototype does not allow value construction", location);
        return ZR_PARSER_SLOT_NONE;
    }

    if (strcmp(op, "new") == 0 && !allowBoxedConstruction) {
        if (prototypeInfo != ZR_NULL &&
            (prototypeInfo->modifierFlags & ZR_DECLARATION_MODIFIER_ABSTRACT) != 0) {
            ZrParser_Compiler_Error(cs, "Abstract classes cannot be constructed", location);
        } else if (typeDecl != ZR_NULL && typeDecl->type == ZR_AST_CLASS_DECLARATION &&
                   (typeDecl->data.classDeclaration.modifierFlags & ZR_DECLARATION_MODIFIER_ABSTRACT) != 0) {
            ZrParser_Compiler_Error(cs, "Abstract classes cannot be constructed", location);
        } else {
            ZrParser_Compiler_Error(cs, "Prototype does not allow boxed construction", location);
        }
        return ZR_PARSER_SLOT_NONE;
    }

    destSlot = allocate_stack_slot(cs);
    SZrString *runtimeName = typeName;
    if (prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_CLASS && prototypeInfo != ZR_NULL &&
        prototypeInfo->importModuleName != ZR_NULL) {
        /* The local name can be another one: `let { Local: Exported } = import("lib")`. */
        SZrString *qualified = compile_expression_build_qualified_module_member_type_name(
                cs, prototypeInfo->importModuleName, prototypeInfo->name);
        runtimeName = qualified != ZR_NULL ? qualified : prototypeInfo->name;
    }
    ZrCore_Value_InitAsRawObject(cs->state, &typeNameValue, ZR_CAST_RAW_OBJECT_AS_SUPER(runtimeName));
    typeNameValue.type = ZR_VALUE_TYPE_STRING;
    typeNameConstantIndex = add_constant(cs, &typeNameValue);

    if (prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_ENUM) {
        if (constructorArgs == ZR_NULL || constructorArgs->count != 1) {
            ZrParser_Compiler_Error(cs, "Enum construction requires exactly one underlying value argument", location);
            return ZR_PARSER_SLOT_NONE;
        }

        if (compile_expression_into_slot(cs, constructorArgs->nodes[0], destSlot) == ZR_PARSER_SLOT_NONE) {
            return ZR_PARSER_SLOT_NONE;
        }

        emit_instruction(cs,
                         create_instruction_2(ZR_INSTRUCTION_ENUM(TO_OBJECT),
                                              (TZrUInt16)destSlot,
                                              (TZrUInt16)destSlot,
                                              (TZrUInt16)typeNameConstantIndex));
        collapse_stack_to_slot(cs, destSlot);
        return destSlot;
    }

    if (!emit_construct_seed_instance(cs, typeName, destSlot, prototypeType, typeNameConstantIndex, location)) {
        return ZR_PARSER_SLOT_NONE;
    }
    if (isResourceConstruction && strcmp(op, "new") == 0) {
        emit_instruction(cs,
                         create_instruction_0(
                                 ZR_INSTRUCTION_ENUM(MARK_TO_BE_CLOSED),
                                 (TZrUInt16)destSlot));
    }

    splitStructValueResult = strcmp(op, "$") == 0 && prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT;
    preferConstructorResult =
            prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT &&
            prototypeInfo != ZR_NULL &&
            prototypeInfo->isNativeRuntime;
    resultSlot = destSlot;
    if (!compiler_match_constructor_arguments(
                cs, typeName, constructorArgs, argumentMarkers, location, &matchedArgs, &constructorOrder)) {
        return ZR_PARSER_SLOT_NONE;
    }
    constructed = emit_hidden_constructor_call(cs,
                                               destSlot,
                                               matchedArgs,
                                               typeName,
                                               constructorOrder,
                                               splitStructValueResult,
                                               preferConstructorResult,
                                               &resultSlot,
                                               location);
    if (matchedArgs != constructorArgs) {
        ZrParser_AstNodeArray_Free(cs->state, matchedArgs);
    }
    if (!constructed) {
        return ZR_PARSER_SLOT_NONE;
    }

    if (splitStructValueResult && resultSlot == destSlot) {
        resultSlot = allocate_stack_slot(cs);
        if (!note_inline_struct_result_slot(cs, resultSlot, typeName)) {
            return ZR_PARSER_SLOT_NONE;
        }
        emit_instruction(cs,
                         create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                              (TZrUInt16)resultSlot,
                                              (TZrInt32)destSlot));
    }

    collapse_stack_to_slot(cs, resultSlot);
    return resultSlot;
}

SZrTypeMemberInfo *find_hidden_property_accessor_member(
        SZrCompilerState *cs,
        SZrString *typeName,
        SZrString *propertyName,
        EZrPropertyAccessorRole expectedRole) {
    SZrTypeMemberInfo *propertyMember;

    if (cs == ZR_NULL || typeName == ZR_NULL || propertyName == ZR_NULL ||
        expectedRole == ZR_PROPERTY_ACCESSOR_ROLE_NONE) {
        return ZR_NULL;
    }

    propertyMember = find_compiler_type_member(cs, typeName, propertyName);
    if (propertyMember != ZR_NULL &&
        propertyMember->memberType == ZR_AST_PROPERTY_DECLARATION &&
        propertyMember->accessorRole == ZR_PROPERTY_ACCESSOR_ROLE_NONE) {
        TZrSymbolId accessorSymbolId = expectedRole == ZR_PROPERTY_ACCESSOR_ROLE_GET
                                               ? propertyMember->getterAccessorSymbolId
                                               : (expectedRole == ZR_PROPERTY_ACCESSOR_ROLE_SET
                                                          ? propertyMember->setterAccessorSymbolId
                                                          : propertyMember->initAccessorSymbolId);
        SZrString *ownerTypeName = propertyMember->ownerTypeName != ZR_NULL
                                           ? propertyMember->ownerTypeName
                                           : typeName;
        SZrTypePrototypeInfo *ownerPrototype =
                find_compiler_type_prototype(cs, ownerTypeName);

        if (ownerPrototype == ZR_NULL) {
            return ZR_NULL;
        }
        if (accessorSymbolId != ZR_SEMANTIC_ID_INVALID) {
            for (TZrSize index = 0U; index < ownerPrototype->members.length; index++) {
                SZrTypeMemberInfo *candidate = (SZrTypeMemberInfo *)ZrCore_Array_Get(
                        &ownerPrototype->members, index);
                if (candidate != ZR_NULL && candidate->symbolId == accessorSymbolId &&
                    candidate->propertySymbolId == propertyMember->propertySymbolId) {
                    return candidate;
                }
            }
        }

        /* Imported source prototypes may remap SymbolIds but preserve property identity. */
        for (TZrSize index = 0U; index < ownerPrototype->members.length; index++) {
            SZrTypeMemberInfo *candidate = (SZrTypeMemberInfo *)ZrCore_Array_Get(
                    &ownerPrototype->members, index);
            if (candidate != ZR_NULL &&
                candidate->accessorRole == expectedRole &&
                candidate->propertyIdentity == propertyMember->propertyIdentity) {
                return candidate;
            }
        }
        return ZR_NULL;
    }

    /* Imported legacy/native descriptors do not yet carry PropertySymbol links. */
    SZrString *accessorName = create_hidden_property_accessor_name(
            cs,
            propertyName,
            expectedRole != ZR_PROPERTY_ACCESSOR_ROLE_GET);
    if (accessorName == ZR_NULL) {
        return ZR_NULL;
    }

    {
        SZrTypeMemberInfo *legacyAccessor =
                find_compiler_type_member_including_property_accessors(
                        cs, typeName, accessorName);

        if (legacyAccessor == ZR_NULL ||
            legacyAccessor->declarationNode != ZR_NULL ||
            legacyAccessor->accessorRole != expectedRole) {
            return ZR_NULL;
        }
        return legacyAccessor;
    }
}

TZrBool can_use_property_accessor(TZrBool rootIsTypeReference, SZrTypeMemberInfo *accessorMember) {
    if (accessorMember == ZR_NULL) {
        return ZR_FALSE;
    }

    if (rootIsTypeReference && !accessorMember->isStatic) {
        return ZR_FALSE;
    }

    return ZR_TRUE;
}

static TZrBool member_call_requires_bound_receiver(const SZrTypeMemberInfo *memberInfo) {
    if (memberInfo == ZR_NULL || memberInfo->isStatic) {
        return ZR_FALSE;
    }

    return memberInfo->memberType == ZR_AST_STRUCT_METHOD || memberInfo->memberType == ZR_AST_CLASS_METHOD;
}

static TZrBool type_name_is_function(SZrString *typeName) {
    const TZrChar *name = typeName != ZR_NULL ? ZrCore_String_GetNativeString(typeName) : ZR_NULL;

    return (TZrBool)(name != ZR_NULL && name[0] == 'f' && name[1] == 'n' && name[2] == '(');
}

static SZrString *primary_member_chain_recover_index_element_type(
        SZrCompilerState *cs,
        SZrAstNode *primaryNode,
        const SZrAstNodeArray *members,
        TZrSize memberIndex) {
    SZrAstNode prefixNode;
    SZrAstNodeArray prefixMembers;
    SZrInferredType prefixType;
    SZrString *typeName = ZR_NULL;

    if (primaryNode == ZR_NULL || primaryNode->type != ZR_AST_PRIMARY_EXPRESSION ||
        members == ZR_NULL || memberIndex >= members->count) {
        return ZR_NULL;
    }

    /* Reuse the inference for `var element = array[index]`, without compiling
     * or evaluating the prefix again. Inline values retain their own path. */
    prefixNode = *primaryNode;
    prefixMembers = *members;
    prefixMembers.count = memberIndex + 1u;
    prefixNode.data.primaryExpression.members = &prefixMembers;
    ZrParser_InferredType_Init(cs->state, &prefixType, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_PrimaryExpressionType_Infer(cs, &prefixNode, &prefixType) &&
        !compiler_find_inline_type_layout_for_inferred(
                cs, &prefixType, ZR_NULL, ZR_NULL, ZR_NULL)) {
        SZrString *inferredName = get_type_name_from_inferred_type(cs, &prefixType);
        /* Registered prototypes exclude modules; do not recover R7 values. A function is called with its type. */
        if (inferredName != ZR_NULL &&
            ((type_name_is_registered_prototype(cs, inferredName) &&
              !type_name_is_inline_struct_or_union_prototype(cs, inferredName)) ||
             (type_name_is_function(inferredName) && !prefixType.isNullable))) {
            typeName = inferredName;
        }
    }
    ZrParser_InferredType_Free(cs->state, &prefixType);
    return typeName;
}

static TZrBool primary_member_chain_calls_method_on(const SZrAstNodeArray *members, TZrSize memberIndex) {
    return (TZrBool)(memberIndex + 2u < members->count &&
                     members->nodes[memberIndex + 1u] != ZR_NULL && members->nodes[memberIndex + 2u] != ZR_NULL &&
                     members->nodes[memberIndex + 1u]->type == ZR_AST_MEMBER_EXPRESSION &&
                     !members->nodes[memberIndex + 1u]->data.memberExpression.computed &&
                     members->nodes[memberIndex + 2u]->type == ZR_AST_FUNCTION_CALL);
}

/* The name of the struct type that array[index] gives when a method is called later in the chain. The receiver of
 * the method needs struct storage. Reading only fields does not, and then the result is null. */
/* Whether the struct fields after members[memberIndex] lead to a property, which needs the struct as a receiver. */
static TZrBool primary_member_chain_reads_struct_property(SZrCompilerState *cs,
                                                          SZrString *typeName,
                                                          const SZrAstNodeArray *members,
                                                          TZrSize memberIndex) {
    for (TZrSize index = memberIndex + 1u; index < members->count; index++) {
        const SZrAstNode *node = members->nodes[index];
        const SZrTypeMemberInfo *member;

        if (node == ZR_NULL || node->type != ZR_AST_MEMBER_EXPRESSION || node->data.memberExpression.computed ||
            node->data.memberExpression.property == ZR_NULL ||
            node->data.memberExpression.property->type != ZR_AST_IDENTIFIER_LITERAL) {
            return ZR_FALSE;
        }
        member = find_compiler_type_member(
                cs, typeName, node->data.memberExpression.property->data.identifier.name);
        if (member != ZR_NULL && member->memberType == ZR_AST_PROPERTY_DECLARATION) {
            return ZR_TRUE;
        }
        if (member == ZR_NULL || member->memberType != ZR_AST_STRUCT_FIELD ||
            !type_name_is_inline_struct_or_union_prototype(cs, member->fieldTypeName)) {
            return ZR_FALSE;
        }
        typeName = member->fieldTypeName;
    }
    return ZR_FALSE;
}

static SZrString *primary_member_chain_index_struct_receiver_type(SZrCompilerState *cs,
                                                                  SZrAstNode *primaryNode,
                                                                  const SZrAstNodeArray *members,
                                                                  TZrSize memberIndex) {
    SZrAstNode prefixNode;
    SZrAstNodeArray prefixMembers;
    SZrInferredType prefixType;
    SZrString *typeName = ZR_NULL;
    TZrBool callsMethod = ZR_FALSE;

    for (TZrSize index = memberIndex + 1u; index < members->count && !callsMethod; index++) {
        callsMethod = (TZrBool)(members->nodes[index] != ZR_NULL &&
                                members->nodes[index]->type == ZR_AST_FUNCTION_CALL);
    }
    if (memberIndex + 1u >= members->count || primaryNode == ZR_NULL ||
        primaryNode->type != ZR_AST_PRIMARY_EXPRESSION) {
        return ZR_NULL;
    }
    prefixNode = *primaryNode;
    prefixMembers = *members;
    prefixMembers.count = memberIndex + 1u;
    prefixNode.data.primaryExpression.members = &prefixMembers;
    ZrParser_InferredType_Init(cs->state, &prefixType, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_PrimaryExpressionType_Infer(cs, &prefixNode, &prefixType) && !prefixType.isNullable &&
        compiler_find_inline_type_layout_for_inferred(cs, &prefixType, ZR_NULL, ZR_NULL, ZR_NULL)) {
        SZrString *inferredName = get_type_name_from_inferred_type(cs, &prefixType);

        if (inferredName != ZR_NULL && type_name_is_inline_struct_or_union_prototype(cs, inferredName) &&
            (callsMethod || primary_member_chain_reads_struct_property(cs, inferredName, members, memberIndex))) {
            typeName = inferredName;
        }
    }
    ZrParser_InferredType_Free(cs->state, &prefixType);
    return typeName;
}

static TZrUInt32 primary_member_chain_direct_local_slot(SZrCompilerState *cs, SZrAstNode *propertyNode) {
    if (cs == ZR_NULL || propertyNode == ZR_NULL || propertyNode->type != ZR_AST_IDENTIFIER_LITERAL ||
        propertyNode->data.identifier.name == ZR_NULL) {
        return ZR_PARSER_SLOT_NONE;
    }

    return find_local_var_with_context(
            cs,
            propertyNode->data.identifier.name,
            propertyNode->data.identifier.syntaxContext);
}

static TZrUInt32 nullable_struct_variable_slot(SZrCompilerState *cs, SZrAstNode *propertyNode) {
    TZrUInt32 slot = primary_member_chain_direct_local_slot(cs, propertyNode);
    SZrInferredType type;

    if (slot != ZR_PARSER_SLOT_NONE) {
        ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
        if (!ZrParser_ExpressionType_Infer(cs, propertyNode, &type) || !compiler_type_is_nullable_struct(cs, &type)) {
            slot = ZR_PARSER_SLOT_NONE;
        }
        ZrParser_InferredType_Free(cs->state, &type);
    }
    return slot;
}

static TZrBool stage_pending_receiver_binding(SZrCompilerState *cs,
                                               TZrUInt32 receiverSourceSlot,
                                               TZrUInt32 receiverTargetSlot,
                                               EZrOwnershipQualifier receiverOwnershipQualifier,
                                               SZrFileRange sourceRange,
                                               TZrUInt32 *outReceiverSlot) {
    TZrUInt32 receiverSlot;

    if (cs == ZR_NULL || outReceiverSlot == ZR_NULL || cs->hasError ||
        receiverSourceSlot == ZR_PARSER_SLOT_NONE ||
        receiverTargetSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_FALSE;
    }

    receiverSlot = receiverTargetSlot;
    if (cs->stackSlotCount <= (TZrSize)receiverSlot) {
        cs->stackSlotCount = (TZrSize)receiverSlot + 1u;
        if (cs->maxStackSlotCount < cs->stackSlotCount) {
            cs->maxStackSlotCount = cs->stackSlotCount;
        }
    }
    if (receiverOwnershipQualifier == ZR_OWNERSHIP_QUALIFIER_UNIQUE ||
        receiverOwnershipQualifier == ZR_OWNERSHIP_QUALIFIER_SHARED) {
        emit_instruction(cs,
                         create_instruction_2(ZR_INSTRUCTION_ENUM(OWN_VIEW_SHARED),
                                              (TZrUInt16)receiverSlot,
                                              (TZrUInt16)receiverSourceSlot,
                                              0));
    } else {
        emit_instruction(cs,
                         create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                              (TZrUInt16)receiverSlot,
                                              (TZrInt32)receiverSourceSlot));
    }
    if (cs->hasError) {
        return ZR_FALSE;
    }
    if (!compiler_semantic_ir_transfer_expression_result(
                cs,
                receiverSourceSlot,
                receiverSlot,
                sourceRange)) {
        return ZR_FALSE;
    }

    *outReceiverSlot = receiverSlot;
    return ZR_TRUE;
}

static TZrBool bind_pending_readonly_receiver_alias(
        SZrCompilerState *cs,
        TZrUInt32 receiverSourceSlot,
        TZrUInt32 receiverTargetSlot,
        TZrUInt32 *outReceiverSlot) {
    if (cs == ZR_NULL || outReceiverSlot == ZR_NULL || cs->hasError ||
        receiverSourceSlot == ZR_PARSER_SLOT_NONE ||
        receiverTargetSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_FALSE;
    }
    if (cs->stackSlotCount <= (TZrSize)receiverTargetSlot) {
        cs->stackSlotCount = (TZrSize)receiverTargetSlot + 1u;
        if (cs->maxStackSlotCount < cs->stackSlotCount) {
            cs->maxStackSlotCount = cs->stackSlotCount;
        }
    }
    if (!compiler_register_stack_slot_inline_receiver_argument_alias(
                cs, receiverTargetSlot, receiverSourceSlot)) {
        return ZR_FALSE;
    }
    *outReceiverSlot = receiverTargetSlot;
    return ZR_TRUE;
}

static TZrBool emit_argument_conversion_if_needed(SZrCompilerState *cs,
                                                  SZrAstNode *argNode,
                                                  TZrUInt32 argSlot,
                                                  const SZrInferredType *expectedType) {
    SZrInferredType actualType;
    EZrInstructionCode conversionOpcode;
    TZrBool keepsNull;

    if (cs == ZR_NULL || argNode == ZR_NULL || expectedType == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(cs->state, &actualType, ZR_VALUE_TYPE_OBJECT);
    if (!ZrParser_ExpressionType_Infer(cs, argNode, &actualType)) {
        ZrParser_InferredType_Free(cs->state, &actualType);
        return ZR_FALSE;
    }

    conversionOpcode = ZrParser_InferredType_GetConversionOpcode(&actualType, expectedType);
    keepsNull = conversion_keeps_null(&actualType, expectedType);
    ZrParser_InferredType_Free(cs->state, &actualType);
    if (conversionOpcode == ZR_INSTRUCTION_ENUM(ENUM_MAX)) {
        return ZR_TRUE;
    }

    emit_value_conversion(cs, argSlot, argSlot, conversionOpcode, keepsNull);
    return ZR_TRUE;
}

/* Compiles a value for a place of a known type: an int for a float becomes a float. */
TZrUInt32 compile_value_of_type_into_slot(SZrCompilerState *cs,
                                          SZrAstNode *value,
                                          TZrUInt32 targetSlot,
                                          const SZrInferredType *targetType,
                                          TZrBool checkType) {
    EZrInstructionCode conversionOpcode = ZR_INSTRUCTION_ENUM(ENUM_MAX);
    TZrBool keepsNull = ZR_FALSE;
    TZrUInt32 valueSlot;

    if (targetType != ZR_NULL) {
        SZrInferredType valueType;

        ZrParser_InferredType_Init(cs->state, &valueType, ZR_VALUE_TYPE_OBJECT);
        if (!ZrParser_ExpressionType_Infer(cs, value, &valueType) ||
            (checkType && !ZrParser_TypeCompatibility_Check(cs, &valueType, targetType, value->location))) {
            ZrParser_InferredType_Free(cs->state, &valueType);
            return ZR_PARSER_SLOT_NONE;
        }
        conversionOpcode = type_inference_set_target_and_select_conversion(value, &valueType, targetType);
        if (!ZR_VALUE_IS_TYPE_NUMBER(valueType.baseType) || !ZR_VALUE_IS_TYPE_NUMBER(targetType->baseType) ||
            (valueType.isNullable && !targetType->isNullable)) {
            conversionOpcode = ZR_INSTRUCTION_ENUM(ENUM_MAX);
        }
        keepsNull = conversion_keeps_null(&valueType, targetType);
        ZrParser_InferredType_Free(cs->state, &valueType);
    }
    valueSlot = compile_expression_into_slot(cs, value, targetSlot);
    if (valueSlot != ZR_PARSER_SLOT_NONE && !cs->hasError && conversionOpcode != ZR_INSTRUCTION_ENUM(ENUM_MAX)) {
        emit_value_conversion(cs, targetSlot, valueSlot, conversionOpcode, keepsNull);
        valueSlot = targetSlot;
    }
    return cs->hasError ? ZR_PARSER_SLOT_NONE : valueSlot;
}

/* Members of another module have no declaration. The importer keeps how their parameters are passed. */
typedef struct SZrCallParameterForms {
    const SZrAstNodeArray *declared;
    const SZrArray *imported; /* EZrParameterSourcePassingForm */
    /* A function value has only its type. */
    const SZrArray *types; /* SZrInferredType */
    const SZrArray *modes; /* EZrParameterPassingMode */
} SZrCallParameterForms;

static EZrParameterSourcePassingForm call_parameter_source_form(SZrCallParameterForms forms, TZrSize index) {
    if (forms.declared != ZR_NULL) {
        const SZrAstNode *node = index < forms.declared->count ? forms.declared->nodes[index] : ZR_NULL;

        return node != ZR_NULL && node->type == ZR_AST_PARAMETER ? node->data.parameter.sourcePassingForm
                                                                 : ZR_PARAMETER_SOURCE_VALUE;
    }
    if (forms.imported != ZR_NULL && index < forms.imported->length) {
        return *(const EZrParameterSourcePassingForm *)ZrCore_Array_Get((SZrArray *)forms.imported, index);
    }
    if (forms.types != ZR_NULL && forms.modes != ZR_NULL && index < forms.types->length && index < forms.modes->length) {
        return ZrParser_InferredType_ParameterForm(
                (const SZrInferredType *)ZrCore_Array_Get((SZrArray *)forms.types, index),
                *(const EZrParameterPassingMode *)ZrCore_Array_Get((SZrArray *)forms.modes, index));
    }
    return ZR_PARAMETER_SOURCE_VALUE;
}

static TZrBool note_argument_stack_slot_type(SZrCompilerState *cs,
                                              TZrUInt32 argSlot,
                                              const SZrInferredType *expectedType,
                                              EZrParameterSourcePassingForm sourcePassingForm,
                                              TZrBool markReadonlyAggregate) {
    if (expectedType == ZR_NULL) {
        return ZR_TRUE;
    }

    if (!compiler_register_stack_slot_type_hint(cs, argSlot, expectedType)) {
        return ZR_FALSE;
    }
    if (!markReadonlyAggregate ||
        (sourcePassingForm != ZR_PARAMETER_SOURCE_IN &&
        sourcePassingForm != ZR_PARAMETER_SOURCE_REF_READONLY &&
        sourcePassingForm != ZR_PARAMETER_SOURCE_SCOPED_REF_READONLY) ||
        !compiler_find_inline_type_layout_for_inferred(
                cs, expectedType, ZR_NULL, ZR_NULL, ZR_NULL)) {
        return ZR_TRUE;
    }
    return compiler_register_stack_slot_readonly_aggregate_argument(
            cs, argSlot);
}

static TZrBool note_call_result_stack_slot_type(SZrCompilerState *cs,
                                                TZrUInt32 resultSlot,
                                                const SZrInferredType *returnType) {
    if (returnType == ZR_NULL) {
        return ZR_TRUE;
    }
    if (!compiler_find_inline_type_layout_for_inferred(cs, returnType, ZR_NULL, ZR_NULL, ZR_NULL)) {
        /* The slot may have staged a struct receiver. It holds the result now. */
        compiler_forget_stack_slot_struct_type_hint(cs, resultSlot);
        return ZR_TRUE;
    }

    return compiler_register_stack_slot_type_hint(cs, resultSlot, returnType);
}

void compiler_ensure_stack_slot_available(SZrCompilerState *cs, TZrUInt32 stackSlot) {
    TZrSize requiredCount;

    if (cs == ZR_NULL || stackSlot == ZR_PARSER_SLOT_NONE) {
        return;
    }

    if (cs->stackSlotCount > (TZrSize)stackSlot) {
        return;
    }

    requiredCount = (TZrSize)stackSlot + 1u;
    if (cs->stackSlotCount < requiredCount) {
        cs->stackSlotCount = requiredCount;
        if (cs->maxStackSlotCount < cs->stackSlotCount) {
            cs->maxStackSlotCount = cs->stackSlotCount;
        }
    }
}

TZrBool argument_can_contain_call(const SZrAstNode *argument) {
    return (TZrBool)(argument != ZR_NULL && argument->type != ZR_AST_IDENTIFIER_LITERAL &&
                     argument->type != ZR_AST_INTEGER_LITERAL && argument->type != ZR_AST_FLOAT_LITERAL &&
                     argument->type != ZR_AST_BOOLEAN_LITERAL && argument->type != ZR_AST_STRING_LITERAL);
}

/* A nested call takes the slots after this argument for its own arguments. A slot has one struct layout,
 * so the call has to start after the struct arguments that this window still receives. */
static void compiler_step_over_later_struct_arguments(SZrCompilerState *cs,
                                                      const SZrAstNode *argument,
                                                      const SZrArray *parameterTypes,
                                                      TZrSize argumentIndex,
                                                      TZrSize argumentCount,
                                                      TZrUInt32 firstArgSlot) {
    if (parameterTypes == ZR_NULL || !argument_can_contain_call(argument)) {
        return;
    }
    if (argumentCount > parameterTypes->length) {
        argumentCount = parameterTypes->length;
    }
    for (TZrSize index = argumentCount; index > argumentIndex + 1u; index--) {
        const SZrInferredType *type =
                (const SZrInferredType *)ZrCore_Array_Get((SZrArray *)parameterTypes, index - 1u);

        if (type != ZR_NULL &&
            compiler_find_inline_type_layout_for_inferred(cs, type, ZR_NULL, ZR_NULL, ZR_NULL)) {
            compiler_ensure_stack_slot_available(cs, firstArgSlot + (TZrUInt32)(index - 1u));
            return;
        }
    }
}

static const SZrIdentifier *call_argument_identifier(const SZrAstNode *argument) {
    if (argument != ZR_NULL && argument->type == ZR_AST_PRIMARY_EXPRESSION) {
        const SZrPrimaryExpression *primary =
                &argument->data.primaryExpression;
        if (primary->members != ZR_NULL && primary->members->count > 0U) {
            return ZR_NULL;
        }
        argument = primary->property;
    }
    return argument != ZR_NULL && argument->type == ZR_AST_IDENTIFIER_LITERAL &&
                           argument->data.identifier.name != ZR_NULL
                   ? &argument->data.identifier
                   : ZR_NULL;
}

static TZrUInt32 call_argument_direct_local_slot(
        SZrCompilerState *cs,
        const SZrAstNode *argument) {
    const SZrIdentifier *identifier = call_argument_identifier(argument);

    return cs != ZR_NULL && identifier != ZR_NULL
                   ? find_local_var_with_context(cs, identifier->name, identifier->syntaxContext)
                   : ZR_PARSER_SLOT_NONE;
}

static TZrBool call_argument_is_captured_variable(SZrCompilerState *cs, const SZrAstNode *argument) {
    const SZrIdentifier *identifier = call_argument_identifier(argument);

    return (TZrBool)(identifier != ZR_NULL &&
                     find_local_var_with_context(cs, identifier->name, identifier->syntaxContext) ==
                             ZR_PARSER_SLOT_NONE &&
                     find_closure_var_with_context(cs, identifier->name, identifier->syntaxContext) !=
                             ZR_PARSER_INDEX_NONE);
}

static TZrBool call_argument_is_owner_in_reborrow(
        SZrCompilerState *cs,
        const SZrAstNode *argument,
        EZrParameterPassingMode passingMode,
        const SZrInferredType *expectedType,
        TZrUInt32 *outSourceSlot) {
    SZrInferredType actualType;
    SZrInferredType borrowedType;
    TZrUInt32 sourceSlot;
    TZrBool result = ZR_FALSE;

    if (outSourceSlot != ZR_NULL) {
        *outSourceSlot = ZR_PARSER_SLOT_NONE;
    }
    if (cs == ZR_NULL || argument == ZR_NULL || expectedType == ZR_NULL ||
        outSourceSlot == ZR_NULL ||
        passingMode != ZR_PARAMETER_PASSING_MODE_IN ||
        expectedType->ownershipQualifier != ZR_OWNERSHIP_QUALIFIER_NONE) {
        return ZR_FALSE;
    }

    sourceSlot = call_argument_direct_local_slot(cs, argument);
    if (sourceSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_FALSE;
    }
    ZrParser_InferredType_Init(cs->state, &actualType, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_ExpressionType_Infer(cs, (SZrAstNode *)argument, &actualType) &&
        (actualType.ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_UNIQUE ||
         actualType.ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_SHARED)) {
        borrowedType = actualType;
        borrowedType.ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
        result = ZrParser_InferredType_IsCompatible(
                &borrowedType, expectedType);
    }
    ZrParser_InferredType_Free(cs->state, &actualType);
    if (result) {
        *outSourceSlot = sourceSlot;
    }
    return result;
}

static TZrBool stack_slot_is_in_active_readonly_call_window(
        const SZrCompilerState *cs,
        TZrUInt32 stackSlot) {
    if (cs == ZR_NULL || !cs->stackSlotTypeHints.isValid) {
        return ZR_FALSE;
    }
    for (TZrSize index = cs->stackSlotTypeHintScopeStart;
         index < cs->stackSlotTypeHints.length;
         index++) {
        const SZrCompilerStackSlotTypeHint *hint =
                (const SZrCompilerStackSlotTypeHint *)ZrCore_Array_Get(
                        (SZrArray *)&cs->stackSlotTypeHints, index);
        TZrUInt32 windowEnd;

        if (hint == ZR_NULL ||
            !hint->isReadonlyAggregateCallWindowCallable ||
            !hint->isReadonlyAggregateCallWindowActive ||
            hint->readonlyAggregateCallWindowArgumentCount >
                    UINT32_MAX - hint->stackSlot) {
            continue;
        }
        windowEnd = hint->stackSlot +
                hint->readonlyAggregateCallWindowArgumentCount;
        if (stackSlot >= hint->stackSlot && stackSlot <= windowEnd) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

static TZrBool call_parameter_uses_managed_reference(SZrCallParameterForms forms, TZrSize index) {
    const EZrParameterSourcePassingForm form = call_parameter_source_form(forms, index);

    return (TZrBool)(form != ZR_PARAMETER_SOURCE_REF_READONLY && form != ZR_PARAMETER_SOURCE_SCOPED_REF_READONLY);
}

static TZrUInt32 compile_call_argument_into_slot(
        SZrCompilerState *cs,
        SZrAstNode *argument,
        TZrUInt32 targetSlot,
        EZrParameterPassingMode passingMode,
        const SZrInferredType *expectedType,
        TZrBool createManagedLocalReference) {
    TZrUInt32 sourceSlot = ZR_PARSER_SLOT_NONE;
    TZrBool oldPreservePropertyReferenceResult;
    TZrUInt32 resultSlot;
    TZrUInt32 evaluationSlot = targetSlot;
    TZrBool isolatesStructInit = ZR_FALSE;

    type_inference_set_target_type(argument, expectedType);
    if (createManagedLocalReference &&
        (passingMode == ZR_PARAMETER_PASSING_MODE_REF ||
         passingMode == ZR_PARAMETER_PASSING_MODE_OUT) &&
        (sourceSlot = call_argument_direct_local_slot(cs, argument)) !=
                ZR_PARSER_SLOT_NONE) {
        if (compiler_stack_slot_is_reference_parameter(cs, sourceSlot)) {
            /* Forward the original target, rather than a reference to the
             * parameter's carrier slot. */
            emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                    (TZrUInt16)targetSlot, (TZrInt32)sourceSlot));
            return cs->hasError ? ZR_PARSER_SLOT_NONE : targetSlot;
        }
        /* The callee uses a slot of this frame, so the frame must outlive the call. */
        cs->isInTailCallContext = ZR_FALSE;
        emit_instruction(
                cs,
                create_instruction_1(
                        ZR_INSTRUCTION_ENUM(PROPERTY_REF_CREATE_LOCAL),
                        (TZrUInt16)targetSlot,
                        (TZrInt32)sourceSlot));
        return cs->hasError ? ZR_PARSER_SLOT_NONE : targetSlot;
    }
    if (createManagedLocalReference &&
        (passingMode == ZR_PARAMETER_PASSING_MODE_REF ||
         passingMode == ZR_PARAMETER_PASSING_MODE_OUT) &&
        argument->type == ZR_AST_PRIMARY_EXPRESSION) {
        SZrInferredType argumentType;
        TZrBool needsReference;
        ZrParser_InferredType_Init(cs->state, &argumentType, ZR_VALUE_TYPE_OBJECT);
        if (!ZrParser_ExpressionType_Infer(cs, argument, &argumentType)) {
            ZrParser_InferredType_Free(cs->state, &argumentType);
            return ZR_PARSER_SLOT_NONE;
        }
        needsReference = argumentType.referenceAccess == ZR_REFERENCE_ACCESS_NONE;
        ZrParser_InferredType_Free(cs->state, &argumentType);
        if (needsReference) {
            /* The place may be a field of an inline struct in this frame. */
            cs->isInTailCallContext = ZR_FALSE;
            if (!compiler_check_reference_argument_is_writable(cs, argument)) {
                return ZR_PARSER_SLOT_NONE;
            }
            sourceSlot = compile_property_reference_place(cs, argument, argument->location);
            if (sourceSlot == ZR_PARSER_SLOT_NONE || cs->hasError) {
                return ZR_PARSER_SLOT_NONE;
            }
            emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                    (TZrUInt16)targetSlot, (TZrInt32)sourceSlot));
            collapse_stack_to_slot(cs, targetSlot);
            return cs->hasError ? ZR_PARSER_SLOT_NONE : targetSlot;
        }
    }
    if (createManagedLocalReference &&
        (passingMode == ZR_PARAMETER_PASSING_MODE_REF || passingMode == ZR_PARAMETER_PASSING_MODE_OUT) &&
        call_argument_is_captured_variable(cs, argument)) {
        ZrParser_Compiler_Error(
                cs, "This captured variable cannot be passed by reference; copy it to a local variable first",
                argument->location);
        return ZR_PARSER_SLOT_NONE;
    }
    if (!call_argument_is_owner_in_reborrow(
                cs,
                argument,
                passingMode,
                expectedType,
                &sourceSlot)) {
        if (argument->type == ZR_AST_STRUCT_INIT_EXPRESSION &&
            passingMode != ZR_PARAMETER_PASSING_MODE_REF &&
            passingMode != ZR_PARAMETER_PASSING_MODE_OUT &&
            stack_slot_is_in_active_readonly_call_window(cs, targetSlot)) {
            TZrUInt32 constructorSlot;

            if (cs->maxStackSlotCount >= UINT16_MAX) {
                ZrParser_Compiler_Error(
                        cs,
                        "Isolated struct argument construction exceeds the stack slot limit",
                        argument->location);
                return ZR_PARSER_SLOT_NONE;
            }
            constructorSlot = allocate_fresh_stack_slot_after(
                    cs, targetSlot);
            evaluationSlot = allocate_stack_slot(cs);
            if (constructorSlot == ZR_PARSER_SLOT_NONE ||
                evaluationSlot == ZR_PARSER_SLOT_NONE ||
                evaluationSlot != constructorSlot + 1u) {
                ZrParser_Compiler_Error(
                        cs,
                        "Failed to reserve isolated struct argument construction slots",
                        argument->location);
                return ZR_PARSER_SLOT_NONE;
            }
            isolatesStructInit = ZR_TRUE;
        }
        oldPreservePropertyReferenceResult =
                cs->preservePropertyReferenceResult;
        cs->preservePropertyReferenceResult =
                createManagedLocalReference &&
                (passingMode == ZR_PARAMETER_PASSING_MODE_REF ||
                 passingMode == ZR_PARAMETER_PASSING_MODE_OUT);
        resultSlot = compile_scalar_argument_into_slot(
                cs, argument, evaluationSlot);
        cs->preservePropertyReferenceResult =
                oldPreservePropertyReferenceResult;
        if (resultSlot == ZR_PARSER_SLOT_NONE || cs->hasError ||
            !isolatesStructInit) {
            return resultSlot;
        }
        emit_instruction(
                cs,
                create_instruction_1(
                        ZR_INSTRUCTION_ENUM(SET_STACK),
                        (TZrUInt16)targetSlot,
                        (TZrInt32)resultSlot));
        collapse_stack_to_slot(cs, targetSlot);
        resultSlot = targetSlot;
        return resultSlot;
    }
    if (compiler_semantic_ir_begin_receiver_call(
                cs,
                sourceSlot,
                ZR_CANONICAL_RECEIVER_READONLY,
                argument->location) == ZR_SEMANTIC_LOAN_ID_INVALID) {
        ZrParser_Compiler_Error(
                cs,
                "Failed to record in-parameter owner reborrow in pre-SemIR",
                argument->location);
        return ZR_PARSER_SLOT_NONE;
    }
    emit_instruction(cs,
                     create_instruction_2(ZR_INSTRUCTION_ENUM(OWN_VIEW_SHARED),
                                          (TZrUInt16)targetSlot,
                                          (TZrUInt16)sourceSlot,
                                          0));
    return cs->hasError ? ZR_PARSER_SLOT_NONE : targetSlot;
}

static SZrAstNodeArray *function_call_parameter_list(
        const SZrFunctionTypeInfo *functionType) {
    SZrAstNode *declaration =
            functionType != ZR_NULL ? functionType->declarationNode : ZR_NULL;
    if (declaration == ZR_NULL) {
        return ZR_NULL;
    }
    if (declaration->type == ZR_AST_FUNCTION_DECLARATION) {
        return declaration->data.functionDeclaration.params;
    }
    if (declaration->type == ZR_AST_EXTERN_FUNCTION_DECLARATION) {
        return declaration->data.externFunctionDeclaration.params;
    }
    return ZR_NULL;
}

static SZrCallParameterForms function_call_parameter_forms(const SZrFunctionTypeInfo *functionType) {
    const SZrCallParameterForms forms = {function_call_parameter_list(functionType), ZR_NULL,
                                         functionType != ZR_NULL ? &functionType->paramTypes : ZR_NULL,
                                         functionType != ZR_NULL ? &functionType->parameterPassingModes : ZR_NULL};

    return forms;
}

static TZrBool compile_arguments_against_parameter_types(SZrCompilerState *cs,
                                                         const SZrFunctionCall *call,
                                                         const SZrAstNodeArray *parameterList,
                                                         const SZrArray *parameterNames,
                                                         SZrAstNodeArray *argsToCompile,
                                                         const SZrArray *parameterTypes,
                                                         const SZrArray *parameterPassingModes,
                                                         TZrUInt32 firstArgSlot,
                                                         TZrBool markReadonlyAggregate) {
    const SZrCallParameterForms forms = {parameterList, ZR_NULL, ZR_NULL, ZR_NULL};

    if (cs == ZR_NULL || argsToCompile == ZR_NULL) {
        return ZR_TRUE;
    }
    if (!compiler_validate_call_argument_passing_contract(
                cs,
                parameterPassingModes,
                parameterList,
                parameterNames,
                call)) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < argsToCompile->count; index++) {
        SZrAstNode *argNode = argsToCompile->nodes[index];
        TZrUInt32 argSlot;
        SZrInferredType *expectedType;
        EZrParameterPassingMode *passingMode = ZR_NULL;

        if (argNode == ZR_NULL) {
            continue;
        }

        if (parameterPassingModes != ZR_NULL && index < parameterPassingModes->length) {
            passingMode = (EZrParameterPassingMode *)ZrCore_Array_Get((SZrArray *)parameterPassingModes, index);
            if (passingMode != ZR_NULL &&
                (*passingMode == ZR_PARAMETER_PASSING_MODE_OUT || *passingMode == ZR_PARAMETER_PASSING_MODE_REF) &&
                !compiler_expression_is_assignable_storage_location(argNode)) {
                ZrParser_Compiler_Error(cs,
                                        *passingMode == ZR_PARAMETER_PASSING_MODE_OUT ?
                                                "out argument must be an assignable storage location" :
                                                "ref argument must be an assignable storage location",
                                        argNode->location);
                return ZR_FALSE;
            }
        }

        compiler_ensure_stack_slot_available(cs, firstArgSlot + (TZrUInt32)index);
        compiler_step_over_later_struct_arguments(
                cs, argNode, parameterTypes, index, argsToCompile->count, firstArgSlot);
        expectedType = parameterTypes != ZR_NULL && index < parameterTypes->length
                               ? (SZrInferredType *)ZrCore_Array_Get(
                                         (SZrArray *)parameterTypes, index)
                               : ZR_NULL;
        argSlot = compile_call_argument_into_slot(
                cs,
                argNode,
                firstArgSlot + (TZrUInt32)index,
                passingMode != ZR_NULL
                        ? *passingMode
                        : ZR_PARAMETER_PASSING_MODE_VALUE,
                expectedType,
                call_parameter_uses_managed_reference(forms, index));
        if (argSlot == ZR_PARSER_SLOT_NONE || cs->hasError) {
            return ZR_FALSE;
        }

        if (parameterTypes == ZR_NULL || index >= parameterTypes->length) {
            continue;
        }

        /* The caller stores a managed place in ref/out argument slots. Giving
         * the slot the referent's inline layout makes generated AOT calls skip
         * the staged reference when passing a struct to a method. */
        if (passingMode != ZR_NULL &&
            (*passingMode == ZR_PARAMETER_PASSING_MODE_REF || *passingMode == ZR_PARAMETER_PASSING_MODE_OUT) &&
            call_parameter_uses_managed_reference(forms, index)) {
            continue;
        }
        if (expectedType != ZR_NULL &&
            !emit_argument_conversion_if_needed(cs, argNode, argSlot, expectedType)) {
            return ZR_FALSE;
        }
        if (!note_argument_stack_slot_type(
                    cs,
                    argSlot,
                    expectedType,
                    call_parameter_source_form(forms, index),
                    markReadonlyAggregate)) {
            return ZR_FALSE;
        }
    }

    return ZR_TRUE;
}

static SZrAstNodeArray *member_call_parameter_list(const SZrTypeMemberInfo *memberInfo) {
    if (memberInfo == ZR_NULL || memberInfo->declarationNode == ZR_NULL) {
        return ZR_NULL;
    }

    switch (memberInfo->declarationNode->type) {
        case ZR_AST_STRUCT_METHOD:
            return memberInfo->declarationNode->data.structMethod.params;
        case ZR_AST_STRUCT_META_FUNCTION:
            return memberInfo->declarationNode->data.structMetaFunction.params;
        case ZR_AST_CLASS_METHOD:
            return memberInfo->declarationNode->data.classMethod.params;
        case ZR_AST_INTERFACE_METHOD_SIGNATURE:
            return memberInfo->declarationNode->data.interfaceMethodSignature.params;
        case ZR_AST_CLASS_META_FUNCTION:
            return memberInfo->declarationNode->data.classMetaFunction.params;
        default:
            return ZR_NULL;
    }
}

static TZrBool member_receiver_is_struct(const SZrTypeMemberInfo *memberInfo) {
    return (TZrBool)(memberInfo->memberType == ZR_AST_STRUCT_METHOD ||
                     memberInfo->memberType == ZR_AST_STRUCT_META_FUNCTION ||
                     (memberInfo->declarationNode != ZR_NULL &&
                      (memberInfo->declarationNode->type == ZR_AST_STRUCT_METHOD ||
                       memberInfo->declarationNode->type == ZR_AST_STRUCT_META_FUNCTION)));
}

static SZrCallParameterForms member_call_parameter_forms(const SZrTypeMemberInfo *memberInfo) {
    const SZrCallParameterForms forms = {member_call_parameter_list(memberInfo),
                                         memberInfo != ZR_NULL ? &memberInfo->parameterSourceForms : ZR_NULL,
                                         ZR_NULL, ZR_NULL};

    return forms;
}

static TZrBool parameter_uses_readonly_aggregate_storage(SZrCallParameterForms forms, TZrSize index) {
    const EZrParameterSourcePassingForm passingForm = call_parameter_source_form(forms, index);

    return (TZrBool)(
            passingForm == ZR_PARAMETER_SOURCE_IN ||
            passingForm == ZR_PARAMETER_SOURCE_REF_READONLY ||
            passingForm == ZR_PARAMETER_SOURCE_SCOPED_REF_READONLY);
}

static TZrBool call_signature_has_readonly_inline_aggregate_parameter(
        SZrCompilerState *cs,
        SZrCallParameterForms forms,
        const SZrArray *parameterTypes,
        TZrSize argumentCount) {
    if (cs == ZR_NULL || parameterTypes == ZR_NULL) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0u; index < argumentCount && index < parameterTypes->length; index++) {
        const SZrInferredType *parameterType =
                (const SZrInferredType *)ZrCore_Array_Get(
                        (SZrArray *)parameterTypes, index);

        if (!parameter_uses_readonly_aggregate_storage(forms, index) ||
            parameterType == ZR_NULL) {
            continue;
        }
        if (compiler_find_inline_type_layout_for_inferred(
                    cs, parameterType, ZR_NULL, ZR_NULL, ZR_NULL)) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

static SZrCompilerStackSlotTypeHint *find_readonly_call_window_hint(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot) {
    if (cs == ZR_NULL || !cs->stackSlotTypeHints.isValid) {
        return ZR_NULL;
    }
    for (TZrSize index = cs->stackSlotTypeHintScopeStart;
         index < cs->stackSlotTypeHints.length;
         index++) {
        SZrCompilerStackSlotTypeHint *hint =
                (SZrCompilerStackSlotTypeHint *)ZrCore_Array_Get(
                        &cs->stackSlotTypeHints, index);

        if (hint != ZR_NULL && hint->stackSlot == stackSlot) {
            return hint;
        }
    }
    return ZR_NULL;
}

static TZrBool readonly_call_window_matches_signature(
        SZrCompilerState *cs,
        const SZrCompilerStackSlotTypeHint *callableHint,
        SZrCallParameterForms forms,
        const SZrArray *parameterTypes,
        TZrSize argumentCount,
        TZrUInt32 receiverCount) {
    if (cs == ZR_NULL || callableHint == ZR_NULL ||
        parameterTypes == ZR_NULL ||
        !callableHint->isReadonlyAggregateCallWindowCallable ||
        callableHint->isReadonlyAggregateCallWindowActive ||
        callableHint->readonlyAggregateCallWindowArgumentCount !=
                argumentCount + receiverCount ||
        argumentCount > parameterTypes->length) {
        return ZR_FALSE;
    }
    if (receiverCount != 0u) {
        const SZrCompilerStackSlotTypeHint *receiverHint =
                find_readonly_call_window_hint(cs, callableHint->stackSlot + 1u);

        if (receiverHint == ZR_NULL || receiverHint->isReadonlyAggregateArgument ||
            compiler_find_inline_type_layout_for_inferred(cs, &receiverHint->type, ZR_NULL, ZR_NULL, ZR_NULL)) {
            return ZR_FALSE;
        }
    }
    for (TZrSize index = 0u; index < argumentCount; index++) {
        const SZrInferredType *parameterType =
                (const SZrInferredType *)ZrCore_Array_Get(
                        (SZrArray *)parameterTypes, index);
        const SZrCompilerStackSlotTypeHint *argumentHint =
                find_readonly_call_window_hint(
                        cs,
                        callableHint->stackSlot + 1u + receiverCount + (TZrUInt32)index);
        TZrUInt32 expectedTypeLayoutId =
                ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE;
        TZrUInt32 actualTypeLayoutId =
                ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE;
        TZrBool expectedInline;
        TZrBool actualInline;
        TZrBool expectedReadonly;

        if (parameterType == ZR_NULL || argumentHint == ZR_NULL ||
            !argumentHint->isReadonlyAggregateCallWindowSlot ||
            argumentHint->isReadonlyAggregateCallWindowCallable) {
            return ZR_FALSE;
        }
        expectedInline = compiler_find_inline_type_layout_for_inferred(
                cs,
                parameterType,
                &expectedTypeLayoutId,
                ZR_NULL,
                ZR_NULL);
        actualInline = compiler_find_inline_type_layout_for_inferred(
                cs,
                &argumentHint->type,
                &actualTypeLayoutId,
                ZR_NULL,
                ZR_NULL);
        expectedReadonly = (TZrBool)(
                expectedInline &&
                parameter_uses_readonly_aggregate_storage(forms, index));
        if (expectedInline != actualInline ||
            (expectedInline &&
             expectedTypeLayoutId != actualTypeLayoutId) ||
            expectedReadonly !=
                    argumentHint->isReadonlyAggregateArgument) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

static TZrBool try_acquire_readonly_aggregate_call_window(
        SZrCompilerState *cs,
        SZrCallParameterForms forms,
        const SZrArray *parameterTypes,
        TZrSize argumentCount,
        TZrUInt32 receiverCount,
        TZrUInt32 callerSlot,
        TZrUInt32 *outCallableSlot) {
    if (cs == ZR_NULL || outCallableSlot == ZR_NULL ||
        !cs->stackSlotTypeHints.isValid) {
        return ZR_FALSE;
    }
    for (TZrSize index = cs->stackSlotTypeHintScopeStart;
         index < cs->stackSlotTypeHints.length;
         index++) {
        SZrCompilerStackSlotTypeHint *hint =
                (SZrCompilerStackSlotTypeHint *)ZrCore_Array_Get(
                        &cs->stackSlotTypeHints, index);

        if (!readonly_call_window_matches_signature(
                    cs,
                    hint,
                    forms,
                    parameterTypes,
                    argumentCount,
                    receiverCount)) {
            continue;
        }
        /* The window can be below a value that the enclosing expression still needs, as in `x + call(ref y)`.
         * Compiling the arguments must not clear that value. */
        hint->isReadonlyAggregateCallWindowActive = ZR_TRUE;
        hint->readonlyAggregateCallWindowCallerSlot = callerSlot;
        *outCallableSlot = hint->stackSlot;
        return ZR_TRUE;
    }
    return ZR_FALSE;
}

/* A struct argument that is passed by reference needs a slot that nothing else in the function uses. Earlier
 * temporaries may have used the ordinary call window, which gives its slots the layout of plain values. */
static TZrBool reserve_readonly_aggregate_call_window(
        SZrCompilerState *cs,
        SZrCallParameterForms forms,
        const SZrArray *parameterTypes,
        TZrSize argumentCount,
        TZrUInt32 receiverCount,
        TZrBool mayReuse,
        TZrUInt32 callerSlot,
        TZrUInt32 *outCallableSlot,
        SZrFileRange location) {
    const TZrSize callableSlot = cs->maxStackSlotCount;
    const TZrSize windowArgumentCount = argumentCount + receiverCount;

    if (mayReuse && try_acquire_readonly_aggregate_call_window(
                cs, forms, parameterTypes, argumentCount, receiverCount, callerSlot, outCallableSlot)) {
        return ZR_TRUE;
    }
    if (callableSlot > UINT16_MAX || windowArgumentCount > (TZrSize)UINT16_MAX - callableSlot) {
        ZrParser_Compiler_Error(cs, "Readonly aggregate call window exceeds the stack slot limit", location);
        return ZR_FALSE;
    }
    for (TZrSize index = 0u; index <= windowArgumentCount; index++) {
        if (!compiler_register_isolated_call_window_slot(cs, (TZrUInt32)(callableSlot + index),
                                                         (TZrUInt32)callableSlot, (TZrUInt32)windowArgumentCount)) {
            ZrParser_Compiler_Error(cs, "Failed to reserve readonly aggregate call window", location);
            return ZR_FALSE;
        }
    }
    *outCallableSlot = (TZrUInt32)callableSlot;
    return ZR_TRUE;
}

static TZrBool move_struct_receiver_to_call_window(
        SZrCompilerState *cs,
        TZrUInt32 receiverSourceSlot,
        TZrUInt32 windowReceiverSlot,
        TZrUInt32 *ioReceiverSlot,
        SZrFileRange location) {
    const SZrCompilerStackSlotTypeHint *hint = find_readonly_call_window_hint(cs, *ioReceiverSlot);
    SZrInferredType type;
    TZrBool moved;

    if (hint == ZR_NULL) {
        return ZR_FALSE;
    }
    ZrParser_InferredType_Copy(cs->state, &type, &hint->type);
    moved = compiler_register_stack_slot_type_hint(cs, windowReceiverSlot, &type) &&
            (compiler_stack_slot_is_receiver_view(cs, *ioReceiverSlot)
                     ? bind_pending_readonly_receiver_alias(cs, receiverSourceSlot, windowReceiverSlot, ioReceiverSlot)
                     : stage_pending_receiver_binding(cs, *ioReceiverSlot, windowReceiverSlot,
                                                      ZR_OWNERSHIP_QUALIFIER_NONE, location, ioReceiverSlot));
    ZrParser_InferredType_Free(cs->state, &type);
    if (!moved && !cs->hasError) {
        ZrParser_Compiler_Error(cs, "Failed to move the receiver to the call window", location);
    }
    return moved;
}

static void release_readonly_aggregate_call_window(
        SZrCompilerState *cs,
        TZrUInt32 callableSlot) {
    SZrCompilerStackSlotTypeHint *hint =
            find_readonly_call_window_hint(cs, callableSlot);

    if (hint != ZR_NULL &&
        hint->isReadonlyAggregateCallWindowCallable) {
        hint->isReadonlyAggregateCallWindowActive = ZR_FALSE;
    }
}

static SZrString *member_call_parameter_name_at(const SZrTypeMemberInfo *memberInfo, TZrSize index) {
    if (memberInfo == ZR_NULL || index >= memberInfo->parameterNames.length) {
        return ZR_NULL;
    }

    {
        SZrString **namePtr = (SZrString **)ZrCore_Array_Get((SZrArray *)&memberInfo->parameterNames, index);
        return namePtr != ZR_NULL ? *namePtr : ZR_NULL;
    }
}

static TZrBool member_call_parameter_has_default_at(const SZrTypeMemberInfo *memberInfo, TZrSize index) {
    if (memberInfo == ZR_NULL || index >= memberInfo->parameterHasDefaultValues.length) {
        return ZR_FALSE;
    }

    {
        TZrBool *hasDefaultPtr =
                (TZrBool *)ZrCore_Array_Get((SZrArray *)&memberInfo->parameterHasDefaultValues, index);
        return hasDefaultPtr != ZR_NULL ? *hasDefaultPtr : ZR_FALSE;
    }
}

#ifndef ZR_MEMBER_PARAMETER_COUNT_UNKNOWN
#define ZR_MEMBER_PARAMETER_COUNT_UNKNOWN ((TZrUInt32)-1)
#endif

static TZrUInt32 member_call_min_argument_count(const SZrTypeMemberInfo *memberInfo) {
    if (memberInfo == ZR_NULL) {
        return 0;
    }

    if (memberInfo->minArgumentCount != ZR_MEMBER_PARAMETER_COUNT_UNKNOWN) {
        return memberInfo->minArgumentCount;
    }

    if (memberInfo->parameterCount == ZR_MEMBER_PARAMETER_COUNT_UNKNOWN) {
        return 0;
    }

    if (memberInfo->parameterHasDefaultValues.length > 0) {
        TZrUInt32 minArgumentCount = memberInfo->parameterCount;
        while (minArgumentCount > 0 &&
               member_call_parameter_has_default_at(memberInfo, (TZrSize)minArgumentCount - 1U)) {
            minArgumentCount--;
        }
        return minArgumentCount;
    }

    return memberInfo->parameterCount;
}

static const SZrTypeValue *member_call_parameter_default_value_at(const SZrTypeMemberInfo *memberInfo, TZrSize index) {
    if (memberInfo == ZR_NULL || index >= memberInfo->parameterDefaultValues.length) {
        return ZR_NULL;
    }

    return (const SZrTypeValue *)ZrCore_Array_Get((SZrArray *)&memberInfo->parameterDefaultValues, index);
}

static EZrParameterPassingMode member_call_parameter_passing_mode_at(const SZrArray *parameterPassingModes,
                                                                    TZrSize index) {
    if (parameterPassingModes == ZR_NULL || index >= parameterPassingModes->length) {
        return ZR_PARAMETER_PASSING_MODE_VALUE;
    }

    {
        EZrParameterPassingMode *passingMode =
                (EZrParameterPassingMode *)ZrCore_Array_Get((SZrArray *)parameterPassingModes, index);
        return passingMode != ZR_NULL ? *passingMode : ZR_PARAMETER_PASSING_MODE_VALUE;
    }
}

static TZrBool emit_default_constant_argument(SZrCompilerState *cs,
                                              TZrUInt32 targetSlot,
                                              const SZrTypeValue *defaultValue) {
    SZrTypeValue constantValue;
    TZrUInt32 constantIndex;

    if (cs == ZR_NULL || defaultValue == ZR_NULL) {
        return ZR_FALSE;
    }

    constantValue = *defaultValue;
    if (cs->stackSlotCount <= targetSlot) {
        cs->stackSlotCount = (TZrSize)targetSlot + 1;
        if (cs->maxStackSlotCount < cs->stackSlotCount) {
            cs->maxStackSlotCount = cs->stackSlotCount;
        }
    }
    constantIndex = add_constant(cs, &constantValue);
    emit_instruction(cs,
                     create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT),
                                          (TZrUInt16)targetSlot,
                                          (TZrInt32)constantIndex));
    return !cs->hasError;
}

TZrBool constructor_parameter_is_reference(const SZrTypeMemberInfo *constructor, TZrSize index) {
    const EZrParameterPassingMode mode =
            constructor != ZR_NULL ? member_call_parameter_passing_mode_at(&constructor->parameterPassingModes, index)
                                   : ZR_PARAMETER_PASSING_MODE_VALUE;

    return (TZrBool)((mode == ZR_PARAMETER_PASSING_MODE_REF || mode == ZR_PARAMETER_PASSING_MODE_OUT) &&
                     call_parameter_uses_managed_reference(member_call_parameter_forms(constructor), index));
}

TZrBool compile_constructor_argument_into_slot(SZrCompilerState *cs,
                                               const SZrTypeMemberInfo *constructor,
                                               TZrSize index,
                                               SZrAstNode *argument,
                                               TZrUInt32 targetSlot) {
    if (!constructor_parameter_is_reference(constructor, index)) {
        const SZrInferredType *expectedType =
                constructor != ZR_NULL && index < constructor->parameterTypes.length
                        ? (const SZrInferredType *)ZrCore_Array_Get((SZrArray *)&constructor->parameterTypes, index)
                        : ZR_NULL;

        type_inference_set_target_type(argument, expectedType);
        return (TZrBool)(compile_scalar_argument_into_slot(cs, argument, targetSlot) != ZR_PARSER_SLOT_NONE &&
                         (expectedType == ZR_NULL || !ZR_VALUE_IS_TYPE_NUMBER(expectedType->baseType) ||
                          emit_argument_conversion_if_needed(cs, argument, targetSlot, expectedType)));
    }
    /* A later argument must not use the slot of the reference for temporary values. */
    compiler_ensure_stack_slot_available(cs, targetSlot);
    return (TZrBool)(compile_call_argument_into_slot(
                             cs,
                             argument,
                             targetSlot,
                             member_call_parameter_passing_mode_at(&constructor->parameterPassingModes, index),
                             index < constructor->parameterTypes.length
                                     ? (const SZrInferredType *)ZrCore_Array_Get(
                                               (SZrArray *)&constructor->parameterTypes, index)
                                     : ZR_NULL,
                             ZR_TRUE) != ZR_PARSER_SLOT_NONE &&
                     !cs->hasError);
}

/* Compiles the arguments of a constructor call into the slots after its receiver. */
TZrBool compile_constructor_arguments(
        SZrCompilerState *cs,
        SZrString *typeName,
        TZrUInt32 constructorOrder,
        SZrAstNodeArray *constructorArgs,
        TZrUInt32 receiverSlot) {
    const SZrTypeMemberInfo *constructorMemberInfo =
            find_compiler_type_constructor_member(cs, typeName, constructorOrder);
    const SZrArray *parameterTypes = constructorMemberInfo != ZR_NULL ? &constructorMemberInfo->parameterTypes : ZR_NULL;

    reserve_argument_window(cs, receiverSlot + 1u, constructorArgs->count);
    for (TZrSize index = 0u; index < constructorArgs->count; index++) {
        SZrAstNode *argument = constructorArgs->nodes[index];
        TZrUInt32 argumentSlot = receiverSlot + 1u + (TZrUInt32)index;
        const SZrInferredType *expectedType =
                parameterTypes != ZR_NULL && index < parameterTypes->length
                        ? (const SZrInferredType *)ZrCore_Array_Get((SZrArray *)parameterTypes, index)
                        : ZR_NULL;

        compiler_step_over_later_struct_arguments(
                cs, argument, parameterTypes, index, constructorArgs->count, receiverSlot + 1u);
        if (argument != ZR_NULL && !compile_constructor_argument_into_slot(
                                           cs, constructorMemberInfo, index, argument, argumentSlot)) {
            return ZR_FALSE;
        }
        if (!constructor_parameter_is_reference(constructorMemberInfo, index) && expectedType != ZR_NULL &&
            !compiler_register_stack_slot_type_hint(cs, argumentSlot, expectedType)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

static TZrBool compile_arguments_against_imported_member_metadata(SZrCompilerState *cs,
                                                                  SZrFunctionCall *call,
                                                                  const SZrTypeMemberInfo *memberInfo,
                                                                  const SZrResolvedCallSignature *resolvedSignature,
                                                                  SZrFileRange callLocation,
                                                                  TZrUInt32 firstArgSlot,
                                                                  TZrBool markReadonlyAggregate,
                                                                  TZrUInt32 *outArgCount) {
    const SZrCallParameterForms forms = member_call_parameter_forms(memberInfo);
    const SZrArray *parameterTypes =
            resolvedSignature != ZR_NULL ? &resolvedSignature->parameterTypes
                                         : (memberInfo != ZR_NULL ? &memberInfo->parameterTypes : ZR_NULL);
    const SZrArray *parameterPassingModes =
            resolvedSignature != ZR_NULL ? &resolvedSignature->parameterPassingModes
                                         : (memberInfo != ZR_NULL ? &memberInfo->parameterPassingModes : ZR_NULL);
    TZrSize callArgCount = (call != ZR_NULL && call->args != ZR_NULL) ? call->args->count : 0;
    TZrSize slotCount = 0;
    TZrBool *provided = ZR_NULL;
    SZrAstNode **argumentNodes = ZR_NULL;
    TZrBool success = ZR_FALSE;
    TZrBool hasNamedArguments = ZR_FALSE;
    TZrBool requireTaskHandleArgument = ZR_FALSE;
    TZrUInt32 minArgumentCount = 0;
    TZrSize compiledSlotCount = 0;
    if (outArgCount != ZR_NULL) {
        *outArgCount = 0;
    }
    if (cs == ZR_NULL || memberInfo == ZR_NULL) {
        return ZR_FALSE;
    }

    requireTaskHandleArgument = memberInfo->contractRole == ZR_MEMBER_CONTRACT_ROLE_TASK_AWAIT;
    minArgumentCount = member_call_min_argument_count(memberInfo);
    if (!compiler_validate_call_argument_passing_contract(
                cs,
                parameterPassingModes,
                member_call_parameter_list(memberInfo),
                &memberInfo->parameterNames,
                call)) {
        return ZR_FALSE;
    }

    if (memberInfo->parameterCount != ZR_MEMBER_PARAMETER_COUNT_UNKNOWN) {
        slotCount = memberInfo->parameterCount;
    }
    if (parameterTypes != ZR_NULL && parameterTypes->length > slotCount) {
        slotCount = parameterTypes->length;
    }
    if (memberInfo->parameterNames.length > slotCount) {
        slotCount = memberInfo->parameterNames.length;
    }
    if (memberInfo->parameterDefaultValues.length > slotCount) {
        slotCount = memberInfo->parameterDefaultValues.length;
    }
    if (memberInfo->parameterHasDefaultValues.length > slotCount) {
        slotCount = memberInfo->parameterHasDefaultValues.length;
    }

    if (call != ZR_NULL && call->argNames != ZR_NULL) {
        for (TZrSize index = 0; index < call->argNames->length && index < callArgCount; index++) {
            SZrString **namePtr = (SZrString **)ZrCore_Array_Get(call->argNames, index);
            if (namePtr != ZR_NULL && *namePtr != ZR_NULL) {
                hasNamedArguments = ZR_TRUE;
                break;
            }
        }
    }

    if (memberInfo->hasRestParameter && !hasNamedArguments && callArgCount > slotCount) {
        /* The called function collects the arguments after its parameters. */
        slotCount = callArgCount;
    }
    if (memberInfo->parameterCount == ZR_MEMBER_PARAMETER_COUNT_UNKNOWN) {
        if (hasNamedArguments && memberInfo->parameterNames.length == 0) {
            ZrParser_Compiler_Error(cs,
                                    "Imported member call does not expose parameter names for named arguments",
                                    callLocation);
            goto cleanup;
        }

        if (callArgCount > slotCount) {
            slotCount = callArgCount;
        }
    }

    if (slotCount == 0) {
        success = callArgCount == 0;
        goto cleanup;
    }

    provided = (TZrBool *)ZrCore_Memory_RawMallocWithType(cs->state->global,
                                                          sizeof(TZrBool) * slotCount,
                                                          ZR_MEMORY_NATIVE_TYPE_ARRAY);
    argumentNodes = (SZrAstNode **)ZrCore_Memory_RawMallocWithType(cs->state->global,
                                                                   sizeof(SZrAstNode *) * slotCount,
                                                                   ZR_MEMORY_NATIVE_TYPE_ARRAY);
    if (provided == ZR_NULL || argumentNodes == ZR_NULL) {
        goto cleanup;
    }

    for (TZrSize index = 0; index < slotCount; index++) {
        provided[index] = ZR_FALSE;
        argumentNodes[index] = ZR_NULL;
    }

    if (call != ZR_NULL && call->argNames != ZR_NULL) {
        TZrSize positionalCount = 0;

        for (TZrSize index = 0; index < call->argNames->length && index < callArgCount; index++) {
            SZrString **namePtr = (SZrString **)ZrCore_Array_Get(call->argNames, index);
            if (namePtr != ZR_NULL && *namePtr == ZR_NULL) {
                positionalCount++;
                continue;
            }
            break;
        }

        if (positionalCount > slotCount) {
            ZrParser_Compiler_Error(cs, "Too many arguments for member call", callLocation);
            goto cleanup;
        }

        for (TZrSize index = 0; index < positionalCount; index++) {
            provided[index] = ZR_TRUE;
            argumentNodes[index] = call->args->nodes[index];
        }

        for (TZrSize index = positionalCount; index < callArgCount && index < call->argNames->length; index++) {
            SZrString **namePtr = (SZrString **)ZrCore_Array_Get(call->argNames, index);
            TZrBool matched = ZR_FALSE;

            if (namePtr == ZR_NULL || *namePtr == ZR_NULL) {
                ZrParser_Compiler_Error(cs, "Invalid member call argument shape", callLocation);
                goto cleanup;
            }

            for (TZrSize paramIndex = 0; paramIndex < slotCount; paramIndex++) {
                SZrString *paramName = member_call_parameter_name_at(memberInfo, paramIndex);
                if (paramName == ZR_NULL || !ZrCore_String_Equal(paramName, *namePtr)) {
                    continue;
                }

                if (provided[paramIndex]) {
                    ZrParser_Compiler_Error(cs, "Duplicate named member argument", call->args->nodes[index]->location);
                    goto cleanup;
                }

                provided[paramIndex] = ZR_TRUE;
                argumentNodes[paramIndex] = call->args->nodes[index];
                matched = ZR_TRUE;
                break;
            }

            if (!matched) {
                ZrParser_Compiler_Error(cs, "Unknown named member argument", call->args->nodes[index]->location);
                goto cleanup;
            }
        }
    } else if (callArgCount > 0) {
        if (callArgCount > slotCount) {
            ZrParser_Compiler_Error(cs, "Too many arguments for member call", callLocation);
            goto cleanup;
        }

        for (TZrSize index = 0; index < callArgCount; index++) {
            provided[index] = ZR_TRUE;
            argumentNodes[index] = call->args->nodes[index];
        }
    }

    compiledSlotCount = slotCount;
    while (compiledSlotCount > 0) {
        TZrSize trailingIndex = compiledSlotCount - 1U;
        EZrParameterPassingMode passingMode =
                member_call_parameter_passing_mode_at(parameterPassingModes, trailingIndex);
        if (argumentNodes[trailingIndex] != ZR_NULL ||
            member_call_parameter_has_default_at(memberInfo, trailingIndex) ||
            passingMode == ZR_PARAMETER_PASSING_MODE_OUT ||
            passingMode == ZR_PARAMETER_PASSING_MODE_REF ||
            trailingIndex < (TZrSize)minArgumentCount) {
            break;
        }
        compiledSlotCount--;
    }

    reserve_argument_window(cs, firstArgSlot, compiledSlotCount);
    for (TZrSize index = 0; index < compiledSlotCount; index++) {
        SZrAstNode *argNode = argumentNodes[index];
        SZrInferredType *expectedType =
                (parameterTypes != ZR_NULL && index < parameterTypes->length)
                        ? (SZrInferredType *)ZrCore_Array_Get((SZrArray *)parameterTypes, index)
                        : ZR_NULL;
        EZrParameterPassingMode passingMode = member_call_parameter_passing_mode_at(parameterPassingModes, index);
        TZrUInt32 argSlot = firstArgSlot + (TZrUInt32)index;

        if (memberInfo->contractRole == ZR_MEMBER_CONTRACT_ROLE_BUILTIN_BOX && index == 0) {
            expectedType = ZR_NULL;
        }

        compiler_ensure_stack_slot_available(cs, argSlot);
        compiler_step_over_later_struct_arguments(
                cs, argNode, parameterTypes, index, compiledSlotCount, firstArgSlot);
        if (argNode != ZR_NULL) {
            if (requireTaskHandleArgument && index == 0) {
                SZrInferredType argType;

                ZrParser_InferredType_Init(cs->state, &argType, ZR_VALUE_TYPE_OBJECT);
                if (!ZrParser_ExpressionType_Infer(cs, argNode, &argType)) {
                    ZrParser_InferredType_Free(cs->state, &argType);
                    goto cleanup;
                }
                if (!compile_inferred_type_is_task_handle(cs, &argType)) {
                    ZrParser_InferredType_Free(cs->state, &argType);
                    ZrParser_Compiler_Error(cs,
                                            "await expects a zr.task.Task<T>",
                                            argNode->location);
                    goto cleanup;
                }
                ZrParser_InferredType_Free(cs->state, &argType);
            }

            if ((passingMode == ZR_PARAMETER_PASSING_MODE_OUT || passingMode == ZR_PARAMETER_PASSING_MODE_REF) &&
                !compiler_expression_is_assignable_storage_location(argNode)) {
                ZrParser_Compiler_Error(cs,
                                        passingMode == ZR_PARAMETER_PASSING_MODE_OUT
                                                ? "out argument must be an assignable storage location"
                                                : "ref argument must be an assignable storage location",
                                        argNode->location);
                goto cleanup;
            }

            if (compile_call_argument_into_slot(
                        cs,
                        argNode,
                        argSlot,
                        passingMode,
                        expectedType,
                        call_parameter_uses_managed_reference(forms, index)) == ZR_PARSER_SLOT_NONE ||
                cs->hasError) {
                goto cleanup;
            }
            /* The slot holds a reference, not a value of the type it refers to. */
            if ((passingMode == ZR_PARAMETER_PASSING_MODE_REF || passingMode == ZR_PARAMETER_PASSING_MODE_OUT) &&
                call_parameter_uses_managed_reference(forms, index)) {
                continue;
            }
            if (expectedType != ZR_NULL && !emit_argument_conversion_if_needed(cs, argNode, argSlot, expectedType)) {
                goto cleanup;
            }
            if (!note_argument_stack_slot_type(
                        cs, argSlot, expectedType, call_parameter_source_form(forms, index), markReadonlyAggregate)) {
                goto cleanup;
            }
            continue;
        }

        if (passingMode == ZR_PARAMETER_PASSING_MODE_OUT || passingMode == ZR_PARAMETER_PASSING_MODE_REF) {
            ZrParser_Compiler_Error(cs,
                                    passingMode == ZR_PARAMETER_PASSING_MODE_OUT
                                            ? "Missing out member argument"
                                            : "Missing ref member argument",
                                    callLocation);
            goto cleanup;
        }

        if (member_call_parameter_has_default_at(memberInfo, index)) {
            const SZrTypeValue *defaultValue = member_call_parameter_default_value_at(memberInfo, index);
            if (defaultValue == ZR_NULL || !emit_default_constant_argument(cs, argSlot, defaultValue)) {
                goto cleanup;
            }
            if (!note_argument_stack_slot_type(
                        cs, argSlot, expectedType, call_parameter_source_form(forms, index), markReadonlyAggregate)) {
                goto cleanup;
            }
            continue;
        }

        ZrParser_Compiler_Error(cs, "Missing required member argument", callLocation);
        goto cleanup;
    }

    if (outArgCount != ZR_NULL) {
        *outArgCount = (TZrUInt32)compiledSlotCount;
    }
    success = ZR_TRUE;

cleanup:
    if (provided != ZR_NULL) {
        ZrCore_Memory_RawFreeWithType(cs->state->global,
                                      provided,
                                      sizeof(TZrBool) * slotCount,
                                      ZR_MEMORY_NATIVE_TYPE_ARRAY);
    }
    if (argumentNodes != ZR_NULL) {
        ZrCore_Memory_RawFreeWithType(cs->state->global,
                                      argumentNodes,
                                      sizeof(SZrAstNode *) * slotCount,
                                      ZR_MEMORY_NATIVE_TYPE_ARRAY);
    }
    return success;
}

static TZrBool compile_arguments_against_function_signature(SZrCompilerState *cs,
                                                            const SZrFunctionCall *call,
                                                            SZrAstNodeArray *argsToCompile,
                                                            const SZrFunctionTypeInfo *funcType,
                                                            TZrUInt32 firstArgSlot,
                                                            TZrBool markReadonlyAggregate) {
    return compile_arguments_against_parameter_types(cs,
                                                     call,
                                                     function_call_parameter_list(funcType),
                                                     ZR_NULL,
                                                     argsToCompile,
                                                     funcType != ZR_NULL ? &funcType->paramTypes : ZR_NULL,
                                                     funcType != ZR_NULL ? &funcType->parameterPassingModes : ZR_NULL,
                                                     firstArgSlot,
                                                     markReadonlyAggregate);
}

static TZrBool compile_arguments_against_member_signature(SZrCompilerState *cs,
                                                          const SZrFunctionCall *call,
                                                          SZrAstNodeArray *argsToCompile,
                                                          const SZrTypeMemberInfo *memberInfo,
                                                          TZrUInt32 firstArgSlot,
                                                          TZrBool markReadonlyAggregate) {
    return compile_arguments_against_parameter_types(cs,
                                                     call,
                                                     member_call_parameter_list(memberInfo),
                                                     memberInfo != ZR_NULL ? &memberInfo->parameterNames : ZR_NULL,
                                                     argsToCompile,
                                                     memberInfo != ZR_NULL ? &memberInfo->parameterTypes : ZR_NULL,
                                                     memberInfo != ZR_NULL ? &memberInfo->parameterPassingModes : ZR_NULL,
                                                     firstArgSlot,
                                                     markReadonlyAggregate);
}

static TZrBool compile_arguments_against_member_resolved_signature(SZrCompilerState *cs,
                                                                   const SZrFunctionCall *call,
                                                                   SZrAstNodeArray *argsToCompile,
                                                                   const SZrTypeMemberInfo *memberInfo,
                                                                   const SZrResolvedCallSignature *resolvedSignature,
                                                                   TZrUInt32 firstArgSlot,
                                                                   TZrBool markReadonlyAggregate) {
    return compile_arguments_against_parameter_types(cs,
                                                     call,
                                                     member_call_parameter_list(memberInfo),
                                                     memberInfo != ZR_NULL ? &memberInfo->parameterNames : ZR_NULL,
                                                     argsToCompile,
                                                     resolvedSignature != ZR_NULL ? &resolvedSignature->parameterTypes
                                                                                  : ZR_NULL,
                                                     resolvedSignature != ZR_NULL ? &resolvedSignature->parameterPassingModes
                                                                                  : ZR_NULL,
                                                     firstArgSlot,
                                                     markReadonlyAggregate);
}

static TZrBool resolved_function_call_uses_meta_call_opcode(const SZrFunctionTypeInfo *resolvedFunctionType) {
    return resolvedFunctionType != ZR_NULL &&
           resolvedFunctionType->declarationNode != ZR_NULL &&
           resolvedFunctionType->declarationNode->type == ZR_AST_EXTERN_FUNCTION_DECLARATION;
}

static TZrBool resolved_function_call_skips_native_boundary_conversion(SZrCompilerState *cs,
                                                                       const SZrFunctionTypeInfo *resolvedFunctionType,
                                                                       SZrAstNode *argNode,
                                                                       TZrSize parameterIndex,
                                                                       const SZrInferredType *expectedType) {
    SZrInferredType actualType;
    TZrBool shouldSkip = ZR_FALSE;

    if (cs == ZR_NULL || resolvedFunctionType == ZR_NULL || argNode == ZR_NULL || expectedType == ZR_NULL ||
        !resolved_function_call_uses_meta_call_opcode(resolvedFunctionType)) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(cs->state, &actualType, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_ExpressionType_Infer(cs, argNode, &actualType)) {
        shouldSkip = ffi_function_call_argument_is_native_boundary_compatible(cs,
                                                                              resolvedFunctionType,
                                                                              parameterIndex,
                                                                              &actualType,
                                                                              expectedType);
    }
    ZrParser_InferredType_Free(cs->state, &actualType);
    return shouldSkip;
}

static TZrBool compile_arguments_against_function_resolved_signature(SZrCompilerState *cs,
                                                                     const SZrFunctionCall *call,
                                                                     SZrAstNodeArray *argsToCompile,
                                                                     const SZrFunctionTypeInfo *resolvedFunctionType,
                                                                     const SZrResolvedCallSignature *resolvedSignature,
                                                                     TZrUInt32 firstArgSlot,
                                                                     TZrBool markReadonlyAggregate) {
    const SZrArray *parameterTypes =
            resolvedSignature != ZR_NULL ? &resolvedSignature->parameterTypes : ZR_NULL;
    const SZrArray *parameterPassingModes =
            resolvedSignature != ZR_NULL ? &resolvedSignature->parameterPassingModes : ZR_NULL;
    const SZrCallParameterForms forms = function_call_parameter_forms(resolvedFunctionType);

    if (cs == ZR_NULL || argsToCompile == ZR_NULL) {
        return ZR_TRUE;
    }
    if (!compiler_validate_call_argument_passing_contract(
                cs,
                parameterPassingModes,
                function_call_parameter_list(resolvedFunctionType),
                ZR_NULL,
                call)) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < argsToCompile->count; index++) {
        SZrAstNode *argNode = argsToCompile->nodes[index];
        TZrUInt32 argSlot;
        SZrInferredType *expectedType;
        EZrParameterPassingMode *passingMode = ZR_NULL;

        if (argNode == ZR_NULL) {
            continue;
        }

        if (parameterPassingModes != ZR_NULL && index < parameterPassingModes->length) {
            passingMode = (EZrParameterPassingMode *)ZrCore_Array_Get((SZrArray *)parameterPassingModes, index);
            if (passingMode != ZR_NULL &&
                (*passingMode == ZR_PARAMETER_PASSING_MODE_OUT || *passingMode == ZR_PARAMETER_PASSING_MODE_REF) &&
                !compiler_expression_is_assignable_storage_location(argNode)) {
                ZrParser_Compiler_Error(cs,
                                        *passingMode == ZR_PARAMETER_PASSING_MODE_OUT
                                                ? "out argument must be an assignable storage location"
                                                : "ref argument must be an assignable storage location",
                                        argNode->location);
                return ZR_FALSE;
            }
        }

        compiler_ensure_stack_slot_available(cs, firstArgSlot + (TZrUInt32)index);
        compiler_step_over_later_struct_arguments(
                cs, argNode, parameterTypes, index, argsToCompile->count, firstArgSlot);
        expectedType = parameterTypes != ZR_NULL && index < parameterTypes->length
                               ? (SZrInferredType *)ZrCore_Array_Get(
                                         (SZrArray *)parameterTypes, index)
                               : ZR_NULL;
        argSlot = compile_call_argument_into_slot(
                cs,
                argNode,
                firstArgSlot + (TZrUInt32)index,
                passingMode != ZR_NULL
                        ? *passingMode
                        : ZR_PARAMETER_PASSING_MODE_VALUE,
                expectedType,
                call_parameter_uses_managed_reference(forms, index));
        if (argSlot == ZR_PARSER_SLOT_NONE || cs->hasError) {
            return ZR_FALSE;
        }

        if (parameterTypes == ZR_NULL || index >= parameterTypes->length) {
            continue;
        }

        if (expectedType == ZR_NULL ||
            resolved_function_call_skips_native_boundary_conversion(cs,
                                                                    resolvedFunctionType,
                                                                    argNode,
                                                                    index,
                                                                    expectedType)) {
            if (!note_argument_stack_slot_type(
                        cs, argSlot, expectedType, call_parameter_source_form(forms, index), markReadonlyAggregate)) {
                return ZR_FALSE;
            }
            continue;
        }

        if (!emit_argument_conversion_if_needed(cs, argNode, argSlot, expectedType)) {
            return ZR_FALSE;
        }
        {
            if (!note_argument_stack_slot_type(
                        cs, argSlot, expectedType, call_parameter_source_form(forms, index), markReadonlyAggregate)) {
                return ZR_FALSE;
            }
        }
    }

    return ZR_TRUE;
}

#define ZR_MEMBER_CHAIN_STORE_BACK_MAX 32u

/* A struct field that was read into its own slot because the method called on it can change it. */
typedef struct SZrMemberChainStoreBack {
    TZrUInt32 parentSlot;
    TZrUInt32 childSlot;
    TZrUInt32 memberId;
    TZrUInt32 indexSlot; /* the index when the parent is an array or another collection */
    TZrUInt32 referenceSlot; /* reference parameter or nullable variable that receives the parent afterwards */
    TZrBool rootIsNullableVariable;
    SZrFileRange location;
} SZrMemberChainStoreBack;

typedef struct SZrReceiverUseScan {
    SZrCompilerState *cs;
    SZrString *structName;
    TZrSize receiverCount;
    TZrSize readCount; /* uses of the receiver that only read a field */
    TZrBool changes;
} SZrReceiverUseScan;

static TZrBool receiver_use_is_this(const SZrAstNode *node) {
    const TZrChar *text = node != ZR_NULL && node->type == ZR_AST_IDENTIFIER_LITERAL &&
                                          node->data.identifier.name != ZR_NULL
                                  ? ZrCore_String_GetNativeString(node->data.identifier.name)
                                  : ZR_NULL;

    return (TZrBool)(text != ZR_NULL && strcmp(text, "this") == 0);
}

static TZrBool receiver_use_starts_at_this(const SZrAstNode *node) {
    return (TZrBool)(receiver_use_is_this(node) || (node != ZR_NULL && node->type == ZR_AST_PRIMARY_EXPRESSION &&
                                                    receiver_use_is_this(node->data.primaryExpression.property)));
}

/* Whether the members after the receiver only read fields. A getter could change the struct that it belongs to. */
static TZrBool receiver_use_reads_fields(const SZrReceiverUseScan *scan, const SZrAstNodeArray *members) {
    SZrString *structName = scan->structName;

    if (members == ZR_NULL || members->count == 0u) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0u; index < members->count; index++) {
        const SZrAstNode *node = members->nodes[index];
        const SZrTypeMemberInfo *field;

        if (node == ZR_NULL || node->type != ZR_AST_MEMBER_EXPRESSION) {
            return ZR_FALSE;
        }
        if (structName == ZR_NULL) {
            continue;
        }
        if (node->data.memberExpression.computed || node->data.memberExpression.property == ZR_NULL ||
            node->data.memberExpression.property->type != ZR_AST_IDENTIFIER_LITERAL) {
            return ZR_FALSE;
        }
        field = find_compiler_type_member(
                scan->cs, structName, node->data.memberExpression.property->data.identifier.name);
        if (field == ZR_NULL || field->memberType != ZR_AST_STRUCT_FIELD) {
            return ZR_FALSE;
        }
        structName = type_name_is_inline_struct_or_union_prototype(scan->cs, field->fieldTypeName)
                             ? field->fieldTypeName
                             : ZR_NULL;
    }
    return ZR_TRUE;
}

/* Whether the call gets a reference to a variable, or to a field of a struct variable, in the frame of its caller. */
static TZrBool call_passes_frame_reference(SZrCompilerState *cs, const SZrFunctionCall *call) {
    for (TZrSize index = 0u; call->args != ZR_NULL && call->argumentMarkers != ZR_NULL && index < call->args->count &&
                             index < call->argumentMarkers->length;
         index++) {
        const SZrCallArgumentSyntax *syntax =
                (const SZrCallArgumentSyntax *)ZrCore_Array_Get(call->argumentMarkers, index);
        const SZrAstNode *root = call->args->nodes[index];
        const SZrTypeBinding *binding;
        TZrBool isMember = ZR_FALSE;
        TZrUInt32 slot;

        if (syntax == ZR_NULL || syntax->marker == ZR_CALL_ARGUMENT_MARKER_NONE || root == ZR_NULL) {
            continue;
        }
        if (root->type == ZR_AST_PRIMARY_EXPRESSION) {
            isMember = (TZrBool)(root->data.primaryExpression.members != ZR_NULL &&
                                 root->data.primaryExpression.members->count > 0u);
            root = root->data.primaryExpression.property;
        }
        if (root == ZR_NULL || root->type != ZR_AST_IDENTIFIER_LITERAL) {
            continue;
        }
        slot = find_local_var_with_context(cs, root->data.identifier.name, root->data.identifier.syntaxContext);
        if (slot == ZR_PARSER_SLOT_NONE || compiler_stack_slot_is_reference_parameter(cs, slot)) {
            continue;
        }
        binding = ZrParser_TypeEnvironment_FindVariableBindingWithContext(
                cs->typeEnv, root->data.identifier.name, root->data.identifier.syntaxContext);
        if (!isMember ||
            (binding != ZR_NULL && type_name_is_inline_struct_or_union_prototype(cs, binding->type.typeName))) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

static TZrBool receiver_use_visit(const SZrAstNode *node, void *context) {
    SZrReceiverUseScan *scan = (SZrReceiverUseScan *)context;

    if (receiver_use_is_this(node)) {
        scan->receiverCount++;
    } else if (node->type == ZR_AST_PRIMARY_EXPRESSION && receiver_use_starts_at_this(node)) {
        scan->readCount += receiver_use_reads_fields(scan, node->data.primaryExpression.members) ? 1u : 0u;
    } else if (node->type == ZR_AST_ASSIGNMENT_EXPRESSION &&
               receiver_use_starts_at_this(node->data.assignmentExpression.left)) {
        scan->changes = ZR_TRUE;
    } else {
        const SZrAstNode *argument;
        TZrSize index = 0u;

        while ((argument = ZrParser_Ast_NextReferenceArgument(node, &index)) != ZR_NULL) {
            if (receiver_use_starts_at_this(argument)) {
                scan->changes = ZR_TRUE;
            }
        }
    }
    return (TZrBool)!scan->changes;
}

/* Whether a struct method can change its receiver. A method that uses it only to read fields cannot. */
static TZrBool struct_method_may_change_receiver(SZrCompilerState *cs,
                                                 SZrString *structName,
                                                 const SZrTypeMemberInfo *method) {
    SZrReceiverUseScan scan = {.cs = cs, .structName = structName};
    SZrAstNode *declaration = method != ZR_NULL ? method->declarationNode : ZR_NULL;

    if (method == ZR_NULL || method->receiverEffect != ZR_CANONICAL_RECEIVER_MUTABLE ||
        (!method->isAnnounced && method->compiledFunction == ZR_NULL &&
         !compiler_member_is_imported_struct_method(method))) {
        return ZR_FALSE;
    }
    if (declaration == ZR_NULL || declaration->type != ZR_AST_STRUCT_METHOD ||
        declaration->data.structMethod.body == ZR_NULL) {
        return ZR_TRUE;
    }
    return (TZrBool)(!ZrParser_Ast_Visit(declaration->data.structMethod.body, receiver_use_visit, &scan) ||
                     scan.changes || scan.receiverCount != scan.readCount);
}

/* The method at the end of the struct fields that start after fieldIndex, or null. */
static const SZrTypeMemberInfo *member_chain_struct_field_method(SZrCompilerState *cs,
                                                                 SZrString *typeName,
                                                                 const SZrAstNodeArray *members,
                                                                 TZrSize fieldIndex) {
    for (TZrSize index = fieldIndex + 1u; index + 1u < members->count; index++) {
        const SZrAstNode *node = members->nodes[index];
        const SZrTypeMemberInfo *member;

        if (node == ZR_NULL || node->type != ZR_AST_MEMBER_EXPRESSION || node->data.memberExpression.computed ||
            node->data.memberExpression.accessMode == ZR_POSTFIX_ACCESS_OPTIONAL ||
            node->data.memberExpression.property == ZR_NULL ||
            node->data.memberExpression.property->type != ZR_AST_IDENTIFIER_LITERAL ||
            members->nodes[index + 1u] == ZR_NULL) {
            return ZR_NULL;
        }
        member = find_compiler_type_member(
                cs, typeName, node->data.memberExpression.property->data.identifier.name);
        if (member == ZR_NULL) {
            return ZR_NULL;
        }
        if (members->nodes[index + 1u]->type == ZR_AST_FUNCTION_CALL) {
            return member->memberType == ZR_AST_STRUCT_METHOD ? member : ZR_NULL;
        }
        if (member->memberType != ZR_AST_STRUCT_FIELD || member->isStatic ||
            !type_name_is_inline_struct_or_union_prototype(cs, member->fieldTypeName)) {
            return ZR_NULL;
        }
        typeName = member->fieldTypeName;
    }
    return ZR_NULL;
}

/* Whether a call of the method stores its receiver back into the place that it came from. */
static TZrBool member_chain_method_stores_receiver_back(const SZrTypeMemberInfo *method) {
    return (TZrBool)(method != ZR_NULL && method->receiverEffect == ZR_CANONICAL_RECEIVER_MUTABLE &&
                     (method->isAnnounced || method->compiledFunction != ZR_NULL ||
                      compiler_member_is_imported_struct_method(method)));
}

/* Whether `collection[index] = value` is possible for the expression before members[memberIndex]. */
static TZrBool member_chain_collection_is_writable(SZrCompilerState *cs,
                                                   SZrAstNode *primaryNode,
                                                   const SZrAstNodeArray *members,
                                                   TZrSize memberIndex) {
    SZrAstNode *property = primaryNode->data.primaryExpression.property;
    SZrAstNodeArray prefixMembers = *members;
    SZrAstNode prefixNode = *primaryNode;
    SZrInferredType type;
    TZrBool writable;

    prefixMembers.count = memberIndex;
    prefixNode.data.primaryExpression.members = &prefixMembers;
    ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
    writable = (TZrBool)(ZrParser_ExpressionType_Infer(cs, property, &type) &&
                         type.referenceAccess != ZR_REFERENCE_ACCESS_READONLY);
    if (writable && memberIndex != 0u) {
        ZrParser_InferredType_Free(cs->state, &type);
        ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
        writable = (TZrBool)(ZrParser_PrimaryExpressionType_Infer(cs, &prefixNode, &type) &&
                             type.referenceAccess != ZR_REFERENCE_ACCESS_READONLY);
    }
    if (writable && type.baseType != ZR_VALUE_TYPE_ARRAY) {
        SZrString *typeName = get_type_name_from_inferred_type(cs, &type);

        writable = (TZrBool)(typeName != ZR_NULL &&
                             find_compiler_type_meta_member(cs, typeName, ZR_META_SET_ITEM) != ZR_NULL &&
                             !compile_type_has_protocol_mask(
                                     cs, typeName, ZR_PROTOCOL_BIT(ZR_PROTOCOL_ID_CONTIGUOUS_VIEW_READONLY)));
    }
    ZrParser_InferredType_Free(cs->state, &type);
    return writable;
}

static void emit_store_back_index_access(SZrCompilerState *cs,
                                         EZrInstructionCode opcode,
                                         TZrUInt32 valueSlot,
                                         const SZrMemberChainStoreBack *storeBack) {
    emit_instruction(cs,
                     create_instruction_2(opcode,
                                          (TZrUInt16)valueSlot,
                                          (TZrUInt16)storeBack->parentSlot,
                                          (TZrUInt16)storeBack->indexSlot));
}

static TZrBool emit_store_back_root_access(SZrCompilerState *cs,
                                           const SZrMemberChainStoreBack *root,
                                           TZrBool loads) {
    const TZrUInt32 from = loads ? root->referenceSlot : root->parentSlot;
    const TZrUInt32 to = loads ? root->parentSlot : root->referenceSlot;

    if (!root->rootIsNullableVariable) {
        return loads ? compiler_property_reference_load(cs, from, to, root->location)
                     : compiler_property_reference_store(cs, to, from, root->location);
    }
    emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)to, (TZrInt32)from));
    return (TZrBool)!cs->hasError;
}

/* Stores the changed receiver into its field, and each enclosing struct into its own parent. The arguments and the
 * method can have changed other fields of the enclosing structs, so these are read again first. */
static TZrBool emit_member_chain_store_backs(SZrCompilerState *cs,
                                             const SZrMemberChainStoreBack *storeBacks,
                                             TZrUInt32 count,
                                             TZrUInt32 receiverSlot) {
    if (count != 0u && storeBacks[0].referenceSlot != ZR_PARSER_SLOT_NONE &&
        !emit_store_back_root_access(cs, &storeBacks[0], ZR_TRUE)) {
        return ZR_FALSE;
    }
    for (TZrUInt32 index = 0u; index + 1u < count; index++) {
        if (storeBacks[index].indexSlot != ZR_PARSER_SLOT_NONE) {
            emit_store_back_index_access(
                    cs, ZR_INSTRUCTION_ENUM(GET_BY_INDEX), storeBacks[index].childSlot, &storeBacks[index]);
        } else if (!emit_member_slot_get(cs,
                                  storeBacks[index].childSlot,
                                  storeBacks[index].parentSlot,
                                  storeBacks[index].memberId,
                                  storeBacks[index].location)) {
            return ZR_FALSE;
        }
    }
    for (TZrUInt32 index = count; index > 0u; index--) {
        const SZrMemberChainStoreBack *storeBack = &storeBacks[index - 1u];

        if (storeBack->indexSlot != ZR_PARSER_SLOT_NONE) {
            emit_store_back_index_access(cs,
                                         ZR_INSTRUCTION_ENUM(SET_BY_INDEX),
                                         index == count ? receiverSlot : storeBack->childSlot,
                                         storeBack);
        } else if (!emit_member_slot_set(cs,
                                  index == count ? receiverSlot : storeBack->childSlot,
                                  storeBack->parentSlot,
                                  storeBack->memberId,
                                  storeBack->location)) {
            return ZR_FALSE;
        }
        if (storeBack->referenceSlot != ZR_PARSER_SLOT_NONE &&
            !emit_store_back_root_access(cs, storeBack, ZR_FALSE)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

void compile_primary_member_chain(SZrCompilerState *cs, SZrAstNode *primaryNode,
                                         SZrAstNode *propertyNode, SZrAstNodeArray *members,
                                         TZrSize memberStartIndex, TZrUInt32 *ioCurrentSlot,
                                         SZrString **ioRootTypeName, TZrBool *ioRootIsTypeReference,
                                         EZrOwnershipQualifier *ioRootOwnershipQualifier,
                                         TZrBool rootUsesSuperLookup,
                                         TZrUInt32 superReceiverSlot,
                                         TZrUInt32 preferredDirectMemberCallResultSlot) {
    TZrUInt32 currentSlot;
    TZrUInt32 pendingReceiverSlot = ZR_PARSER_SLOT_NONE;
    TZrUInt32 pendingReceiverWritebackSlot = ZR_PARSER_SLOT_NONE;
    TZrUInt32 pendingReceiverSourceSlot = ZR_PARSER_SLOT_NONE;
    TZrPlaceId currentSemanticPlace = ZR_PLACE_ID_INVALID;
    TZrPlaceId pendingReceiverSemanticPlace = ZR_PLACE_ID_INVALID;
    TZrUInt32 pendingDirectMemberCallMemberEntryIndex = ZR_PARSER_MEMBER_ID_NONE;
    TZrUInt32 pendingDirectMemberCallResultSlot = ZR_PARSER_SLOT_NONE;
    SZrString *pendingCallResultTypeName = ZR_NULL;
    SZrString *pendingContiguousViewReceiverTypeName = ZR_NULL;
    const SZrTypeMemberInfo *pendingCallMemberInfo = ZR_NULL;
    TZrBool pendingReceiverRequiresBinding = ZR_FALSE;
    SZrString *pendingOptionalReceiverMemberName = ZR_NULL;
    TZrBool pendingDirectMemberCallIsStructConstructor = ZR_FALSE;
    TZrBool pendingInlineCompiledMemberCall = ZR_FALSE;
    TZrBool pendingContiguousViewCall = ZR_FALSE;
    TZrBool currentSlotIsArrayElementAlias = ZR_FALSE;
    /* The reference that a property returned, while the chain leads to a method that can change its struct. */
    TZrUInt32 propertyReferenceSlot = ZR_PARSER_SLOT_NONE;
    TZrSize structElementMethodIndex = 0u; /* the member after an index that gave a struct, or 0 */
    SZrMemberChainStoreBack storeBacks[ZR_MEMBER_CHAIN_STORE_BACK_MAX];
    TZrUInt32 storeBackCount = 0u;
    SZrString *rootTypeName = ioRootTypeName != ZR_NULL ? *ioRootTypeName : ZR_NULL;
    TZrBool rootIsTypeReference = ioRootIsTypeReference != ZR_NULL ? *ioRootIsTypeReference : ZR_FALSE;
    EZrOwnershipQualifier rootOwnershipQualifier =
            ioRootOwnershipQualifier != ZR_NULL ? *ioRootOwnershipQualifier : ZR_OWNERSHIP_QUALIFIER_NONE;
    TZrBool superLookupActive = rootUsesSuperLookup ? ZR_TRUE : ZR_FALSE;
    TZrBool chainInTailCallContext;
    TZrBool keepsPropertyReference;
    SZrReceiverGuardLoweringContext receiverGuards;

    if (cs == ZR_NULL || ioCurrentSlot == ZR_NULL || members == ZR_NULL || cs->hasError) {
        return;
    }

    chainInTailCallContext = cs->isInTailCallContext;
    /* Only the last member can stay a reference. The members before it, keys and arguments are read. */
    keepsPropertyReference = cs->preservePropertyReferenceResult;
    cs->preservePropertyReferenceResult = ZR_FALSE;
    compiler_receiver_guard_lowering_init(
            cs, &receiverGuards, primaryNode, propertyNode, members);
    currentSlot = *ioCurrentSlot;
    if (!compiler_receiver_guard_prepare_facts(cs,
                                               primaryNode,
                                               propertyNode,
                                               members,
                                               rootOwnershipQualifier)) {
        goto cleanup;
    }
    {
        TZrUInt32 rootLocalSlot =
                primary_member_chain_direct_local_slot(cs, propertyNode);
        if (rootLocalSlot != ZR_PARSER_SLOT_NONE) {
            currentSemanticPlace = compiler_semantic_ir_place_for_slot(
                    cs, rootLocalSlot, propertyNode->location);
        }
    }
    for (TZrSize i = memberStartIndex; i < members->count; i++) {
        SZrAstNode *member = members->nodes[i];
        TZrBool currentSegmentGuarded = ZR_FALSE;
        TZrUInt32 memberReceiverSlot = currentSlot;
        TZrPlaceId memberReceiverPlace = currentSemanticPlace;
        if (member == ZR_NULL) {
            continue;
        }

        {
            /* Only the call that ends the chain returns from the function. A member
             * and the call right after it are one segment. */
            TZrSize segmentEnd = i + 1u;
            if (member->type == ZR_AST_MEMBER_EXPRESSION && segmentEnd < members->count &&
                members->nodes[segmentEnd] != ZR_NULL &&
                members->nodes[segmentEnd]->type == ZR_AST_FUNCTION_CALL) {
                segmentEnd++;
            }
            cs->isInTailCallContext =
                    chainInTailCallContext && segmentEnd == members->count && storeBackCount == 0u &&
                    propertyReferenceSlot == ZR_PARSER_SLOT_NONE;
        }

        {
            TZrBool changedSlot = ZR_FALSE;
            if (!compiler_receiver_guard_begin_segment(
                        cs,
                        member,
                        i,
                        &currentSlot,
                        &rootTypeName,
                        &rootIsTypeReference,
                        &rootOwnershipQualifier,
                        &receiverGuards,
                        &changedSlot,
                        &currentSegmentGuarded)) {
                goto cleanup;
            }
            if (changedSlot) {
                currentSemanticPlace = ZR_PLACE_ID_INVALID;
            }
            if (currentSegmentGuarded) {
                preferredDirectMemberCallResultSlot = ZR_PARSER_SLOT_NONE;
            }
        }

        if (member->type == ZR_AST_MEMBER_EXPRESSION) {
            SZrMemberExpression *memberExpr = &member->data.memberExpression;
            SZrString *memberName = ZR_NULL;
            TZrBool isStaticMember = ZR_FALSE;
            TZrBool bindReceiverForCall = ZR_FALSE;
            SZrTypeMemberInfo *typeMember = ZR_NULL;
            SZrTypeMemberInfo *getterAccessor = ZR_NULL;
            SZrString *declaredFieldTypeName = ZR_NULL;
            EZrOwnershipQualifier declaredFieldOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
            TZrBool declaredFieldMatch = ZR_FALSE;
            TZrBool nextIsFunctionCall =
                    (i + 1 < members->count &&
                     members->nodes[i + 1] != ZR_NULL &&
                     members->nodes[i + 1]->type == ZR_AST_FUNCTION_CALL);
            TZrBool memberUsesSuperLookup = superLookupActive && i == memberStartIndex;
            TZrBool computedInlineArrayElement = ZR_FALSE;
            SZrString *recoveredIndexElementTypeName = ZR_NULL;

            pendingDirectMemberCallMemberEntryIndex = ZR_PARSER_MEMBER_ID_NONE;
            pendingDirectMemberCallResultSlot = ZR_PARSER_SLOT_NONE;
            pendingReceiverSourceSlot = ZR_PARSER_SLOT_NONE;
            pendingReceiverSemanticPlace = ZR_PLACE_ID_INVALID;
            pendingReceiverRequiresBinding = ZR_FALSE;
            pendingOptionalReceiverMemberName = ZR_NULL;
            pendingDirectMemberCallIsStructConstructor = ZR_FALSE;
            pendingInlineCompiledMemberCall = ZR_FALSE;
            pendingContiguousViewCall = ZR_FALSE;
            pendingContiguousViewReceiverTypeName = ZR_NULL;

            if (!memberExpr->computed && memberExpr->property != ZR_NULL &&
                memberExpr->property->type == ZR_AST_IDENTIFIER_LITERAL) {
                memberName = memberExpr->property->data.identifier.name;
            }

            if (rootTypeName != ZR_NULL && memberName != ZR_NULL) {
                if (nextIsFunctionCall) {
                    if (!find_compiler_type_member_call_inference(cs,
                                                                  rootTypeName,
                                                                  memberName,
                                                                  &members->nodes[i + 1]->data.functionCall,
                                                                  members->nodes[i + 1]->location,
                                                                  &typeMember)) {
                        goto cleanup;
                    }
                } else {
                    typeMember = find_compiler_type_member(cs, rootTypeName, memberName);
                }
                if (typeMember == ZR_NULL) {
                    SZrTypeMemberInfo *hiddenAccessor =
                            find_compiler_type_member_including_property_accessors(
                                    cs, rootTypeName, memberName);
                    if (hiddenAccessor != ZR_NULL &&
                        hiddenAccessor->accessorRole !=
                                ZR_PROPERTY_ACCESSOR_ROLE_NONE) {
                        ZrParser_Compiler_Error(
                                cs,
                                "Property accessors cannot be called directly",
                                member->location);
                        goto cleanup;
                    }
                }
                declaredFieldMatch = resolve_declared_field_member_access(cs,
                                                                          rootTypeName,
                                                                          memberName,
                                                                          &declaredFieldTypeName,
                                                                          &isStaticMember,
                                                                          &declaredFieldOwnershipQualifier);
                if (typeMember != ZR_NULL && typeMember->isStatic) {
                    isStaticMember = ZR_TRUE;
                }
                if (typeMember == ZR_NULL && !declaredFieldMatch &&
                    (find_type_declaration(cs, rootTypeName) != ZR_NULL ||
                     type_inference_type_parameter_members_are_known(cs, rootTypeName)) &&
                    !compiler_receiver_guard_allows_runtime_missing_member(
                            cs, &receiverGuards, member, i,
                            currentSegmentGuarded)) {
                    report_unknown_static_member(
                            cs,
                            type_inference_generic_parameter_node(cs, rootTypeName) != ZR_NULL ? "instance" : "static",
                            rootTypeName, memberName, member->location);
                    goto cleanup;
                }
                if (typeMember == ZR_NULL && !declaredFieldMatch &&
                    compiler_report_missing_native_module_member(
                            cs, rootTypeName, memberName, member->location)) {
                    goto cleanup;
                }
                bindReceiverForCall = member_call_requires_bound_receiver(typeMember);
                if (memberUsesSuperLookup &&
                    typeMember != ZR_NULL &&
                    typeMember->isMetaMethod &&
                    typeMember->metaType != ZR_META_CONSTRUCTOR) {
                    bindReceiverForCall = ZR_TRUE;
                }
                pendingCallResultTypeName =
                        nextIsFunctionCall && typeMember != ZR_NULL ? typeMember->returnTypeName : ZR_NULL;
                pendingCallMemberInfo =
                        nextIsFunctionCall && !type_inference_property_can_hold_function(typeMember) ? typeMember
                                                                                                     : ZR_NULL;
                pendingDirectMemberCallIsStructConstructor =
                        (TZrBool)(nextIsFunctionCall &&
                                  bindReceiverForCall &&
                                  type_is_struct_constructor_member(cs, rootTypeName, typeMember));

                getterAccessor = find_hidden_property_accessor_member(
                        cs, rootTypeName, memberName, ZR_PROPERTY_ACCESSOR_ROLE_GET);
                if (!can_use_property_accessor(rootIsTypeReference, getterAccessor)) {
                    getterAccessor = ZR_NULL;
                }
            }

            if (nextIsFunctionCall && memberName != ZR_NULL &&
                typeMember == ZR_NULL && !declaredFieldMatch &&
                getterAccessor == ZR_NULL && !rootIsTypeReference) {
                bindReceiverForCall = ZR_TRUE;
                pendingOptionalReceiverMemberName = memberName;
            }

            if (memberExpr->property != ZR_NULL) {
                if (getterAccessor != ZR_NULL && memberName != ZR_NULL && !memberExpr->computed) {
                    if (typeMember != ZR_NULL &&
                        !compiler_validate_receiver_call(
                                cs,
                                i == memberStartIndex && !currentSegmentGuarded
                                        ? propertyNode
                                        : ZR_NULL,
                                rootTypeName,
                                rootOwnershipQualifier,
                                getterAccessor,
                                (TZrBool)(memberUsesSuperLookup ||
                                          primary_member_chain_direct_local_slot(
                                                  cs, propertyNode) !=
                                                  ZR_PARSER_SLOT_NONE),
                                member->location)) {
                        goto cleanup;
                    }
                    if (typeMember != ZR_NULL && typeMember->memberType == ZR_AST_PROPERTY_DECLARATION &&
                        typeMember->structuredReturnType.referenceAccess == ZR_REFERENCE_ACCESS_WRITABLE &&
                        type_name_is_inline_struct_or_union_prototype(cs, getterAccessor->returnTypeName) &&
                        member_chain_method_stores_receiver_back(member_chain_struct_field_method(
                                cs, getterAccessor->returnTypeName, members, i))) {
                        /* The result of the method must not replace the reference. */
                        propertyReferenceSlot = allocate_fresh_stack_slot_after(cs, currentSlot);
                        if (propertyReferenceSlot == ZR_PARSER_SLOT_NONE) {
                            goto cleanup;
                        }
                    }
                    if (memberUsesSuperLookup) {
                        const TZrUInt32 getterResultSlot =
                                propertyReferenceSlot != ZR_PARSER_SLOT_NONE ? propertyReferenceSlot : currentSlot;

                        if (!emit_super_property_getter_call(cs,
                                                             getterResultSlot,
                                                             currentSlot,
                                                             superReceiverSlot,
                                                             typeMember,
                                                             getterAccessor,
                                                             member->location)) {
                            goto cleanup;
                        }
                        currentSlot = getterResultSlot;
                    } else {
                        TZrUInt32 getterReceiverSlot = currentSlot;
                        TZrUInt32 getterResultSlot =
                                propertyReferenceSlot != ZR_PARSER_SLOT_NONE ? propertyReferenceSlot : currentSlot;

                        if (!getterAccessor->isStatic &&
                            type_name_is_inline_struct_or_union_prototype(cs, rootTypeName)) {
                            TZrUInt32 localSlot = i == memberStartIndex && !currentSegmentGuarded
                                                          ? primary_member_chain_direct_local_slot(cs, propertyNode)
                                                          : ZR_PARSER_SLOT_NONE;
                            if (localSlot != ZR_PARSER_SLOT_NONE &&
                                !compiler_stack_slot_is_reference_parameter(cs, localSlot)) {
                                getterReceiverSlot = localSlot;
                            } else {
                                /* The result may be scalar. Its function-wide
                                 * layout cannot also hold a borrowed receiver. */
                                getterReceiverSlot = allocate_fresh_stack_slot_after(cs, currentSlot);
                                if (getterReceiverSlot == ZR_PARSER_SLOT_NONE ||
                                    !note_inline_struct_result_slot(cs, getterReceiverSlot, rootTypeName) ||
                                    !stage_pending_receiver_binding(cs,
                                                                    currentSlot,
                                                                    getterReceiverSlot,
                                                                    rootOwnershipQualifier,
                                                                    member->location,
                                                                    &getterReceiverSlot)) {
                                    goto cleanup;
                                }
                            }
                            /* The slot of the struct keeps its struct layout, which the result cannot use. */
                            getterResultSlot = allocate_fresh_stack_slot_after(cs, getterReceiverSlot);
                            if (getterResultSlot == ZR_PARSER_SLOT_NONE) {
                                goto cleanup;
                            }
                            if (propertyReferenceSlot != ZR_PARSER_SLOT_NONE) {
                                propertyReferenceSlot = getterResultSlot;
                            }
                        }
                        if (!emit_property_getter_call(cs,
                                                       getterResultSlot,
                                                       getterReceiverSlot,
                                                       i == memberStartIndex &&
                                                                       primary_member_chain_direct_local_slot(
                                                                               cs, propertyNode) !=
                                                                               ZR_PARSER_SLOT_NONE
                                                               ? primary_member_chain_direct_local_slot(
                                                                         cs, propertyNode)
                                                               : currentSlot,
                                                       rootTypeName,
                                                       memberName,
                                                       typeMember,
                                                       getterAccessor,
                                                       member->location)) {
                            goto cleanup;
                        }
                        currentSlot = getterResultSlot;
                    }
                    if (typeMember != ZR_NULL &&
                        typeMember->memberType == ZR_AST_PROPERTY_DECLARATION &&
                        typeMember->propertyValueTypeId != ZR_SEMANTIC_ID_INVALID &&
                        typeMember->structuredReturnType.referenceAccess !=
                                ZR_REFERENCE_ACCESS_NONE &&
                        !(keepsPropertyReference && i + 1u == members->count)) {
                        TZrUInt32 loadedSlot = currentSlot;

                        if (type_name_is_inline_struct_or_union_prototype(cs, getterAccessor->returnTypeName)) {
                            /* A slot cannot hold the reference first and the struct later. */
                            loadedSlot = allocate_fresh_stack_slot_after(cs, currentSlot);
                            if (loadedSlot == ZR_PARSER_SLOT_NONE ||
                                !note_inline_struct_result_slot(cs, loadedSlot, getterAccessor->returnTypeName)) {
                                goto cleanup;
                            }
                        }
                        if (!compiler_property_reference_load(cs, currentSlot, loadedSlot, member->location)) {
                            goto cleanup;
                        }
                        currentSlot = loadedSlot;
                    }
                    pendingReceiverSlot = ZR_PARSER_SLOT_NONE;
                    pendingReceiverWritebackSlot = ZR_PARSER_SLOT_NONE;
                    currentSemanticPlace = ZR_PLACE_ID_INVALID;
                    rootTypeName = getterAccessor->returnTypeName;
                    rootIsTypeReference = getterAccessor->isStatic &&
                                          rootTypeName != ZR_NULL &&
                                          type_name_is_registered_prototype(cs, rootTypeName);
                    rootOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
                    superLookupActive = ZR_FALSE;
                } else {
                    if (!memberExpr->computed && typeMember != ZR_NULL &&
                        typeMember->memberType == ZR_AST_PROPERTY_DECLARATION) {
                        ZrParser_Compiler_Error(
                                cs,
                                "Property does not declare an accessible getter",
                                member->location);
                        goto cleanup;
                    }
                    if (nextIsFunctionCall && typeMember != ZR_NULL &&
                        !compiler_validate_receiver_call(
                                cs,
                                i == memberStartIndex && !currentSegmentGuarded
                                        ? propertyNode
                                        : ZR_NULL,
                                rootTypeName,
                                rootOwnershipQualifier,
                                typeMember,
                                (TZrBool)(memberUsesSuperLookup || storeBackCount != 0u ||
                                          propertyReferenceSlot != ZR_PARSER_SLOT_NONE ||
                                          (structElementMethodIndex != 0u && structElementMethodIndex == i) ||
                                          primary_member_chain_direct_local_slot(
                                                  cs, propertyNode) !=
                                                  ZR_PARSER_SLOT_NONE),
                                members->nodes[i + 1]->location)) {
                        goto cleanup;
                    }

                    if (nextIsFunctionCall && typeMember != ZR_NULL && !typeMember->isStatic &&
                        typeMember->receiverQualifier !=
                                ZR_OWNERSHIP_QUALIFIER_NONE &&
                        !receiver_ownership_can_call_member_local(rootOwnershipQualifier,
                                                                  typeMember->receiverQualifier)) {
                        ZrParser_Compiler_Error(cs,
                                                receiver_ownership_call_error_local(rootOwnershipQualifier),
                                                members->nodes[i + 1]->location);
                        goto cleanup;
                    }

                    if (nextIsFunctionCall && bindReceiverForCall) {
                        pendingReceiverSourceSlot = currentSlot;
                        pendingReceiverSemanticPlace = currentSemanticPlace;
                        pendingReceiverSlot = ZR_PARSER_SLOT_NONE;

                        pendingReceiverWritebackSlot = ZR_PARSER_SLOT_NONE;
                        if (memberUsesSuperLookup) {
                            pendingReceiverSourceSlot = superReceiverSlot;
                            pendingReceiverSemanticPlace =
                                    compiler_semantic_ir_place_for_slot(
                                            cs,
                                            superReceiverSlot,
                                            member->location);
                        } else if (propertyReferenceSlot != ZR_PARSER_SLOT_NONE) {
                            pendingReceiverWritebackSlot = propertyReferenceSlot;
                        } else if (typeMember != ZR_NULL &&
                                   i == memberStartIndex &&
                                   !currentSegmentGuarded) {
                            TZrUInt32 directLocalSlot = primary_member_chain_direct_local_slot(cs, propertyNode);
                            if (directLocalSlot != ZR_PARSER_SLOT_NONE) {
                                pendingReceiverSemanticPlace =
                                        compiler_semantic_ir_place_for_slot(
                                                cs,
                                                directLocalSlot,
                                                member->location);
                                if (typeMember->memberType ==
                                            ZR_AST_STRUCT_METHOD &&
                                    typeMember->receiverEffect ==
                                            ZR_CANONICAL_RECEIVER_MUTABLE) {
                                    pendingReceiverSourceSlot =
                                            compiler_stack_slot_is_reference_parameter(cs, directLocalSlot)
                                                    ? currentSlot : directLocalSlot;
                                    pendingReceiverWritebackSlot = directLocalSlot;
                                } else if (typeMember->memberType ==
                                           ZR_AST_STRUCT_METHOD) {
                                    pendingReceiverSourceSlot =
                                            compiler_stack_slot_is_reference_parameter(cs, directLocalSlot)
                                                    ? currentSlot : directLocalSlot;
                                }
                            }
                        } else if (i == memberStartIndex &&
                                   struct_method_may_change_receiver(cs, rootTypeName, typeMember)) {
                            /* The method changes a copy of the struct in a nullable variable. */
                            pendingReceiverWritebackSlot = nullable_struct_variable_slot(cs, propertyNode);
                        }
                        pendingReceiverRequiresBinding = pendingReceiverSourceSlot != ZR_PARSER_SLOT_NONE;
                    } else {
                        pendingReceiverSlot = ZR_PARSER_SLOT_NONE;
                        pendingReceiverWritebackSlot = ZR_PARSER_SLOT_NONE;
                        pendingReceiverSourceSlot = ZR_PARSER_SLOT_NONE;
                        pendingReceiverSemanticPlace = ZR_PLACE_ID_INVALID;
                        pendingReceiverRequiresBinding = ZR_FALSE;
                    }

                    if (!memberExpr->computed) {
                        SZrString *memberSymbol = resolve_member_expression_symbol(cs, memberExpr);
                    if (memberUsesSuperLookup &&
                        typeMember != ZR_NULL &&
                        typeMember->isMetaMethod &&
                            typeMember->metaType != ZR_META_CONSTRUCTOR) {
                            if (!nextIsFunctionCall) {
                                ZrParser_Compiler_Error(cs,
                                                        "super meta members must be invoked as calls",
                                                        member->location);
                                goto cleanup;
                            }
                            if (pendingReceiverRequiresBinding &&
                                !stage_pending_receiver_binding(cs,
                                                               pendingReceiverSourceSlot,
                                                               currentSlot + 1u,
                                                               rootOwnershipQualifier,
                                                               member->location,
                                                               &pendingReceiverSlot)) {
                                goto cleanup;
                            }
                            if (!emit_member_function_constant_to_slot(cs, currentSlot, typeMember, member->location)) {
                                goto cleanup;
                            }
                        } else {
                            TZrUInt32 memberId = compiler_get_or_add_member_entry_for_type_member(cs,
                                                                                                  memberSymbol,
                                                                                                  typeMember,
                                                                                                  0);
                            TZrBool typeMemberIsField =
                                    (TZrBool)(typeMember != ZR_NULL &&
                                              (typeMember->memberType == ZR_AST_STRUCT_FIELD ||
                                               typeMember->memberType == ZR_AST_CLASS_FIELD));
                            TZrBool canEmitMemberSlot = (TZrBool)(declaredFieldMatch || typeMemberIsField);
                            TZrBool memberEntryBoundAtCompileTime = ZR_FALSE;
                            TZrBool canUseDirectKnownMemberCall =
                                    ZR_FALSE;
                            TZrBool canUseInlineCompiledMemberCall = ZR_FALSE;
                            TZrBool isMethodOfOpenClass = ZR_FALSE;
                            TZrBool canLowerContiguousViewCall = ZR_FALSE;
                            if (memberId == ZR_PARSER_MEMBER_ID_NONE) {
                                ZrParser_Compiler_Error(cs,
                                                        "Failed to register member access symbol",
                                                        member->location);
                                goto cleanup;
                            }
                            if (canEmitMemberSlot && !isStaticMember &&
                                currentSemanticPlace != ZR_PLACE_ID_INVALID) {
                                currentSemanticPlace =
                                        compiler_semantic_ir_project_field(
                                                cs,
                                                currentSemanticPlace,
                                                (TZrSymbolId)memberId + 1U,
                                                member->location);
                            }

                            memberEntryBoundAtCompileTime =
                                    cs->currentFunction != ZR_NULL &&
                                    cs->currentFunction->memberEntries != ZR_NULL &&
                                    memberId < cs->currentFunction->memberEntryLength &&
                                    cs->currentFunction->memberEntries[memberId].entryKind ==
                                            ZR_FUNCTION_MEMBER_ENTRY_KIND_BOUND_DESCRIPTOR;
                            isMethodOfOpenClass =
                                    compiler_member_is_method_of_open_class(cs, typeMember);
                            canUseDirectKnownMemberCall =
                                    nextIsFunctionCall &&
                                    /* A call with a spread argument takes the callable from its slot. */
                                    !compiler_call_has_spread_argument(
                                            &members->nodes[i + 1]->data.functionCall) &&
                                    pendingReceiverRequiresBinding &&
                                    !memberUsesSuperLookup &&
                                    typeMember != ZR_NULL &&
                                    typeMember->callBindingLocationKind != ZR_CALL_BINDING_RELOCATION_VM_MODULE &&
                                    (memberEntryBoundAtCompileTime ||
                                     (isMethodOfOpenClass && !cs->isInTailCallContext) ||
                                     (typeMember != ZR_NULL && compiler_native_call_binding_is_provider_contract(
                                             &typeMember->callBindingFact))) &&
                                    typeMember != ZR_NULL &&
                                    (typeMember->compiledFunction == ZR_NULL ||
                                     typeMember->compiledFunction->closureValueLength == 0);
                            canUseInlineCompiledMemberCall =
                                    nextIsFunctionCall &&
                                    pendingReceiverRequiresBinding &&
                                    !memberUsesSuperLookup &&
                                    typeMember != ZR_NULL &&
                                    !typeMember->isStatic &&
                                    (typeMember->isAnnounced ||
                                     compiler_member_is_imported_struct_method(typeMember) ||
                                     (typeMember->compiledFunction != ZR_NULL &&
                                      typeMember->compiledFunction->closureValueLength == 0)) &&
                                    type_name_is_inline_struct_or_union_prototype(cs, rootTypeName);
                            /* Retain callable staging outside the direct readonly alias window. */
                            if (canUseInlineCompiledMemberCall &&
                                (rootOwnershipQualifier != ZR_OWNERSHIP_QUALIFIER_NONE ||
                                 typeMember->receiverEffect != ZR_CANONICAL_RECEIVER_READONLY ||
                                 typeMember->isMetaMethod)) {
                                canUseDirectKnownMemberCall = ZR_FALSE;
                            }

                            canLowerContiguousViewCall =
                                    nextIsFunctionCall &&
                                    pendingReceiverRequiresBinding &&
                                    !memberUsesSuperLookup &&
                                    compiler_contiguous_view_member_is_structural(typeMember);

                            if (nextIsFunctionCall && isStaticMember && typeMember != ZR_NULL &&
                                !compiler_call_has_spread_argument(&members->nodes[i + 1]->data.functionCall) &&
                                (typeMember->callBindingLocationKind == ZR_CALL_BINDING_RELOCATION_VM_MODULE ||
                                 compiler_native_call_binding_is_provider_contract(&typeMember->callBindingFact))) {
                                /* The callsite supplies the relocated callable. The module
                                 * expression has already run, including its import effects. */
                            } else if (nextIsFunctionCall && isStaticMember && typeMember != ZR_NULL &&
                                typeMember->compiledFunction != ZR_NULL &&
                                typeMember->compiledFunction->closureValueLength == 0u) {
                                if (!emit_member_function_constant_to_slot(cs, currentSlot, typeMember,
                                                                          member->location)) goto cleanup;
                            } else if (canLowerContiguousViewCall) {
                                pendingContiguousViewCall = ZR_TRUE;
                                pendingContiguousViewReceiverTypeName = rootTypeName;
                                pendingReceiverSlot = ZR_PARSER_SLOT_NONE;
                                pendingDirectMemberCallMemberEntryIndex =
                                        ZR_PARSER_MEMBER_ID_NONE;
                            } else if (canUseDirectKnownMemberCall) {
                                if (canUseInlineCompiledMemberCall &&
                                    rootOwnershipQualifier == ZR_OWNERSHIP_QUALIFIER_NONE &&
                                    typeMember->receiverEffect == ZR_CANONICAL_RECEIVER_READONLY) {
                                    TZrUInt32 readonlyResultSlot = currentSlot;

                                    /* The result of a call shares its slot with the called function. */
                                    if ((i > 0u && members->nodes[i - 1u] != ZR_NULL &&
                                         members->nodes[i - 1u]->type == ZR_AST_FUNCTION_CALL) ||
                                        compiler_stack_slot_needs_struct_storage(
                                                cs, pendingReceiverSourceSlot, rootTypeName)) {
                                        const TZrUInt32 temporarySlot =
                                                allocate_fresh_stack_slot_after(cs, pendingReceiverSourceSlot);

                                        if (temporarySlot == ZR_PARSER_SLOT_NONE ||
                                            !note_inline_struct_result_slot(cs, temporarySlot, rootTypeName)) {
                                            goto cleanup;
                                        }
                                        emit_instruction(cs,
                                                         create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                                                              (TZrUInt16)temporarySlot,
                                                                              (TZrInt32)pendingReceiverSourceSlot));
                                        pendingReceiverSourceSlot = temporarySlot;
                                    }
                                    /* The frame layout of the view holds for the whole function, so nothing
                                     * may have used its slot before. Later code steps over it. */
                                    if (pendingReceiverSourceSlot >= readonlyResultSlot ||
                                        (TZrSize)readonlyResultSlot + 1u < cs->maxStackSlotCount) {
                                        readonlyResultSlot = allocate_fresh_stack_slot_after(
                                                cs, pendingReceiverSourceSlot);
                                        if (readonlyResultSlot == ZR_PARSER_SLOT_NONE) {
                                            goto cleanup;
                                        }
                                    }
                                    if (!note_inline_struct_result_slot(
                                                cs, readonlyResultSlot + 1u, rootTypeName) ||
                                        !bind_pending_readonly_receiver_alias(
                                                cs,
                                                pendingReceiverSourceSlot,
                                                readonlyResultSlot + 1u,
                                                &pendingReceiverSlot)) {
                                        goto cleanup;
                                    }
                                    if (readonlyResultSlot != currentSlot) {
                                        pendingDirectMemberCallResultSlot = readonlyResultSlot;
                                    }
                                } else if (preferredDirectMemberCallResultSlot != ZR_PARSER_SLOT_NONE &&
                                    rootOwnershipQualifier != ZR_OWNERSHIP_QUALIFIER_NONE &&
                                    pendingReceiverWritebackSlot == ZR_PARSER_SLOT_NONE &&
                                    pendingReceiverSourceSlot == currentSlot) {
                                    if (!stage_pending_receiver_binding(
                                                cs,
                                                pendingReceiverSourceSlot,
                                                preferredDirectMemberCallResultSlot + 1u,
                                                rootOwnershipQualifier,
                                                member->location,
                                                &pendingReceiverSlot)) {
                                        goto cleanup;
                                    }
                                    pendingDirectMemberCallResultSlot =
                                            preferredDirectMemberCallResultSlot;
                                } else if (preferredDirectMemberCallResultSlot != ZR_PARSER_SLOT_NONE &&
                                    pendingReceiverWritebackSlot == ZR_PARSER_SLOT_NONE &&
                                    pendingReceiverSourceSlot == currentSlot &&
                                    currentSlot == preferredDirectMemberCallResultSlot + 1u) {
                                    pendingReceiverSlot = currentSlot;
                                    pendingDirectMemberCallResultSlot = preferredDirectMemberCallResultSlot;
                                } else if (pendingReceiverRequiresBinding &&
                                           !stage_pending_receiver_binding(cs,
                                                                          pendingReceiverSourceSlot,
                                                                          currentSlot + 1u,
                                                                          rootOwnershipQualifier,
                                                                          member->location,
                                                                          &pendingReceiverSlot)) {
                                    goto cleanup;
                                }
                                pendingDirectMemberCallMemberEntryIndex = memberId;
                            } else if (canUseInlineCompiledMemberCall) {
                                const TZrBool isImportedMethod = compiler_member_is_imported_struct_method(typeMember);
                                TZrBool receiverBound;
                                /* The current slot can alias a projected receiver field.
                                 * Give the callable its own slot before storing its value. */
                                if (typeMember->receiverEffect == ZR_CANONICAL_RECEIVER_READONLY) {
                                    compiler_advance_stack_to_fresh_slot(cs);
                                }
                                currentSlot = typeMember->isAnnounced
                                                      ? emit_load_announced_member(cs, typeMember)
                                              : isImportedMethod
                                                      ? emit_load_imported_struct_method(
                                                                cs, rootTypeName, typeMember, member->location)
                                                      : allocate_fresh_stack_slot_after(cs, currentSlot);
                                if (currentSlot == ZR_PARSER_SLOT_NONE) {
                                    goto cleanup;
                                }
                                if (!note_inline_struct_result_slot(
                                            cs, currentSlot + 1u, rootTypeName)) {
                                    goto cleanup;
                                }
                                receiverBound =
                                        typeMember->receiverEffect ==
                                                ZR_CANONICAL_RECEIVER_READONLY
                                                ? bind_pending_readonly_receiver_alias(
                                                          cs,
                                                          pendingReceiverSourceSlot,
                                                          currentSlot + 1u,
                                                          &pendingReceiverSlot)
                                                : stage_pending_receiver_binding(
                                                          cs,
                                                          pendingReceiverSourceSlot,
                                                          currentSlot + 1u,
                                                          rootOwnershipQualifier,
                                                          member->location,
                                                          &pendingReceiverSlot);
                                if (!receiverBound ||
                                    (!typeMember->isAnnounced && !isImportedMethod &&
                                     !emit_member_function_constant_to_slot(
                                             cs, currentSlot, typeMember, member->location))) {
                                    if (!cs->hasError) {
                                        ZrParser_Compiler_Error(cs, "Failed to pass the struct to its method",
                                                                member->location);
                                    }
                                    goto cleanup;
                                }
                                pendingInlineCompiledMemberCall = ZR_TRUE;
                            } else if (nextIsFunctionCall && typeMember != ZR_NULL &&
                                       (typeMember->callBindingLocationKind == ZR_CALL_BINDING_RELOCATION_VM_MODULE ||
                                        (isMethodOfOpenClass && !memberUsesSuperLookup &&
                                         pendingReceiverRequiresBinding)) &&
                                       /* super.name() must not dispatch on the receiver. The base
                                        * prototype gives the implementation by name below. */
                                       !(memberUsesSuperLookup &&
                                         typeMember->callBindingFact.bindingKind == ZR_CALL_BINDING_VIRTUAL)) {
                                TZrUInt16 providerCacheIndex;
                                /* Methods must retain the provider contract independently
                                 * of the field-only member-slot lowering below. */
                                if (pendingReceiverRequiresBinding &&
                                    !stage_pending_receiver_binding(cs,
                                                                   pendingReceiverSourceSlot,
                                                                   currentSlot + 1u,
                                                                   rootOwnershipQualifier,
                                                                   member->location,
                                                                   &pendingReceiverSlot)) {
                                    goto cleanup;
                                }
                                if (!reserve_member_slot_get_cache(cs, memberId, typeMember, 0u,
                                                                  &providerCacheIndex, member->location))
                                    goto cleanup;
                                emit_instruction(cs, create_instruction_2(ZR_INSTRUCTION_ENUM(GET_MEMBER_SLOT),
                                                                         (TZrUInt16)currentSlot,
                                                                         (TZrUInt16)currentSlot,
                                                                         providerCacheIndex));
                            } else if (canEmitMemberSlot) {
                                SZrString *fieldTypeName = typeMember != ZR_NULL
                                                                   ? typeMember->fieldTypeName
                                                                   : declaredFieldTypeName;
                                TZrBool isInlineStructOrUnionField =
                                        type_name_is_inline_struct_or_union_prototype(cs, fieldTypeName);
                                TZrBool isFinalMember = (TZrBool)(i + 1u >= members->count);
                                TZrBool feedsFunctionCall = ZR_FALSE;
                                TZrBool preservesInlineFieldPlace = ZR_FALSE;
                                TZrBool storesFieldBack = ZR_FALSE;
                                const SZrTypeMemberInfo *fieldMethod = ZR_NULL;
                                TZrUInt32 fieldParentSlot = currentSlot;
                                TZrUInt32 fieldReferenceSlot = propertyReferenceSlot;
                                TZrUInt32 nullableSlot = ZR_PARSER_SLOT_NONE;
                                TZrUInt32 resultSlot = currentSlot;

                                for (TZrSize lookahead = i + 1u;
                                     lookahead < members->count;
                                     lookahead++) {
                                    const SZrAstNode *nextMember =
                                            members->nodes[lookahead];
                                    if (nextMember == ZR_NULL) {
                                        continue;
                                    }
                                    if (nextMember->type == ZR_AST_FUNCTION_CALL) {
                                        feedsFunctionCall = ZR_TRUE;
                                    }
                                    if (nextMember->type != ZR_AST_MEMBER_EXPRESSION) {
                                        break;
                                    }
                                }
                                if (isInlineStructOrUnionField && !isFinalMember && feedsFunctionCall) {
                                    TZrUInt32 rootLocalSlot =
                                            i == memberStartIndex && !currentSegmentGuarded && !memberUsesSuperLookup
                                                    ? primary_member_chain_direct_local_slot(cs, propertyNode)
                                                    : ZR_PARSER_SLOT_NONE;

                                    if (i == memberStartIndex && currentSegmentGuarded) {
                                        nullableSlot = nullable_struct_variable_slot(cs, propertyNode);
                                    }

                                    fieldMethod = member_chain_struct_field_method(cs, fieldTypeName, members, i);
                                    if (rootLocalSlot != ZR_PARSER_SLOT_NONE) {
                                        if (compiler_stack_slot_is_reference_parameter(cs, rootLocalSlot)) {
                                            fieldReferenceSlot = rootLocalSlot;
                                        } else {
                                            fieldParentSlot = rootLocalSlot;
                                        }
                                    } else if (nullableSlot != ZR_PARSER_SLOT_NONE &&
                                               member_chain_method_stores_receiver_back(fieldMethod)) {
                                        fieldReferenceSlot = nullableSlot;
                                    }
                                }
                                preservesInlineFieldPlace =
                                        (TZrBool)(fieldMethod != ZR_NULL && !isStaticMember &&
                                                  fieldMethod->receiverEffect == ZR_CANONICAL_RECEIVER_READONLY &&
                                                  typeMember != ZR_NULL &&
                                                  typeMember->memberType == ZR_AST_STRUCT_FIELD &&
                                                  (typeMember->modifierFlags &
                                                   ZR_COMPILED_MEMBER_MODIFIER_REFERENCE_FIELD) == 0u &&
                                                  compiler_stack_slot_keeps_struct_storage(cs, fieldParentSlot) &&
                                                  compiler_stack_slot_has_direct_inline_frame_storage(
                                                          cs, fieldParentSlot));
                                storesFieldBack = member_chain_method_stores_receiver_back(fieldMethod);
                                if (storesFieldBack) {
                                    TZrBool parentIsStruct =
                                            (TZrBool)(!isStaticMember &&
                                                      type_name_is_inline_struct_or_union_prototype(cs, rootTypeName));
                                    TZrBool parentIsLocal =
                                            (TZrBool)(fieldParentSlot != currentSlot ||
                                                      fieldReferenceSlot != ZR_PARSER_SLOT_NONE);

                                    if (parentIsStruct && parentIsLocal &&
                                        propertyReferenceSlot == ZR_PARSER_SLOT_NONE) {
                                        SZrTypeMemberInfo writeContract;

                                        ZrCore_Memory_RawSet(&writeContract, 0, sizeof(writeContract));
                                        writeContract.memberType = ZR_AST_STRUCT_FIELD;
                                        writeContract.receiverEffect = ZR_CANONICAL_RECEIVER_MUTABLE;
                                        if (!compiler_validate_receiver_call(cs,
                                                                             propertyNode,
                                                                             rootTypeName,
                                                                             rootOwnershipQualifier,
                                                                             &writeContract,
                                                                             ZR_TRUE,
                                                                             member->location)) {
                                            goto cleanup;
                                        }
                                    }
                                    if (parentIsStruct && !parentIsLocal && storeBackCount == 0u &&
                                        !currentSlotIsArrayElementAlias) {
                                        /* A struct that is no variable cannot keep the change. */
                                        storesFieldBack = ZR_FALSE;
                                    } else if (find_type_member_is_const(cs, rootTypeName, memberName)) {
                                        /* The method would work on a copy of an immutable field. */
                                        storeBackCount = 0u;
                                        storesFieldBack = ZR_FALSE;
                                    } else if (storeBackCount == 0u && fieldParentSlot == currentSlot &&
                                               !currentSlotIsArrayElementAlias) {
                                        /* The result of the call can replace the value in this slot. */
                                        fieldParentSlot = allocate_fresh_stack_slot_after(cs, currentSlot);
                                        if (fieldParentSlot == ZR_PARSER_SLOT_NONE ||
                                            (parentIsStruct &&
                                             !note_inline_struct_result_slot(cs, fieldParentSlot, rootTypeName))) {
                                            goto cleanup;
                                        }
                                        emit_instruction(cs,
                                                         create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                                                              (TZrUInt16)fieldParentSlot,
                                                                              (TZrInt32)currentSlot));
                                        currentSlot = fieldParentSlot;
                                    }
                                    if (!parentIsStruct) {
                                        fieldReferenceSlot = ZR_PARSER_SLOT_NONE;
                                    }
                                }

                                if (isInlineStructOrUnionField ||
                                    type_name_is_inline_struct_or_union_prototype(cs, rootTypeName) ||
                                    currentSlotIsArrayElementAlias ||
                                    !isFinalMember) {
                                    resultSlot = (isFinalMember &&
                                                  preferredDirectMemberCallResultSlot != ZR_PARSER_SLOT_NONE &&
                                                  preferredDirectMemberCallResultSlot != currentSlot)
                                                          ? preferredDirectMemberCallResultSlot
                                                          : allocate_fresh_stack_slot_after(cs, currentSlot);
                                    if (resultSlot == ZR_PARSER_SLOT_NONE) {
                                        goto cleanup;
                                    }
                                }

                                if (pendingReceiverRequiresBinding &&
                                    !stage_pending_receiver_binding(cs,
                                                                   pendingReceiverSourceSlot,
                                                                   currentSlot + 1u,
                                                                   rootOwnershipQualifier,
                                                                   member->location,
                                                                   &pendingReceiverSlot)) {
                                    goto cleanup;
                                }
                                /* Null has no struct storage. A nullable field only needs it to store a change back. */
                                if ((storesFieldBack || typeMember == ZR_NULL || typeMember->fieldType == ZR_NULL ||
                                     !typeMember->fieldType->nullableAnnotation) &&
                                    !note_inline_struct_member_result_slot(cs,
                                                                           resultSlot,
                                                                           fieldTypeName)) {
                                    goto cleanup;
                                }
                                if (preservesInlineFieldPlace) {
                                    if (!compiler_register_stack_slot_field_alias(
                                                cs,
                                                resultSlot,
                                                fieldParentSlot,
                                                memberId)) {
                                        ZrParser_Compiler_Error(
                                                cs,
                                                "Failed to preserve inline struct field Place",
                                                member->location);
                                        goto cleanup;
                                    }
                                } else if (!emit_member_slot_get(cs,
                                                                 resultSlot,
                                                                 currentSlot,
                                                                 memberId,
                                                                 member->location)) {
                                    goto cleanup;
                                }
                                if (storesFieldBack) {
                                    SZrMemberChainStoreBack *storeBack = &storeBacks[storeBackCount];

                                    if (storeBackCount >= ZR_MEMBER_CHAIN_STORE_BACK_MAX) {
                                        ZrParser_Compiler_Error(
                                                cs, "Too many nested struct fields in method call", member->location);
                                        goto cleanup;
                                    }
                                    storeBack->parentSlot = fieldParentSlot;
                                    storeBack->childSlot = resultSlot;
                                    storeBack->memberId = memberId;
                                    storeBack->indexSlot = ZR_PARSER_SLOT_NONE;
                                    storeBack->referenceSlot = fieldReferenceSlot;
                                    storeBack->rootIsNullableVariable =
                                            (TZrBool)(nullableSlot != ZR_PARSER_SLOT_NONE &&
                                                      !compiler_stack_slot_is_reference_parameter(cs, nullableSlot));
                                    storeBack->location = member->location;
                                    storeBackCount++;
                                }
                                currentSlot = resultSlot;
                                currentSlotIsArrayElementAlias = ZR_FALSE;
                                propertyReferenceSlot = ZR_PARSER_SLOT_NONE;
                            } else {
                                if (pendingReceiverRequiresBinding &&
                                    !stage_pending_receiver_binding(cs,
                                                                   pendingReceiverSourceSlot,
                                                                   currentSlot + 1u,
                                                                   rootOwnershipQualifier,
                                                                   member->location,
                                                                   &pendingReceiverSlot)) {
                                    goto cleanup;
                                }
                                emit_instruction(cs,
                                                 create_instruction_2(ZR_INSTRUCTION_ENUM(GET_MEMBER),
                                                                      (TZrUInt16)currentSlot,
                                                                      (TZrUInt16)currentSlot,
                                                                      (TZrUInt16)memberId));
                            }
                        }
                    } else {
                        if (memberUsesSuperLookup) {
                            ZrParser_Compiler_Error(cs,
                                                    "super only supports direct member names, not computed member access",
                                                    member->location);
                            goto cleanup;
                        }
                        if (pendingReceiverRequiresBinding &&
                            !stage_pending_receiver_binding(cs,
                                                           pendingReceiverSourceSlot,
                                                           currentSlot + 1u,
                                                           rootOwnershipQualifier,
                                                           member->location,
                                                           &pendingReceiverSlot)) {
                            goto cleanup;
                        }
                        TZrUInt32 keyTargetSlot =
                                (pendingReceiverSlot != ZR_PARSER_SLOT_NONE) ? currentSlot + 2 : currentSlot + 1;
                        TZrUInt32 keySlot = compile_member_key_into_slot(cs, memberExpr, keyTargetSlot);
                        if (keySlot == ZR_PARSER_SLOT_NONE) {
                            goto cleanup;
                        }

                        /* A method works on a copy of the element, for either kind of array. */
                        if (i == memberStartIndex && !primary_member_chain_calls_method_on(members, i)) {
                            SZrInferredType arrayType;
                            TZrBool hasArrayType;

                            ZrParser_InferredType_Init(
                                    cs->state, &arrayType, ZR_VALUE_TYPE_OBJECT);
                            hasArrayType = ZrParser_ExpressionType_Infer(
                                    cs, propertyNode, &arrayType);
                            if (hasArrayType &&
                                arrayType.baseType == ZR_VALUE_TYPE_ARRAY &&
                                arrayType.hasArraySizeConstraint &&
                                arrayType.hasPackedStructElements &&
                                primary_member_chain_direct_local_slot(cs, propertyNode) != ZR_PARSER_SLOT_NONE &&
                                arrayType.elementTypes.length == 1u) {
                                const SZrInferredType *elementType =
                                        (const SZrInferredType *)ZrCore_Array_Get(
                                                &arrayType.elementTypes, 0u);
                                if (elementType != ZR_NULL &&
                                    compiler_find_inline_type_layout_for_inferred(
                                            cs,
                                            elementType,
                                            ZR_NULL,
                                            ZR_NULL,
                                            ZR_NULL) &&
                                    ZrParser_ArrayIndexBounds_Check(
                                            cs,
                                            memberExpr->property,
                                            &arrayType,
                                            member->location)) {
                                    TZrUInt32 arraySlot = currentSlot;
                                    TZrUInt32 aliasSlot;

                                    compiler_advance_stack_to_fresh_slot(cs);
                                    aliasSlot = allocate_stack_slot(cs);

                                    if (aliasSlot == ZR_PARSER_SLOT_NONE ||
                                        !compiler_register_stack_slot_type_hint(
                                                cs, aliasSlot, elementType) ||
                                        !compiler_register_stack_slot_array_element_alias(
                                                cs, aliasSlot, arraySlot)) {
                                        ZrParser_InferredType_Free(cs->state, &arrayType);
                                        ZrParser_Compiler_Error(
                                                cs,
                                                "Failed to bind inline struct array element",
                                                member->location);
                                        goto cleanup;
                                    }
                                    emit_instruction(
                                            cs,
                                            create_instruction_2(
                                                    ZR_INSTRUCTION_ENUM(BIND_INLINE_ARRAY_ELEMENT_PLACE),
                                                    (TZrUInt16)aliasSlot,
                                                    (TZrUInt16)arraySlot,
                                                    (TZrUInt16)keySlot));
                                    if (currentSemanticPlace != ZR_PLACE_ID_INVALID) {
                                        currentSemanticPlace =
                                                compiler_semantic_ir_project_index(
                                                        cs,
                                                        currentSemanticPlace,
                                                        keySlot,
                                                        member->location);
                                    }
                                    currentSlot = aliasSlot;
                                    rootTypeName = get_type_name_from_inferred_type(
                                            cs, elementType);
                                    rootOwnershipQualifier =
                                            elementType->ownershipQualifier;
                                    rootIsTypeReference = ZR_FALSE;
                                    computedInlineArrayElement = ZR_TRUE;
                                    currentSlotIsArrayElementAlias = ZR_TRUE;
                                }
                            }
                            ZrParser_InferredType_Free(cs->state, &arrayType);
                            if (cs->hasError) {
                                goto cleanup;
                            }
                        }

                        if (!computedInlineArrayElement) {
                            TZrUInt32 resultSlot = allocate_stack_slot(cs);
                            if (resultSlot == ZR_PARSER_SLOT_NONE) {
                                goto cleanup;
                            }
                            EZrCompilerContiguousViewLoweringResult loweringResult =
                                    compiler_contiguous_view_lower_index_get(
                                            cs,
                                            rootTypeName,
                                            currentSlot,
                                            keySlot,
                                            memberExpr->property,
                                            resultSlot,
                                            member->location);
                            if (loweringResult ==
                                    ZR_COMPILER_CONTIGUOUS_VIEW_ERROR) {
                                if (!cs->hasError) {
                                    ZrParser_Compiler_Error(
                                            cs,
                                            "Failed to lower contiguous view index",
                                            member->location);
                                }
                                goto cleanup;
                            }
                            if (loweringResult ==
                                    ZR_COMPILER_CONTIGUOUS_VIEW_NOT_APPLICABLE) {
                                TZrUInt32 arraySlot = currentSlot;
                                SZrString *structTypeName = ZR_NULL;

                                ZrParser_Compiler_TrimStackBy(cs, 1u);
                                if (!currentSegmentGuarded && memberExpr->accessMode != ZR_POSTFIX_ACCESS_OPTIONAL) {
                                    structTypeName = primary_member_chain_index_struct_receiver_type(
                                            cs, primaryNode, members, i);
                                    if (cs->hasError) {
                                        goto cleanup;
                                    }
                                }
                                if (structTypeName != ZR_NULL) {
                                    currentSlot = allocate_fresh_stack_slot_after(cs, arraySlot);
                                    if (currentSlot == ZR_PARSER_SLOT_NONE ||
                                        !note_inline_struct_result_slot(cs, currentSlot, structTypeName)) {
                                        goto cleanup;
                                    }
                                }
                                emit_instruction(
                                        cs,
                                        create_instruction_2(
                                                ZR_INSTRUCTION_ENUM(GET_BY_INDEX),
                                                (TZrUInt16)currentSlot,
                                                (TZrUInt16)arraySlot,
                                                (TZrUInt16)keySlot));
                                if (structTypeName != ZR_NULL) {
                                    const SZrTypeMemberInfo *elementMethod = member_chain_struct_field_method(
                                            cs, structTypeName, members, i);

                                    recoveredIndexElementTypeName = structTypeName;
                                    structElementMethodIndex = i + 1u;
                                    if (elementMethod != ZR_NULL && storeBackCount == 0u &&
                                        struct_method_may_change_receiver(
                                                cs, elementMethod->ownerTypeName, elementMethod) &&
                                        member_chain_collection_is_writable(cs, primaryNode, members, i)) {
                                        SZrMemberChainStoreBack *storeBack = &storeBacks[storeBackCount++];

                                        storeBack->parentSlot = arraySlot;
                                        storeBack->childSlot = currentSlot;
                                        storeBack->memberId = ZR_PARSER_MEMBER_ID_NONE;
                                        storeBack->indexSlot = keySlot;
                                        storeBack->referenceSlot = ZR_PARSER_SLOT_NONE;
                                        storeBack->rootIsNullableVariable = ZR_FALSE;
                                        storeBack->location = member->location;
                                    }
                                } else if (i + 1u < members->count && !currentSegmentGuarded &&
                                    memberExpr->accessMode != ZR_POSTFIX_ACCESS_OPTIONAL) {
                                    recoveredIndexElementTypeName =
                                            primary_member_chain_recover_index_element_type(
                                                    cs, primaryNode, members, i);
                                    if (cs->hasError) {
                                        goto cleanup;
                                    }
                                }
                            } else {
                                currentSlot = resultSlot;
                                if (currentSemanticPlace != ZR_PLACE_ID_INVALID) {
                                    currentSemanticPlace =
                                            compiler_semantic_ir_project_index(
                                                    cs,
                                                    currentSemanticPlace,
                                                    keySlot,
                                                    member->location);
                                }
                            }
                            if (pendingReceiverSlot == ZR_PARSER_SLOT_NONE) {
                                collapse_stack_to_slot(cs, currentSlot);
                            }
                        }
                    }

                    if (computedInlineArrayElement) {
                        /* Root type was updated from the canonical array element contract. */
                    } else if (recoveredIndexElementTypeName != ZR_NULL) {
                        rootTypeName = recoveredIndexElementTypeName;
                        rootOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
                        rootIsTypeReference = ZR_FALSE;
                    } else if (declaredFieldMatch) {
                        rootTypeName = typeMember != ZR_NULL ? typeMember->fieldTypeName : declaredFieldTypeName;
                        rootOwnershipQualifier = typeMember != ZR_NULL ? typeMember->ownershipQualifier
                                                                       : declaredFieldOwnershipQualifier;
                        rootIsTypeReference = isStaticMember &&
                                              rootTypeName != ZR_NULL &&
                                              type_name_is_registered_prototype(cs, rootTypeName);
                    } else if (typeMember != ZR_NULL) {
                        rootTypeName = ZR_NULL;
                        rootOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
                        rootIsTypeReference = ZR_FALSE;
                    } else if (!isStaticMember) {
                        rootTypeName = ZR_NULL;
                        rootOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
                        rootIsTypeReference = ZR_FALSE;
                    }
                    superLookupActive = ZR_FALSE;
                }
            }
            if (currentSegmentGuarded &&
                memberExpr->accessMode == ZR_POSTFIX_ACCESS_OPTIONAL &&
                members->count == 1U && !nextIsFunctionCall &&
                cs->preSemanticIrCfgActive &&
                !compiler_semantic_ir_lower_optional_field_read(
                        cs, primaryNode, member, typeMember,
                        memberReceiverPlace, memberReceiverSlot, currentSlot)) {
                if (!cs->hasError) {
                    ZrParser_Compiler_Error(
                            cs, "Failed to lower semantic optional field read",
                            member->location);
                }
                goto cleanup;
            }
        } else if (member->type == ZR_AST_FUNCTION_CALL) {
            SZrFunctionCall *call = &member->data.functionCall;
            SZrAstNodeArray *argsToCompile = call->args;
            SZrFunctionTypeInfo *resolvedFunctionType = ZR_NULL;
            SZrFunctionTypeInfo typedCallableValue = {0};
            const SZrTypeMemberInfo *activeCallMemberInfo = pendingCallMemberInfo;
            SZrAstNodeArray *memberParamList = ZR_NULL;
            SZrResolvedCallSignature resolvedFunctionSignature;
            SZrResolvedCallSignature resolvedMemberSignature;
            SZrInferredType contractReturnType;
            TZrBool hasResolvedFunctionSignature = ZR_FALSE;
            TZrBool resolvedFieldSignature = ZR_FALSE;
            TZrBool hasResolvedMemberSignature = ZR_FALSE;
            TZrBool hasContractReturnType = ZR_FALSE;
            TZrBool useMetaCallOpcode = ZR_FALSE;
            TZrBool syncStructConstructorReceiverToResult = ZR_FALSE;
            TZrBool hasSpreadArgument =
                    compiler_call_has_spread_argument(call);
            TZrUInt32 spreadPrefixArgumentCount = 0u;
            TZrLoanId activeReceiverLoanId = ZR_SEMANTIC_LOAN_ID_INVALID;

            memset(&resolvedFunctionSignature, 0, sizeof(resolvedFunctionSignature));
            ZrParser_InferredType_Init(cs->state, &resolvedFunctionSignature.returnType, ZR_VALUE_TYPE_OBJECT);
            ZrCore_Array_Construct(&resolvedFunctionSignature.parameterTypes);
            ZrCore_Array_Construct(&resolvedFunctionSignature.parameterPassingModes);
            memset(&resolvedMemberSignature, 0, sizeof(resolvedMemberSignature));
            ZrParser_InferredType_Init(cs->state, &resolvedMemberSignature.returnType, ZR_VALUE_TYPE_OBJECT);
            ZrCore_Array_Construct(&resolvedMemberSignature.parameterTypes);
            ZrCore_Array_Construct(&resolvedMemberSignature.parameterPassingModes);
            ZrParser_InferredType_Init(cs->state, &contractReturnType, ZR_VALUE_TYPE_OBJECT);

            if (hasSpreadArgument &&
                !compiler_validate_trailing_spread_call(
                        cs, call, member->location)) {
                free_resolved_call_signature(
                        cs->state, &resolvedFunctionSignature);
                free_resolved_call_signature(
                        cs->state, &resolvedMemberSignature);
                ZrParser_InferredType_Free(cs->state, &contractReturnType);
                goto cleanup;
            }

            if (rootIsTypeReference) {
                ZrParser_Compiler_Error(cs,
                                        "Prototype references are not callable; use init Type(...) for values or new Type(...) for GC classes",
                                        member->location);
                free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                ZrParser_InferredType_Free(cs->state, &contractReturnType);
                goto cleanup;
            }

            if (i == memberStartIndex &&
                propertyNode != ZR_NULL &&
                propertyNode->type == ZR_AST_IDENTIFIER_LITERAL) {
                SZrString *funcName = propertyNode->data.identifier.name;
                TZrUInt32 childFuncIndex = find_child_function_index_with_context(
                        cs, funcName, propertyNode->data.identifier.syntaxContext);

                if (childFuncIndex != ZR_PARSER_INDEX_NONE) {
                    ZR_UNUSED_PARAMETER(ZrCore_Array_Get(&cs->childFunctions, childFuncIndex));
                }

                if (cs->typeEnv != ZR_NULL &&
                    resolve_best_function_overload_with_context(cs,
                                                   cs->typeEnv,
                                                   funcName,
                                                   propertyNode->data.identifier.syntaxContext,
                                                   call,
                                                   member->location,
                                                   &resolvedFunctionType,
                                                   &resolvedFunctionSignature)) {
                    hasResolvedFunctionSignature = ZR_TRUE;
                    ZR_UNUSED_PARAMETER(resolvedFunctionType);
                } else if (cs->compileTimeTypeEnv != ZR_NULL) {
                    hasResolvedFunctionSignature =
                            resolve_best_function_overload_with_context(cs,
                                                           cs->compileTimeTypeEnv,
                                                           funcName,
                                                           propertyNode->data.identifier.syntaxContext,
                                                           call,
                                                           member->location,
                                                           &resolvedFunctionType,
                                                           &resolvedFunctionSignature);
                }
                if (!hasResolvedFunctionSignature && !cs->hasError &&
                    compiler_resolve_typed_callable_value(
                            cs, funcName, propertyNode->data.identifier.syntaxContext,
                            &resolvedFunctionSignature, member->location)) {
                    typedCallableValue.isCallableValueBinding = ZR_TRUE;
                    typedCallableValue.name = funcName;
                    typedCallableValue.syntaxContext = propertyNode->data.identifier.syntaxContext;
                    typedCallableValue.returnType = resolvedFunctionSignature.returnType;
                    typedCallableValue.paramTypes = resolvedFunctionSignature.parameterTypes;
                    typedCallableValue.parameterPassingModes = resolvedFunctionSignature.parameterPassingModes;
                    resolvedFunctionType = &typedCallableValue;
                    hasResolvedFunctionSignature = ZR_TRUE;
                }
                if (!hasSpreadArgument && hasResolvedFunctionSignature &&
                    resolvedFunctionType != ZR_NULL &&
                    resolvedFunctionType->declarationNode != ZR_NULL &&
                    resolvedFunctionType->declarationNode->type == ZR_AST_FUNCTION_DECLARATION) {
                    SZrFunctionDeclaration *declaration =
                            &resolvedFunctionType->declarationNode->data.functionDeclaration;
                    /* An all-positional variadic call with a tail already has
                     * every fixed argument. Keep the tail for the VM call. */
                    if (declaration->params != ZR_NULL &&
                        !(declaration->args != ZR_NULL && !call->hasNamedArgs &&
                          call->args != ZR_NULL && call->args->count > declaration->params->count)) {
                        argsToCompile = match_named_arguments(cs, call, declaration->params);
                    }
                }
                if (hasResolvedFunctionSignature &&
                    resolvedFunctionType != ZR_NULL &&
                    !compiler_test_validate_production_reference(
                            cs,
                            resolvedFunctionType->declarationNode,
                            member->location)) {
                    if (argsToCompile != call->args && argsToCompile != ZR_NULL) {
                        ZrParser_AstNodeArray_Free(cs->state, argsToCompile);
                    }
                    free_resolved_call_signature(
                            cs->state, &resolvedFunctionSignature);
                    free_resolved_call_signature(
                            cs->state, &resolvedMemberSignature);
                    ZrParser_InferredType_Free(cs->state, &contractReturnType);
                    goto cleanup;
                }
            }

            if (activeCallMemberInfo != ZR_NULL && !hasResolvedFunctionSignature) {
                hasResolvedFunctionSignature = type_inference_function_field_signature(
                        cs, activeCallMemberInfo, call, &resolvedFunctionSignature);
                resolvedFieldSignature = hasResolvedFunctionSignature;
            }
            if (resolvedFieldSignature || type_inference_function_field_type(activeCallMemberInfo) != ZR_NULL) {
                if (!hasResolvedFunctionSignature) {
                    free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                    free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                    ZrParser_InferredType_Free(cs->state, &contractReturnType);
                    goto cleanup;
                }
                typedCallableValue.isCallableValueBinding = ZR_TRUE;
                typedCallableValue.returnType = resolvedFunctionSignature.returnType;
                typedCallableValue.paramTypes = resolvedFunctionSignature.parameterTypes;
                typedCallableValue.parameterPassingModes = resolvedFunctionSignature.parameterPassingModes;
                resolvedFunctionType = &typedCallableValue;
                activeCallMemberInfo = ZR_NULL;
            }

            if (!hasResolvedFunctionSignature && !hasResolvedMemberSignature && activeCallMemberInfo == ZR_NULL &&
                !rootIsTypeReference && !cs->hasError &&
                type_inference_function_signature_from_type_name(cs, rootTypeName, call, &resolvedFunctionSignature)) {
                typedCallableValue.isCallableValueBinding = ZR_TRUE;
                typedCallableValue.returnType = resolvedFunctionSignature.returnType;
                typedCallableValue.paramTypes = resolvedFunctionSignature.parameterTypes;
                typedCallableValue.parameterPassingModes = resolvedFunctionSignature.parameterPassingModes;
                resolvedFunctionType = &typedCallableValue;
                hasResolvedFunctionSignature = ZR_TRUE;
            }

            if (activeCallMemberInfo == ZR_NULL &&
                !rootIsTypeReference && rootTypeName != ZR_NULL) {
                activeCallMemberInfo = find_compiler_type_meta_member(cs, rootTypeName, ZR_META_CALL);
                useMetaCallOpcode = activeCallMemberInfo != ZR_NULL;
            }

            if (activeCallMemberInfo != ZR_NULL) {
                memberParamList = type_inference_member_parameter_list(activeCallMemberInfo->declarationNode);
                if (!hasSpreadArgument && memberParamList != ZR_NULL) {
                    argsToCompile = compiler_match_member_arguments(
                            cs, call, memberParamList, activeCallMemberInfo->hasRestParameter, member->location);
                }
                hasResolvedMemberSignature = resolve_generic_member_call_signature(cs,
                                                                                   activeCallMemberInfo,
                                                                                   call,
                                                                                   &resolvedMemberSignature);
                if (!hasResolvedMemberSignature && cs->hasError) {
                    if (argsToCompile != call->args && argsToCompile != ZR_NULL) {
                        ZrParser_AstNodeArray_Free(cs->state, argsToCompile);
                    }
                    free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                    free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                    ZrParser_InferredType_Free(cs->state, &contractReturnType);
                    goto cleanup;
                }
                if (compile_expression_is_testing_throws_call(activeCallMemberInfo, call) &&
                    !compile_expression_validate_testing_throws_action(
                            cs, call, member->location)) {
                    if (argsToCompile != call->args && argsToCompile != ZR_NULL) {
                        ZrParser_AstNodeArray_Free(cs->state, argsToCompile);
                    }
                    free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                    free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                    ZrParser_InferredType_Free(cs->state, &contractReturnType);
                    goto cleanup;
                }
            }
            if (hasSpreadArgument) {
                const SZrArray *spreadParameterTypes =
                        hasResolvedMemberSignature
                                ? &resolvedMemberSignature.parameterTypes
                                : (activeCallMemberInfo != ZR_NULL
                                           ? &activeCallMemberInfo->parameterTypes
                                           : (hasResolvedFunctionSignature
                                                      ? &resolvedFunctionSignature.parameterTypes
                                                      : ZR_NULL));
                const SZrArray *spreadParameterPassingModes =
                        hasResolvedMemberSignature
                                ? &resolvedMemberSignature.parameterPassingModes
                                : (activeCallMemberInfo != ZR_NULL
                                           ? &activeCallMemberInfo->parameterPassingModes
                                           : (hasResolvedFunctionSignature
                                                      ? &resolvedFunctionSignature.parameterPassingModes
                                                      : ZR_NULL));
                TZrBool hasFixedSpreadSignature =
                        activeCallMemberInfo == ZR_NULL ||
                        activeCallMemberInfo->parameterCount != ZR_MEMBER_PARAMETER_COUNT_UNKNOWN ||
                        activeCallMemberInfo->parameterTypes.length > 0u;

                if (hasFixedSpreadSignature && spreadParameterTypes != ZR_NULL &&
                    !compiler_validate_spread_call_signature(
                            cs,
                            call,
                            spreadParameterTypes,
                            spreadParameterPassingModes,
                            (TZrBool)(type_inference_function_rest_parameter(resolvedFunctionType) != ZR_NULL ||
                                      (activeCallMemberInfo != ZR_NULL && activeCallMemberInfo->hasRestParameter)),
                            member->location)) {
                    free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                    free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                    ZrParser_InferredType_Free(cs->state, &contractReturnType);
                    goto cleanup;
                }
            }
            syncStructConstructorReceiverToResult =
                    pendingReceiverSlot != ZR_PARSER_SLOT_NONE &&
                    pendingDirectMemberCallIsStructConstructor;

            TZrUInt32 argCount = 0;
            TZrUInt32 argBaseSlot = currentSlot + 1;
            TZrUInt32 compiledMemberArgCount = 0;
            TZrUInt32 callResultSlot = currentSlot;
            TZrBool usePreferredCallResultSlot = ZR_FALSE;
            TZrBool usesIsolatedReadonlyAggregateCallWindow = ZR_FALSE;
            TZrUInt32 isolatedReadonlyAggregateCallableSlot =
                    ZR_PARSER_SLOT_NONE;
            if (pendingReceiverSlot != ZR_PARSER_SLOT_NONE) {
                argCount = 1;
                argBaseSlot = pendingReceiverSlot + 1;
            }
            if (!hasSpreadArgument && argsToCompile != ZR_NULL &&
                (activeCallMemberInfo != ZR_NULL ? !useMetaCallOpcode && pendingOptionalReceiverMemberName == ZR_NULL
                                                 : pendingReceiverSlot == ZR_PARSER_SLOT_NONE &&
                                                          resolvedFunctionType != ZR_NULL)) {
                const SZrCallParameterForms forms =
                        activeCallMemberInfo != ZR_NULL ? member_call_parameter_forms(activeCallMemberInfo)
                                                        : function_call_parameter_forms(resolvedFunctionType);
                const SZrArray *parameterTypes =
                        activeCallMemberInfo != ZR_NULL
                                ? (hasResolvedMemberSignature ? &resolvedMemberSignature.parameterTypes
                                                              : &activeCallMemberInfo->parameterTypes)
                                : (hasResolvedFunctionSignature ? &resolvedFunctionSignature.parameterTypes
                                                                : &resolvedFunctionType->paramTypes);

                /* Default arguments of an imported member are added while the arguments are compiled. */
                const TZrSize windowArgumentCount =
                        forms.declared == ZR_NULL && parameterTypes->length > argsToCompile->count
                                ? parameterTypes->length
                                : argsToCompile->count;

                if (call_signature_has_readonly_inline_aggregate_parameter(cs, forms, parameterTypes,
                                                                           windowArgumentCount)) {
                    const TZrBool hasStructReceiver =
                            pendingReceiverSlot != ZR_PARSER_SLOT_NONE && member_receiver_is_struct(activeCallMemberInfo);
                    TZrUInt32 windowSlot = ZR_PARSER_SLOT_NONE;

                    /* The parameter refers to storage of this frame, so the frame has to outlive the call. */
                    cs->isInTailCallContext = ZR_FALSE;
                    if (!reserve_readonly_aggregate_call_window(cs, forms, parameterTypes,
                                                                windowArgumentCount, argCount, !hasStructReceiver, currentSlot,
                                                                &windowSlot, member->location) ||
                        (hasStructReceiver &&
                         !move_struct_receiver_to_call_window(cs, pendingReceiverSourceSlot, windowSlot + 1u,
                                                              &pendingReceiverSlot, member->location))) {
                        free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                        free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                        ZrParser_InferredType_Free(cs->state, &contractReturnType);
                        goto cleanup;
                    }
                    if (pendingDirectMemberCallMemberEntryIndex == ZR_PARSER_MEMBER_ID_NONE) {
                        emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)windowSlot,
                                                                  (TZrInt32)currentSlot));
                    }
                    if (pendingReceiverSlot != ZR_PARSER_SLOT_NONE && !hasStructReceiver) {
                        emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                                                  (TZrUInt16)(windowSlot + 1u),
                                                                  (TZrInt32)pendingReceiverSlot));
                    }
                    currentSlot = windowSlot;
                    argBaseSlot = windowSlot + 1u + argCount;
                    usesIsolatedReadonlyAggregateCallWindow = ZR_TRUE;
                    isolatedReadonlyAggregateCallableSlot = windowSlot;
                }
            }

            /* A native inline argument needs its own physical slot for the
             * whole function. Earlier scalar temporaries may reuse an ordinary
             * call window and force that slot's layout back to a value. */
            TZrBool hasNativeInlineArgument = ZR_FALSE;
            if (!usesIsolatedReadonlyAggregateCallWindow &&
                pendingReceiverSlot == ZR_PARSER_SLOT_NONE && !hasSpreadArgument &&
                argsToCompile != ZR_NULL) {
                for (TZrSize index = 0u; index < argsToCompile->count; index++) {
                    SZrInferredType type;
                    ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
                    if (ZrParser_ExpressionType_Infer(cs, argsToCompile->nodes[index], &type)) {
                        SZrTypePrototypeInfo *prototype = find_compiler_type_prototype(cs, type.typeName);
                        hasNativeInlineArgument |= prototype != ZR_NULL && prototype->isImportedNative &&
                                prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT &&
                                compiler_type_prototype_serializes_to_runtime(cs, prototype) &&
                                type.referenceAccess == ZR_REFERENCE_ACCESS_NONE;
                    }
                    ZrParser_InferredType_Free(cs->state, &type);
                }
            }
            if (hasNativeInlineArgument) {
                TZrSize isolatedSlot = cs->maxStackSlotCount;
                if (isolatedSlot + argsToCompile->count > UINT16_MAX) {
                    ZrParser_Compiler_Error(cs, "Native aggregate call window exceeds the stack slot limit", member->location);
                    free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                    free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                    ZrParser_InferredType_Free(cs->state, &contractReturnType);
                    goto cleanup;
                }
                for (TZrSize index = 0u; index <= argsToCompile->count; index++) {
                    if (!compiler_register_isolated_call_window_slot(cs,
                            (TZrUInt32)(isolatedSlot + index), (TZrUInt32)isolatedSlot,
                            (TZrUInt32)argsToCompile->count)) {
                        ZrParser_Compiler_Error(cs, "Failed to reserve native aggregate call window", member->location);
                        free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                        free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                        ZrParser_InferredType_Free(cs->state, &contractReturnType);
                        goto cleanup;
                    }
                }
                emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                        (TZrUInt16)isolatedSlot, (TZrInt32)currentSlot));
                currentSlot = (TZrUInt32)isolatedSlot;
                argBaseSlot = currentSlot + 1u;
                usesIsolatedReadonlyAggregateCallWindow = ZR_TRUE;
                isolatedReadonlyAggregateCallableSlot = currentSlot;
            }

            if (activeCallMemberInfo != ZR_NULL &&
                pendingReceiverSlot != ZR_PARSER_SLOT_NONE &&
                activeCallMemberInfo->receiverEffect !=
                        ZR_CANONICAL_RECEIVER_NONE) {
                activeReceiverLoanId =
                        pendingReceiverSemanticPlace != ZR_PLACE_ID_INVALID
                                ? compiler_semantic_ir_begin_receiver_call_place(
                                          cs,
                                          pendingReceiverSemanticPlace,
                                          activeCallMemberInfo->receiverEffect,
                                          member->location)
                                : compiler_semantic_ir_begin_receiver_call(
                                          cs,
                                          pendingReceiverSlot,
                                          activeCallMemberInfo->receiverEffect,
                                          member->location);
                if (activeReceiverLoanId == ZR_SEMANTIC_LOAN_ID_INVALID) {
                    ZrParser_Compiler_Error(
                            cs,
                            "Failed to record receiver borrow in pre-SemIR",
                            member->location);
                    free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                    free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                    ZrParser_InferredType_Free(cs->state, &contractReturnType);
                    goto cleanup;
                }
            }

            if (argsToCompile != ZR_NULL) {
                reserve_argument_window(cs, argBaseSlot, argsToCompile->count);
                if (hasSpreadArgument) {
                    const SZrArray *spreadParameterTypes =
                            hasResolvedMemberSignature
                                    ? &resolvedMemberSignature.parameterTypes
                                    : (activeCallMemberInfo != ZR_NULL
                                               ? &activeCallMemberInfo->parameterTypes
                                               : (hasResolvedFunctionSignature
                                                          ? &resolvedFunctionSignature.parameterTypes
                                                          : ZR_NULL));
                    const SZrArray *spreadParameterPassingModes =
                            hasResolvedMemberSignature
                                    ? &resolvedMemberSignature.parameterPassingModes
                                    : (activeCallMemberInfo != ZR_NULL
                                               ? &activeCallMemberInfo->parameterPassingModes
                                               : (hasResolvedFunctionSignature
                                                          ? &resolvedFunctionSignature.parameterPassingModes
                                                          : ZR_NULL));

                    for (TZrSize j = 0u; j < argsToCompile->count; j++) {
                        SZrAstNode *argNode = argsToCompile->nodes[j];
                        SZrAstNode *expression = argNode;
                        TZrUInt32 argSlot =
                                argBaseSlot + (TZrUInt32)j;
                        TZrBool isSpreadArgument =
                                argNode != ZR_NULL &&
                                argNode->type == ZR_AST_SPREAD_ARGUMENT;

                        if (isSpreadArgument) {
                            expression =
                                    argNode->data.spreadArgument.expression;
                        }
                        if (expression == ZR_NULL) {
                            ZrParser_Compiler_Error(
                                    cs,
                                    "Spread argument requires an expression",
                                    argNode != ZR_NULL
                                            ? argNode->location
                                            : member->location);
                            break;
                        }
                        compiler_ensure_stack_slot_available(cs, argSlot);
                        compiler_step_over_later_struct_arguments(
                                cs, expression, spreadParameterTypes, j, argsToCompile->count, argBaseSlot);
                        if (!isSpreadArgument &&
                            spreadParameterTypes != ZR_NULL &&
                            j < spreadParameterTypes->length) {
                            const SZrInferredType *expectedType =
                                    (const SZrInferredType *)ZrCore_Array_Get(
                                            (SZrArray *)spreadParameterTypes, j);
                            EZrParameterPassingMode passingMode =
                                    ZR_PARAMETER_PASSING_MODE_VALUE;
                            if (spreadParameterPassingModes != ZR_NULL &&
                                j < spreadParameterPassingModes->length) {
                                const EZrParameterPassingMode *modePtr =
                                        (const EZrParameterPassingMode *)ZrCore_Array_Get(
                                                (SZrArray *)spreadParameterPassingModes,
                                                j);
                                if (modePtr != ZR_NULL) {
                                    passingMode = *modePtr;
                                }
                            }
                            if (compile_call_argument_into_slot(
                                        cs,
                                        expression,
                                        argSlot,
                                        passingMode,
                                        expectedType,
                                        call_parameter_uses_managed_reference(
                                                resolvedFunctionType != ZR_NULL
                                                        ? function_call_parameter_forms(resolvedFunctionType)
                                                        : member_call_parameter_forms(activeCallMemberInfo), j)) == ZR_PARSER_SLOT_NONE ||
                                cs->hasError) {
                                break;
                            }
                            if (expectedType != ZR_NULL &&
                                !(resolvedFunctionType != ZR_NULL &&
                                  resolved_function_call_skips_native_boundary_conversion(
                                          cs,
                                          resolvedFunctionType,
                                          expression,
                                          j,
                                          expectedType)) &&
                                !emit_argument_conversion_if_needed(
                                        cs, expression, argSlot, expectedType)) {
                                break;
                            }
                            if (!note_argument_stack_slot_type(
                                        cs,
                                        argSlot,
                                        expectedType,
                                        ZR_PARAMETER_SOURCE_VALUE,
                                        ZR_FALSE)) {
                                break;
                            }
                        } else if (compile_expression_into_slot(
                                           cs, expression, argSlot) ==
                                           ZR_PARSER_SLOT_NONE ||
                                   cs->hasError) {
                            break;
                        }
                    }
                    if (cs->hasError) {
                        free_resolved_call_signature(
                                cs->state, &resolvedFunctionSignature);
                        free_resolved_call_signature(
                                cs->state, &resolvedMemberSignature);
                        ZrParser_InferredType_Free(
                                cs->state, &contractReturnType);
                        goto cleanup;
                    }
                    argCount += (TZrUInt32)argsToCompile->count;
                    spreadPrefixArgumentCount = argCount - 1u;
                } else if (activeCallMemberInfo != ZR_NULL) {
                    if (argsToCompile != call->args) {
                        compiledMemberArgCount = (TZrUInt32)argsToCompile->count;
                        if (!(hasResolvedMemberSignature
                                      ? compile_arguments_against_member_resolved_signature(cs,
                                                                                            call,
                                                                                            argsToCompile,
                                                                                            activeCallMemberInfo,
                                                                                            &resolvedMemberSignature,
                                                                                            argBaseSlot,
                                                                                            usesIsolatedReadonlyAggregateCallWindow)
                                      : compile_arguments_against_member_signature(cs,
                                                                                   call,
                                                                                   argsToCompile,
                                                                                   activeCallMemberInfo,
                                                                                   argBaseSlot,
                                                                                   usesIsolatedReadonlyAggregateCallWindow))) {
                            if (argsToCompile != call->args && argsToCompile != ZR_NULL) {
                                ZrParser_AstNodeArray_Free(cs->state, argsToCompile);
                            }
                            free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                            free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                            ZrParser_InferredType_Free(cs->state, &contractReturnType);
                            goto cleanup;
                        }
                    } else if (!compile_arguments_against_imported_member_metadata(cs,
                                                                                   call,
                                                                                   activeCallMemberInfo,
                                                                                   hasResolvedMemberSignature
                                                                                           ? &resolvedMemberSignature
                                                                                           : ZR_NULL,
                                                                                   member->location,
                                                                                   argBaseSlot,
                                                                                   usesIsolatedReadonlyAggregateCallWindow,
                                                                                   &compiledMemberArgCount)) {
                        if (argsToCompile != call->args && argsToCompile != ZR_NULL) {
                            ZrParser_AstNodeArray_Free(cs->state, argsToCompile);
                        }
                        free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                        free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                        ZrParser_InferredType_Free(cs->state, &contractReturnType);
                        goto cleanup;
                    }
                    argCount += compiledMemberArgCount;
                } else if (resolvedFunctionType != ZR_NULL) {
                    if (!(hasResolvedFunctionSignature
                                  ? compile_arguments_against_function_resolved_signature(cs,
                                                                                          call,
                                                                                          argsToCompile,
                                                                                          resolvedFunctionType,
                                                                                          &resolvedFunctionSignature,
                                                                                          argBaseSlot,
                                                                                          usesIsolatedReadonlyAggregateCallWindow)
                                  : compile_arguments_against_function_signature(cs,
                                                                                 call,
                                                                                 argsToCompile,
                                                                                 resolvedFunctionType,
                                                                                 argBaseSlot,
                                                                                 usesIsolatedReadonlyAggregateCallWindow))) {
                        if (argsToCompile != call->args && argsToCompile != ZR_NULL) {
                            ZrParser_AstNodeArray_Free(cs->state, argsToCompile);
                        }
                        free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                        free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                        ZrParser_InferredType_Free(cs->state, &contractReturnType);
                        goto cleanup;
                    }
                    argCount += (TZrUInt32)argsToCompile->count;
                } else {
                    for (TZrSize j = 0; j < argsToCompile->count; j++) {
                        SZrAstNode *argNode = argsToCompile->nodes[j];
                        if (argNode != ZR_NULL) {
                            compiler_ensure_stack_slot_available(cs, argBaseSlot + (TZrUInt32)j);
                            TZrUInt32 argSlot =
                                    compile_scalar_argument_into_slot(cs, argNode, argBaseSlot + (TZrUInt32)j);
                            if (argSlot == ZR_PARSER_SLOT_NONE || cs->hasError) {
                                if (argsToCompile != call->args && argsToCompile != ZR_NULL) {
                                    ZrParser_AstNodeArray_Free(cs->state, argsToCompile);
                                }
                                free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                                free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                                ZrParser_InferredType_Free(cs->state, &contractReturnType);
                                goto cleanup;
                            }
                        }
                    }
                    argCount += (TZrUInt32)argsToCompile->count;
                }
            }

            if (compile_expression_is_testing_throws_call(activeCallMemberInfo, call)) {
                SZrAstNode *genericArgument = call->genericArguments->nodes[0];
                SZrTypeValue expectedTypeIdentity;
                TZrUInt32 hiddenArgumentSlot = argBaseSlot + compiledMemberArgCount;

                compiler_ensure_stack_slot_available(cs, hiddenArgumentSlot);
                if (!compiler_build_type_identity_value(cs,
                                                        &genericArgument->data.type,
                                                        genericArgument->location,
                                                        &expectedTypeIdentity)) {
                    if (argsToCompile != call->args && argsToCompile != ZR_NULL) {
                        ZrParser_AstNodeArray_Free(cs->state, argsToCompile);
                    }
                    free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                    free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                    ZrParser_InferredType_Free(cs->state, &contractReturnType);
                    goto cleanup;
                }
                emit_constant_to_slot(cs, hiddenArgumentSlot, &expectedTypeIdentity);
                argCount++;
                compiledMemberArgCount++;
            }

            if (activeCallMemberInfo != ZR_NULL) {
                hasContractReturnType = infer_member_call_contract_return_type(
                        cs,
                        activeCallMemberInfo,
                        call,
                        &contractReturnType);
            }

            if (!compiler_semantic_ir_activate_receiver_call(
                        cs, activeReceiverLoanId, member->location)) {
                ZrParser_Compiler_Error(
                        cs,
                        "Failed to activate receiver borrow in pre-SemIR",
                        member->location);
                if (argsToCompile != call->args && argsToCompile != ZR_NULL) {
                    ZrParser_AstNodeArray_Free(cs->state, argsToCompile);
                }
                free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                ZrParser_InferredType_Free(cs->state, &contractReturnType);
                goto cleanup;
            }

            if (hasSpreadArgument && pendingContiguousViewCall) {
                ZrParser_Compiler_Error(
                        cs,
                        "Spread arguments are not supported by contiguous view intrinsics",
                        member->location);
                free_resolved_call_signature(
                        cs->state, &resolvedFunctionSignature);
                free_resolved_call_signature(
                        cs->state, &resolvedMemberSignature);
                ZrParser_InferredType_Free(cs->state, &contractReturnType);
                goto cleanup;
            }

            if (pendingContiguousViewCall) {
                const SZrInferredType *loweredResultType =
                        hasResolvedMemberSignature
                                ? &resolvedMemberSignature.returnType
                                : (hasContractReturnType
                                           ? &contractReturnType
                                           : ZR_NULL);
                EZrCompilerContiguousViewLoweringResult loweringResult;

                usePreferredCallResultSlot =
                        preferredDirectMemberCallResultSlot !=
                                ZR_PARSER_SLOT_NONE &&
                        currentSlot ==
                                preferredDirectMemberCallResultSlot + 1u;
                if (usePreferredCallResultSlot) {
                    callResultSlot = preferredDirectMemberCallResultSlot;
                }
                compiler_ensure_stack_slot_available(
                        cs, pendingReceiverSourceSlot);
                loweringResult = compiler_contiguous_view_lower_member_call(
                        cs,
                        activeCallMemberInfo,
                        pendingContiguousViewReceiverTypeName,
                        pendingReceiverSourceSlot,
                        pendingReceiverSemanticPlace,
                        argBaseSlot,
                        argCount,
                        argsToCompile,
                        callResultSlot,
                        loweredResultType,
                        member->location);
                if (loweringResult != ZR_COMPILER_CONTIGUOUS_VIEW_LOWERED) {
                    if (!cs->hasError) {
                        ZrParser_Compiler_Error(
                                cs,
                                "Failed to lower contiguous view operation",
                                member->location);
                    }
                    if (argsToCompile != call->args && argsToCompile != ZR_NULL) {
                        ZrParser_AstNodeArray_Free(cs->state, argsToCompile);
                    }
                    free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                    free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                    ZrParser_InferredType_Free(cs->state, &contractReturnType);
                    goto cleanup;
                }
                currentSlot = callResultSlot;
            } else {
            {
                TZrUInt16 directMemberCallCacheIndex = 0;
                TZrBool useKnownVmDirectMemberCallOpcode = ZR_FALSE;
                TZrBool useKnownNativeDirectMemberCallOpcode = ZR_FALSE;
                TZrBool useResolvedFunctionMetaCallOpcode =
                        activeCallMemberInfo == ZR_NULL &&
                        resolved_function_call_uses_meta_call_opcode(resolvedFunctionType);
                TZrBool useDynamicCallOpcode =
                        activeCallMemberInfo == ZR_NULL &&
                        !useResolvedFunctionMetaCallOpcode &&
                        resolvedFunctionType == ZR_NULL &&
                        !hasResolvedFunctionSignature;
                TZrBool useKnownVmMemberCallOpcode =
                        activeCallMemberInfo != ZR_NULL &&
                        !useMetaCallOpcode &&
                        activeCallMemberInfo->callBindingLocationKind != ZR_CALL_BINDING_RELOCATION_VM_MODULE &&
                        activeCallMemberInfo->compiledFunction != ZR_NULL;
                TZrBool emitMetaCallOpcode = useMetaCallOpcode || useResolvedFunctionMetaCallOpcode;
                if (emitMetaCallOpcode && !hasSpreadArgument &&
                    activeCallMemberInfo != ZR_NULL) {
                    TZrUInt16 metaBindingCacheIndex;
                    if (!reserve_meta_call_binding_cache(
                                cs,
                                pendingDirectMemberCallMemberEntryIndex,
                                activeCallMemberInfo,
                                argCount,
                                &metaBindingCacheIndex,
                                member->location)) {
                        goto cleanup;
                    }
                }
                usePreferredCallResultSlot =
                        preferredDirectMemberCallResultSlot != ZR_PARSER_SLOT_NONE &&
                        pendingReceiverSlot == ZR_PARSER_SLOT_NONE &&
                        currentSlot == preferredDirectMemberCallResultSlot + 1u;
                if (usePreferredCallResultSlot) {
                    callResultSlot = preferredDirectMemberCallResultSlot;
                }
                if (!hasSpreadArgument &&
                    pendingDirectMemberCallMemberEntryIndex != ZR_PARSER_MEMBER_ID_NONE &&
                    activeCallMemberInfo != ZR_NULL &&
                    !emitMetaCallOpcode &&
                    pendingReceiverSlot != ZR_PARSER_SLOT_NONE &&
                    activeCallMemberInfo->compiledFunction != ZR_NULL &&
                    activeCallMemberInfo->compiledFunction->closureValueLength == 0) {
                    if (!reserve_member_slot_get_cache(cs,
                                                       pendingDirectMemberCallMemberEntryIndex,
                                                       activeCallMemberInfo,
                                                       argCount,
                                                       &directMemberCallCacheIndex,
                                                       member->location)) {
                        if (argsToCompile != call->args && argsToCompile != ZR_NULL) {
                            ZrParser_AstNodeArray_Free(cs->state, argsToCompile);
                        }
                        free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                        free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                        ZrParser_InferredType_Free(cs->state, &contractReturnType);
                        goto cleanup;
                    }
                    useKnownVmDirectMemberCallOpcode = ZR_TRUE;
                } else if (!hasSpreadArgument &&
                           pendingDirectMemberCallMemberEntryIndex != ZR_PARSER_MEMBER_ID_NONE &&
                           activeCallMemberInfo != ZR_NULL &&
                           !emitMetaCallOpcode &&
                           pendingReceiverSlot != ZR_PARSER_SLOT_NONE &&
                           activeCallMemberInfo->compiledFunction == ZR_NULL) {
                    if (!reserve_member_slot_get_cache(cs,
                                                       pendingDirectMemberCallMemberEntryIndex,
                                                       activeCallMemberInfo,
                                                       argCount,
                                                       &directMemberCallCacheIndex,
                                                       member->location)) {
                        if (argsToCompile != call->args && argsToCompile != ZR_NULL) {
                            ZrParser_AstNodeArray_Free(cs->state, argsToCompile);
                        }
                        free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                        free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                        ZrParser_InferredType_Free(cs->state, &contractReturnType);
                        goto cleanup;
                    }
                    if (cs->currentFunction->callSiteCaches[directMemberCallCacheIndex].binding.contract.bindingKind ==
                                ZR_CALL_BINDING_INTERFACE ||
                        cs->currentFunction->callSiteCaches[directMemberCallCacheIndex].binding.contract.bindingKind ==
                                ZR_CALL_BINDING_VIRTUAL ||
                        cs->currentFunction->callSiteCaches[directMemberCallCacheIndex].bindingLocation.kind ==
                                ZR_CALL_BINDING_RELOCATION_VM_MODULE) {
                        useKnownVmDirectMemberCallOpcode = ZR_TRUE;
                    } else {
                        useKnownNativeDirectMemberCallOpcode = ZR_TRUE;
                    }
                }
                EZrInstructionCode callOpcode =
                        hasSpreadArgument
                                ? ZR_INSTRUCTION_ENUM(FUNCTION_CALL_SPREAD)
                                : cs->isInTailCallContext && !pendingInlineCompiledMemberCall
                                ? (emitMetaCallOpcode
                                           ? ZR_INSTRUCTION_ENUM(META_TAIL_CALL)
                                           : (useDynamicCallOpcode
                                                      ? ZR_INSTRUCTION_ENUM(DYN_TAIL_CALL)
                                                      : (useKnownVmMemberCallOpcode
                                                                 ? ZR_INSTRUCTION_ENUM(KNOWN_VM_TAIL_CALL)
                                                                 : ZR_INSTRUCTION_ENUM(FUNCTION_TAIL_CALL))))
                                : (emitMetaCallOpcode
                                           ? ZR_INSTRUCTION_ENUM(META_CALL)
                                           : (useDynamicCallOpcode
                                                      ? ZR_INSTRUCTION_ENUM(DYN_CALL)
                                                      : (useKnownVmMemberCallOpcode
                                                                 ? ZR_INSTRUCTION_ENUM(KNOWN_VM_CALL)
                                                                 : ZR_INSTRUCTION_ENUM(FUNCTION_CALL))));
                if (useKnownVmDirectMemberCallOpcode || useKnownNativeDirectMemberCallOpcode) {
                    TZrUInt32 windowSlot;

                    if (pendingDirectMemberCallResultSlot != ZR_PARSER_SLOT_NONE) {
                        callResultSlot = pendingDirectMemberCallResultSlot;
                    }
                    /* The instruction has one operand for the window and the result. */
                    windowSlot = usesIsolatedReadonlyAggregateCallWindow ? currentSlot : callResultSlot;
                    if (!(useKnownVmDirectMemberCallOpcode
                                  ? emit_known_vm_member_call_cached(cs,
                                                                     windowSlot,
                                                                     directMemberCallCacheIndex,
                                                                     member->location)
                                  : emit_known_native_member_call_cached(cs,
                                                                         windowSlot,
                                                                         directMemberCallCacheIndex,
                                                                         argCount,
                                                                         member->location))) {
                        if (argsToCompile != call->args && argsToCompile != ZR_NULL) {
                            ZrParser_AstNodeArray_Free(cs->state, argsToCompile);
                        }
                        free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                        free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                        ZrParser_InferredType_Free(cs->state, &contractReturnType);
                        goto cleanup;
                    }
                    if (windowSlot != callResultSlot) {
                        emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                                                  (TZrUInt16)callResultSlot, (TZrInt32)windowSlot));
                    }
                } else if (pendingOptionalReceiverMemberName != ZR_NULL) {
                    TZrUInt16 optionalCacheIndex;
                    TZrUInt32 optionalMemberId = compiler_get_or_add_member_entry(
                            cs, pendingOptionalReceiverMemberName);
                    if (optionalMemberId == ZR_PARSER_MEMBER_ID_NONE ||
                        !reserve_member_slot_get_cache(cs, optionalMemberId, ZR_NULL,
                                hasSpreadArgument ? spreadPrefixArgumentCount : argCount,
                                &optionalCacheIndex, member->location)) goto cleanup;
                    cs->currentFunction->callSiteCaches[optionalCacheIndex].kind =
                            hasSpreadArgument ? ZR_FUNCTION_CALLSITE_CACHE_KIND_DYN_MEMBER_CALL_SPREAD
                            : cs->isInTailCallContext ? ZR_FUNCTION_CALLSITE_CACHE_KIND_DYN_MEMBER_TAIL_CALL
                            : ZR_FUNCTION_CALLSITE_CACHE_KIND_DYN_MEMBER_CALL;
                    emit_instruction(cs, create_instruction_2(
                            hasSpreadArgument ? ZR_INSTRUCTION_ENUM(FUNCTION_CALL_SPREAD)
                            : cs->isInTailCallContext ? ZR_INSTRUCTION_ENUM(SUPER_DYN_TAIL_CALL_CACHED)
                            : ZR_INSTRUCTION_ENUM(SUPER_DYN_CALL_CACHED),
                            (TZrUInt16)callResultSlot, (TZrUInt16)currentSlot,
                            hasSpreadArgument ? (TZrUInt16)spreadPrefixArgumentCount : optionalCacheIndex));
                } else {
                    if (!emitMetaCallOpcode &&
                        activeCallMemberInfo == ZR_NULL &&
                        resolvedFunctionType != ZR_NULL &&
                        resolvedFunctionType->isCallableValueBinding &&
                        hasResolvedFunctionSignature &&
                        !compiler_record_typed_call_binding(cs, &resolvedFunctionSignature,
                                                            (TZrUInt32)resolvedFunctionSignature.parameterTypes.length,
                                                            member->location)) {
                        goto cleanup;
                    }
                    if (!hasSpreadArgument && !emitMetaCallOpcode &&
                        !(activeCallMemberInfo == ZR_NULL && resolvedFunctionType != ZR_NULL &&
                          resolvedFunctionType->isCallableValueBinding) &&
                        !compiler_record_known_call_binding(cs, activeCallMemberInfo, argCount, member->location)) {
                        goto cleanup;
                    }
                    emit_instruction(cs,
                                     create_instruction_2(callOpcode,
                                                          (TZrUInt16)callResultSlot,
                                                          (TZrUInt16)currentSlot,
                                                          (TZrUInt16)(hasSpreadArgument
                                                                          ? spreadPrefixArgumentCount
                                                                          : argCount)));
                }
                if (cs->preSemanticIrInitialized) {
                    TZrUInt32 semanticArgumentCount = argCount;
                    const SZrInferredType *semanticResultType = ZR_NULL;
                    TZrSymbolId semanticSymbolId = ZR_SEMANTIC_ID_INVALID;
                    EZrSemanticIrOpcode semanticCallOpcode =
                            emitMetaCallOpcode
                                    ? ZR_SEMANTIC_IR_CALL_META
                                    : ZR_SEMANTIC_IR_CALL_TYPED;
                    TZrBool semanticCallSupported =
                            hasSpreadArgument ? ZR_FALSE : ZR_TRUE;

                    if (activeCallMemberInfo != ZR_NULL) {
                        semanticResultType =
                                hasResolvedMemberSignature
                                        ? &resolvedMemberSignature.returnType
                                        : (hasContractReturnType
                                                   ? &contractReturnType
                                                   : ZR_NULL);
                        semanticSymbolId = activeCallMemberInfo->symbolId;
                        if (!emitMetaCallOpcode &&
                            (activeCallMemberInfo->callBindingFact.bindingKind ==
                                     ZR_CALL_BINDING_INTERFACE ||
                             activeCallMemberInfo->callBindingFact.bindingKind ==
                                     ZR_CALL_BINDING_VIRTUAL)) {
                            semanticCallOpcode = ZR_SEMANTIC_IR_CALL_VIRTUAL;
                        }
                    } else if (resolvedFunctionType != ZR_NULL) {
                        semanticResultType =
                                hasResolvedFunctionSignature
                                        ? &resolvedFunctionSignature.returnType
                                        : &resolvedFunctionType->returnType;
                        semanticSymbolId = resolvedFunctionType->symbolId;
                    } else {
                        semanticCallSupported = ZR_FALSE;
                    }
                    /* The direct member-call bridge uses the receiver as the
                     * typed callee operand. Runtime argCount also includes
                     * that receiver, so only the following explicit argument
                     * slots belong in the remaining semantic operands. */
                    if (pendingReceiverSlot != ZR_PARSER_SLOT_NONE &&
                        semanticArgumentCount > 0U) {
                        semanticArgumentCount--;
                    }
                    if (semanticCallSupported &&
                        !compiler_semantic_cfg_try_call_arguments_are_exact(
                                cs,
                                call,
                                activeCallMemberInfo != ZR_NULL
                                        ? (hasResolvedMemberSignature
                                                   ? &resolvedMemberSignature
                                                   : ZR_NULL)
                                        : (hasResolvedFunctionSignature
                                                   ? &resolvedFunctionSignature
                                                   : ZR_NULL),
                                argBaseSlot)) {
                        semanticCallSupported = ZR_FALSE;
                    }
                    if (!semanticCallSupported) {
                        compiler_semantic_ir_forget_unrecorded_result(
                                cs, callResultSlot, semanticResultType);
                        if (cs->preSemanticIrCfgActive &&
                            !compiler_semantic_cfg_abandon(cs)) {
                            ZrParser_Compiler_Error(
                                    cs,
                                    "Failed to abandon unsupported call in pre-execution Semantic IR",
                                    member->location);
                            goto cleanup;
                        }
                    } else if (!compiler_semantic_ir_lower_call(
                                cs,
                                semanticCallOpcode,
                                pendingReceiverSlot != ZR_PARSER_SLOT_NONE
                                        ? pendingReceiverSlot
                                        : currentSlot,
                                activeReceiverLoanId,
                                argBaseSlot,
                                semanticArgumentCount,
                                callResultSlot,
                                semanticResultType,
                                semanticSymbolId,
                                member,
                                member->location)) {
                        ZrParser_Compiler_Error(
                                cs,
                                "Failed to lower call through pre-execution Semantic IR",
                                member->location);
                        goto cleanup;
                    }
                }
            }
            }
            if (usesIsolatedReadonlyAggregateCallWindow) {
                release_readonly_aggregate_call_window(
                        cs, isolatedReadonlyAggregateCallableSlot);
            }
            {
                const SZrInferredType *memberReturnType =
                        hasResolvedMemberSignature
                                ? &resolvedMemberSignature.returnType
                                : (hasContractReturnType
                                           ? &contractReturnType
                                           : ZR_NULL);
                TZrBool returnsReference =
                        memberReturnType != ZR_NULL &&
                        memberReturnType->referenceAccess !=
                                ZR_REFERENCE_ACCESS_NONE;
                TZrBool receiverLoanRecorded =
                        returnsReference &&
                        activeReceiverLoanId != ZR_SEMANTIC_LOAN_ID_INVALID
                                ? compiler_semantic_ir_project_receiver_call_result(
                                          cs,
                                          activeReceiverLoanId,
                                          callResultSlot,
                                          member->location)
                                : compiler_semantic_ir_end_receiver_call(
                                          cs,
                                          activeReceiverLoanId,
                                          member->location);

                if (!receiverLoanRecorded) {
                    ZrParser_Compiler_Error(
                            cs,
                            returnsReference
                                    ? "Failed to project receiver borrow into reference call result"
                                    : "Failed to end receiver borrow in pre-SemIR",
                            member->location);
                    if (argsToCompile != call->args &&
                        argsToCompile != ZR_NULL) {
                        ZrParser_AstNodeArray_Free(
                                cs->state, argsToCompile);
                    }
                    free_resolved_call_signature(
                            cs->state, &resolvedFunctionSignature);
                    free_resolved_call_signature(
                            cs->state, &resolvedMemberSignature);
                    ZrParser_InferredType_Free(
                            cs->state, &contractReturnType);
                    goto cleanup;
                }
            }
            if (syncStructConstructorReceiverToResult) {
                emit_instruction(cs,
                                 create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                                      (TZrUInt16)callResultSlot,
                                                      (TZrInt32)pendingReceiverSlot));
            }
            if (storeBackCount != 0u && pendingReceiverSlot != ZR_PARSER_SLOT_NONE &&
                !emit_member_chain_store_backs(cs, storeBacks, storeBackCount, pendingReceiverSlot)) {
                goto cleanup;
            }
            storeBackCount = 0u;
            if (pendingReceiverSlot != ZR_PARSER_SLOT_NONE &&
                pendingReceiverWritebackSlot != ZR_PARSER_SLOT_NONE) {
                if (pendingReceiverWritebackSlot == propertyReferenceSlot ||
                    compiler_stack_slot_is_reference_parameter(cs, pendingReceiverWritebackSlot)) {
                    if (!compiler_property_reference_store(cs,
                                                           pendingReceiverWritebackSlot,
                                                           pendingReceiverSlot,
                                                           member->location)) {
                        goto cleanup;
                    }
                } else {
                    emit_instruction(cs,
                                     create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                                          (TZrUInt16)pendingReceiverWritebackSlot,
                                                          (TZrInt32)pendingReceiverSlot));
                }
            }
            if (pendingDirectMemberCallResultSlot != ZR_PARSER_SLOT_NONE) {
                currentSlot = pendingDirectMemberCallResultSlot;
            } else if (usePreferredCallResultSlot) {
                currentSlot = callResultSlot;
            } else if (usesIsolatedReadonlyAggregateCallWindow) {
                currentSlot = callResultSlot;
            }
            if (activeCallMemberInfo != ZR_NULL && !hasContractReturnType) {
                hasContractReturnType =
                        infer_member_call_contract_return_type(cs, activeCallMemberInfo, call, &contractReturnType);
            }
            if (!note_call_result_stack_slot_type(
                        cs,
                        currentSlot,
                        hasResolvedMemberSignature
                                ? &resolvedMemberSignature.returnType
                                : (hasResolvedFunctionSignature
                                           ? &resolvedFunctionSignature.returnType
                                           : (hasContractReturnType
                                                      ? &contractReturnType
                                                      : (resolvedFunctionType != ZR_NULL ? &resolvedFunctionType->returnType
                                                                                         : ZR_NULL))))) {
                if (argsToCompile != call->args && argsToCompile != ZR_NULL) {
                    ZrParser_AstNodeArray_Free(cs->state, argsToCompile);
                }
                free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
                free_resolved_call_signature(cs->state, &resolvedMemberSignature);
                ZrParser_InferredType_Free(cs->state, &contractReturnType);
                goto cleanup;
            }
            collapse_stack_to_slot(cs, currentSlot);
            pendingReceiverSlot = ZR_PARSER_SLOT_NONE;
            pendingReceiverWritebackSlot = ZR_PARSER_SLOT_NONE;
            propertyReferenceSlot = ZR_PARSER_SLOT_NONE;
            pendingReceiverSourceSlot = ZR_PARSER_SLOT_NONE;
            pendingReceiverSemanticPlace = ZR_PLACE_ID_INVALID;
            currentSemanticPlace = ZR_PLACE_ID_INVALID;
            pendingDirectMemberCallResultSlot = ZR_PARSER_SLOT_NONE;
            pendingReceiverRequiresBinding = ZR_FALSE;
            pendingOptionalReceiverMemberName = ZR_NULL;
            pendingDirectMemberCallIsStructConstructor = ZR_FALSE;
            pendingInlineCompiledMemberCall = ZR_FALSE;
            pendingContiguousViewCall = ZR_FALSE;
            pendingContiguousViewReceiverTypeName = ZR_NULL;
            pendingDirectMemberCallMemberEntryIndex = ZR_PARSER_MEMBER_ID_NONE;
            if (hasResolvedMemberSignature) {
                rootTypeName = get_type_name_from_inferred_type(cs, &resolvedMemberSignature.returnType);
            } else if (hasResolvedFunctionSignature) {
                rootTypeName = get_type_name_from_inferred_type(cs, &resolvedFunctionSignature.returnType);
            } else if (hasContractReturnType) {
                rootTypeName = get_type_name_from_inferred_type(cs, &contractReturnType);
            } else {
                rootTypeName = activeCallMemberInfo != ZR_NULL ? activeCallMemberInfo->returnTypeName : pendingCallResultTypeName;
            }
            rootOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
            pendingCallResultTypeName = ZR_NULL;
            pendingCallMemberInfo = ZR_NULL;
            rootIsTypeReference = ZR_FALSE;

            /* The next call in the chain would put its receiver or first argument after this result, where the view
             * of this call is. That slot has the layout of the viewed struct. */
            if (i + 1u < members->count &&
                (i + 2u < members->count || members->nodes[i + 1u]->type == ZR_AST_FUNCTION_CALL) &&
                compiler_stack_slot_is_receiver_view(cs, currentSlot + 1u) &&
                !type_name_is_inline_struct_or_union_prototype(cs, rootTypeName)) {
                const TZrUInt32 chainSlot = allocate_fresh_stack_slot_after(cs, currentSlot + 1u);

                if (chainSlot != ZR_PARSER_SLOT_NONE) {
                    emit_instruction(cs,
                                     create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                                          (TZrUInt16)chainSlot,
                                                          (TZrInt32)currentSlot));
                    currentSlot = chainSlot;
                }
            }

            if (type_name_is_function(rootTypeName) && call_passes_frame_reference(cs, call)) {
                ZrParser_Compiler_Error(
                        cs,
                        "The returned function could keep a reference to a local variable; pass a field or an array "
                        "element instead",
                        member->location);
            }

            if (argsToCompile != call->args && argsToCompile != ZR_NULL) {
                ZrParser_AstNodeArray_Free(cs->state, argsToCompile);
            }
            free_resolved_call_signature(cs->state, &resolvedFunctionSignature);
            free_resolved_call_signature(cs->state, &resolvedMemberSignature);
            ZrParser_InferredType_Free(cs->state, &contractReturnType);
        }
    }

    if (!compiler_receiver_guard_finish(
                cs, &currentSlot, &receiverGuards, members->count)) {
        goto cleanup;
    }

    *ioCurrentSlot = currentSlot;
    if (ioRootTypeName != ZR_NULL) {
        *ioRootTypeName = rootTypeName;
    }
    if (ioRootIsTypeReference != ZR_NULL) {
        *ioRootIsTypeReference = rootIsTypeReference;
    }
    if (ioRootOwnershipQualifier != ZR_NULL) {
        *ioRootOwnershipQualifier = rootOwnershipQualifier;
    }

cleanup:
    cs->isInTailCallContext = chainInTailCallContext;
    cs->preservePropertyReferenceResult = keepsPropertyReference;
    compiler_receiver_guard_lowering_free(cs, &receiverGuards);
}
