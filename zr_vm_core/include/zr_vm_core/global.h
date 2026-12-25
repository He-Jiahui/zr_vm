//
// Created by HeJiahui on 2025/6/16.
//

#ifndef ZR_VM_CORE_GLOBAL_H
#define ZR_VM_CORE_GLOBAL_H
#include "zr_vm_core/callback.h"
#include "zr_vm_core/conf.h"
#include "zr_vm_core/io.h"
#include "zr_vm_core/jit_entry.h"

#include "zr_vm_core/log.h"
#include "zr_vm_core/value.h"
#include "zr_vm_common/zr_contract_conf.h"

/**
 * 全局API字符串缓存配置参数
 * ZR_GLOBAL_API_STRING_CACHE_BUCKET_COUNT 定义主缓存桶数量（质数以优化散列）
 * ZR_GLOBAL_API_STRING_CACHE_BUCKET_DEPTH 定义每个桶的二级缓存深度
 * 这组参数共同控制字符串缓存的存储结构和性能特性
 */
// from string.h
struct SZrStringTable;

// from object.h
struct SZrObjectPrototype;
struct SZrObjectModule;
struct SZrRawObject;

// from state.h
struct SZrState;
struct SZrProfileRuntime;
struct SZrFunction;
struct SZrCallBindingDiagnostic;

// from gc.h
struct SZrGarbageCollector;
struct SZrGcDomain;

// from string.h
struct SZrString;

typedef struct ZrStringConcatPairCacheEntry {
    struct SZrString *left;
    struct SZrString *right;
    struct SZrString *result;
} ZrStringConcatPairCacheEntry;

typedef struct SZrObjectModule *(*FZrNativeModuleLoader)(struct SZrState *state,
                                                         struct SZrString *moduleName,
                                                         TZrPtr userData);

typedef struct SZrObjectModule *(*FZrAotModuleLoader)(struct SZrState *state,
                                                      struct SZrString *moduleName,
                                                      TZrPtr userData);

typedef const TZrChar *(*FZrProviderModuleNameResolver)(TZrUInt32 providerRole,
                                                        TZrPtr userData);

typedef TZrBool (*FZrCallBindingModuleResolver)(struct SZrState *state,
                                                struct SZrFunction *function,
                                                TZrUInt32 cacheIndex,
                                                struct SZrCallBindingDiagnostic *diagnostic,
                                                TZrPtr userData);
typedef TZrBool (*FZrTypedCallBindingResolver)(struct SZrState *state,
        const SZrTypeValue *callable, struct SZrCallBindingTarget *target,
        TZrUInt64 *signatureHash, TZrPtr userData);

typedef void (*FZrGlobalOpaqueStateCleanup)(struct SZrGlobalState *global, TZrPtr state);
typedef void (*FZrOwnershipStrongRefObserver)(struct SZrState *state,
                                              struct SZrRawObject *object,
                                              TZrInt32 delta,
                                              TZrPtr userData);

struct ZR_STRUCT_ALIGN SZrGlobalState {
    // Memory
    FZrAllocator allocator;
    TZrPtr userAllocationArguments;
    FZrAllocator upstreamAllocator;
    TZrPtr upstreamAllocationArguments;
    volatile TZrUInt64 allocatedBytes;
    volatile TZrUInt64 allocationPeakBytes;
    volatile TZrInt32 allocationAccountingLock;

    // injected data
    TZrPtr userData;

    struct SZrString *memoryErrorMessage;

    // State
    struct SZrState *mainThreadState;
    // closure
    struct SZrState *threadWithStackClosures;

    // hash
    TZrUInt64 hashSeed;
    TZrUInt64 cacheIdentity;

    // String Table
    struct SZrStringTable *stringTable;
    // FOR API STRING CACHE
    struct SZrString *stringHashApiCache[ZR_GLOBAL_API_STRING_CACHE_BUCKET_COUNT]
                                        [ZR_GLOBAL_API_STRING_CACHE_BUCKET_DEPTH];
    ZrStringConcatPairCacheEntry stringConcatPairCache[ZR_GLOBAL_CONCAT_PAIR_CACHE_BUCKET_COUNT]
                                                      [ZR_GLOBAL_CONCAT_PAIR_CACHE_BUCKET_DEPTH];
    struct SZrString *metaFunctionName[ZR_META_ENUM_MAX];

    // Global Module Registry
    SZrTypeValue loadedModulesRegistry;
    SZrTypeValue nullValue;
    // Global zr object (contains import, etc.)
    SZrTypeValue zrObject;

    // GC
    struct SZrGarbageCollector *garbageCollector;
    struct SZrGcDomain *gcDomain;

    // Logger
    FZrLog logFunction;
    struct SZrProfileRuntime *profileRuntime;

    // IO
    TZrBool strictProjectTyping; /* Compiler policy of the managed project attached to this global. */
    FZrIoLoadSource sourceLoader;
    TZrPtr sourceLoaderUserData;
    FZrAotModuleLoader aotModuleLoader;
    TZrPtr aotModuleLoaderUserData;
    FZrNativeModuleLoader nativeModuleLoader;
    TZrPtr nativeModuleLoaderUserData;
    /* Optional zr.task provider. A pending poll leaves the input in its VM slot. */
    TZrBool (*startSourceTask)(struct SZrState *, const SZrTypeValue *, SZrTypeValue *);
    TZrBool (*pollSourceTask)(struct SZrState *, const SZrTypeValue *, SZrTypeValue *, TZrBool *);
    TZrPtr sourceTasks;
    FZrGlobalOpaqueStateCleanup sourceTasksCleanup;
    TZrPtr nativeRegistryState;
    FZrGlobalOpaqueStateCleanup nativeRegistryStateCleanup;
    FZrProviderModuleNameResolver providerModuleNameResolver;
    TZrPtr providerModuleNameResolverUserData;
    FZrCallBindingModuleResolver callBindingModuleResolver;
    TZrPtr callBindingModuleResolverUserData;
    FZrTypedCallBindingResolver typedCallBindingResolver;
    TZrPtr typedCallBindingResolverUserData;
    TZrChar moduleLoadDiagnostic[ZR_RUNTIME_ERROR_BUFFER_LENGTH];
    FZrOwnershipStrongRefObserver ownershipStrongRefObserver;
    TZrPtr ownershipStrongRefObserverUserData;
    
    // Parser and Compiler (injected, can be NULL)
    // 如果为NULL，则只支持加载.zro二进制文件
    // 封装了从源代码解析到编译的全流程
    struct SZrFunction *(*compileSource)(struct SZrState *state, const TZrChar *source, TZrSize sourceLength, struct SZrString *sourceName);
    TZrBool emitCompileTimeRuntimeSupport;
    SZrArray importCompileInfoStack;
    TZrPtr parserModuleInitState;
    FZrGlobalOpaqueStateCleanup parserModuleInitStateCleanup;
    TZrPtr postGcCleanupState;
    FZrGlobalOpaqueStateCleanup postGcCleanup;


    // exceptions
    // todo:
    FZrPanicHandlingFunction panicHandlingFunction;
    struct SZrObjectPrototype *errorPrototype;
    struct SZrObjectPrototype *stackFramePrototype;
    SZrTypeValue unhandledExceptionHandler;
    TZrBool hasUnhandledExceptionHandler;

    struct SZrObjectPrototype *basicTypeObjectPrototype[ZR_VALUE_TYPE_ENUM_MAX];

    // callbacks
    SZrCallbackGlobal callbacks;

    TZrBool isValid;
    TZrBool registryInitialized;
    TZrUInt8 empty;
    /* Installed only by a script host. Key borrowed for the entry invocation. */
    TZrBool scriptPreludeEnabled;
    const char *scriptEntryKey;
    TZrBool scriptMainReturned;
    int scriptMainExitCode;
    /* Process-local provider. No C++ dependency in the interpreter. */
    TZrPtr jitRuntime;
    FZrJitDispatch jitDispatch;
    void (*jitFlush)(TZrPtr);
    void (*jitSkip)(TZrPtr);
    void (*jitAccount)(TZrPtr, TZrUInt64);
    FZrGlobalOpaqueStateCleanup jitCleanup;

};


typedef struct SZrGlobalState SZrGlobalState;


ZR_CORE_API SZrGlobalState *ZrCore_GlobalState_New(FZrAllocator allocator, TZrPtr userAllocationArguments,
                                             TZrUInt64 uniqueNumber, SZrCallbackGlobal *callbacks);

ZR_CORE_API void ZrCore_GlobalState_InitRegistry(struct SZrState *state, SZrGlobalState *global);

/* compileSource results own a host root, released by Function_Free or by
 * Function_ReleaseHostRoot after establishing a VM reference. */
ZR_CORE_API void ZrCore_GlobalState_SetCompileSource(SZrGlobalState *global, 
    struct SZrFunction *(*compileSource)(struct SZrState *state, const TZrChar *source, TZrSize sourceLength, struct SZrString *sourceName));

ZR_CORE_API void ZrCore_GlobalState_SetNativeModuleLoader(SZrGlobalState *global,
                                                           FZrNativeModuleLoader loader,
                                                           TZrPtr userData);
ZR_CORE_API void ZrCore_GlobalState_SetProviderModuleNameResolver(
        SZrGlobalState *global,
        FZrProviderModuleNameResolver resolver,
        TZrPtr userData);
ZR_CORE_API const TZrChar *ZrCore_GlobalState_ResolveProviderModuleName(
        const SZrGlobalState *global,
        TZrUInt32 providerRole);

ZR_CORE_API void ZrCore_GlobalState_SetAotModuleLoader(SZrGlobalState *global,
                                                       FZrAotModuleLoader loader,
                                                       TZrPtr userData);
ZR_CORE_API TZrBool ZrCore_GlobalState_SetPostGcCleanup(SZrGlobalState *global,
                                                       TZrPtr state,
                                                       FZrGlobalOpaqueStateCleanup cleanup);

ZR_CORE_API void ZrCore_GlobalState_SetOwnershipStrongRefObserver(SZrGlobalState *global,
                                                                  FZrOwnershipStrongRefObserver observer,
                                                                  TZrPtr userData);

ZR_CORE_API void ZrCore_GlobalState_ClearModuleLoadDiagnostic(SZrGlobalState *global);
ZR_CORE_API void ZrCore_GlobalState_SetModuleLoadDiagnostic(SZrGlobalState *global,
                                                            const TZrChar *format,
                                                            ...);
ZR_CORE_API const TZrChar *ZrCore_GlobalState_GetModuleLoadDiagnostic(const SZrGlobalState *global);

ZR_CORE_API void ZrCore_GlobalState_Free(SZrGlobalState *global);

ZR_FORCE_INLINE TZrBool ZrCore_GlobalState_IsInitialized(SZrGlobalState *global) { return global->isValid; }


#endif // ZR_VM_CORE_GLOBAL_H
