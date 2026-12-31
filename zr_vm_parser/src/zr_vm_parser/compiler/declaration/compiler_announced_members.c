#include "compiler/declaration/compiler_announced_members.h"

#include "compiler/compiler_type_prototype_lifecycle.h"
#include "compiler/declaration/compiler_property.h"
#include "type_inference/type_inference_internal.h"

static void announced_member_init(SZrTypeMemberInfo *member, const SZrTypePrototypeInfo *info, SZrAstNode *declaration,
                                  EZrAstNodeType memberType, TZrSize order) {
    memset(member, 0, sizeof(*member));
    member->memberType = memberType;
    member->minArgumentCount = ZR_MEMBER_PARAMETER_COUNT_UNKNOWN;
    member->ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    member->gcBridgeKind = ZR_GC_BRIDGE_NONE;
    member->receiverQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    member->receiverEffect = ZR_CANONICAL_RECEIVER_NONE;
    member->declarationOrder = (TZrUInt32)order;
    member->declarationNode = declaration;
    member->metaType = ZR_META_ENUM_MAX;
    member->ownerTypeName = info->name;
    member->baseDefinitionOwnerTypeName = info->name;
    member->virtualSlotIndex = (TZrUInt32)-1;
    member->interfaceContractSlot = (TZrUInt32)-1;
    member->propertyIdentity = (TZrUInt32)-1;
    member->isAnnounced = ZR_TRUE;
    ZrCore_Value_ResetAsNull(&member->decoratorMetadataValue);
    ZrCore_Array_Construct(&member->parameterTypes);
    ZrCore_Array_Construct(&member->parameterNames);
    ZrCore_Array_Construct(&member->parameterHasDefaultValues);
    ZrCore_Array_Construct(&member->parameterDefaultValues);
    ZrCore_Array_Construct(&member->genericParameters);
    ZrCore_Array_Construct(&member->parameterPassingModes);
    ZrCore_Array_Construct(&member->decorators);
}

static void announced_member_set_meta(SZrTypeMemberInfo *member, const SZrIdentifier *meta) {
    if (meta != ZR_NULL) {
        member->name = meta->name;
        member->metaType = compiler_resolve_meta_type_name(meta->name);
        member->isMetaMethod = (TZrBool)(member->metaType != ZR_META_ENUM_MAX);
    }
}

/* Reads the parts of the declaration that a call needs. Returns false for members that are not announced. */
static TZrBool announced_member_describe(SZrCompilerState *cs, SZrTypeMemberInfo *member, SZrAstNode *declaration,
                                         SZrAstNodeArray **outParameters) {
    SZrType *returnType;
    SZrGenericDeclaration *generic = ZR_NULL;
    SZrAstNode *body = ZR_NULL;

    switch (declaration->type) {
        case ZR_AST_CLASS_METHOD: {
            SZrClassMethod *method = &declaration->data.classMethod;
            member->accessModifier = method->access;
            member->isStatic = method->isStatic;
            member->modifierFlags = method->modifierFlags;
            member->receiverQualifier = method->receiverQualifier;
            member->name = method->name != ZR_NULL ? method->name->name : ZR_NULL;
            returnType = method->returnType;
            generic = method->generic;
            body = method->body;
            *outParameters = method->params;
            break;
        }
        case ZR_AST_STRUCT_METHOD: {
            SZrStructMethod *method = &declaration->data.structMethod;
            member->accessModifier = method->access;
            member->isStatic = method->isStatic;
            member->receiverQualifier = method->receiverQualifier;
            member->name = method->name != ZR_NULL ? method->name->name : ZR_NULL;
            returnType = method->returnType;
            generic = method->generic;
            body = method->body;
            *outParameters = method->params;
            break;
        }
        case ZR_AST_CLASS_META_FUNCTION: {
            SZrClassMetaFunction *function = &declaration->data.classMetaFunction;
            member->accessModifier = function->access;
            member->isStatic = function->isStatic;
            member->modifierFlags = function->modifierFlags;
            announced_member_set_meta(member, function->meta);
            returnType = function->returnType;
            *outParameters = function->params;
            break;
        }
        case ZR_AST_STRUCT_META_FUNCTION: {
            SZrStructMetaFunction *function = &declaration->data.structMetaFunction;
            member->accessModifier = function->access;
            member->isStatic = function->isStatic;
            announced_member_set_meta(member, function->meta);
            returnType = function->returnType;
            *outParameters = function->params;
            break;
        }
        default:
            return ZR_FALSE;
    }
    if (member->name == ZR_NULL || (!member->isMetaMethod && (declaration->type == ZR_AST_CLASS_META_FUNCTION ||
                                                              declaration->type == ZR_AST_STRUCT_META_FUNCTION))) {
        return ZR_FALSE;
    }
    member->receiverEffect = get_member_receiver_effect(declaration);
    compiler_type_member_capture_structured_return_type(cs, member, returnType);
    /* The type of the returned value is not known before the body is compiled. */
    if (returnType == ZR_NULL && !member->isMetaMethod && compiler_member_body_returns_value(body)) {
        member->returnTypeName = ZrCore_String_CreateFromNative(cs->state, "object");
    }
    if (generic != ZR_NULL) {
        ZrCore_Array_Init(cs->state, &member->genericParameters, sizeof(SZrTypeGenericParameterInfo),
                          generic->params != ZR_NULL ? generic->params->count : 1u);
        compiler_collect_generic_parameter_info(cs, &member->genericParameters, generic);
    }
    return ZR_TRUE;
}

/* A class without a constructor gets one that runs the initializers of its fields and of its base class. */
static TZrBool announced_class_needs_constructor(SZrCompilerState *cs, const SZrTypePrototypeInfo *info,
                                                 const SZrAstNodeArray *members) {
    TZrBool hasInitializer = ZR_FALSE;

    for (TZrSize index = 0u; index < info->members.length; index++) {
        const SZrTypeMemberInfo *member = ZrCore_Array_Get((SZrArray *)&info->members, index);
        if (member->isMetaMethod && member->metaType == ZR_META_CONSTRUCTOR) {
            return ZR_FALSE;
        }
    }
    for (TZrSize index = 0u; members != ZR_NULL && index < members->count; index++) {
        const SZrAstNode *member = members->nodes[index];
        hasInitializer |= (TZrBool)(member != ZR_NULL && member->type == ZR_AST_CLASS_FIELD &&
                                    !member->data.classField.isStatic && member->data.classField.init != ZR_NULL);
    }
    return (TZrBool)(hasInitializer || compiler_type_has_parameterless_constructor(cs, info->extendsTypeName));
}

static TZrBool announce_property(SZrCompilerState *cs, SZrTypePrototypeInfo *info, SZrAstNode *declaration,
                                 TZrSize order) {
    const TZrSize firstMember = info->members.length;

    if (!compiler_property_bind(cs, info, declaration, info->name,
                                info->type == ZR_OBJECT_PROTOTYPE_TYPE_CLASS ? ZR_COMPILER_PROPERTY_CONTAINER_CLASS
                                                                             : ZR_COMPILER_PROPERTY_CONTAINER_STRUCT,
                                (TZrUInt32)order, ZR_FALSE)) {
        return ZR_FALSE;
    }
    for (TZrSize index = firstMember; index < info->members.length; index++) {
        SZrTypeMemberInfo *member = ZrCore_Array_Get(&info->members, index);
        member->isAnnounced = (TZrBool)(member->accessorRole != ZR_PROPERTY_ACCESSOR_ROLE_NONE);
    }
    return ZR_TRUE;
}

/* A type has one method for an operator, so another one could not be called. "+" with a string always joins strings. */
static const TZrChar *announced_member_error(const SZrTypePrototypeInfo *info, const SZrTypeMemberInfo *member) {
    const SZrInferredType *parameterType;

    if (member->hasRestParameter && member->memberType == ZR_AST_STRUCT_META_FUNCTION &&
        member->metaType == ZR_META_CONSTRUCTOR) {
        return "The constructor of a struct cannot take a variable number of arguments";
    }
    if (!member->isMetaMethod || !type_inference_is_operator(member->metaType)) {
        return ZR_NULL;
    }
    for (TZrSize index = 0u; index < info->members.length; index++) {
        const SZrTypeMemberInfo *other = ZrCore_Array_Get((SZrArray *)&info->members, index);

        if (other->isMetaMethod && other->metaType == member->metaType && other->ownerTypeName == member->ownerTypeName) {
            return "An operator can be declared only once in a type";
        }
    }
    parameterType = type_inference_operator_parameter(member);
    return member->metaType == ZR_META_ADD && parameterType != ZR_NULL &&
                           parameterType->baseType == ZR_VALUE_TYPE_STRING
                   ? "'@add' cannot take a string because '+' with a string joins strings"
                   : ZR_NULL;
}

TZrBool compiler_type_announce_members(SZrCompilerState *cs, SZrTypePrototypeInfo *info, SZrAstNodeArray *members,
                                       SZrAstNode *defaultConstructor) {
    const TZrBool isClass = (TZrBool)(info->type == ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    const TZrSize memberCount = members != ZR_NULL ? members->count : 0u;
    SZrTypeMemberInfo member;

    for (TZrSize index = 0u; index <= memberCount; index++) {
        SZrAstNode *declaration = index < memberCount ? members->nodes[index] : defaultConstructor;
        SZrAstNode *previousFunctionNode = cs->currentFunctionNode;
        SZrAstNodeArray *parameters = ZR_NULL;
        TZrBool described;

        if (declaration == ZR_NULL) {
            continue;
        }
        if (declaration->type == ZR_AST_PROPERTY_DECLARATION) {
            if (!announce_property(cs, info, declaration, index)) {
                return ZR_FALSE;
            }
            continue;
        }
        announced_member_init(&member, info, declaration, declaration->type, index);
        cs->currentFunctionNode = declaration;
        described = announced_member_describe(cs, &member, declaration, &parameters);
        if (described) {
            compiler_collect_member_rest_parameter(cs, &member, declaration);
        }
        if (described && parameters != ZR_NULL) {
            member.parameterCount = (TZrUInt32)parameters->count;
            compiler_collect_member_parameter_types(cs, &member.parameterTypes, parameters, declaration);
            compiler_collect_parameter_passing_modes(cs->state, &member.parameterPassingModes, parameters);
            if (declaration->type == ZR_AST_STRUCT_META_FUNCTION && !cs->hasError) {
                compiler_struct_collect_parameter_metadata(cs, &member, parameters);
            }
        }
        cs->currentFunctionNode = previousFunctionNode;
        if (described && !cs->hasError) {
            const TZrChar *message = announced_member_error(info, &member);

            if (message != ZR_NULL) {
                ZrParser_Compiler_Error(cs, message, declaration->location);
            }
        }
        if (cs->hasError || (described && !compiler_type_member_register_function_symbol(cs, &member))) {
            if (!cs->hasError) {
                ZrParser_Compiler_Error(cs, "Failed to register canonical type member symbol", declaration->location);
            }
            compiler_type_member_free_owned_metadata(cs->state, &member);
            return ZR_FALSE;
        }
        if (described) {
            ZrCore_Array_Push(cs->state, &info->members, &member);
        }
    }
    if (isClass && announced_class_needs_constructor(cs, info, members)) {
        announced_member_init(&member, info, ZR_NULL, ZR_AST_CLASS_META_FUNCTION, info->members.length);
        member.name = ZrCore_String_CreateFromNative(cs->state, "constructor");
        member.accessModifier = ZR_ACCESS_PUBLIC;
        member.metaType = ZR_META_CONSTRUCTOR;
        member.isMetaMethod = ZR_TRUE;
        ZrCore_Array_Push(cs->state, &info->members, &member);
    }
    return ZR_TRUE;
}

static SZrTypePrototypeInfo *find_declared_type(SZrCompilerState *cs, const SZrAstNode *declaration) {
    for (TZrSize index = 0u; index < cs->typePrototypes.length; index++) {
        SZrTypePrototypeInfo *info = ZrCore_Array_Get(&cs->typePrototypes, index);
        if (info->buildState == ZR_TYPE_BUILD_DECLARED && info->declarationNode == declaration &&
            info->genericInstanceTypeId == ZR_SEMANTIC_ID_INVALID) {
            return info;
        }
    }
    return ZR_NULL;
}

void compiler_type_declare(SZrCompilerState *cs, SZrTypePrototypeInfo *info) {
    if (info->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT) {
        compiler_finalize_current_struct_inline_layout(cs, info);
    }
    info->buildState = ZR_TYPE_BUILD_DECLARED;
    ZrCore_Array_Push(cs->state, &cs->typePrototypes, info);
    type_inference_refresh_generic_instances(cs, info->declarationNode);
}

TZrBool compiler_type_open(SZrCompilerState *cs, const SZrAstNode *declaration, SZrTypePrototypeInfo *outInfo) {
    SZrTypePrototypeInfo *declared = find_declared_type(cs, declaration);

    if (declared == ZR_NULL) {
        return ZR_FALSE;
    }
    *outInfo = *declared;
    outInfo->buildState = ZR_TYPE_BUILD_OPEN;
    memset(declared, 0, sizeof(*declared));
    ZrCore_Value_ResetAsNull(&declared->decoratorMetadataValue);
    declared->buildState = ZR_TYPE_BUILD_OPEN;
    return ZR_TRUE;
}

static SZrTypePrototypeInfo *find_open_type(SZrCompilerState *cs) {
    for (TZrSize index = 0u; index < cs->typePrototypes.length; index++) {
        SZrTypePrototypeInfo *entry = ZrCore_Array_Get(&cs->typePrototypes, index);
        if (entry->buildState == ZR_TYPE_BUILD_OPEN) {
            return entry;
        }
    }
    return ZR_NULL;
}

void compiler_type_complete(SZrCompilerState *cs, SZrTypePrototypeInfo *info) {
    SZrTypePrototypeInfo *entry = find_open_type(cs);

    info->buildState = ZR_TYPE_BUILD_COMPLETE;
    if (entry != ZR_NULL) {
        *entry = *info;
        type_inference_refresh_generic_instances(cs, info->declarationNode);
    }
}

void compiler_type_close(SZrCompilerState *cs) {
    SZrTypePrototypeInfo *entry = find_open_type(cs);

    if (entry != ZR_NULL) {
        entry->buildState = ZR_TYPE_BUILD_COMPLETE;
    }
}

static SZrTypeMemberInfo *find_announced_member(const SZrTypePrototypeInfo *info, const SZrAstNode *declaration) {
    for (TZrSize index = 0u; index < info->members.length; index++) {
        SZrTypeMemberInfo *member = ZrCore_Array_Get((SZrArray *)&info->members, index);
        if (member->isAnnounced && member->declarationNode == declaration) {
            return member;
        }
    }
    return ZR_NULL;
}

TZrSymbolId compiler_type_announced_symbol(const SZrTypePrototypeInfo *info, const SZrAstNode *declaration) {
    const SZrTypeMemberInfo *announced = find_announced_member(info, declaration);
    return announced != ZR_NULL ? announced->symbolId : ZR_SEMANTIC_ID_INVALID;
}

void compiler_type_publish_member(SZrCompilerState *cs, SZrTypePrototypeInfo *info, const SZrTypeMemberInfo *member) {
    SZrTypeMemberInfo *announced = find_announced_member(info, member->declarationNode);

    if (announced != ZR_NULL) {
        compiler_type_member_free_owned_metadata(cs->state, announced);
        *announced = *member;
    } else {
        ZrCore_Array_Push(cs->state, &info->members, (TZrPtr)member);
    }
}
