//
// Created by HeJiahui on 2025/6/19.
//

#ifndef ZR_VM_CORE_OBJECT_H
#define ZR_VM_CORE_OBJECT_H
#include "zr_vm_core/conf.h"
#include "zr_vm_core/hash.h"
#include "zr_vm_core/hash_set.h"
#include "zr_vm_core/meta.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/type_layout.h"
#include "zr_vm_core/object_known_native_dispatch.h"
#include "zr_vm_common/zr_contract_conf.h"
struct SZrState;
struct SZrGlobalState;
struct SZrObjectPrototype;
struct SZrFunction;

typedef enum EZrProtocolId {
    ZR_PROTOCOL_ID_NONE = 0,
    ZR_PROTOCOL_ID_EQUATABLE = 1,
    ZR_PROTOCOL_ID_HASHABLE = 2,
    ZR_PROTOCOL_ID_COMPARABLE = 3,
    ZR_PROTOCOL_ID_ITERABLE = 4,
    ZR_PROTOCOL_ID_ITERATOR = 5,
    ZR_PROTOCOL_ID_ARRAY_LIKE = 6,
    ZR_PROTOCOL_ID_TASK_HANDLE = 7,
    ZR_PROTOCOL_ID_TASK_RUNNER = 8,
    ZR_PROTOCOL_ID_REF_LIKE = 9,
    ZR_PROTOCOL_ID_CONTIGUOUS_VIEW_MUTABLE = 10,
    ZR_PROTOCOL_ID_CONTIGUOUS_VIEW_READONLY = 11,
    ZR_PROTOCOL_ID_CONTIGUOUS_SOURCE_OWNER = 12,
    ZR_PROTOCOL_ID_CONTIGUOUS_SOURCE_NATIVE_PINNED = 13,
    ZR_PROTOCOL_ID_ASYNC_ITERATOR = 14,
    ZR_PROTOCOL_ID_TASK_JOB = 15,
    ZR_PROTOCOL_ID_TASK_SCHEDULER = 16,
    ZR_PROTOCOL_ID_THREAD_SCHEDULER = 17,
    ZR_PROTOCOL_ID_THREAD_SEND = 18,
    ZR_PROTOCOL_ID_THREAD_SYNC = 19,
    ZR_PROTOCOL_ID_STABLE_SLOT_SOURCE = 20,
    ZR_PROTOCOL_ID_MAX = ZR_PROTOCOL_ID_STABLE_SLOT_SOURCE
} EZrProtocolId;

#define ZR_PROTOCOL_BIT(PROTOCOL_ID) (1ull << (TZrUInt64)(PROTOCOL_ID))

typedef enum EZrMemberDescriptorKind {
    ZR_MEMBER_DESCRIPTOR_KIND_FIELD = 0,
    ZR_MEMBER_DESCRIPTOR_KIND_METHOD = 1,
    ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY = 2,
    ZR_MEMBER_DESCRIPTOR_KIND_STATIC_MEMBER = 3
} EZrMemberDescriptorKind;

#define ZR_MEMBER_RECEIVER_EFFECT_NONE ((TZrUInt32)0u)
#define ZR_MEMBER_RECEIVER_EFFECT_READONLY ((TZrUInt32)1u)
#define ZR_MEMBER_RECEIVER_EFFECT_MUTABLE ((TZrUInt32)2u)
#define ZR_MEMBER_REFERENCE_ACCESS_NONE ((TZrUInt32)0u)
#define ZR_MEMBER_REFERENCE_ACCESS_WRITABLE ((TZrUInt32)1u)
#define ZR_MEMBER_REFERENCE_ACCESS_READONLY ((TZrUInt32)2u)
#define ZR_MEMBER_ACCESS_MODIFIER_UNAVAILABLE ((TZrUInt32)0xffffffffu)

typedef struct SZrMemberDescriptor {
    struct SZrString *name;
    EZrMemberDescriptorKind kind;
    TZrBool isStatic;
    TZrBool isWritable;
    TZrBool isDynamicWrite;
    TZrUInt8 reserved0;
    struct SZrFunction *getterFunction;
    struct SZrFunction *setterFunction;
    struct SZrFunction *initializerFunction;
    struct SZrFunction *methodFunction;
    TZrUInt32 contractRole;
    TZrUInt32 modifierFlags;
    struct SZrString *ownerTypeName;
    struct SZrString *baseDefinitionOwnerTypeName;
    struct SZrString *baseDefinitionName;
    TZrUInt32 virtualSlotIndex;
    TZrUInt32 interfaceContractSlot;
    TZrUInt32 propertyIdentity;
    TZrUInt32 accessorRole;
    TZrUInt32 propertyValueTypeId;
    TZrUInt32 receiverEffect;
    TZrUInt32 referenceAccess;
    TZrBool exportsWritableRef;
    TZrUInt32 accessModifier;
    TZrUInt32 getterAccessModifier;
    TZrUInt32 setterAccessModifier;
    TZrUInt32 initializerAccessModifier;
} SZrMemberDescriptor;

typedef struct SZrIndexContract {
    struct SZrFunction *getByIndexFunction;
    struct SZrFunction *setByIndexFunction;
    struct SZrFunction *containsKeyFunction;
    struct SZrFunction *getLengthFunction;
    struct SZrRawObject *getByIndexKnownNativeCallable;
    struct SZrRawObject *setByIndexKnownNativeCallable;
    FZrNativeFunction getByIndexKnownNativeFunction;
    FZrNativeFunction setByIndexKnownNativeFunction;
    SZrObjectKnownNativeDirectDispatch getByIndexKnownNativeDirectDispatch;
    SZrObjectKnownNativeDirectDispatch setByIndexKnownNativeDirectDispatch;
} SZrIndexContract;

typedef struct SZrIterableContract {
    struct SZrFunction *iterInitFunction;
} SZrIterableContract;

typedef struct SZrIteratorContract {
    struct SZrFunction *moveNextFunction;
    struct SZrFunction *currentFunction;
    struct SZrString *currentMemberName;
} SZrIteratorContract;

enum EZrObjectInternalType {
    ZR_OBJECT_INTERNAL_TYPE_OBJECT,
    ZR_OBJECT_INTERNAL_TYPE_STRUCT,
    ZR_OBJECT_INTERNAL_TYPE_ARRAY,
    ZR_OBJECT_INTERNAL_TYPE_MODULE,
    ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE,
    ZR_OBJECT_INTERNAL_TYPE_PROTOTYPE_INFO,  // 用于在常量池中存储prototype信息的对象
    ZR_OBJECT_INTERNAL_TYPE_CUSTOM_EXTENSION_START,
    // user can add custom extension object prototype here
};

typedef enum EZrObjectInternalType EZrObjectInternalType;

/* The array payload has one canonical owner at a time. */
typedef enum EZrSuperArrayStorageMode {
    ZR_SUPER_ARRAY_STORAGE_MODE_NONE = 0,
    ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL = 1,
    ZR_SUPER_ARRAY_STORAGE_MODE_NODE_CANONICAL = 2
} EZrSuperArrayStorageMode;

struct ZR_STRUCT_ALIGN SZrObject {
    SZrRawObject super;

    struct SZrObjectPrototype *prototype;

    SZrHashSet nodeMap;

    EZrObjectInternalType internalType;
    TZrUInt32 memberVersion;
    SZrHashKeyValuePair *cachedHiddenItemsPair;
    struct SZrObject *cachedHiddenItemsObject;
    SZrHashKeyValuePair *cachedLengthPair;
    SZrHashKeyValuePair *cachedCapacityPair;
    SZrHashKeyValuePair *cachedStringLookupPair;
    SZrHashKeyValuePair *cachedStringLookupPair2;
    SZrHashKeyValuePair *cachedIteratorSourcePair;
    SZrHashKeyValuePair *cachedIteratorCurrentPair;
    SZrHashKeyValuePair *cachedIteratorIndexPair;
    SZrHashKeyValuePair *cachedIteratorNextNodePair;
    TZrInt64 *superArrayRawIntData;
    TZrSize superArrayRawIntLength;
    TZrSize superArrayRawIntCapacity;
    EZrSuperArrayStorageMode superArrayStorageMode;
    TZrUInt64 superArrayStorageGeneration;
    /* Deprecated compatibility marker; it no longer denotes two-way sync. */
    TZrBool superArrayRawIntDirty;
    struct SZrFunction *inlineArrayLayoutFunction;
    TZrUInt64 inlineArrayElementLayoutHash;
    TZrSize inlineArrayObjectByteSize;
    TZrUInt32 inlineArrayElementLayoutId;
    TZrUInt32 inlineArrayElementByteOffset;
    TZrUInt32 inlineArrayElementByteSize;
    TZrUInt32 inlineArrayLength;

    // SZrRawObject *gcList;
};

typedef struct SZrObject SZrObject;

ZR_CORE_API SZrObject *ZrCore_Object_NewInlineArray(
        struct SZrState *state,
        struct SZrFunction *layoutFunction,
        TZrUInt32 elementTypeLayoutId,
        TZrUInt32 length);
ZR_CORE_API TZrBool ZrCore_Object_TryGetInlineArrayElementOffset(
        struct SZrState *state,
        const SZrObject *array,
        const struct SZrFunction *expectedLayoutFunction,
        TZrUInt32 expectedTypeLayoutId,
        TZrInt64 index,
        TZrUInt32 *outByteOffset);
/** @brief Copies one element of a packed struct array into a new struct object.
 *  @return False when the index is out of range or the element layout is not valid. */
ZR_CORE_API TZrBool ZrCore_Object_GetInlineArrayElement(
        struct SZrState *state,
        SZrObject *array,
        TZrInt64 index,
        SZrTypeValue *outValue);
/** @brief Stores the fields of a struct object in one element of a packed struct array. */
ZR_CORE_API TZrBool ZrCore_Object_SetInlineArrayElement(
        struct SZrState *state,
        SZrObject *array,
        TZrInt64 index,
        const SZrTypeValue *value);
ZR_CORE_API TZrBool ZrCore_Object_VisitInlineArrayGcValues(
        struct SZrState *state,
        SZrObject *array,
        FZrTypeLayoutGcValueVisitor visitor,
        TZrPtr userData);
ZR_CORE_API TZrBool ZrCore_Object_DropInlineArrayElements(
        struct SZrState *state,
        SZrObject *array);
ZR_CORE_API void ZrCore_Object_DropManagedFields(struct SZrState *state,
                                                 SZrObject *object);

typedef struct SZrManagedFieldInfo {
    struct SZrString *name;
    TZrUInt32 fieldOffset;
    TZrUInt32 fieldSize;
    TZrUInt32 ownershipQualifier;
    TZrBool callsClose;
    TZrBool callsDestructor;
    TZrUInt32 declarationOrder;
} SZrManagedFieldInfo;

typedef struct SZrInterfaceDispatchEntry {
    struct SZrObjectPrototype *interfacePrototype;
    struct SZrObjectPrototype *implementationPrototype;
    TZrUInt32 interfaceSlot;
    TZrUInt32 descriptorIndex;
    TZrUInt64 implementationLayoutGeneration;
} SZrInterfaceDispatchEntry;

struct ZR_STRUCT_ALIGN SZrObjectPrototype {
    SZrObject super;
    struct SZrString *name;
    EZrObjectPrototypeType type;
    struct SZrMetaTable metaTable;
    struct SZrObjectPrototype *superPrototype;
    /* Stable identity for PIC keys; generation changes on shape mutation. */
    TZrUInt64 shapeId;
    TZrUInt64 shapeGeneration;
    TZrUInt64 layoutGeneration;
    SZrMemberDescriptor *memberDescriptors;
    TZrUInt32 memberDescriptorCount;
    TZrUInt32 memberDescriptorCapacity;
    SZrInterfaceDispatchEntry *interfaceDispatchEntries;
    TZrUInt32 interfaceDispatchCount;
    SZrIndexContract indexContract;
    SZrIterableContract iterableContract;
    SZrIteratorContract iteratorContract;
    TZrUInt64 protocolMask;
    TZrBool dynamicMemberCapable;
    TZrUInt8 reserved0;
    TZrUInt16 reserved1;
    TZrUInt32 modifierFlags;
    TZrUInt32 nextVirtualSlotIndex;
    TZrUInt32 nextPropertyIdentity;
    TZrUInt32 layoutByteSize;
    TZrUInt32 layoutByteAlign;
    SZrManagedFieldInfo *managedFields;
    TZrUInt32 managedFieldCount;
    TZrUInt32 managedFieldCapacity;
};

typedef struct SZrObjectPrototype SZrObjectPrototype;

struct ZR_STRUCT_ALIGN SZrStructPrototype {
    SZrObjectPrototype super;
    SZrHashSet keyOffsetMap;
};
typedef struct SZrStructPrototype SZrStructPrototype;


// pure object should be created by this function
ZR_CORE_API SZrObject *ZrCore_Object_New(struct SZrState *state, SZrObjectPrototype *prototype);

ZR_CORE_API SZrObject *ZrCore_Object_NewCustomized(struct SZrState *state, TZrSize size, EZrObjectInternalType internalType);

ZR_FORCE_INLINE SZrMeta *ZrCore_Prototype_GetMetaRecursively(struct SZrGlobalState *global, SZrObjectPrototype *prototype,
                                                       EZrMetaType metaType) {
    ZR_UNUSED_PARAMETER(global);
    while (prototype != ZR_NULL) {
        SZrMeta *meta = prototype->metaTable.metas[metaType];
        if (meta != ZR_NULL) {
            return meta;
        }
        prototype = prototype->superPrototype;
    }
    return ZR_NULL;
}

ZR_FORCE_INLINE SZrMeta *ZrCore_Object_GetMetaRecursively(struct SZrGlobalState *global, SZrObject *object,
                                                    EZrMetaType metaType) {
    SZrObjectPrototype *prototype = object->prototype;
    return ZrCore_Prototype_GetMetaRecursively(global, prototype, metaType);
}

ZR_CORE_API void ZrCore_Object_Init(struct SZrState *state, SZrObject *object);
/** Initialize a new object that will probably get entryCount entries. The count only saves allocations. */
ZR_CORE_API void ZrCore_Object_InitWithCapacity(struct SZrState *state, SZrObject *object, TZrUInt32 entryCount);
/** Initialize the elements of a newly created, rooted array before literal stores. */
ZR_CORE_API void ZrCore_Object_InitializeArrayElements(struct SZrState *state,
                                                       SZrObject *array, TZrUInt32 length);
ZR_CORE_API void ZrCore_Object_Deconstruct(struct SZrState *state, SZrObject *object);

ZR_CORE_API SZrObject *ZrCore_Object_CloneStruct(struct SZrState *state, const SZrObject *source);

// this function do not call Meta function to compare, only compare address, we use this for hash set to make key
// different
ZR_CORE_API TZrBool ZrCore_Object_CompareWithAddress(struct SZrState *state, SZrObject *object1, SZrObject *object2);

/** Try writes release temporary roots and return false on failure, recording
 * state->threadStatus. A surrounding TryRun returns FINE on normal bool return. */
ZR_CORE_API TZrBool ZrCore_Object_TrySetValue(struct SZrState *state, SZrObject *object,
                                             const SZrTypeValue *key, const SZrTypeValue *value);
/** Includes field-name string creation in the protected write transaction. */
ZR_CORE_API TZrBool ZrCore_Object_TrySetFieldCString(struct SZrState *state, SZrObject *object,
                                                    const TZrChar *fieldName, const SZrTypeValue *value);
/** A failed write releases its roots, then throws the recorded failure status. */
ZR_CORE_API void ZrCore_Object_SetValue(struct SZrState *state, SZrObject *object, const SZrTypeValue *key,
                                  const SZrTypeValue *value);

/** Existing-pair writers do nothing unless state, object and value share one GC domain. */
ZR_CORE_API void ZrCore_Object_SetExistingPairValueUnchecked(struct SZrState *state,
                                                             SZrObject *object,
                                                             SZrHashKeyValuePair *pair,
                                                             const SZrTypeValue *value);

ZR_CORE_API void ZrCore_Object_SetExistingPairValueNoWriteBarrierUnchecked(struct SZrState *state,
                                                                           SZrObject *object,
                                                                           SZrHashKeyValuePair *pair,
                                                                           const SZrTypeValue *value);

ZR_CORE_API const SZrTypeValue *ZrCore_Object_GetValue(struct SZrState *state, SZrObject *object, const SZrTypeValue *key);

ZR_CORE_API const SZrMemberDescriptor *ZrCore_ObjectPrototype_FindMemberDescriptor(SZrObjectPrototype *prototype,
                                                                                    struct SZrString *memberName,
                                                                                    TZrBool includeInherited);

/* Whether that descriptor exists and has no other name. Compiled code refers to members by name and position. */
ZR_CORE_API TZrBool ZrCore_ObjectPrototype_DescriptorNameMatches(const SZrObjectPrototype *prototype,
                                                             TZrUInt32 descriptorIndex,
                                                             struct SZrString *memberName);

/* Returns false without changes when the prototype or a descriptor reference is outside the state's GC domain. */
ZR_CORE_API TZrBool ZrCore_ObjectPrototype_AddMemberDescriptor(struct SZrState *state,
                                                               SZrObjectPrototype *prototype,
                                                               const SZrMemberDescriptor *descriptor);

ZR_CORE_API TZrBool ZrCore_Object_GetMember(struct SZrState *state,
                                            SZrTypeValue *receiver,
                                            struct SZrString *memberName,
                                            SZrTypeValue *result);

ZR_CORE_API TZrBool ZrCore_Object_GetMemberCachedDescriptorUnchecked(struct SZrState *state,
                                                                     SZrTypeValue *receiver,
                                                                     struct SZrObjectPrototype *ownerPrototype,
                                                                     TZrUInt32 descriptorIndex,
                                                                     SZrTypeValue *result);

/** @brief Add a member to an object without a class, such as `{ a: 1 }`, that does not have it yet.
 * Nothing here can throw or collect.
 * @return False when the write needs more than that; nothing has changed then, and the caller does a complete write. */
ZR_CORE_API TZrBool ZrCore_Object_TryAddLiteralMember(struct SZrState *state,
                                                      const SZrTypeValue *receiver,
                                                      struct SZrString *memberName,
                                                      const SZrTypeValue *value);

ZR_CORE_API TZrBool ZrCore_Object_SetMember(struct SZrState *state,
                                            SZrTypeValue *receiver,
                                            struct SZrString *memberName,
                                            const SZrTypeValue *value);

/** Give a constant field its only value. Fails if the field is not constant, or if an object already has the value.
 * For a static field the receiver is the type that declares it; running the declaration again sets it again. */
ZR_CORE_API TZrBool ZrCore_Object_InitializeMember(struct SZrState *state,
                                                   SZrTypeValue *receiver,
                                                   struct SZrString *memberName,
                                                   const SZrTypeValue *value);

ZR_CORE_API TZrBool ZrCore_Object_SetMemberAssumeNewOwnerNoWriteBarrier(struct SZrState *state,
                                                                        SZrTypeValue *receiver,
                                                                        struct SZrString *memberName,
                                                                        const SZrTypeValue *value);

ZR_CORE_API TZrBool ZrCore_Object_SetMemberCachedDescriptorUnchecked(struct SZrState *state,
                                                                     SZrTypeValue *receiver,
                                                                     struct SZrObjectPrototype *ownerPrototype,
                                                                     TZrUInt32 descriptorIndex,
                                                                     const SZrTypeValue *value);

/* Shared by script optional-receiver calls and host InvokeMember. A captured
 * native receiver is already bound and never consumes a staged receiver. */
ZR_CORE_API TZrBool ZrCore_Object_MemberCallUsesReceiver(struct SZrState *state,
                                                       const SZrTypeValue *receiver,
                                                       struct SZrString *memberName,
                                                       const SZrTypeValue *callee);

ZR_CORE_API TZrBool ZrCore_Object_InvokeMember(struct SZrState *state,
                                               SZrTypeValue *receiver,
                                               struct SZrString *memberName,
                                               const SZrTypeValue *arguments,
                                               TZrSize argumentCount,
                                               SZrTypeValue *result);

ZR_CORE_API TZrBool ZrCore_Object_ResolveMemberCallable(struct SZrState *state,
                                                        SZrTypeValue *receiver,
                                                        struct SZrString *memberName,
                                                        struct SZrObjectPrototype **outOwnerPrototype,
                                                        struct SZrFunction **outFunction,
                                                        TZrBool *outIsStatic);

ZR_CORE_API TZrBool ZrCore_Object_InvokeResolvedFunction(struct SZrState *state,
                                                         struct SZrFunction *function,
                                                         TZrBool isStatic,
                                                         SZrTypeValue *receiver,
                                                         const SZrTypeValue *arguments,
                                                         TZrSize argumentCount,
                                                         SZrTypeValue *result);
ZR_CORE_API TZrBool ZrCore_Object_InvokeResolvedFunctionWithReceiverSource(
        struct SZrState *state,
        struct SZrFunction *function,
        TZrBool isStatic,
        SZrTypeValue *receiver,
        const SZrTypeValue *arguments,
        TZrSize argumentCount,
        TZrStackValuePointer receiverSourceFrameBase,
        TZrUInt32 receiverSourceSlot,
        SZrTypeValue *result);
ZR_CORE_API TZrBool ZrCore_Object_TryInvokePropertyGetterWithReceiverSource(
        struct SZrState *state,
        SZrTypeValue *receiver,
        struct SZrString *memberName,
        TZrStackValuePointer receiverSourceFrameBase,
        TZrUInt32 receiverSourceSlot,
        SZrTypeValue *result,
        TZrBool *outHandled);
ZR_CORE_API TZrBool ZrCore_Object_TryInvokePropertySetterWithReceiverSource(
        struct SZrState *state,
        SZrTypeValue *receiver,
        struct SZrString *memberName,
        const SZrTypeValue *value,
        TZrStackValuePointer receiverSourceFrameBase,
        TZrUInt32 receiverSourceSlot,
        TZrBool *outHandled);

ZR_CORE_API TZrBool ZrCore_Object_GetByIndex(struct SZrState *state,
                                             SZrTypeValue *receiver,
                                             const SZrTypeValue *key,
                                             SZrTypeValue *result);

ZR_CORE_API TZrBool ZrCore_Object_SetByIndex(struct SZrState *state,
                                             SZrTypeValue *receiver,
                                             const SZrTypeValue *key,
                                             const SZrTypeValue *value);

ZR_CORE_API TZrBool ZrCore_Object_SetByIndexAssumeNewOwnerNoWriteBarrier(struct SZrState *state,
                                                                         SZrTypeValue *receiver,
                                                                         const SZrTypeValue *key,
                                                                         const SZrTypeValue *value);

ZR_CORE_API TZrBool ZrCore_Object_SuperArrayGetInt(struct SZrState *state,
                                                   SZrTypeValue *receiver,
                                                   const SZrTypeValue *key,
                                                   SZrTypeValue *result);

ZR_CORE_API TZrBool ZrCore_Object_SuperArrayBindItems(struct SZrState *state,
                                                       SZrTypeValue *destination,
                                                       SZrTypeValue *receiver);

ZR_CORE_API TZrBool ZrCore_Object_SuperArrayGetIntBoundItems(struct SZrState *state,
                                                              SZrTypeValue *items,
                                                              const SZrTypeValue *key,
                                                              SZrTypeValue *result);

ZR_CORE_API TZrBool ZrCore_Object_SuperArraySetIntBoundItems(struct SZrState *state,
                                                              SZrTypeValue *items,
                                                              const SZrTypeValue *key,
                                                              const SZrTypeValue *value);

ZR_CORE_API TZrBool ZrCore_Object_SuperArraySetInt(struct SZrState *state,
                                                   SZrTypeValue *receiver,
                                                   const SZrTypeValue *key,
                                                   const SZrTypeValue *value);

ZR_CORE_API TZrBool ZrCore_Object_SuperArraySetIntAssumeNewOwnerNoWriteBarrier(struct SZrState *state,
                                                                               SZrTypeValue *receiver,
                                                                               const SZrTypeValue *key,
                                                                               const SZrTypeValue *value);

ZR_CORE_API TZrBool ZrCore_Object_SuperArrayAddInt(struct SZrState *state,
                                                   SZrTypeValue *receiver,
                                                   const SZrTypeValue *value,
                                                   SZrTypeValue *result);

ZR_CORE_API TZrBool ZrCore_Object_SuperArrayTryGetIntFast(struct SZrState *state,
                                                          SZrTypeValue *receiver,
                                                          const SZrTypeValue *key,
                                                          SZrTypeValue *result,
                                                          TZrBool *outApplicable);

ZR_CORE_API TZrBool ZrCore_Object_SuperArrayTrySetIntFast(struct SZrState *state,
                                                          SZrTypeValue *receiver,
                                                          const SZrTypeValue *key,
                                                          const SZrTypeValue *value,
                                                          TZrBool *outApplicable);

ZR_CORE_API TZrBool ZrCore_Object_SuperArrayAddIntAssumeFast(struct SZrState *state,
                                                             SZrTypeValue *receiver,
                                                             const SZrTypeValue *value,
                                                             SZrTypeValue *result);

ZR_CORE_API TZrBool ZrCore_Object_SuperArrayAddIntDiscardResultAssumeFast(struct SZrState *state,
                                                                          SZrTypeValue *receiver,
                                                                          const SZrTypeValue *value);

ZR_CORE_API TZrBool ZrCore_Object_SuperArrayAddInt4ConstAssumeFast(struct SZrState *state,
                                                                   TZrStackValuePointer receiverBase,
                                                                   TZrInt64 intValue);

ZR_CORE_API TZrBool ZrCore_Object_SuperArrayAddInt4ValuesAssumeFast(struct SZrState *state,
                                                                    SZrTypeValue *receivers[4],
                                                                    TZrInt64 intValue);

ZR_CORE_API TZrBool ZrCore_Object_SuperArrayFillInt4ConstAssumeFast(struct SZrState *state,
                                                                    TZrStackValuePointer receiverBase,
                                                                    TZrInt64 repeatCount,
                                                                    TZrInt64 value);

ZR_CORE_API TZrBool ZrCore_Object_SuperArrayFillInt4ValuesAssumeFast(struct SZrState *state,
                                                                     SZrTypeValue *receivers[4],
                                                                     TZrInt64 repeatCount,
                                                                     TZrInt64 value);

ZR_CORE_API TZrBool ZrCore_Object_SuperArrayEnsureRawIntCapacity(struct SZrState *state,
                                                                 SZrObject *itemsObject,
                                                                 TZrSize requiredCapacity);

ZR_CORE_API TZrBool ZrCore_Object_SuperArrayMaterializeGeneric(struct SZrState *state,
                                                                  SZrObject *itemsObject);
ZR_CORE_API TZrSize ZrCore_Object_SuperArrayLength(const SZrObject *itemsObject);

ZR_CORE_API TZrBool ZrCore_Object_IterInit(struct SZrState *state,
                                           SZrTypeValue *iterableValue,
                                           SZrTypeValue *result);

ZR_CORE_API TZrBool ZrCore_Object_IterMoveNext(struct SZrState *state,
                                               SZrTypeValue *iteratorValue,
                                               SZrTypeValue *result);

ZR_CORE_API TZrBool ZrCore_Object_TryIterMoveNextCachedRawIntArrayFast(struct SZrState *state,
                                                                       const SZrTypeValue *iteratorValue,
                                                                       SZrTypeValue *result);

ZR_CORE_API TZrBool ZrCore_Object_TryIterMoveNextCachedArrayFast(struct SZrState *state,
                                                                 const SZrTypeValue *iteratorValue,
                                                                 SZrTypeValue *result);

ZR_CORE_API TZrBool ZrCore_Object_IterCurrent(struct SZrState *state,
                                              SZrTypeValue *iteratorValue,
                                              SZrTypeValue *result);

ZR_CORE_API TZrBool ZrCore_Object_TryIterCurrentCachedMemberFast(struct SZrState *state,
                                                                 const SZrTypeValue *iteratorValue,
                                                                 SZrTypeValue *result);

ZR_CORE_API TZrBool ZrCore_Object_TryIterCurrentCachedMemberFastStackResult(struct SZrState *state,
                                                                            const SZrTypeValue *iteratorValue,
                                                                            SZrTypeValue *result);

// Prototype 创建和管理函数
ZR_CORE_API SZrObjectPrototype *ZrCore_ObjectPrototype_New(struct SZrState *state, SZrString *name, EZrObjectPrototypeType type);

ZR_CORE_API SZrStructPrototype *ZrCore_StructPrototype_New(struct SZrState *state, SZrString *name);

ZR_CORE_API void ZrCore_ObjectPrototype_MarkMutation(SZrObjectPrototype *prototype);

/* The functions below change a prototype only when it and every stored reference
 * belong to the state's GC domain; otherwise they do nothing. */
ZR_CORE_API void ZrCore_ObjectPrototype_SetSuper(struct SZrState *state, SZrObjectPrototype *prototype, SZrObjectPrototype *superPrototype);

ZR_CORE_API void ZrCore_ObjectPrototype_InitMetaTable(struct SZrState *state, SZrObjectPrototype *prototype);

ZR_CORE_API void ZrCore_StructPrototype_AddField(struct SZrState *state, SZrStructPrototype *prototype, SZrString *fieldName, TZrSize offset);

ZR_CORE_API void ZrCore_ObjectPrototype_AddMeta(struct SZrState *state, SZrObjectPrototype *prototype, EZrMetaType metaType, struct SZrFunction *function);

ZR_CORE_API void ZrCore_ObjectPrototype_AddManagedField(struct SZrState *state,
                                                  SZrObjectPrototype *prototype,
                                                  SZrString *fieldName,
                                                  TZrUInt32 fieldOffset,
                                                  TZrUInt32 fieldSize,
                                                  TZrUInt32 ownershipQualifier,
                                                  TZrBool callsClose,
                                                  TZrBool callsDestructor,
                                                  TZrUInt32 declarationOrder);

ZR_CORE_API void ZrCore_ObjectPrototype_SetIndexContract(SZrObjectPrototype *prototype,
                                                         const SZrIndexContract *contract);

ZR_CORE_API void ZrCore_ObjectPrototype_SetIterableContract(SZrObjectPrototype *prototype,
                                                            const SZrIterableContract *contract);

ZR_CORE_API void ZrCore_ObjectPrototype_SetIteratorContract(SZrObjectPrototype *prototype,
                                                            const SZrIteratorContract *contract);

ZR_CORE_API void ZrCore_ObjectPrototype_AddProtocol(SZrObjectPrototype *prototype, EZrProtocolId protocolId);

ZR_CORE_API TZrBool ZrCore_ObjectPrototype_ImplementsProtocol(SZrObjectPrototype *prototype, EZrProtocolId protocolId);

ZR_CORE_API TZrBool ZrCore_Object_IsInstanceOfPrototype(SZrObject *object, SZrObjectPrototype *prototype);

#endif // ZR_VM_CORE_OBJECT_H
