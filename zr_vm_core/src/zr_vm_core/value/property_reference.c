#include "zr_vm_core/property_reference.h"

#include "zr_vm_core/function.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/module.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/type_layout.h"

/* 引用以普通对象承载定位字段；不同种类只读取各自需要的字段集合。 */
#define ZR_PROPERTY_REFERENCE_BASE_MEMBER "__zr_property_ref_base"
#define ZR_PROPERTY_REFERENCE_KIND_FIELD "__zr_property_ref_kind"
#define ZR_PROPERTY_REFERENCE_KEY_MEMBER "__zr_property_ref_key"
#define ZR_PROPERTY_REFERENCE_OWNER_MEMBER "__zr_property_ref_owner"
#define ZR_PROPERTY_REFERENCE_DESCRIPTOR_MEMBER "__zr_property_ref_descriptor"
#define ZR_PROPERTY_REFERENCE_FRAME_FUNCTION_MEMBER "__zr_property_ref_frame_function"
#define ZR_PROPERTY_REFERENCE_FRAME_OFFSET_MEMBER "__zr_property_ref_frame_offset"
#define ZR_PROPERTY_REFERENCE_FRAME_SLOT_MEMBER "__zr_property_ref_frame_slot"
#define ZR_PROPERTY_REFERENCE_FRAME_FIELD_MEMBER "__zr_property_ref_frame_field"

/* MEMBER 缓存描述符，INDEX 保存键；帧种类保存函数与可重定位栈锚。 */
typedef enum EZrPropertyReferenceKind {
    ZR_PROPERTY_REFERENCE_KIND_MEMBER = 1,
    ZR_PROPERTY_REFERENCE_KIND_INDEX = 2,
    ZR_PROPERTY_REFERENCE_KIND_FRAME_MEMBER = 3,
    ZR_PROPERTY_REFERENCE_KIND_FRAME_SLOT = 4,
    /* A frame that keeps the slot's value on the stack instead of in its layout storage. */
    ZR_PROPERTY_REFERENCE_KIND_STACK_SLOT = 5,
    /* A field of a struct that another reference leads to. The base is that reference, the key the field name. */
    ZR_PROPERTY_REFERENCE_KIND_NESTED_MEMBER = 6,
    /* A variable that a module exports. The base is the module, the key the name. */
    ZR_PROPERTY_REFERENCE_KIND_MODULE_MEMBER = 7
} EZrPropertyReferenceKind;

/* 从实例或原型对象取得成员搜索的起点，结果只作借用。 */
static SZrObjectPrototype *property_reference_receiver_prototype(
        SZrState *state,
        const SZrTypeValue *base) {
    SZrObject *object;

    if (state == ZR_NULL || base == ZR_NULL || base->value.object == ZR_NULL ||
        (base->type != ZR_VALUE_TYPE_OBJECT &&
         base->type != ZR_VALUE_TYPE_ARRAY)) {
        return ZR_NULL;
    }
    object = ZR_CAST_OBJECT(state, base->value.object);
    if (object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE) {
        return (SZrObjectPrototype *)object;
    }
    return object->prototype;
}

/* 逐级检查本层描述符，记录真正拥有该描述符的原型与数组索引。 */
static TZrBool property_reference_resolve_symbol_descriptor(
        SZrState *state,
        const SZrTypeValue *base,
        SZrString *symbol,
        SZrObjectPrototype **ownerPrototype,
        TZrUInt32 *descriptorIndex) {
    SZrObjectPrototype *candidate;

    if (ownerPrototype == ZR_NULL || descriptorIndex == ZR_NULL ||
        symbol == ZR_NULL) {
        return ZR_FALSE;
    }
    candidate = property_reference_receiver_prototype(state, base);
    while (candidate != ZR_NULL) {
        const SZrMemberDescriptor *descriptor =
                ZrCore_ObjectPrototype_FindMemberDescriptor(
                        candidate, symbol, ZR_FALSE);

        if (descriptor != ZR_NULL && candidate->memberDescriptors != ZR_NULL &&
            descriptor >= candidate->memberDescriptors &&
            descriptor < candidate->memberDescriptors +
                                 candidate->memberDescriptorCount) {
            *ownerPrototype = candidate;
            *descriptorIndex = (TZrUInt32)(descriptor -
                                           candidate->memberDescriptors);
            return ZR_TRUE;
        }
        candidate = candidate->superPrototype;
    }
    return ZR_FALSE;
}

/* 把内部字段名转换为对象成员 API 使用的 GC 字符串。 */
static SZrString *property_reference_member_name(
        SZrState *state,
        const TZrChar *name) {
    if (state == ZR_NULL || name == ZR_NULL) {
        return ZR_NULL;
    }
    return ZrCore_String_CreateFromNative(state, (TZrNativeString)name);
}

/* 构造路径统一通过对象成员 API 写入定位字段。 */
static TZrBool property_reference_set_member(
        SZrState *state,
        SZrTypeValue *reference,
        const TZrChar *name,
        const SZrTypeValue *value) {
    SZrString *memberName = property_reference_member_name(state, name);

    /* BUG: Object_Init 的桶分配失败不向上返回；SetMember 在 HashSet_Add 失败后
     * 仅记录错误，底层仍返回真。此处会把缺字段的引用当成创建成功。 */
    return (TZrBool)(memberName != ZR_NULL &&
                     ZrCore_Object_SetMember(state, reference, memberName, value));
}

/* 读取内部字段时重建键名，缺失字段直接让上层解析失败。 */
static TZrBool property_reference_get_member(
        SZrState *state,
        SZrTypeValue *reference,
        const TZrChar *name,
        SZrTypeValue *value) {
    SZrString *memberName = property_reference_member_name(state, name);

    if (memberName == ZR_NULL || value == ZR_NULL) {
        return ZR_FALSE;
    }
    ZrCore_Value_ResetAsNull(value);
    return ZrCore_Object_GetMember(state, reference, memberName, value);
}

/* 先把新对象放进结果槽，再写公共 base/kind 字段供所有种类解码。 */
static TZrBool property_reference_create_shell(
        SZrState *state,
        const SZrTypeValue *base,
        EZrPropertyReferenceKind kind,
        SZrTypeValue *result) {
    SZrObject *object;
    SZrTypeValue kindValue;

    if (state == ZR_NULL || base == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }
    object = ZrCore_Object_New(state, ZR_NULL);
    if (object == ZR_NULL) {
        return ZR_FALSE;
    }
    /* BUG: 初始化失败会留下 isValid=false 的 nodeMap，但这里仍继续构造；
     * 字段写入可能虚报成功，调用方最终收到缺少 base/kind 的对象。 */
    ZrCore_Object_Init(state, object);
    ZrCore_Value_InitAsRawObject(
            state, result, ZR_CAST_RAW_OBJECT_AS_SUPER(object));
    ZrCore_Value_InitAsUInt(state, &kindValue, (TZrUInt64)kind);
    return (TZrBool)(property_reference_set_member(
                             state,
                             result,
                             ZR_PROPERTY_REFERENCE_BASE_MEMBER,
                             base) &&
                     property_reference_set_member(
                             state,
                             result,
                             ZR_PROPERTY_REFERENCE_KIND_FIELD,
                             &kindValue));
}

/* 把已解析的原型及描述符索引附加到公共引用外壳。 */
static TZrBool property_reference_create_resolved_member(
        SZrState *state,
        const SZrTypeValue *base,
        SZrObjectPrototype *ownerPrototype,
        TZrUInt32 descriptorIndex,
        SZrTypeValue *result) {
    SZrTypeValue ownerValue;
    SZrTypeValue descriptorValue;

    if (state == ZR_NULL || base == ZR_NULL || ownerPrototype == ZR_NULL ||
        ownerPrototype->memberDescriptors == ZR_NULL ||
        descriptorIndex >= ownerPrototype->memberDescriptorCount ||
        result == ZR_NULL ||
        !property_reference_create_shell(
                state, base, ZR_PROPERTY_REFERENCE_KIND_MEMBER, result)) {
        return ZR_FALSE;
    }
    ZrCore_Value_InitAsRawObject(
            state, &ownerValue, ZR_CAST_RAW_OBJECT_AS_SUPER(ownerPrototype));
    ZrCore_Value_InitAsUInt(
            state, &descriptorValue, (TZrUInt64)descriptorIndex);
    return (TZrBool)(property_reference_set_member(
                             state,
                             result,
                             ZR_PROPERTY_REFERENCE_OWNER_MEMBER,
                             &ownerValue) &&
                     property_reference_set_member(
                             state,
                             result,
                             ZR_PROPERTY_REFERENCE_DESCRIPTOR_MEMBER,
                             &descriptorValue));
}

/* 名称入口与函数成员表入口共用描述符引用格式。 */
TZrBool ZrCore_PropertyReference_CreateMemberByName(
        SZrState *state,
        const SZrTypeValue *base,
        const TZrChar *name,
        SZrTypeValue *result) {
    SZrString *symbol;
    SZrObjectPrototype *ownerPrototype;
    TZrUInt32 descriptorIndex;

    if (state == ZR_NULL || base == ZR_NULL || name == ZR_NULL ||
        result == ZR_NULL) {
        return ZR_FALSE;
    }
    symbol = property_reference_member_name(state, name);
    return (TZrBool)(symbol != ZR_NULL &&
                     property_reference_resolve_symbol_descriptor(
                             state,
                             base,
                             symbol,
                             &ownerPrototype,
                             &descriptorIndex) &&
                     property_reference_create_resolved_member(
                             state,
                             base,
                             ownerPrototype,
                             descriptorIndex,
                             result));
}

static TZrBool property_reference_create_named_member(
        SZrState *state,
        const SZrTypeValue *base,
        EZrPropertyReferenceKind kind,
        SZrString *memberName,
        SZrTypeValue *result) {
    SZrTypeValue nameValue;

    ZrCore_Value_InitAsRawObject(state, &nameValue, ZR_CAST_RAW_OBJECT_AS_SUPER(memberName));
    return (TZrBool)(property_reference_create_shell(state, base, kind, result) &&
                     property_reference_set_member(
                             state, result, ZR_PROPERTY_REFERENCE_KEY_MEMBER, &nameValue));
}

/* Reads and writes go through the base reference, so the struct may be anywhere: in a frame, an object or an array. */
static TZrBool property_reference_create_nested_member(
        SZrState *state,
        const SZrTypeValue *base,
        SZrString *memberName,
        SZrTypeValue *result) {
    SZrTypeValue baseReference;

    if (state == ZR_NULL || base == ZR_NULL || memberName == ZR_NULL) {
        return ZR_FALSE;
    }
    baseReference = *base;
    return (TZrBool)(ZrCore_PropertyReference_IsValid(state, &baseReference) &&
                     property_reference_create_named_member(
                             state, base, ZR_PROPERTY_REFERENCE_KIND_NESTED_MEMBER, memberName, result));
}

static TZrBool property_reference_base_is_module(SZrState *state, const SZrTypeValue *base) {
    return (TZrBool)(base != ZR_NULL && base->type == ZR_VALUE_TYPE_OBJECT && base->value.object != ZR_NULL &&
                     ZR_CAST_OBJECT(state, base->value.object)->internalType == ZR_OBJECT_INTERNAL_TYPE_MODULE);
}

static TZrBool property_reference_get_name(SZrState *state, SZrTypeValue *reference, SZrString **memberName) {
    SZrTypeValue nameValue;

    if (!property_reference_get_member(state, reference, ZR_PROPERTY_REFERENCE_KEY_MEMBER, &nameValue) ||
        nameValue.type != ZR_VALUE_TYPE_STRING || nameValue.value.object == ZR_NULL) {
        return ZR_FALSE;
    }
    *memberName = ZR_CAST_STRING(state, nameValue.value.object);
    return ZR_TRUE;
}

/* 优先把内联结构字段绑定到来源帧，否则缓存静态或符号成员描述符。 */
TZrBool ZrCore_PropertyReference_CreateMember(
        SZrState *state,
        SZrFunction *function,
        TZrStackValuePointer frameBase,
        TZrUInt32 receiverSlot,
        const SZrTypeValue *base,
        TZrUInt32 memberEntryIndex,
        SZrTypeValue *result) {
    const SZrFunctionMemberEntry *entry;
    SZrFunction *prototypeOwner;
    SZrObjectPrototype *ownerPrototype;
    TZrUInt32 descriptorIndex;
    SZrTypeValue ownerValue;
    SZrTypeValue descriptorValue;

    if (function == ZR_NULL || function->memberEntries == ZR_NULL ||
        memberEntryIndex >= function->memberEntryLength) {
        return ZR_FALSE;
    }
    entry = &function->memberEntries[memberEntryIndex];
    if ((entry->reserved0 & ZR_FUNCTION_MEMBER_ENTRY_FLAG_REFERENCE_RECEIVER) != 0u) {
        return property_reference_create_nested_member(state, base, entry->symbol, result);
    }
    if (entry->symbol != ZR_NULL && frameBase != ZR_NULL) {
        const SZrFunction *sourceFunction;
        SZrFunctionStackAnchor sourceFrameBase;
        TZrUInt32 sourceStackSlot;
        const SZrFunctionFrameSlotLayout *sourceLayout;
        SZrFunctionFrameFieldLayout fieldLayout;

        TZrBool resolvedFrame = ZrCore_Function_ResolveFrameSlotReferenceAnchor(
                    state,
                    function,
                    frameBase,
                    receiverSlot,
                    &sourceFunction,
                    &sourceFrameBase,
                    &sourceStackSlot);
        if (resolvedFrame &&
            sourceFunction != ZR_NULL &&
            (sourceLayout = ZrCore_Function_FindFrameSlotLayout(
                     sourceFunction, sourceStackSlot)) != ZR_NULL &&
            ZrCore_Function_ResolvePrototypeFrameFieldLayout(
                    state,
                    sourceFunction,
                    sourceLayout->typeLayoutId,
                    entry->symbol,
                    &fieldLayout)) {
            SZrTypeValue functionValue;
            SZrTypeValue frameOffsetValue;
            SZrTypeValue frameSlotValue;
            SZrTypeValue fieldValue;

            if (!property_reference_create_shell(
                        state,
                        base,
                        ZR_PROPERTY_REFERENCE_KIND_FRAME_MEMBER,
                        result)) {
                return ZR_FALSE;
            }
            ZrCore_Value_InitAsRawObject(
                    state,
                    &functionValue,
                    ZR_CAST_RAW_OBJECT_AS_SUPER((SZrFunction *)sourceFunction));
            ZrCore_Value_InitAsInt(
                    state,
                    &frameOffsetValue,
                    (TZrInt64)sourceFrameBase.offset);
            ZrCore_Value_InitAsUInt(
                    state, &frameSlotValue, (TZrUInt64)sourceStackSlot);
            ZrCore_Value_InitAsRawObject(
                    state,
                    &fieldValue,
                    ZR_CAST_RAW_OBJECT_AS_SUPER(entry->symbol));
            return (TZrBool)(property_reference_set_member(
                                     state,
                                     result,
                                     ZR_PROPERTY_REFERENCE_FRAME_FUNCTION_MEMBER,
                                     &functionValue) &&
                             property_reference_set_member(
                                     state,
                                     result,
                                     ZR_PROPERTY_REFERENCE_FRAME_OFFSET_MEMBER,
                                     &frameOffsetValue) &&
                             property_reference_set_member(
                                     state,
                                     result,
                                     ZR_PROPERTY_REFERENCE_FRAME_SLOT_MEMBER,
                                     &frameSlotValue) &&
                             property_reference_set_member(
                                     state,
                                     result,
                                     ZR_PROPERTY_REFERENCE_FRAME_FIELD_MEMBER,
                                     &fieldValue));
        }
    }
    if (entry->symbol != ZR_NULL && property_reference_base_is_module(state, base)) {
        return property_reference_create_named_member(
                state, base, ZR_PROPERTY_REFERENCE_KIND_MODULE_MEMBER, entry->symbol, result);
    }
    /* 绑定成员在需要时物化原型实例；符号成员沿接收者原型链定位。 */
    if (entry->entryKind == ZR_FUNCTION_MEMBER_ENTRY_KIND_BOUND_DESCRIPTOR) {
        prototypeOwner = function;
        while (prototypeOwner != ZR_NULL &&
               (prototypeOwner->prototypeData == ZR_NULL ||
                prototypeOwner->prototypeCount == 0U)) {
            prototypeOwner = prototypeOwner->ownerFunction;
        }
        if (prototypeOwner == ZR_NULL ||
            entry->prototypeIndex >= prototypeOwner->prototypeCount) {
            return ZR_FALSE;
        }
        if (prototypeOwner->prototypeInstances == ZR_NULL ||
            entry->prototypeIndex >= prototypeOwner->prototypeInstancesLength ||
            prototypeOwner->prototypeInstances[entry->prototypeIndex] == ZR_NULL) {
            ZrCore_Module_CreatePrototypesFromData(
                    state, ZR_NULL, prototypeOwner);
        }
        if (prototypeOwner->prototypeInstances == ZR_NULL ||
            entry->prototypeIndex >= prototypeOwner->prototypeInstancesLength) {
            return ZR_FALSE;
        }
        ownerPrototype =
                prototypeOwner->prototypeInstances[entry->prototypeIndex];
        if (ownerPrototype == ZR_NULL ||
            ownerPrototype->memberDescriptors == ZR_NULL ||
            entry->descriptorIndex >= ownerPrototype->memberDescriptorCount) {
            return ZR_FALSE;
        }
        descriptorIndex = entry->descriptorIndex;
        if (entry->symbol != ZR_NULL &&
            !ZrCore_ObjectPrototype_DescriptorNameMatches(ownerPrototype, descriptorIndex, entry->symbol)) {
            const SZrMemberDescriptor *descriptor =
                    ZrCore_ObjectPrototype_FindMemberDescriptor(ownerPrototype, entry->symbol, ZR_FALSE);

            if (descriptor == ZR_NULL) {
                return ZR_FALSE;
            }
            descriptorIndex = (TZrUInt32)(descriptor - ownerPrototype->memberDescriptors);
        }
    } else if (entry->entryKind == ZR_FUNCTION_MEMBER_ENTRY_KIND_SYMBOL) {
        if (!property_reference_resolve_symbol_descriptor(
                    state,
                    base,
                    entry->symbol,
                    &ownerPrototype,
                    &descriptorIndex)) {
            return ZR_FALSE;
        }
    } else {
        return ZR_FALSE;
    }
    if (!property_reference_create_shell(
                state, base, ZR_PROPERTY_REFERENCE_KIND_MEMBER, result)) {
        return ZR_FALSE;
    }
    ZrCore_Value_InitAsRawObject(
            state, &ownerValue, ZR_CAST_RAW_OBJECT_AS_SUPER(ownerPrototype));
    ZrCore_Value_InitAsUInt(state, &descriptorValue, (TZrUInt64)descriptorIndex);
    return (TZrBool)(property_reference_set_member(
                             state,
                             result,
                             ZR_PROPERTY_REFERENCE_OWNER_MEMBER,
                             &ownerValue) &&
                     property_reference_set_member(
                             state,
                             result,
                             ZR_PROPERTY_REFERENCE_DESCRIPTOR_MEMBER,
                             &descriptorValue));
}

/* 索引引用延迟执行取值或赋值，保留调用时的基值与键。 */
TZrBool ZrCore_PropertyReference_CreateIndex(
        SZrState *state,
        const SZrTypeValue *base,
        const SZrTypeValue *key,
        SZrTypeValue *result) {
    return (TZrBool)(key != ZR_NULL &&
                     property_reference_create_shell(
                             state, base, ZR_PROPERTY_REFERENCE_KIND_INDEX, result) &&
                     property_reference_set_member(
                             state,
                             result,
                             ZR_PROPERTY_REFERENCE_KEY_MEMBER,
                             key));
}

/* 内联结构槽先追踪别名来源；普通槽保存当前函数和相对栈基址。 */
static TZrBool property_reference_create_slot(
        SZrState *state,
        EZrPropertyReferenceKind kind,
        const SZrFunction *sourceFunction,
        const SZrFunctionStackAnchor *sourceFrameBase,
        TZrUInt32 sourceStackSlot,
        SZrTypeValue *result) {
    SZrTypeValue nullBase;
    SZrTypeValue functionValue;
    SZrTypeValue frameOffsetValue;
    SZrTypeValue frameSlotValue;

    ZrCore_Value_ResetAsNull(&nullBase);
    if (!property_reference_create_shell(state, &nullBase, kind, result)) {
        return ZR_FALSE;
    }
    ZrCore_Value_InitAsRawObject(
            state,
            &functionValue,
            ZR_CAST_RAW_OBJECT_AS_SUPER((SZrFunction *)sourceFunction));
    ZrCore_Value_InitAsInt(
            state,
            &frameOffsetValue,
            (TZrInt64)sourceFrameBase->offset);
    ZrCore_Value_InitAsUInt(
            state,
            &frameSlotValue,
            (TZrUInt64)sourceStackSlot);
    return (TZrBool)(property_reference_set_member(
                             state,
                             result,
                             ZR_PROPERTY_REFERENCE_FRAME_FUNCTION_MEMBER,
                             &functionValue) &&
                     property_reference_set_member(
                             state,
                             result,
                             ZR_PROPERTY_REFERENCE_FRAME_OFFSET_MEMBER,
                             &frameOffsetValue) &&
                     property_reference_set_member(
                             state,
                             result,
                             ZR_PROPERTY_REFERENCE_FRAME_SLOT_MEMBER,
                             &frameSlotValue));
}

TZrBool ZrCore_PropertyReference_CreateStackSlot(
        SZrState *state,
        SZrFunction *function,
        TZrStackValuePointer frameBase,
        TZrUInt32 sourceSlot,
        SZrTypeValue *result) {
    const SZrFunctionFrameSlotLayout *sourceLayout;
    SZrFunctionStackAnchor frameAnchor;

    if (state == ZR_NULL || function == ZR_NULL || frameBase == ZR_NULL ||
        result == ZR_NULL) {
        return ZR_FALSE;
    }
    sourceLayout = ZrCore_Function_FindFrameSlotLayout(function, sourceSlot);
    if (sourceLayout != ZR_NULL &&
        sourceLayout->slotKind ==
                (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
        return ZrCore_PropertyReference_CreateFrameSlot(
                state, function, frameBase, sourceSlot, result);
    }
    ZrCore_Function_StackAnchorInit(state, frameBase, &frameAnchor);
    return property_reference_create_slot(
            state,
            ZR_PROPERTY_REFERENCE_KIND_STACK_SLOT,
            function,
            &frameAnchor,
            sourceSlot,
            result);
}

TZrBool ZrCore_PropertyReference_CreateFrameSlot(
        SZrState *state,
        SZrFunction *function,
        TZrStackValuePointer frameBase,
        TZrUInt32 sourceSlot,
        SZrTypeValue *result) {
    const SZrFunction *sourceFunction;
    const SZrFunctionFrameSlotLayout *sourceLayout;
    SZrFunctionStackAnchor sourceFrameBase;
    TZrUInt32 sourceStackSlot;

    if (state == ZR_NULL || function == ZR_NULL || frameBase == ZR_NULL ||
        result == ZR_NULL) {
        return ZR_FALSE;
    }
    sourceLayout = ZrCore_Function_FindFrameSlotLayout(function, sourceSlot);
    if (sourceLayout != ZR_NULL &&
        sourceLayout->slotKind ==
                (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
        if (!ZrCore_Function_ResolveFrameSlotReferenceAnchor(
                    state,
                    function,
                    frameBase,
                    sourceSlot,
                    &sourceFunction,
                    &sourceFrameBase,
                    &sourceStackSlot) ||
            sourceFunction == ZR_NULL) {
            return ZR_FALSE;
        }
    } else {
        sourceFunction = function;
        sourceStackSlot = sourceSlot;
        ZrCore_Function_StackAnchorInit(
                state, frameBase, &sourceFrameBase);
    }

    return property_reference_create_slot(
            state,
            ZR_PROPERTY_REFERENCE_KIND_FRAME_SLOT,
            sourceFunction,
            &sourceFrameBase,
            sourceStackSlot,
            result);
}

/* 只检查引用外壳的 base/kind，不推断种类专属字段或目标有效性。 */
static TZrBool property_reference_get_payload(
        SZrState *state,
        SZrTypeValue *reference,
        SZrTypeValue *base,
        EZrPropertyReferenceKind *kind) {
    SZrTypeValue kindValue;

    /* TODO: base 先读入 C 局部，再创建 kind 字段名；当前对象 GC 路径保持地址。
     * 需核其他 GC 模式及未扎根宿主调用，并用强制 GC 测试验证有效期。 */
    if (state == ZR_NULL || reference == ZR_NULL || base == ZR_NULL ||
        kind == ZR_NULL || reference->type != ZR_VALUE_TYPE_OBJECT ||
        reference->value.object == ZR_NULL ||
        !property_reference_get_member(
                state, reference, ZR_PROPERTY_REFERENCE_BASE_MEMBER, base) ||
        !property_reference_get_member(
                state, reference, ZR_PROPERTY_REFERENCE_KIND_FIELD, &kindValue) ||
        kindValue.type != ZR_VALUE_TYPE_UINT64 ||
        (kindValue.value.nativeObject.nativeUInt64 !=
                         (TZrUInt64)ZR_PROPERTY_REFERENCE_KIND_MEMBER &&
         kindValue.value.nativeObject.nativeUInt64 !=
                         (TZrUInt64)ZR_PROPERTY_REFERENCE_KIND_INDEX &&
         kindValue.value.nativeObject.nativeUInt64 !=
                         (TZrUInt64)ZR_PROPERTY_REFERENCE_KIND_FRAME_MEMBER &&
         kindValue.value.nativeObject.nativeUInt64 !=
                         (TZrUInt64)ZR_PROPERTY_REFERENCE_KIND_FRAME_SLOT &&
         kindValue.value.nativeObject.nativeUInt64 !=
                         (TZrUInt64)ZR_PROPERTY_REFERENCE_KIND_STACK_SLOT &&
         kindValue.value.nativeObject.nativeUInt64 !=
                         (TZrUInt64)ZR_PROPERTY_REFERENCE_KIND_NESTED_MEMBER &&
         kindValue.value.nativeObject.nativeUInt64 !=
                         (TZrUInt64)ZR_PROPERTY_REFERENCE_KIND_MODULE_MEMBER)) {
        return ZR_FALSE;
    }
    *kind = (EZrPropertyReferenceKind)kindValue.value.nativeObject.nativeUInt64;
    return ZR_TRUE;
}

/* FFI 写回用此门槛识别托管引用；具体目标仍交给 Store 校验。 */
TZrBool ZrCore_PropertyReference_IsValid(
        SZrState *state,
        SZrTypeValue *reference) {
    SZrTypeValue base;
    EZrPropertyReferenceKind kind;

    /* TODO: 普通对象若写入同名 base/kind 字段也可通过外形检查；需核对语言层
     * 保留名访问约束，并给 FFI ref/out 补字段碰撞及缺少专属绑定的测试。 */
    return property_reference_get_payload(state, reference, &base, &kind);
}

/* 解码帧槽记录并从当前 state 栈基址恢复来源帧位置。 */
static TZrBool property_reference_get_frame_slot_binding(
        SZrState *state,
        SZrTypeValue *reference,
        SZrFunction **function,
        TZrStackValuePointer *frameBase,
        TZrUInt32 *stackSlot) {
    SZrTypeValue functionValue;
    SZrTypeValue frameOffsetValue;
    SZrTypeValue frameSlotValue;
    SZrFunctionStackAnchor frameAnchor;

    if (function == ZR_NULL || frameBase == ZR_NULL || stackSlot == ZR_NULL ||
        !property_reference_get_member(
                state,
                reference,
                ZR_PROPERTY_REFERENCE_FRAME_FUNCTION_MEMBER,
                &functionValue) ||
        !property_reference_get_member(
                state,
                reference,
                ZR_PROPERTY_REFERENCE_FRAME_OFFSET_MEMBER,
                &frameOffsetValue) ||
        !property_reference_get_member(
                state,
                reference,
                ZR_PROPERTY_REFERENCE_FRAME_SLOT_MEMBER,
                &frameSlotValue) ||
        functionValue.type != ZR_VALUE_TYPE_FUNCTION ||
        functionValue.value.object == ZR_NULL ||
        frameOffsetValue.type != ZR_VALUE_TYPE_INT64 ||
        frameSlotValue.type != ZR_VALUE_TYPE_UINT64 ||
        frameSlotValue.value.nativeObject.nativeUInt64 >
                (TZrUInt64)((TZrUInt32)-1)) {
        return ZR_FALSE;
    }
    *function = ZR_CAST_FUNCTION(state, functionValue.value.object);
    frameAnchor.offset =
            (TZrMemoryOffset)frameOffsetValue.value.nativeObject.nativeInt64;
    /* TODO: Restore 仅做基址加偏移，未核查来源帧是否仍活动；编译测试只拒绝
     * 局部临时 ref 返回。需核 AOT/FFI/native 路径及帧退出后的槽复用。 */
    *frameBase = ZrCore_Function_StackAnchorRestore(state, &frameAnchor);
    *stackSlot = (TZrUInt32)frameSlotValue.value.nativeObject.nativeUInt64;
    return (TZrBool)(*function != ZR_NULL && *frameBase != ZR_NULL);
}

/* 有布局的值槽用布局地址；旧式普通槽回退到栈值地址。 */
static SZrTypeValue *property_reference_get_frame_slot_value(
        SZrState *state,
        SZrFunction *function,
        TZrStackValuePointer frameBase,
        TZrUInt32 stackSlot) {
    const SZrFunctionFrameSlotLayout *slotLayout;
    SZrStackFramePlace place;

    if (state == ZR_NULL || function == ZR_NULL || frameBase == ZR_NULL) {
        return ZR_NULL;
    }
    slotLayout = ZrCore_Function_FindFrameSlotLayout(function, stackSlot);
    if (slotLayout != ZR_NULL) {
        if (slotLayout->slotKind !=
                    (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE ||
            slotLayout->byteSize < (TZrUInt32)sizeof(SZrTypeValue) ||
            !ZrCore_Function_MakeFrameSlotPlace(
                    state, function, frameBase, stackSlot, &place)) {
            return ZR_NULL;
        }
        return (SZrTypeValue *)place.address;
    }
    return ZrCore_Stack_GetValueNoProfile(frameBase + stackSlot);
}

/* 帧成员在槽定位之外，还要求保存的字段名可还原为字符串。 */
static TZrBool property_reference_get_frame_binding(
        SZrState *state,
        SZrTypeValue *reference,
        SZrFunction **function,
        TZrStackValuePointer *frameBase,
        TZrUInt32 *receiverSlot,
        SZrString **memberName) {
    SZrTypeValue fieldValue;

    if (function == ZR_NULL || frameBase == ZR_NULL ||
        receiverSlot == ZR_NULL || memberName == ZR_NULL ||
        !property_reference_get_frame_slot_binding(
                state, reference, function, frameBase, receiverSlot) ||
        !property_reference_get_member(
                state,
                reference,
                ZR_PROPERTY_REFERENCE_FRAME_FIELD_MEMBER,
                &fieldValue) ||
        fieldValue.type != ZR_VALUE_TYPE_STRING ||
        fieldValue.value.object == ZR_NULL) {
        return ZR_FALSE;
    }
    *memberName = ZR_CAST_STRING(state, fieldValue.value.object);
    return (TZrBool)(*function != ZR_NULL && *frameBase != ZR_NULL &&
                     *memberName != ZR_NULL);
}

/* 缓存的原型描述符索引在使用前仍需验证数组边界。 */
static TZrBool property_reference_get_member_binding(
        SZrState *state,
        SZrTypeValue *reference,
        SZrObjectPrototype **ownerPrototype,
        TZrUInt32 *descriptorIndex) {
    SZrTypeValue ownerValue;
    SZrTypeValue descriptorValue;

    if (ownerPrototype == ZR_NULL || descriptorIndex == ZR_NULL ||
        !property_reference_get_member(
                state, reference, ZR_PROPERTY_REFERENCE_OWNER_MEMBER, &ownerValue) ||
        !property_reference_get_member(
                state,
                reference,
                ZR_PROPERTY_REFERENCE_DESCRIPTOR_MEMBER,
                &descriptorValue) ||
        ownerValue.type != ZR_VALUE_TYPE_OBJECT ||
        ownerValue.value.object == ZR_NULL ||
        descriptorValue.type != ZR_VALUE_TYPE_UINT64 ||
        descriptorValue.value.nativeObject.nativeUInt64 >
                (TZrUInt64)((TZrUInt32)-1)) {
        return ZR_FALSE;
    }
    *ownerPrototype = (SZrObjectPrototype *)ZR_CAST_OBJECT(
            state, ownerValue.value.object);
    *descriptorIndex = (TZrUInt32)descriptorValue.value.nativeObject.nativeUInt64;
    return (TZrBool)(*ownerPrototype != ZR_NULL &&
                     (*ownerPrototype)->memberDescriptors != ZR_NULL &&
                     *descriptorIndex < (*ownerPrototype)->memberDescriptorCount);
}

/* Loads the struct that a nested member belongs to and finds the member in it. The caller restores the temporary roots. */
static TZrBool property_reference_load_nested_container(
        SZrState *state,
        SZrTypeValue *reference,
        SZrTypeValue *base,
        SZrTypeValue *container,
        SZrObjectPrototype **ownerPrototype,
        TZrUInt32 *descriptorIndex) {
    SZrString *memberName;

    ZrCore_Value_ResetAsNull(container);
    return (TZrBool)(property_reference_get_name(state, reference, &memberName) &&
                     ZrCore_PropertyReference_Load(state, base, container) &&
                     container->type == ZR_VALUE_TYPE_OBJECT && container->value.object != ZR_NULL &&
                     ZrCore_Gc_TemporaryRootPush(state, container->value.object) &&
                     property_reference_resolve_symbol_descriptor(
                             state,
                             container,
                             memberName,
                             ownerPrototype,
                             descriptorIndex));
}

static TZrBool property_reference_load_nested_member(
        SZrState *state,
        SZrTypeValue *reference,
        SZrTypeValue *base,
        SZrTypeValue *result) {
    const TZrSize rootDepth = state->temporaryRootLength;
    const TZrStackValuePointer resultPointer = ZR_CAST(TZrStackValuePointer, result);
    const TZrBool resultIsOnStack = (TZrBool)(resultPointer >= state->stackBase.valuePointer &&
                                              resultPointer < state->stackTail.valuePointer);
    SZrFunctionStackAnchor resultAnchor;
    SZrObjectPrototype *ownerPrototype = ZR_NULL;
    TZrUInt32 descriptorIndex = 0u;
    SZrTypeValue container;
    TZrBool loaded;

    /* Loading the struct may run code of an index accessor, which can move the stack. */
    if (resultIsOnStack) {
        ZrCore_Function_StackAnchorInit(state, resultPointer, &resultAnchor);
    }
    loaded = property_reference_load_nested_container(
            state, reference, base, &container, &ownerPrototype, &descriptorIndex);
    if (resultIsOnStack) {
        result = &ZrCore_Function_StackAnchorRestore(state, &resultAnchor)->value;
    }
    loaded = (TZrBool)(loaded && ZrCore_Object_GetMemberCachedDescriptorUnchecked(
                                         state, &container, ownerPrototype, descriptorIndex, result));
    ZrCore_Gc_TemporaryRootsRestore(state, rootDepth);
    return loaded;
}

/* Changes the member in the struct and stores the struct back where it came from. */
static TZrBool property_reference_store_nested_member(
        SZrState *state,
        SZrTypeValue *reference,
        SZrTypeValue *base,
        const SZrTypeValue *value) {
    const TZrSize rootDepth = state->temporaryRootLength;
    const SZrTypeValue newValue = *value;
    SZrObjectPrototype *ownerPrototype = ZR_NULL;
    TZrUInt32 descriptorIndex = 0u;
    SZrTypeValue container;
    const TZrBool stored = (TZrBool)(
            property_reference_load_nested_container(
                    state, reference, base, &container, &ownerPrototype, &descriptorIndex) &&
            ownerPrototype->memberDescriptors[descriptorIndex].isWritable &&
            ZrCore_Object_SetMemberCachedDescriptorUnchecked(
                    state, &container, ownerPrototype, descriptorIndex, &newValue) &&
            ZrCore_PropertyReference_Store(state, base, &container));

    ZrCore_Gc_TemporaryRootsRestore(state, rootDepth);
    return stored;
}

/* 按种类分派到内联字段、帧槽、缓存描述符或动态索引读取。 */
TZrBool ZrCore_PropertyReference_Load(
        SZrState *state,
        SZrTypeValue *reference,
        SZrTypeValue *result) {
    SZrTypeValue base;
    EZrPropertyReferenceKind kind;

    if (result == ZR_NULL ||
        !property_reference_get_payload(state, reference, &base, &kind)) {
        return ZR_FALSE;
    }
    if (kind == ZR_PROPERTY_REFERENCE_KIND_NESTED_MEMBER) {
        return property_reference_load_nested_member(state, reference, &base, result);
    }
    if (kind == ZR_PROPERTY_REFERENCE_KIND_MODULE_MEMBER) {
        SZrString *memberName;

        return (TZrBool)(property_reference_get_name(state, reference, &memberName) &&
                         ZrCore_Object_GetMember(state, &base, memberName, result));
    }
    if (kind == ZR_PROPERTY_REFERENCE_KIND_FRAME_MEMBER) {
        SZrFunction *function;
        TZrStackValuePointer frameBase;
        TZrUInt32 receiverSlot;
        SZrString *memberName = ZR_NULL;

        TZrBool resolved = property_reference_get_frame_binding(
                                 state,
                                 reference,
                                 &function,
                                 &frameBase,
                                 &receiverSlot,
                                 &memberName);
        TZrBool loaded = resolved &&
                         ZrCore_Function_GetFrameSlotInlineMemberValue(
                                 state, function, frameBase, receiverSlot, memberName, result);
        return loaded;
    }
    if (kind == ZR_PROPERTY_REFERENCE_KIND_FRAME_SLOT) {
        SZrFunction *function;
        TZrStackValuePointer frameBase;
        TZrUInt32 stackSlot;
        SZrTypeValue *source;
        const SZrFunctionFrameSlotLayout *layout;

        if (!property_reference_get_frame_slot_binding(
                    state, reference, &function, &frameBase, &stackSlot)) {
            return ZR_FALSE;
        }
        layout = ZrCore_Function_FindFrameSlotLayout(function, stackSlot);
        if (layout != ZR_NULL && layout->slotKind == ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
            return ZrCore_Function_CopyFrameSlotInlineToObjectValue(
                    state, function, frameBase, stackSlot, result);
        }
        source = property_reference_get_frame_slot_value(state, function, frameBase, stackSlot);
        if (source == ZR_NULL) {
            return ZR_FALSE;
        }
        ZrCore_Value_Copy(state, result, source);
        return ZR_TRUE;
    }
    if (kind == ZR_PROPERTY_REFERENCE_KIND_STACK_SLOT) {
        SZrFunction *function;
        TZrStackValuePointer frameBase;
        TZrUInt32 stackSlot;

        if (!property_reference_get_frame_slot_binding(
                    state, reference, &function, &frameBase, &stackSlot)) {
            return ZR_FALSE;
        }
        ZrCore_Value_Copy(state, result, ZrCore_Stack_GetValueNoProfile(frameBase + stackSlot));
        return ZR_TRUE;
    }
    if (kind == ZR_PROPERTY_REFERENCE_KIND_MEMBER) {
        SZrObjectPrototype *ownerPrototype;
        TZrUInt32 descriptorIndex;

        return (TZrBool)(property_reference_get_member_binding(
                                 state,
                                 reference,
                                 &ownerPrototype,
                                 &descriptorIndex) &&
                         ZrCore_Object_GetMemberCachedDescriptorUnchecked(
                                 state,
                                 &base,
                                 ownerPrototype,
                                 descriptorIndex,
                                 result));
    }
    {
        SZrTypeValue key;

        return (TZrBool)(property_reference_get_member(
                                 state,
                                 reference,
                                 ZR_PROPERTY_REFERENCE_KEY_MEMBER,
                                 &key) &&
                         ZrCore_Object_GetByIndex(state, &base, &key, result));
    }
}

/* Every module that uses a struct has its own prototype for it. */
static TZrBool property_reference_is_same_struct(
        const SZrObjectPrototype *left,
        const SZrObjectPrototype *right) {
    if (left == right) {
        return ZR_TRUE;
    }
    if (left == ZR_NULL || right == ZR_NULL || left->name == ZR_NULL || right->name == ZR_NULL ||
        left->type != right->type || left->layoutByteSize != right->layoutByteSize ||
        left->layoutByteAlign != right->layoutByteAlign ||
        left->memberDescriptorCount != right->memberDescriptorCount ||
        !ZrCore_String_Equal(left->name, right->name)) {
        return ZR_FALSE;
    }
    for (TZrUInt32 index = 0u; index < left->memberDescriptorCount; index++) {
        const SZrMemberDescriptor *leftMember = &left->memberDescriptors[index];
        const SZrMemberDescriptor *rightMember = &right->memberDescriptors[index];

        if (leftMember->kind != rightMember->kind || leftMember->isStatic != rightMember->isStatic ||
            leftMember->name == ZR_NULL || rightMember->name == ZR_NULL ||
            !ZrCore_String_Equal(leftMember->name, rightMember->name)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

/* 复用读取时的定位规则，且在成员分支额外检查写权限。 */
TZrBool ZrCore_PropertyReference_Store(
        SZrState *state,
        SZrTypeValue *reference,
        const SZrTypeValue *value) {
    SZrTypeValue base;
    EZrPropertyReferenceKind kind;

    if (value == ZR_NULL ||
        !property_reference_get_payload(state, reference, &base, &kind)) {
        return ZR_FALSE;
    }
    if (kind == ZR_PROPERTY_REFERENCE_KIND_NESTED_MEMBER) {
        return property_reference_store_nested_member(state, reference, &base, value);
    }
    if (kind == ZR_PROPERTY_REFERENCE_KIND_MODULE_MEMBER) {
        SZrString *memberName;

        return (TZrBool)(property_reference_get_name(state, reference, &memberName) &&
                         ZrCore_Object_SetMember(state, &base, memberName, value));
    }
    if (kind == ZR_PROPERTY_REFERENCE_KIND_FRAME_MEMBER) {
        SZrFunction *function;
        TZrStackValuePointer frameBase;
        TZrUInt32 receiverSlot;
        SZrString *memberName = ZR_NULL;

        TZrBool resolved = property_reference_get_frame_binding(
                                 state,
                                 reference,
                                 &function,
                                 &frameBase,
                                 &receiverSlot,
                                 &memberName);
        TZrBool stored = resolved &&
                         ZrCore_Function_SetFrameSlotInlineMemberValue(
                                 state, function, frameBase, receiverSlot, memberName, value);
        return stored;
    }
    if (kind == ZR_PROPERTY_REFERENCE_KIND_FRAME_SLOT) {
        SZrFunction *function;
        TZrStackValuePointer frameBase;
        TZrStackValuePointer cleanupMirror;
        TZrUInt32 stackSlot;
        SZrTypeValue *destination;
        const SZrFunctionFrameSlotLayout *layout;

        if (!property_reference_get_frame_slot_binding(
                    state, reference, &function, &frameBase, &stackSlot)) {
            return ZR_FALSE;
        }
        layout = ZrCore_Function_FindFrameSlotLayout(function, stackSlot);
        if (layout != ZR_NULL && layout->slotKind == ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
            const SZrTypeLayout *typeLayout = ZrCore_Function_ResolvePrototypeFrameTypeLayout(
                    function, layout->typeLayoutId, state);
            if (value->type != ZR_VALUE_TYPE_OBJECT || value->isNative ||
                value->value.object == ZR_NULL || typeLayout == ZR_NULL) {
                return ZR_FALSE;
            }
            if (typeLayout->kind == ZR_TYPE_LAYOUT_KIND_STRUCT) {
                SZrObjectPrototype *prototype = ZrCore_Function_ResolvePrototypeFrameStructPrototype(
                        state, function, layout->typeLayoutId);
                SZrObject *object = ZR_CAST_OBJECT(state, value->value.object);
                if (prototype == ZR_NULL || object->internalType != ZR_OBJECT_INTERNAL_TYPE_STRUCT ||
                    !property_reference_is_same_struct(object->prototype, prototype)) {
                    return ZR_FALSE;
                }
            }
            return ZrCore_Function_CopyObjectValueToFrameSlotInline(
                    state, function, frameBase, stackSlot, value);
        }
        destination = property_reference_get_frame_slot_value(state, function, frameBase, stackSlot);
        if (destination == ZR_NULL) {
            return ZR_FALSE;
        }
        ZrCore_Value_Copy(state, destination, value);
        /* 关闭语义读取物理栈槽；布局值槽不同时保持两份值一致。 */
        cleanupMirror = frameBase + stackSlot;
        if (cleanupMirror->toBeClosedValueOffset != 0u &&
            destination != &cleanupMirror->value) {
            ZrCore_Value_Copy(state, &cleanupMirror->value, destination);
        }
        return ZR_TRUE;
    }
    if (kind == ZR_PROPERTY_REFERENCE_KIND_STACK_SLOT) {
        SZrFunction *function;
        TZrStackValuePointer frameBase;
        TZrUInt32 stackSlot;

        if (!property_reference_get_frame_slot_binding(
                    state, reference, &function, &frameBase, &stackSlot)) {
            return ZR_FALSE;
        }
        ZrCore_Value_Copy(state, ZrCore_Stack_GetValueNoProfile(frameBase + stackSlot), value);
        return ZR_TRUE;
    }
    if (kind == ZR_PROPERTY_REFERENCE_KIND_MEMBER) {
        SZrObjectPrototype *ownerPrototype;
        TZrUInt32 descriptorIndex;

        return (TZrBool)(property_reference_get_member_binding(
                                 state,
                                 reference,
                                 &ownerPrototype,
                                 &descriptorIndex) &&
                         ownerPrototype->memberDescriptors != ZR_NULL &&
                         descriptorIndex <
                                 ownerPrototype->memberDescriptorCount &&
                         ownerPrototype->memberDescriptors[descriptorIndex]
                                 .isWritable &&
                         ZrCore_Object_SetMemberCachedDescriptorUnchecked(
                                 state,
                                 &base,
                                 ownerPrototype,
                                 descriptorIndex,
                                 value));
    }
    {
        SZrTypeValue key;

        return (TZrBool)(property_reference_get_member(
                                 state,
                                 reference,
                                 ZR_PROPERTY_REFERENCE_KEY_MEMBER,
                                 &key) &&
                         ZrCore_Object_SetByIndex(state, &base, &key, value));
    }
}
