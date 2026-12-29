//
// Created by HeJiahui on 2025/8/6.
//

#ifndef ZR_VM_CORE_MODULE_H
#define ZR_VM_CORE_MODULE_H
#include "zr_vm_core/canonical_consumer.h"
#include "zr_vm_core/conf.h"
#include "zr_vm_core/exec_ir.h"
#include "zr_vm_core/hash_set.h"
#include "zr_vm_core/io.h"
#include "zr_vm_core/metadata_runtime.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/string.h"

struct SZrState;
struct SZrGlobalState;

#define ZR_NATIVE_MODULE_INFO_EXPORT_NAME "__zr_native_module_info"

typedef enum EZrModuleInitializationState {
    ZR_MODULE_INIT_STATE_UNINITIALIZED = 0,
    ZR_MODULE_INIT_STATE_INITIALIZING = 1,
    ZR_MODULE_INIT_STATE_READY = 2,
    ZR_MODULE_INIT_STATE_FAILED = 3
} EZrModuleInitializationState;

typedef struct SZrModuleExportDescriptor {
    SZrString *name;
    TZrUInt8 accessModifier;
    TZrUInt8 exportKind;
    TZrUInt8 readiness;
    TZrUInt8 isReady;
} SZrModuleExportDescriptor;

struct ZR_STRUCT_ALIGN SZrObjectModule {
    SZrObject super; // 继承自 SZrObject，pub 变量存储在 super.nodeMap

    // 模块信息
    SZrString *moduleName; // 模块名
    TZrUInt64 pathHash; // xxhash 生成的路径哈希
    SZrString *fullPath; // 完整路径

    // 导出内容
    // pub 变量存储在 super.nodeMap 中
    // pro 变量存储在单独的 proNodeMap 中（包含所有 pub）
    SZrHashSet proNodeMap; // protected 变量（包含所有 pub）
    TZrUInt8 initState;
    TZrUInt8 reserved0;
    TZrUInt16 reserved1;
    TZrUInt32 metadataGeneration;
    SZrModuleExportDescriptor *exportDescriptors;
    TZrUInt32 exportDescriptorLength;
    TZrBool hasMetadataRuntime;
    SZrMetadataRuntime metadataRuntime;
};

typedef struct SZrObjectModule SZrObjectModule;

// 创建模块对象
ZR_CORE_API struct SZrObjectModule *ZrCore_Module_Create(struct SZrState *state);

// 设置模块信息；模块、名称或路径不属于 state 的 GC 域时不做处理
ZR_CORE_API void ZrCore_Module_SetInfo(struct SZrState *state, struct SZrObjectModule *module, SZrString *moduleName,
                                 TZrUInt64 pathHash, SZrString *fullPath);

// 添加 pub 导出（同时添加到 pub 和 pro）；跨 GC 域写入会抛出运行时错误
ZR_CORE_API void ZrCore_Module_AddPubExport(struct SZrState *state, struct SZrObjectModule *module, SZrString *name,
                                      const SZrTypeValue *value);

// 添加 pro 导出（仅添加到 pro）；模块、名称或值不属于 state 的 GC 域时不做处理
ZR_CORE_API void ZrCore_Module_AddProExport(struct SZrState *state, struct SZrObjectModule *module, SZrString *name,
                                      const SZrTypeValue *value);

// 获取 pub 导出（跨模块访问）
ZR_CORE_API const SZrTypeValue *ZrCore_Module_GetPubExport(struct SZrState *state, struct SZrObjectModule *module,
                                                     SZrString *name);

// 获取 pro 导出（同模块库访问）
ZR_CORE_API const SZrTypeValue *ZrCore_Module_GetProExport(struct SZrState *state, struct SZrObjectModule *module,
                                                     SZrString *name);

// 计算路径哈希（使用 xxhash）
ZR_CORE_API TZrUInt64 ZrCore_Module_CalculatePathHash(struct SZrState *state, struct SZrString *fullPath);

// 模块缓存操作
ZR_CORE_API struct SZrObjectModule *ZrCore_Module_GetFromCache(struct SZrState *state, struct SZrString *path);
ZR_CORE_API void ZrCore_Module_AddToCache(struct SZrState *state, struct SZrString *path, struct SZrObjectModule *module);
ZR_CORE_API void ZrCore_Module_RemoveFromCache(struct SZrState *state, struct SZrString *path);
ZR_CORE_API const SZrModuleExportDescriptor *ZrCore_Module_FindExportDescriptor(struct SZrObjectModule *module,
                                                                                struct SZrString *name);
ZR_CORE_API SZrModuleExportDescriptor *ZrCore_Module_FindExportDescriptorMutable(struct SZrObjectModule *module,
                                                                                 struct SZrString *name);
// 模块或名称不属于 state 的 GC 域时返回 false，不修改描述符表
ZR_CORE_API TZrBool ZrCore_Module_RegisterExportDescriptor(struct SZrState *state,
                                                           struct SZrObjectModule *module,
                                                           const SZrModuleExportDescriptor *descriptor);
ZR_CORE_API void ZrCore_Module_SetExportDescriptorReady(struct SZrObjectModule *module,
                                                        struct SZrString *name,
                                                        TZrBool isReady);
ZR_CORE_API void ZrCore_Module_SetInitializationState(struct SZrObjectModule *module,
                                                      EZrModuleInitializationState state);
ZR_CORE_API SZrMetadataRuntime *ZrCore_Module_AttachMetadataRuntime(struct SZrObjectModule *module,
                                                                    struct SZrFunction *metadataFunction,
                                                                    const SZrAotCodeRegistration *codeRegistration);
ZR_CORE_API SZrMetadataRuntime *ZrCore_Module_GetMetadataRuntime(struct SZrObjectModule *module);
ZR_CORE_API EZrArtifactStatus ZrCore_Module_OpenCanonicalArtifact(
        const TZrByte *buffer,
        TZrSize bufferLength,
        const SZrArtifactPublicIdentity *expectedIdentity,
        SZrCanonicalConsumerProjection *outProjection,
        SZrArtifactDiagnostic *diagnostic);
/* Dedicated ZRAF v6 path. The caller owns a pre-initialized empty graph and
 * supplies the expected public identity; legacy 01ZR ImportByPath is separate.
 * Only a verified single-function scalar ExecIR graph is published. */
ZR_CORE_API EZrArtifactStatus ZrCore_Module_OpenExecIrArtifact(
        const TZrByte *buffer, TZrSize bufferLength,
        const SZrArtifactPublicIdentity *expectedIdentity,
        SZrExecIrModule *outModule, SZrArtifactDiagnostic *diagnostic);

// 内部模块导入 helper
ZR_CORE_API struct SZrObjectModule *ZrCore_Module_ImportByPath(struct SZrState *state, struct SZrString *path);
/** Use the ordinary cache and interpreter init path with a host-selected binary-only reader.
 * No native or source loader is probed for a cold key. Nested imports use normal dispatch. */
ZR_CORE_API struct SZrObjectModule *ZrCore_Module_ImportBinaryByPath(struct SZrState *state, SZrString *path,
                                                                    FZrIoLoadSource reader);

ZR_CORE_API TZrInt64 ZrCore_Module_ImportNativeEntry(struct SZrState *state);
ZR_CORE_API TZrInt64 ZrCore_Module_ImportGuardNativeEntry(struct SZrState *state);

// 创建并注册 prototype 的 native 函数
// 参数: (module, typeName, prototypeType, accessModifier, inherits..., members...)
// 返回: prototype 对象
ZR_CORE_API TZrInt64 ZrCore_PrototypeNativeFunction_Create(struct SZrState *state);

// 从编译后的函数的prototypeData中解析prototype信息并创建prototype实例
// 将创建的prototype注册到模块的导出中
// 参数: state - VM状态, module - 目标模块, entryFunction - 编译后的入口函数(__entry)
// 返回: 成功创建的prototype数量
ZR_CORE_API TZrSize ZrCore_Module_CreatePrototypesFromData(struct SZrState *state, 
                                                      struct SZrObjectModule *module,
                                                      struct SZrFunction *entryFunction);

// 向后兼容：保留旧函数名，内部调用新函数
ZR_CORE_API TZrSize ZrCore_Module_CreatePrototypesFromConstants(struct SZrState *state, 
                                                          struct SZrObjectModule *module,
                                                          struct SZrFunction *entryFunction);

/* The name that only one of several methods with the same name has in its loaded type. Constructors have no name. */
ZR_CORE_API TZrSize ZrCore_Module_FormatOverloadName(TZrChar *buffer, TZrSize bufferSize, struct SZrString *typeName,
                                                     struct SZrString *methodName, TZrUInt32 declarationOrder);

#endif // ZR_VM_CORE_MODULE_H
