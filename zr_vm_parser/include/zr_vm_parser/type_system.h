//
// Created by Auto on 2025/01/XX.
//

#ifndef ZR_VM_PARSER_TYPE_SYSTEM_H
#define ZR_VM_PARSER_TYPE_SYSTEM_H

#include "zr_vm_parser/conf.h"
#include "zr_vm_parser/ast.h"
#include "zr_vm_common/zr_type_conf.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/array.h"
#include "zr_vm_core/string.h"

// 前向声明
struct SZrCompilerState;
struct SZrSemanticContext;

#ifndef ZR_VM_PARSER_SEMANTIC_ID_TYPES_DECLARED
#define ZR_VM_PARSER_SEMANTIC_ID_TYPES_DECLARED
typedef TZrUInt32 TZrTypeId;
typedef TZrUInt32 TZrSymbolId;
typedef TZrUInt32 TZrOverloadSetId;
typedef TZrUInt32 TZrLifetimeRegionId;
#endif

#define ZR_PARSER_NUMERIC_RANGE_SEGMENT_CAPACITY ((TZrSize)2)

typedef enum EZrSemanticReferenceOriginKind {
    ZR_SEMANTIC_REFERENCE_ORIGIN_SOURCE_DECLARATION = 0,
    ZR_SEMANTIC_REFERENCE_ORIGIN_RUNTIME_ROOT,
    ZR_SEMANTIC_REFERENCE_ORIGIN_CLOSURE_CAPTURE
} EZrSemanticReferenceOriginKind;

typedef enum EZrSemanticRuntimeRootKind {
    ZR_SEMANTIC_RUNTIME_ROOT_NONE = 0,
    ZR_SEMANTIC_RUNTIME_ROOT_ZR
} EZrSemanticRuntimeRootKind;

typedef struct SZrNumericRangeSegment {
    TZrInt64 minValue;
    TZrInt64 maxValue;
} SZrNumericRangeSegment;

typedef enum EZrInferredGenericArgumentKind {
    ZR_INFERRED_GENERIC_ARGUMENT_TYPE = 0,
    ZR_INFERRED_GENERIC_ARGUMENT_CONST_INT = 1,
    ZR_INFERRED_GENERIC_ARGUMENT_CONST_PARAMETER = 2
} EZrInferredGenericArgumentKind;

typedef enum EZrGcBridgeKind {
    ZR_GC_BRIDGE_NONE = 0,
    ZR_GC_BRIDGE_HANDLE,
    ZR_GC_BRIDGE_BOX
} EZrGcBridgeKind;

// 推断的类型结构体
typedef struct SZrInferredType {
    EZrValueType baseType;           // 基础类型（对应EZrValueType枚举）
    TZrBool isNullable;                // 是否可空
    EZrOwnershipQualifier ownershipQualifier; // 特殊所有权限定
    EZrGcBridgeKind gcBridgeKind;    // 显式 Gc<T>/GcBox<T> bridge，不属于 ownership qualifier
    EZrReferenceAccess referenceAccess; // canonical ref access, independent of legacy ownership
    TZrBool isReadonlyView;          // readonly receiver/value capability
    TZrUInt64 protocolMask;          // canonical capability facts projected by type inference
    SZrArray elementTypes;           // 泛型/数组元素类型（SZrInferredType*），可选
    SZrString *typeName;             // 用户定义类型名（struct/class等），可选
    TZrUInt32 nominalDefinitionToken; // Snapshot-local nominal key; zero keeps name-based identity.
    EZrInferredGenericArgumentKind genericArgumentKind;
    TZrInt64 genericConstIntValue;
    
    // 范围约束（用于整数类型和数组长度）
    TZrInt64 minValue;                 // 最小值
    TZrInt64 maxValue;                 // 最大值
    TZrBool hasRangeConstraint;        // 是否有范围约束
    TZrSize rangeSegmentCount;          // 分段范围数量；0 表示使用 min/max 单一区间
    SZrNumericRangeSegment rangeSegments[ZR_PARSER_NUMERIC_RANGE_SEGMENT_CAPACITY];
    SZrArray rangeExtraSegments;        // 第 3 段及后续分段，元素类型为 SZrNumericRangeSegment

    // 布尔精确值约束（用于调试快照、局部语义查询等已知运行时值）
    TZrBool knownBoolValue;
    TZrBool hasKnownBoolValue;
    
    // 数组大小约束
    TZrSize arrayFixedSize;          // 数组固定大小（0表示未固定）
    TZrSize arrayMinSize;            // 数组最小大小
    TZrSize arrayMaxSize;            // 数组最大大小
    TZrBool hasArraySizeConstraint;    // 是否有数组大小约束
    /* The value was created by a declaration such as `var a: P[2];`, which packs the structs into one block. An array
     * literal has the same type but holds struct objects. */
    TZrBool hasPackedStructElements;
    /* How the parameter that has this type is declared. It does not take part in comparing types. */
    EZrParameterSourcePassingForm parameterForm;
    /* The array literal that is the value, or a conditional expression with an array literal in a branch. Nothing else
     * refers to a new array, so each element is checked against the element type of the target. Copies of the type do
     * not keep it. */
    const SZrAstNode *arrayLiteral;
} SZrInferredType;

// 类型绑定（变量名到类型的映射）
typedef struct SZrTypeBinding {
    SZrString *name;                 // 变量名
    SZrInferredType type;            // 变量类型
    SZrFileRange declarationRange;   // 声明 token/source range（可选）
    TZrBool hasDeclarationRange;     // declarationRange 是否有效
    TZrTypeId typeId;                // 共享语义类型 ID（可选）
    TZrSymbolId symbolId;            // 共享语义符号 ID（可选）
    TZrUInt32 placeId;               // 共享语义 Place ID（可选）
    EZrSemanticReferenceOriginKind originKind;
    EZrSemanticRuntimeRootKind runtimeRootKind;
    TZrUInt64 originToken;
    TZrUInt32 originIndex;
    /* Original spelling remains in name; this value distinguishes hygienic bindings. */
    SZrSyntaxContext syntaxContext;
    /* An assignment can give the variable a narrower type. Then this is the type that values must fit, and
     * narrowedAt is the instruction count after the assignment. Otherwise declaredTypeId is invalid. */
    TZrTypeId declaredTypeId;
    TZrSize narrowedAt;
} SZrTypeBinding;

// 函数类型信息
typedef struct SZrFunctionTypeInfo {
    SZrString *name;                 // 函数名
    SZrInferredType returnType;      // 返回类型
    SZrArray paramTypes;             // 参数类型数组（SZrInferredType）
    SZrArray genericParameters;      // 泛型参数数组（SZrTypeGenericParameterInfo）
    SZrArray parameterPassingModes;  // 参数传递模式数组（EZrParameterPassingMode）
    SZrAstNode *declarationNode;     // 源声明节点（可选）
    SZrFileRange declarationRange;   // 函数名 token/source range（可选）
    TZrBool hasDeclarationRange;     // declarationRange 是否有效
    TZrTypeId typeId;                // 共享语义类型 ID（可选）
    TZrSymbolId symbolId;            // 共享语义符号 ID（可选）
    SZrString *signatureDisplay;     // metadata-backed canonical call label（可选）
    TZrBool isExternalCallable;      // no source declaration/SymbolId is available
    TZrBool isCallableValueBinding;  // callable metadata bound to a lexical value
    TZrBool hasInferredReturnType;   // declaration return contract has been refined
    /* Item identity for declarations; local identity for callable value bindings. */
    SZrSyntaxContext syntaxContext;
    /* Owned source-rest contract resolved at declaration, never in a caller's
     * alias scope. Not a fixed parameter or serialized runtime signature. */
    SZrInferredType *restParameterType;
} SZrFunctionTypeInfo;

typedef struct SZrNamedTypeBinding {
    SZrString *name;
    SZrSyntaxContext syntaxContext;
    TZrTypeId typeId;
    TZrSymbolId symbolId;
    SZrAstNode *declarationNode;
} SZrNamedTypeBinding;

// 类型环境结构体
typedef struct SZrTypeEnvironment {
    SZrArray variableTypes;          // 变量类型绑定数组（SZrTypeBinding）
    SZrArray functionReturnTypes;    // 函数类型信息数组（SZrFunctionTypeInfo*）
    SZrArray externalCallableValues; // externally supplied callable contracts (SZrFunctionTypeInfo*)
    SZrArray typeNames;              // 类型名称数组（SZrString*），用于存储已定义的struct/class类型名称
    SZrArray namedTypeBindings;      // SZrNamedTypeBinding; spelling plus item context
    struct SZrTypeEnvironment *parent; // 父类型环境（用于作用域）
    struct SZrSemanticContext *semanticContext; // 共享语义记录上下文（可选）
} SZrTypeEnvironment;

// 类型操作函数

ZR_PARSER_API void ZrParser_NumericRangeSegments_Reset(TZrSize *segmentCount,
                                                       SZrNumericRangeSegment *inlineSegments,
                                                       SZrArray *extraSegments);
ZR_PARSER_API void ZrParser_NumericRangeSegments_Free(SZrState *state,
                                                      TZrSize *segmentCount,
                                                      SZrNumericRangeSegment *inlineSegments,
                                                      SZrArray *extraSegments);
ZR_PARSER_API TZrBool ZrParser_NumericRangeSegments_Append(SZrState *state,
                                                           TZrSize *segmentCount,
                                                           SZrNumericRangeSegment *inlineSegments,
                                                           SZrArray *extraSegments,
                                                           const SZrNumericRangeSegment *segment);
ZR_PARSER_API TZrBool ZrParser_NumericRangeSegments_Copy(SZrState *state,
                                                         TZrSize *dstSegmentCount,
                                                         SZrNumericRangeSegment *dstInlineSegments,
                                                         SZrArray *dstExtraSegments,
                                                         TZrSize srcSegmentCount,
                                                         const SZrNumericRangeSegment *srcInlineSegments,
                                                         const SZrArray *srcExtraSegments);
ZR_PARSER_API const SZrNumericRangeSegment *ZrParser_NumericRangeSegments_At(
        TZrSize segmentCount,
        const SZrNumericRangeSegment *inlineSegments,
        const SZrArray *extraSegments,
        TZrSize index);

ZR_PARSER_API void ZrParser_InferredType_ResetRangeSegments(SZrInferredType *type);
ZR_PARSER_API TZrBool ZrParser_InferredType_AppendRangeSegment(SZrState *state,
                                                               SZrInferredType *type,
                                                               TZrInt64 minValue,
                                                               TZrInt64 maxValue);
ZR_PARSER_API TZrBool ZrParser_InferredType_CopyRangeSegments(SZrState *state,
                                                              SZrInferredType *dest,
                                                              const SZrInferredType *src);
ZR_PARSER_API const SZrNumericRangeSegment *ZrParser_InferredType_RangeSegmentAt(
        const SZrInferredType *type,
        TZrSize index);

// 内建所有权泛型类型（Unique<T>/Shared<T>/Weak<T>/Borrow<T>/Loan<T>）
// 的统一识别入口。显式泛型表面会被归一化为内层类型 + 现有 qualifier。
ZR_PARSER_API TZrBool ZrParser_OwnershipGenericNameToQualifier(SZrString *name,
                                                               EZrOwnershipQualifier *qualifier);

ZR_PARSER_API TZrBool ZrParser_AstType_TryUnwrapOwnershipGeneric(const SZrType *type,
                                                                 EZrOwnershipQualifier *qualifier,
                                                                 const SZrType **innerType);

ZR_PARSER_API TZrBool ZrParser_GcBridgeGenericNameToKind(SZrString *name,
                                                          EZrGcBridgeKind *kind);

ZR_PARSER_API TZrBool ZrParser_AstType_TryUnwrapGcBridgeGeneric(const SZrType *type,
                                                                 EZrGcBridgeKind *kind,
                                                                 const SZrType **innerType);

// 初始化类型（使用基础类型）
ZR_PARSER_API void ZrParser_InferredType_Init(SZrState *state, SZrInferredType *type, EZrValueType baseType);

// 初始化类型（完整版本）
ZR_PARSER_API void ZrParser_InferredType_InitFull(SZrState *state, SZrInferredType *type, EZrValueType baseType, TZrBool isNullable, SZrString *typeName);

ZR_PARSER_API void ZrParser_InferredType_InitConstIntGenericArgument(
        SZrState *state,
        SZrInferredType *type,
        TZrInt64 value,
        SZrString *displayName);

ZR_PARSER_API void ZrParser_InferredType_InitConstParameterGenericArgument(
        SZrState *state,
        SZrInferredType *type,
        SZrString *name);

// 释放类型
ZR_PARSER_API void ZrParser_InferredType_Free(SZrState *state, SZrInferredType *type);

// 复制类型
ZR_PARSER_API void ZrParser_InferredType_Copy(SZrState *state, SZrInferredType *dest, const SZrInferredType *src);

/* How a parameter with this type is declared. The passing mode alone does not tell `ref` from `ref readonly` and
 * `scoped ref`. */
ZR_PARSER_API EZrParameterSourcePassingForm ZrParser_InferredType_ParameterForm(const SZrInferredType *type,
                                                                               EZrParameterPassingMode mode);

// 类型相等比较
ZR_PARSER_API TZrBool ZrParser_InferredType_Equal(const SZrInferredType *type1, const SZrInferredType *type2);

// 类型兼容性检查（是否可以隐式转换）
ZR_PARSER_API TZrBool ZrParser_InferredType_IsCompatible(const SZrInferredType *fromType, const SZrInferredType *toType);

// 获取公共类型（用于类型提升，如 int + float -> float）
ZR_PARSER_API TZrBool ZrParser_InferredType_GetCommonType(SZrState *state, SZrInferredType *result, const SZrInferredType *type1, const SZrInferredType *type2);

// 获取类型转换指令（如果需要转换）
// 返回转换指令，如果不需要转换则返回ZR_INSTRUCTION_ENUM(ENUM_MAX)
ZR_PARSER_API EZrInstructionCode ZrParser_InferredType_GetConversionOpcode(const SZrInferredType *fromType, const SZrInferredType *toType);

// 类型环境管理函数

// 创建类型环境
ZR_PARSER_API SZrTypeEnvironment *ZrParser_TypeEnvironment_New(SZrState *state);

// 销毁类型环境
ZR_PARSER_API void ZrParser_TypeEnvironment_Free(SZrState *state, SZrTypeEnvironment *env);

// 注册变量类型
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterVariable(SZrState *state, SZrTypeEnvironment *env, SZrString *name, const SZrInferredType *type);
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterVariableWithContext(
        SZrState *state,
        SZrTypeEnvironment *env,
        SZrString *name,
        const SZrInferredType *type,
        SZrSyntaxContext syntaxContext);
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterVariableEx(SZrState *state,
                                                                  SZrTypeEnvironment *env,
                                                                  SZrString *name,
                                                                  const SZrInferredType *type,
                                                                  SZrAstNode *declarationNode,
                                                                  SZrFileRange declarationRange);
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterVariableExWithContext(
        SZrState *state,
        SZrTypeEnvironment *env,
        SZrString *name,
        const SZrInferredType *type,
        SZrAstNode *declarationNode,
        SZrFileRange declarationRange,
        SZrSyntaxContext syntaxContext);

/*
 * Registers a binding whose identity belongs to an already compiled canonical
 * semantic context. The local type environment keeps those IDs opaque and
 * must not allocate replacement symbols or types for them.
 */
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterCanonicalVariable(
        SZrState *state,
        SZrTypeEnvironment *env,
        SZrString *name,
        const SZrInferredType *type,
        TZrSymbolId symbolId,
        TZrTypeId typeId,
        SZrFileRange declarationRange);
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterCanonicalVariableWithPlace(
        SZrState *state,
        SZrTypeEnvironment *env,
        SZrString *name,
        const SZrInferredType *type,
        TZrSymbolId symbolId,
        TZrTypeId typeId,
        TZrUInt32 placeId,
        SZrFileRange declarationRange);

/* Registers a query-local identity for a structured root without a source declaration or Place. */
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterRuntimeRoot(
        SZrState *state,
        SZrTypeEnvironment *env,
        SZrString *name,
        const SZrInferredType *type,
        EZrSemanticRuntimeRootKind runtimeRootKind,
        TZrUInt64 originToken);

/* Registers an externally verified closure capture without allocating replacement IDs. */
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterClosureCapture(
        SZrState *state,
        SZrTypeEnvironment *env,
        SZrString *name,
        const SZrInferredType *type,
        TZrSymbolId symbolId,
        TZrTypeId typeId,
        SZrFileRange declarationRange,
        TZrUInt32 captureIndex,
        TZrUInt64 originToken);

// 查找变量类型
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_LookupVariable(SZrState *state, SZrTypeEnvironment *env, SZrString *name, SZrInferredType *result);
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_LookupVariableWithContext(
        SZrState *state,
        SZrTypeEnvironment *env,
        SZrString *name,
        SZrSyntaxContext syntaxContext,
        SZrInferredType *result);
ZR_PARSER_API const SZrTypeBinding *ZrParser_TypeEnvironment_FindVariableBinding(SZrTypeEnvironment *env,
                                                                                 SZrString *name);
ZR_PARSER_API const SZrTypeBinding *ZrParser_TypeEnvironment_FindVariableBindingWithContext(
        SZrTypeEnvironment *env,
        SZrString *name,
        SZrSyntaxContext syntaxContext);

// 注册函数类型
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterFunction(SZrState *state, SZrTypeEnvironment *env, SZrString *name, const SZrInferredType *returnType, SZrArray *paramTypes);
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterFunctionEx(SZrState *state,
                                                                  SZrTypeEnvironment *env,
                                                                  SZrString *name,
                                                                  const SZrInferredType *returnType,
                                                                  SZrArray *paramTypes,
                                                                  SZrArray *genericParameters,
                                                                  SZrArray *parameterPassingModes,
                                                                  SZrAstNode *declarationNode);
/* Registers callable metadata that remains visible through its same-scope value binding. */
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterCallableValueFunction(
        SZrState *state,
        SZrTypeEnvironment *env,
        SZrString *name,
        const SZrInferredType *returnType,
        SZrArray *paramTypes,
        SZrArray *genericParameters,
        SZrArray *parameterPassingModes,
        SZrAstNode *declarationNode);
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterCallableValueFunctionWithContext(
        SZrState *state,
        SZrTypeEnvironment *env,
        SZrString *name,
        const SZrInferredType *returnType,
        SZrArray *paramTypes,
        SZrArray *genericParameters,
        SZrArray *parameterPassingModes,
        SZrAstNode *declarationNode,
        SZrSyntaxContext syntaxContext);
/* Registers an externally verified callable without allocating replacement identities. */
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterCanonicalFunction(
        SZrState *state,
        SZrTypeEnvironment *env,
        SZrString *name,
        const SZrInferredType *returnType,
        const SZrArray *parameterTypes,
        const SZrArray *parameterPassingModes,
        TZrSymbolId symbolId,
        TZrTypeId typeId,
        SZrFileRange declarationRange);
/* Retains a canonical external callable contract without fabricating source identity. */
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterExternalCallable(
        SZrState *state,
        SZrTypeEnvironment *env,
        SZrString *name,
        const SZrInferredType *returnType,
        const SZrArray *parameterTypes,
        const SZrArray *genericParameters,
        const SZrArray *parameterPassingModes,
        TZrTypeId typeId,
        SZrString *signatureDisplay);
/* Binds an exact external callable contract to a local name for normal call resolution. */
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterExternalCallableAlias(
        SZrState *state,
        SZrTypeEnvironment *env,
        SZrString *name,
        TZrTypeId typeId,
        SZrString *signatureDisplay);
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterExternalCallableAliasWithContext(
        SZrState *state,
        SZrTypeEnvironment *env,
        SZrString *name,
        TZrTypeId typeId,
        SZrString *signatureDisplay,
        SZrSyntaxContext syntaxContext);

// 查找函数类型
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_LookupFunction(SZrTypeEnvironment *env, SZrString *name, SZrFunctionTypeInfo **result);
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_LookupFunctionWithContext(
        SZrTypeEnvironment *env,
        SZrString *name,
        SZrSyntaxContext syntaxContext,
        SZrFunctionTypeInfo **result);

// 查找同名函数候选集，results 为输出数组（元素类型为 SZrFunctionTypeInfo*）
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_LookupFunctions(SZrState *state, SZrTypeEnvironment *env, SZrString *name, SZrArray *results);
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_LookupFunctionsWithContext(
        SZrState *state,
        SZrTypeEnvironment *env,
        SZrString *name,
        SZrSyntaxContext syntaxContext,
        SZrArray *results);

// 注册类型名称
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterType(SZrState *state, SZrTypeEnvironment *env, SZrString *typeName);
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterTypeWithContext(
        SZrState *state, SZrTypeEnvironment *env, SZrString *typeName,
        SZrAstNode *declarationNode, SZrSyntaxContext syntaxContext);

// 注册携带 source declaration identity 的类型名称。
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_RegisterTypeDeclaration(
        SZrState *state,
        SZrTypeEnvironment *env,
        SZrString *typeName,
        SZrAstNode *declarationNode);

// 查找类型名称
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_LookupType(SZrTypeEnvironment *env, SZrString *typeName);
ZR_PARSER_API TZrBool ZrParser_TypeEnvironment_LookupTypeWithContext(
        SZrTypeEnvironment *env, SZrString *typeName, SZrSyntaxContext syntaxContext);
ZR_PARSER_API const SZrNamedTypeBinding *ZrParser_TypeEnvironment_FindTypeBindingWithContext(
        const SZrTypeEnvironment *env, SZrString *typeName, SZrSyntaxContext syntaxContext);

#endif //ZR_VM_PARSER_TYPE_SYSTEM_H
