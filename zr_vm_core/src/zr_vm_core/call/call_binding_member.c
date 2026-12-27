#include "zr_vm_core/call_binding.h"
#include "call/call_binding_contract_internal.h"
#include "call/typed_call_binding.h"

#include <string.h>

#include "zr_vm_core/closure.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/state.h"
#include "module/module_internal.h"
#include "object/object_internal.h"

/* The link target identifies the method body, not its lexical environment.
 * Only accept the closure installed on the selected declaration owner. */
static SZrRawObject *captured_method_callable(SZrState *state, SZrObjectPrototype *owner,
        TZrUInt32 descriptorIndex, SZrFunction *method) {
    const SZrMemberDescriptor *descriptor;
    const SZrTypeValue *value;
    SZrClosure *closure;
    if (owner == ZR_NULL || owner->memberDescriptors == ZR_NULL ||
        descriptorIndex >= owner->memberDescriptorCount) return ZR_NULL;
    descriptor = &owner->memberDescriptors[descriptorIndex];
    if (descriptor->methodFunction != method || descriptor->name == ZR_NULL) return ZR_NULL;
    value = object_get_own_string_value_by_name_cached_unchecked(state, &owner->super, descriptor->name);
    if (value == ZR_NULL || value->type != ZR_VALUE_TYPE_CLOSURE ||
        value->value.object == ZR_NULL || value->value.object->type != ZR_RAW_OBJECT_TYPE_CLOSURE ||
        value->value.object->isNative != value->isNative) return ZR_NULL;
    if (value->isNative) {
        SZrClosureNative *native = ZR_CAST_NATIVE_CLOSURE(state, value->value.object);
        if (method->metadataCodeRegistration == ZR_NULL || native->aotShimFunction != method ||
            native->nativeFunction == ZR_NULL || native->closureValueCount != method->closureValueLength)
            return ZR_NULL;
        return value->value.object;
    }
    closure = ZR_CAST_VM_CLOSURE(state, value->value.object);
    if (closure->function != method || closure->closureValueCount != method->closureValueLength) return ZR_NULL;
    return value->value.object;
}

/* 将运行期失配转为可定位的绑定错误，并丢弃不再可靠的目标见证。 */
static TZrBool member_fail(SZrFunctionCallSiteCacheEntry *entry,
                           SZrCallBindingDiagnostic *diagnostic, EZrCallBindingStatus status) {
    ZrCore_CallBinding_Invalidate(&entry->binding);
    if (diagnostic != ZR_NULL) {
        diagnostic->status = status;
        diagnostic->instructionIndex = entry->instructionIndex;
        diagnostic->targetMetadataToken = entry->binding.contract.targetMetadataToken;
    }
    return ZR_FALSE;
}

/* No import of this function has linked the site yet, because its module is one that an imported
 * class uses. An invalidated site has generation 0 and is not pending. */
static ZR_FORCE_INLINE TZrBool site_is_pending(const SZrFunction *function, const SZrFunctionCallSiteCacheEntry *entry) {
    return (TZrBool)(entry->binding.target.targetKind == ZR_CALL_BINDING_TARGET_NONE &&
                     entry->bindingLocation.kind == ZR_CALL_BINDING_RELOCATION_VM_MODULE &&
                     entry->binding.generation == function->callBindingGeneration);
}

/* The first slot of a member site guards the class that declares the member. A virtual or interface site keeps
 * the implementation of the classes it has seen in the other slots:
 *   cachedReceiverPrototype / cachedOwnerPrototype   class of the receiver / class with the implementation
 *   cachedFunction / cachedOwnerShapeGeneration      implementation / its binding generation
 *   cachedReceiverShapeGeneration                    layout generations of the classes the choice depends on */

/* The sum of the layout generations from one class up to another, or zero when the second is not a base of the
 * first. Generations only grow, so a change of any of these classes changes the sum. */
static ZR_FORCE_INLINE TZrUInt64 layout_generations_between(const SZrObjectPrototype *from,
                                                            const SZrObjectPrototype *to) {
    TZrUInt64 sum = 0u;
    for (; from != ZR_NULL; from = from->superPrototype) {
        sum += from->layoutGeneration;
        if (from == to) return sum;
    }
    return 0u;
}

/* All instances of a generic class share the functions of its methods. Code inside another generic body names the
 * class with its own parameters, such as Box<T>, while the receiver is a Box<int>, which does not inherit from it.
 * The receiver fits when one of its classes declares the same member with the same function. */
static TZrBool receiver_shares_member(const SZrObjectPrototype *prototype, const SZrObjectPrototype *owner,
                                      TZrUInt32 descriptorIndex) {
    const SZrMemberDescriptor *expected;
    if (descriptorIndex >= owner->memberDescriptorCount) return ZR_FALSE;
    expected = &owner->memberDescriptors[descriptorIndex];
    if (expected->methodFunction == ZR_NULL || expected->isStatic) return ZR_FALSE;
    for (; prototype != ZR_NULL; prototype = prototype->superPrototype) {
        if (descriptorIndex < prototype->memberDescriptorCount &&
            prototype->memberDescriptors[descriptorIndex].methodFunction == expected->methodFunction &&
            prototype->memberDescriptors[descriptorIndex].virtualSlotIndex == expected->virtualSlotIndex) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

/* The layout generations a remembered choice depends on: up to the class that declares a virtual member, or all
 * classes of the receiver when it only shares the member with that class. */
static ZR_FORCE_INLINE TZrUInt64 dispatch_generations(const SZrFunctionCallSiteCacheEntry *entry,
                                                      const SZrObjectPrototype *prototype,
                                                      const SZrObjectPrototype *implementationOwner) {
    TZrUInt64 sum;
    if (entry->binding.contract.bindingKind != ZR_CALL_BINDING_VIRTUAL)
        return layout_generations_between(prototype, implementationOwner);
    sum = layout_generations_between(prototype, entry->picSlots[0].cachedOwnerPrototype);
    if (ZR_UNLIKELY(sum == 0u)) {
        for (; prototype != ZR_NULL; prototype = prototype->superPrototype) sum += prototype->layoutGeneration;
    }
    return sum;
}

static ZR_FORCE_INLINE const SZrFunctionCallSitePicSlot *find_known_implementation(
        const SZrFunctionCallSiteCacheEntry *entry, const SZrObject *receiver) {
    const SZrObjectPrototype *prototype = receiver->prototype;
    if (receiver->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE || prototype == ZR_NULL) return ZR_NULL;
    for (TZrUInt32 index = 1u; index < entry->picSlotCount; ++index) {
        const SZrFunctionCallSitePicSlot *slot = &entry->picSlots[index];
        if (slot->cachedReceiverPrototype != prototype) continue;
        return slot->cachedFunction != ZR_NULL &&
               slot->cachedFunction->callBindingGeneration == slot->cachedOwnerShapeGeneration &&
               dispatch_generations(entry, prototype, slot->cachedOwnerPrototype) ==
                       slot->cachedReceiverShapeGeneration
                       ? slot : ZR_NULL;
    }
    return ZR_NULL;
}

static void remember_implementation(SZrState *state, SZrFunction *function, SZrFunctionCallSiteCacheEntry *entry,
                                    const SZrObject *receiver, SZrObjectPrototype *implementationOwner,
                                    TZrUInt32 descriptorIndex, SZrFunction *implementation) {
    SZrObjectPrototype *prototype = receiver->prototype;
    SZrFunctionCallSitePicSlot *slot;
    TZrUInt64 generations = dispatch_generations(entry, prototype, implementationOwner);
    TZrUInt32 index = 1u;

    if (entry->picSlotCount == 0u || generations == 0u ||
        receiver->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE ||
        dispatch_generations(entry, implementationOwner, implementationOwner) == 0u) return;
    while (index < entry->picSlotCount && entry->picSlots[index].cachedReceiverPrototype != prototype) ++index;
    if (index >= ZR_FUNCTION_CALLSITE_CACHE_PIC_CAPACITY) {
        index = 1u + entry->picNextInsertIndex % (ZR_FUNCTION_CALLSITE_CACHE_PIC_CAPACITY - 1u);
        entry->picNextInsertIndex = index;
    }
    slot = &entry->picSlots[index];
    memset(slot, 0, sizeof(*slot));
    slot->cachedReceiverPrototype = prototype;
    slot->cachedOwnerPrototype = implementationOwner;
    slot->cachedFunction = implementation;
    slot->cachedDescriptorIndex = descriptorIndex;
    slot->cachedOwnerShapeGeneration = implementation->callBindingGeneration;
    slot->cachedReceiverShapeGeneration = generations;
    if (index >= entry->picSlotCount) entry->picSlotCount = index + 1u;
    ZrCore_RawObject_Barrier(state, ZR_CAST_RAW_OBJECT_AS_SUPER(function), ZR_CAST_RAW_OBJECT_AS_SUPER(prototype));
    ZrCore_RawObject_Barrier(state, ZR_CAST_RAW_OBJECT_AS_SUPER(function),
                             ZR_CAST_RAW_OBJECT_AS_SUPER(implementationOwner));
}

static ZR_FORCE_INLINE TZrBool try_repeat_dispatch(SZrState *state, SZrFunction *function,
                                                   SZrFunctionCallSiteCacheEntry *entry,
                                                   const SZrTypeValue *receiver, SZrTypeValue *callable) {
    SZrCallBinding *binding = &entry->binding;
    const SZrFunctionCallSitePicSlot *guard = &entry->picSlots[0];
    const SZrFunctionCallSitePicSlot *known;
    SZrFunction *implementation;

    /* The first selection checked the contract, which never changes after that. */
    if ((binding->contract.bindingKind != ZR_CALL_BINDING_VIRTUAL &&
         binding->contract.bindingKind != ZR_CALL_BINDING_INTERFACE) ||
        entry->picSlotCount < 2u || binding->target.targetKind != ZR_CALL_BINDING_TARGET_VM ||
        binding->generation == 0u || binding->generation != function->callBindingGeneration ||
        guard->cachedOwnerPrototype == ZR_NULL ||
        guard->cachedOwnerPrototype->shapeId != guard->cachedOwnerShapeId ||
        guard->cachedOwnerPrototype->layoutGeneration != binding->target.ownerLayoutGeneration ||
        receiver == ZR_NULL || (receiver->type != ZR_VALUE_TYPE_OBJECT && receiver->type != ZR_VALUE_TYPE_ARRAY) ||
        receiver->isNative || receiver->value.object == ZR_NULL) {
        return ZR_FALSE;
    }
    known = find_known_implementation(entry, ZR_CAST_OBJECT(state, receiver->value.object));
    /* The callable of a method with captures is not the function itself. */
    if (known == ZR_NULL || known->cachedFunction->closureValueLength != 0u) return ZR_FALSE;
    implementation = known->cachedFunction;
    if (binding->target.vm.function != implementation) {
        binding->target.vm.function = implementation;
        binding->target.targetGeneration = implementation->callBindingGeneration;
        entry->picSlots[0].cachedFunction = implementation;
        ZrCore_RawObject_Barrier(state, ZR_CAST_RAW_OBJECT_AS_SUPER(function),
                                 ZR_CAST_RAW_OBJECT_AS_SUPER(implementation));
    }
    ZrCore_Value_InitAsRawObject(state, callable, ZR_CAST_RAW_OBJECT_AS_SUPER(implementation));
    ++entry->runtimeHitCount;
    return ZR_TRUE;
}

TZrBool ZrCore_CallBinding_TryRepeatDispatch(SZrState *state, SZrFunction *function, TZrUInt32 cacheIndex,
                                             const SZrTypeValue *receiver, SZrTypeValue *callable) {
    if (state == ZR_NULL || function == ZR_NULL || callable == ZR_NULL ||
        function->callSiteCaches == ZR_NULL || cacheIndex >= function->callSiteCacheLength) return ZR_FALSE;
    return try_repeat_dispatch(state, function, &function->callSiteCaches[cacheIndex], receiver, callable);
}

static const TZrChar *generic_arguments_of(const SZrObjectPrototype *prototype) {
    return prototype->name == ZR_NULL ? ZR_NULL : strchr(ZrCore_String_GetNativeString(prototype->name), '<');
}

static TZrBool are_instances_of_one_interface(const SZrObjectPrototype *left, const SZrObjectPrototype *right) {
    const TZrChar *leftArguments = generic_arguments_of(left);
    const TZrChar *rightArguments = generic_arguments_of(right);
    const TZrChar *leftName;
    const TZrChar *rightName;
    if (leftArguments == ZR_NULL || rightArguments == ZR_NULL ||
        left->memberDescriptorCount != right->memberDescriptorCount) return ZR_FALSE;
    leftName = ZrCore_String_GetNativeString(left->name);
    rightName = ZrCore_String_GetNativeString(right->name);
    return (TZrBool)(leftArguments - leftName == rightArguments - rightName &&
                     memcmp(leftName, rightName, (TZrSize)(leftArguments - leftName)) == 0);
}

/* The entry of a receiver class for an interface slot. A site in generic code names an interface such as I<T>, which
 * no class implements: it uses the entry of I<int>, unless the class implements several with different methods. */
static const SZrInterfaceDispatchEntry *find_interface_entry(const SZrObjectPrototype *receiver,
                                                             const SZrObjectPrototype *owner, TZrUInt32 slot) {
    const SZrInterfaceDispatchEntry *shared = ZR_NULL;
    for (TZrUInt32 index = 0u; index < receiver->interfaceDispatchCount; ++index) {
        const SZrInterfaceDispatchEntry *dispatch = &receiver->interfaceDispatchEntries[index];
        if (dispatch->interfacePrototype == owner && dispatch->interfaceSlot == slot &&
            dispatch->implementationPrototype != ZR_NULL &&
            dispatch->descriptorIndex < dispatch->implementationPrototype->memberDescriptorCount) return dispatch;
    }
    for (TZrUInt32 index = 0u; index < receiver->interfaceDispatchCount; ++index) {
        const SZrInterfaceDispatchEntry *dispatch = &receiver->interfaceDispatchEntries[index];
        if (dispatch->interfaceSlot != slot || dispatch->interfacePrototype == ZR_NULL ||
            dispatch->implementationPrototype == ZR_NULL ||
            dispatch->descriptorIndex >= dispatch->implementationPrototype->memberDescriptorCount ||
            !are_instances_of_one_interface(dispatch->interfacePrototype, owner)) continue;
        if (shared != ZR_NULL && (shared->implementationPrototype != dispatch->implementationPrototype ||
                                  shared->descriptorIndex != dispatch->descriptorIndex)) return ZR_NULL;
        shared = dispatch;
    }
    return shared;
}

/* The nearest method for a virtual slot, starting at the class of the receiver. */
static SZrFunction *find_virtual_implementation(SZrObjectPrototype *prototype, TZrUInt32 slot,
                                                SZrObjectPrototype **owner, TZrUInt32 *descriptorIndex) {
    for (; prototype != ZR_NULL; prototype = prototype->superPrototype) {
        for (TZrUInt32 index = 0u; index < prototype->memberDescriptorCount; ++index) {
            const SZrMemberDescriptor *descriptor = &prototype->memberDescriptors[index];
            if (descriptor->virtualSlotIndex != slot || descriptor->methodFunction == ZR_NULL) continue;
            *owner = prototype;
            *descriptorIndex = index;
            return descriptor->methodFunction;
        }
    }
    return ZR_NULL;
}

/* The compiler has checked an implementation against the declaration with the type arguments filled in. The
 * declaration itself still names T where the implementation names int, so for a member of a generic type only the
 * shape can be compared here. */
static TZrBool implementation_fits(const SZrFunctionCallSiteCacheEntry *entry, const SZrObjectPrototype *owner,
                                   TZrUInt32 descriptorIndex, const SZrFunction *implementation) {
    const SZrFunction *declared;
    if (ZrCore_CallBinding_FunctionSignatureHash(implementation) == entry->binding.contract.signatureHash)
        return ZR_TRUE;
    if ((generic_arguments_of(owner) == ZR_NULL &&
         (owner->modifierFlags & ZR_TYPE_MODIFIER_FLAG_OPEN_GENERIC) == 0u) ||
        descriptorIndex >= owner->memberDescriptorCount || !implementation->hasCallableReturnType) return ZR_FALSE;
    declared = owner->memberDescriptors[descriptorIndex].methodFunction;
    return (TZrBool)(declared == ZR_NULL ||
                     (declared->parameterCount == implementation->parameterCount &&
                      declared->hasVariableArguments == implementation->hasVariableArguments));
}

/* 执行器和 AOT 共享的成员调用准备：先验证静态契约，再根据当前接收者选择目标。 */
TZrBool ZrCore_CallBinding_PrepareMember(SZrState *state, SZrFunction *function, TZrUInt32 cacheIndex,
        const SZrTypeValue *receiver, SZrTypeValue *callable, SZrCallBindingDiagnostic *diagnostic) {
    SZrFunctionCallSiteCacheEntry *entry;
    SZrFunctionCallSitePicSlot *guard;
    SZrFunction *target = ZR_NULL;
    SZrObjectPrototype *prototype;
    SZrObjectPrototype *owner;
    SZrObject *object;
    SZrRawObject *targetObject;
    const SZrFunctionCallSitePicSlot *known = ZR_NULL;
    if (diagnostic != ZR_NULL) memset(diagnostic, 0, sizeof(*diagnostic));
    if (state == ZR_NULL || function == ZR_NULL || callable == ZR_NULL ||
        function->callSiteCaches == ZR_NULL || cacheIndex >= function->callSiteCacheLength) return ZR_FALSE;
    entry = &function->callSiteCaches[cacheIndex];
    if (try_repeat_dispatch(state, function, entry, receiver, callable)) return ZR_TRUE;
    if (ZR_UNLIKELY(site_is_pending(function, entry)) &&
        !zr_module_link_loaded_site(state, function, cacheIndex, diagnostic)) return ZR_FALSE;
    if (ZrCore_CallBinding_Validate(&entry->binding, function->callBindingGeneration, diagnostic) != ZR_CALL_BINDING_OK) {
        if (diagnostic != ZR_NULL) diagnostic->instructionIndex = entry->instructionIndex;
        return ZR_FALSE;
    }
    targetObject = entry->binding.target.targetKind == ZR_CALL_BINDING_TARGET_VM
                           ? ZR_CAST_RAW_OBJECT_AS_SUPER(entry->binding.target.vm.function)
                           : entry->binding.target.callableObject;
    if (targetObject == ZR_NULL &&
        entry->binding.contract.bindingKind != ZR_CALL_BINDING_VIRTUAL &&
        entry->binding.contract.bindingKind != ZR_CALL_BINDING_INTERFACE) {
        return member_fail(entry, diagnostic, ZR_CALL_BINDING_TARGET_KIND_MISMATCH);
    }
    if (entry->binding.contract.ownerTypeToken != 0u) {
        SZrObjectPrototype *methodOwner;
        TZrUInt32 descriptorIndex;
        guard = &entry->picSlots[0];
        owner = guard->cachedOwnerPrototype;
        methodOwner = owner;
        descriptorIndex = guard->cachedDescriptorIndex;
        /* 反射附加和静态字段写入改变 memberVersion；可调用描述符及继承关系改变 layoutGeneration。 */
        if (owner == ZR_NULL || owner->shapeId != guard->cachedOwnerShapeId ||
            (entry->binding.target.ownerLayoutGeneration != 0u &&
             owner->layoutGeneration != entry->binding.target.ownerLayoutGeneration)) {
            return member_fail(entry, diagnostic, ZR_CALL_BINDING_LAYOUT_MISMATCH);
        }
        if (receiver == ZR_NULL || (receiver->type != ZR_VALUE_TYPE_OBJECT && receiver->type != ZR_VALUE_TYPE_ARRAY) ||
            receiver->isNative || receiver->value.object == ZR_NULL) {
            return member_fail(entry, diagnostic, ZR_CALL_BINDING_LAYOUT_MISMATCH);
        }
        object = ZR_CAST_OBJECT(state, receiver->value.object);
        if (object == ZR_NULL) return member_fail(entry, diagnostic, ZR_CALL_BINDING_LAYOUT_MISMATCH);
        prototype = object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE
                            ? (SZrObjectPrototype *)object : object->prototype;
        known = entry->binding.contract.bindingKind == ZR_CALL_BINDING_VIRTUAL ||
                entry->binding.contract.bindingKind == ZR_CALL_BINDING_INTERFACE
                        ? find_known_implementation(entry, object) : ZR_NULL;
        if (entry->binding.contract.bindingKind != ZR_CALL_BINDING_INTERFACE && known == ZR_NULL) {
            while (prototype != ZR_NULL && prototype != owner) prototype = prototype->superPrototype;
            if (prototype != owner && !receiver_shares_member(object->prototype, owner, guard->cachedDescriptorIndex))
                return member_fail(entry, diagnostic, ZR_CALL_BINDING_LAYOUT_MISMATCH);
        }
        /* 多态契约固定声明时槽位，具体函数必须在当前接收者的继承/接口表中选择。 */
        if (entry->binding.contract.bindingKind == ZR_CALL_BINDING_VIRTUAL ||
            entry->binding.contract.bindingKind == ZR_CALL_BINDING_INTERFACE) {
            target = ZR_NULL;
            if (known != ZR_NULL) {
                target = known->cachedFunction;
                methodOwner = known->cachedOwnerPrototype;
                descriptorIndex = known->cachedDescriptorIndex;
            } else if (entry->binding.contract.bindingKind == ZR_CALL_BINDING_INTERFACE) {
                SZrObjectPrototype *receiverPrototype = object->prototype;
                while (receiverPrototype != ZR_NULL && target == ZR_NULL) {
                    const SZrInterfaceDispatchEntry *dispatch = find_interface_entry(
                            receiverPrototype, owner, entry->binding.contract.dispatchSlot);
                    if (dispatch != ZR_NULL) {
                        if (dispatch->implementationLayoutGeneration !=
                            dispatch->implementationPrototype->layoutGeneration)
                            return member_fail(entry, diagnostic, ZR_CALL_BINDING_LAYOUT_MISMATCH);
                        methodOwner = dispatch->implementationPrototype;
                        descriptorIndex = dispatch->descriptorIndex;
                        target = methodOwner->memberDescriptors[descriptorIndex].methodFunction;
                    }
                    receiverPrototype = receiverPrototype->superPrototype;
                }
                /* The entry names the method of the class that lists the interface, which a derived class may
                 * override. */
                if (target != ZR_NULL && methodOwner != object->prototype &&
                    methodOwner->memberDescriptors[descriptorIndex].virtualSlotIndex != ZR_CALL_BINDING_SLOT_NONE) {
                    target = find_virtual_implementation(object->prototype,
                                                         methodOwner->memberDescriptors[descriptorIndex].virtualSlotIndex,
                                                         &methodOwner, &descriptorIndex);
                }
            } else {
                target = find_virtual_implementation(object->prototype, entry->binding.contract.dispatchSlot,
                                                     &methodOwner, &descriptorIndex);
            }
            if (known == ZR_NULL) {
                if (target == ZR_NULL || target->super.type != ZR_RAW_OBJECT_TYPE_FUNCTION || target->super.isNative ||
                    !implementation_fits(entry, owner, guard->cachedDescriptorIndex, target)) {
                    return member_fail(entry, diagnostic, ZR_CALL_BINDING_SIGNATURE_MISMATCH);
                }
                remember_implementation(state, function, entry, object, methodOwner, descriptorIndex, target);
            }
            targetObject = ZR_CAST_RAW_OBJECT_AS_SUPER(target);
            entry->binding.target.targetKind = ZR_CALL_BINDING_TARGET_VM;
            entry->binding.target.vm.function = target;
            entry->binding.target.targetGeneration = target->callBindingGeneration;
            entry->binding.target.dispatchSlotCount = owner->nextVirtualSlotIndex;
            entry->binding.target.ownerLayoutGeneration = owner->layoutGeneration;
            entry->binding.generation = function->callBindingGeneration;
            if (entry->picSlotCount != 0u)
                entry->picSlots[0].cachedFunction = target;
            ZrCore_RawObject_Barrier(state, ZR_CAST_RAW_OBJECT_AS_SUPER(function),
                    ZR_CAST_RAW_OBJECT_AS_SUPER(target));
        }
        if (entry->binding.target.targetKind == ZR_CALL_BINDING_TARGET_VM &&
            entry->binding.target.vm.function->closureValueLength != 0u) {
            targetObject = captured_method_callable(state, methodOwner, descriptorIndex, entry->binding.target.vm.function);
        }
    }
    if (targetObject == ZR_NULL) {
        return member_fail(entry, diagnostic, ZR_CALL_BINDING_TARGET_KIND_MISMATCH);
    }
    ZrCore_Value_InitAsRawObject(state, callable, targetObject);
    ++entry->runtimeHitCount;
    return ZR_TRUE;
}

/* The checks of ZrCore_CallBinding_Validate for a direct call without an owner type whose target is a VM
 * function or a native closure, which is what most linked calls are. A false result says nothing about the
 * binding: the caller continues with the complete validation, which also reports what is wrong. */
static ZR_FORCE_INLINE TZrBool known_direct_binding_is_current(const SZrCallBinding *binding, TZrUInt64 generation,
                                                               SZrCallBindingDiagnostic *diagnostic) {
    const SZrCallBindingTarget *target = &binding->target;

    if (binding->contract.bindingKind != ZR_CALL_BINDING_DIRECT || binding->contract.ownerTypeToken != 0u ||
        generation == 0u || binding->generation != generation) {
        return ZR_FALSE;
    }
    if (target->targetKind == ZR_CALL_BINDING_TARGET_VM) {
        if (target->vm.function == ZR_NULL ||
            (target->targetGeneration != 0u &&
             target->vm.function->callBindingGeneration != target->targetGeneration)) {
            return ZR_FALSE;
        }
    } else if (target->targetKind == ZR_CALL_BINDING_TARGET_NATIVE) {
        if (target->native.function == ZR_NULL || target->callableObject == ZR_NULL ||
            !target->callableObject->isNative || target->callableObject->type != ZR_RAW_OBJECT_TYPE_CLOSURE ||
            ((const SZrClosureNative *)target->callableObject)->callBindingGeneration != target->targetGeneration) {
            return ZR_FALSE;
        }
    } else {
        return ZR_FALSE;
    }
    return (TZrBool)(zr_core_call_binding_check_contract(&binding->contract, diagnostic) == ZR_CALL_BINDING_OK);
}

/* 已知调用指令先按链接映射找到缓存；无静态绑定时让原解释器调用路径继续运行。 */
TZrBool ZrCore_CallBinding_TryPrepareKnownCall(SZrState *state, SZrFunction *function,
        TZrUInt32 instructionIndex, SZrTypeValue *callable, SZrCallBindingDiagnostic *diagnostic) {
    TZrUInt32 mapEntry;
    if (function == ZR_NULL || function->callBindingInstructionMap == ZR_NULL ||
        instructionIndex >= function->callBindingInstructionMapLength) return ZR_TRUE;
    mapEntry = function->callBindingInstructionMap[instructionIndex];
    if (mapEntry == 0u) return ZR_TRUE;
    if (mapEntry - 1u >= function->callSiteCacheLength) {
        if (diagnostic != ZR_NULL) {
            diagnostic->status = ZR_CALL_BINDING_INVALID_RELOCATION;
            diagnostic->instructionIndex = instructionIndex;
        }
        return ZR_FALSE;
    }
    {
        SZrFunctionCallSiteCacheEntry *entry = &function->callSiteCaches[mapEntry - 1u];
        if (entry->kind != ZR_FUNCTION_CALLSITE_CACHE_KIND_KNOWN_CALL) return ZR_TRUE;
        if (entry->binding.contract.bindingKind == ZR_CALL_BINDING_TYPED_FUNCTION) {
            TZrBool success = ZrCore_CallBinding_PrepareTypedCall(state, function, entry, callable, diagnostic);
            if (!success && diagnostic != ZR_NULL) diagnostic->instructionIndex = instructionIndex;
            return success;
        }
        SZrRawObject *targetObject = entry->binding.target.callableObject != ZR_NULL
                ? entry->binding.target.callableObject : entry->binding.target.targetKind == ZR_CALL_BINDING_TARGET_VM
                ? ZR_CAST_RAW_OBJECT_AS_SUPER(entry->binding.target.vm.function) : ZR_NULL;
        if (ZR_LIKELY(known_direct_binding_is_current(&entry->binding, function->callBindingGeneration, diagnostic))) {
            ZrCore_Value_InitAsRawObject(state, callable, targetObject);
            ++entry->runtimeHitCount;
            return ZR_TRUE;
        }
        if (site_is_pending(function, entry)) {
            if (!zr_module_link_loaded_site(state, function, mapEntry - 1u, diagnostic)) return ZR_FALSE;
            if (!site_is_pending(function, entry))
                return ZrCore_CallBinding_TryPrepareKnownCall(state, function, instructionIndex, callable, diagnostic);
        }
        if (entry->binding.contract.ownerTypeToken != 0u && entry->picSlotCount != 0u &&
            (entry->picSlots[0].cachedOwnerPrototype == ZR_NULL ||
             entry->picSlots[0].cachedOwnerPrototype->shapeId != entry->picSlots[0].cachedOwnerShapeId ||
             entry->picSlots[0].cachedOwnerPrototype->layoutGeneration != entry->binding.target.ownerLayoutGeneration)) {
            return member_fail(entry, diagnostic, ZR_CALL_BINDING_LAYOUT_MISMATCH);
        }
        if (ZrCore_CallBinding_Validate(&entry->binding, function->callBindingGeneration,
                                        diagnostic) == ZR_CALL_BINDING_OK &&
            targetObject != ZR_NULL) {
            if (entry->binding.contract.ownerTypeToken != 0u &&
                entry->binding.target.targetKind == ZR_CALL_BINDING_TARGET_VM &&
                entry->binding.target.vm.function->closureValueLength != 0u) {
                if (entry->picSlotCount == 0u)
                    return member_fail(entry, diagnostic, ZR_CALL_BINDING_LAYOUT_MISMATCH);
                targetObject = captured_method_callable(state, entry->picSlots[0].cachedOwnerPrototype,
                        entry->picSlots[0].cachedDescriptorIndex, entry->binding.target.vm.function);
                if (targetObject == ZR_NULL)
                    return member_fail(entry, diagnostic, ZR_CALL_BINDING_TARGET_KIND_MISMATCH);
            }
            ZrCore_Value_InitAsRawObject(state, callable, targetObject);
            ++entry->runtimeHitCount;
            return ZR_TRUE;
        }
        if (diagnostic != ZR_NULL) {
            if (diagnostic->status == ZR_CALL_BINDING_OK)
                diagnostic->status = ZR_CALL_BINDING_TARGET_KIND_MISMATCH;
            diagnostic->instructionIndex = instructionIndex;
        }
        return ZR_FALSE;
    }
}

/* 解释器包装层将布尔失败转成带 token 和指令坐标的运行异常。 */
void ZrCore_CallBinding_PrepareKnownCall(SZrState *state, SZrFunction *function,
                                        TZrUInt32 instructionIndex, SZrTypeValue *callable) {
    if (!ZrCore_CallBinding_TryPrepareKnownCall(state, function, instructionIndex, callable,
                                             &state->lastCallBindingError)) {
        ZrCore_Debug_RunError(state, "CallBinding link error: %s (token=0x%08x, instruction=%u)",
                ZrCore_CallBinding_StatusName(state->lastCallBindingError.status),
                state->lastCallBindingError.targetMetadataToken, instructionIndex);
    }
}
