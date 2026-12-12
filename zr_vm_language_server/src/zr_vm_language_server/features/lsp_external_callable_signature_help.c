#include "features/lsp_external_callable_signature_help.h"

#include "semantic/lsp_external_callable_contract.h"
#include "semantic/query/lsp_semantic_import_chain.h"
#include "module/lsp_host_catalog.h"
#include "semantic/query/lsp_semantic_query.h"
#include "zr_vm_parser/semantic_query.h"

#include <stdio.h>
#include <string.h>

/* 读取实参事实文档时适配 VM 短串与长串布局；字节仍归当前 VM 状态所有。 */
static const TZrChar *external_signature_string_text(SZrString *value) {
    if (value == ZR_NULL) {
        return ZR_NULL;
    }
    return value->shortStringLength < ZR_VM_LONG_STRING_FLAG
                   ? ZrCore_String_GetNativeStringShort(value)
                   : ZrCore_String_GetNativeString(value);
}

/* 外部参数说明由 descriptor 和当前调用事实共同组成；任一来源缺失时保留另一来源。 */
static SZrString *external_signature_parameter_documentation(
        SZrState *state,
        SZrSemanticAnalyzer *analyzer,
        SZrAstNode *argumentNode,
        const TZrChar *descriptorDocumentation) {
    SZrString *argumentDocumentation =
            argumentNode != ZR_NULL
                    ? ZrLanguageServer_Lsp_BuildSignatureArgumentSemanticFactDocumentation(
                              state, analyzer, argumentNode)
                    : ZR_NULL;
    const TZrChar *argumentText =
            external_signature_string_text(argumentDocumentation);
    SZrString *result;
    TZrChar *buffer;
    TZrSize descriptorLength;
    TZrSize argumentLength;
    TZrSize totalLength;

    if (descriptorDocumentation == ZR_NULL ||
        descriptorDocumentation[0] == '\0') {
        return argumentDocumentation;
    }
    if (argumentText == ZR_NULL || argumentText[0] == '\0') {
        return ZrCore_String_Create(
                state,
                (TZrNativeString)descriptorDocumentation,
                strlen(descriptorDocumentation));
    }

    descriptorLength = strlen(descriptorDocumentation);
    argumentLength = strlen(argumentText);
    totalLength = descriptorLength + 2U + argumentLength;
    buffer = (TZrChar *)ZrCore_Memory_RawMalloc(
            state->global, totalLength + 1U);
    if (buffer == ZR_NULL) {
        return ZR_NULL;
    }
    snprintf(buffer,
             totalLength + 1U,
             "%s\n\n%s",
             descriptorDocumentation,
             argumentText);
    result = ZrCore_String_Create(state, buffer, totalLength);
    ZrCore_Memory_RawFree(state->global, buffer, totalLength + 1U);
    return result;
}

/* Resolve 只构造一个候选签名；后续参数投影必须追加到该候选而非创建第二个视图。 */
static SZrLspSignatureInformation *external_signature_first(
        SZrLspSignatureHelp *help) {
    SZrLspSignatureInformation **signaturePtr;

    if (help == ZR_NULL || help->signatures.length == 0U) {
        return ZR_NULL;
    }
    signaturePtr = (SZrLspSignatureInformation **)ZrCore_Array_Get(
            &help->signatures, 0U);
    return signaturePtr != ZR_NULL ? *signaturePtr : ZR_NULL;
}

/* 参数标签复用 hover 使用的闭合 contract；失败由 Resolve 销毁整条签名。 */
static TZrBool external_signature_append_parameters(
        SZrState *state,
        SZrSemanticAnalyzer *analyzer,
        const SZrLspExternalCallableContract *contract,
        SZrAstNodeArray *argumentNodes,
        SZrLspSignatureHelp *help) {
    SZrLspSignatureInformation *signature = external_signature_first(help);

    if (state == ZR_NULL || analyzer == ZR_NULL || contract == ZR_NULL ||
        signature == ZR_NULL) {
        return ZR_FALSE;
    }
    if (contract->documentation != ZR_NULL && contract->documentation[0] != '\0') {
        signature->documentation = ZrCore_String_Create(
                state, (TZrNativeString)contract->documentation, strlen(contract->documentation));
        if (signature->documentation == ZR_NULL) {
            return ZR_FALSE;
        }
    }
    for (TZrSize index = 0U; index < contract->parameterCount; index++) {
        SZrLspParameterInformation *parameter;
        TZrChar label[ZR_LSP_TEXT_BUFFER_LENGTH];
        SZrAstNode *argumentNode =
                argumentNodes != ZR_NULL && index < argumentNodes->count
                        ? argumentNodes->nodes[index]
                        : ZR_NULL;

        if (!ZrLanguageServer_LspExternalCallableContract_FormatParameter(
                    contract, index, label, sizeof(label))) {
            return ZR_FALSE;
        }
        parameter = (SZrLspParameterInformation *)ZrCore_Memory_RawMalloc(
                state->global, sizeof(SZrLspParameterInformation));
        if (parameter == ZR_NULL) {
            return ZR_FALSE;
        }
        memset(parameter, 0, sizeof(*parameter));
        parameter->label = ZrCore_String_Create(state, label, strlen(label));
        parameter->documentation = external_signature_parameter_documentation(
                state,
                analyzer,
                argumentNode,
                contract->parameters[index].documentation);
        if (parameter->label == ZR_NULL) {
            ZrCore_Memory_RawFree(
                    state->global, parameter, sizeof(*parameter));
            return ZR_FALSE;
        }
        ZrCore_Array_Push(state, &signature->parameters, &parameter);
    }
    return ZR_TRUE;
}

static TZrBool external_signature_build(
        SZrState *state, SZrSemanticAnalyzer *analyzer, const SZrLspExternalCallableContract *contract,
        SZrAstNodeArray *argumentNodes, TZrInt32 activeParameter, SZrLspSignatureHelp **result) {
    TZrChar label[ZR_LSP_LONG_TEXT_BUFFER_LENGTH];
    if (!ZrLanguageServer_LspExternalCallableContract_Format(
                contract, label, sizeof(label)) ||
        !ZrLanguageServer_LspSignatureHelp_PopulateFromLabel(
                state,
                analyzer,
                label,
                ZR_NULL,
                ZR_NULL,
                ZR_NULL,
                activeParameter,
                result) ||
        *result == ZR_NULL ||
        !external_signature_append_parameters(
                state, analyzer, contract, argumentNodes, *result)) {
        if (*result != ZR_NULL) {
            ZrLanguageServer_LspSignatureHelp_Free(state, *result);
            *result = ZR_NULL;
        }
        return ZR_FALSE;
    }
    return ZR_TRUE;
}

void ZrLanguageServer_LspExternalCallableSignatureHelp_OpenCall(
        SZrState *state, SZrLspContext *context, SZrString *uri, SZrAstNode *ast,
        SZrAstNode *primary, TZrSize memberCount, TZrInt32 activeParameter,
        SZrLspSignatureHelp **result) {
    SZrLspProjectIndex *project = ZrLanguageServer_LspProject_GetOrCreateForUri(state, context, uri);
    if (!project || !project->hostCatalog || !primary || primary->type != ZR_AST_PRIMARY_EXPRESSION ||
        !primary->data.primaryExpression.members || !memberCount ||
        memberCount > primary->data.primaryExpression.members->count) {
        return;
    }
    SZrAstNode *receiver = primary->data.primaryExpression.property;
    if (!receiver || receiver->type != ZR_AST_IDENTIFIER_LITERAL) {
        return;
    }
    SZrArray bindings = {0};
    ZrCore_Array_Init(state, &bindings, sizeof(SZrLspImportBinding *), ZR_LSP_SMALL_ARRAY_INITIAL_CAPACITY);
    ZrLanguageServer_LspProject_CollectImportBindings(state, ast, &bindings);
    SZrLspImportBinding *binding = ZrLanguageServer_LspProject_FindImportBindingByAlias(
            &bindings, receiver->data.identifier.name);
    SZrSemanticAnalyzer *analyzer = ZR_NULL;
    if (!binding || !binding->moduleName || !ZrLspHostCatalog_Find(
                project->hostCatalog, ZrCore_String_GetNativeString(binding->moduleName))) {
        goto cleanup;
    }
    analyzer = ZrLanguageServer_SemanticAnalyzer_New(state);
    if (!analyzer || !ZrLanguageServer_SemanticAnalyzer_Analyze(state, analyzer, ast)) {
        goto cleanup;
    }
    const SZrSemanticReferenceFact *decl = ZrParser_SemanticQuery_DefinitionOf(
            analyzer->semanticContext, receiver->location, ZR_NULL);
    /* A nested argument may lack a reference fact if the outer function is
     * metadata-only. Require the exact local declaration, not a name match. */
    SZrFileRange range;
    if (decl) {
        range = decl->range;
    } else {
        SZrSymbol *symbol = ZrLanguageServer_SymbolTable_LookupAtPosition(
                analyzer->symbolTable, receiver->data.identifier.name, receiver->location);
        if (!symbol) {
            goto cleanup;
        }
        range = symbol->selectionRange;
    }
    if (range.start.offset != binding->aliasLocation.start.offset ||
        range.end.offset != binding->aliasLocation.end.offset) {
        goto cleanup;
    }
    SZrString *module = binding->moduleName;
    SZrLspResolvedMetadataMember resolved;
    for (TZrSize i = 0; i < memberCount; ++i) {
        SZrAstNode *member = primary->data.primaryExpression.members->nodes[i];
        const ZrLibModuleDescriptor *descriptor = module ? ZrLspHostCatalog_Find(
                project->hostCatalog, ZrCore_String_GetNativeString(module)) : ZR_NULL;
        if (!descriptor || !member || member->type != ZR_AST_MEMBER_EXPRESSION ||
            member->data.memberExpression.computed || !member->data.memberExpression.property ||
            member->data.memberExpression.property->type != ZR_AST_IDENTIFIER_LITERAL ||
            !ZrLanguageServer_LspSemanticImportChain_ResolveLinkedMember(
                    state, context, analyzer, project, module,
                    member->data.memberExpression.property->data.identifier.name, &resolved, &module) ||
            resolved.module.nativeDescriptor != descriptor) {
            goto cleanup;
        }
    }
    SZrLspExternalCallableContract contract;
    if (resolved.memberKind == ZR_LSP_METADATA_MEMBER_FUNCTION &&
        ZrLanguageServer_LspExternalCallableContract_FromResolvedMember(&resolved, &contract)) {
        external_signature_build(state, analyzer, &contract, ZR_NULL, activeParameter, result);
    }
cleanup:
    if (analyzer) {
        ZrLanguageServer_SemanticAnalyzer_Free(state, analyzer);
    }
    ZrLanguageServer_LspProject_FreeImportBindings(state, &bindings);
}

/* 外部签名视图只接受原生 builtin / descriptor plugin 的确定元数据身份。
 * UNAVAILABLE 阻止上层回退到 AST 或名称猜测；NOT_EXTERNAL 才允许尝试其他来源。 */
EZrLspExternalCallableSignatureStatus
ZrLanguageServer_LspExternalCallableSignatureHelp_Resolve(
        SZrState *state,
        SZrLspContext *context,
        SZrSemanticAnalyzer *analyzer,
        SZrString *uri,
        SZrFileRange calleeRange,
        SZrAstNodeArray *argumentNodes,
        TZrInt32 activeParameter,
        SZrLspSignatureHelp **result) {
    SZrLspSemanticQuery query;
    SZrLspRange lspRange;
    SZrLspExternalCallableContract contract;
    SZrParserSemanticCallQuery callQuery;
    EZrLspExternalCallableSignatureStatus status =
            ZR_LSP_EXTERNAL_CALLABLE_SIGNATURE_NOT_EXTERNAL;

    if (state == ZR_NULL || context == ZR_NULL || analyzer == ZR_NULL ||
        uri == ZR_NULL || result == ZR_NULL) {
        return ZR_LSP_EXTERNAL_CALLABLE_SIGNATURE_UNAVAILABLE;
    }

    ZrLanguageServer_LspSemanticQuery_Init(&query);
    lspRange = ZrLanguageServer_Lsp_RangeFromFileRangeForDocument(
            context, uri, calleeRange);
    /* The AST already located the callee token. Like hover, inspect its first
     * character, not a navigation caret that requires an executable identity. */
    if (!ZrLanguageServer_LspSemanticQuery_ResolveHoverAtPosition(
                state, context, uri, lspRange.start, &query) ||
        (query.sourceKind != ZR_LSP_IMPORTED_MODULE_SOURCE_NATIVE_BUILTIN &&
         query.sourceKind !=
                 ZR_LSP_IMPORTED_MODULE_SOURCE_NATIVE_DESCRIPTOR_PLUGIN)) {
        goto cleanup;
    }

    if (query.kind != ZR_LSP_SEMANTIC_QUERY_TARGET_IMPORTED_MEMBER &&
        query.kind !=
                ZR_LSP_SEMANTIC_QUERY_TARGET_EXTERNAL_METADATA_TYPE_MEMBER) {
        goto cleanup;
    }

    status = ZR_LSP_EXTERNAL_CALLABLE_SIGNATURE_UNAVAILABLE;
    /* 方法还需 parser 的调用类型证实接收者契约；静态方法交回上层现有路径。 */
    if (query.resolvedMember.memberKind == ZR_LSP_METADATA_MEMBER_FUNCTION) {
        if (!ZrLanguageServer_LspExternalCallableContract_FromResolvedMember(
                    &query.resolvedMember, &contract)) {
            goto cleanup;
        }
    } else if (query.resolvedMember.memberKind ==
                       ZR_LSP_METADATA_MEMBER_METHOD) {
        if (query.resolvedMember.methodDescriptor != ZR_NULL &&
            query.resolvedMember.methodDescriptor->isStatic) {
            status = ZR_LSP_EXTERNAL_CALLABLE_SIGNATURE_NOT_EXTERNAL;
            goto cleanup;
        }
        if (analyzer->semanticContext == ZR_NULL ||
            !ZrParser_SemanticQuery_CallAt(
                    analyzer->semanticContext,
                    calleeRange,
                    ZR_NULL,
                    &callQuery) ||
            !ZrLanguageServer_LspExternalCallableContract_FromResolvedMethod(
                    &query.resolvedMember,
                    analyzer->semanticContext,
                    callQuery.callableTypeId,
                    &contract)) {
            goto cleanup;
        }
    } else {
        status = ZR_LSP_EXTERNAL_CALLABLE_SIGNATURE_NOT_EXTERNAL;
        goto cleanup;
    }

    if (!external_signature_build(state, analyzer, &contract, argumentNodes, activeParameter, result)) {
        goto cleanup;
    }
    status = ZR_LSP_EXTERNAL_CALLABLE_SIGNATURE_RESOLVED;

cleanup:
    ZrLanguageServer_LspSemanticQuery_Free(state, &query);
    return status;
}
