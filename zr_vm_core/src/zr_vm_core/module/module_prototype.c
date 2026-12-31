//
// Prototype materialization and registration helpers for modules.
//

#include "execution/execution_internal.h"
#include "module/module_internal.h"
#include "zr_vm_core/reflection.h"
#include <string.h>

/* 将装饰器公开字段投影到 FFI runtime 使用的隐藏原型字段。 */
typedef struct SZrPrototypeMetadataFieldMapping {
    const TZrChar *metadataFieldName;
    const TZrChar *hiddenFieldName;
} SZrPrototypeMetadataFieldMapping;

/* 字段名属于运行时反射协议，修改时需同步 FFI 消费方。 */
static const SZrPrototypeMetadataFieldMapping kModulePrototypeFfiMetadataFieldMappings[] = {
        {"ffiLoweringKind", "__zr_ffiLoweringKind"},
        {"ffiViewTypeName", "__zr_ffiViewTypeName"},
        {"ffiUnderlyingTypeName", "__zr_ffiUnderlyingTypeName"},
        {"ffiOwnerMode", "__zr_ffiOwnerMode"},
        {"ffiReleaseHook", "__zr_ffiReleaseHook"},
};
/* 枚举装饰器值与运行时实例字段使用同一隐藏命名约定。 */
static const TZrChar *kModulePrototypeEnumMembersFieldName = "__zr_enumMembers";
static const TZrChar *kModulePrototypeEnumValueTypeFieldName = "__zr_enumValueTypeName";
static const TZrChar *kModulePrototypeEnumValueFieldName = "__zr_enumValue";
static const TZrChar *kModulePrototypeEnumNameFieldName = "__zr_enumName";

static SZrString *module_prototype_extract_open_generic_base_name(SZrState *state, SZrString *typeName);

/* 内建/加载类型加入全局查找域，供继承解析和非限定类型名回退。 */
static void register_prototype_in_global_scope(SZrState *state,
                                               SZrString *typeName,
                                               const SZrTypeValue *prototypeValue) {
    SZrObject *globalObject;
    SZrTypeValue key;

    if (state == ZR_NULL || state->global == ZR_NULL || typeName == ZR_NULL || prototypeValue == ZR_NULL) {
        return;
    }

    if (state->global->zrObject.type != ZR_VALUE_TYPE_OBJECT) {
        return;
    }

    globalObject = ZR_CAST_OBJECT(state, state->global->zrObject.value.object);
    if (globalObject == ZR_NULL) {
        return;
    }

    zr_module_init_string_key(state, &key, typeName);
    ZrCore_Object_SetValue(state, globalObject, &key, prototypeValue);
}

/* 只接受有效原型对象；返回由全局对象持有的借用引用。 */
static SZrObjectPrototype *find_prototype_in_global_scope(SZrState *state, SZrString *typeName) {
    SZrObject *globalObject;
    SZrTypeValue key;
    const SZrTypeValue *registeredValue;
    SZrObjectPrototype *prototype;

    if (state == ZR_NULL || state->global == ZR_NULL || typeName == ZR_NULL) {
        return ZR_NULL;
    }

    if (state->global->zrObject.type != ZR_VALUE_TYPE_OBJECT) {
        return ZR_NULL;
    }

    globalObject = ZR_CAST_OBJECT(state, state->global->zrObject.value.object);
    if (globalObject == ZR_NULL) {
        return ZR_NULL;
    }

    zr_module_init_string_key(state, &key, typeName);
    registeredValue = ZrCore_Object_GetValue(state, globalObject, &key);
    if (registeredValue == ZR_NULL || registeredValue->type != ZR_VALUE_TYPE_OBJECT) {
        return ZR_NULL;
    }

    prototype = (SZrObjectPrototype *)ZR_CAST_OBJECT(state, registeredValue->value.object);
    if (prototype == ZR_NULL || prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_INVALID) {
        return ZR_NULL;
    }

    return prototype;
}

static SZrObjectPrototype *module_prototype_public_export(SZrState *state, struct SZrObjectModule *module,
                                                          SZrString *typeName) {
    const SZrTypeValue *value = ZrCore_Module_GetPubExport(state, module, typeName);
    SZrObject *object = value != ZR_NULL && value->type == ZR_VALUE_TYPE_OBJECT && value->value.object != ZR_NULL
                                ? ZR_CAST_OBJECT(state, value->value.object)
                                : ZR_NULL;

    return object != ZR_NULL && object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE
                   ? (SZrObjectPrototype *)object
                   : ZR_NULL;
}

SZrObjectPrototype *zr_module_find_generic_instance(SZrState *state, struct SZrObjectModule *module,
                                                    SZrString *typeName) {
    SZrObjectPrototype *instance;
    SZrObjectPrototype *definition;
    SZrString *definitionName;
    SZrTypeValue instanceValue;

    if (state == ZR_NULL || module == ZR_NULL || typeName == ZR_NULL) {
        return ZR_NULL;
    }
    instance = module_prototype_public_export(state, module, typeName);
    if (instance != ZR_NULL) {
        return instance;
    }
    definitionName = module_prototype_extract_open_generic_base_name(state, typeName);
    definition = definitionName != ZR_NULL ? module_prototype_public_export(state, module, definitionName) : ZR_NULL;
    if (definition == ZR_NULL || (definition->modifierFlags & ZR_TYPE_MODIFIER_FLAG_OPEN_GENERIC) == 0u ||
        (definition->type != ZR_OBJECT_PROTOTYPE_TYPE_CLASS &&
         definition->type != ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE)) {
        /* Every instance of a generic struct has the layout and the methods of its definition. */
        return definition;
    }

    instance = ZrCore_ObjectPrototype_New(state, typeName, definition->type);
    if (instance == ZR_NULL) {
        return ZR_NULL;
    }
    zr_module_init_object_value(state, &instanceValue, ZR_CAST_RAW_OBJECT_AS_SUPER(instance));
    ZrCore_Module_AddPubExport(state, module, typeName, &instanceValue);
    if (definition->type == ZR_OBJECT_PROTOTYPE_TYPE_CLASS) {
        ZrCore_ObjectPrototype_InitMetaTable(state, instance);
    } else {
        for (TZrUInt32 index = 0u; index < definition->memberDescriptorCount; index++) {
            if (!ZrCore_ObjectPrototype_AddMemberDescriptor(state, instance, &definition->memberDescriptors[index])) {
                return ZR_NULL;
            }
        }
    }
    instance->modifierFlags = definition->modifierFlags & ~ZR_TYPE_MODIFIER_FLAG_OPEN_GENERIC;
    instance->nextVirtualSlotIndex = definition->nextVirtualSlotIndex;
    instance->nextPropertyIdentity = definition->nextPropertyIdentity;
    instance->layoutByteSize = definition->layoutByteSize;
    instance->layoutByteAlign = definition->layoutByteAlign;
    instance->indexContract = definition->indexContract;
    instance->iterableContract = definition->iterableContract;
    instance->iteratorContract = definition->iteratorContract;
    instance->protocolMask = definition->protocolMask;
    ZrCore_ObjectPrototype_SetSuper(state, instance, definition);
    ZrCore_Reflection_AttachPrototypeRuntimeMetadata(state, instance, module, ZR_NULL);
    return instance;
}

/* 限定类型名先定位指定模块公开导出，必要时触发导入。 */
static SZrObjectPrototype *find_prototype_in_qualified_module(SZrState *state, const TZrChar *typeNameText) {
    const TZrChar *genericStart;
    const TZrChar *lastDot;
    TZrSize moduleNameLength;
    TZrSize exportNameLength;
    TZrChar moduleNameBuffer[ZR_RUNTIME_QUALIFIED_NAME_BUFFER_LENGTH];
    TZrChar exportNameBuffer[ZR_RUNTIME_QUALIFIED_NAME_BUFFER_LENGTH];
    SZrString *moduleName;
    SZrString *exportName;
    struct SZrObjectModule *qualifiedModule;
    const SZrTypeValue *exportedValue;

    if (state == ZR_NULL || typeNameText == ZR_NULL) {
        return ZR_NULL;
    }

    /* A dot inside the type arguments does not belong to the module. */
    genericStart = strchr(typeNameText, '<');
    lastDot = ZR_NULL;
    for (const TZrChar *cursor = typeNameText; *cursor != '\0' && cursor != genericStart; cursor++) {
        if (*cursor == '.') lastDot = cursor;
    }
    if (lastDot == ZR_NULL || lastDot == typeNameText || lastDot[1] == '\0') {
        return ZR_NULL;
    }

    moduleNameLength = (TZrSize)(lastDot - typeNameText);
    exportNameLength = genericStart != ZR_NULL
                               ? (TZrSize)(genericStart - (lastDot + 1))
                               : strlen(lastDot + 1);
    if (moduleNameLength == 0 || exportNameLength == 0 ||
        moduleNameLength >= sizeof(moduleNameBuffer) ||
        exportNameLength >= sizeof(exportNameBuffer)) {
        return ZR_NULL;
    }

    memcpy(moduleNameBuffer, typeNameText, moduleNameLength);
    moduleNameBuffer[moduleNameLength] = '\0';
    memcpy(exportNameBuffer, lastDot + 1, exportNameLength);
    exportNameBuffer[exportNameLength] = '\0';

    moduleName = ZrCore_String_Create(state, moduleNameBuffer, moduleNameLength);
    exportName = ZrCore_String_Create(state, exportNameBuffer, exportNameLength);
    if (moduleName == ZR_NULL || exportName == ZR_NULL) {
        return ZR_NULL;
    }

    qualifiedModule = ZrCore_Module_GetFromCache(state, moduleName);
    if (qualifiedModule == ZR_NULL) {
        qualifiedModule = ZrCore_Module_ImportByPath(state, moduleName);
    }
    if (qualifiedModule == ZR_NULL) {
        return ZR_NULL;
    }

    if (genericStart != ZR_NULL) {
        SZrString *instanceName =
                ZrCore_String_Create(state, (TZrNativeString)(lastDot + 1), strlen(lastDot + 1));
        SZrObjectPrototype *instance = zr_module_find_generic_instance(state, qualifiedModule, instanceName);
        if (instance != ZR_NULL) {
            return instance;
        }
    }

    exportedValue = ZrCore_Module_GetPubExport(state, qualifiedModule, exportName);
    if (exportedValue == ZR_NULL || exportedValue->type != ZR_VALUE_TYPE_OBJECT || exportedValue->value.object == ZR_NULL) {
        return ZR_NULL;
    }

    /* TODO: 这里只核对值为 OBJECT，尚未核对其 internalType 为原型；核查模块
     * 导出在初始化后能否由普通对象替换，以及嵌入 API 的注入路径。 */
    return (SZrObjectPrototype *)ZR_CAST_OBJECT(state, exportedValue->value.object);
}

/* 原型缓存以函数元数据持有，二次物化保留已有对象身份。 */
static TZrBool ensure_prototype_instance_storage(SZrState *state, SZrFunction *entryFunction) {
    struct SZrObjectPrototype **newStorage;
    TZrSize storageBytes;

    if (state == ZR_NULL || state->global == ZR_NULL || entryFunction == ZR_NULL || entryFunction->prototypeCount == 0) {
        return ZR_FALSE;
    }

    if (entryFunction->prototypeInstances != ZR_NULL &&
        entryFunction->prototypeInstancesLength >= entryFunction->prototypeCount) {
        return ZR_TRUE;
    }

    /* TODO: 工件计数可直接进入这里；32 位 size_t 下乘法可能回绕并分配不足。
     * 核对 32 位运行时支持范围，并用畸形计数工件验证分配前的上限检查。 */
    storageBytes = entryFunction->prototypeCount * sizeof(struct SZrObjectPrototype *);
    newStorage = (struct SZrObjectPrototype **)ZrCore_Memory_RawMalloc(state->global, storageBytes);
    if (newStorage == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrCore_Memory_RawSet(newStorage, 0, storageBytes);
    if (entryFunction->prototypeInstances != ZR_NULL && entryFunction->prototypeInstancesLength > 0) {
        TZrSize copyCount = entryFunction->prototypeInstancesLength;
        if (copyCount > entryFunction->prototypeCount) {
            copyCount = entryFunction->prototypeCount;
        }
        ZrCore_Memory_RawCopy(
                newStorage, entryFunction->prototypeInstances, copyCount * sizeof(struct SZrObjectPrototype *));
        ZrCore_Memory_RawFree(state->global,
                              entryFunction->prototypeInstances,
                              entryFunction->prototypeInstancesLength * sizeof(struct SZrObjectPrototype *));
    }

    entryFunction->prototypeInstances = newStorage;
    entryFunction->prototypeInstancesLength = entryFunction->prototypeCount;
    return ZR_TRUE;
}

/* 编译成员只保存函数常量索引，物化时恢复当前 GC 图的函数见证。 */
static SZrFunction *get_function_from_constant(SZrState *state, const SZrTypeValue *constant) {
    if (state == ZR_NULL || constant == ZR_NULL) {
        return ZR_NULL;
    }

    return ZrCore_Closure_GetMetadataFunctionFromValue(state, constant);
}

/* 从 entry 常量池读取原型身份字段，结果由函数常量持有。 */
static SZrString *module_prototype_get_string_constant(SZrState *state,
                                                       SZrFunction *entryFunction,
                                                       TZrUInt32 constantIndex) {
    const SZrTypeValue *constantValue;

    if (state == ZR_NULL || entryFunction == ZR_NULL || constantIndex >= entryFunction->constantValueLength) {
        return ZR_NULL;
    }

    constantValue = &entryFunction->constantValueList[constantIndex];
    if (constantValue->type != ZR_VALUE_TYPE_STRING || constantValue->value.object == ZR_NULL) {
        return ZR_NULL;
    }

    return ZR_CAST_STRING(state, constantValue->value.object);
}

/* 编译器写入的全部协议位须在原型建立后恢复，供运行时契约查询。 */
static void module_prototype_apply_protocol_mask(SZrObjectPrototype *prototype, TZrUInt64 protocolMask) {
    if (prototype == ZR_NULL || protocolMask == 0) {
        return;
    }

    for (EZrProtocolId protocolId = (EZrProtocolId)(ZR_PROTOCOL_ID_NONE + 1);
         protocolId <= ZR_PROTOCOL_ID_MAX;
         protocolId = (EZrProtocolId)(protocolId + 1)) {
        if ((protocolMask & ZR_PROTOCOL_BIT(protocolId)) != 0) {
            ZrCore_ObjectPrototype_AddProtocol(prototype, protocolId);
        }
    }
}

/* 与编译 blob 的 accessorRole ABI 一致，解析时不可重新编号。 */
#define ZR_MODULE_PROTOTYPE_ACCESSOR_ROLE_GETTER 1u
#define ZR_MODULE_PROTOTYPE_ACCESSOR_ROLE_SETTER 2u
#define ZR_MODULE_PROTOTYPE_ACCESSOR_ROLE_INITIALIZER 3u

/* 内部 getter/setter 名还原为同一个对外 property 身份。 */
static SZrString *module_prototype_public_property_name_from_accessor(SZrState *state,
                                                                      SZrString *accessorName,
                                                                      TZrUInt32 accessorRole) {
    const TZrChar *prefix;
    const TZrChar *text;
    TZrSize prefixLength;
    TZrSize publicNameLength;

    if (state == ZR_NULL || accessorName == ZR_NULL) {
        return ZR_NULL;
    }

    if (accessorRole == ZR_MODULE_PROTOTYPE_ACCESSOR_ROLE_GETTER) {
        prefix = "__get_";
    } else if (accessorRole == ZR_MODULE_PROTOTYPE_ACCESSOR_ROLE_SETTER ||
               accessorRole == ZR_MODULE_PROTOTYPE_ACCESSOR_ROLE_INITIALIZER) {
        prefix = "__set_";
    } else {
        return ZR_NULL;
    }

    text = ZrCore_String_GetNativeString(accessorName);
    if (text == ZR_NULL) {
        return ZR_NULL;
    }

    prefixLength = strlen(prefix);
    if (strncmp(text, prefix, prefixLength) != 0 || text[prefixLength] == '\0') {
        return ZR_NULL;
    }

    publicNameLength = strlen(text + prefixLength);
    return ZrCore_String_Create(state, (TZrNativeString)(text + prefixLength), publicNameLength);
}

/* 只在当前原型寻找同名同静态性的属性，不跨继承链合并声明。 */
static SZrMemberDescriptor *module_prototype_find_own_property_descriptor(SZrObjectPrototype *prototype,
                                                                          SZrString *propertyName,
                                                                          TZrBool isStatic) {
    if (prototype == ZR_NULL || propertyName == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrUInt32 index = 0; index < prototype->memberDescriptorCount; index++) {
        SZrMemberDescriptor *descriptor = &prototype->memberDescriptors[index];
        if (descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY &&
            descriptor->isStatic == isStatic &&
            descriptor->name != ZR_NULL &&
            ZrCore_String_Equal(descriptor->name, propertyName)) {
            return descriptor;
        }
    }

    return ZR_NULL;
}

/* 优先用编译器分配的 propertyIdentity 合并访问器，避免仅靠文本名碰撞。 */
static SZrMemberDescriptor *module_prototype_find_own_property_descriptor_by_identity(
        SZrObjectPrototype *prototype,
        TZrUInt32 propertyIdentity,
        TZrBool isStatic) {
    if (prototype == ZR_NULL || propertyIdentity == (TZrUInt32)-1) {
        return ZR_NULL;
    }

    for (TZrUInt32 index = 0; index < prototype->memberDescriptorCount; index++) {
        SZrMemberDescriptor *descriptor = &prototype->memberDescriptors[index];
        if (descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY &&
            descriptor->isStatic == isStatic &&
            descriptor->propertyIdentity == propertyIdentity) {
            return descriptor;
        }
    }
    return ZR_NULL;
}

/* 将单独编译的访问器归并到属性描述符，保留读写权限和接收者效果。
 * TODO: 更新 getter/setter/initializer 指针后未见显式写屏障；核对永久原型在
 * young GC 中是否每轮扫描，并用年轻代回收用例验证。 */
static TZrBool module_prototype_add_property_accessor_descriptor(SZrState *state,
                                                              SZrObjectPrototype *prototype,
                                                              SZrFunction *entryFunction,
                                                              SZrString *accessorName,
                                                             const SZrCompiledMemberInfo *member,
                                                             SZrFunction *function) {
    SZrString *propertyName;
    SZrMemberDescriptor *existing;
    SZrMemberDescriptor descriptor;

    if (state == ZR_NULL || prototype == ZR_NULL || member == ZR_NULL || function == ZR_NULL ||
        member->accessorRole == 0u) {
        return ZR_FALSE;
    }

    existing = module_prototype_find_own_property_descriptor_by_identity(
            prototype,
            member->propertyIdentity,
            member->isStatic ? ZR_TRUE : ZR_FALSE);
    propertyName = existing != ZR_NULL
                           ? existing->name
                           : module_prototype_public_property_name_from_accessor(
                                     state,
                                     accessorName,
                                     member->accessorRole);
    if (propertyName == ZR_NULL) {
        return ZR_FALSE;
    }
    if (existing == ZR_NULL) {
        existing = module_prototype_find_own_property_descriptor(
                prototype,
                propertyName,
                member->isStatic ? ZR_TRUE : ZR_FALSE);
    }
    if (existing != ZR_NULL) {
        if (member->accessorRole == ZR_MODULE_PROTOTYPE_ACCESSOR_ROLE_GETTER) {
            existing->getterFunction = function;
            existing->getterAccessModifier = member->accessModifier;
        } else if (member->accessorRole == ZR_MODULE_PROTOTYPE_ACCESSOR_ROLE_SETTER) {
            existing->setterFunction = function;
            existing->isWritable = ZR_TRUE;
            existing->setterAccessModifier = member->accessModifier;
            existing->receiverEffect = ZR_MEMBER_RECEIVER_EFFECT_MUTABLE;
        } else if (member->accessorRole == ZR_MODULE_PROTOTYPE_ACCESSOR_ROLE_INITIALIZER) {
            existing->initializerFunction = function;
            existing->initializerAccessModifier = member->accessModifier;
            existing->receiverEffect = ZR_MEMBER_RECEIVER_EFFECT_MUTABLE;
        }
        existing->modifierFlags |= member->modifierFlags;
        existing->contractRole = member->contractRole;
        existing->propertyIdentity = member->propertyIdentity;
        existing->accessorRole = 0u;
        ZrCore_ObjectPrototype_MarkMutation(prototype);
        return ZR_TRUE;
    }

    ZrCore_Memory_RawSet(&descriptor, 0, sizeof(descriptor));
    descriptor.name = propertyName;
    descriptor.kind = ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY;
    descriptor.isStatic = member->isStatic ? ZR_TRUE : ZR_FALSE;
    descriptor.isWritable = member->accessorRole == ZR_MODULE_PROTOTYPE_ACCESSOR_ROLE_SETTER ? ZR_TRUE : ZR_FALSE;
    descriptor.contractRole = member->contractRole;
    descriptor.modifierFlags = member->modifierFlags;
    descriptor.ownerTypeName =
            module_prototype_get_string_constant(state, entryFunction, member->ownerTypeNameStringIndex);
    descriptor.baseDefinitionOwnerTypeName =
            module_prototype_get_string_constant(state,
                                                 entryFunction,
                                                 member->baseDefinitionOwnerTypeNameStringIndex);
    descriptor.baseDefinitionName = propertyName;
    descriptor.virtualSlotIndex = member->virtualSlotIndex;
    descriptor.interfaceContractSlot = member->interfaceContractSlot;
    descriptor.propertyIdentity = member->propertyIdentity;
    descriptor.accessorRole = 0u;
    descriptor.receiverEffect = member->isStatic
                                        ? ZR_MEMBER_RECEIVER_EFFECT_NONE
                                        : (member->isConst
                                                   ? ZR_MEMBER_RECEIVER_EFFECT_READONLY
                                                   : ZR_MEMBER_RECEIVER_EFFECT_MUTABLE);
    descriptor.referenceAccess = ZR_MEMBER_REFERENCE_ACCESS_NONE;
    descriptor.accessModifier = member->accessModifier;
    descriptor.getterAccessModifier = ZR_MEMBER_ACCESS_MODIFIER_UNAVAILABLE;
    descriptor.setterAccessModifier = ZR_MEMBER_ACCESS_MODIFIER_UNAVAILABLE;
    descriptor.initializerAccessModifier = ZR_MEMBER_ACCESS_MODIFIER_UNAVAILABLE;
    if (member->accessorRole == ZR_MODULE_PROTOTYPE_ACCESSOR_ROLE_GETTER) {
        descriptor.getterFunction = function;
        descriptor.getterAccessModifier = member->accessModifier;
    } else if (member->accessorRole == ZR_MODULE_PROTOTYPE_ACCESSOR_ROLE_SETTER) {
        descriptor.setterFunction = function;
        descriptor.setterAccessModifier = member->accessModifier;
    } else if (member->accessorRole == ZR_MODULE_PROTOTYPE_ACCESSOR_ROLE_INITIALIZER) {
        descriptor.initializerFunction = function;
        descriptor.initializerAccessModifier = member->accessModifier;
    }

    return ZrCore_ObjectPrototype_AddMemberDescriptor(state, prototype, &descriptor);
}

/* 编译成员行投影为运行时描述符及迭代协议入口，供反射与绑定器共用。
 * TODO: 迭代协议函数指针直接写入永久原型后未见显式写屏障；与访问器同查
 * young GC 扫描范围，勿仅以完整 GC 的 mark/rewrite 路径推断安全。 */
TZrSize ZrCore_Module_FormatOverloadName(TZrChar *buffer, TZrSize bufferSize, SZrString *typeName,
                                         SZrString *methodName, TZrUInt32 declarationOrder) {
    const TZrChar *type = ZrCore_String_GetNativeString(typeName);
    const TZrChar *arguments = strchr(type, '<');
    const TZrChar *end = arguments != ZR_NULL ? arguments : type + strlen(type);
    const TZrChar *start = end;
    TZrInt32 length;

    /* The module of the type and its type arguments depend on where the type is used. */
    while (start > type && start[-1] != '.') {
        start--;
    }
    length = snprintf(buffer, bufferSize, "%s#%u@%.*s",
                      methodName != ZR_NULL ? ZrCore_String_GetNativeString(methodName) : "__constructor",
                      (unsigned)declarationOrder, (int)(end - start), start);
    return length > 0 && (TZrSize)length < bufferSize ? (TZrSize)length : 0u;
}

static TZrBool module_prototype_is_callable_member(const SZrCompiledMemberInfo *member) {
    return (TZrBool)(member->memberType == ZR_AST_CONSTANT_CLASS_METHOD ||
                     member->memberType == ZR_AST_CONSTANT_STRUCT_METHOD ||
                     member->memberType == ZR_AST_CONSTANT_CLASS_META_FUNCTION ||
                     member->memberType == ZR_AST_CONSTANT_STRUCT_META_FUNCTION);
}

/* Methods are stored under their names, so the last overload replaces the others. Each also gets its own name. */
static void module_prototype_add_overload(SZrState *state, SZrPrototypeCreationInfo *protoInfo,
                                          SZrFunction *entryFunction, const SZrCompiledMemberInfo *member,
                                          SZrString *memberName, const SZrTypeValue *function) {
    const TZrBool isConstructor = (TZrBool)(member->isMetaMethod && member->metaType == ZR_META_CONSTRUCTOR);
    TZrChar buffer[ZR_RUNTIME_QUALIFIED_NAME_BUFFER_LENGTH];
    TZrSize length;

    if (member->isMetaMethod && !isConstructor) {
        return;
    }
    for (TZrUInt32 index = 0u; index < protoInfo->membersCount; index++) {
        const SZrCompiledMemberInfo *other = &protoInfo->members[index];
        SZrString *otherName = module_prototype_get_string_constant(state, entryFunction, other->nameStringIndex);

        if (other == member || !module_prototype_is_callable_member(other) ||
            other->isMetaMethod != member->isMetaMethod || otherName == ZR_NULL ||
            (isConstructor ? other->metaType != member->metaType : !ZrCore_String_Equal(otherName, memberName))) {
            continue;
        }
        length = ZrCore_Module_FormatOverloadName(buffer, sizeof(buffer), protoInfo->typeName,
                                                  isConstructor ? ZR_NULL : memberName, member->declarationOrder);
        if (length > 0u) {
            SZrTypeValue key;
            zr_module_init_string_key(state, &key, ZrCore_String_Create(state, buffer, length));
            ZrCore_Object_SetValue(state, &protoInfo->prototype->super, &key, function);
        }
        return;
    }
}

static void module_prototype_add_runtime_descriptor(SZrState *state,
                                                    SZrObjectPrototype *prototype,
                                                    SZrFunction *entryFunction,
                                                    SZrString *memberName,
                                                    const SZrCompiledMemberInfo *member,
                                                    SZrFunction *function) {
    SZrMemberDescriptor descriptor;

    if (state == ZR_NULL || prototype == ZR_NULL || memberName == ZR_NULL || member == ZR_NULL) {
        return;
    }

    ZrCore_Memory_RawSet(&descriptor, 0, sizeof(descriptor));
    descriptor.name = memberName;
    descriptor.isStatic = member->isStatic ? ZR_TRUE : ZR_FALSE;
    descriptor.isWritable = member->isConst ? ZR_FALSE : ZR_TRUE;
    descriptor.contractRole = member->contractRole;
    descriptor.modifierFlags = member->modifierFlags;
    descriptor.ownerTypeName =
            module_prototype_get_string_constant(state, entryFunction, member->ownerTypeNameStringIndex);
    descriptor.baseDefinitionOwnerTypeName =
            module_prototype_get_string_constant(state,
                                                 entryFunction,
                                                 member->baseDefinitionOwnerTypeNameStringIndex);
    descriptor.baseDefinitionName =
            module_prototype_get_string_constant(state, entryFunction, member->baseDefinitionNameStringIndex);
    descriptor.virtualSlotIndex = member->virtualSlotIndex;
    descriptor.interfaceContractSlot = member->interfaceContractSlot;
    descriptor.propertyIdentity = member->propertyIdentity;
    descriptor.accessorRole = member->accessorRole;
    descriptor.accessModifier = member->accessModifier;
    descriptor.getterAccessModifier = ZR_MEMBER_ACCESS_MODIFIER_UNAVAILABLE;
    descriptor.setterAccessModifier = ZR_MEMBER_ACCESS_MODIFIER_UNAVAILABLE;
    descriptor.initializerAccessModifier = ZR_MEMBER_ACCESS_MODIFIER_UNAVAILABLE;

    /* BUG: 属性访问器注册可因分配失败返回 false，但这里丢弃结果；之后继续
     * 发布成员与模块，调用方无法区分缺失的 property 描述符。 */
    if (member->accessorRole != 0u && function != ZR_NULL) {
        (void)module_prototype_add_property_accessor_descriptor(state,
                                                                prototype,
                                                                entryFunction,
                                                                memberName,
                                                                member,
                                                                function);
    }

    switch (member->memberType) {
        case ZR_AST_CONSTANT_STRUCT_FIELD:
        case ZR_AST_CONSTANT_CLASS_FIELD:
            descriptor.kind = descriptor.isStatic ? ZR_MEMBER_DESCRIPTOR_KIND_STATIC_MEMBER
                                                  : ZR_MEMBER_DESCRIPTOR_KIND_FIELD;
            break;
        case ZR_AST_CONSTANT_STRUCT_METHOD:
        case ZR_AST_CONSTANT_CLASS_METHOD:
            descriptor.kind = descriptor.isStatic ? ZR_MEMBER_DESCRIPTOR_KIND_STATIC_MEMBER
                                                  : ZR_MEMBER_DESCRIPTOR_KIND_METHOD;
            descriptor.methodFunction = function;
            descriptor.receiverEffect = member->isStatic
                                                ? ZR_MEMBER_RECEIVER_EFFECT_NONE
                                                : (member->isConst
                                                           ? ZR_MEMBER_RECEIVER_EFFECT_READONLY
                                                           : ZR_MEMBER_RECEIVER_EFFECT_MUTABLE);
            break;
        case ZR_AST_CONSTANT_PROPERTY_DECLARATION:
            descriptor.kind = ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY;
            descriptor.isWritable = ZR_FALSE;
            descriptor.accessorRole = 0u;
            descriptor.propertyValueTypeId =
                    ZR_COMPILED_PROPERTY_VALUE_TYPE_ID(member);
            descriptor.receiverEffect = member->isStatic
                                                ? ZR_MEMBER_RECEIVER_EFFECT_NONE
                                                : (member->isConst
                                                           ? ZR_MEMBER_RECEIVER_EFFECT_READONLY
                                                           : ZR_MEMBER_RECEIVER_EFFECT_MUTABLE);
            descriptor.referenceAccess =
                    ZR_COMPILED_PROPERTY_REFERENCE_ACCESS(member);
            descriptor.exportsWritableRef =
                    ZR_COMPILED_PROPERTY_EXPORTS_WRITABLE_REF(member)
                            ? ZR_TRUE
                            : ZR_FALSE;
            break;
        default:
            return;
    }

    /* BUG: 描述符扩容失败返回 false 未向原型物化入口传播；模块仍可被标为 READY。 */
    ZrCore_ObjectPrototype_AddMemberDescriptor(state, prototype, &descriptor);

    if (function != ZR_NULL && !descriptor.isStatic) {
        switch ((EZrMemberContractRole)member->contractRole) {
            case ZR_MEMBER_CONTRACT_ROLE_ITERABLE_INIT:
                prototype->iterableContract.iterInitFunction = function;
                break;
            case ZR_MEMBER_CONTRACT_ROLE_ITERATOR_MOVE_NEXT:
                prototype->iteratorContract.moveNextFunction = function;
                break;
            case ZR_MEMBER_CONTRACT_ROLE_ITERATOR_CURRENT_METHOD:
                prototype->iteratorContract.currentFunction = function;
                break;
            default:
                break;
        }
    } else if (!descriptor.isStatic &&
               member->contractRole == ZR_MEMBER_CONTRACT_ROLE_ITERATOR_CURRENT_FIELD) {
        prototype->iteratorContract.currentMemberName = memberName;
    }
}

/* 继承解析先用限定模块、本模块与全局域，最后扫描已加载模块公开导出。
 * TODO: 多个已加载模块若公开同名类型，最后一步取决于哈希桶顺序；核对编译器
 * 对无模块限定继承名的约束及合法导入路径，再决定是否要求唯一匹配。 */
static SZrObjectPrototype *find_prototype_by_name(SZrState *state,
                                                  struct SZrObjectModule *module,
                                                  SZrString *typeName) {
    const TZrChar *typeNameText;

    if (state == ZR_NULL || typeName == ZR_NULL) {
        return ZR_NULL;
    }

    typeNameText = ZrCore_String_GetNativeString(typeName);
    if (typeNameText != ZR_NULL && strchr(typeNameText, '.') != ZR_NULL) {
        SZrObjectPrototype *qualifiedPrototype = find_prototype_in_qualified_module(state, typeNameText);
        if (qualifiedPrototype != ZR_NULL) {
            return qualifiedPrototype;
        }
    }

    if (module != ZR_NULL) {
        const SZrTypeValue *exported = ZrCore_Module_GetProExport(state, module, typeName);
        if (exported != ZR_NULL && exported->type == ZR_VALUE_TYPE_OBJECT) {
            SZrObjectPrototype *proto = (SZrObjectPrototype *)ZR_CAST_OBJECT(state, exported->value.object);
            if (proto != ZR_NULL && proto->type != ZR_OBJECT_PROTOTYPE_TYPE_INVALID) {
                return proto;
            }
        }
    }

    {
        SZrObjectPrototype *globalPrototype = find_prototype_in_global_scope(state, typeName);
        if (globalPrototype != ZR_NULL) {
            return globalPrototype;
        }
    }

    {
        SZrObject *registry = zr_module_get_loaded_modules_registry(state);
        if (registry != ZR_NULL && registry->nodeMap.isValid && registry->nodeMap.buckets != ZR_NULL) {
            for (TZrSize i = 0; i < registry->nodeMap.capacity; i++) {
                SZrHashKeyValuePair *pair = registry->nodeMap.buckets[i];
                while (pair != ZR_NULL) {
                    if (pair->value.type == ZR_VALUE_TYPE_OBJECT) {
                        SZrObject *cachedObject = ZR_CAST_OBJECT(state, pair->value.value.object);
                        if (cachedObject != ZR_NULL &&
                            cachedObject->internalType == ZR_OBJECT_INTERNAL_TYPE_MODULE) {
                            struct SZrObjectModule *importedModule = (struct SZrObjectModule *)cachedObject;

                            if (importedModule == module) {
                                pair = pair->next;
                                continue;
                            }

                            {
                                const SZrTypeValue *importedExported =
                                        ZrCore_Module_GetPubExport(state, importedModule, typeName);
                                if (importedExported != ZR_NULL && importedExported->type == ZR_VALUE_TYPE_OBJECT) {
                                    SZrObjectPrototype *proto =
                                            (SZrObjectPrototype *)ZR_CAST_OBJECT(state, importedExported->value.object);
                                    if (proto != ZR_NULL && proto->type != ZR_OBJECT_PROTOTYPE_TYPE_INVALID) {
                                        return proto;
                                    }
                                }
                            }
                        }
                    }
                    pair = pair->next;
                }
            }
        }
    }

    return ZR_NULL;
}

/* 无显式基类的类/模块回退到各自内建原型。 */
static SZrString *module_prototype_default_builtin_super_name(SZrState *state, EZrObjectPrototypeType type) {
    if (state == ZR_NULL) {
        return ZR_NULL;
    }

    if (type == ZR_OBJECT_PROTOTYPE_TYPE_MODULE) {
        return ZrCore_String_Create(state, "zr.builtin.Module", strlen("zr.builtin.Module"));
    }
    if (type == ZR_OBJECT_PROTOTYPE_TYPE_CLASS) {
        return ZrCore_String_Create(state, "zr.builtin.Object", strlen("zr.builtin.Object"));
    }

    return ZR_NULL;
}

/* 同批原型在发布阶段已创建，继承关系优先引用本批对象。 */
static SZrObjectPrototype *find_local_created_prototype_by_name(SZrArray *prototypeInfos, SZrString *typeName) {
    if (prototypeInfos == ZR_NULL || typeName == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize i = 0; i < prototypeInfos->length; i++) {
        SZrPrototypeCreationInfo *protoInfo =
                (SZrPrototypeCreationInfo *)ZrCore_Array_Get(prototypeInfos, i);
        if (protoInfo == ZR_NULL || protoInfo->prototype == ZR_NULL || protoInfo->typeName == ZR_NULL) {
            continue;
        }

        if (ZrCore_String_Equal(protoInfo->typeName, typeName)) {
            return protoInfo->prototype;
        }
    }

    return ZR_NULL;
}

/* 闭合泛型缺少显式继承时可继承同名开放泛型的运行时原型。 */
static SZrString *module_prototype_extract_open_generic_base_name(SZrState *state, SZrString *typeName) {
    TZrNativeString typeNameText;
    TZrSize typeNameLength;
    const TZrChar *genericStart;

    if (state == ZR_NULL || typeName == ZR_NULL) {
        return ZR_NULL;
    }

    if (typeName->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
        typeNameText = (TZrNativeString)ZrCore_String_GetNativeStringShort(typeName);
        typeNameLength = typeName->shortStringLength;
    } else {
        typeNameText = (TZrNativeString)ZrCore_String_GetNativeString(typeName);
        typeNameLength = typeName->longStringLength;
    }

    if (typeNameText == ZR_NULL || typeNameLength == 0) {
        return ZR_NULL;
    }

    genericStart = (const TZrChar *)memchr(typeNameText, '<', typeNameLength);
    if (genericStart == ZR_NULL || genericStart == typeNameText) {
        return ZR_NULL;
    }

    return ZrCore_String_Create(state, typeNameText, (TZrSize)(genericStart - typeNameText));
}

/* 仅在无其他父类的相同原型种类上建立开放泛型继承。 */
static void module_prototype_attach_open_generic_super(SZrState *state,
                                                       struct SZrObjectModule *module,
                                                       SZrPrototypeCreationInfo *protoInfo,
                                                       SZrArray *prototypeInfos) {
    SZrString *openGenericBaseName;
    SZrObjectPrototype *superPrototype;

    if (state == ZR_NULL || protoInfo == ZR_NULL || protoInfo->prototype == ZR_NULL || protoInfo->typeName == ZR_NULL ||
        protoInfo->inheritTypeNames.length > 0 || protoInfo->prototype->superPrototype != ZR_NULL) {
        return;
    }

    openGenericBaseName = module_prototype_extract_open_generic_base_name(state, protoInfo->typeName);
    if (openGenericBaseName == ZR_NULL || ZrCore_String_Equal(openGenericBaseName, protoInfo->typeName)) {
        return;
    }

    superPrototype = find_local_created_prototype_by_name(prototypeInfos, openGenericBaseName);
    if (superPrototype == ZR_NULL) {
        superPrototype = find_prototype_by_name(state, module, openGenericBaseName);
    }

    if (superPrototype == ZR_NULL || superPrototype == protoInfo->prototype ||
        superPrototype->type != protoInfo->prototypeType) {
        return;
    }

    ZrCore_ObjectPrototype_SetSuper(state, protoInfo->prototype, superPrototype);
}

/* 从装饰器对象读取可选文本元数据；缺字段不阻止原型主体物化。 */
static TZrBool module_prototype_read_metadata_string_field(SZrState *state,
                                                           const SZrTypeValue *metadataValue,
                                                           const TZrChar *fieldName,
                                                           const TZrChar **outText) {
    SZrObject *metadataObject;
    SZrString *fieldNameString;
    SZrTypeValue key;
    const SZrTypeValue *fieldValue;

    if (outText != ZR_NULL) {
        *outText = ZR_NULL;
    }

    if (state == ZR_NULL || metadataValue == ZR_NULL || fieldName == ZR_NULL || outText == ZR_NULL ||
        metadataValue->type != ZR_VALUE_TYPE_OBJECT || metadataValue->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    metadataObject = ZR_CAST_OBJECT(state, metadataValue->value.object);
    if (metadataObject == ZR_NULL) {
        return ZR_FALSE;
    }

    fieldNameString = ZrCore_String_CreateFromNative(state, (TZrNativeString)fieldName);
    if (fieldNameString == ZR_NULL) {
        return ZR_FALSE;
    }

    zr_module_init_string_key(state, &key, fieldNameString);
    fieldValue = ZrCore_Object_GetValue(state, metadataObject, &key);
    if (fieldValue == ZR_NULL || fieldValue->type != ZR_VALUE_TYPE_STRING || fieldValue->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    *outText = ZrCore_String_GetNativeString(ZR_CAST_STRING(state, fieldValue->value.object));
    return *outText != ZR_NULL;
}

/* 将装饰器事实复制为原型持有的隐藏字符串供运行时查询。 */
static void module_prototype_set_hidden_string_metadata(SZrState *state,
                                                        SZrObjectPrototype *prototype,
                                                        const TZrChar *fieldName,
                                                        const TZrChar *value) {
    SZrString *fieldNameString;
    SZrString *valueString;
    SZrTypeValue key;
    SZrTypeValue fieldValue;

    if (state == ZR_NULL || prototype == ZR_NULL || fieldName == ZR_NULL || value == ZR_NULL) {
        return;
    }

    fieldNameString = ZrCore_String_CreateFromNative(state, (TZrNativeString)fieldName);
    valueString = ZrCore_String_CreateFromNative(state, (TZrNativeString)value);
    if (fieldNameString == ZR_NULL || valueString == ZR_NULL) {
        return;
    }

    zr_module_init_string_key(state, &key, fieldNameString);
    ZrCore_Value_InitAsRawObject(state, &fieldValue, ZR_CAST_RAW_OBJECT_AS_SUPER(valueString));
    fieldValue.type = ZR_VALUE_TYPE_STRING;
    ZrCore_Object_SetValue(state, &prototype->super, &key, &fieldValue);
}

/* 在元数据对象内借用字段值，不转移所有权。 */
static const SZrTypeValue *module_prototype_get_object_field_value(SZrState *state,
                                                                   SZrObject *object,
                                                                   SZrString *fieldName) {
    SZrTypeValue key;

    if (state == ZR_NULL || object == ZR_NULL || fieldName == ZR_NULL) {
        return ZR_NULL;
    }

    zr_module_init_string_key(state, &key, fieldName);
    return ZrCore_Object_GetValue(state, object, &key);
}

/* 装饰器 metadata 对象与具体字段名之间的受检访问入口。 */
static const SZrTypeValue *module_prototype_get_metadata_field_value(SZrState *state,
                                                                     const SZrTypeValue *metadataValue,
                                                                     const TZrChar *fieldName) {
    SZrObject *metadataObject;
    SZrString *fieldNameString;

    if (state == ZR_NULL || metadataValue == ZR_NULL || fieldName == ZR_NULL ||
        metadataValue->type != ZR_VALUE_TYPE_OBJECT || metadataValue->value.object == ZR_NULL) {
        return ZR_NULL;
    }

    metadataObject = ZR_CAST_OBJECT(state, metadataValue->value.object);
    fieldNameString = ZrCore_String_CreateFromNative(state, (TZrNativeString)fieldName);
    if (metadataObject == ZR_NULL || fieldNameString == ZR_NULL) {
        return ZR_NULL;
    }

    return module_prototype_get_object_field_value(state, metadataObject, fieldNameString);
}

/* 枚举底层类型信息由装饰器写入原型隐藏字段，供反射/值转换使用。 */
static void module_prototype_attach_enum_hidden_metadata(SZrState *state,
                                                         SZrObjectPrototype *prototype,
                                                         const SZrPrototypeCreationInfo *protoInfo) {
    const TZrChar *enumValueTypeName = ZR_NULL;

    if (state == ZR_NULL || prototype == ZR_NULL || protoInfo == ZR_NULL ||
        protoInfo->prototypeType != ZR_OBJECT_PROTOTYPE_TYPE_ENUM || !protoInfo->hasDecoratorMetadata) {
        return;
    }

    if (module_prototype_read_metadata_string_field(state,
                                                    &protoInfo->decoratorMetadataValue,
                                                    kModulePrototypeEnumValueTypeFieldName,
                                                    &enumValueTypeName) &&
        enumValueTypeName != ZR_NULL) {
        module_prototype_set_hidden_string_metadata(state,
                                                    prototype,
                                                    kModulePrototypeEnumValueTypeFieldName,
                                                    enumValueTypeName);
    }
}

/* 枚举成员的标量值来自装饰器映射，返回值借用该映射对象。 */
static const SZrTypeValue *module_prototype_get_enum_member_scalar_value(SZrState *state,
                                                                         const SZrPrototypeCreationInfo *protoInfo,
                                                                         SZrString *memberName) {
    const SZrTypeValue *membersValue;
    SZrObject *membersObject;

    if (state == ZR_NULL || protoInfo == ZR_NULL || memberName == ZR_NULL || !protoInfo->hasDecoratorMetadata) {
        return ZR_NULL;
    }

    membersValue = module_prototype_get_metadata_field_value(state,
                                                             &protoInfo->decoratorMetadataValue,
                                                             kModulePrototypeEnumMembersFieldName);
    if (membersValue == ZR_NULL || membersValue->type != ZR_VALUE_TYPE_OBJECT || membersValue->value.object == ZR_NULL) {
        return ZR_NULL;
    }

    membersObject = ZR_CAST_OBJECT(state, membersValue->value.object);
    if (membersObject == ZR_NULL) {
        return ZR_NULL;
    }

    return module_prototype_get_object_field_value(state, membersObject, memberName);
}

/* 将 enum 实例和原型的反射字段经对象写入接口安装，沿用其 GC 屏障。 */
static TZrBool module_prototype_set_object_field_string(SZrState *state,
                                                        SZrObject *object,
                                                        SZrString *fieldName,
                                                        const SZrTypeValue *fieldValue) {
    SZrTypeValue key;

    if (state == ZR_NULL || object == ZR_NULL || fieldName == ZR_NULL || fieldValue == ZR_NULL) {
        return ZR_FALSE;
    }

    zr_module_init_string_key(state, &key, fieldName);
    ZrCore_Object_SetValue(state, object, &key, fieldValue);
    return ZR_TRUE;
}

/* 为静态枚举成员建立携带 name/value 的实例并挂在枚举原型上。 */
static TZrBool module_prototype_add_enum_member_instance(SZrState *state,
                                                         SZrObjectPrototype *prototype,
                                                         SZrString *memberName,
                                                         const SZrTypeValue *underlyingValue) {
    SZrObject *enumObject;
    SZrString *valueFieldName;
    SZrString *nameFieldName;
    SZrTypeValue enumObjectValue;
    SZrTypeValue nameValue;
    const SZrTypeValue *sameMember;

    if (state == ZR_NULL || prototype == ZR_NULL || memberName == ZR_NULL || underlyingValue == ZR_NULL) {
        return ZR_FALSE;
    }

    /* Enum values are compared by identity, so members with the same value are one object. */
    sameMember = execution_find_enum_member(state, prototype, underlyingValue);
    if (sameMember != ZR_NULL) {
        enumObjectValue = *sameMember;
        return module_prototype_set_object_field_string(state, &prototype->super, memberName, &enumObjectValue);
    }

    enumObject = ZrCore_Object_New(state, prototype);
    if (enumObject == ZR_NULL) {
        return ZR_FALSE;
    }
    ZrCore_Object_Init(state, enumObject);

    valueFieldName = ZrCore_String_CreateFromNative(state, (TZrNativeString)kModulePrototypeEnumValueFieldName);
    nameFieldName = ZrCore_String_CreateFromNative(state, (TZrNativeString)kModulePrototypeEnumNameFieldName);
    if (valueFieldName == ZR_NULL || nameFieldName == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!module_prototype_set_object_field_string(state, enumObject, valueFieldName, underlyingValue)) {
        return ZR_FALSE;
    }

    ZrCore_Value_InitAsRawObject(state, &nameValue, ZR_CAST_RAW_OBJECT_AS_SUPER(memberName));
    nameValue.type = ZR_VALUE_TYPE_STRING;
    if (!module_prototype_set_object_field_string(state, enumObject, nameFieldName, &nameValue)) {
        return ZR_FALSE;
    }

    zr_module_init_object_value(state, &enumObjectValue, ZR_CAST_RAW_OBJECT_AS_SUPER(enumObject));
    return module_prototype_set_object_field_string(state, &prototype->super, memberName, &enumObjectValue);
}

/* FFI 包装类型的装饰器字段在原型创建时投影为运行时隐藏字段。 */
static void module_prototype_attach_ffi_wrapper_hidden_metadata(SZrState *state,
                                                                SZrObjectPrototype *prototype,
                                                                const SZrPrototypeCreationInfo *protoInfo) {
    if (state == ZR_NULL || prototype == ZR_NULL || protoInfo == ZR_NULL || !protoInfo->hasDecoratorMetadata) {
        return;
    }

    for (TZrSize index = 0; index < ZR_ARRAY_COUNT(kModulePrototypeFfiMetadataFieldMappings); index++) {
        const SZrPrototypeMetadataFieldMapping *mapping = &kModulePrototypeFfiMetadataFieldMappings[index];
        const TZrChar *fieldValue = ZR_NULL;

        if (mapping->metadataFieldName == ZR_NULL || mapping->hiddenFieldName == ZR_NULL) {
            continue;
        }

        if (module_prototype_read_metadata_string_field(state,
                                                        &protoInfo->decoratorMetadataValue,
                                                        mapping->metadataFieldName,
                                                        &fieldValue) &&
            fieldValue != ZR_NULL) {
            module_prototype_set_hidden_string_metadata(state, prototype, mapping->hiddenFieldName, fieldValue);
        }
    }
}

/* 动态原型原生入口：验证栈参数后创建并按访问级别导出，失败返回 null 值。
 * TODO: 首方生产代码未发现注册/调用该入口；核对嵌入 API 是否仍依赖此旧路径。 */
TZrInt64 ZrCore_PrototypeNativeFunction_Create(SZrState *state) {
    TZrStackValuePointer functionBase;
    TZrStackValuePointer argBase;
    SZrTypeValue *moduleValue;
    SZrObject *moduleObject;
    struct SZrObjectModule *module;
    SZrTypeValue *typeNameValue;
    SZrString *typeName;
    SZrTypeValue *typeValue;
    EZrObjectPrototypeType prototypeType;
    SZrTypeValue *accessModifierValue;
    EZrAccessModifier accessModifier;
    SZrObjectPrototype *prototype;
    SZrTypeValue prototypeValue;
    SZrTypeValue *result;

    if (state == ZR_NULL || state->callInfoList == ZR_NULL) {
        return 0;
    }

    functionBase = state->callInfoList->functionBase.valuePointer;
    argBase = functionBase + 1;
/* 所有原生返回路径都恢复同一结果槽宽度。 */
#define ZR_RETURN_CREATE_PROTOTYPE_RESULT() \
    do {                                    \
        state->stackTop.valuePointer = functionBase + 1; \
        return 1;                           \
    } while (0)

    if (state->stackTop.valuePointer <= argBase + 3) {
        ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(functionBase));
        ZR_RETURN_CREATE_PROTOTYPE_RESULT();
    }

    moduleValue = ZrCore_Stack_GetValue(argBase);
    if (moduleValue->type != ZR_VALUE_TYPE_OBJECT) {
        ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(functionBase));
        ZR_RETURN_CREATE_PROTOTYPE_RESULT();
    }

    moduleObject = ZR_CAST_OBJECT(state, moduleValue->value.object);
    if (moduleObject == ZR_NULL || moduleObject->internalType != ZR_OBJECT_INTERNAL_TYPE_MODULE) {
        ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(functionBase));
        ZR_RETURN_CREATE_PROTOTYPE_RESULT();
    }
    module = (struct SZrObjectModule *)moduleObject;

    typeNameValue = ZrCore_Stack_GetValue(argBase + 1);
    if (typeNameValue->type != ZR_VALUE_TYPE_STRING) {
        ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(functionBase));
        ZR_RETURN_CREATE_PROTOTYPE_RESULT();
    }

    typeName = ZR_CAST_STRING(state, typeNameValue->value.object);
    if (typeName == ZR_NULL) {
        ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(functionBase));
        ZR_RETURN_CREATE_PROTOTYPE_RESULT();
    }

    typeValue = ZrCore_Stack_GetValue(argBase + 2);
    if (!ZR_VALUE_IS_TYPE_INT(typeValue->type)) {
        ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(functionBase));
        ZR_RETURN_CREATE_PROTOTYPE_RESULT();
    }

    prototypeType = (EZrObjectPrototypeType)typeValue->value.nativeObject.nativeUInt64;
    if (prototypeType != ZR_OBJECT_PROTOTYPE_TYPE_STRUCT && prototypeType != ZR_OBJECT_PROTOTYPE_TYPE_CLASS) {
        ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(functionBase));
        ZR_RETURN_CREATE_PROTOTYPE_RESULT();
    }

    accessModifierValue = ZrCore_Stack_GetValue(argBase + 3);
    if (!ZR_VALUE_IS_TYPE_INT(accessModifierValue->type)) {
        ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(functionBase));
        ZR_RETURN_CREATE_PROTOTYPE_RESULT();
    }
    accessModifier = (EZrAccessModifier)accessModifierValue->value.nativeObject.nativeUInt64;

    prototype = ZR_NULL;
    if (prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT) {
        prototype = (SZrObjectPrototype *)ZrCore_StructPrototype_New(state, typeName);
    } else {
        prototype = ZrCore_ObjectPrototype_New(state, typeName, prototypeType);
    }

    if (prototype == ZR_NULL) {
        ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(functionBase));
        ZR_RETURN_CREATE_PROTOTYPE_RESULT();
    }

    zr_module_init_object_value(state, &prototypeValue, ZR_CAST_RAW_OBJECT_AS_SUPER(prototype));
    if (accessModifier == ZR_ACCESS_CONSTANT_PUBLIC) {
        ZrCore_Module_AddPubExport(state, module, typeName, &prototypeValue);
    } else if (accessModifier == ZR_ACCESS_CONSTANT_PROTECTED) {
        ZrCore_Module_AddProExport(state, module, typeName, &prototypeValue);
    }

    result = ZrCore_Stack_GetValue(functionBase);
    ZrCore_Value_Copy(state, result, &prototypeValue);

    ZR_RETURN_CREATE_PROTOTYPE_RESULT();
#undef ZR_RETURN_CREATE_PROTOTYPE_RESULT
}

/* 从编译 blob 恢复一个原型的稳定身份与成员切片；members 只借用 entry blob。 */
static TZrBool parse_compiled_prototype_info(SZrState *state,
                                             SZrFunction *entryFunction,
                                             const TZrByte *serializedData,
                                             TZrSize dataSize,
                                             SZrPrototypeCreationInfo *protoInfo) {
    const SZrCompiledPrototypeInfo *protoInfoHeader;
    TZrUInt32 nameStringIndex;
    TZrUInt32 type;
    TZrUInt32 accessModifier;
    TZrUInt32 inheritsCount;
    TZrUInt32 membersCount;
    TZrUInt32 decoratorsCount;
    TZrSize expectedSize;
    const SZrTypeValue *nameConstant;

    if (state == ZR_NULL || entryFunction == ZR_NULL || serializedData == ZR_NULL ||
        dataSize < sizeof(SZrCompiledPrototypeInfo) || protoInfo == ZR_NULL) {
        return ZR_FALSE;
    }

    protoInfoHeader = (const SZrCompiledPrototypeInfo *)serializedData;
    nameStringIndex = protoInfoHeader->nameStringIndex;
    type = protoInfoHeader->type;
    accessModifier = protoInfoHeader->accessModifier;
    inheritsCount = protoInfoHeader->inheritsCount;
    membersCount = protoInfoHeader->membersCount;
    decoratorsCount = protoInfoHeader->decoratorsCount;

    /* TODO: 三个工件计数参与字节数乘加；32 位 size_t 下回绕会绕过长度门禁。
     * 核对 32 位目标并补逐项 checked arithmetic 与畸形 blob 用例。 */
    expectedSize =
            sizeof(SZrCompiledPrototypeInfo) + inheritsCount * sizeof(TZrUInt32) +
            decoratorsCount * sizeof(TZrUInt32) +
            membersCount * sizeof(SZrCompiledMemberInfo);
    if (dataSize < expectedSize) {
        return ZR_FALSE;
    }

    if (nameStringIndex >= entryFunction->constantValueLength) {
        return ZR_FALSE;
    }
    nameConstant = &entryFunction->constantValueList[nameStringIndex];
    if (nameConstant->type != ZR_VALUE_TYPE_STRING) {
        return ZR_FALSE;
    }

    protoInfo->typeName = ZR_CAST_STRING(state, nameConstant->value.object);
    if (protoInfo->typeName == ZR_NULL) {
        return ZR_FALSE;
    }

    protoInfo->prototypeType = (EZrObjectPrototypeType)type;
    protoInfo->accessModifier = (EZrAccessModifier)accessModifier;
    protoInfo->protocolMask = protoInfoHeader->protocolMask;
    protoInfo->modifierFlags = protoInfoHeader->modifierFlags;
    protoInfo->nextVirtualSlotIndex = protoInfoHeader->nextVirtualSlotIndex;
    protoInfo->nextPropertyIdentity = protoInfoHeader->nextPropertyIdentity;
    protoInfo->layoutByteSize = protoInfoHeader->layoutByteSize;
    protoInfo->layoutByteAlign = protoInfoHeader->layoutByteAlign;
    protoInfo->hasDecoratorMetadata = ZR_FALSE;
    ZrCore_Value_ResetAsNull(&protoInfo->decoratorMetadataValue);
    protoInfo->prototype = ZR_NULL;
    protoInfo->membersCount = membersCount;
    protoInfo->needsPostCreateSetup = ZR_FALSE;

    if (protoInfoHeader->hasDecoratorMetadata &&
        protoInfoHeader->decoratorMetadataConstantIndex < entryFunction->constantValueLength) {
        protoInfo->decoratorMetadataValue =
                entryFunction->constantValueList[protoInfoHeader->decoratorMetadataConstantIndex];
        protoInfo->hasDecoratorMetadata = ZR_TRUE;
    }

    ZrCore_Array_Init(state, &protoInfo->inheritTypeNames, sizeof(SZrString *), inheritsCount);

    {
        const TZrUInt32 *inheritIndices =
                (const TZrUInt32 *)(serializedData + sizeof(SZrCompiledPrototypeInfo));
        for (TZrUInt32 i = 0; i < inheritsCount; i++) {
            TZrUInt32 inheritStringIndex = inheritIndices[i];
            if (inheritStringIndex > 0 && inheritStringIndex < entryFunction->constantValueLength) {
                const SZrTypeValue *inheritConstant = &entryFunction->constantValueList[inheritStringIndex];
                if (inheritConstant->type == ZR_VALUE_TYPE_STRING) {
                    SZrString *inheritTypeName = ZR_CAST_STRING(state, inheritConstant->value.object);
                    if (inheritTypeName != ZR_NULL) {
                        ZrCore_Array_Push(state, &protoInfo->inheritTypeNames, &inheritTypeName);
                    }
                }
            }
        }
    }

    protoInfo->members =
            (const SZrCompiledMemberInfo *)(serializedData + sizeof(SZrCompiledPrototypeInfo) +
                                            inheritsCount * sizeof(TZrUInt32) +
                                            decoratorsCount * sizeof(TZrUInt32));

    return ZR_TRUE;
}

/* 两阶段物化：先发布全部原型身份，再补继承、成员和接口表以支持同批互引。 */
TZrSize ZrCore_Module_CreatePrototypesFromData(SZrState *state,
                                               struct SZrObjectModule *module,
                                               SZrFunction *entryFunction) {
    TZrUInt32 prototypeCount;
    SZrArray prototypeInfos;
    TZrSize createdCount;
    const TZrByte *prototypeData;
    TZrSize remainingDataSize;
    const TZrByte *currentPos;

    if (state == ZR_NULL || entryFunction == ZR_NULL) {
        return 0;
    }

    if (entryFunction->prototypeData == ZR_NULL || entryFunction->prototypeDataLength == 0 ||
        entryFunction->prototypeCount == 0) {
        return 0;
    }

    if (entryFunction->constantValueList == ZR_NULL || entryFunction->constantValueLength == 0) {
        return 0;
    }

    prototypeCount = entryFunction->prototypeCount;
    if (!ensure_prototype_instance_storage(state, entryFunction)) {
        return 0;
    }

    ZrCore_Array_Init(state, &prototypeInfos, sizeof(SZrPrototypeCreationInfo), prototypeCount);
    createdCount = 0;

    /* TODO: 标准 .zro 读取端保证 blob 至少含计数头，但本公开入口只检查非零长度；
     * 核对直接 C 调用的构造前提，并在允许伪造 Function 时补最小长度防护。 */
    prototypeData = entryFunction->prototypeData + sizeof(TZrUInt32);
    remainingDataSize = entryFunction->prototypeDataLength - sizeof(TZrUInt32);
    currentPos = prototypeData;

    for (TZrUInt32 i = 0; i < prototypeCount; i++) {
        if (remainingDataSize < sizeof(SZrCompiledPrototypeInfo)) {
            break;
        }

        {
            const SZrCompiledPrototypeInfo *protoInfo = (const SZrCompiledPrototypeInfo *)currentPos;
            TZrUInt32 inheritsCount = protoInfo->inheritsCount;
            TZrUInt32 membersCount = protoInfo->membersCount;
            /* TODO: 这里再次由工件计数计算游标步长；32 位 size_t 回绕后
             * remainingDataSize 检查可能接受越界成员。与单记录解析共查。 */
            TZrSize inheritArraySize = inheritsCount * sizeof(TZrUInt32);
            TZrSize decoratorArraySize = protoInfo->decoratorsCount * sizeof(TZrUInt32);
            TZrSize membersArraySize = membersCount * sizeof(SZrCompiledMemberInfo);
            TZrSize currentPrototypeSize =
                    sizeof(SZrCompiledPrototypeInfo) + inheritArraySize + decoratorArraySize + membersArraySize;

            if (remainingDataSize < currentPrototypeSize) {
                break;
            }

            {
                SZrPrototypeCreationInfo protoInfoData;
                protoInfoData.prototype = ZR_NULL;
                protoInfoData.typeName = ZR_NULL;
                protoInfoData.prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_INVALID;
                protoInfoData.accessModifier = ZR_ACCESS_CONSTANT_PRIVATE;
                protoInfoData.protocolMask = 0;
                protoInfoData.modifierFlags = 0;
                protoInfoData.nextVirtualSlotIndex = 0;
                protoInfoData.nextPropertyIdentity = 0;
                protoInfoData.layoutByteSize = 0;
                protoInfoData.layoutByteAlign = 0;
                protoInfoData.hasDecoratorMetadata = ZR_FALSE;
                ZrCore_Value_ResetAsNull(&protoInfoData.decoratorMetadataValue);
                ZrCore_Array_Construct(&protoInfoData.inheritTypeNames);
                protoInfoData.members = ZR_NULL;
                protoInfoData.membersCount = 0;

                if (parse_compiled_prototype_info(
                            state, entryFunction, currentPos, currentPrototypeSize, &protoInfoData)) {
                    if ((protoInfoData.modifierFlags &
                         ZR_TYPE_MODIFIER_FLAG_IMPORTED_LAYOUT_ONLY) != 0u) {
                        SZrObjectPrototype *providerPrototype =
                                entryFunction->prototypeInstances[i];

                        if (providerPrototype == ZR_NULL &&
                            protoInfoData.typeName != ZR_NULL) {
                            SZrString *openGenericBaseName;

                            providerPrototype = find_prototype_by_name(
                                    state, module, protoInfoData.typeName);
                            if (providerPrototype == ZR_NULL) {
                                openGenericBaseName =
                                        module_prototype_extract_open_generic_base_name(
                                                state, protoInfoData.typeName);
                                if (openGenericBaseName != ZR_NULL) {
                                    providerPrototype = find_prototype_by_name(
                                            state, module, openGenericBaseName);
                                }
                            }
                            if (providerPrototype != ZR_NULL &&
                                providerPrototype->type ==
                                        protoInfoData.prototypeType) {
                                entryFunction->prototypeInstances[i] =
                                        providerPrototype;
                            }
                        }
                        ZrCore_Array_Free(
                                state, &protoInfoData.inheritTypeNames);
                    } else if (protoInfoData.typeName != ZR_NULL &&
                        protoInfoData.prototypeType != ZR_OBJECT_PROTOTYPE_TYPE_INVALID) {
                        TZrBool prototypeWasCreated = ZR_FALSE;
                        SZrObjectPrototype *prototype = entryFunction->prototypeInstances[i];
                        if (prototype == ZR_NULL) {
                            if (protoInfoData.prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT) {
                                prototype =
                                        (SZrObjectPrototype *)ZrCore_StructPrototype_New(state, protoInfoData.typeName);
                            } else if (protoInfoData.prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_CLASS ||
                                       protoInfoData.prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_ENUM ||
                                       protoInfoData.prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_UNION ||
                                       protoInfoData.prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE) {
                                prototype = ZrCore_ObjectPrototype_New(state,
                                                                       protoInfoData.typeName,
                                                                       protoInfoData.prototypeType);
                                if (protoInfoData.prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_CLASS) {
                                    ZrCore_ObjectPrototype_InitMetaTable(state, prototype);
                                }
                            }
                            if (prototype != ZR_NULL) {
                                entryFunction->prototypeInstances[i] = prototype;
                                prototypeWasCreated = ZR_TRUE;
                            }
                        }

                        if (prototype != ZR_NULL) {
                            SZrTypeValue prototypeValue;
                            protoInfoData.prototype = prototype;
                            protoInfoData.needsPostCreateSetup = prototypeWasCreated;
                            prototype->modifierFlags = protoInfoData.modifierFlags;
                            prototype->nextVirtualSlotIndex = protoInfoData.nextVirtualSlotIndex;
                            prototype->nextPropertyIdentity = protoInfoData.nextPropertyIdentity;
                            prototype->layoutByteSize = protoInfoData.layoutByteSize;
                            prototype->layoutByteAlign = protoInfoData.layoutByteAlign;
                            ZrCore_Reflection_AttachPrototypeRuntimeMetadata(state, prototype, module, entryFunction);
                            module_prototype_attach_ffi_wrapper_hidden_metadata(state, prototype, &protoInfoData);
                            module_prototype_attach_enum_hidden_metadata(state, prototype, &protoInfoData);

                            zr_module_init_object_value(
                                    state, &prototypeValue, ZR_CAST_RAW_OBJECT_AS_SUPER(prototype));
                            if (module != ZR_NULL) {
                                if (protoInfoData.accessModifier == ZR_ACCESS_CONSTANT_PUBLIC) {
                                    ZrCore_Module_AddPubExport(state, module, protoInfoData.typeName, &prototypeValue);
                                } else if (protoInfoData.accessModifier == ZR_ACCESS_CONSTANT_PROTECTED) {
                                    ZrCore_Module_AddProExport(state, module, protoInfoData.typeName, &prototypeValue);
                                }
                            }
                            register_prototype_in_global_scope(state, protoInfoData.typeName, &prototypeValue);
                            ZrCore_Array_Push(state, &prototypeInfos, &protoInfoData);

                            if (prototypeWasCreated) {
                                createdCount++;
                            }
                        } else {
                            ZrCore_Array_Free(state, &protoInfoData.inheritTypeNames);
                        }
                    } else {
                        ZrCore_Array_Free(state, &protoInfoData.inheritTypeNames);
                    }
                }
            }

            currentPos += currentPrototypeSize;
            remainingDataSize -= currentPrototypeSize;
        }
    }

    for (TZrSize i = 0; i < prototypeInfos.length; i++) {
        SZrPrototypeCreationInfo *protoInfo = (SZrPrototypeCreationInfo *)ZrCore_Array_Get(&prototypeInfos, i);
        if (protoInfo == ZR_NULL || protoInfo->prototype == ZR_NULL) {
            continue;
        }

        module_prototype_attach_open_generic_super(state, module, protoInfo, &prototypeInfos);

        if (!protoInfo->needsPostCreateSetup) {
            ZrCore_Array_Free(state, &protoInfo->inheritTypeNames);
            continue;
        }

        for (TZrSize inheritIndex = 0u; inheritIndex < protoInfo->inheritTypeNames.length; ++inheritIndex) {
            SZrString **inheritTypeNamePtr = (SZrString **)ZrCore_Array_Get(&protoInfo->inheritTypeNames, inheritIndex);
            if (inheritTypeNamePtr != ZR_NULL && *inheritTypeNamePtr != ZR_NULL) {
                SZrObjectPrototype *superPrototype =
                        find_local_created_prototype_by_name(&prototypeInfos, *inheritTypeNamePtr);
                if (superPrototype == ZR_NULL) {
                    superPrototype = find_prototype_by_name(state, module, *inheritTypeNamePtr);
                }
                if (superPrototype != ZR_NULL &&
                    (superPrototype->type != ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE ||
                     protoInfo->prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE)) {
                    ZrCore_ObjectPrototype_SetSuper(state, protoInfo->prototype, superPrototype);
                    break;
                }
            }
        }
        if (protoInfo->prototype->superPrototype == ZR_NULL) {
            SZrString *defaultSuperName =
                    module_prototype_default_builtin_super_name(state, protoInfo->prototypeType);
            if (defaultSuperName != ZR_NULL) {
                SZrObjectPrototype *defaultSuperPrototype = find_prototype_by_name(state, module, defaultSuperName);
                if (defaultSuperPrototype != ZR_NULL && defaultSuperPrototype != protoInfo->prototype) {
                    ZrCore_ObjectPrototype_SetSuper(state, protoInfo->prototype, defaultSuperPrototype);
                }
            }
        }

        module_prototype_apply_protocol_mask(protoInfo->prototype, protoInfo->protocolMask);

        if (protoInfo->members != ZR_NULL && entryFunction->constantValueList != ZR_NULL) {
            for (TZrUInt32 memberIndex = 0; memberIndex < protoInfo->membersCount; memberIndex++) {
                const SZrCompiledMemberInfo *member = &protoInfo->members[memberIndex];
                if (member == ZR_NULL || member->nameStringIndex >= entryFunction->constantValueLength) {
                    continue;
                }

                {
                    const SZrTypeValue *nameConstant = &entryFunction->constantValueList[member->nameStringIndex];
                    if (nameConstant->type != ZR_VALUE_TYPE_STRING) {
                        continue;
                    }

                    {
                        SZrString *memberName = ZR_CAST_STRING(state, nameConstant->value.object);
                        if (memberName == ZR_NULL) {
                            continue;
                        }

                        if (member->memberType == ZR_AST_CONSTANT_STRUCT_FIELD ||
                            member->memberType == ZR_AST_CONSTANT_CLASS_FIELD) {
                            if (protoInfo->prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_ENUM &&
                                member->isStatic) {
                                const SZrTypeValue *enumScalarValue =
                                        module_prototype_get_enum_member_scalar_value(state, protoInfo, memberName);

                                module_prototype_add_runtime_descriptor(state,
                                                                        protoInfo->prototype,
                                                                        entryFunction,
                                                                        memberName,
                                                                        member,
                                                                        ZR_NULL);
                                if (enumScalarValue != ZR_NULL) {
                                    module_prototype_add_enum_member_instance(state,
                                                                              protoInfo->prototype,
                                                                              memberName,
                                                                              enumScalarValue);
                                }
                                continue;
                            }

                            module_prototype_add_runtime_descriptor(state,
                                                                    protoInfo->prototype,
                                                                    entryFunction,
                                                                    memberName,
                                                                    member,
                                                                    ZR_NULL);
                            if (protoInfo->prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT &&
                                member->memberType == ZR_AST_CONSTANT_STRUCT_FIELD && !member->isStatic) {
                                ZrCore_StructPrototype_AddField(state,
                                                                (SZrStructPrototype *)protoInfo->prototype,
                                                                memberName,
                                                                member->fieldOffset);
                            }

                            if (member->ownershipQualifier != 0) {
                                ZrCore_ObjectPrototype_AddManagedField(state,
                                                                       protoInfo->prototype,
                                                                       memberName,
                                                                       member->fieldOffset,
                                                                       member->fieldSize,
                                                                       member->ownershipQualifier,
                                                                       member->callsClose ? ZR_TRUE : ZR_FALSE,
                                                                       member->callsDestructor ? ZR_TRUE : ZR_FALSE,
                                                                       member->declarationOrder);
                            }
                            continue;
                        }

                        /* Interface declarations have no function constant, but their
                         * contract still needs a runtime descriptor.  Materialize the
                         * descriptor with a null target; implementations carry the
                         * same stable interface slot and are selected by the binding
                         * contract at the call site. */
                        if (protoInfo->prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE &&
                            (member->memberType == ZR_AST_CONSTANT_CLASS_METHOD ||
                             member->memberType == ZR_AST_CONSTANT_STRUCT_METHOD ||
                             member->memberType == ZR_AST_CONSTANT_CLASS_META_FUNCTION ||
                             member->memberType == ZR_AST_CONSTANT_STRUCT_META_FUNCTION)) {
                            module_prototype_add_runtime_descriptor(state,
                                                                    protoInfo->prototype,
                                                                    entryFunction,
                                                                    memberName,
                                                                    member,
                                                                    ZR_NULL);
                            continue;
                        }

                        if ((member->memberType == ZR_AST_CONSTANT_CLASS_METHOD ||
                             member->memberType == ZR_AST_CONSTANT_STRUCT_METHOD ||
                             member->memberType == ZR_AST_CONSTANT_CLASS_META_FUNCTION ||
                             member->memberType == ZR_AST_CONSTANT_STRUCT_META_FUNCTION) &&
                            member->functionConstantIndex < entryFunction->constantValueLength) {
                            const SZrTypeValue *functionConstant =
                                    &entryFunction->constantValueList[member->functionConstantIndex];
                            SZrFunction *function = get_function_from_constant(state, functionConstant);
                            if (function == ZR_NULL) {
                                continue;
                            }

                            module_prototype_add_overload(state, protoInfo, entryFunction, member, memberName,
                                                          functionConstant);
                            if (member->isMetaMethod) {
                                ZrCore_ObjectPrototype_AddMeta(
                                        state, protoInfo->prototype, (EZrMetaType)member->metaType, function);
                                if (member->metaType == ZR_META_GET_ITEM) {
                                    protoInfo->prototype->indexContract.getByIndexFunction = function;
                                } else if (member->metaType == ZR_META_SET_ITEM) {
                                    protoInfo->prototype->indexContract.setByIndexFunction = function;
                                }
                                if (member->metaType == ZR_META_CONSTRUCTOR) {
                                    SZrString *constructorName =
                                            ZrCore_String_CreateFromNative(state, "__constructor");
                                    if (constructorName != ZR_NULL) {
                                        SZrTypeValue constructorKey;
                                        zr_module_init_string_key(state, &constructorKey, constructorName);
                                        ZrCore_Object_SetValue(state,
                                                               &protoInfo->prototype->super,
                                                               &constructorKey,
                                                               functionConstant);
                                    }
                                }
                                continue;
                            }

                            module_prototype_add_runtime_descriptor(state,
                                                                    protoInfo->prototype,
                                                                    entryFunction,
                                                                    memberName,
                                                                    member,
                                                                    function);

                            {
                                SZrTypeValue methodKey;
                                zr_module_init_string_key(state, &methodKey, memberName);
                                ZrCore_Object_SetValue(
                                        state, &protoInfo->prototype->super, &methodKey, functionConstant);
                            }
                        }
                    }
                }
            }
        }

    }

    /* BUG: 接口表分配失败只写加载诊断并退出当前继承循环；函数仍返回 createdCount，
     * 模块加载器又忽略该返回值，部分分派表可随 READY 模块发布。 */
    for (TZrSize index = 0u; index < prototypeInfos.length; ++index) {
        SZrPrototypeCreationInfo *protoInfo = ZrCore_Array_Get(&prototypeInfos, index);
        if (protoInfo == ZR_NULL || protoInfo->prototype == ZR_NULL) continue;
        if (protoInfo->needsPostCreateSetup &&
            protoInfo->prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_CLASS &&
            protoInfo->inheritTypeNames.length > 0u) {
            for (TZrSize inheritIndex = 0u; inheritIndex < protoInfo->inheritTypeNames.length; ++inheritIndex) {
                SZrString **inheritName = (SZrString **)ZrCore_Array_Get(&protoInfo->inheritTypeNames, inheritIndex);
                SZrObjectPrototype *interfacePrototype = inheritName != ZR_NULL
                        ? find_prototype_by_name(state, module, *inheritName) : ZR_NULL;
                if (interfacePrototype != ZR_NULL && interfacePrototype->type == ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE) {
                    if (!zr_module_bind_interface_dispatch(state, protoInfo->prototype, interfacePrototype)) {
                        ZrCore_GlobalState_SetModuleLoadDiagnostic(state->global,
                                "CallBinding interface dispatch allocation failed");
                        break;
                    }
                }
            }
        }

        ZrCore_Array_Free(state, &protoInfo->inheritTypeNames);
    }

    ZrCore_Array_Free(state, &prototypeInfos);
    return createdCount;
}

/* 兼容旧入口：有编译原型 blob 时交给统一物化路径，无原型则返回零。 */
TZrSize ZrCore_Module_CreatePrototypesFromConstants(SZrState *state,
                                                    struct SZrObjectModule *module,
                                                    SZrFunction *entryFunction) {
    if (entryFunction->prototypeData != ZR_NULL && entryFunction->prototypeDataLength > 0 &&
        entryFunction->prototypeCount > 0) {
        return ZrCore_Module_CreatePrototypesFromData(state, module, entryFunction);
    }

    if (entryFunction->constantValueList == ZR_NULL || entryFunction->constantValueLength == 0) {
        return 0;
    }

    return 0;
}
