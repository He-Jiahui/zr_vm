/**
 * 分析器内部阶段契约：符号收集、类型检查、诊断投影和局部缓存共享同一分析轮次。
 * 各阶段借用当前 AST 与 compilerState；只有显式快照交接会改变旧 AST 的所有权。
 */
#ifndef ZR_VM_LANGUAGE_SERVER_SEMANTIC_ANALYZER_INTERNAL_H
#define ZR_VM_LANGUAGE_SERVER_SEMANTIC_ANALYZER_INTERNAL_H

#include "zr_vm_language_server/semantic_analyzer.h"

#include "zr_vm_core/array.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/string.h"

#include "zr_vm_parser/compiler.h"
#include "zr_vm_parser/semantic.h"
#include "zr_vm_parser/type_inference.h"
#include "zr_vm_parser/type_system.h"

#include <stdio.h>
#include <string.h>

ZR_FORCE_INLINE const TZrChar *semantic_string_native(SZrString *value) {
    if (value == ZR_NULL) {
        return ZR_NULL;
    }

    if (value->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
        return ZrCore_String_GetNativeStringShort(value);
    }

    return ZrCore_String_GetNativeString(value);
}

/** 未命名且无元素约束的 object 只表示未知类型，不足以支撑精确悬停或诊断。 */
ZR_FORCE_INLINE TZrBool ZrLanguageServer_SemanticAnalyzer_IsWeakObjectType(const SZrInferredType *typeInfo) {
    return typeInfo != ZR_NULL &&
           typeInfo->baseType == ZR_VALUE_TYPE_OBJECT &&
           typeInfo->typeName == ZR_NULL &&
           (!typeInfo->elementTypes.isValid || typeInfo->elementTypes.length == 0);
}

ZR_FORCE_INLINE TZrBool ZrLanguageServer_SemanticAnalyzer_IsPreciseInferredType(const SZrInferredType *typeInfo) {
    return typeInfo != ZR_NULL && !ZrLanguageServer_SemanticAnalyzer_IsWeakObjectType(typeInfo);
}

/** 内部调度器在已建立符号和类型环境后遍历 AST，向共享语义上下文发布诊断事实。 */
void ZrLanguageServer_SemanticAnalyzer_PerformTypeChecking(SZrState *state,
                                                           SZrSemanticAnalyzer *analyzer,
                                                           SZrAstNode *node);
TZrBool ZrLanguageServer_SemanticAnalyzer_TypecheckValueChildren(
        SZrState *state, SZrSemanticAnalyzer *analyzer, SZrAstNode *node);
SZrString *ZrLanguageServer_SemanticAnalyzer_ExtractIdentifierName(SZrState *state, SZrAstNode *node);

TZrBool ZrLanguageServer_SemanticAnalyzer_IsImplicitRuntimeIdentifier(SZrString *name);

SZrString *ZrLanguageServer_SemanticAnalyzer_GetClassPropertySymbolName(SZrAstNode *node);

void ZrLanguageServer_SemanticAnalyzer_AddDefinitionReferenceForSymbol(SZrState *state,
                                                                       SZrSemanticAnalyzer *analyzer,
                                                                       SZrSymbol *symbol);

void ZrLanguageServer_SemanticAnalyzer_AddDefinitionReferenceForRange(SZrState *state,
                                                                      SZrSemanticAnalyzer *analyzer,
                                                                      SZrSymbol *symbol,
                                                                      SZrFileRange range);

TZrSize ZrLanguageServer_SemanticAnalyzer_ComputeAstHash(SZrAstNode *ast);

TZrBool ZrLanguageServer_SemanticAnalyzer_EnsureCacheStorage(
        SZrState *state,
        SZrSemanticAnalyzer *analyzer);
void ZrLanguageServer_SemanticAnalyzer_SetExternalProviderGeneration(
        SZrState *state,
        SZrSemanticAnalyzer *analyzer,
        TZrUInt64 generation);
void ZrLanguageServer_SemanticAnalyzer_SetVirtualDeclarationUriResolver(
        SZrSemanticAnalyzer *analyzer,
        FZrSemanticVirtualDeclarationUriResolver resolver,
        TZrPtr userData);

SZrSemanticAnalyzer *
ZrLanguageServer_SemanticAnalyzer_DetachCurrentStateForSnapshot(
        SZrState *state,
        SZrSemanticAnalyzer *analyzer,
        SZrAstNode *retainedAst,
        TZrBool preserveScopedQueryAnalyzer);
void ZrLanguageServer_SemanticAnalyzer_InvalidateScopedQueryAnalyzerBorrowingAst(
        SZrState *state,
        SZrSemanticAnalyzer *analyzer,
        const SZrAstNode *borrowedAst);

TZrBool ZrLanguageServer_Diagnostic_HoldStrings(
        SZrState *state, SZrDiagnostic *diagnostic, SZrString *const *strings, TZrSize count);

void ZrLanguageServer_SemanticAnalyzer_ClearCachedDiagnosticRefs(
    SZrSemanticAnalyzer *analyzer);
void ZrLanguageServer_SemanticAnalyzer_ReleaseDiagnostics(
    SZrState *state,
    SZrSemanticAnalyzer *analyzer,
    TZrBool resetStorage);

TZrBool ZrLanguageServer_SemanticAnalyzer_IsAnalysisRoot(
    SZrAstNode *ast,
    const SZrAstNode *candidate);

TZrBool ZrLanguageServer_SemanticAnalyzer_PrepareState(SZrState *state,
                                                       SZrSemanticAnalyzer *analyzer,
                                                       SZrAstNode *ast);

TZrBool ZrLanguageServer_SemanticAnalyzer_BootstrapTypePrototypes(SZrState *state,
                                                                  SZrSemanticAnalyzer *analyzer,
                                                                  SZrAstNode *ast);

TZrBool ZrLanguageServer_SemanticAnalyzer_ProjectDeclaredType(
        SZrSemanticAnalyzer *analyzer,
        SZrAstNode *ownerTypeNode,
        SZrAstNode *functionNode,
        const SZrType *typeNode,
        SZrInferredType *outType,
        TZrBool *outFullyResolved);

TZrBool ZrLanguageServer_SemanticAnalyzer_BuildDeclaredTypeInferredType(
        SZrSemanticAnalyzer *analyzer,
        SZrAstNode *ownerTypeNode,
        SZrAstNode *functionNode,
        const SZrType *typeNode,
        SZrInferredType *outType);

SZrFunctionTypeInfo *
ZrLanguageServer_SemanticAnalyzer_RegisterCanonicalExternFunctionBindings(
        SZrState *state,
        SZrSemanticAnalyzer *analyzer,
        SZrAstNode *declarationNode,
        SZrExternFunctionDeclaration *funcDecl);

TZrBool ZrLanguageServer_SemanticAnalyzer_RegisterSymbolSemantics(SZrSemanticAnalyzer *analyzer,
                                                                  SZrSymbol *symbol,
                                                                  EZrSemanticSymbolKind semanticKind,
                                                                  const SZrInferredType *typeInfo,
                                                                  EZrSemanticTypeKind typeKind);

void ZrLanguageServer_SemanticAnalyzer_RegisterVariableTypeBinding(
        SZrState *state, SZrTypeEnvironment *typeEnv, SZrString *name,
        SZrInferredType *typeInfo, SZrSymbol *symbol);
void ZrLanguageServer_SemanticAnalyzer_RegisterDeclarationTypeBinding(
        SZrState *state, SZrSemanticAnalyzer *analyzer, SZrString *name,
        const SZrInferredType *typeInfo, SZrAstNode *declarationNode);

void ZrLanguageServer_SemanticAnalyzer_ConsumeCompilerErrorDiagnostic(SZrState *state,
                                                                      SZrSemanticAnalyzer *analyzer,
                                                                      SZrFileRange fallbackLocation);
void ZrLanguageServer_SemanticAnalyzer_ReportCannotInferExactType(
        SZrState *state,
        SZrSemanticAnalyzer *analyzer,
        SZrFileRange location);

void ZrLanguageServer_SemanticAnalyzer_RegisterTypecheckReceiverBindings(
        SZrState *state,
        SZrSemanticAnalyzer *analyzer,
        SZrAstNode *functionNode);

TZrBool ZrLanguageServer_SemanticAnalyzer_InferExactExpressionType(SZrState *state,
                                                                   SZrSemanticAnalyzer *analyzer,
                                                                   SZrAstNode *node,
                                                                   SZrInferredType *outType);

TZrBool ZrLanguageServer_SemanticAnalyzer_TryEvaluateConstantBooleanCondition(
        SZrSemanticAnalyzer *analyzer,
        SZrAstNode *node,
        TZrBool *outValue,
        SZrAstNode **outEvidenceNode);

void ZrLanguageServer_SemanticAnalyzer_RecordConstantLoopConditionFacts(
        SZrState *state,
        SZrSemanticAnalyzer *analyzer,
        SZrAstNode *conditionNode,
        SZrAstNode *bodyNode);

EZrSemanticReachabilityCause ZrLanguageServer_SemanticAnalyzer_ReachabilityCauseForExitNode(
        SZrAstNode *node);

TZrBool ZrLanguageServer_SemanticAnalyzer_StatementDefinitelyExits(
        SZrSemanticAnalyzer *analyzer,
        SZrAstNode *node);

ZR_LANGUAGE_SERVER_API SZrAstNode *ZrLanguageServer_SemanticAnalyzer_FindExpressionNodeAtPosition(
        SZrAstNode *node,
        SZrFileRange position);

const SZrSemanticExpressionFact *ZrLanguageServer_SemanticAnalyzer_FindExpressionFactAtPosition(
        SZrSemanticAnalyzer *analyzer,
        SZrFileRange position);

void ZrLanguageServer_SemanticAnalyzer_RegisterFieldSymbolFromAst(SZrState *state,
                                                                  SZrSemanticAnalyzer *analyzer,
                                                                  SZrAstNode *fieldNode,
                                                                  TZrLifetimeRegionId ownerRegionId,
                                                                  EZrDeterministicCleanupKind cleanupKind,
                                                                  TZrInt32 declarationOrder);

void ZrLanguageServer_SemanticAnalyzer_CollectSymbolsFromAst(SZrState *state,
                                                             SZrSemanticAnalyzer *analyzer,
                                                             SZrAstNode *node);

void ZrLanguageServer_SemanticAnalyzer_AppendSemanticQueryDiagnostics(SZrState *state,
                                                                     SZrSemanticAnalyzer *analyzer);
TZrBool ZrLanguageServer_SemanticAnalyzer_PublishCurrentCompilerQueryDiagnostic(
        SZrState *state,
        SZrSemanticAnalyzer *analyzer);

#endif
