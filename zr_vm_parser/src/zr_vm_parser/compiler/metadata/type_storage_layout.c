#include "compiler_internal.h"
#include "compiler_type_declaration.h"
#include "compiler_type_prototype_lookup.h"
#include "type_inference_internal.h"

#include "zr_vm_common/zr_ast_constants.h"

static TZrBool compiler_type_name_is_inline_value_slot(const TZrChar *typeNameStr) {
    if (typeNameStr == ZR_NULL) {
        return ZR_FALSE;
    }

    return (TZrBool)(strcmp(typeNameStr, "string") == 0 ||
                     strcmp(typeNameStr, "str") == 0 ||
                     strcmp(typeNameStr, "String") == 0 ||
                     strcmp(typeNameStr, "zr.builtin.String") == 0 ||
                     strcmp(typeNameStr, "object") == 0 ||
                     strcmp(typeNameStr, "obj") == 0 ||
                     strcmp(typeNameStr, "Object") == 0 ||
                     strcmp(typeNameStr, "zr.builtin.Object") == 0 ||
                     strcmp(typeNameStr, "array") == 0 ||
                     strcmp(typeNameStr, "Array") == 0 ||
                     strcmp(typeNameStr, "function") == 0 ||
                     strcmp(typeNameStr, "Function") == 0 ||
                     strcmp(typeNameStr, "closure") == 0 ||
                     strcmp(typeNameStr, "Closure") == 0 ||
                     strcmp(typeNameStr, "buffer") == 0 ||
                     strcmp(typeNameStr, "Buffer") == 0 ||
                     strcmp(typeNameStr, "thread") == 0 ||
                     strcmp(typeNameStr, "Thread") == 0 ||
                     strcmp(typeNameStr, "Module") == 0 ||
                     strcmp(typeNameStr, "zr.builtin.Module") == 0 ||
                     strcmp(typeNameStr, "TypeInfo") == 0 ||
                     strcmp(typeNameStr, "zr.builtin.TypeInfo") == 0);
}

static TZrUInt32 compiler_type_name_storage_alignment(const TZrChar *typeNameStr) {
    if (typeNameStr == ZR_NULL) {
        return 0u;
    }

    if (strcmp(typeNameStr, "int") == 0 || strcmp(typeNameStr, "i64") == 0) {
        return (TZrUInt32)_Alignof(TZrInt64);
    }
    if (strcmp(typeNameStr, "i8") == 0) {
        return (TZrUInt32)_Alignof(TZrInt8);
    }
    if (strcmp(typeNameStr, "i16") == 0) {
        return (TZrUInt32)_Alignof(TZrInt16);
    }
    if (strcmp(typeNameStr, "i32") == 0) {
        return (TZrUInt32)_Alignof(TZrInt32);
    }
    if (strcmp(typeNameStr, "uint") == 0 || strcmp(typeNameStr, "u64") == 0) {
        return (TZrUInt32)_Alignof(TZrUInt64);
    }
    if (strcmp(typeNameStr, "u8") == 0) {
        return (TZrUInt32)_Alignof(TZrUInt8);
    }
    if (strcmp(typeNameStr, "u16") == 0) {
        return (TZrUInt32)_Alignof(TZrUInt16);
    }
    if (strcmp(typeNameStr, "u32") == 0) {
        return (TZrUInt32)_Alignof(TZrUInt32);
    }
    if (strcmp(typeNameStr, "f32") == 0) {
        return (TZrUInt32)_Alignof(TZrFloat32);
    }
    if (strcmp(typeNameStr, "float") == 0 || strcmp(typeNameStr, "double") == 0 || strcmp(typeNameStr, "f64") == 0 ||
        strcmp(typeNameStr, "f") == 0) {
        return (TZrUInt32)_Alignof(TZrDouble);
    }
    if (strcmp(typeNameStr, "bool") == 0) {
        return (TZrUInt32)_Alignof(TZrBool);
    }
    if (compiler_type_name_is_inline_value_slot(typeNameStr)) {
        return (TZrUInt32)_Alignof(SZrTypeValue);
    }
    return 0u;
}

TZrUInt32 calculate_type_size(SZrCompilerState *cs, SZrType *type) {
    EZrOwnershipQualifier ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    const SZrType *ownershipInnerType = ZR_NULL;

    if (cs == ZR_NULL || type == ZR_NULL || type->name == ZR_NULL) {
        return 0;
    }

    if (type->referenceAccess != ZR_REFERENCE_ACCESS_NONE) {
        return sizeof(SZrTypeValue);
    }

    if (ZrParser_AstType_TryUnwrapOwnershipGeneric(type, &ownershipQualifier, &ownershipInnerType)) {
        ZR_UNUSED_PARAMETER(ownershipQualifier);
        ZR_UNUSED_PARAMETER(ownershipInnerType);
        return sizeof(SZrTypeValue);
    }
    
    // 处理数组类型
    if (type->dimensions > 0) {
        // 数组本身是指针类型，固定8字节
        // 注意：数组元素的实际大小在运行时确定，这里只返回指针大小
        return sizeof(TZrPtr); // 8 bytes
    }
    
    // 处理基本类型（通过类型名称字符串匹配）
    if (type->name->type == ZR_AST_IDENTIFIER_LITERAL) {
        SZrString *typeName = type->name->data.identifier.name;
        if (typeName == ZR_NULL) {
            return 0;
        }
        
        TZrNativeString typeNameStr = ZrCore_String_GetNativeStringShort(typeName);
        if (typeNameStr == ZR_NULL) {
            return 0;
        }
        
        // 匹配基本类型名称
        if (strcmp(typeNameStr, "int") == 0 || strcmp(typeNameStr, "i64") == 0) {
            return sizeof(TZrInt64); // 8 bytes
        }
        if (strcmp(typeNameStr, "i8") == 0) {
            return sizeof(TZrInt8); // 1 byte
        }
        if (strcmp(typeNameStr, "i16") == 0) {
            return sizeof(TZrInt16); // 2 bytes
        }
        if (strcmp(typeNameStr, "i32") == 0) {
            return sizeof(TZrInt32); // 4 bytes
        }
        if (strcmp(typeNameStr, "uint") == 0 || strcmp(typeNameStr, "u64") == 0) {
            return sizeof(TZrUInt64); // 8 bytes
        }
        if (strcmp(typeNameStr, "u8") == 0) {
            return sizeof(TZrUInt8); // 1 byte
        }
        if (strcmp(typeNameStr, "u16") == 0) {
            return sizeof(TZrUInt16); // 2 bytes
        }
        if (strcmp(typeNameStr, "u32") == 0) {
            return sizeof(TZrUInt32); // 4 bytes
        }
        if (strcmp(typeNameStr, "f32") == 0) {
            return sizeof(TZrFloat32); // 4 bytes
        }
        if (strcmp(typeNameStr, "float") == 0 || strcmp(typeNameStr, "double") == 0 || strcmp(typeNameStr, "f64") == 0 || strcmp(typeNameStr, "f") == 0) {
            return sizeof(TZrDouble); // 8 bytes
        }
        if (strcmp(typeNameStr, "bool") == 0) {
            return sizeof(TZrBool); // 1 byte
        }
        if (compiler_type_name_is_inline_value_slot(typeNameStr)) {
            return sizeof(SZrTypeValue);
        }

        {
            SZrTypePrototypeInfo *prototype = find_compiler_type_prototype(cs, typeName);
            if (prototype != ZR_NULL && prototype->layoutByteSize > 0) {
                return prototype->layoutByteSize;
            }
        }
        
        // 如果是自定义类型（struct/class），大小未知，需要在运行时确定
        // 返回0表示需要运行时计算
        return 0;
    }
    
    return 0;
}

// 辅助函数：应用对齐规则计算偏移量
TZrUInt32 align_offset(TZrUInt32 offset, TZrUInt32 align) {
    // 对齐到align字节边界
    return ((offset + align - 1) / align) * align;
}

// 辅助函数：确定类型的对齐要求（字节）
TZrUInt32 get_type_alignment(SZrCompilerState *cs, SZrType *type) {
    EZrOwnershipQualifier ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    const SZrType *ownershipInnerType = ZR_NULL;

    if (cs == ZR_NULL || type == ZR_NULL) {
        return (TZrUInt32)_Alignof(SZrTypeValue);
    }

    if (type->referenceAccess != ZR_REFERENCE_ACCESS_NONE) {
        return (TZrUInt32)_Alignof(SZrTypeValue);
    }
    if (ZrParser_AstType_TryUnwrapOwnershipGeneric(type, &ownershipQualifier, &ownershipInnerType)) {
        ZR_UNUSED_PARAMETER(ownershipQualifier);
        ZR_UNUSED_PARAMETER(ownershipInnerType);
        return (TZrUInt32)_Alignof(SZrTypeValue);
    }
    if (type->dimensions > 0) {
        return (TZrUInt32)_Alignof(TZrPtr);
    }

    if (type->name != ZR_NULL && type->name->type == ZR_AST_IDENTIFIER_LITERAL) {
        SZrString *typeName = type->name->data.identifier.name;
        SZrTypePrototypeInfo *prototype =
                typeName != ZR_NULL ? find_compiler_type_prototype(cs, typeName) : ZR_NULL;
        TZrUInt32 alignment;
        if (prototype != ZR_NULL && prototype->layoutByteAlign > 0) {
            return prototype->layoutByteAlign;
        }
        alignment = compiler_type_name_storage_alignment(
                typeName != ZR_NULL ? ZrCore_String_GetNativeStringShort(typeName) : ZR_NULL);
        if (alignment > 0u) {
            return alignment;
        }
    }
    return (TZrUInt32)_Alignof(SZrTypeValue);
}

static TZrBool struct_field_declaration_is_reference_type(SZrCompilerState *cs, const SZrTypeMemberInfo *field) {
    SZrString *typeName = field->fieldTypeName;
    const SZrAstNode *nameNode = field->fieldType != ZR_NULL ? field->fieldType->name : ZR_NULL;
    const SZrAstNode *declaration;

    if (nameNode != ZR_NULL && nameNode->type == ZR_AST_GENERIC_TYPE && nameNode->data.genericType.name != ZR_NULL) {
        typeName = nameNode->data.genericType.name->name;
    }
    declaration = find_type_declaration(cs, typeName);
    return (TZrBool)(declaration != ZR_NULL && (declaration->type == ZR_AST_CLASS_DECLARATION ||
                                                declaration->type == ZR_AST_INTERFACE_DECLARATION ||
                                                declaration->type == ZR_AST_ENUM_DECLARATION));
}

static TZrBool struct_field_type_is_reference(SZrCompilerState *cs, const SZrTypeMemberInfo *field) {
    const TZrChar *typeName =
            field->fieldTypeName != ZR_NULL ? ZrCore_String_GetNativeString(field->fieldTypeName) : ZR_NULL;
    const SZrTypePrototypeInfo *prototype;
    EZrValueType primitive;
    TZrSize length;

    if (typeName == ZR_NULL) {
        return (TZrBool)(field->fieldType != ZR_NULL && field->fieldType->name != ZR_NULL &&
                         field->fieldType->name->type == ZR_AST_FUNCTION_TYPE);
    }

    length = strlen(typeName);
    if (length > 0u && (typeName[length - 1u] == ']' || strncmp(typeName, "fn(", 3u) == 0)) {
        return ZR_TRUE;
    }
    if (inferred_type_try_map_primitive_name((TZrNativeString)typeName, length, &primitive)) {
        return ZR_FALSE;
    }

    prototype = find_compiler_type_prototype(cs, field->fieldTypeName);
    if (prototype != ZR_NULL) {
        return (TZrBool)(prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_CLASS ||
                         prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE ||
                         prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_ENUM);
    }
    return struct_field_declaration_is_reference_type(cs, field);
}

static TZrBool struct_field_is_name_char(TZrChar ch) {
    return (TZrBool)(ch == '_' || (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                     (unsigned char)ch >= 0x80u);
}

/* Whether the declared type of a field names a type parameter of its struct, as in `T` or `Pair<T, int>`. */
static TZrBool struct_field_type_mentions_parameter(const SZrTypePrototypeInfo *owner, const SZrTypeMemberInfo *field) {
    const TZrChar *typeName =
            field->fieldTypeName != ZR_NULL ? ZrCore_String_GetNativeString(field->fieldTypeName) : ZR_NULL;

    if (owner == ZR_NULL || typeName == ZR_NULL) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0u; index < owner->genericParameters.length; index++) {
        const SZrTypeGenericParameterInfo *parameter =
                (const SZrTypeGenericParameterInfo *)ZrCore_Array_Get((SZrArray *)&owner->genericParameters, index);
        const TZrChar *name = parameter != ZR_NULL && parameter->name != ZR_NULL
                                      ? ZrCore_String_GetNativeString(parameter->name)
                                      : ZR_NULL;
        TZrSize length = name != ZR_NULL ? strlen(name) : 0u;

        if (length == 0u) {
            continue;
        }
        for (const TZrChar *match = strstr(typeName, name); match != ZR_NULL; match = strstr(match + 1, name)) {
            if ((match == typeName || !struct_field_is_name_char(match[-1])) &&
                !struct_field_is_name_char(match[length])) {
                return ZR_TRUE;
            }
        }
    }
    return ZR_FALSE;
}

static TZrBool struct_field_type_is_generic(const SZrTypeMemberInfo *field) {
    return (TZrBool)(field->fieldType != ZR_NULL && field->fieldType->name != ZR_NULL &&
                     field->fieldType->name->type == ZR_AST_GENERIC_TYPE &&
                     field->fieldType->referenceAccess == ZR_REFERENCE_ACCESS_NONE);
}

static TZrBool struct_field_type_is_qualified(const SZrTypeMemberInfo *field) {
    return (TZrBool)(field->fieldType != ZR_NULL && field->fieldType->subType != ZR_NULL &&
                     field->fieldType->dimensions == 0 &&
                     field->fieldType->referenceAccess == ZR_REFERENCE_ACCESS_NONE);
}

/* A number or a struct has no value of its own that means null. */
static TZrBool struct_field_type_is_nullable(const SZrTypeMemberInfo *field) {
    return (TZrBool)(field->fieldType != ZR_NULL && field->fieldType->nullableAnnotation &&
                     field->fieldType->referenceAccess == ZR_REFERENCE_ACCESS_NONE);
}

/* The struct that a field such as `p: Pair<int>` or `p: module.Point` keeps inline. */
static const SZrTypePrototypeInfo *struct_field_inline_struct(SZrCompilerState *cs, const SZrTypeMemberInfo *field) {
    const SZrTypePrototypeInfo *prototype;

    if ((!struct_field_type_is_generic(field) && !struct_field_type_is_qualified(field)) ||
        field->fieldTypeName == ZR_NULL) {
        return ZR_NULL;
    }
    prototype = find_compiler_type_prototype(cs, field->fieldTypeName);
    return prototype != ZR_NULL && compiler_type_prototype_serializes_to_runtime(cs, prototype) &&
                           (prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT ||
                            prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_UNION) &&
                           prototype->layoutByteSize > 0u && prototype->layoutByteAlign > 0u
                   ? prototype
                   : ZR_NULL;
}

/* Gives a struct field that holds a reference a full value slot, and tells the runtime so.
 * The methods of a generic struct are compiled once for all its instances, so a field whose type depends on a type
 * parameter gets such a slot as well: it holds any type, and every instance then has the same layout. The same holds
 * for a nullable field, which must be able to hold null. */
void compiler_struct_field_select_reference_storage(SZrCompilerState *cs, SZrTypeMemberInfo *field) {
    const SZrTypePrototypeInfo *instance;

    if (cs == ZR_NULL || field == ZR_NULL || field->ownershipQualifier != ZR_OWNERSHIP_QUALIFIER_NONE ||
        field->gcBridgeKind != ZR_GC_BRIDGE_NONE ||
        (field->modifierFlags & ZR_COMPILED_MEMBER_MODIFIER_REF_FIELD) != 0u) {
        return;
    }
    if (!struct_field_type_mentions_parameter(cs->currentTypePrototypeInfo, field) &&
        !struct_field_type_is_reference(cs, field) && !struct_field_type_is_nullable(field)) {
        instance = struct_field_inline_struct(cs, field);
        if (instance != ZR_NULL) {
            field->fieldSize = instance->layoutByteSize;
            if (instance->importModuleName != ZR_NULL) {
                /* The runtime finds the layout under the name of the type, without the module. */
                field->fieldTypeName = instance->name;
            }
            return;
        }
        if (!struct_field_type_is_generic(field)) {
            return;
        }
        /* An instance whose size is not known yet is kept as an object. */
    }

    field->modifierFlags |= ZR_COMPILED_MEMBER_MODIFIER_REFERENCE_FIELD;
    field->fieldSize = (TZrUInt32)sizeof(SZrTypeValue);
}

TZrUInt32 compiler_struct_field_alignment(SZrCompilerState *cs, const SZrTypeMemberInfo *field) {
    const SZrTypePrototypeInfo *instance;

    if (field->fieldType == ZR_NULL ||
        (field->modifierFlags & ZR_COMPILED_MEMBER_MODIFIER_REFERENCE_FIELD) != 0u) {
        return (TZrUInt32)_Alignof(SZrTypeValue);
    }
    instance = struct_field_inline_struct(cs, field);
    if (instance != ZR_NULL) {
        return instance->layoutByteAlign;
    }
    return get_type_alignment(cs, field->fieldType);
}
