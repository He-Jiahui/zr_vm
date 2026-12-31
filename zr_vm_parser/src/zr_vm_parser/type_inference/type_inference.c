//
// Created by Auto on 2025/01/XX.
//

#include "zr_vm_parser/type_inference.h"
#include "zr_vm_parser/compiler.h"
#include "zr_vm_parser/semantic_type_use.h"
#include "compiler/compiler_destructured_import.h"
#include "compiler/compiler_import_type_alias.h"
#include "compiler/compiler_internal.h"
#include "type_inference/type_inference_internal.h"
#include "type_inference/type_inference_semantic_facts.h"
#include "type_inference/type_inference_reflection_surface.h"
#include "type_inference/type_inference_call_diagnostics.h"
#include "type_inference/type_inference_cast.h"
#include "type_inference/type_inference_control_flow_expression.h"
#include "type_inference/type_inference_type_display_alias.h"
#include "type_inference/type_inference_nominal_prototype.h"
#include "type_inference/type_inference_function_type.h"
#include "type_inference/type_inference_array_type.h"
#include "type_inference/type_environment_context_lookup.h"
#include "zr_vm_parser/ast.h"
#include "type_inference/type_inference_constant_eval.h"
#include "compiler/declaration/compiler_union_import.h"
#include "compiler/tool/compile_tool_binding.h"

#include "zr_vm_core/array.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/module.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"
#include "zr_vm_common/zr_string_conf.h"
#include "zr_vm_common/zr_type_conf.h"

#include <stdio.h>
#include <string.h>
#include <math.h>
#include <limits.h>
#include <stdint.h>

typedef struct SZrExpressionTypeCacheEntry {
    SZrAstNode *node;
    SZrInferredType type;
    TZrBool hasType;
} SZrExpressionTypeCacheEntry;

static SZrExpressionTypeCacheEntry *type_inference_cache_slot(SZrExpressionTypeCache *cache,
                                                              SZrAstNode *node) {
    TZrSize index = ((uintptr_t)node >> 4) * (uintptr_t)2654435761u & (cache->capacity - 1);
    for (TZrSize i = 0; i < cache->capacity; ++i) {
        SZrExpressionTypeCacheEntry *entry = &cache->entries[index];
        if (entry->node == ZR_NULL || entry->node == node) return entry;
        index = (index + 1) & (cache->capacity - 1);
    }
    return ZR_NULL;
}

static TZrSize type_inference_cacheable_node_count(SZrAstNode *node) {
    TZrSize left, right;
    const TZrChar *op;
    if (node == ZR_NULL) return 0;
    switch (node->type) {
        case ZR_AST_BOOLEAN_LITERAL:
        case ZR_AST_INTEGER_LITERAL:
        case ZR_AST_FLOAT_LITERAL:
        case ZR_AST_STRING_LITERAL:
        case ZR_AST_CHAR_LITERAL:
        case ZR_AST_NULL_LITERAL:
        case ZR_AST_IDENTIFIER_LITERAL:
            return 1;
        case ZR_AST_PRIMARY_EXPRESSION:
            if (node->data.primaryExpression.members != ZR_NULL &&
                node->data.primaryExpression.members->count != 0) return 0;
            left = type_inference_cacheable_node_count(node->data.primaryExpression.property);
            return left != 0 ? left + 1 : 0;
        case ZR_AST_UNARY_EXPRESSION:
            op = node->data.unaryExpression.op.op;
            if (op == ZR_NULL || (strcmp(op, "+") != 0 && strcmp(op, "-") != 0 &&
                                 strcmp(op, "!") != 0 && strcmp(op, "~") != 0)) return 0;
            left = type_inference_cacheable_node_count(node->data.unaryExpression.argument);
            return left != 0 ? left + 1 : 0;
        case ZR_AST_BINARY_EXPRESSION:
            left = type_inference_cacheable_node_count(node->data.binaryExpression.left);
            if (left == 0) return 0;
            right = type_inference_cacheable_node_count(node->data.binaryExpression.right);
            return right != 0 && left < SIZE_MAX - right ? left + right + 1 : 0;
        default:
            return 0;
    }
}

static void type_inference_cache_add_tree(SZrExpressionTypeCache *cache, SZrAstNode *node) {
    type_inference_cache_slot(cache, node)->node = node;
    if (node->type == ZR_AST_BINARY_EXPRESSION) {
        type_inference_cache_add_tree(cache, node->data.binaryExpression.left);
        type_inference_cache_add_tree(cache, node->data.binaryExpression.right);
    } else if (node->type == ZR_AST_UNARY_EXPRESSION) {
        type_inference_cache_add_tree(cache, node->data.unaryExpression.argument);
    } else if (node->type == ZR_AST_PRIMARY_EXPRESSION) {
        type_inference_cache_add_tree(cache, node->data.primaryExpression.property);
    }
}

/* Keep the large inference frame out of the recursive tree walk. All children
 * have cached types before a parent is inferred, so flat binary chains do not
 * consume one inference frame per operator on Windows' default stack. */
static TZrBool type_inference_cache_infer_node(SZrCompilerState *cs, SZrAstNode *node) {
    SZrInferredType type;
    TZrBool success;
    ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
    success = ZrParser_ExpressionType_Infer(cs, node, &type);
    ZrParser_InferredType_Free(cs->state, &type);
    return success;
}

static TZrBool type_inference_cache_fill_tree(SZrCompilerState *cs, SZrAstNode *node) {
    if (node->type == ZR_AST_BINARY_EXPRESSION) {
        if (!type_inference_cache_fill_tree(cs, node->data.binaryExpression.left) ||
            !type_inference_cache_fill_tree(cs, node->data.binaryExpression.right)) return ZR_FALSE;
    } else if (node->type == ZR_AST_UNARY_EXPRESSION) {
        if (!type_inference_cache_fill_tree(cs, node->data.unaryExpression.argument)) return ZR_FALSE;
    } else if (node->type == ZR_AST_PRIMARY_EXPRESSION) {
        if (!type_inference_cache_fill_tree(cs, node->data.primaryExpression.property)) return ZR_FALSE;
    }
    return type_inference_cache_infer_node(cs, node);
}

void type_inference_cache_begin(SZrCompilerState *cs, SZrAstNode *node,
                                SZrExpressionTypeCache *cache) {
    TZrSize count, capacity = 16;
    if (cs->expressionTypeCache != ZR_NULL || node->type != ZR_AST_BINARY_EXPRESSION) return;
    count = type_inference_cacheable_node_count(node);
    if (count == 0 || count > SIZE_MAX / 2) return;
    while (capacity < count * 2) {
        if (capacity > SIZE_MAX / 2) return;
        capacity *= 2;
    }
    if (capacity > SIZE_MAX / sizeof(*cache->entries)) return;
    cache->entries = ZrCore_Memory_RawMalloc(cs->state->global, capacity * sizeof(*cache->entries));
    if (cache->entries == ZR_NULL) return;
    memset(cache->entries, 0, capacity * sizeof(*cache->entries));
    cache->capacity = capacity;
    cache->environment = cs->typeEnv;
    /* Do not cache incidental inference requests for synthetic or temporary ASTs. */
    type_inference_cache_add_tree(cache, node);
    cs->expressionTypeCache = cache;
    (void)type_inference_cache_fill_tree(cs, node);
}

void type_inference_cache_end(SZrCompilerState *cs, SZrExpressionTypeCache *cache) {
    if (cache->entries == ZR_NULL) return;
    for (TZrSize i = 0; i < cache->capacity; ++i) {
        if (cache->entries[i].hasType)
            ZrParser_InferredType_Free(cs->state, &cache->entries[i].type);
    }
    ZrCore_Memory_RawFree(cs->state->global, cache->entries,
                         cache->capacity * sizeof(*cache->entries));
    cs->expressionTypeCache = ZR_NULL;
}

static SZrExpressionTypeCacheEntry *type_inference_cache_entry(SZrCompilerState *cs,
                                                               SZrAstNode *node) {
    SZrExpressionTypeCache *cache = cs->expressionTypeCache;
    SZrExpressionTypeCacheEntry *entry;
    if (cache == ZR_NULL || cache->environment != cs->typeEnv) return ZR_NULL;
    entry = type_inference_cache_slot(cache, node);
    return entry != ZR_NULL && entry->node == node ? entry : ZR_NULL;
}

static TZrBool type_inference_convert_ast_type(
        SZrCompilerState *cs,
        const SZrType *astType,
        const SZrGenericDeclaration *preferredGeneric,
        SZrInferredType *result);

static void type_error_report_detailed(
        SZrCompilerState *cs,
        const TZrChar *message,
        const SZrInferredType *expectedType,
        const SZrInferredType *actualType,
        SZrFileRange location,
        const SZrFileRange *expectedTypeLocation) {
    TZrChar actualTypeStr[ZR_PARSER_TYPE_NAME_BUFFER_LENGTH];
    const TZrChar *actualName = "unknown";
    const TZrChar *conversionHint = ZR_NULL;
    SZrStructuredDiagnostic diagnostic;
    TZrChar errorMsg[ZR_PARSER_TEXT_BUFFER_LENGTH];
    TZrChar expectedTypeStr[ZR_PARSER_TYPE_NAME_BUFFER_LENGTH];
    const TZrChar *expectedName = "unknown";

    if (cs == ZR_NULL || message == ZR_NULL) {
        return;
    }
    if (expectedType != ZR_NULL) {
        expectedName = ZrParser_TypeNameString_Get(cs->state, expectedType, expectedTypeStr, sizeof(expectedTypeStr));
    }
    if (actualType != ZR_NULL) {
        actualName = ZrParser_TypeNameString_Get(cs->state, actualType, actualTypeStr, sizeof(actualTypeStr));
    }
    if (expectedType != ZR_NULL &&
        actualType != ZR_NULL &&
        ZR_VALUE_IS_TYPE_NUMBER(expectedType->baseType) &&
        ZR_VALUE_IS_TYPE_NUMBER(actualType->baseType) &&
        expectedType->baseType != actualType->baseType) {
        conversionHint = expectedName;
    }
    if (ZrParser_DiagnosticBuilder_BuildTypeMismatchDetailed(
                cs->state,
                &diagnostic,
                location,
                expectedName != ZR_NULL ? expectedName : "unknown",
                actualName != ZR_NULL ? actualName : "unknown",
                expectedTypeLocation,
                conversionHint)) {
        ZrParser_Compiler_StructuredError(cs, &diagnostic);
        return;
    }

    snprintf(errorMsg,
             sizeof(errorMsg),
             "%s (expected: %s, actual: %s)",
             message,
             expectedName != ZR_NULL ? expectedName : "unknown",
             actualName != ZR_NULL ? actualName : "unknown");
    ZrParser_Compiler_Error(cs, errorMsg, location);
}

void ZrParser_TypeError_Report(
        SZrCompilerState *cs,
        const TZrChar *message,
        const SZrInferredType *expectedType,
        const SZrInferredType *actualType,
        SZrFileRange location) {
    type_error_report_detailed(
            cs,
            message,
            expectedType,
            actualType,
            location,
            ZR_NULL);
}

void ZrParser_TypeError_ReportDetailed(
        SZrCompilerState *cs,
        const TZrChar *message,
        const SZrInferredType *expectedType,
        const SZrInferredType *actualType,
        SZrFileRange location,
        const SZrFileRange *expectedTypeLocation) {
    type_error_report_detailed(
            cs,
            message,
            expectedType,
            actualType,
            location,
            expectedTypeLocation);
}

static TZrBool type_inference_named_struct_is_move_only(SZrCompilerState *cs, SZrString *typeName, TZrUInt32 depth) {
    SZrTypePrototypeInfo *prototype;

    if (cs == ZR_NULL || typeName == ZR_NULL || depth > ZR_PARSER_RECURSIVE_MEMBER_LOOKUP_MAX_DEPTH) {
        return ZR_FALSE;
    }

    prototype = find_compiler_type_prototype_inference(cs, typeName);
    if (prototype == ZR_NULL || prototype->type != ZR_OBJECT_PROTOTYPE_TYPE_STRUCT) {
        return ZR_FALSE;
    }

    for (TZrSize memberIndex = 0; memberIndex < prototype->members.length; memberIndex++) {
        SZrTypeMemberInfo *memberInfo =
                (SZrTypeMemberInfo *)ZrCore_Array_Get(&prototype->members, memberIndex);

        if (memberInfo == ZR_NULL || memberInfo->memberType != ZR_AST_STRUCT_FIELD) {
            continue;
        }

        if (memberInfo->ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_UNIQUE) {
            return ZR_TRUE;
        }

        if (memberInfo->fieldTypeName != ZR_NULL &&
            !ZrCore_String_Equal(memberInfo->fieldTypeName, typeName) &&
            type_inference_named_struct_is_move_only(cs, memberInfo->fieldTypeName, depth + 1)) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool type_inference_inferred_type_is_move_only_struct(SZrCompilerState *cs, const SZrInferredType *type) {
    if (cs == ZR_NULL || type == ZR_NULL || type->baseType != ZR_VALUE_TYPE_OBJECT || type->typeName == ZR_NULL) {
        return ZR_FALSE;
    }

    return type_inference_named_struct_is_move_only(cs, type->typeName, 0);
}

static TZrBool type_inference_report_move_only_struct_copy(SZrCompilerState *cs,
                                                           const SZrInferredType *type,
                                                           const TZrChar *context,
                                                           SZrFileRange location) {
    TZrChar errorMsg[ZR_PARSER_TEXT_BUFFER_LENGTH];
    const TZrChar *typeName = "struct";

    if (cs == ZR_NULL) {
        return ZR_FALSE;
    }

    if (type != ZR_NULL && type->typeName != ZR_NULL) {
        const TZrChar *candidateName = ZrCore_String_GetNativeString(type->typeName);
        if (candidateName != ZR_NULL) {
            typeName = candidateName;
        }
    }

    snprintf(errorMsg,
             sizeof(errorMsg),
             "Type Error: move-only struct '%s' cannot be implicitly copied during %s",
             typeName,
             context != ZR_NULL ? context : "this operation");
    ZrParser_Compiler_Error(cs, errorMsg, location);
    return ZR_FALSE;
}

static TZrBool ownership_qualifier_is_borrow_like(EZrOwnershipQualifier qualifier) {
    return qualifier == ZR_OWNERSHIP_QUALIFIER_BORROWED ||
           qualifier == ZR_OWNERSHIP_QUALIFIER_LOANED;
}

static TZrBool ownership_qualifier_is_direct_owner(EZrOwnershipQualifier qualifier) {
    return qualifier == ZR_OWNERSHIP_QUALIFIER_UNIQUE ||
           qualifier == ZR_OWNERSHIP_QUALIFIER_SHARED;
}

static TZrBool type_inference_assignment_target_accepts_borrow_like(EZrOwnershipQualifier targetQualifier,
                                                                     EZrReferenceAccess targetReferenceAccess,
                                                                     EZrOwnershipQualifier sourceQualifier) {
    if (sourceQualifier == ZR_OWNERSHIP_QUALIFIER_BORROWED) {
        return targetQualifier == ZR_OWNERSHIP_QUALIFIER_BORROWED ||
               targetReferenceAccess == ZR_REFERENCE_ACCESS_READONLY;
    }

    if (sourceQualifier == ZR_OWNERSHIP_QUALIFIER_LOANED) {
        return targetQualifier == ZR_OWNERSHIP_QUALIFIER_LOANED ||
               targetQualifier == ZR_OWNERSHIP_QUALIFIER_BORROWED ||
               targetReferenceAccess == ZR_REFERENCE_ACCESS_WRITABLE ||
               targetReferenceAccess == ZR_REFERENCE_ACCESS_READONLY;
    }

    return ZR_TRUE;
}

static const TZrChar *type_inference_direct_ownership_flow_diagnostic_message(
        EZrOwnershipQualifier targetQualifier,
        EZrReferenceAccess targetReferenceAccess,
        EZrOwnershipQualifier sourceQualifier) {
    if (ownership_qualifier_is_borrow_like(sourceQualifier) &&
        !type_inference_assignment_target_accepts_borrow_like(targetQualifier,
                                                              targetReferenceAccess,
                                                              sourceQualifier)) {
        if (sourceQualifier == ZR_OWNERSHIP_QUALIFIER_LOANED) {
            return "Loaned value cannot escape its owner";
        }
        return "Borrowed value cannot escape its owner";
    }

    if (targetQualifier == ZR_OWNERSHIP_QUALIFIER_NONE &&
        ownership_qualifier_is_direct_owner(sourceQualifier)) {
        return "Owned value cannot flow into a plain GC value implicitly";
    }

    return ZR_NULL;
}

static TZrBool type_inference_ownership_flow_shells_match(const SZrInferredType *targetType,
                                                          const SZrInferredType *sourceType) {
    if (targetType == ZR_NULL || sourceType == ZR_NULL) {
        return ZR_FALSE;
    }

    if (targetType->baseType != sourceType->baseType ||
        targetType->elementTypes.length != sourceType->elementTypes.length) {
        return ZR_FALSE;
    }

    if (targetType->typeName == sourceType->typeName) {
        return ZR_TRUE;
    }

    if (targetType->typeName == ZR_NULL || sourceType->typeName == ZR_NULL) {
        return ZR_FALSE;
    }

    return ZrCore_String_Equal(targetType->typeName, sourceType->typeName);
}

TZrBool type_inference_in_parameter_accepts_owner_reborrow(
        EZrParameterPassingMode passingMode,
        const SZrInferredType *parameterType,
        const SZrInferredType *argumentType) {
    SZrInferredType borrowedType;

    if (passingMode != ZR_PARAMETER_PASSING_MODE_IN ||
        parameterType == ZR_NULL || argumentType == ZR_NULL ||
        parameterType->ownershipQualifier != ZR_OWNERSHIP_QUALIFIER_NONE ||
        (argumentType->ownershipQualifier != ZR_OWNERSHIP_QUALIFIER_UNIQUE &&
         argumentType->ownershipQualifier != ZR_OWNERSHIP_QUALIFIER_SHARED) ||
        !type_inference_ownership_flow_shells_match(parameterType, argumentType)) {
        return ZR_FALSE;
    }

    borrowedType = *argumentType;
    borrowedType.ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    return ZrParser_InferredType_IsCompatible(&borrowedType, parameterType);
}

const TZrChar *type_inference_ownership_flow_diagnostic_message(const SZrInferredType *targetType,
                                                                const SZrInferredType *sourceType) {
    const TZrChar *directMessage;

    if (targetType == ZR_NULL || sourceType == ZR_NULL) {
        return ZR_NULL;
    }

    directMessage = type_inference_direct_ownership_flow_diagnostic_message(
            targetType->ownershipQualifier,
            targetType->referenceAccess,
            sourceType->ownershipQualifier);
    if (directMessage != ZR_NULL) {
        return directMessage;
    }

    if (!type_inference_ownership_flow_shells_match(targetType, sourceType)) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < targetType->elementTypes.length; index++) {
        SZrInferredType *targetElementType =
                (SZrInferredType *)ZrCore_Array_Get((SZrArray *)&targetType->elementTypes, index);
        SZrInferredType *sourceElementType =
                (SZrInferredType *)ZrCore_Array_Get((SZrArray *)&sourceType->elementTypes, index);
        const TZrChar *nestedMessage =
                type_inference_ownership_flow_diagnostic_message(targetElementType, sourceElementType);
        if (nestedMessage != ZR_NULL) {
            return nestedMessage;
        }
    }

    return ZR_NULL;
}

static TZrBool type_inference_report_ownership_flow_escape(SZrCompilerState *cs,
                                                           const SZrInferredType *targetType,
                                                           const SZrInferredType *sourceType,
                                                           SZrFileRange location) {
    const TZrChar *diagnosticMessage;

    if (cs == ZR_NULL || targetType == ZR_NULL || sourceType == ZR_NULL) {
        return ZR_FALSE;
    }

    if ((!ownership_qualifier_is_borrow_like(sourceType->ownershipQualifier) ||
         !type_inference_assignment_target_accepts_borrow_like(
                 targetType->ownershipQualifier,
                 targetType->referenceAccess,
                 sourceType->ownershipQualifier)) &&
        type_inference_diagnostic_report_ownership_mismatch(
            cs,
            ZR_PARAMETER_PASSING_MODE_VALUE,
            ZR_NULL,
            location,
            targetType,
            sourceType)) {
        return ZR_FALSE;
    }

    diagnosticMessage = type_inference_ownership_flow_diagnostic_message(targetType, sourceType);
    if (diagnosticMessage == ZR_NULL) {
        return ZR_TRUE;
    }

    ZrParser_Compiler_Error(cs, diagnosticMessage, location);
    return ZR_FALSE;
}

static TZrBool union_constructor_target_type_name(SZrCompilerState *cs,
                                                  SZrAstNode *property,
                                                  SZrString **outTypeName) {
    if (outTypeName != ZR_NULL) {
        *outTypeName = ZR_NULL;
    }
    if (cs == ZR_NULL || property == ZR_NULL || outTypeName == ZR_NULL) {
        return ZR_FALSE;
    }

    if (property->type == ZR_AST_IDENTIFIER_LITERAL) {
        *outTypeName = property->data.identifier.name;
        return *outTypeName != ZR_NULL;
    }

    if (property->type == ZR_AST_TYPE) {
        *outTypeName = extract_type_name_string(cs, &property->data.type);
        return *outTypeName != ZR_NULL;
    }

    return ZR_FALSE;
}

static SZrString *union_variant_member_name(SZrAstNode *memberNode) {
    if (memberNode == ZR_NULL ||
        memberNode->type != ZR_AST_MEMBER_EXPRESSION ||
        memberNode->data.memberExpression.computed ||
        memberNode->data.memberExpression.property == ZR_NULL ||
        memberNode->data.memberExpression.property->type != ZR_AST_IDENTIFIER_LITERAL) {
        return ZR_NULL;
    }

    return memberNode->data.memberExpression.property->data.identifier.name;
}

static SZrAstNode *find_union_variant_node(SZrAstNode *unionDeclaration, SZrString *variantName) {
    SZrAstNodeArray *variants;

    if (unionDeclaration == ZR_NULL ||
        unionDeclaration->type != ZR_AST_UNION_DECLARATION ||
        variantName == ZR_NULL) {
        return ZR_NULL;
    }

    variants = unionDeclaration->data.unionDeclaration.variants;
    if (variants == ZR_NULL || variants->nodes == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < variants->count; index++) {
        SZrAstNode *variant = variants->nodes[index];

        if (variant != ZR_NULL &&
            variant->type == ZR_AST_UNION_VARIANT &&
            variant->data.unionVariant.name != ZR_NULL &&
            variant->data.unionVariant.name->name != ZR_NULL &&
            ZrCore_String_Equal(variant->data.unionVariant.name->name, variantName)) {
            return variant;
        }
    }

    return ZR_NULL;
}

static SZrString *union_struct_payload_property_name(SZrAstNode *propertyNode) {
    SZrKeyValuePair *pair;

    if (propertyNode == ZR_NULL ||
        propertyNode->type != ZR_AST_KEY_VALUE_PAIR) {
        return ZR_NULL;
    }

    pair = &propertyNode->data.keyValuePair;
    if (pair->keyIsComputed ||
        pair->key == ZR_NULL ||
        pair->key->type != ZR_AST_IDENTIFIER_LITERAL) {
        return ZR_NULL;
    }

    return pair->key->data.identifier.name;
}

static SZrParameter *union_variant_field_parameter(SZrAstNode *fieldNode) {
    if (fieldNode == ZR_NULL || fieldNode->type != ZR_AST_PARAMETER) {
        return ZR_NULL;
    }

    return &fieldNode->data.parameter;
}

static SZrAstNode *find_union_struct_payload_property(SZrObjectLiteral *objectLiteral, SZrString *fieldName) {
    if (objectLiteral == ZR_NULL ||
        objectLiteral->properties == ZR_NULL ||
        objectLiteral->properties->nodes == ZR_NULL ||
        fieldName == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < objectLiteral->properties->count; index++) {
        SZrAstNode *propertyNode = objectLiteral->properties->nodes[index];
        SZrString *propertyName = union_struct_payload_property_name(propertyNode);

        if (propertyName != ZR_NULL && ZrCore_String_Equal(propertyName, fieldName)) {
            return propertyNode;
        }
    }

    return ZR_NULL;
}

static TZrBool union_variant_has_field_named(SZrAstNode *variant, SZrString *fieldName) {
    SZrAstNodeArray *fields;

    if (variant == ZR_NULL || variant->type != ZR_AST_UNION_VARIANT || fieldName == ZR_NULL) {
        return ZR_FALSE;
    }

    fields = variant->data.unionVariant.fields;
    if (fields == ZR_NULL || fields->nodes == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < fields->count; index++) {
        SZrParameter *field = union_variant_field_parameter(fields->nodes[index]);

        if (field != ZR_NULL &&
            field->name != ZR_NULL &&
            field->name->name != ZR_NULL &&
            ZrCore_String_Equal(field->name->name, fieldName)) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool union_struct_payload_has_duplicate_before(SZrObjectLiteral *objectLiteral,
                                                         TZrSize propertyIndex,
                                                         SZrString *propertyName) {
    if (objectLiteral == ZR_NULL ||
        objectLiteral->properties == ZR_NULL ||
        objectLiteral->properties->nodes == ZR_NULL ||
        propertyName == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < propertyIndex; index++) {
        SZrString *previousName = union_struct_payload_property_name(objectLiteral->properties->nodes[index]);

        if (previousName != ZR_NULL && ZrCore_String_Equal(previousName, propertyName)) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool validate_union_variant_constructor_arguments(SZrCompilerState *cs,
                                                            SZrAstNode *unionDeclaration,
                                                            SZrAstNode *variant,
                                                            SZrFunctionCall *call,
                                                            SZrFileRange location) {
    SZrAstNodeArray *fields;
    TZrSize expectedCount;
    TZrSize actualCount;

    if (cs == ZR_NULL || unionDeclaration == ZR_NULL || variant == ZR_NULL ||
        variant->type != ZR_AST_UNION_VARIANT) {
        return ZR_FALSE;
    }

    fields = variant->data.unionVariant.fields;
    expectedCount = fields != ZR_NULL ? fields->count : 0;
    actualCount = (call != ZR_NULL && call->args != ZR_NULL) ? call->args->count : 0;

    if (variant->data.unionVariant.kind == ZR_UNION_VARIANT_STRUCT) {
        ZrParser_Compiler_Error(cs, "Struct union variants are constructed with object payload syntax", location);
        return ZR_FALSE;
    }

    if (variant->data.unionVariant.kind == ZR_UNION_VARIANT_UNIT && call != ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Unit union variants are constructed without call syntax", location);
        return ZR_FALSE;
    }

    if (variant->data.unionVariant.kind != ZR_UNION_VARIANT_UNIT && call == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Union variant constructor requires arguments", location);
        return ZR_FALSE;
    }

    if (expectedCount != actualCount) {
        static TZrChar errorMsg[ZR_PARSER_ERROR_BUFFER_LENGTH];
        snprintf(errorMsg,
                 sizeof(errorMsg),
                 "Union variant constructor argument count mismatch (expected %zu, actual %zu)",
                 (size_t)expectedCount,
                 (size_t)actualCount);
        ZrParser_Compiler_Error(cs, errorMsg, location);
        return ZR_FALSE;
    }

    if (unionDeclaration->data.unionDeclaration.generic != ZR_NULL || fields == ZR_NULL || call == ZR_NULL) {
        return ZR_TRUE;
    }

    for (TZrSize index = 0; index < fields->count; index++) {
        SZrAstNode *fieldNode = fields->nodes[index];
        SZrAstNode *argNode = call->args->nodes[index];
        SZrParameter *field;
        SZrInferredType expectedType;
        SZrInferredType actualType;
        TZrBool success;

        if (fieldNode == ZR_NULL || fieldNode->type != ZR_AST_PARAMETER || argNode == ZR_NULL) {
            return ZR_FALSE;
        }

        field = &fieldNode->data.parameter;
        if (field->typeInfo == ZR_NULL) {
            continue;
        }

        ZrParser_InferredType_Init(cs->state, &expectedType, ZR_VALUE_TYPE_OBJECT);
        ZrParser_InferredType_Init(cs->state, &actualType, ZR_VALUE_TYPE_OBJECT);
        success = ZrParser_AstTypeToInferredType_Convert(cs, field->typeInfo, &expectedType) &&
                  ZrParser_ExpressionType_Infer(cs, argNode, &actualType) &&
                  ZrParser_TypeCompatibility_Check(cs, &actualType, &expectedType, argNode->location);
        ZrParser_InferredType_Free(cs->state, &expectedType);
        ZrParser_InferredType_Free(cs->state, &actualType);
        if (!success) {
            return ZR_FALSE;
        }
    }

    return ZR_TRUE;
}

static TZrBool validate_union_variant_struct_object_arguments(SZrCompilerState *cs,
                                                              SZrAstNode *unionDeclaration,
                                                              SZrAstNode *variant,
                                                              SZrObjectLiteral *objectLiteral,
                                                              SZrFileRange location) {
    SZrAstNodeArray *fields;
    TZrSize expectedCount;
    TZrSize actualCount;

    if (cs == ZR_NULL || unionDeclaration == ZR_NULL || variant == ZR_NULL ||
        variant->type != ZR_AST_UNION_VARIANT || objectLiteral == ZR_NULL) {
        return ZR_FALSE;
    }

    if (variant->data.unionVariant.kind != ZR_UNION_VARIANT_STRUCT) {
        ZrParser_Compiler_Error(cs, "Object payload syntax is only valid for struct union variants", location);
        return ZR_FALSE;
    }

    fields = variant->data.unionVariant.fields;
    expectedCount = fields != ZR_NULL ? fields->count : 0;
    actualCount = objectLiteral->properties != ZR_NULL ? objectLiteral->properties->count : 0;
    if (expectedCount != actualCount) {
        static TZrChar errorMsg[ZR_PARSER_ERROR_BUFFER_LENGTH];
        snprintf(errorMsg,
                 sizeof(errorMsg),
                 "Union struct variant field count mismatch (expected %zu, actual %zu)",
                 (size_t)expectedCount,
                 (size_t)actualCount);
        ZrParser_Compiler_Error(cs, errorMsg, location);
        return ZR_FALSE;
    }

    if (objectLiteral->properties != ZR_NULL && objectLiteral->properties->nodes != ZR_NULL) {
        for (TZrSize index = 0; index < objectLiteral->properties->count; index++) {
            SZrAstNode *propertyNode = objectLiteral->properties->nodes[index];
            SZrString *propertyName = union_struct_payload_property_name(propertyNode);

            if (propertyName == ZR_NULL) {
                ZrParser_Compiler_Error(cs,
                                        "Union struct variant payload fields must use identifier keys",
                                        propertyNode != ZR_NULL ? propertyNode->location : location);
                return ZR_FALSE;
            }
            if (union_struct_payload_has_duplicate_before(objectLiteral, index, propertyName)) {
                ZrParser_Compiler_Error(cs, "Duplicate union struct variant payload field",
                                        propertyNode->location);
                return ZR_FALSE;
            }
            if (!union_variant_has_field_named(variant, propertyName)) {
                ZrParser_Compiler_Error(cs, "Unknown union struct variant payload field",
                                        propertyNode->location);
                return ZR_FALSE;
            }
        }
    }

    if (fields == ZR_NULL || fields->nodes == ZR_NULL) {
        return ZR_TRUE;
    }

    for (TZrSize index = 0; index < fields->count; index++) {
        SZrAstNode *fieldNode = fields->nodes[index];
        SZrParameter *field = union_variant_field_parameter(fieldNode);
        SZrAstNode *propertyNode;
        SZrAstNode *valueNode;
        SZrInferredType expectedType;
        SZrInferredType actualType;
        TZrBool success;

        if (field == ZR_NULL || field->name == ZR_NULL || field->name->name == ZR_NULL) {
            return ZR_FALSE;
        }

        propertyNode = find_union_struct_payload_property(objectLiteral, field->name->name);
        if (propertyNode == ZR_NULL) {
            ZrParser_Compiler_Error(cs, "Missing union struct variant payload field", location);
            return ZR_FALSE;
        }

        if (unionDeclaration->data.unionDeclaration.generic != ZR_NULL || field->typeInfo == ZR_NULL) {
            continue;
        }

        valueNode = propertyNode->data.keyValuePair.value;
        if (valueNode == ZR_NULL) {
            return ZR_FALSE;
        }

        ZrParser_InferredType_Init(cs->state, &expectedType, ZR_VALUE_TYPE_OBJECT);
        ZrParser_InferredType_Init(cs->state, &actualType, ZR_VALUE_TYPE_OBJECT);
        success = ZrParser_AstTypeToInferredType_Convert(cs, field->typeInfo, &expectedType) &&
                  ZrParser_ExpressionType_Infer(cs, valueNode, &actualType) &&
                  ZrParser_TypeCompatibility_Check(cs, &actualType, &expectedType, valueNode->location);
        ZrParser_InferredType_Free(cs->state, &expectedType);
        ZrParser_InferredType_Free(cs->state, &actualType);
        if (!success) {
            return ZR_FALSE;
        }
    }

    return ZR_TRUE;
}

/* "Opt.Some(1)" is an Opt<int> where nothing else is expected. */
static TZrBool infer_union_expression_result(SZrCompilerState *cs, const SZrAstNode *node, SZrString *typeName,
                                             SZrInferredType *result) {
    SZrString *closedTypeName = compiler_union_expression_type_name(cs, node);

    if (cs->hasError || !inferred_type_from_type_name(cs, closedTypeName != ZR_NULL ? closedTypeName : typeName, result)) {
        return ZR_FALSE;
    }
    result->adaptingExpression = node;
    return ZR_TRUE;
}

static TZrBool infer_union_variant_primary_expression_type(SZrCompilerState *cs,
                                                           SZrAstNode *node,
                                                           SZrPrimaryExpression *primary,
                                                           SZrInferredType *result,
                                                           TZrBool *outHandled) {
    SZrString *typeName = ZR_NULL;
    SZrAstNode *unionDeclaration;
    SZrString *variantName;
    SZrAstNode *variant;
    SZrFunctionCall *call = ZR_NULL;
    SZrObjectLiteral *objectLiteral = ZR_NULL;
    SZrAstNodeArray members;

    if (outHandled != ZR_NULL) {
        *outHandled = ZR_FALSE;
    }
    if (cs == ZR_NULL || node == ZR_NULL || primary == ZR_NULL || result == ZR_NULL || outHandled == ZR_NULL ||
        primary->property == ZR_NULL || primary->members == ZR_NULL || primary->members->count == 0) {
        return ZR_TRUE;
    }

    if (!union_constructor_target_type_name(cs, primary->property, &typeName) || typeName == ZR_NULL) {
        return ZR_TRUE;
    }

    unionDeclaration = compiler_union_find_expression_target(cs, primary, &typeName, &members);
    if (unionDeclaration == ZR_NULL) {
        return ZR_TRUE;
    }

    *outHandled = ZR_TRUE;
    variantName = union_variant_member_name(members.nodes[0]);
    if (variantName == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Union constructor must name a variant", node->location);
        return ZR_FALSE;
    }

    variant = find_union_variant_node(unionDeclaration, variantName);
    if (variant == ZR_NULL) {
        static TZrChar errorMsg[ZR_PARSER_ERROR_BUFFER_LENGTH];
        const TZrChar *variantText = ZrCore_String_GetNativeString(variantName);
        snprintf(errorMsg,
                 sizeof(errorMsg),
                 "Unknown union variant '%s'",
                 variantText != ZR_NULL ? variantText : "<unknown>");
        ZrParser_Compiler_Error(cs, errorMsg, members.nodes[0]->location);
        return ZR_FALSE;
    }

    if (members.count > 1) {
        SZrAstNode *payloadNode = members.nodes[1];
        if (payloadNode == ZR_NULL || members.count > 2) {
            ZrParser_Compiler_Error(cs, "Union variant constructor cannot be followed by additional member access",
                                    payloadNode != ZR_NULL ? payloadNode->location : node->location);
            return ZR_FALSE;
        }
        if (payloadNode->type == ZR_AST_FUNCTION_CALL) {
            call = &payloadNode->data.functionCall;
        } else if (payloadNode->type == ZR_AST_OBJECT_LITERAL) {
            objectLiteral = &payloadNode->data.objectLiteral;
        } else {
            ZrParser_Compiler_Error(cs, "Union variant constructor only accepts a call or object payload",
                                    payloadNode->location);
            return ZR_FALSE;
        }
    }

    if (objectLiteral != ZR_NULL) {
        if (!validate_union_variant_struct_object_arguments(cs,
                                                            unionDeclaration,
                                                            variant,
                                                            objectLiteral,
                                                            members.nodes[1]->location)) {
            return ZR_FALSE;
        }

        return infer_union_expression_result(cs, node, typeName, result);
    }

    if (!validate_union_variant_constructor_arguments(cs,
                                                      unionDeclaration,
                                                      variant,
                                                      call,
                                                      call != ZR_NULL ? members.nodes[1]->location
                                                                      : members.nodes[0]->location)) {
        return ZR_FALSE;
    }

    return infer_union_expression_result(cs, node, typeName, result);
}

static TZrBool inferred_type_generic_arguments_are_equal(
        const SZrInferredType *fromType,
        const SZrInferredType *toType) {
    if (fromType == ZR_NULL || toType == ZR_NULL ||
        fromType->elementTypes.length == 0U ||
        fromType->elementTypes.length != toType->elementTypes.length) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0U; index < fromType->elementTypes.length; index++) {
        const SZrInferredType *fromArgument =
                (const SZrInferredType *)ZrCore_Array_Get(
                        (SZrArray *)&fromType->elementTypes, index);
        const SZrInferredType *toArgument =
                (const SZrInferredType *)ZrCore_Array_Get(
                        (SZrArray *)&toType->elementTypes, index);
        if (fromArgument == ZR_NULL || toArgument == ZR_NULL ||
            !ZrParser_InferredType_Equal(fromArgument, toArgument)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

static TZrBool inferred_type_can_weaken_contiguous_view(
        SZrCompilerState *cs,
        const SZrInferredType *fromType,
        const SZrInferredType *toType) {
    const TZrUInt64 commonMask =
            ZR_PROTOCOL_BIT(ZR_PROTOCOL_ID_REF_LIKE);

    if (cs == ZR_NULL || fromType == ZR_NULL || toType == ZR_NULL ||
        fromType->baseType != ZR_VALUE_TYPE_OBJECT ||
        toType->baseType != ZR_VALUE_TYPE_OBJECT ||
        (fromType->isNullable && !toType->isNullable) ||
        fromType->ownershipQualifier != toType->ownershipQualifier ||
        fromType->referenceAccess != toType->referenceAccess ||
        !inferred_type_generic_arguments_are_equal(fromType, toType)) {
        return ZR_FALSE;
    }
    return inferred_type_implements_protocol_mask(
                   cs,
                   fromType,
                   commonMask |
                           ZR_PROTOCOL_BIT(
                                   ZR_PROTOCOL_ID_CONTIGUOUS_VIEW_MUTABLE)) &&
           inferred_type_implements_protocol_mask(
                   cs,
                   toType,
                   commonMask |
                           ZR_PROTOCOL_BIT(
                                   ZR_PROTOCOL_ID_CONTIGUOUS_VIEW_READONLY));
}

static TZrBool infer_await_expression_type(SZrCompilerState *cs,
                                            SZrAstNode *node,
                                            SZrInferredType *result) {
    SZrInferredType awaitedType;
    const SZrInferredType *payloadType;

    if (cs == ZR_NULL || node == ZR_NULL || result == ZR_NULL ||
        node->type != ZR_AST_AWAIT_EXPRESSION || node->data.awaitExpression.operand == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(cs->state, &awaitedType, ZR_VALUE_TYPE_OBJECT);
    if (!ZrParser_ExpressionType_Infer(cs, node->data.awaitExpression.operand, &awaitedType)) {
        ZrParser_InferredType_Free(cs->state, &awaitedType);
        return ZR_FALSE;
    }

    if (!inferred_type_implements_protocol_mask(
                cs,
                &awaitedType,
                ZR_PROTOCOL_BIT(ZR_PROTOCOL_ID_TASK_HANDLE))) {
        ZrParser_Compiler_Error(cs,
                                "await expects a zr.task.Task<T>",
                                node->data.awaitExpression.operand->location);
        ZrParser_InferredType_Free(cs->state, &awaitedType);
        return ZR_FALSE;
    }

    payloadType = awaitedType.elementTypes.length == 1U
                          ? (const SZrInferredType *)ZrCore_Array_Get(
                                    &awaitedType.elementTypes,
                                    0U)
                          : ZR_NULL;
    if (payloadType == ZR_NULL) {
        ZrParser_Compiler_Error(cs,
                                "await requires a closed zr.task.Task<T>",
                                node->data.awaitExpression.operand->location);
        ZrParser_InferredType_Free(cs->state, &awaitedType);
        return ZR_FALSE;
    }

    ZrParser_InferredType_Copy(cs->state, result, payloadType);
    ZrParser_InferredType_Free(cs->state, &awaitedType);
    return ZR_TRUE;
}

static TZrBool type_inference_value_type_fits(SZrCompilerState *cs,
                                              const SZrInferredType *fromType,
                                              const SZrInferredType *toType) {
    return (TZrBool)(ZrParser_InferredType_IsCompatible(fromType, toType) ||
                     inferred_type_can_weaken_contiguous_view(cs, fromType, toType) ||
                     inferred_type_can_use_named_constraint_fallback(cs, fromType, toType));
}

static TZrBool type_compatibility_check_detailed(
        SZrCompilerState *cs,
        const SZrInferredType *fromType,
        const SZrInferredType *toType,
        SZrFileRange location,
        const SZrFileRange *expectedTypeLocation) {
    if (cs == ZR_NULL || fromType == ZR_NULL || toType == ZR_NULL) {
        return ZR_FALSE;
    }
    if (type_inference_value_type_fits(cs, fromType, toType)) {
        return ZR_TRUE;
    }
    // 类型不兼容，报告错误
    type_error_report_detailed(
            cs,
            "Type mismatch",
            toType,
            fromType,
            location,
            expectedTypeLocation);
    return ZR_FALSE;
}

// 检查类型兼容性（用于赋值等场景）
TZrBool ZrParser_TypeCompatibility_Check(SZrCompilerState *cs, const SZrInferredType *fromType, const SZrInferredType *toType, SZrFileRange location) {
    return type_compatibility_check_detailed(
            cs,
            fromType,
            toType,
            location,
            ZR_NULL);
}

static TZrBool inferred_type_has_non_nullable_owner(const SZrInferredType *type) {
    if (type == ZR_NULL || type->isNullable) {
        return ZR_FALSE;
    }

    return type->ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_UNIQUE ||
           type->ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_SHARED ||
           type->ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_WEAK;
}

TZrBool ZrParser_AssignmentCompatibility_CheckDetailed(
        SZrCompilerState *cs,
        const SZrInferredType *leftType,
        const SZrInferredType *rightType,
        SZrFileRange location,
        const SZrFileRange *expectedTypeLocation) {
    if (cs == ZR_NULL || leftType == ZR_NULL || rightType == ZR_NULL) {
        return ZR_FALSE;
    }

    if (rightType->baseType == ZR_VALUE_TYPE_NULL &&
        inferred_type_has_non_nullable_owner(leftType)) {
        type_error_report_detailed(
                cs,
                "Non-nullable owner cannot be null",
                leftType,
                rightType,
                location,
                expectedTypeLocation);
        return ZR_FALSE;
    }

    if (!type_inference_report_ownership_flow_escape(cs, leftType, rightType, location)) {
        return ZR_FALSE;
    }
    // 首先检查基本类型兼容性
    if (!type_compatibility_check_detailed(
                cs,
                rightType,
                leftType,
                location,
                expectedTypeLocation)) {
        return ZR_FALSE;
    }

    if (type_inference_inferred_type_is_move_only_struct(cs, rightType)) {
        return type_inference_report_move_only_struct_copy(cs, rightType, "assignment", location);
    }
    // 检查范围约束（如果目标类型有范围约束）
    if (leftType->hasRangeConstraint) {
        // 对于字面量，在 ZrParser_LiteralRange_Check 中已经检查
        // 这里主要检查变量赋值时的范围约束
        // 如果 rightType 是编译期常量，可以在这里检查
        // 注意：编译期常量检查需要在编译时进行，这里只做类型兼容性检查
        // 实际的常量值检查在编译期执行器中完成
    }
    // 检查数组大小约束
    if (leftType->hasArraySizeConstraint && rightType->baseType == ZR_VALUE_TYPE_ARRAY) {
        // 如果目标数组有固定大小，检查源数组大小是否匹配
        // 注意：这里只能检查字面量数组，变量数组需要在运行时检查
        // 对于数组字面量，需要在赋值时检查（通过检查右值表达式）
        // 在赋值表达式编译时调用 check_array_literal_size
        // 注意：这里只做类型检查，实际的数组大小检查在编译时进行
        // 如果源数组有固定大小，检查是否匹配
        if (rightType->hasArraySizeConstraint && rightType->arrayFixedSize > 0) {
            if (leftType->arrayFixedSize > 0 && leftType->arrayFixedSize != rightType->arrayFixedSize) {
                // 数组大小不匹配，但这里只做类型检查，不报告错误
                // 错误报告在编译时进行
            }
        }
    }
    return ZR_TRUE;
}

// 检查赋值兼容性
TZrBool ZrParser_AssignmentCompatibility_Check(SZrCompilerState *cs, const SZrInferredType *leftType, const SZrInferredType *rightType, SZrFileRange location) {
    return ZrParser_AssignmentCompatibility_CheckDetailed(
            cs,
            leftType,
            rightType,
            location,
            ZR_NULL);
}

// 检查函数调用参数兼容性
TZrBool ZrParser_FunctionCallCompatibility_Check(SZrCompilerState *cs,
                                        SZrTypeEnvironment *env,
                                        SZrString *funcName,
                                        SZrFunctionCall *call,
                                        SZrFunctionTypeInfo *funcType,
                                        const SZrResolvedCallSignature *resolvedSignature,
                                        SZrFileRange location) {
    SZrArray argTypes;
    TZrBool mismatch = ZR_FALSE;
    const SZrArray *parameterTypes;
    const SZrArray *parameterPassingModes;

    if (cs == ZR_NULL || funcType == ZR_NULL) {
        return ZR_FALSE;
    }

    parameterTypes = resolvedSignature != ZR_NULL ? &resolvedSignature->parameterTypes : &funcType->paramTypes;
    parameterPassingModes =
            resolvedSignature != ZR_NULL ? &resolvedSignature->parameterPassingModes : &funcType->parameterPassingModes;

    if (!infer_function_call_argument_types_for_candidate(cs,
                                                          env,
                                                          funcName,
                                                          call,
                                                          funcType,
                                                          &argTypes,
                                                          &mismatch)) {
        return ZR_FALSE;
    }

    if (mismatch) {
        free_inferred_type_array(cs->state, &argTypes);
        return ZR_FALSE;
    }

    if (argTypes.length != parameterTypes->length) {
        free_inferred_type_array(cs->state, &argTypes);
        return ZR_FALSE;
    }

    if (compiler_call_has_spread_argument(call)) {
        for (TZrSize index = 0U;
             parameterPassingModes != ZR_NULL &&
             index < parameterPassingModes->length;
             index++) {
            const EZrParameterPassingMode *mode =
                    (const EZrParameterPassingMode *)ZrCore_Array_Get(
                            (SZrArray *)parameterPassingModes, index);
            if (mode != ZR_NULL &&
                *mode != ZR_PARAMETER_PASSING_MODE_VALUE) {
                ZrParser_Compiler_Error(
                        cs,
                        "Spread arguments can only bind value parameters",
                        location);
                free_inferred_type_array(cs->state, &argTypes);
                return ZR_FALSE;
            }
        }
    } else if (!validate_call_argument_passing_modes(
                       cs,
                       parameterPassingModes,
                       parameterTypes,
                       call,
                       &argTypes,
                       funcType)) {
        free_inferred_type_array(cs->state, &argTypes);
        return ZR_FALSE;
    }

    for (TZrSize i = 0; i < argTypes.length; i++) {
        SZrInferredType *argType = (SZrInferredType *) ZrCore_Array_Get(&argTypes, i);
        SZrInferredType *paramType = (SZrInferredType *) ZrCore_Array_Get((SZrArray *)parameterTypes, i);
        EZrParameterPassingMode passingMode = ZR_PARAMETER_PASSING_MODE_VALUE;
        EZrParameterPassingMode *modePtr = ZR_NULL;

        if (argType == ZR_NULL || paramType == ZR_NULL) {
            free_inferred_type_array(cs->state, &argTypes);
            return ZR_FALSE;
        }

        if (parameterPassingModes != ZR_NULL && i < parameterPassingModes->length) {
            modePtr = (EZrParameterPassingMode *)ZrCore_Array_Get((SZrArray *)parameterPassingModes, i);
            if (modePtr != ZR_NULL) {
                passingMode = *modePtr;
            }
        }

        if (passingMode == ZR_PARAMETER_PASSING_MODE_OUT || passingMode == ZR_PARAMETER_PASSING_MODE_REF) {
            continue;
        }

        if (!ZrParser_InferredType_IsCompatible(argType, paramType) &&
            !type_inference_in_parameter_accepts_owner_reborrow(
                    passingMode, paramType, argType) &&
            !inferred_type_can_use_named_constraint_fallback(cs, argType, paramType) &&
            !ffi_function_call_argument_is_native_boundary_compatible(cs, funcType, i, argType, paramType)) {
            const TZrChar *ownershipDiagnostic =
                    type_inference_ownership_flow_diagnostic_message(paramType, argType);
            if (ownershipDiagnostic != ZR_NULL) {
                ZrParser_Compiler_Error(cs, ownershipDiagnostic, location);
            } else {
                ZrParser_TypeError_Report(cs, "Argument type mismatch", paramType, argType, location);
            }
            free_inferred_type_array(cs->state, &argTypes);
            return ZR_FALSE;
        }

        if (type_inference_inferred_type_is_move_only_struct(cs, argType)) {
            TZrBool reported =
                    type_inference_report_move_only_struct_copy(cs, argType, "argument passing", location);
            free_inferred_type_array(cs->state, &argTypes);
            return reported;
        }
    }

    free_inferred_type_array(cs->state, &argTypes);
    return ZR_TRUE;
}

// 从字面量推断类型
TZrBool ZrParser_LiteralType_Infer(SZrCompilerState *cs, SZrAstNode *node, SZrInferredType *result) {
    if (cs == ZR_NULL || node == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }
    switch (node->type) {
        case ZR_AST_BOOLEAN_LITERAL:
            ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_BOOL);
            return ZR_TRUE;
        case ZR_AST_INTEGER_LITERAL: {
            // 未加后缀的整数字面量统一按 int64 推断。
            // 后续若需要字面量收窄，应由语义层在约束上下文中完成，而不是在基础推断阶段直接缩小。
            ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_INT64);
            type_inference_apply_literal_numeric_range(node, result);
            return ZR_TRUE;
        }
        case ZR_AST_FLOAT_LITERAL:
            // 默认使用DOUBLE
            ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_DOUBLE);
            return ZR_TRUE;
        case ZR_AST_STRING_LITERAL:
        case ZR_AST_TEMPLATE_STRING_LITERAL:
            ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_STRING);
            return ZR_TRUE;
        case ZR_AST_CHAR_LITERAL:
            ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_INT8);
            type_inference_apply_literal_numeric_range(node, result);
            return ZR_TRUE;
        case ZR_AST_NULL_LITERAL:
            ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_NULL);
            result->isNullable = ZR_TRUE;
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static TZrBool infer_identifier_callable_type(SZrCompilerState *cs,
                                              SZrAstNode *node,
                                              const SZrFunctionTypeInfo *funcTypeInfo,
                                              SZrInferredType *result) {
    SZrString *callableName;

    if (cs == ZR_NULL || funcTypeInfo == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }
    if (type_inference_function_rest_parameter(funcTypeInfo) != ZR_NULL) {
        /* A function type cannot say that the function takes more arguments. */
        ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_CLOSURE);
        type_inference_record_function_identifier_reference_fact(cs, node, funcTypeInfo);
        return ZR_TRUE;
    }

    callableName = type_inference_build_callable_type_name_from_signature(cs->state,
                                                           &funcTypeInfo->returnType,
                                                           &funcTypeInfo->paramTypes,
                                                           &funcTypeInfo->parameterPassingModes);
    if (callableName == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_InitFull(cs->state, result, ZR_VALUE_TYPE_CLOSURE, ZR_FALSE, callableName);
    type_inference_record_function_identifier_reference_fact(cs, node, funcTypeInfo);
    return ZR_TRUE;
}

static void record_unresolved_computed_key_read(SZrCompilerState *cs, SZrAstNode *node) {
    SZrSemanticReferenceFact fact = {0};

    if (cs->semanticContext == ZR_NULL ||
        ZrParser_SemanticFacts_FindReferenceByNodeAndKind(
                cs->semanticContext, node, ZR_SEMANTIC_REFERENCE_READ) != ZR_NULL) {
        return;
    }
    fact.node = node;
    fact.range = node->location;
    fact.name = node->data.identifier.name;
    fact.syntaxContext = node->data.identifier.syntaxContext;
    fact.kind = ZR_SEMANTIC_REFERENCE_READ;
    ZrParser_SemanticFacts_AppendReference(cs->semanticContext, &fact);
}

static TZrBool infer_identifier_type(SZrCompilerState *cs,
                                    SZrAstNode *node,
                                    SZrInferredType *result,
                                    TZrBool recordMissingKeyRead) {
    SZrFunctionTypeInfo *funcTypeInfo = ZR_NULL;
    TZrBool hasKnownFunction = ZR_FALSE;

    if (cs == ZR_NULL || node == ZR_NULL || result == ZR_NULL || node->type != ZR_AST_IDENTIFIER_LITERAL) {
        return ZR_FALSE;
    }
    SZrString *name = node->data.identifier.name;
    if (name == ZR_NULL) {
        return ZR_FALSE;
    }
    // 在类型环境中查找变量类型
    if (cs->typeEnv != ZR_NULL) {
        if (ZrParser_TypeEnvironment_LookupVariableWithContext(
                    cs->state,
                    cs->typeEnv,
                    name,
                    node->data.identifier.syntaxContext,
                    result)) {
            SZrInferredType normalizedType;
            const SZrTypeBinding *binding =
                    ZrParser_TypeEnvironment_FindVariableBindingWithContext(
                            cs->typeEnv,
                            name,
                            node->data.identifier.syntaxContext);

            ZrParser_InferredType_Init(cs->state, &normalizedType, ZR_VALUE_TYPE_OBJECT);
            if (result->typeName != ZR_NULL &&
                result->elementTypes.length == 0 &&
                inferred_type_from_type_name(cs, result->typeName, &normalizedType) &&
                normalizedType.elementTypes.length > 0) {
                normalizedType.isNullable = result->isNullable;
                normalizedType.ownershipQualifier = result->ownershipQualifier;
                ZrParser_InferredType_Free(cs->state, result);
                ZrParser_InferredType_Copy(cs->state, result, &normalizedType);
            }
            ZrParser_InferredType_Free(cs->state, &normalizedType);
            type_inference_record_identifier_reference_fact(cs, node, binding);
            /* An unannotated source local may have a runtime value without a
             * canonical TypeId. Keep its reference fact unresolved. */
            return ZR_TRUE;
        }

        if (ZrParser_TypeEnvironment_LookupFunctionWithContext(
                    cs->typeEnv, name, node->data.identifier.syntaxContext, &funcTypeInfo)) {
            hasKnownFunction = ZR_TRUE;
            if (infer_identifier_callable_type(cs, node, funcTypeInfo, result)) {
                return ZR_TRUE;
            }
        }
    }

    if (cs->compileTimeTypeEnv != ZR_NULL &&
        ZrParser_TypeEnvironment_LookupFunctionWithContext(
                cs->compileTimeTypeEnv, name, node->data.identifier.syntaxContext, &funcTypeInfo)) {
        hasKnownFunction = ZR_TRUE;
        if (infer_identifier_callable_type(cs, node, funcTypeInfo, result)) {
            return ZR_TRUE;
        }
    }

    if (find_compiler_type_prototype_inference(cs, name) != ZR_NULL) {
        return inferred_type_from_type_name(cs, name, result);
    }
    /* For a bare bracket key, a proven missing name is a variable read, not
     * a missing member. Do not treat implicit receivers or weak callable
     * metadata as absent bindings. */
    if (recordMissingKeyRead && cs->typeEnv != ZR_NULL && !hasKnownFunction &&
        !zr_string_equals_cstr(name, "zr") &&
        !(cs->currentTypeName != ZR_NULL &&
          (zr_string_equals_cstr(name, "this") || zr_string_equals_cstr(name, "super")))) {
        record_unresolved_computed_key_read(cs, node);
    }
    // 未找到变量类型，不立即报错
    // 可能是全局对象 zr 的属性访问，或者子函数，或者全局对象的其他属性
    // 返回默认的 OBJECT 类型，让 compile_identifier 继续处理
    // compile_identifier 会尝试作为全局对象属性访问、子函数访问等
    ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
    return ZR_TRUE;
}

TZrBool ZrParser_IdentifierType_Infer(SZrCompilerState *cs, SZrAstNode *node, SZrInferredType *result) {
    return infer_identifier_type(cs, node, result, ZR_FALSE);
}

static const SZrAstNode *type_inference_skip_unary_plus_identity(
        const SZrAstNode *expression) {
    while (expression != ZR_NULL &&
           expression->type == ZR_AST_UNARY_EXPRESSION &&
           expression->data.unaryExpression.op.op != ZR_NULL &&
           strcmp(expression->data.unaryExpression.op.op, "+") == 0) {
        expression = expression->data.unaryExpression.argument;
    }
    return expression;
}

static TZrBool type_inference_expression_is_exact_zero_identity(
        SZrCompilerState *cs,
        SZrAstNode *expression) {
    SZrInferredType type;
    TZrBool isExactZero;

    if (cs == ZR_NULL || expression == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
    if (!ZrParser_ExpressionType_Infer(cs, expression, &type)) {
        ZrParser_InferredType_Free(cs->state, &type);
        return ZR_FALSE;
    }

    isExactZero = type.baseType == ZR_VALUE_TYPE_INT64 &&
                  type.hasRangeConstraint &&
                  type.minValue == 0 &&
                  type.maxValue == 0;
    ZrParser_InferredType_Free(cs->state, &type);
    return isExactZero;
}

static const SZrAstNode *type_inference_skip_zero_identity_wrapper(
        SZrCompilerState *cs,
        const SZrAstNode *expression) {
    const SZrBinaryExpression *binary;

    while (expression != ZR_NULL) {
        expression = type_inference_skip_unary_plus_identity(expression);
        if (expression == ZR_NULL ||
            expression->type != ZR_AST_BINARY_EXPRESSION) {
            break;
        }

        binary = &expression->data.binaryExpression;
        if (binary->op.op == ZR_NULL) {
            break;
        }

        if (strcmp(binary->op.op, "+") == 0) {
            if (type_inference_expression_is_exact_zero_identity(cs, binary->right)) {
                expression = binary->left;
                continue;
            }
            if (type_inference_expression_is_exact_zero_identity(cs, binary->left)) {
                expression = binary->right;
                continue;
            }
            break;
        }
        if (strcmp(binary->op.op, "-") == 0 &&
            type_inference_expression_is_exact_zero_identity(cs, binary->right)) {
            expression = binary->left;
            continue;
        }
        break;
    }
    return expression;
}

static TZrBool type_inference_binary_operands_are_same_identifier(
        SZrCompilerState *cs,
        const SZrAstNode *left,
        const SZrAstNode *right) {
    left = type_inference_skip_zero_identity_wrapper(cs, left);
    right = type_inference_skip_zero_identity_wrapper(cs, right);
    return left != ZR_NULL &&
           right != ZR_NULL &&
           left->type == ZR_AST_IDENTIFIER_LITERAL &&
           right->type == ZR_AST_IDENTIFIER_LITERAL &&
           left->data.identifier.name != ZR_NULL &&
           right->data.identifier.name != ZR_NULL &&
           ZrCore_String_Equal(left->data.identifier.name, right->data.identifier.name);
}

static TZrBool type_inference_apply_same_identifier_exact_zero_range(
        SZrCompilerState *cs,
        const TZrChar *op,
        const SZrAstNode *left,
        const SZrAstNode *right,
        const SZrInferredType *leftType,
        const SZrInferredType *rightType,
        SZrInferredType *result) {
    TZrBool isSubtractiveIdentity;
    TZrBool isModuloIdentity;

    if (op == ZR_NULL ||
        leftType == ZR_NULL ||
        rightType == ZR_NULL ||
        result == ZR_NULL ||
        leftType->baseType != ZR_VALUE_TYPE_INT64 ||
        rightType->baseType != ZR_VALUE_TYPE_INT64 ||
        !leftType->hasRangeConstraint ||
        !rightType->hasRangeConstraint ||
        leftType->minValue != rightType->minValue ||
        leftType->maxValue != rightType->maxValue ||
        !type_inference_binary_operands_are_same_identifier(cs, left, right)) {
        return ZR_FALSE;
    }

    isSubtractiveIdentity = strcmp(op, "-") == 0;
    isModuloIdentity = strcmp(op, "%") == 0 && leftType->minValue > 0;
    if (!isSubtractiveIdentity && !isModuloIdentity) {
        return ZR_FALSE;
    }

    result->minValue = 0;
    result->maxValue = 0;
    result->hasRangeConstraint = ZR_TRUE;
    ZrParser_NumericRangeSegments_Reset(&result->rangeSegmentCount,
                                        result->rangeSegments,
                                        &result->rangeExtraSegments);
    return ZR_TRUE;
}

// 从一元表达式推断类型
TZrBool ZrParser_UnaryExpressionType_Infer(SZrCompilerState *cs, SZrAstNode *node, SZrInferredType *result) {
    if (cs == ZR_NULL || node == ZR_NULL || result == ZR_NULL || node->type != ZR_AST_UNARY_EXPRESSION) {
        return ZR_FALSE;
    }
    const TZrChar *op = node->data.unaryExpression.op.op;
    SZrAstNode *arg = node->data.unaryExpression.argument;
    if (strcmp(op, "new") == 0 || strcmp(op, "$") == 0) {
        ZrParser_Compiler_Error(cs,
                        "Legacy unary constructor syntax is no longer supported; use init Type(...) for values or new Type(...) for GC classes",
                        node->location);
        return ZR_FALSE;
    }
    // 推断操作数类型
    SZrInferredType argType;
    ZrParser_InferredType_Init(cs->state, &argType, ZR_VALUE_TYPE_OBJECT);
    if (!ZrParser_ExpressionType_Infer(cs, arg, &argType)) {
        ZrParser_InferredType_Free(cs->state, &argType);
        return ZR_FALSE;
    }
    const SZrTypeMemberInfo *operatorMember = type_inference_unary_operator(cs, op, &argType);
    if (operatorMember != ZR_NULL) {
        TZrBool inferred = type_inference_operator_result(cs, operatorMember, result);

        ZrParser_InferredType_Free(cs->state, &argType);
        return inferred;
    }
    if (strcmp(op, "!") == 0) {
        // 逻辑非：结果类型是bool
        ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_BOOL);
        ZrParser_InferredType_Free(cs->state, &argType);
        return ZR_TRUE;
    } else if (strcmp(op, "~") == 0) {
        // 位非：结果类型与操作数类型相同（整数类型）
        ZrParser_InferredType_Copy(cs->state, result, &argType);
        type_inference_apply_unary_numeric_range(cs->state, op, &argType, result);
        ZrParser_InferredType_Free(cs->state, &argType);
        return ZR_TRUE;
    } else if (strcmp(op, "-") == 0 || strcmp(op, "+") == 0) {
        // 取负/正号：结果类型与操作数类型相同
        ZrParser_InferredType_Copy(cs->state, result, &argType);
        type_inference_apply_unary_numeric_range(cs->state, op, &argType, result);
        ZrParser_InferredType_Free(cs->state, &argType);
        return ZR_TRUE;
    }
    ZrParser_InferredType_Free(cs->state, &argType);
    return ZR_FALSE;
}

// 从二元表达式推断类型
TZrBool ZrParser_BinaryExpressionType_Infer(SZrCompilerState *cs, SZrAstNode *node, SZrInferredType *result) {
    if (cs == ZR_NULL || node == ZR_NULL || result == ZR_NULL || node->type != ZR_AST_BINARY_EXPRESSION) {
        return ZR_FALSE;
    }
    const TZrChar *op = node->data.binaryExpression.op.op;
    SZrAstNode *left = node->data.binaryExpression.left;
    SZrAstNode *right = node->data.binaryExpression.right;
    // 推断左右操作数类型
    SZrInferredType leftType, rightType;
    TZrBool hasLeftType = ZR_FALSE;
    TZrBool hasRightType = ZR_FALSE;
    ZrParser_InferredType_Init(cs->state, &leftType, ZR_VALUE_TYPE_OBJECT);
    ZrParser_InferredType_Init(cs->state, &rightType, ZR_VALUE_TYPE_OBJECT);
    hasLeftType = ZrParser_ExpressionType_Infer(cs, left, &leftType);
    hasRightType = hasLeftType ? ZrParser_ExpressionType_Infer(cs, right, &rightType) : ZR_FALSE;
    if (!hasLeftType || !hasRightType) {
        if (hasLeftType) {
            ZrParser_InferredType_Free(cs->state, &leftType);
        }
        if (hasRightType) {
            ZrParser_InferredType_Free(cs->state, &rightType);
        }
        return ZR_FALSE;
    }
    /* A user operator's declaration controls the operand and the result, also in chained expressions and with
     * mixed struct and number operands. A common numeric type cannot describe that. */
    const SZrTypeMemberInfo *operatorMember = type_inference_binary_operator(cs, op, &leftType, &rightType);
    if (operatorMember != ZR_NULL) {
        const SZrInferredType *parameterType = type_inference_operator_parameter(operatorMember);
        TZrBool inferred = (TZrBool)(
                (parameterType == ZR_NULL ||
                 ZrParser_TypeCompatibility_Check(cs, &rightType, parameterType, right->location)) &&
                type_inference_operator_result(cs, operatorMember, result));

        ZrParser_InferredType_Free(cs->state, &leftType);
        ZrParser_InferredType_Free(cs->state, &rightType);
        return inferred;
    }
    // 根据操作符确定结果类型
    if (strcmp(op, "==") == 0 || strcmp(op, "!=") == 0 ||        strcmp(op, "<") == 0 || strcmp(op, ">") == 0 ||        strcmp(op, "<=") == 0 || strcmp(op, ">=") == 0) {
        // 比较运算符：结果类型是bool
        ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_BOOL);
        ZrParser_InferredType_Free(cs->state, &leftType);
        ZrParser_InferredType_Free(cs->state, &rightType);
        return ZR_TRUE;
    } else if (strcmp(op, "&&") == 0 || strcmp(op, "||") == 0) {
        // 逻辑运算符：结果类型是bool
        ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_BOOL);
        ZrParser_InferredType_Free(cs->state, &leftType);
        ZrParser_InferredType_Free(cs->state, &rightType);
        return ZR_TRUE;
    } else if (strcmp(op, "+") == 0 || strcmp(op, "-") == 0 ||               strcmp(op, "*") == 0 || strcmp(op, "/") == 0 ||               strcmp(op, "%") == 0 || strcmp(op, "**") == 0) {
        if (strcmp(op, "+") == 0 &&
            (leftType.baseType == ZR_VALUE_TYPE_STRING ||
             rightType.baseType == ZR_VALUE_TYPE_STRING)) {
            ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_STRING);
            ZrParser_InferredType_Free(cs->state, &leftType);
            ZrParser_InferredType_Free(cs->state, &rightType);
            return ZR_TRUE;
        }

        // 算术运算符：获取公共类型（类型提升）
        if (!ZrParser_InferredType_GetCommonType(cs->state, result, &leftType, &rightType)) {
            // 对类成员访问、动态调用等暂未精确建模的表达式，降级为 object，
            // 避免在 M3 运行时闭环阶段被 M6 的类型系统债务阻塞。
            if (leftType.baseType == ZR_VALUE_TYPE_OBJECT || rightType.baseType == ZR_VALUE_TYPE_OBJECT) {
                ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
                ZrParser_InferredType_Free(cs->state, &leftType);
                ZrParser_InferredType_Free(cs->state, &rightType);
                return ZR_TRUE;
            }

            ZrParser_TypeError_Report(cs, "Incompatible types for arithmetic operation", &leftType, &rightType, node->location);
            ZrParser_InferredType_Free(cs->state, &leftType);
            ZrParser_InferredType_Free(cs->state, &rightType);
            return ZR_FALSE;
        }
        if (!type_inference_apply_same_identifier_exact_zero_range(
                    cs,
                    op,
                    left,
                    right,
                    &leftType,
                    &rightType,
                    result)) {
            type_inference_apply_binary_numeric_range(cs->state, op, &leftType, &rightType, result);
        }
        ZrParser_InferredType_Free(cs->state, &leftType);
        ZrParser_InferredType_Free(cs->state, &rightType);
        return ZR_TRUE;
    } else if (strcmp(op, "<<") == 0 || strcmp(op, ">>") == 0 ||
               strcmp(op, "&") == 0 || strcmp(op, "|") == 0 || strcmp(op, "^") == 0) {
        // 位运算符：结果类型与左操作数类型相同（整数类型）
        ZrParser_InferredType_Copy(cs->state, result, &leftType);
        if (!type_inference_apply_bitwise_identity_range(cs, op, left, right, result) &&
            (strcmp(op, "<<") == 0 || strcmp(op, ">>") == 0)) {
            type_inference_apply_binary_numeric_range(cs->state, op, &leftType, &rightType, result);
        }
        ZrParser_InferredType_Free(cs->state, &leftType);
        ZrParser_InferredType_Free(cs->state, &rightType);
        return ZR_TRUE;
    }
    ZrParser_InferredType_Free(cs->state, &leftType);
    ZrParser_InferredType_Free(cs->state, &rightType);
    return ZR_FALSE;
}

static TZrBool type_inference_logical_expression(SZrCompilerState *cs,
                                                 SZrAstNode *node,
                                                 SZrInferredType *result) {
    SZrAstNode *left;
    SZrAstNode *right;
    SZrInferredType leftType;
    SZrInferredType rightType;
    TZrBool hasLeftType;
    TZrBool hasRightType;

    if (cs == ZR_NULL || node == ZR_NULL || result == ZR_NULL ||
        node->type != ZR_AST_LOGICAL_EXPRESSION) {
        return ZR_FALSE;
    }

    left = node->data.logicalExpression.left;
    right = node->data.logicalExpression.right;
    ZrParser_InferredType_Init(cs->state, &leftType, ZR_VALUE_TYPE_OBJECT);
    ZrParser_InferredType_Init(cs->state, &rightType, ZR_VALUE_TYPE_OBJECT);
    hasLeftType = ZrParser_ExpressionType_Infer(cs, left, &leftType);
    hasRightType = hasLeftType ? ZrParser_ExpressionType_Infer(cs, right, &rightType) : ZR_FALSE;
    ZrParser_InferredType_Free(cs->state, &leftType);
    ZrParser_InferredType_Free(cs->state, &rightType);

    if (!hasLeftType || !hasRightType) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_BOOL);
    return ZR_TRUE;
}

// 从函数调用推断类型
TZrBool ZrParser_FunctionCallType_Infer(SZrCompilerState *cs, SZrAstNode *node, SZrInferredType *result) {
    if (cs == ZR_NULL || node == ZR_NULL || result == ZR_NULL || node->type != ZR_AST_FUNCTION_CALL) {
        return ZR_FALSE;
    }
    ZR_UNUSED_PARAMETER(&node->data.functionCall);
    // 注意：函数调用在 PRIMARY_EXPRESSION 中处理
    // SZrFunctionCall 只有 args 字段，被调用的表达式在 PRIMARY_EXPRESSION 的 property 中
    // 这个函数应该从 PRIMARY_EXPRESSION 调用，而不是直接从 FUNCTION_CALL 调用
    // 如果直接调用，无法获取被调用的表达式，返回默认对象类型
    // 尝试从类型环境查找函数类型（如果函数名可以从上下文中推断）
    // 未来可以从 PRIMARY_EXPRESSION 中获取被调用的表达式进行类型推断
    // 注意：SZrFunctionCall没有callee成员，函数调用在primary expression中处理
    // TODO: 这里暂时跳过，因为函数调用的类型推断在infer_primary_expression_type中处理
    // 默认返回对象类型
    ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
    return ZR_TRUE;
}

// 从Lambda表达式推断类型
static TZrBool infer_lambda_callable_signature(SZrCompilerState *cs,
                                               const SZrLambdaExpression *lambda,
                                               SZrArray *paramTypes,
                                               SZrArray *parameterPassingModes,
                                               SZrInferredType *returnType);
TZrBool ZrParser_LambdaType_Infer(SZrCompilerState *cs, SZrAstNode *node, SZrInferredType *result) {
    SZrArray paramTypes;
    SZrArray parameterPassingModes;
    SZrInferredType returnType;
    SZrString *callableName;

    if (cs == ZR_NULL || node == ZR_NULL || result == ZR_NULL || node->type != ZR_AST_LAMBDA_EXPRESSION) {
        return ZR_FALSE;
    }

    if (!infer_lambda_callable_signature(cs, &node->data.lambdaExpression, &paramTypes, &parameterPassingModes, &returnType)) {
        return ZR_FALSE;
    }

    callableName = type_inference_build_callable_type_name_from_signature(cs->state, &returnType, &paramTypes, &parameterPassingModes);
    ZrParser_InferredType_InitFull(cs->state, result, ZR_VALUE_TYPE_CLOSURE, ZR_FALSE, callableName);

    free_inferred_type_array(cs->state, &paramTypes);
    if (parameterPassingModes.isValid) {
        ZrCore_Array_Free(cs->state, &parameterPassingModes);
    }
    ZrParser_InferredType_Free(cs->state, &returnType);
    return ZR_TRUE;
}

TZrBool ZrParser_TypeInference_TryApplyInitializerNumericRange(
        SZrState *state,
        SZrInferredType *bindingType,
        const SZrInferredType *initializerType) {
    if (state == ZR_NULL ||
        bindingType == ZR_NULL ||
        initializerType == ZR_NULL ||
        !ZR_VALUE_IS_TYPE_NUMBER(bindingType->baseType) ||
        !ZR_VALUE_IS_TYPE_NUMBER(initializerType->baseType) ||
        !initializerType->hasRangeConstraint ||
        !ZrParser_InferredType_IsCompatible(initializerType, bindingType)) {
        return ZR_FALSE;
    }

    bindingType->hasRangeConstraint = ZR_TRUE;
    bindingType->minValue = initializerType->minValue;
    bindingType->maxValue = initializerType->maxValue;
    (void)ZrParser_InferredType_CopyRangeSegments(state, bindingType, initializerType);
    return ZR_TRUE;
}

static void infer_lambda_return_type_register_variable_declaration(SZrCompilerState *cs, SZrAstNode *node) {
    SZrVariableDeclaration *declaration;
    SZrInferredType bindingType;
    TZrBool hasBindingType = ZR_FALSE;

    if (cs == ZR_NULL || cs->state == ZR_NULL || cs->typeEnv == ZR_NULL || node == ZR_NULL ||
        node->type != ZR_AST_VARIABLE_DECLARATION) {
        return;
    }

    declaration = &node->data.variableDeclaration;
    if (declaration->pattern == ZR_NULL || declaration->pattern->type != ZR_AST_IDENTIFIER_LITERAL ||
        declaration->pattern->data.identifier.name == ZR_NULL) {
        return;
    }

    ZrParser_InferredType_Init(cs->state, &bindingType, ZR_VALUE_TYPE_OBJECT);
    if (declaration->typeInfo != ZR_NULL) {
        hasBindingType = ZrParser_AstTypeToInferredType_Convert(cs, declaration->typeInfo, &bindingType);
        if (hasBindingType && declaration->value != ZR_NULL) {
            SZrInferredType initializerType;
            ZrParser_InferredType_Init(cs->state, &initializerType, ZR_VALUE_TYPE_OBJECT);
            if (ZrParser_ExpressionType_Infer(cs, declaration->value, &initializerType)) {
                (void)ZrParser_TypeInference_TryApplyInitializerNumericRange(cs->state,
                                                                             &bindingType,
                                                                             &initializerType);
            }
            ZrParser_InferredType_Free(cs->state, &initializerType);
        }
    } else if (declaration->value != ZR_NULL) {
        hasBindingType = ZrParser_ExpressionType_Infer(cs, declaration->value, &bindingType);
    }

    if (cs->hasError) {
        ZrParser_InferredType_Free(cs->state, &bindingType);
        return;
    }

    if (!hasBindingType) {
        ZrParser_InferredType_Free(cs->state, &bindingType);
        ZrParser_InferredType_Init(cs->state, &bindingType, ZR_VALUE_TYPE_OBJECT);
    }

    ZrParser_TypeEnvironment_RegisterVariableEx(cs->state,
                                              cs->typeEnv,
                                              declaration->pattern->data.identifier.name,
                                              &bindingType,
                                              node,
                                              declaration->pattern->location);
    ZrParser_InferredType_Free(cs->state, &bindingType);
    /* A call of a lambda in this variable has the result type of the lambda, as in the code of the function. */
    if (declaration->typeInfo == ZR_NULL && declaration->value != ZR_NULL) {
        ZrParser_Compiler_RegisterCallableValueBindingWithContext(
                cs, declaration->pattern->data.identifier.name, declaration->value,
                declaration->pattern->data.identifier.syntaxContext);
    }
}

static void infer_lambda_return_type_predeclare_block_functions(SZrCompilerState *cs, SZrAstNodeArray *statements) {
    if (cs == ZR_NULL || statements == ZR_NULL) {
        return;
    }

    for (TZrSize index = 0; index < statements->count; index++) {
        SZrAstNode *statement = statements->nodes[index];
        SZrAstNode *previousFunctionNode;

        if (statement == ZR_NULL || statement->type != ZR_AST_FUNCTION_DECLARATION) {
            continue;
        }

        previousFunctionNode = cs->currentFunctionNode;
        cs->currentFunctionNode = statement;
        compiler_register_function_type_binding(cs, &statement->data.functionDeclaration);
        cs->currentFunctionNode = previousFunctionNode;
        if (cs->hasError) {
            return;
        }
    }
}

static void infer_lambda_return_type_from_node(SZrCompilerState *cs,
                                               SZrAstNode *node,
                                               TZrBool *foundReturn,
                                               SZrInferredType *result) {
    if (cs == ZR_NULL || node == ZR_NULL || foundReturn == ZR_NULL || result == ZR_NULL) {
        return;
    }

    switch (node->type) {
        case ZR_AST_BLOCK: {
            SZrBlock *block = &node->data.block;
            SZrTypeEnvironment *savedEnv;
            SZrTypeEnvironment *blockEnv;
            if (block->body == ZR_NULL) {
                return;
            }

            savedEnv = cs->typeEnv;
            blockEnv = ZrParser_TypeEnvironment_New(cs->state);
            if (blockEnv != ZR_NULL) {
                blockEnv->parent = savedEnv;
                blockEnv->semanticContext = cs->semanticContext;
                cs->typeEnv = blockEnv;
            }

            infer_lambda_return_type_predeclare_block_functions(cs, block->body);
            for (TZrSize index = 0; index < block->body->count; index++) {
                infer_lambda_return_type_from_node(cs, block->body->nodes[index], foundReturn, result);
                if (cs->hasError || *foundReturn) {
                    break;
                }
            }

            cs->typeEnv = savedEnv;
            if (blockEnv != ZR_NULL) {
                ZrParser_TypeEnvironment_Free(cs->state, blockEnv);
            }
            return;
        }
        case ZR_AST_RETURN_STATEMENT: {
            SZrReturnStatement *returnStmt = &node->data.returnStatement;
            if (returnStmt->expr != ZR_NULL) {
                ZrParser_ExpressionType_Infer(cs, returnStmt->expr, result);
            } else {
                ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_NULL);
            }
            *foundReturn = ZR_TRUE;
            return;
        }
        case ZR_AST_VARIABLE_DECLARATION:
            infer_lambda_return_type_register_variable_declaration(cs, node);
            return;
        case ZR_AST_IF_EXPRESSION: {
            infer_lambda_return_type_from_node(cs, node->data.ifExpression.thenExpr, foundReturn, result);
            if (*foundReturn) {
                return;
            }
            infer_lambda_return_type_from_node(cs, node->data.ifExpression.elseExpr, foundReturn, result);
            return;
        }
        case ZR_AST_WHILE_LOOP: {
            TZrBool conditionValue = ZR_FALSE;

            if (type_inference_node_bool_value(node->data.whileLoop.cond, &conditionValue) &&
                conditionValue) {
                infer_lambda_return_type_from_node(cs,
                                                   node->data.whileLoop.block,
                                                   foundReturn,
                                                   result);
            }
            return;
        }
        case ZR_AST_FOR_LOOP: {
            TZrBool conditionValue = ZR_TRUE;

            infer_lambda_return_type_from_node(cs, node->data.forLoop.init, foundReturn, result);
            if (cs->hasError || *foundReturn) {
                return;
            }

            if (node->data.forLoop.cond != ZR_NULL &&
                (!type_inference_node_bool_value(node->data.forLoop.cond, &conditionValue) ||
                 !conditionValue)) {
                return;
            }

            infer_lambda_return_type_from_node(cs,
                                               node->data.forLoop.block,
                                               foundReturn,
                                               result);
            return;
        }
        default:
            return;
    }
}

/* An untyped value, or an array literal with untyped elements, can have the declared type. */
static TZrBool returned_type_is_unknown(const SZrInferredType *returned, const SZrInferredType *declared) {
    while (returned->baseType == ZR_VALUE_TYPE_ARRAY && declared->baseType == ZR_VALUE_TYPE_ARRAY &&
           returned->elementTypes.length != 0u && declared->elementTypes.length != 0u) {
        returned = (const SZrInferredType *)ZrCore_Array_Get((SZrArray *)&returned->elementTypes, 0u);
        declared = (const SZrInferredType *)ZrCore_Array_Get((SZrArray *)&declared->elementTypes, 0u);
    }
    return (TZrBool)(returned->baseType == ZR_VALUE_TYPE_OBJECT && returned->typeName == ZR_NULL);
}

static TZrBool infer_lambda_callable_signature(SZrCompilerState *cs,
                                               const SZrLambdaExpression *lambda,
                                               SZrArray *paramTypes,
                                               SZrArray *parameterPassingModes,
                                               SZrInferredType *returnType) {
    SZrTypeEnvironment *savedEnv;
    SZrTypeEnvironment *lambdaEnv;

    if (cs == ZR_NULL || lambda == ZR_NULL || paramTypes == ZR_NULL ||
        parameterPassingModes == ZR_NULL || returnType == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrCore_Array_Construct(paramTypes);
    ZrCore_Array_Construct(parameterPassingModes);
    ZrCore_Array_Init(cs->state,
                      paramTypes,
                      sizeof(SZrInferredType),
                      lambda->params != ZR_NULL ? lambda->params->count : 0);
    ZrCore_Array_Init(cs->state,
                      parameterPassingModes,
                      sizeof(EZrParameterPassingMode),
                      lambda->params != ZR_NULL ? lambda->params->count : 0);

    if (lambda->params != ZR_NULL) {
        for (TZrSize index = 0; index < lambda->params->count; index++) {
            SZrAstNode *paramNode = lambda->params->nodes[index];
            SZrInferredType paramType;
            EZrParameterPassingMode passingMode = ZR_PARAMETER_PASSING_MODE_VALUE;

            ZrParser_InferredType_Init(cs->state, &paramType, ZR_VALUE_TYPE_OBJECT);
            if (paramNode != ZR_NULL && paramNode->type == ZR_AST_PARAMETER) {
                SZrParameter *param = &paramNode->data.parameter;
                passingMode = param->passingMode;
                if (param->typeInfo != ZR_NULL &&
                    !ZrParser_AstTypeToInferredType_Convert(cs, param->typeInfo, &paramType)) {
                    ZrParser_InferredType_Free(cs->state, &paramType);
                    free_inferred_type_array(cs->state, paramTypes);
                    if (parameterPassingModes->isValid) {
                        ZrCore_Array_Free(cs->state, parameterPassingModes);
                    }
                    ZrCore_Array_Construct(paramTypes);
                    ZrCore_Array_Construct(parameterPassingModes);
                    return ZR_FALSE;
                }
            }

            ZrCore_Array_Push(cs->state, paramTypes, &paramType);
            ZrCore_Array_Push(cs->state, parameterPassingModes, &passingMode);
        }
    }

    ZrParser_InferredType_Init(cs->state, returnType, ZR_VALUE_TYPE_OBJECT);
    {
        TZrBool foundReturn = ZR_FALSE;
        savedEnv = cs->typeEnv;
        lambdaEnv = ZrParser_TypeEnvironment_New(cs->state);
        if (lambdaEnv != ZR_NULL) {
            lambdaEnv->parent = savedEnv;
            lambdaEnv->semanticContext = cs->semanticContext;
            cs->typeEnv = lambdaEnv;
            if (lambda->params != ZR_NULL) {
                for (TZrSize index = 0; index < lambda->params->count; index++) {
                    SZrAstNode *paramNode = lambda->params->nodes[index];
                    SZrInferredType *paramType =
                            (SZrInferredType *)ZrCore_Array_Get(paramTypes, index);
                    if (paramNode != ZR_NULL && paramNode->type == ZR_AST_PARAMETER &&
                        paramNode->data.parameter.name != ZR_NULL &&
                        paramNode->data.parameter.name->name != ZR_NULL &&
                        paramType != ZR_NULL) {
                        ZrParser_TypeEnvironment_RegisterVariableEx(cs->state,
                                                                  lambdaEnv,
                                                                  paramNode->data.parameter.name->name,
                                                                  paramType,
                                                                  paramNode,
                                                                  paramNode->data.parameter.nameLocation);
                    }
                }
            }
        }
        infer_lambda_return_type_from_node(cs, lambda->block, &foundReturn, returnType);
        cs->typeEnv = savedEnv;
        if (lambdaEnv != ZR_NULL) {
            ZrParser_TypeEnvironment_Free(cs->state, lambdaEnv);
        }
        if (!foundReturn) {
            ZrParser_InferredType_Init(cs->state, returnType, ZR_VALUE_TYPE_NULL);
        }
        if (lambda->returnType != ZR_NULL && !cs->hasError) {
            /* The declared type is the type of the closure, as it is for a function. A body that cannot
             * have this type keeps its own type, so that a typed binding still reports the mismatch. */
            SZrInferredType declaredType;

            ZrParser_InferredType_Init(cs->state, &declaredType, ZR_VALUE_TYPE_OBJECT);
            if (ZrParser_AstTypeToInferredType_Convert(cs, lambda->returnType, &declaredType) &&
                (!foundReturn || returned_type_is_unknown(returnType, &declaredType) ||
                 type_inference_value_type_fits(cs, returnType, &declaredType))) {
                ZrParser_InferredType_Free(cs->state, returnType);
                ZrParser_InferredType_Init(cs->state, returnType, ZR_VALUE_TYPE_OBJECT);
                ZrParser_InferredType_Copy(cs->state, returnType, &declaredType);
            }
            ZrParser_InferredType_Free(cs->state, &declaredType);
        }
    }

    return ZR_TRUE;
}

static TZrBool infer_type_literal_expression_type(SZrCompilerState *cs,
                                                   SZrAstNode *node,
                                                   SZrInferredType *result) {
    SZrString *typeName;
    const ZrLibCanonicalTypeRoleDescriptor *typeInfoRole;

    if (cs == ZR_NULL || node == ZR_NULL || result == ZR_NULL ||
        node->type != ZR_AST_TYPE_LITERAL_EXPRESSION ||
        node->data.typeLiteralExpression.typeInfo == ZR_NULL) {
        return ZR_FALSE;
    }

    typeInfoRole = ZrParser_ReflectionCompileSurface_FindByRole(
            cs->state != ZR_NULL ? cs->state->global : ZR_NULL,
            ZR_CANONICAL_TYPE_ROLE_BUILTIN_METADATA_ROOT);
    if (typeInfoRole == ZR_NULL) {
        return ZR_FALSE;
    }
    typeName = ZrCore_String_CreateFromNative(
            cs->state, (TZrNativeString)typeInfoRole->canonicalName);
    if (typeName == ZR_NULL) {
        return ZR_FALSE;
    }

    ensure_builtin_reflection_compile_type(cs, typeName);
    ZrParser_InferredType_InitFull(cs->state, result, ZR_VALUE_TYPE_OBJECT, ZR_FALSE, typeName);
    return ZR_TRUE;
}

SZrString *type_inference_array_type_name(SZrState *state,
                                         const SZrInferredType *elementType,
                                         TZrBool hasFixedSize,
                                         TZrSize fixedSize) {
    TZrChar elementBuffer[ZR_PARSER_TYPE_NAME_BUFFER_LENGTH];
    TZrChar nameBuffer[ZR_PARSER_DETAIL_BUFFER_LENGTH];
    const TZrChar *elementName;
    TZrInt32 written;

    if (state == ZR_NULL || elementType == ZR_NULL) {
        return ZR_NULL;
    }

    elementName = ZrParser_TypeNameString_Get(state, elementType, elementBuffer, sizeof(elementBuffer));
    if (elementName == ZR_NULL) {
        return ZR_NULL;
    }

    if (hasFixedSize) {
        written = snprintf(nameBuffer, sizeof(nameBuffer), "%s[%zu]", elementName, fixedSize);
    } else {
        written = snprintf(nameBuffer, sizeof(nameBuffer), "%s[]", elementName);
    }

    if (written <= 0 || (TZrSize)written >= sizeof(nameBuffer)) {
        return ZR_NULL;
    }

    return ZrCore_String_Create(state, nameBuffer, (TZrSize)written);
}

static TZrBool init_wrapped_array_inferred_type(SZrCompilerState *cs,
                                                const SZrInferredType *elementType,
                                                TZrBool hasArraySizeConstraint,
                                                TZrSize arrayFixedSize,
                                                TZrSize arrayMinSize,
                                                TZrSize arrayMaxSize,
                                                SZrInferredType *result) {
    SZrInferredType copiedElement;

    if (cs == ZR_NULL || elementType == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_ARRAY);
    result->protocolMask = ZR_PROTOCOL_BIT(ZR_PROTOCOL_ID_ITERABLE);
    ZrCore_Array_Init(cs->state, &result->elementTypes, sizeof(SZrInferredType), 1);

    ZrParser_InferredType_Init(cs->state, &copiedElement, ZR_VALUE_TYPE_OBJECT);
    ZrParser_InferredType_Copy(cs->state, &copiedElement, elementType);
    ZrCore_Array_Push(cs->state, &result->elementTypes, &copiedElement);

    result->hasArraySizeConstraint = hasArraySizeConstraint;
    result->arrayFixedSize = arrayFixedSize;
    result->arrayMinSize = arrayMinSize;
    result->arrayMaxSize = arrayMaxSize;
    result->typeName = type_inference_array_type_name(cs->state,
                                                    elementType,
                                                    hasArraySizeConstraint && arrayFixedSize > 0,
                                                    arrayFixedSize);
    return ZR_TRUE;
}

// 从数组字面量推断类型
TZrBool ZrParser_ArrayLiteralType_Infer(SZrCompilerState *cs, SZrAstNode *node, SZrInferredType *result) {
    SZrArrayLiteral *arrayLiteral;
    SZrInferredType commonElementType;
    TZrBool hasCommonElementType = ZR_FALSE;

    if (cs == ZR_NULL || node == ZR_NULL || result == ZR_NULL || node->type != ZR_AST_ARRAY_LITERAL) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_ARRAY);
    result->protocolMask = ZR_PROTOCOL_BIT(ZR_PROTOCOL_ID_ITERABLE);
    result->adaptingExpression = node;
    arrayLiteral = &node->data.arrayLiteral;
    if (arrayLiteral->elements == ZR_NULL || arrayLiteral->elements->count == 0) {
        return ZR_TRUE;
    }

    ZrParser_InferredType_Init(cs->state, &commonElementType, ZR_VALUE_TYPE_OBJECT);
    for (TZrSize index = 0; index < arrayLiteral->elements->count; index++) {
        SZrAstNode *elementNode = arrayLiteral->elements->nodes[index];
        SZrInferredType elementType;

        if (elementNode == ZR_NULL) {
            continue;
        }

        ZrParser_InferredType_Init(cs->state, &elementType, ZR_VALUE_TYPE_OBJECT);
        if (!ZrParser_ExpressionType_Infer(cs, elementNode, &elementType)) {
            ZrParser_InferredType_Free(cs->state, &elementType);
            if (hasCommonElementType) {
                ZrParser_InferredType_Free(cs->state, &commonElementType);
            }
            return ZR_FALSE;
        }

        if (!hasCommonElementType) {
            ZrParser_InferredType_Copy(cs->state, &commonElementType, &elementType);
            hasCommonElementType = ZR_TRUE;
            ZrParser_InferredType_Free(cs->state, &elementType);
            continue;
        }

        {
            SZrInferredType mergedType;

            ZrParser_InferredType_Init(cs->state, &mergedType, ZR_VALUE_TYPE_OBJECT);
            if (ZrParser_InferredType_GetCommonType(cs->state, &mergedType, &commonElementType, &elementType)) {
                ZrParser_InferredType_Free(cs->state, &commonElementType);
                ZrParser_InferredType_Init(cs->state, &commonElementType, ZR_VALUE_TYPE_OBJECT);
                ZrParser_InferredType_Copy(cs->state, &commonElementType, &mergedType);
                ZrParser_InferredType_Free(cs->state, &mergedType);
            } else {
                ZrParser_InferredType_Free(cs->state, &commonElementType);
                ZrParser_InferredType_Init(cs->state, &commonElementType, ZR_VALUE_TYPE_OBJECT);
            }
        }

        ZrParser_InferredType_Free(cs->state, &elementType);
    }

    if (!hasCommonElementType) {
        ZrParser_InferredType_Free(cs->state, &commonElementType);
        return ZR_TRUE;
    }

    ZrCore_Array_Init(cs->state, &result->elementTypes, sizeof(SZrInferredType), 1);
    ZrCore_Array_Push(cs->state, &result->elementTypes, &commonElementType);
    result->hasArraySizeConstraint = ZR_TRUE;
    result->arrayFixedSize = arrayLiteral->elements->count;
    result->arrayMinSize = arrayLiteral->elements->count;
    result->arrayMaxSize = arrayLiteral->elements->count;
    result->typeName = type_inference_array_type_name(cs->state,
                                                    &commonElementType,
                                                    ZR_TRUE,
                                                    arrayLiteral->elements->count);
    return ZR_TRUE;
}

// 从对象字面量推断类型
TZrBool ZrParser_ObjectLiteralType_Infer(SZrCompilerState *cs, SZrAstNode *node, SZrInferredType *result) {
    SZrObjectLiteral *objectLiteral;

    if (cs == ZR_NULL || node == ZR_NULL || result == ZR_NULL || node->type != ZR_AST_OBJECT_LITERAL) {
        return ZR_FALSE;
    }

    // 对象字面量返回对象类型
    ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
    objectLiteral = &node->data.objectLiteral;
    if (objectLiteral->properties == ZR_NULL) {
        return ZR_TRUE;
    }

    for (TZrSize index = 0; index < objectLiteral->properties->count; index++) {
        SZrAstNode *propertyNode = objectLiteral->properties->nodes[index];
        SZrAstNode *keyNode;
        SZrAstNode *valueNode;
        SZrInferredType keyType;
        SZrInferredType valueType;

        if (propertyNode == ZR_NULL || propertyNode->type != ZR_AST_KEY_VALUE_PAIR) {
            continue;
        }

        keyNode = propertyNode->data.keyValuePair.key;
        if (propertyNode->data.keyValuePair.keyIsComputed && keyNode != ZR_NULL) {
            ZrParser_InferredType_Init(cs->state, &keyType, ZR_VALUE_TYPE_OBJECT);
            (void)ZrParser_ExpressionType_Infer(cs, keyNode, &keyType);
            ZrParser_InferredType_Free(cs->state, &keyType);
        }

        valueNode = propertyNode->data.keyValuePair.value;
        if (valueNode == ZR_NULL) {
            continue;
        }

        ZrParser_InferredType_Init(cs->state, &valueType, ZR_VALUE_TYPE_OBJECT);
        (void)ZrParser_ExpressionType_Infer(cs, valueNode, &valueType);
        ZrParser_InferredType_Free(cs->state, &valueType);
    }

    return ZR_TRUE;
}

// 从条件表达式推断类型
static TZrBool type_inference_boolean_literal_value(const SZrAstNode *node, TZrBool *outValue) {
    if (outValue != ZR_NULL) {
        *outValue = ZR_FALSE;
    }
    if (node == ZR_NULL || node->type != ZR_AST_BOOLEAN_LITERAL || outValue == ZR_NULL) {
        return ZR_FALSE;
    }

    *outValue = node->data.booleanLiteral.value;
    return ZR_TRUE;
}

static TZrBool type_inference_known_bool_from_type(const SZrInferredType *type, TZrBool *outValue) {
    if (outValue != ZR_NULL) {
        *outValue = ZR_FALSE;
    }
    if (type == ZR_NULL ||
        outValue == ZR_NULL ||
        type->baseType != ZR_VALUE_TYPE_BOOL ||
        !type->hasKnownBoolValue) {
        return ZR_FALSE;
    }

    *outValue = type->knownBoolValue;
    return ZR_TRUE;
}

static TZrBool type_inference_condition_known_bool_value(SZrCompilerState *cs,
                                                         SZrAstNode *condition,
                                                         const SZrInferredType *conditionType,
                                                         TZrBool *outValue) {
    if (type_inference_boolean_literal_value(condition, outValue)) {
        return ZR_TRUE;
    }

    if (type_inference_known_bool_from_type(conditionType, outValue)) {
        return ZR_TRUE;
    }

    /* Speculative range replay has no source semantic context. Pure AST
     * constants remain valid there, unlike facts tied to an earlier environment. */
    return type_inference_node_bool_value(condition, outValue) ||
           type_inference_logical_fact_known_bool_value(cs, condition, outValue, ZR_NULL);
}

TZrBool ZrParser_ConditionalType_Infer(SZrCompilerState *cs, SZrAstNode *node, SZrInferredType *result) {
    SZrConditionalExpression *condExpr;
    TZrBool conditionValue = ZR_FALSE;
    SZrInferredType conditionType;
    SZrInferredType thenType, elseType;
    TZrBool hasConditionType = ZR_FALSE;
    TZrBool hasThenType = ZR_FALSE;
    TZrBool hasElseType = ZR_FALSE;

    if (cs == ZR_NULL || node == ZR_NULL || result == ZR_NULL || node->type != ZR_AST_CONDITIONAL_EXPRESSION) {
        return ZR_FALSE;
    }
    condExpr = &node->data.conditionalExpression;
    ZrParser_InferredType_Init(cs->state, &conditionType, ZR_VALUE_TYPE_OBJECT);
    if (condExpr->test != ZR_NULL) {
        hasConditionType = ZrParser_ExpressionType_Infer(cs, condExpr->test, &conditionType);
    }

    if (type_inference_condition_known_bool_value(cs,
                                                  condExpr->test,
                                                  hasConditionType ? &conditionType : ZR_NULL,
                                                  &conditionValue)) {
        SZrAstNode *selectedBranch = conditionValue ? condExpr->consequent : condExpr->alternate;
        if (selectedBranch == ZR_NULL ||
            !ZrParser_ExpressionType_Infer(cs, selectedBranch, result)) {
            ZrParser_InferredType_Free(cs->state, &conditionType);
            return ZR_FALSE;
        }
        type_inference_record_constant_conditional_branch_facts(cs, node, conditionValue);
        type_inference_conditional_apply_target_number(node, result);
        ZrParser_InferredType_Free(cs->state, &conditionType);
        return ZR_TRUE;
    }
    ZrParser_InferredType_Free(cs->state, &conditionType);
    // 推断then和else分支类型
    ZrParser_InferredType_Init(cs->state, &thenType, ZR_VALUE_TYPE_OBJECT);
    ZrParser_InferredType_Init(cs->state, &elseType, ZR_VALUE_TYPE_OBJECT);
    hasThenType = ZrParser_ExpressionType_Infer(cs, condExpr->consequent, &thenType);
    hasElseType = hasThenType ? ZrParser_ExpressionType_Infer(cs, condExpr->alternate, &elseType) : ZR_FALSE;
    if (!hasThenType || !hasElseType) {
        if (hasThenType) {
            ZrParser_InferredType_Free(cs->state, &thenType);
        }
        if (hasElseType) {
            ZrParser_InferredType_Free(cs->state, &elseType);
        }
        return ZR_FALSE;
    }
    // 获取公共类型
    if (!type_inference_conditional_array_type(cs, node, &thenType, &elseType, result) &&
        !type_inference_conditional_common_type(cs, node, &thenType, &elseType, result)) {
        // 类型不兼容，报告错误
        ZrParser_TypeError_Report(cs, "Incompatible types in conditional expression branches", &thenType, &elseType, node->location);
        ZrParser_InferredType_Free(cs->state, &thenType);
        ZrParser_InferredType_Free(cs->state, &elseType);
        return ZR_FALSE;
    }
    type_inference_conditional_apply_target_number(node, result);
    ZrParser_InferredType_Free(cs->state, &thenType);
    ZrParser_InferredType_Free(cs->state, &elseType);
    return ZR_TRUE;
}

static TZrBool type_inference_value_keeps_type(SZrCompilerState *cs,
                                               const SZrInferredType *valueType,
                                               const SZrInferredType *variableType) {
    return (TZrBool)(type_inference_value_type_fits(cs, valueType, variableType) &&
                     ZrParser_InferredType_GetConversionOpcode(valueType, variableType) ==
                             ZR_INSTRUCTION_ENUM(ENUM_MAX));
}

/* The type of a variable whose type was narrowed by an assignment before the current loop cannot be widened in the
 * loop: the code at the start of the loop already uses the narrow type, and it runs again. */
static const SZrInferredType *type_inference_find_declared_type(SZrCompilerState *cs, const SZrTypeBinding *binding) {
    const SZrLoopLabel *loop;

    if (cs->semanticContext == ZR_NULL || binding->declaredTypeId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_NULL;
    }
    if (cs->loopLabelStack.length > 0u) {
        loop = (const SZrLoopLabel *)ZrCore_Array_Get(&cs->loopLabelStack, cs->loopLabelStack.length - 1u);
        if (binding->narrowedAt <= loop->startInstruction) {
            return ZR_NULL;
        }
    }
    for (TZrSize index = 0; index < cs->semanticContext->types.length; index++) {
        const SZrSemanticTypeRecord *record =
                (const SZrSemanticTypeRecord *)ZrCore_Array_Get(&cs->semanticContext->types, index);

        if (record->id == binding->declaredTypeId) {
            /* The record has no array size, which the check needs. */
            return record->inferredType.baseType != ZR_VALUE_TYPE_ARRAY ? &record->inferredType : ZR_NULL;
        }
    }
    return ZR_NULL;
}

void type_inference_select_assignment_target_type(SZrCompilerState *cs,
                                                  const SZrTypeBinding *binding,
                                                  const SZrInferredType *valueType,
                                                  SZrInferredType *targetType) {
    const SZrInferredType *declaredType;

    if (type_inference_value_keeps_type(cs, valueType, targetType)) {
        return;
    }
    declaredType = type_inference_find_declared_type(cs, binding);
    if (declaredType != ZR_NULL) {
        ZrParser_InferredType_Free(cs->state, targetType);
        ZrParser_InferredType_Copy(cs->state, targetType, declaredType);
    }
}

static SZrTypeBinding *type_inference_find_binding_in_scope(SZrTypeEnvironment *env, SZrString *name) {
    const SZrTypeBinding *binding = ZR_NULL;

    return type_environment_find_current_variable_binding(env, name, ZrParser_SyntaxContext_Root(), &binding)
                   ? (SZrTypeBinding *)binding
                   : ZR_NULL;
}

void type_inference_note_assigned_type(SZrCompilerState *cs, SZrString *name, const SZrInferredType *valueType) {
    const SZrTypeBinding *binding;
    const SZrInferredType *declaredType;
    SZrInferredType newType;
    SZrTypeBinding *scopeBinding;
    TZrTypeId declaredTypeId = ZR_SEMANTIC_ID_INVALID;

    ZrParser_InferredType_Init(cs->state, &newType, ZR_VALUE_TYPE_OBJECT);
    ZrParser_InferredType_Copy(cs->state, &newType, valueType);
    binding = ZrParser_TypeEnvironment_FindVariableBindingWithContext(cs->typeEnv, name, ZrParser_SyntaxContext_Root());
    if (binding != ZR_NULL) {
        SZrInferredType targetType;

        declaredType = type_inference_find_declared_type(cs, binding);
        declaredTypeId = declaredType != ZR_NULL ? binding->declaredTypeId : binding->typeId;
        ZrParser_InferredType_Init(cs->state, &targetType, ZR_VALUE_TYPE_OBJECT);
        ZrParser_InferredType_Copy(cs->state, &targetType, &binding->type);
        type_inference_select_assignment_target_type(cs, binding, valueType, &targetType);
        /* The storage of a nullable struct differs from the storage of the struct, so the variable keeps its type. */
        if (compiler_type_is_nullable_struct(cs, &targetType) ||
            type_inference_adapting_expression_fits(cs, valueType, &targetType) ||
            ZrParser_InferredType_GetConversionOpcode(valueType, &targetType) != ZR_INSTRUCTION_ENUM(ENUM_MAX) ||
            (valueType->baseType == ZR_VALUE_TYPE_NULL && targetType.baseType != ZR_VALUE_TYPE_NULL)) {
            /* The variable holds the converted value. Null says nothing about the next value. */
            ZrParser_InferredType_Free(cs->state, &newType);
            ZrParser_InferredType_Copy(cs->state, &newType, &targetType);
            newType.hasPackedStructElements = ZR_FALSE;
            newType.hasRangeConstraint = ZR_FALSE;
            newType.minValue = newType.maxValue = 0;
            ZrParser_InferredType_ResetRangeSegments(&newType);
        }
        ZrParser_InferredType_Free(cs->state, &targetType);
    }

    ZrParser_TypeEnvironment_RegisterVariable(cs->state, cs->typeEnv, name, &newType);
    scopeBinding = type_inference_find_binding_in_scope(cs->typeEnv, name);
    if (scopeBinding != ZR_NULL && scopeBinding->typeId != declaredTypeId) {
        scopeBinding->declaredTypeId = declaredTypeId;
        scopeBinding->narrowedAt = cs->instructionCount;
    }

    /* After this scope the variable may hold the new value or an older one. */
    for (SZrTypeEnvironment *env = cs->typeEnv;
         env->parent != ZR_NULL && (scopeBinding == ZR_NULL || !scopeBinding->hasDeclarationRange);) {
        env = env->parent;
        scopeBinding = type_inference_find_binding_in_scope(env, name);
        if (scopeBinding == ZR_NULL || type_inference_value_keeps_type(cs, &newType, &scopeBinding->type)) {
            continue;
        }
        declaredType = type_inference_find_declared_type(cs, scopeBinding);
        if (declaredType != ZR_NULL) {
            ZrParser_InferredType_Free(cs->state, &scopeBinding->type);
            ZrParser_InferredType_Copy(cs->state, &scopeBinding->type, declaredType);
            scopeBinding->typeId = scopeBinding->declaredTypeId;
            scopeBinding->declaredTypeId = ZR_SEMANTIC_ID_INVALID;
        }
    }
    ZrParser_InferredType_Free(cs->state, &newType);
}

// 从赋值表达式推断类型
TZrBool ZrParser_AssignmentType_Infer(SZrCompilerState *cs, SZrAstNode *node, SZrInferredType *result) {
    TZrBool hasLeftType = ZR_FALSE;
    SZrFileRange expectedLocation;

    if (cs == ZR_NULL || node == ZR_NULL || result == ZR_NULL || node->type != ZR_AST_ASSIGNMENT_EXPRESSION) {
        return ZR_FALSE;
    }
    SZrAssignmentExpression *assignExpr = &node->data.assignmentExpression;
    if (assignExpr->left == ZR_NULL || assignExpr->right == ZR_NULL) {
        return ZR_FALSE;
    }
    expectedLocation = assignExpr->left->location;
    // 推断右值类型
    if (!ZrParser_ExpressionType_Infer(cs, assignExpr->right, result)) {
        return ZR_FALSE;
    }
    // 检查与左值类型的兼容性
    // 1. 推断左值类型
    const SZrTypeBinding *leftBinding = ZR_NULL;
    SZrInferredType leftType;
    ZrParser_InferredType_Init(cs->state, &leftType, ZR_VALUE_TYPE_OBJECT);

    if (assignExpr->left != ZR_NULL &&
        assignExpr->left->type == ZR_AST_IDENTIFIER_LITERAL &&
        assignExpr->left->data.identifier.name != ZR_NULL &&
        cs->typeEnv != ZR_NULL) {
        const SZrTypeBinding *binding =
                ZrParser_TypeEnvironment_FindVariableBindingWithContext(
                        cs->typeEnv,
                        assignExpr->left->data.identifier.name,
                        assignExpr->left->data.identifier.syntaxContext);
        if (binding != ZR_NULL) {
            SZrInferredType normalizedType;
            EZrSemanticNumericFactKind leftNumericKind = ZR_SEMANTIC_NUMERIC_FACT_UNKNOWN;
            const SZrSemanticSymbolRecord *symbol =
                    ZrParser_Semantic_FindSymbolById(cs->semanticContext, binding->symbolId);

            if (binding->hasDeclarationRange) {
                expectedLocation = binding->declarationRange;
            }
            if (symbol != ZR_NULL && symbol->astNode != ZR_NULL &&
                symbol->astNode->type == ZR_AST_VARIABLE_DECLARATION &&
                symbol->astNode->data.variableDeclaration.typeInfo != ZR_NULL &&
                symbol->astNode->data.variableDeclaration.typeInfo->name != ZR_NULL) {
                expectedLocation = symbol->astNode->data.variableDeclaration.typeInfo->name->location;
            }

            ZrParser_InferredType_Copy(cs->state, &leftType, &binding->type);
            ZrParser_InferredType_Init(cs->state, &normalizedType, ZR_VALUE_TYPE_OBJECT);
            if (leftType.typeName != ZR_NULL &&
                leftType.elementTypes.length == 0 &&
                inferred_type_from_type_name(cs, leftType.typeName, &normalizedType) &&
                normalizedType.elementTypes.length > 0) {
                normalizedType.isNullable = leftType.isNullable;
                normalizedType.ownershipQualifier = leftType.ownershipQualifier;
                ZrParser_InferredType_Free(cs->state, &leftType);
                ZrParser_InferredType_Copy(cs->state, &leftType, &normalizedType);
            }
            ZrParser_InferredType_Free(cs->state, &normalizedType);
            if (ZR_VALUE_IS_TYPE_NUMBER(leftType.baseType) &&
                (leftType.hasRangeConstraint || ZR_VALUE_IS_TYPE_UNSIGNED_INT(leftType.baseType))) {
                leftNumericKind = ZR_SEMANTIC_NUMERIC_FACT_RANGE;
            }
            type_inference_record_expression_and_numeric_facts(cs,
                                                               assignExpr->left,
                                                               &leftType,
                                                               leftNumericKind);
            type_inference_record_identifier_write_reference_fact(cs, assignExpr->left, binding);
            leftBinding = binding;
            hasLeftType = ZR_TRUE;
        }
    }

    if (!hasLeftType) {
        hasLeftType = ZrParser_ExpressionType_Infer(cs, assignExpr->left, &leftType);
        if (!hasLeftType && cs->hasError) {
            ZrParser_InferredType_Free(cs->state, &leftType);
            return ZR_FALSE;
        }
        if (hasLeftType && !type_inference_record_member_write_reference_fact(cs, assignExpr->left)) {
            ZrParser_InferredType_Free(cs->state, &leftType);
            return ZR_FALSE;
        }
    }

    if (hasLeftType) {
        if (assignExpr->left != ZR_NULL &&
            assignExpr->left->type == ZR_AST_PRIMARY_EXPRESSION &&
            leftType.referenceAccess != ZR_REFERENCE_ACCESS_NONE) {
            leftType.referenceAccess = ZR_REFERENCE_ACCESS_NONE;
        }
        if (leftBinding != ZR_NULL) {
            type_inference_select_assignment_target_type(cs, leftBinding, result, &leftType);
        }
        const SZrTypeMemberInfo *operatorMember =
                type_inference_compound_operator(cs, assignExpr->op.op, &leftType, result);
        if (operatorMember != ZR_NULL) {
            /* The result of the operator is assigned, not its operand. */
            const SZrInferredType *parameterType = type_inference_operator_parameter(operatorMember);
            TZrBool isCompatible = (TZrBool)(
                    parameterType == ZR_NULL ||
                    ZrParser_TypeCompatibility_Check(cs, result, parameterType, assignExpr->right->location));

            ZrParser_InferredType_Free(cs->state, result);
            if (!type_inference_operator_result(cs, operatorMember, result) || !isCompatible) {
                ZrParser_InferredType_Free(cs->state, &leftType);
                return ZR_FALSE;
            }
        }
        if (!ZrParser_AssignmentCompatibility_CheckDetailed(
                    cs,
                    &leftType,
                    result,
                    assignExpr->right->location,
                    &expectedLocation)) {
            ZrParser_InferredType_Free(cs->state, &leftType);
            return ZR_FALSE;
        }
        if (type_inference_adapting_expression_fits(cs, result, &leftType) ||
            ZrParser_InferredType_GetConversionOpcode(result, &leftType) != ZR_INSTRUCTION_ENUM(ENUM_MAX)) {
            /* The value of the assignment is the converted value. */
            ZrParser_InferredType_Free(cs->state, result);
            ZrParser_InferredType_Copy(cs->state, result, &leftType);
            result->hasPackedStructElements = ZR_FALSE;
            result->referenceAccess = ZR_REFERENCE_ACCESS_NONE;
            result->hasRangeConstraint = ZR_FALSE;
            result->minValue = result->maxValue = 0;
            ZrParser_InferredType_ResetRangeSegments(result);
        }
        ZrParser_InferredType_Free(cs->state, &leftType);
    }
    return ZR_TRUE;
}

// 从primary expression推断类型（包括函数调用）
TZrBool ZrParser_PrimaryExpressionType_Infer(SZrCompilerState *cs, SZrAstNode *node, SZrInferredType *result) {
    if (cs == ZR_NULL || node == ZR_NULL || result == ZR_NULL || node->type != ZR_AST_PRIMARY_EXPRESSION) {
        return ZR_FALSE;
    }
    node = compiler_destructured_function_call(cs, node);
    SZrPrimaryExpression *primary = &node->data.primaryExpression;
    TZrBool unionVariantHandled = ZR_FALSE;
    // 如果没有members，直接推断property的类型
    if (primary->members == ZR_NULL || primary->members->count == 0) {
        if (primary->property != ZR_NULL) {
            return ZrParser_ExpressionType_Infer(cs, primary->property, result);
        }
        // 如果没有property，返回对象类型
        ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
        return ZR_TRUE;
    }

    if (!infer_union_variant_primary_expression_type(cs, node, primary, result, &unionVariantHandled)) {
        return ZR_FALSE;
    }
    if (unionVariantHandled) {
        return ZR_TRUE;
    }
    // 检查第一个member是否是函数调用：foo()
    SZrAstNode *firstMember = primary->members->nodes[0];
    if (firstMember != ZR_NULL && firstMember->type == ZR_AST_FUNCTION_CALL) {
        // 函数调用：从property中提取函数名
        if (primary->property != ZR_NULL && primary->property->type == ZR_AST_IDENTIFIER_LITERAL) {
            SZrString *funcName = primary->property->data.identifier.name;
            if (funcName != ZR_NULL) {
                SZrFunctionTypeInfo *funcTypeInfo = ZR_NULL;
                SZrFunctionCall *call = &firstMember->data.functionCall;
                SZrInferredType baseType;
                SZrResolvedCallSignature resolvedSignature;
                TZrBool hasRuntimeFunction = ZR_FALSE;
                TZrBool hasCompileTimeFunction = ZR_FALSE;
                TZrBool hasVisibleVariable =
                        cs->typeEnv != ZR_NULL &&
                        ZrParser_TypeEnvironment_FindVariableBindingWithContext(
                                cs->typeEnv,
                                funcName,
                                primary->property->data.identifier.syntaxContext) !=
                        ZR_NULL;

                ZrParser_InferredType_Init(cs->state, &baseType, ZR_VALUE_TYPE_OBJECT);
                memset(&resolvedSignature, 0, sizeof(resolvedSignature));
                ZrParser_InferredType_Init(cs->state, &resolvedSignature.returnType, ZR_VALUE_TYPE_OBJECT);
                ZrCore_Array_Construct(&resolvedSignature.parameterTypes);
                ZrCore_Array_Construct(&resolvedSignature.parameterPassingModes);

                if (compiler_call_has_spread_argument(call) &&
                    !compiler_validate_trailing_spread_call(
                            cs, call, firstMember->location)) {
                    ZrParser_InferredType_Free(cs->state, &baseType);
                    free_resolved_call_signature(cs->state, &resolvedSignature);
                    return ZR_FALSE;
                }

                if (!hasVisibleVariable &&
                    find_compiler_type_prototype_inference(cs, funcName) != ZR_NULL) {
                    ZrParser_Compiler_Error(cs,
                                            "Prototype references are not callable; use init Type(...) for values or new Type(...) for GC classes",
                                            firstMember->location);
                    ZrParser_InferredType_Free(cs->state, &baseType);
                    return ZR_FALSE;
                }

                if (cs->typeEnv != ZR_NULL) {
                    hasRuntimeFunction = ZrParser_TypeEnvironment_LookupFunctionWithContext(
                            cs->typeEnv, funcName,
                            primary->property->data.identifier.syntaxContext,
                            &funcTypeInfo);
                    funcTypeInfo = ZR_NULL;
                }

                if (hasRuntimeFunction &&
                    call->accessMode == ZR_POSTFIX_ACCESS_OPTIONAL) {
                    ZrParser_Compiler_Error(
                            cs,
                            "redundant_optional_access",
                            firstMember->location);
                    ZrParser_InferredType_Free(cs->state, &baseType);
                    free_resolved_call_signature(cs->state, &resolvedSignature);
                    return ZR_FALSE;
                }

                if (hasRuntimeFunction &&
                    resolve_best_function_overload_with_context(cs,
                                                   cs->typeEnv,
                                                   funcName,
                                                   primary->property->data.identifier.syntaxContext,
                                                   call,
                                                   node->location,
                                                   &funcTypeInfo,
                                                   &resolvedSignature)) {
                    ZrParser_InferredType_Copy(cs->state, &baseType, &resolvedSignature.returnType);
                    if (!ZrParser_FunctionCallCompatibility_Check(cs,
                                                                  cs->typeEnv,
                                                                  funcName,
                                                                  call,
                                                                  funcTypeInfo,
                                                                  &resolvedSignature,
                                                                  node->location)) {
                        ZrParser_InferredType_Free(cs->state, &baseType);
                        free_resolved_call_signature(cs->state, &resolvedSignature);
                        return ZR_FALSE;
                    }
                    type_inference_record_primary_call_reference_fact(
                            cs, node, firstMember, funcTypeInfo, &resolvedSignature);
                    if (primary->members->count > 1) {
                        TZrBool success =
                                infer_primary_member_chain_type(cs, node, &baseType, primary->members, 1, ZR_FALSE, result);
                        if (success) {
                            type_inference_record_member_access_reference_fact(cs, node);
                        }
                        ZrParser_InferredType_Free(cs->state, &baseType);
                        free_resolved_call_signature(cs->state, &resolvedSignature);
                        return success;
                    }
                    ZrParser_InferredType_Copy(cs->state, result, &baseType);
                    ZrParser_InferredType_Free(cs->state, &baseType);
                    free_resolved_call_signature(cs->state, &resolvedSignature);
                    return ZR_TRUE;
                }
                if (hasRuntimeFunction) {
                    ZrParser_InferredType_Free(cs->state, &baseType);
                    free_resolved_call_signature(cs->state, &resolvedSignature);
                    return ZR_FALSE;
                }

                if (!hasVisibleVariable && cs->compileTimeTypeEnv != ZR_NULL) {
                    hasCompileTimeFunction =
                        ZrParser_TypeEnvironment_LookupFunctionWithContext(
                                cs->compileTimeTypeEnv, funcName,
                                primary->property->data.identifier.syntaxContext,
                                &funcTypeInfo);
                    funcTypeInfo = ZR_NULL;
                }

                if (hasCompileTimeFunction &&
                    call->accessMode == ZR_POSTFIX_ACCESS_OPTIONAL) {
                    ZrParser_Compiler_Error(
                            cs,
                            "redundant_optional_access",
                            firstMember->location);
                    ZrParser_InferredType_Free(cs->state, &baseType);
                    free_resolved_call_signature(cs->state, &resolvedSignature);
                    return ZR_FALSE;
                }

                if (hasCompileTimeFunction &&
                    resolve_best_function_overload_with_context(cs,
                                                   cs->compileTimeTypeEnv,
                                                   funcName,
                                                   primary->property->data.identifier.syntaxContext,
                                                   call,
                                                   node->location,
                                                   &funcTypeInfo,
                                                   &resolvedSignature)) {
                    ZrParser_InferredType_Copy(cs->state, &baseType, &resolvedSignature.returnType);
                    if (!ZrParser_FunctionCallCompatibility_Check(cs,
                                                                  cs->compileTimeTypeEnv,
                                                                  funcName,
                                                                  call,
                                                                  funcTypeInfo,
                                                                  &resolvedSignature,
                                                                  node->location)) {
                        ZrParser_InferredType_Free(cs->state, &baseType);
                        free_resolved_call_signature(cs->state, &resolvedSignature);
                        return ZR_FALSE;
                    }
                    type_inference_record_primary_call_reference_fact(
                            cs, node, firstMember, funcTypeInfo, &resolvedSignature);
                    if (primary->members->count > 1) {
                        TZrBool success =
                                infer_primary_member_chain_type(cs, node, &baseType, primary->members, 1, ZR_FALSE, result);
                        if (success) {
                            type_inference_record_member_access_reference_fact(cs, node);
                        }
                        ZrParser_InferredType_Free(cs->state, &baseType);
                        free_resolved_call_signature(cs->state, &resolvedSignature);
                        return success;
                    }
                    ZrParser_InferredType_Copy(cs->state, result, &baseType);
                    ZrParser_InferredType_Free(cs->state, &baseType);
                    free_resolved_call_signature(cs->state, &resolvedSignature);
                    return ZR_TRUE;
                }
                if (hasCompileTimeFunction) {
                    ZrParser_InferredType_Free(cs->state, &baseType);
                    free_resolved_call_signature(cs->state, &resolvedSignature);
                    return ZR_FALSE;
                }

                if (primary->property != ZR_NULL) {
                    SZrTypePrototypeInfo *basePrototype = ZR_NULL;
                    SZrString *basePrototypeTypeName = ZR_NULL;
                    TZrBool baseIsPrototypeReference = ZR_FALSE;

                    if (ZrParser_ExpressionType_Infer(cs, primary->property, &baseType)) {
                        baseIsPrototypeReference =
                                resolve_prototype_target_inference(cs,
                                                                   primary->property,
                                                                   &basePrototype,
                                                                   &basePrototypeTypeName);
                        ZR_UNUSED_PARAMETER(basePrototype);
                        if (baseIsPrototypeReference &&
                            basePrototypeTypeName != ZR_NULL &&
                            baseType.typeName == ZR_NULL) {
                            ZrParser_InferredType_Free(cs->state, &baseType);
                            ZrParser_InferredType_InitFull(cs->state,
                                                          &baseType,
                                                          ZR_VALUE_TYPE_OBJECT,
                                                          ZR_FALSE,
                                                          basePrototypeTypeName);
                        }
                        if (infer_primary_member_chain_type(cs,
                                                            node,
                                                            &baseType,
                                                            primary->members,
                                                            0,
                                                            baseIsPrototypeReference,
                                                            result)) {
                            type_inference_record_member_access_reference_fact(cs, node);
                            ZrParser_InferredType_Free(cs->state, &baseType);
                            free_resolved_call_signature(cs->state, &resolvedSignature);
                            return ZR_TRUE;
                        }
                    }
                }

                // 函数和类型都未找到时，保持动态 object fallback。
                ZrParser_InferredType_Free(cs->state, &baseType);
                free_resolved_call_signature(cs->state, &resolvedSignature);
                ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
                return ZR_TRUE;
            }
        }
        // property不是标识符，或者函数名未找到，返回对象类型
        ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
        return ZR_TRUE;
    }
    // 不是函数调用，或者是成员访问等其他情况
    // 先推断property的类型，然后根据members推断最终类型
    // 实现完整的成员访问链类型推断（如 obj.prop）
    if (primary->property != ZR_NULL) {
        SZrInferredType baseType;
        SZrTypePrototypeInfo *basePrototype = ZR_NULL;
        SZrString *basePrototypeTypeName = ZR_NULL;
        TZrBool baseIsPrototypeReference = ZR_FALSE;
        ZrParser_InferredType_Init(cs->state, &baseType, ZR_VALUE_TYPE_OBJECT);
        if (ZrParser_ExpressionType_Infer(cs, primary->property, &baseType)) {
            baseIsPrototypeReference =
                    resolve_prototype_target_inference(cs, primary->property, &basePrototype, &basePrototypeTypeName);
            ZR_UNUSED_PARAMETER(basePrototype);
            if (baseIsPrototypeReference &&
                basePrototypeTypeName != ZR_NULL &&
                baseType.typeName == ZR_NULL) {
                ZrParser_InferredType_Free(cs->state, &baseType);
                ZrParser_InferredType_InitFull(cs->state,
                                              &baseType,
                                              ZR_VALUE_TYPE_OBJECT,
                                              ZR_FALSE,
                                              basePrototypeTypeName);
            }
            // 如果有members，需要根据members推断最终类型
            if (primary->members != ZR_NULL && primary->members->count > 0) {
                TZrBool success = infer_primary_member_chain_type(cs,
                                                                  node,
                                                                  &baseType,
                                                                  primary->members,
                                                                  0,
                                                                  baseIsPrototypeReference,
                                                                  result);
                if (success) {
                    type_inference_record_member_access_reference_fact(cs, node);
                }
                ZrParser_InferredType_Free(cs->state, &baseType);
                return success;
            } else {
                // 没有members，直接返回property的类型
                ZrParser_InferredType_Copy(cs->state, result, &baseType);
                ZrParser_InferredType_Free(cs->state, &baseType);
                return ZR_TRUE;
            }
        }
        ZrParser_InferredType_Free(cs->state, &baseType);
        type_inference_record_member_access_reference_fact(cs, node);
    }
    // 默认返回对象类型
    ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
    return ZR_TRUE;
}

// 从AST节点推断类型（主入口函数）
static TZrBool type_inference_expression_infer(SZrCompilerState *cs,
                                                 SZrAstNode *node,
                                                 SZrInferredType *result,
                                                 TZrBool recordMissingKeyRead) {
    EZrSemanticNumericFactKind numericFactKind = ZR_SEMANTIC_NUMERIC_FACT_UNKNOWN;
    TZrBool success = ZR_FALSE;

    if (cs == ZR_NULL || node == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    SZrExpressionTypeCacheEntry *cached = type_inference_cache_entry(cs, node);
    if (!recordMissingKeyRead && cached != ZR_NULL && cached->hasType) {
        ZrParser_InferredType_Copy(cs->state, result, &cached->type);
        return ZR_TRUE;
    }

    if (!cs->externBindingsPredeclared &&
        cs->scriptAst != ZR_NULL &&
        cs->scriptAst->type == ZR_AST_SCRIPT &&
        cs->scriptAst->data.script.statements != ZR_NULL) {
        ZrParser_Compiler_PredeclareExternBindings(cs, cs->scriptAst->data.script.statements);
        if (cs->hasError) {
            return ZR_FALSE;
        }
    }
    switch (node->type) {
        // 字面量
        case ZR_AST_BOOLEAN_LITERAL:
        case ZR_AST_INTEGER_LITERAL:
        case ZR_AST_FLOAT_LITERAL:
        case ZR_AST_STRING_LITERAL:
        case ZR_AST_TEMPLATE_STRING_LITERAL:
        case ZR_AST_CHAR_LITERAL:
        case ZR_AST_NULL_LITERAL:
            if (!ZrParser_LiteralType_Infer(cs, node, result)) {
                return ZR_FALSE;
            }
            numericFactKind = ZR_SEMANTIC_NUMERIC_FACT_LITERAL;
            success = ZR_TRUE;
            break;
        case ZR_AST_IDENTIFIER_LITERAL:
            success = infer_identifier_type(cs, node, result, recordMissingKeyRead);
            if (success &&
                ZR_VALUE_IS_TYPE_NUMBER(result->baseType) &&
                (result->hasRangeConstraint || ZR_VALUE_IS_TYPE_UNSIGNED_INT(result->baseType))) {
                numericFactKind = ZR_SEMANTIC_NUMERIC_FACT_RANGE;
            }
            break;
        // 表达式
        case ZR_AST_BINARY_EXPRESSION:
            if (!ZrParser_BinaryExpressionType_Infer(cs, node, result)) {
                return ZR_FALSE;
            }
            numericFactKind = ZR_SEMANTIC_NUMERIC_FACT_PROMOTION;
            success = ZR_TRUE;
            break;

        case ZR_AST_LOGICAL_EXPRESSION:
            success = type_inference_logical_expression(cs, node, result);
            break;
        case ZR_AST_UNARY_EXPRESSION:
            success = ZrParser_UnaryExpressionType_Infer(cs, node, result);
            if (success &&
                ZR_VALUE_IS_TYPE_NUMBER(result->baseType)) {
                numericFactKind =
                    (result->hasRangeConstraint || ZR_VALUE_IS_TYPE_UNSIGNED_INT(result->baseType))
                        ? ZR_SEMANTIC_NUMERIC_FACT_RANGE
                        : ZR_SEMANTIC_NUMERIC_FACT_PROMOTION;
            }
            break;
        case ZR_AST_AWAIT_EXPRESSION:
            success = infer_await_expression_type(cs, node, result);
            break;
        case ZR_AST_CONDITIONAL_EXPRESSION:
            success = ZrParser_ConditionalType_Infer(cs, node, result);
            if (success &&
                ZR_VALUE_IS_TYPE_NUMBER(result->baseType) &&
                (result->hasRangeConstraint || ZR_VALUE_IS_TYPE_UNSIGNED_INT(result->baseType))) {
                numericFactKind = ZR_SEMANTIC_NUMERIC_FACT_RANGE;
            }
            break;
        case ZR_AST_ASSIGNMENT_EXPRESSION:
            success = ZrParser_AssignmentType_Infer(cs, node, result);
            break;

        case ZR_AST_TYPE_CAST_EXPRESSION:
            success = type_inference_cast_expression(cs, node, result);
            if (success) {
                numericFactKind = ZR_SEMANTIC_NUMERIC_FACT_CONVERSION;
            }
            break;
        case ZR_AST_FUNCTION_CALL:
            success = ZrParser_FunctionCallType_Infer(cs, node, result);
            break;

        case ZR_AST_IMPORT_EXPRESSION:
            success = infer_import_expression_type(cs, node, result);
            break;

        case ZR_AST_TYPE_QUERY_EXPRESSION:
            success = infer_type_query_expression_type(cs, node, result);
            break;

        case ZR_AST_TYPE_LITERAL_EXPRESSION:
            success = infer_type_literal_expression_type(cs, node, result);
            break;
        case ZR_AST_LAMBDA_EXPRESSION:
            success = ZrParser_LambdaType_Infer(cs, node, result);
            break;
        case ZR_AST_ARRAY_LITERAL:
            success = ZrParser_ArrayLiteralType_Infer(cs, node, result);
            break;
        case ZR_AST_OBJECT_LITERAL:
            success = ZrParser_ObjectLiteralType_Infer(cs, node, result);
            break;

        case ZR_AST_PROTOTYPE_REFERENCE_EXPRESSION:
            success = infer_prototype_reference_type(cs, node, result);
            break;

        case ZR_AST_CONSTRUCT_EXPRESSION:
            success = infer_construct_expression_type(cs, node, result);
            break;
        case ZR_AST_OWNERSHIP_INTRINSIC_EXPRESSION:
            success = infer_ownership_intrinsic_expression_type(cs, node, result);
            break;
        case ZR_AST_STRUCT_INIT_EXPRESSION:
            success = infer_struct_init_expression_type(cs, node, result);
            break;
        // TODO: 处理其他表达式类型
        case ZR_AST_PRIMARY_EXPRESSION:
            success = ZrParser_PrimaryExpressionType_Infer(cs, node, result);
            break;
        case ZR_AST_MEMBER_EXPRESSION:
            // 实现member expression的类型推断
            // member expression的类型推断需要知道对象类型和成员名称
            // TODO: 这里简化处理，返回对象类型
            // 完整的实现需要从对象类型查找成员定义
            // TODO: 注意：member expression的类型推断需要知道对象类型，暂时返回对象类型
            ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
            success = ZR_TRUE;
            break;

        case ZR_AST_WHILE_LOOP:
        case ZR_AST_FOR_LOOP:
        case ZR_AST_FOREACH_LOOP:
        case ZR_AST_IF_EXPRESSION:
        case ZR_AST_SWITCH_EXPRESSION:
            success = type_inference_control_flow_expression(cs, node, result);
            break;
        default:
            return ZR_FALSE;
    }

    if (success) {
        type_inference_record_expression_and_numeric_facts(cs, node, result, numericFactKind);
        type_inference_record_construct_call_facts(cs, node, result);
        cached = type_inference_cache_entry(cs, node);
        if (cached != ZR_NULL && !cached->hasType) {
            ZrParser_InferredType_Copy(cs->state, &cached->type, result);
            cached->hasType = ZR_TRUE;
        }
    }
    return success;
}

TZrBool ZrParser_ExpressionType_Infer(SZrCompilerState *cs, SZrAstNode *node, SZrInferredType *result) {
    SZrExpressionTypeCache cache = {0};
    TZrBool success;
    if (cs == ZR_NULL || node == ZR_NULL || result == ZR_NULL) return ZR_FALSE;
    /* Return and binding inference can run before expression compilation. */
    type_inference_cache_begin(cs, node, &cache);
    success = type_inference_expression_infer(cs, node, result, ZR_FALSE);
    type_inference_cache_end(cs, &cache);
    return success;
}

TZrBool type_inference_computed_key_infer(SZrCompilerState *cs,
                                         SZrAstNode *node,
                                         SZrInferredType *result) {
    if (node != ZR_NULL && node->type == ZR_AST_IDENTIFIER_LITERAL) {
        return type_inference_expression_infer(cs, node, result, ZR_TRUE);
    }
    return ZrParser_ExpressionType_Infer(cs, node, result);
}

static TZrBool ast_type_should_preserve_primitive_alias(const TZrNativeString nameStr,
                                                        TZrSize nameLen);

static const TZrChar *ast_type_builtin_canonical_name(
        SZrCompilerState *cs,
        const TZrChar *typeNameText) {
    if (typeNameText == ZR_NULL) {
        return ZR_NULL;
    }

    if (strcmp(typeNameText, "Iterable") == 0) {
        return "zr.iteration.Iterable";
    }
    if (strcmp(typeNameText, "Enumerator") == 0) {
        return "zr.iteration.Enumerator";
    }
    if (strcmp(typeNameText, "Iterator") == 0) {
        return "zr.iteration.Iterator";
    }
    if (strcmp(typeNameText, "ArrayLike") == 0) {
        return "zr.builtin.IArrayLike";
    }
    if (strcmp(typeNameText, "Equatable") == 0) {
        return "zr.builtin.IEquatable";
    }
    if (strcmp(typeNameText, "Hashable") == 0) {
        return "zr.builtin.IHashable";
    }
    if (strcmp(typeNameText, "Comparable") == 0) {
        return "zr.builtin.IComparable";
    }
    if (strcmp(typeNameText, "TypeInfo") == 0) {
        const ZrLibCanonicalTypeRoleDescriptor *typeInfoRole =
                ZrParser_ReflectionCompileSurface_FindByRole(
                        cs != ZR_NULL && cs->state != ZR_NULL
                                ? cs->state->global
                                : ZR_NULL,
                        ZR_CANONICAL_TYPE_ROLE_BUILTIN_METADATA_ROOT);
        return typeInfoRole != ZR_NULL ? typeInfoRole->canonicalName : ZR_NULL;
    }
    if (strcmp(typeNameText, "IArrayLike") == 0 ||
        strcmp(typeNameText, "IEquatable") == 0 ||
        strcmp(typeNameText, "IHashable") == 0 ||
        strcmp(typeNameText, "IComparable") == 0 ||
        strcmp(typeNameText, "IComparer") == 0 ||
        strcmp(typeNameText, "Object") == 0 ||
        strcmp(typeNameText, "Module") == 0 ||
        strcmp(typeNameText, "Integer") == 0 ||
        strcmp(typeNameText, "Float") == 0 ||
        strcmp(typeNameText, "Double") == 0 ||
        strcmp(typeNameText, "String") == 0 ||
        strcmp(typeNameText, "Bool") == 0 ||
        strcmp(typeNameText, "Byte") == 0 ||
        strcmp(typeNameText, "Char") == 0 ||
        strcmp(typeNameText, "UInt64") == 0) {
        static TZrChar buffer[64];
        snprintf(buffer, sizeof(buffer), "zr.builtin.%s", typeNameText);
        return buffer;
    }

    return ZR_NULL;
}

static TZrBool ast_type_is_reserved_decorator_pseudo_type_name(const TZrNativeString nameStr,
                                                               TZrSize nameLen) {
    if (nameStr == ZR_NULL) {
        return ZR_FALSE;
    }

    return (nameLen == 5 && strncmp(nameStr, "Class", 5) == 0) ||
           (nameLen == 6 && strncmp(nameStr, "Struct", 6) == 0) ||
           (nameLen == 8 && strncmp(nameStr, "Function", 8) == 0) ||
           (nameLen == 5 && strncmp(nameStr, "Field", 5) == 0) ||
           (nameLen == 6 && strncmp(nameStr, "Method", 6) == 0) ||
           (nameLen == 8 && strncmp(nameStr, "Property", 8) == 0) ||
           (nameLen == 9 && strncmp(nameStr, "Parameter", 9) == 0) ||
           (nameLen == 6 && strncmp(nameStr, "Object", 6) == 0);
}

static TZrBool ast_type_report_missing_explicit_binding(SZrCompilerState *cs,
                                                        SZrString *typeName,
                                                        SZrFileRange location) {
    TZrNativeString typeNameText = ZR_NULL;
    TZrChar errorBuffer[ZR_PARSER_ERROR_BUFFER_LENGTH];
    const TZrChar *canonicalBuiltinName;

    if (cs == ZR_NULL || typeName == ZR_NULL) {
        return ZR_FALSE;
    }

    if (typeName->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
        typeNameText = ZrCore_String_GetNativeStringShort(typeName);
    } else {
        typeNameText = ZrCore_String_GetNativeString(typeName);
    }

    canonicalBuiltinName = ast_type_builtin_canonical_name(cs, typeNameText);
    if (typeNameText != ZR_NULL && canonicalBuiltinName != ZR_NULL) {
        snprintf(errorBuffer,
                 sizeof(errorBuffer),
                 "Type name '%s' is not implicitly visible; use '%s' via explicit import or module qualifier",
                 typeNameText,
                 canonicalBuiltinName);
    } else if (typeNameText != ZR_NULL) {
        snprintf(errorBuffer,
                 sizeof(errorBuffer),
                 "Unqualified type name '%s' requires an explicit module qualifier or destructuring import",
                 typeNameText);
    } else {
        snprintf(errorBuffer,
                 sizeof(errorBuffer),
                 "Unqualified type name requires an explicit module qualifier or destructuring import");
    }

    ZrParser_Compiler_Error(cs, errorBuffer, location);
    return ZR_FALSE;
}

static TZrBool inferred_type_contains_open_const_parameter(
        const SZrInferredType *type,
        TZrSize depth) {
    TZrSize index;

    if (type == ZR_NULL || depth > 256U) {
        return ZR_FALSE;
    }
    if (type->genericArgumentKind == ZR_INFERRED_GENERIC_ARGUMENT_CONST_PARAMETER) {
        return ZR_TRUE;
    }
    for (index = 0; index < type->elementTypes.length; index++) {
        const SZrInferredType *element =
                (const SZrInferredType *)ZrCore_Array_Get(
                        (SZrArray *)&type->elementTypes,
                        index);
        if (inferred_type_contains_open_const_parameter(element, depth + 1U)) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

/* Signature annotations retain their own generic identity even when converted
 * at a call site. Ordinary body annotations pass no preferred declaration. */
static TZrBool ast_type_identifier_is_preferred_generic(
        const SZrIdentifier *identifier,
        const SZrGenericDeclaration *preferredGeneric) {
    SZrSyntaxContext context;

    if (identifier == ZR_NULL || identifier->name == ZR_NULL ||
        !ZrParser_SyntaxContext_IsValid(identifier->syntaxContext) ||
        preferredGeneric == ZR_NULL || preferredGeneric->params == ZR_NULL) {
        return ZR_FALSE;
    }
    context = ZrParser_SyntaxContext_Normalize(identifier->syntaxContext, ZR_SYNTAX_NAMESPACE_LOCAL);
    for (TZrSize index = 0u; index < preferredGeneric->params->count; ++index) {
        const SZrAstNode *node = preferredGeneric->params->nodes[index];
        const SZrParameter *parameter;
        if (node == ZR_NULL || node->type != ZR_AST_PARAMETER) {
            continue;
        }
        parameter = &node->data.parameter;
        if (parameter->genericKind == ZR_GENERIC_PARAMETER_TYPE &&
            parameter->name != ZR_NULL && parameter->name->name != ZR_NULL &&
            ZrParser_SyntaxContext_IsValid(parameter->name->syntaxContext) &&
            ZrCore_String_Equal(parameter->name->name, identifier->name) &&
            ZrParser_SyntaxContext_Equal(context, ZrParser_SyntaxContext_Normalize(
                    parameter->name->syntaxContext, ZR_SYNTAX_NAMESPACE_LOCAL))) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

static TZrBool ast_type_resolve_unqualified_inferred_type(SZrCompilerState *cs,
                                                           const SZrType *astType,
                                                           const SZrGenericDeclaration *preferredGeneric,
                                                           SZrInferredType *result) {
    if (cs == ZR_NULL || astType == ZR_NULL || result == ZR_NULL || astType->name == ZR_NULL) {
        return ZR_FALSE;
    }

    if (astType->name->type == ZR_AST_FUNCTION_TYPE) {
        SZrArray paramTypes;
        SZrArray parameterPassingModes;
        SZrInferredType returnType;
        SZrString *callableName;

        if (!type_inference_infer_function_type_signature(cs,
                                                &astType->name->data.functionType,
                                                &paramTypes,
                                                &parameterPassingModes,
                                                &returnType)) {
            return ZR_FALSE;
        }

        callableName = type_inference_build_callable_type_name_from_signature(cs->state,
                                                               &returnType,
                                                               &paramTypes,
                                                               &parameterPassingModes);
        ZrParser_InferredType_InitFull(cs->state, result, ZR_VALUE_TYPE_CLOSURE, ZR_FALSE, callableName);
        result->ownershipQualifier = astType->ownershipQualifier;
        result->referenceAccess = astType->referenceAccess;

        free_inferred_type_array(cs->state, &paramTypes);
        if (parameterPassingModes.isValid) {
            ZrCore_Array_Free(cs->state, &parameterPassingModes);
        }
        ZrParser_InferredType_Free(cs->state, &returnType);
        return ZR_TRUE;
    }

    if (astType->name->type == ZR_AST_IDENTIFIER_LITERAL) {
        SZrString *typeName = astType->name->data.identifier.name;
        EZrValueType baseType = ZR_VALUE_TYPE_OBJECT;
        TZrNativeString nameStr = ZR_NULL;
        TZrSize nameLen = 0;
        TZrBool isPrimitiveAlias = ZR_FALSE;

        if (typeName == ZR_NULL) {
            ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
            return ZR_TRUE;
        }

        if (!ast_type_identifier_is_preferred_generic(
                    &astType->name->data.identifier, preferredGeneric) &&
            type_inference_resolve_type_value_alias(cs, typeName,
                    astType->name->data.identifier.syntaxContext, result)) {
            type_inference_publish_type_value_display_alias(
                    cs, result, astType);
            result->ownershipQualifier = astType->ownershipQualifier;
            return ZR_TRUE;
        }

        if (typeName->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
            nameStr = ZrCore_String_GetNativeStringShort(typeName);
            nameLen = typeName->shortStringLength;
        } else {
            nameStr = ZrCore_String_GetNativeString(typeName);
            nameLen = typeName->longStringLength;
        }

        isPrimitiveAlias = inferred_type_try_map_primitive_name(nameStr, nameLen, &baseType);
        if (isPrimitiveAlias) {
            if (ast_type_should_preserve_primitive_alias(nameStr, nameLen)) {
                ZrParser_InferredType_InitFull(cs->state, result, baseType, ZR_FALSE, typeName);
            } else {
                ZrParser_InferredType_Init(cs->state, result, baseType);
            }
            type_inference_apply_primitive_numeric_range(result);
        } else {
            TZrBool allowReservedDecoratorPseudoType =
                    astType->isDecoratorPseudoType &&
                    ast_type_is_reserved_decorator_pseudo_type_name(nameStr, nameLen);
            TZrBool allowImplicitBuiltinType = astType->isImplicitBuiltinType;

            if (!allowReservedDecoratorPseudoType &&
                !allowImplicitBuiltinType &&
                !type_name_is_explicitly_available_with_context_inference(
                        cs, typeName, astType->name->data.identifier.syntaxContext)) {
                return ast_type_report_missing_explicit_binding(cs, typeName, astType->name->location);
            }
            ZrParser_InferredType_InitFull(cs->state, result, ZR_VALUE_TYPE_OBJECT, ZR_FALSE, typeName);
            if (!type_inference_bind_nominal_identity(cs, typeName,
                        astType->name->data.identifier.syntaxContext, result)) {
                return ZR_FALSE;
            }
        }

        if (isPrimitiveAlias) {
            type_inference_publish_primitive_type_display_alias(
                    cs, result, astType);
        }
        result->ownershipQualifier = astType->ownershipQualifier;
        if (!isPrimitiveAlias && cs->semanticContext != ZR_NULL) {
            if (result->nominalDefinitionToken == 0U) {
                ZrParser_Semantic_RegisterNamedType(cs->semanticContext,
                                                typeName,
                                                ZR_SEMANTIC_TYPE_KIND_UNKNOWN,
                                                astType->name);
            }
            ZrParser_Semantic_RegisterInferredType(cs->semanticContext,
                                                   result,
                                                   ZR_SEMANTIC_TYPE_KIND_REFERENCE,
                                                   result->typeName,
                                                   astType->name);
        }

        return ZR_TRUE;
    }

    if (astType->name->type == ZR_AST_GENERIC_TYPE) {
        SZrGenericType *genericType = &astType->name->data.genericType;
        SZrString *canonicalName;
        SZrString *genericName;
        TZrTypeId registeredTypeId;
        EZrOwnershipQualifier ownershipGenericQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
        const SZrType *ownershipGenericInnerType = ZR_NULL;
        EZrGcBridgeKind gcBridgeKind = ZR_GC_BRIDGE_NONE;
        const SZrType *gcBridgeInnerType = ZR_NULL;

        if (genericType->name == ZR_NULL || genericType->name->name == ZR_NULL) {
            ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
            return ZR_TRUE;
        }

        if (ZrParser_AstType_TryUnwrapOwnershipGeneric(astType,
                                                       &ownershipGenericQualifier,
                                                       &ownershipGenericInnerType)) {
            SZrSemanticContext *savedSemanticContext = cs->semanticContext;
            cs->semanticContext = ZR_NULL;
            if (!type_inference_convert_ast_type(cs, ownershipGenericInnerType, preferredGeneric, result)) {
                cs->semanticContext = savedSemanticContext;
                return ZR_FALSE;
            }
            cs->semanticContext = savedSemanticContext;

            type_inference_publish_primitive_type_display_alias(
                    cs, result, ownershipGenericInnerType);
            type_inference_publish_type_value_display_alias(
                    cs, result, ownershipGenericInnerType);
            result->ownershipQualifier = ownershipGenericQualifier;
            if (cs->semanticContext != ZR_NULL && result->typeName != ZR_NULL) {
                registeredTypeId = ZrParser_Semantic_RegisterInferredType(
                        cs->semanticContext,
                        result,
                        ZR_SEMANTIC_TYPE_KIND_REFERENCE,
                        result->typeName,
                        astType->name);
            }
            return ZR_TRUE;
        }

        if (ZrParser_AstType_TryUnwrapGcBridgeGeneric(astType,
                                                      &gcBridgeKind,
                                                      &gcBridgeInnerType)) {
            SZrSemanticContext *savedSemanticContext = cs->semanticContext;
            SZrTypePrototypeInfo *targetPrototype;
            TZrBool isResourceTarget;

            cs->semanticContext = ZR_NULL;
            if (!type_inference_convert_ast_type(cs, gcBridgeInnerType, preferredGeneric, result)) {
                cs->semanticContext = savedSemanticContext;
                return ZR_FALSE;
            }
            cs->semanticContext = savedSemanticContext;
            targetPrototype = result->typeName != ZR_NULL
                                      ? find_compiler_type_prototype_inference(
                                                cs, result->typeName)
                                      : ZR_NULL;
            isResourceTarget = targetPrototype != ZR_NULL &&
                               (targetPrototype->modifierFlags &
                                ZR_DECLARATION_MODIFIER_RESOURCE) != 0u;
            if (targetPrototype == ZR_NULL ||
                targetPrototype->type != ZR_OBJECT_PROTOTYPE_TYPE_CLASS ||
                (gcBridgeKind == ZR_GC_BRIDGE_HANDLE && isResourceTarget) ||
                (gcBridgeKind == ZR_GC_BRIDGE_BOX && !isResourceTarget)) {
                ZrParser_Compiler_Error(
                        cs,
                        gcBridgeKind == ZR_GC_BRIDGE_HANDLE
                                ? "Gc<T> requires a non-resource GC class target"
                                : "GcBox<T> requires a resource class target",
                        astType->name->location);
                ZrParser_InferredType_Free(cs->state, result);
                return ZR_FALSE;
            }
            type_inference_publish_type_value_display_alias(
                    cs, result, gcBridgeInnerType);
            result->gcBridgeKind = gcBridgeKind;
            if (cs->semanticContext != ZR_NULL && result->typeName != ZR_NULL) {
                ZrParser_Semantic_RegisterInferredType(
                        cs->semanticContext,
                        result,
                        ZR_SEMANTIC_TYPE_KIND_REFERENCE,
                        result->typeName,
                        astType->name);
            }
            return ZR_TRUE;
        }

        genericName = compiler_imported_generic_name(cs, genericType->name->name, genericType->name->syntaxContext);
        if (!astType->isImplicitBuiltinType &&
            genericName == genericType->name->name &&
            !type_name_is_explicitly_available_with_context_inference(
                    cs, genericType->name->name, genericType->name->syntaxContext)) {
            return ast_type_report_missing_explicit_binding(cs,
                                                            genericType->name->name,
                                                            astType->name->location);
        }

        ZrParser_InferredType_InitFull(cs->state,
                                       result,
                                       ZR_VALUE_TYPE_OBJECT,
                                       ZR_FALSE,
                                       genericName);
        if (!type_inference_bind_nominal_identity(cs, genericName,
                    genericType->name->syntaxContext, result)) {
            return ZR_FALSE;
        }

        if (genericType->params != ZR_NULL && genericType->params->count > 0) {
            ZrCore_Array_Init(cs->state,
                              &result->elementTypes,
                              sizeof(SZrInferredType),
                              genericType->params->count);
            for (TZrSize i = 0; i < genericType->params->count; i++) {
                SZrAstNode *paramNode = genericType->params->nodes[i];
                SZrInferredType paramType;
                SZrString *argumentName;

                ZrParser_InferredType_Init(cs->state, &paramType, ZR_VALUE_TYPE_OBJECT);
                if (paramNode != ZR_NULL && paramNode->type == ZR_AST_TYPE) {
                    SZrType *argumentType = &paramNode->data.type;
                    SZrString *constParameterName =
                            argumentType->name != ZR_NULL &&
                                    argumentType->name->type == ZR_AST_IDENTIFIER_LITERAL
                                    ? argumentType->name->data.identifier.name
                                    : ZR_NULL;

                    if (constParameterName != ZR_NULL &&
                        type_inference_is_const_generic_parameter_reference(cs, constParameterName)) {
                        ZrParser_InferredType_Free(cs->state, &paramType);
                        ZrParser_InferredType_InitConstParameterGenericArgument(
                                cs->state,
                                &paramType,
                                constParameterName);
                    } else if (!type_inference_convert_ast_type(cs, argumentType, preferredGeneric, &paramType)) {
                        ZrParser_InferredType_Free(cs->state, &paramType);
                        ZrParser_InferredType_Free(cs->state, result);
                        return ZR_FALSE;
                    }
                    if (paramType.genericArgumentKind == ZR_INFERRED_GENERIC_ARGUMENT_TYPE &&
                        argumentType->nullableAnnotation) {
                        paramType.isNullable = ZR_TRUE;
                    }
                } else {
                    TZrInt64 constIntValue;

                    if (!ZrParser_TypeInference_EvaluateConstIntArgument(
                                cs,
                                paramNode,
                                &constIntValue)) {
                        ZrParser_InferredType_Free(cs->state, &paramType);
                        ZrParser_InferredType_Free(cs->state, result);
                        ZrParser_Compiler_Error(cs,
                                                "Generic const argument must evaluate to a signed 64-bit integer",
                                                astType->name->location);
                        return ZR_FALSE;
                    }
                    argumentName = extract_generic_argument_name_string(cs, paramNode);
                    if (argumentName == ZR_NULL) {
                        ZrParser_InferredType_Free(cs->state, &paramType);
                        ZrParser_InferredType_Free(cs->state, result);
                        ZrParser_Compiler_Error(cs,
                                                "Generic type parameter must be a type annotation or const expression",
                                                astType->name->location);
                        return ZR_FALSE;
                    }
                    ZrParser_InferredType_Free(cs->state, &paramType);
                    ZrParser_InferredType_InitConstIntGenericArgument(
                            cs->state,
                            &paramType,
                            constIntValue,
                            argumentName);
                }

                ZrCore_Array_Push(cs->state, &result->elementTypes, &paramType);
            }
        }

        canonicalName = build_generic_instance_name(cs->state,
                                                    genericName,
                                                    &result->elementTypes);
        if (canonicalName != ZR_NULL) {
            result->typeName = canonicalName;
        }

        result->ownershipQualifier = astType->ownershipQualifier;
        if (!ensure_generic_instance_type_prototype_from_inferred(cs, result) && cs->hasError) {
            ZrParser_InferredType_Free(cs->state, result);
            return ZR_FALSE;
        }
        {
            SZrTypePrototypeInfo *prototype = type_inference_find_nominal_prototype(cs, result);
            if (prototype != ZR_NULL) {
                result->protocolMask |= prototype->protocolMask;
            }
        }
        if (cs->semanticContext != ZR_NULL &&
            !inferred_type_contains_open_const_parameter(result, 0U)) {
            registeredTypeId = result->nominalDefinitionToken != 0U
                    ? ZrParser_CanonicalType_FromInferred(cs->semanticContext, result)
                    : ZrParser_Semantic_RegisterNamedType(
                    cs->semanticContext,
                    genericName,
                    ZR_SEMANTIC_TYPE_KIND_UNKNOWN,
                    astType->name);
            if (registeredTypeId != ZR_SEMANTIC_ID_INVALID) {
                registeredTypeId = ZrParser_Semantic_RegisterInferredType(
                        cs->semanticContext,
                        result,
                        ZR_SEMANTIC_TYPE_KIND_GENERIC_INSTANCE,
                        result->typeName,
                        astType->name);
            }
            if (registeredTypeId == ZR_SEMANTIC_ID_INVALID) {
                ZrParser_InferredType_Free(cs->state, result);
                ZrParser_Compiler_Error(
                        cs,
                        "Generic type arguments do not match the registered definition",
                        astType->name->location);
                return ZR_FALSE;
            }
        }
        type_inference_publish_generic_type_display_alias(
                cs, result, astType);
        return ZR_TRUE;
    }

    if (astType->name->type == ZR_AST_TUPLE_TYPE) {
        return ZrParser_TypeInference_ConvertTupleType(cs, astType, result);
    }

    ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
    return ZR_TRUE;
}

static TZrBool ast_type_should_preserve_primitive_alias(const TZrNativeString nameStr,
                                                        TZrSize nameLen) {
    if (nameStr == ZR_NULL) {
        return ZR_FALSE;
    }

    return (nameLen == 2 &&
            (memcmp(nameStr, "i8", 2) == 0 || memcmp(nameStr, "u8", 2) == 0)) ||
           (nameLen == 3 &&
            (memcmp(nameStr, "i16", 3) == 0 || memcmp(nameStr, "u16", 3) == 0 ||
             memcmp(nameStr, "i32", 3) == 0 || memcmp(nameStr, "u32", 3) == 0 ||
             memcmp(nameStr, "i64", 3) == 0 || memcmp(nameStr, "u64", 3) == 0 ||
             memcmp(nameStr, "f32", 3) == 0 || memcmp(nameStr, "f64", 3) == 0));
}

static TZrBool ast_type_resolve_segment_type_names(SZrCompilerState *cs,
                                                   const SZrType *segmentType,
                                                   SZrString **outLookupName,
                                                   SZrString **outResolvedTypeName) {
    if (outLookupName != ZR_NULL) {
        *outLookupName = ZR_NULL;
    }
    if (outResolvedTypeName != ZR_NULL) {
        *outResolvedTypeName = ZR_NULL;
    }
    if (cs == ZR_NULL || segmentType == ZR_NULL || segmentType->name == ZR_NULL ||
        outLookupName == ZR_NULL || outResolvedTypeName == ZR_NULL) {
        return ZR_FALSE;
    }

    if (segmentType->name->type == ZR_AST_IDENTIFIER_LITERAL) {
        *outLookupName = segmentType->name->data.identifier.name;
        *outResolvedTypeName = segmentType->name->data.identifier.name;
        return *outLookupName != ZR_NULL;
    }

    if (segmentType->name->type == ZR_AST_GENERIC_TYPE) {
        if (segmentType->name->data.genericType.name == ZR_NULL) {
            return ZR_FALSE;
        }

        *outLookupName = segmentType->name->data.genericType.name->name;
        if (*outLookupName == ZR_NULL) {
            return ZR_FALSE;
        }

        *outResolvedTypeName = extract_type_name_string(cs, (SZrType *)segmentType);
        return *outResolvedTypeName != ZR_NULL;
    }

    return ZR_FALSE;
}

static SZrString *ast_type_build_qualified_module_member_type_name(SZrCompilerState *cs,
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

static SZrString *ast_type_build_canonical_module_member_type_name(SZrCompilerState *cs,
                                                                   SZrString *canonicalMemberTypeName,
                                                                   SZrString *requestedMemberTypeName) {
    const TZrChar *canonicalText;
    const TZrChar *requestedText;
    const TZrChar *requestedGenericStart;
    const TZrChar *canonicalGenericStart;
    TZrSize canonicalBaseLength;
    TZrChar buffer[ZR_PARSER_TYPE_NAME_BUFFER_LENGTH];
    TZrInt32 written;

    if (cs == ZR_NULL || canonicalMemberTypeName == ZR_NULL) {
        return ZR_NULL;
    }

    canonicalText = ZrCore_String_GetNativeString(canonicalMemberTypeName);
    if (canonicalText == ZR_NULL) {
        return ZR_NULL;
    }

    requestedText = requestedMemberTypeName != ZR_NULL ? ZrCore_String_GetNativeString(requestedMemberTypeName) : ZR_NULL;
    requestedGenericStart = requestedText != ZR_NULL ? strchr(requestedText, '<') : ZR_NULL;
    if (requestedGenericStart == ZR_NULL) {
        return canonicalMemberTypeName;
    }

    canonicalGenericStart = strchr(canonicalText, '<');
    canonicalBaseLength = canonicalGenericStart != ZR_NULL ? (TZrSize)(canonicalGenericStart - canonicalText)
                                                           : strlen(canonicalText);
    written = snprintf(buffer,
                       sizeof(buffer),
                       "%.*s%s",
                       (int)canonicalBaseLength,
                       canonicalText,
                       requestedGenericStart);
    if (written <= 0 || (TZrSize)written >= sizeof(buffer)) {
        return ZR_NULL;
    }

    return ZrCore_String_Create(cs->state, buffer, (TZrSize)written);
}

static TZrBool ast_type_try_resolve_qualified_inferred_type(SZrCompilerState *cs,
                                                            const SZrType *astType,
                                                            const SZrGenericDeclaration *preferredGeneric,
                                                            SZrInferredType *result) {
    const SZrType *segmentType;
    SZrInferredType currentType;
    TZrBool resolvedRootFromModuleAlias = ZR_FALSE;
    TZrBool preserveExplicitZrQualifiedTypeName = ZR_FALSE;

    if (cs == ZR_NULL || astType == ZR_NULL || astType->name == ZR_NULL || astType->subType == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    if (astType->name->type == ZR_AST_IDENTIFIER_LITERAL &&
        astType->name->data.identifier.name != ZR_NULL &&
        astType->subType->name != ZR_NULL &&
        astType->subType->name->type == ZR_AST_IDENTIFIER_LITERAL &&
        astType->subType->subType == ZR_NULL) {
        const SZrCompileToolBinding *compileToolBinding =
                ZrParser_CompileToolBinding_Resolve(
                        cs, astType->name->data.identifier.name);
        const SZrParserCompileToolTypeDescriptor *typeDescriptor =
                compileToolBinding != ZR_NULL &&
                                compileToolBinding->kind == ZR_COMPILE_TOOL_BINDING_PROVIDER
                        ? ZrParser_CompileTool_FindType(
                                  compileToolBinding->provider,
                                  ZrCore_String_GetNativeString(
                                          astType->subType->name->data.identifier.name))
                        : ZR_NULL;
        if (typeDescriptor != ZR_NULL) {
            ZrParser_InferredType_InitFull(
                    cs->state,
                    result,
                    ZR_VALUE_TYPE_OBJECT,
                    ZR_FALSE,
                    ZrCore_String_CreateFromNative(
                            cs->state,
                            (TZrNativeString)typeDescriptor->qualifiedName));
            return ZR_TRUE;
        }
    }

    ZrParser_InferredType_Init(cs->state, &currentType, ZR_VALUE_TYPE_OBJECT);
    if (astType->name->type == ZR_AST_IDENTIFIER_LITERAL &&
        astType->name->data.identifier.name != ZR_NULL &&
        zr_string_equals_cstr(astType->name->data.identifier.name, "zr")) {
        preserveExplicitZrQualifiedTypeName = ZR_TRUE;
    }

    if (astType->name->type == ZR_AST_IDENTIFIER_LITERAL &&
        cs->typeEnv != ZR_NULL &&
        ZrParser_TypeEnvironment_LookupVariableWithContext(
                                                cs->state,
                                                cs->typeEnv,
                                                astType->name->data.identifier.name,
                                                astType->name->data.identifier.syntaxContext,
                                                &currentType) &&
        currentType.typeName != ZR_NULL) {
        if (getenv("ZR_VM_TRACE_PROJECT_STARTUP") != ZR_NULL &&
            ZrCore_String_GetNativeString(currentType.typeName) != ZR_NULL &&
            strchr(ZrCore_String_GetNativeString(currentType.typeName), '<') != ZR_NULL) {
            fprintf(stderr,
                    "[zr-debug-site] type_inference.currentType=%s\n",
                    ZrCore_String_GetNativeString(currentType.typeName));
        }
        if (find_compiler_type_prototype_inference(cs, currentType.typeName) == ZR_NULL) {
            ensure_import_module_compile_info(cs, currentType.typeName);
        }
        resolvedRootFromModuleAlias = type_name_is_module_prototype_inference(cs, currentType.typeName);
    }

    if (!resolvedRootFromModuleAlias) {
        SZrString *qualifiedTypeName = extract_type_name_string(cs, (SZrType *)astType);
        if (qualifiedTypeName != ZR_NULL) {
            ensure_generic_instance_type_prototype(cs, qualifiedTypeName);
            if (find_compiler_type_prototype_inference(cs, qualifiedTypeName) != ZR_NULL) {
                ZrParser_InferredType_Free(cs->state, &currentType);
                return inferred_type_from_type_name(cs, qualifiedTypeName, result);
            }
            if (ast_type_builtin_canonical_name(
                        cs, ZrCore_String_GetNativeString(qualifiedTypeName)) != ZR_NULL) {
                ZrParser_InferredType_Free(cs->state, &currentType);
                return ast_type_report_missing_explicit_binding(cs, qualifiedTypeName, astType->name->location);
            }
        }

        ZrParser_InferredType_Free(cs->state, &currentType);
        if (!ast_type_resolve_unqualified_inferred_type(cs, astType, preferredGeneric, &currentType)) {
            return ZR_FALSE;
        }
    }

    segmentType = astType->subType;
    while (segmentType != ZR_NULL) {
        SZrString *memberLookupName = ZR_NULL;
        SZrString *memberResolvedTypeName = ZR_NULL;
        SZrTypeMemberInfo *memberInfo;
        SZrInferredType nextType;
        TZrBool resolvedFromModuleMember = ZR_FALSE;

        if (currentType.typeName == ZR_NULL ||
            !ast_type_resolve_segment_type_names(cs,
                                                 segmentType,
                                                 &memberLookupName,
                                                 &memberResolvedTypeName)) {
            ZrParser_InferredType_Free(cs->state, &currentType);
            return ZR_FALSE;
        }

        memberInfo = find_compiler_type_member_inference(cs, currentType.typeName, memberLookupName);
        if (memberInfo == ZR_NULL) {
            ZrParser_InferredType_Free(cs->state, &currentType);
            return ZR_FALSE;
        }

        ZrParser_InferredType_Init(cs->state, &nextType, ZR_VALUE_TYPE_OBJECT);
        if (type_name_is_module_prototype_inference(cs, currentType.typeName) &&
            memberResolvedTypeName != ZR_NULL) {
            SZrString *qualifiedMemberTypeName =
                    ast_type_build_qualified_module_member_type_name(cs, currentType.typeName, memberResolvedTypeName);
            SZrString *canonicalMemberTypeName =
                    ast_type_build_canonical_module_member_type_name(cs, memberInfo->fieldTypeName, memberResolvedTypeName);
            SZrString *candidateTypeName =
                    (preserveExplicitZrQualifiedTypeName && !resolvedRootFromModuleAlias &&
                     qualifiedMemberTypeName != ZR_NULL)
                            ? qualifiedMemberTypeName
                            : (canonicalMemberTypeName != ZR_NULL
                                       ? canonicalMemberTypeName
                                       : (memberInfo->fieldTypeName != ZR_NULL
                                                  ? memberInfo->fieldTypeName
                                                  : memberResolvedTypeName));

            ensure_generic_instance_type_prototype(cs, candidateTypeName);
            if (find_compiler_type_prototype_inference(cs, candidateTypeName) != ZR_NULL &&
                inferred_type_from_type_name(cs, candidateTypeName, &nextType)) {
                resolvedFromModuleMember = ZR_TRUE;
            } else if (preserveExplicitZrQualifiedTypeName &&
                       !resolvedRootFromModuleAlias &&
                       qualifiedMemberTypeName != ZR_NULL &&
                       inferred_type_from_type_name(cs, qualifiedMemberTypeName, &nextType)) {
                resolvedFromModuleMember = ZR_TRUE;
            }
        }

        if (!resolvedFromModuleMember) {
            SZrString *memberTypeName = memberInfo->fieldTypeName != ZR_NULL
                                                ? memberInfo->fieldTypeName
                                                : memberInfo->returnTypeName;
            if (memberTypeName == ZR_NULL) {
                ZrParser_InferredType_Free(cs->state, &nextType);
                ZrParser_InferredType_Free(cs->state, &currentType);
                return ZR_FALSE;
            }

            ensure_generic_instance_type_prototype(cs, memberTypeName);
            if (!inferred_type_from_type_name(cs, memberTypeName, &nextType)) {
                ZrParser_InferredType_Free(cs->state, &nextType);
                ZrParser_InferredType_Free(cs->state, &currentType);
                return ZR_FALSE;
            }
        }

        ZrParser_InferredType_Free(cs->state, &currentType);
        ZrParser_InferredType_Init(cs->state, &currentType, ZR_VALUE_TYPE_OBJECT);
        ZrParser_InferredType_Copy(cs->state, &currentType, &nextType);
        ZrParser_InferredType_Free(cs->state, &nextType);
        segmentType = segmentType->subType;
    }

    ZrParser_InferredType_Copy(cs->state, result, &currentType);
    ZrParser_InferredType_Free(cs->state, &currentType);
    return ZR_TRUE;
}

/* The registered name of `module.Name` for a type of a script module, or null. */
SZrString *type_inference_script_module_type_name(SZrCompilerState *cs, const SZrType *astType) {
    SZrInferredType type;
    const SZrTypePrototypeInfo *prototype;
    SZrString *typeName = ZR_NULL;
    TZrBool isModule;

    if (cs == ZR_NULL || cs->typeEnv == ZR_NULL || astType == ZR_NULL || astType->subType == ZR_NULL ||
        astType->name == ZR_NULL || astType->name->type != ZR_AST_IDENTIFIER_LITERAL) {
        return ZR_NULL;
    }
    ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
    isModule = (TZrBool)(ZrParser_TypeEnvironment_LookupVariableWithContext(
                                 cs->state, cs->typeEnv, astType->name->data.identifier.name,
                                 astType->name->data.identifier.syntaxContext, &type) &&
                         type.typeName != ZR_NULL &&
                         (type_name_is_module_prototype_inference(cs, type.typeName) ||
                          ensure_import_module_compile_info(cs, type.typeName)) &&
                         type_name_is_module_prototype_inference(cs, type.typeName));
    ZrParser_InferredType_Free(cs->state, &type);
    if (!isModule) {
        return ZR_NULL;
    }
    ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
    if (ast_type_try_resolve_qualified_inferred_type(cs, astType, ZR_NULL, &type)) {
        prototype = find_compiler_type_prototype_inference(cs, type.typeName);
        if (prototype != ZR_NULL && !prototype->isNativeRuntime &&
            prototype->type != ZR_OBJECT_PROTOTYPE_TYPE_MODULE) {
            typeName = prototype->name;
        }
    }
    ZrParser_InferredType_Free(cs->state, &type);
    return typeName;
}

// 将AST类型注解转换为推断类型
static TZrBool type_inference_convert_ast_type(
        SZrCompilerState *cs,
        const SZrType *astType,
        const SZrGenericDeclaration *preferredGeneric,
        SZrInferredType *result) {
    SZrInferredType namedType;
    TZrBool namedTypeInitialized = ZR_FALSE;
    TZrBool resolvedQualifiedType = ZR_FALSE;

    if (cs == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }
    // 如果没有类型注解，返回对象类型
    if (astType == ZR_NULL || astType->name == ZR_NULL) {
        ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
        result->ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
        return ZR_TRUE;
    }

    ZrParser_InferredType_Init(cs->state, &namedType, ZR_VALUE_TYPE_OBJECT);
    namedTypeInitialized = ZR_TRUE;

    if (astType->subType != ZR_NULL) {
        if (ast_type_try_resolve_qualified_inferred_type(cs, astType, preferredGeneric, &namedType)) {
            resolvedQualifiedType = ZR_TRUE;
            if (cs->semanticContext != ZR_NULL && namedType.typeName != ZR_NULL) {
                ZrParser_Semantic_RegisterInferredType(cs->semanticContext,
                                                       &namedType,
                                                       ZR_SEMANTIC_TYPE_KIND_REFERENCE,
                                                       namedType.typeName,
                                                       astType->name);
            }
        } else if (cs->hasError) {
            ZrParser_InferredType_Free(cs->state, &namedType);
            return ZR_FALSE;
        } else if (!ast_type_resolve_unqualified_inferred_type(cs, astType, preferredGeneric, &namedType)) {
            ZrParser_InferredType_Free(cs->state, &namedType);
            return ZR_FALSE;
        }
    } else if (!ast_type_resolve_unqualified_inferred_type(cs, astType, preferredGeneric, &namedType)) {
        ZrParser_InferredType_Free(cs->state, &namedType);
        return ZR_FALSE;
    }

    namedType.ownershipQualifier = astType->ownershipQualifier;
    namedType.referenceAccess = astType->referenceAccess;
    namedType.isReadonlyView = astType->isReadonlyView;

    if (astType->dimensions > 0) {
        SZrInferredType currentType;
        SZrArrayTypeExtent extent;

        ZrParser_InferredType_Init(cs->state, &currentType, ZR_VALUE_TYPE_OBJECT);
        ZrParser_InferredType_Copy(cs->state, &currentType, &namedType);
        ZrParser_InferredType_Free(cs->state, &namedType);
        namedTypeInitialized = ZR_FALSE;

        if (!type_inference_resolve_array_type_extent(cs, astType, &extent)) {
            ZrParser_InferredType_Free(cs->state, &currentType);
            return ZR_FALSE;
        }

        TZrSize dimensionCount = (TZrSize)astType->dimensions;
        for (TZrSize dim = 0; dim < dimensionCount; dim++) {
            SZrInferredType wrappedType;
            TZrBool isOutermost = (TZrBool)(dim + 1 == dimensionCount);

            if (!init_wrapped_array_inferred_type(cs,
                                                  &currentType,
                                                  isOutermost && astType->hasArraySizeConstraint,
                                                  isOutermost && extent.hasFixedSize ? extent.fixedSize : 0,
                                                  isOutermost ? extent.minSize : 0,
                                                  isOutermost ? extent.maxSize : 0,
                                                  &wrappedType)) {
                ZrParser_InferredType_Free(cs->state, &currentType);
                return ZR_FALSE;
            }

            ZrParser_InferredType_Free(cs->state, &currentType);
            ZrParser_InferredType_Init(cs->state, &currentType, ZR_VALUE_TYPE_OBJECT);
            ZrParser_InferredType_Copy(cs->state, &currentType, &wrappedType);
            ZrParser_InferredType_Free(cs->state, &wrappedType);
        }

        ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
        ZrParser_InferredType_Copy(cs->state, result, &currentType);
        result->ownershipQualifier = astType->ownershipQualifier;
        result->referenceAccess = astType->referenceAccess;
        result->isReadonlyView = astType->isReadonlyView;
        if (resolvedQualifiedType) {
            type_inference_publish_explicit_type_display_alias(
                    cs,
                    result,
                    extract_type_name_string(cs, (SZrType *)astType),
                    astType);
        }
        ZrParser_InferredType_Free(cs->state, &currentType);
        return ZR_TRUE;
    }

    ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
    ZrParser_InferredType_Copy(cs->state, result, &namedType);
    result->ownershipQualifier = astType->ownershipQualifier;
    result->referenceAccess = astType->referenceAccess;
    result->isReadonlyView = astType->isReadonlyView;
    if (resolvedQualifiedType) {
        type_inference_publish_explicit_type_display_alias(
                cs,
                result,
                extract_type_name_string(cs, (SZrType *)astType),
                astType);
    }
    if (namedTypeInitialized) {
        ZrParser_InferredType_Free(cs->state, &namedType);
    }
    return ZR_TRUE;
}

TZrBool type_inference_annotation_type_convert(
        SZrCompilerState *cs,
        const SZrType *astType,
        const SZrGenericDeclaration *preferredGeneric,
        SZrInferredType *result) {
    if (!type_inference_convert_ast_type(cs, astType, preferredGeneric, result)) {
        return ZR_FALSE;
    }
    for (const SZrType *part = astType; part; part = part->subType)
        if (part->nullableAnnotation) result->isNullable = ZR_TRUE;
    result->parameterForm = astType != ZR_NULL ? astType->parameterForm : ZR_PARAMETER_SOURCE_VALUE;
    if (cs->semanticContext != ZR_NULL && astType != ZR_NULL &&
        astType->name != ZR_NULL && astType->name->type == ZR_AST_GENERIC_TYPE) {
        (void)ZrParser_SemanticTypeUse_Publish(
                cs->semanticContext, astType,
                ZrParser_CanonicalType_FromInferred(cs->semanticContext, result), ZR_TRUE);
    }
    return ZR_TRUE;
}

TZrBool ZrParser_AstTypeToInferredType_Convert(
        SZrCompilerState *cs, const SZrType *astType, SZrInferredType *result) {
    return type_inference_annotation_type_convert(cs, astType, ZR_NULL, result);
}

// 获取类型的范围限制（用于整数类型）
static void get_type_range(EZrValueType baseType, TZrInt64 *minValue, TZrInt64 *maxValue) {
    switch (baseType) {
        case ZR_VALUE_TYPE_INT8:
            *minValue = ZR_TYPE_RANGE_INT8_MIN;
            *maxValue = ZR_TYPE_RANGE_INT8_MAX;
            break;
        case ZR_VALUE_TYPE_INT16:
            *minValue = ZR_TYPE_RANGE_INT16_MIN;
            *maxValue = ZR_TYPE_RANGE_INT16_MAX;
            break;
        case ZR_VALUE_TYPE_INT32:
            *minValue = ZR_TYPE_RANGE_INT32_MIN;
            *maxValue = ZR_TYPE_RANGE_INT32_MAX;
            break;
        case ZR_VALUE_TYPE_INT64:
            *minValue = ZR_TYPE_RANGE_INT64_MIN;
            *maxValue = ZR_TYPE_RANGE_INT64_MAX;
            break;
        case ZR_VALUE_TYPE_UINT8:
            *minValue = 0;
            *maxValue = ZR_TYPE_RANGE_UINT8_MAX;
            break;
        case ZR_VALUE_TYPE_UINT16:
            *minValue = 0;
            *maxValue = ZR_TYPE_RANGE_UINT16_MAX;
            break;
        case ZR_VALUE_TYPE_UINT32:
            *minValue = 0;
            *maxValue = ZR_TYPE_RANGE_UINT32_MAX;
            break;
        case ZR_VALUE_TYPE_UINT64:
            *minValue = 0;
            *maxValue = ZR_TYPE_RANGE_UINT64_MAX;
            break;
        default:
            *minValue = 0;
            *maxValue = 0;
            break;
    }
}

// 检查字面量范围
TZrBool ZrParser_LiteralRange_Check(SZrCompilerState *cs, SZrAstNode *literalNode, const SZrInferredType *targetType, SZrFileRange location) {
    if (cs == ZR_NULL || literalNode == ZR_NULL || targetType == ZR_NULL) {
        return ZR_FALSE;
    }
    // 检查整数类型字面量
    if (literalNode->type == ZR_AST_INTEGER_LITERAL && ZR_VALUE_IS_TYPE_INT(targetType->baseType)) {
        TZrInt64 literalValue = literalNode->data.integerLiteral.value;
        TZrInt64 minValue, maxValue;
        get_type_range(targetType->baseType, &minValue, &maxValue);
        if (literalValue < minValue || literalValue > maxValue) {
            static TZrChar errorMsg[ZR_PARSER_ERROR_BUFFER_LENGTH];
            snprintf(errorMsg, sizeof(errorMsg),
                    "Integer literal %lld is out of range for type (expected range: %lld to %lld)",
                    (long long)literalValue, (long long)minValue, (long long)maxValue);
            ZrParser_TypeError_Report(cs, errorMsg, targetType, ZR_NULL, location);
            return ZR_FALSE;
        }
        // 检查用户定义的范围约束
        if (targetType->hasRangeConstraint) {
            if (literalValue < targetType->minValue || literalValue > targetType->maxValue) {
                static TZrChar errorMsg[ZR_PARSER_ERROR_BUFFER_LENGTH];
                snprintf(errorMsg, sizeof(errorMsg),
                        "Integer literal %lld is out of range constraint (expected range: %lld to %lld)",
                        (long long)literalValue, (long long)targetType->minValue, (long long)targetType->maxValue);
                ZrParser_TypeError_Report(cs, errorMsg, targetType, ZR_NULL, location);
                return ZR_FALSE;
            }
        }
    }
    // 检查浮点数类型字面量（NaN, Infinity）
    if (literalNode->type == ZR_AST_FLOAT_LITERAL) {
        TZrDouble floatValue = literalNode->data.floatLiteral.value;
        // 检查是否为 NaN 或 Infinity（如果目标类型不允许）
        // 根据目标类型决定是否允许 NaN/Infinity
        if (isnan(floatValue) || isinf(floatValue)) {
            // 检查目标类型是否允许NaN/Infinity
            // 对于整数类型，不允许NaN/Infinity
            if (ZR_VALUE_IS_TYPE_SIGNED_INT(targetType->baseType) ||                ZR_VALUE_IS_TYPE_UNSIGNED_INT(targetType->baseType)) {
                ZrParser_TypeError_Report(cs, "NaN/Infinity cannot be assigned to integer type",                                 targetType, ZR_NULL, location);
                return ZR_FALSE;
            }
            // 对于浮点类型，允许NaN/Infinity
        }
    }
    return ZR_TRUE;
}

// 检查数组索引边界
TZrBool ZrParser_ArrayIndexBounds_Check(SZrCompilerState *cs, SZrAstNode *indexExpr, const SZrInferredType *arrayType, SZrFileRange location) {
    if (cs == ZR_NULL || indexExpr == ZR_NULL || arrayType == ZR_NULL) {
        return ZR_FALSE;
    }
    // 只对字面量索引进行编译期检查
    if (indexExpr->type == ZR_AST_INTEGER_LITERAL) {
        TZrInt64 indexValue = indexExpr->data.integerLiteral.value;
        if (indexValue < 0) {
            static TZrChar errorMsg[ZR_PARSER_ERROR_BUFFER_LENGTH];
            snprintf(errorMsg, sizeof(errorMsg),
                    "Array index %lld is negative", (long long)indexValue);
            ZrParser_TypeError_Report(cs, errorMsg, arrayType, ZR_NULL, location);
            return ZR_FALSE;
        }
        // 如果数组有固定大小，检查索引是否越界
        if (arrayType->hasArraySizeConstraint && arrayType->arrayFixedSize > 0) {
            if ((TZrSize)indexValue >= arrayType->arrayFixedSize) {
                static TZrChar errorMsg[ZR_PARSER_ERROR_BUFFER_LENGTH];
                snprintf(errorMsg, sizeof(errorMsg),
                        "Array index %lld is out of bounds (array size: %zu)",
                        (long long)indexValue, arrayType->arrayFixedSize);
                ZrParser_TypeError_Report(cs, errorMsg, arrayType, ZR_NULL, location);
                return ZR_FALSE;
            }
        }
    }
    // 对于非字面量索引，编译期无法检查，将在运行时检查（如果启用）
    return ZR_TRUE;
}
