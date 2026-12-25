#include "semantic/query/lsp_semantic_import_chain.h"

#include "interface/lsp_interface_internal.h"

#include "zr_vm_library/file.h"
#include "module/lsp_host_catalog.h"
#include "zr_vm_parser/semantic_query.h"
#include "zr_vm_parser/parser.h"
#include "semantic/query/lsp_semantic_query.h"

#include <ctype.h>
#include <string.h>

/** @brief 仅在引用目标没有打开文档快照时，把文件 URI 转为磁盘读取路径。 */
static TZrBool semantic_import_chain_uri_to_native_path(SZrString *uri, TZrChar *buffer, TZrSize bufferSize) {
    return ZrLanguageServer_Lsp_FileUriToNativePath(uri, buffer, bufferSize);
}

/** @brief 为跨文件引用查询取得当前 URI 的 AST；打开文档内容优先于磁盘内容。
 *  @note 返回的 analyzer 由 LSP 上下文持有；读取快照和磁盘缓冲区都在更新缓存后释放。 */
static TZrBool semantic_import_chain_try_get_analyzer_for_uri(SZrState *state,
                                                              SZrLspContext *context,
                                                              SZrString *uri,
                                                              SZrSemanticAnalyzer **outAnalyzer) {
    SZrSemanticAnalyzer *analyzer;
    SZrFileVersion *fileVersion;
    SZrFileVersionContentSnapshot snapshot = {0};
    TZrNativeString sourceBuffer = ZR_NULL;
    TZrSize sourceLength = 0;
    TZrSize sourceVersion = 0;
    TZrBool loadedFromDisk = ZR_FALSE;
    TZrBool hasSnapshot = ZR_FALSE;
    TZrChar nativePath[ZR_LIBRARY_MAX_PATH_LENGTH];

    if (outAnalyzer != ZR_NULL) {
        *outAnalyzer = ZR_NULL;
    }
    if (state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL || outAnalyzer == ZR_NULL) {
        return ZR_FALSE;
    }

    analyzer = ZrLanguageServer_Lsp_FindAnalyzer(state, context, uri);
    if (analyzer != ZR_NULL && analyzer->ast != ZR_NULL) {
        *outAnalyzer = analyzer;
        return ZR_TRUE;
    }

    /* 项目枚举会遇到未打开的源文件；已有文档则必须以编辑器快照为准，不能用旧磁盘文本覆盖。 */
    fileVersion = ZrLanguageServer_Lsp_GetDocumentFileVersion(context, uri);
    if (ZrLanguageServer_FileVersionContentSnapshot_Acquire(state, fileVersion, &snapshot)) {
        sourceBuffer = snapshot.content;
        sourceLength = snapshot.contentLength;
        sourceVersion = snapshot.version;
        hasSnapshot = ZR_TRUE;
    } else if (state->global != ZR_NULL &&
               semantic_import_chain_uri_to_native_path(uri, nativePath, sizeof(nativePath))) {
        sourceBuffer = ZrLibrary_File_ReadAll(state->global, nativePath);
        sourceLength = sourceBuffer != ZR_NULL ? strlen(sourceBuffer) : 0;
        loadedFromDisk = sourceBuffer != ZR_NULL;
    }

    if (sourceBuffer == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!ZrLanguageServer_Lsp_UpdateDocumentCore(state,
                                                 context,
                                                 uri,
                                                 sourceBuffer,
                                                 sourceLength,
                                                 sourceVersion,
                                                 ZR_FALSE)) {
        if (hasSnapshot) {
            ZrLanguageServer_FileVersionContentSnapshot_Free(state, &snapshot);
        }
        if (loadedFromDisk) {
            ZrCore_Memory_RawFreeWithType(state->global,
                                          sourceBuffer,
                                          sourceLength + 1,
                                          ZR_MEMORY_NATIVE_TYPE_NATIVE_STRING);
        }
        return ZR_FALSE;
    }

    if (loadedFromDisk) {
        ZrCore_Memory_RawFreeWithType(state->global,
                                      sourceBuffer,
                                      sourceLength + 1,
                                      ZR_MEMORY_NATIVE_TYPE_NATIVE_STRING);
    }
    if (hasSnapshot) {
        ZrLanguageServer_FileVersionContentSnapshot_Free(state, &snapshot);
    }

    analyzer = ZrLanguageServer_Lsp_FindAnalyzer(state, context, uri);
    if (analyzer != ZR_NULL && analyzer->ast != ZR_NULL) {
        *outAnalyzer = analyzer;
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

/** @brief 用源坐标判定光标是否落在别名或成员标识符上，兼容缺少字节偏移的 AST 范围。 */
static TZrBool semantic_import_chain_range_contains_position(SZrFileRange range, SZrFileRange position) {
    if (!ZrLanguageServer_Lsp_StringsEqual(range.source, position.source) &&
        range.source != ZR_NULL && position.source != ZR_NULL) {
        return ZR_FALSE;
    }

    if (range.start.offset > 0 && range.end.offset > 0 &&
        position.start.offset > 0 && position.end.offset > 0) {
        return range.start.offset <= position.start.offset && position.end.offset <= range.end.offset;
    }

    return (range.start.line < position.start.line ||
            (range.start.line == position.start.line && range.start.column <= position.start.column)) &&
           (position.end.line < range.end.line ||
            (position.end.line == range.end.line && position.end.column <= range.end.column));
}

/** @brief 将原生模块描述符里的名字纳入语义查询所使用的 SZrString 表示。 */
static SZrString *semantic_import_chain_create_const_string(SZrState *state, const TZrChar *text) {
    return state != ZR_NULL && text != ZR_NULL
               ? ZrCore_String_Create(state, (TZrNativeString)text, strlen(text))
               : ZR_NULL;
}

/** @brief 只有元数据明确把成员认作子模块时，才把其目标名交给下一段链查询。 */
static SZrString *semantic_import_chain_next_module_name(SZrState *state,
                                                         const SZrLspResolvedMetadataMember *resolvedMember) {
    if (state == ZR_NULL || resolvedMember == ZR_NULL ||
        resolvedMember->memberKind != ZR_LSP_METADATA_MEMBER_MODULE) {
        return ZR_NULL;
    }

    if (resolvedMember->moduleLinkDescriptor != ZR_NULL &&
        resolvedMember->moduleLinkDescriptor->moduleName != ZR_NULL) {
        return semantic_import_chain_create_const_string(state, resolvedMember->moduleLinkDescriptor->moduleName);
    }

    return resolvedMember->resolvedTypeText;
}

/** @brief 统一点号链、光标解析和引用扫描使用的成员元数据来源，避免各入口分别猜测模块链接。 */
static TZrBool semantic_import_chain_resolve_linked_member_internal(
    SZrState *state,
    SZrLspMetadataProvider *provider,
    SZrSemanticAnalyzer *analyzer,
    SZrLspProjectIndex *projectIndex,
    SZrString *moduleName,
    SZrString *memberName,
    SZrLspResolvedMetadataMember *outResolvedMember,
    SZrString **outNextModuleName) {
    if (outResolvedMember != ZR_NULL) {
        memset(outResolvedMember, 0, sizeof(*outResolvedMember));
    }
    if (outNextModuleName != ZR_NULL) {
        *outNextModuleName = ZR_NULL;
    }
    if (state == ZR_NULL || provider == ZR_NULL || analyzer == ZR_NULL || moduleName == ZR_NULL ||
        memberName == ZR_NULL || outResolvedMember == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!ZrLanguageServer_LspMetadataProvider_ResolveImportedMember(provider,
                                                                    analyzer,
                                                                    projectIndex,
                                                                    moduleName,
                                                                    memberName,
                                                                    outResolvedMember)) {
        return ZR_FALSE;
    }

    if (outNextModuleName != ZR_NULL) {
        *outNextModuleName = semantic_import_chain_next_module_name(state, outResolvedMember);
    }
    return ZR_TRUE;
}

/** @brief 将 AST 源位置转换为目标文档的 LSP 位置，交给调用方持有的引用结果数组。 */
static TZrBool semantic_import_chain_append_location(SZrState *state,
                                                     SZrLspMetadataProvider *provider,
                                                     SZrArray *result,
                                                     SZrString *uri,
                                                     SZrFileRange range) {
    SZrLspLocation *location;
    SZrLspContext *context = provider != ZR_NULL ? provider->context : ZR_NULL;

    if (state == ZR_NULL || result == ZR_NULL || uri == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!result->isValid) {
        ZrCore_Array_Init(state, result, sizeof(SZrLspLocation *), ZR_LSP_ARRAY_INITIAL_CAPACITY);
    }

    location = (SZrLspLocation *)ZrCore_Memory_RawMalloc(state->global, sizeof(SZrLspLocation));
    if (location == ZR_NULL) {
        return ZR_FALSE;
    }

    location->uri = uri;
    location->range = ZrLanguageServer_Lsp_RangeFromFileRangeForDocument(context, uri, range);

    ZrCore_Array_Push(state, result, &location);
    return ZR_TRUE;
}

TZrBool ZrLanguageServer_LspSemanticImportChain_IsBoundReceiver(
        SZrSemanticAnalyzer *analyzer, SZrAstNode *receiver, const SZrLspImportBinding *binding) {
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
            return ZR_FALSE;
        }
        range = symbol->selectionRange;
    }
    return range.start.offset == binding->aliasLocation.start.offset &&
           range.end.offset == binding->aliasLocation.end.offset;
}

/* The index-th type written directly on a node: an annotation, a return type, a base or a generic argument. */
static const SZrType *semantic_import_chain_written_type(const SZrAstNode *node, TZrSize index) {
    const SZrAstNodeArray *types = ZR_NULL;

    switch (node->type) {
        case ZR_AST_CLASS_DECLARATION:
            types = node->data.classDeclaration.inherits;
            break;
        case ZR_AST_GENERIC_TYPE:
            types = node->data.genericType.params;
            break;
        case ZR_AST_PARAMETER:
            return index == 0 ? node->data.parameter.typeInfo : ZR_NULL;
        case ZR_AST_VARIABLE_DECLARATION:
            return index == 0 ? node->data.variableDeclaration.typeInfo : ZR_NULL;
        case ZR_AST_FUNCTION_DECLARATION:
            return index == 0 ? node->data.functionDeclaration.returnType : ZR_NULL;
        case ZR_AST_LAMBDA_EXPRESSION:
            return index == 0 ? node->data.lambdaExpression.returnType : ZR_NULL;
        case ZR_AST_CLASS_FIELD:
            return index == 0 ? node->data.classField.typeInfo : ZR_NULL;
        case ZR_AST_CLASS_METHOD:
            return index == 0 ? node->data.classMethod.returnType : ZR_NULL;
        case ZR_AST_STRUCT_FIELD:
            return index == 0 ? node->data.structField.typeInfo : ZR_NULL;
        case ZR_AST_STRUCT_METHOD:
            return index == 0 ? node->data.structMethod.returnType : ZR_NULL;
        default:
            return ZR_NULL;
    }
    return types != ZR_NULL && types->nodes != ZR_NULL && index < types->count && types->nodes[index] != ZR_NULL &&
                           types->nodes[index]->type == ZR_AST_TYPE
                   ? &types->nodes[index]->data.type
                   : ZR_NULL;
}

/* A class can extend a class or implement an interface, but not a struct or an enum. */
static TZrBool semantic_import_chain_type_fits(const SZrAstNode *node, const SZrLspSemanticImportChainHit *hit) {
    EZrObjectPrototypeType kind = hit->resolvedMember.typeDescriptor->prototypeType;
    return node->type != ZR_AST_CLASS_DECLARATION || kind == ZR_OBJECT_PROTOTYPE_TYPE_CLASS ||
           kind == ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE;
}

/* A written type is a chain of SZrType names, not a primary expression. Use
 * the identifier ranges: the enclosing type node can start after the name. */
static TZrBool semantic_import_chain_host_type(SZrState *state, SZrLspMetadataProvider *provider,
                                               SZrSemanticAnalyzer *analyzer, SZrLspProjectIndex *project,
                                               SZrArray *bindings, const SZrType *type,
                                               const SZrFileRange *cursor, SZrString *targetName,
                                               SZrLspSemanticImportChainHit *hit) {
    if (!project || !project->hostCatalog || !type) {
        return ZR_FALSE;
    }
    SZrAstNode *receiver = type->name;
    if (!receiver || receiver->type != ZR_AST_IDENTIFIER_LITERAL || !type->subType || type->dimensions) {
        return ZR_FALSE;
    }
    const SZrType *last = type->subType;
    while (last->subType) {
        last = last->subType;
    }
    if (!last->name || last->name->type != ZR_AST_IDENTIFIER_LITERAL ||
        (cursor && !semantic_import_chain_range_contains_position(last->name->location, *cursor)) ||
        (targetName && !ZrLanguageServer_Lsp_StringsEqual(last->name->data.identifier.name, targetName))) {
        return ZR_FALSE;
    }
    SZrLspImportBinding *binding = ZrLanguageServer_LspProject_FindImportBindingByAlias(
            bindings, receiver->data.identifier.name);
    if (!binding || !binding->moduleName ||
        !ZrLanguageServer_LspSemanticImportChain_IsBoundReceiver(analyzer, receiver, binding)) {
        return ZR_FALSE;
    }

    SZrString *module = binding->moduleName;
    for (type = type->subType; type && module; type = type->subType) {
        const SZrAstNode *name = type->name;
        const ZrLibModuleDescriptor *host = ZrLspHostCatalog_Find(
                project->hostCatalog, ZrCore_String_GetNativeString(module));
        if (!host || !name || name->type != ZR_AST_IDENTIFIER_LITERAL || type->dimensions) {
            return ZR_FALSE;
        }
        SZrString *next = ZR_NULL;
        SZrLspResolvedMetadataMember member;
        if (!semantic_import_chain_resolve_linked_member_internal(
                state, provider, analyzer, project, module, name->data.identifier.name, &member, &next) ||
            member.module.nativeDescriptor != host) {
            return ZR_FALSE;
        }
        if (!type->subType && member.memberKind == ZR_LSP_METADATA_MEMBER_TYPE && member.typeDescriptor) {
            hit->moduleName = module;
            hit->memberName = name->data.identifier.name;
            hit->location = name->location;
            hit->resolvedMember = member;
            return ZR_TRUE;
        }
        module = next;
    }
    return ZR_FALSE;
}

/** @brief 从导入别名起逐段解析静态成员链，并在光标命中处停下供语义查询消费。
 *  @note 计算属性与非成员节点终止链；函数调用节点被略过，不负责表达式值的动态类型。 */
static TZrBool semantic_import_chain_resolve_primary_expression(SZrState *state,
                                                                SZrLspMetadataProvider *provider,
                                                                SZrSemanticAnalyzer *analyzer,
                                                                SZrLspProjectIndex *projectIndex,
                                                                SZrArray *bindings,
                                                                SZrAstNode *node,
                                                                SZrFileRange queryRange,
                                                                SZrLspSemanticImportChainHit *outHit) {
    SZrAstNode *receiverNode;
    SZrLspImportBinding *binding;
    SZrString *currentModuleName;

    if (outHit != ZR_NULL) {
        memset(outHit, 0, sizeof(*outHit));
    }
    if (state == ZR_NULL || provider == ZR_NULL || analyzer == ZR_NULL || bindings == ZR_NULL ||
        node == ZR_NULL || outHit == ZR_NULL || node->type != ZR_AST_PRIMARY_EXPRESSION) {
        return ZR_FALSE;
    }

    receiverNode = node->data.primaryExpression.property;
    if (receiverNode == ZR_NULL || receiverNode->type != ZR_AST_IDENTIFIER_LITERAL ||
        node->data.primaryExpression.members == ZR_NULL || node->data.primaryExpression.members->nodes == ZR_NULL ||
        node->data.primaryExpression.members->count == 0) {
        return ZR_FALSE;
    }

    binding = ZrLanguageServer_LspProject_FindImportBindingByAlias(bindings, receiverNode->data.identifier.name);
    if (binding == ZR_NULL) {
        return ZR_FALSE;
    }

    if (projectIndex && binding->moduleName &&
        ZrLspHostCatalog_Find(projectIndex->hostCatalog, ZrCore_String_GetNativeString(binding->moduleName)) &&
        !ZrLanguageServer_LspSemanticImportChain_IsBoundReceiver(analyzer, receiverNode, binding)) {
        return ZR_FALSE;
    }

    /* 别名来自同一 AST 的 import 声明；后续每一段只能由元数据确认其子模块身份。 */
    currentModuleName = binding->moduleName;
    if (semantic_import_chain_range_contains_position(receiverNode->location, queryRange)) {
        outHit->moduleName = currentModuleName;
        outHit->memberName = ZR_NULL;
        outHit->location = receiverNode->location;
        return ZR_TRUE;
    }

    for (TZrSize index = 0; index < node->data.primaryExpression.members->count; index++) {
        SZrAstNode *memberNode = node->data.primaryExpression.members->nodes[index];
        SZrLspResolvedMetadataMember resolvedMember;
        SZrString *nextModuleName;

        if (memberNode == ZR_NULL) {
            continue;
        }

        if (memberNode->type == ZR_AST_FUNCTION_CALL) {
            continue;
        }

        if (memberNode->type != ZR_AST_MEMBER_EXPRESSION ||
            memberNode->data.memberExpression.computed ||
            memberNode->data.memberExpression.property == ZR_NULL ||
            memberNode->data.memberExpression.property->type != ZR_AST_IDENTIFIER_LITERAL) {
            break;
        }

        if (!semantic_import_chain_resolve_linked_member_internal(state,
                                                                  provider,
                                                                  analyzer,
                                                                  projectIndex,
                                                                  currentModuleName,
                                                                  memberNode->data.memberExpression.property
                                                                      ->data.identifier.name,
                                                                  &resolvedMember,
                                                                  &nextModuleName)) {
            break;
        }

        if (semantic_import_chain_range_contains_position(
                memberNode->data.memberExpression.property->location,
                queryRange)) {
            outHit->moduleName = currentModuleName;
            outHit->memberName = memberNode->data.memberExpression.property->data.identifier.name;
            outHit->location = memberNode->data.memberExpression.property->location;
            outHit->resolvedMember = resolvedMember;
            return ZR_TRUE;
        }

        if (nextModuleName == ZR_NULL) {
            break;
        }

        currentModuleName = nextModuleName;
    }

    return ZR_FALSE;
}

/** @brief 反向扫描一个表达式中的导入链成员，将匹配的每个标识符加入引用结果。 */
static TZrBool semantic_import_chain_append_primary_expression_matches(SZrState *state,
                                                                       SZrLspMetadataProvider *provider,
                                                                       SZrSemanticAnalyzer *analyzer,
                                                                       SZrLspProjectIndex *projectIndex,
                                                                       SZrArray *bindings,
                                                                       const SZrAstNode *node,
                                                                       SZrString *uri,
                                                                       SZrString *targetModuleName,
                                                                       SZrString *targetMemberName,
                                                                       const ZrLibModuleDescriptor *host,
                                                                       SZrArray *result) {
    SZrAstNode *receiverNode;
    SZrLspImportBinding *binding;
    SZrString *currentModuleName;
    TZrBool appended = ZR_FALSE;

    if (state == ZR_NULL || provider == ZR_NULL || analyzer == ZR_NULL || bindings == ZR_NULL ||
        node == ZR_NULL || uri == ZR_NULL || targetModuleName == ZR_NULL || targetMemberName == ZR_NULL ||
        result == ZR_NULL || node->type != ZR_AST_PRIMARY_EXPRESSION) {
        return ZR_FALSE;
    }

    receiverNode = node->data.primaryExpression.property;
    if (receiverNode == ZR_NULL || receiverNode->type != ZR_AST_IDENTIFIER_LITERAL ||
        node->data.primaryExpression.members == ZR_NULL || node->data.primaryExpression.members->nodes == ZR_NULL ||
        node->data.primaryExpression.members->count == 0) {
        return ZR_FALSE;
    }

    binding = ZrLanguageServer_LspProject_FindImportBindingByAlias(bindings, receiverNode->data.identifier.name);
    if (!binding || !binding->moduleName) {
        return ZR_FALSE;
    }
    if (host && (!ZrLspHostCatalog_Find(projectIndex->hostCatalog, ZrCore_String_GetNativeString(binding->moduleName)) ||
                 !ZrLanguageServer_LspSemanticImportChain_IsBoundReceiver(analyzer, receiverNode, binding))) {
        return ZR_FALSE;
    }

    currentModuleName = binding->moduleName;
    for (TZrSize index = 0; index < node->data.primaryExpression.members->count; index++) {
        SZrAstNode *memberNode = node->data.primaryExpression.members->nodes[index];
        SZrLspResolvedMetadataMember resolvedMember;
        SZrString *memberName;
        SZrString *nextModuleName;

        if (memberNode == ZR_NULL) {
            continue;
        }

        if (!host && memberNode->type == ZR_AST_FUNCTION_CALL) {
            continue;
        }

        if (memberNode->type != ZR_AST_MEMBER_EXPRESSION ||
            memberNode->data.memberExpression.computed ||
            memberNode->data.memberExpression.property == ZR_NULL ||
            memberNode->data.memberExpression.property->type != ZR_AST_IDENTIFIER_LITERAL) {
            break;
        }

        memberName = memberNode->data.memberExpression.property->data.identifier.name;
        if (!semantic_import_chain_resolve_linked_member_internal(state,
                                                                  provider,
                                                                  analyzer,
                                                                  projectIndex,
                                                                  currentModuleName,
                                                                  memberName,
                                                                  &resolvedMember,
                                                                  &nextModuleName)) {
            break;
        }

        if ((!host || resolvedMember.module.nativeDescriptor == host) &&
            ZrLanguageServer_Lsp_StringsEqual(currentModuleName, targetModuleName) &&
            ZrLanguageServer_Lsp_StringsEqual(memberName, targetMemberName) &&
            semantic_import_chain_append_location(state,
                                                  provider,
                                                  result,
                                                  uri,
                                                  memberNode->data.memberExpression.property->location)) {
            appended = ZR_TRUE;
        }

        if (nextModuleName == ZR_NULL) {
            break;
        }

        currentModuleName = nextModuleName;
    }

    return appended;
}

static TZrBool semantic_import_chain_resolve_in_node_array(SZrState *state,
                                                           SZrLspMetadataProvider *provider,
                                                           SZrSemanticAnalyzer *analyzer,
                                                           SZrLspProjectIndex *projectIndex,
                                                           SZrArray *bindings,
                                                           SZrAstNodeArray *nodes,
                                                           SZrFileRange queryRange,
                                                           SZrLspSemanticImportChainHit *outHit);
static TZrBool semantic_import_chain_resolve_recursive(SZrState *state,
                                                       SZrLspMetadataProvider *provider,
                                                       SZrSemanticAnalyzer *analyzer,
                                                       SZrLspProjectIndex *projectIndex,
                                                       SZrArray *bindings,
                                                       SZrAstNode *node,
                                                       SZrFileRange queryRange,
                                                       SZrLspSemanticImportChainHit *outHit);
static TZrBool semantic_import_chain_append_in_node_array(SZrState *state,
                                                          SZrLspMetadataProvider *provider,
                                                          SZrSemanticAnalyzer *analyzer,
                                                          SZrLspProjectIndex *projectIndex,
                                                          SZrArray *bindings,
                                                          SZrAstNodeArray *nodes,
                                                          SZrString *uri,
                                                          SZrString *targetModuleName,
                                                          SZrString *targetMemberName,
                                                          SZrArray *result);
static TZrBool semantic_import_chain_append_recursive(SZrState *state,
                                                      SZrLspMetadataProvider *provider,
                                                      SZrSemanticAnalyzer *analyzer,
                                                      SZrLspProjectIndex *projectIndex,
                                                      SZrArray *bindings,
                                                      SZrAstNode *node,
                                                      SZrString *uri,
                                                      SZrString *targetModuleName,
                                                      SZrString *targetMemberName,
                                                      SZrArray *result);

/** @brief 按 AST 形状查找单个光标命中；找到第一处后可以停止搜索。 */
static TZrBool semantic_import_chain_resolve_recursive(SZrState *state,
                                                       SZrLspMetadataProvider *provider,
                                                       SZrSemanticAnalyzer *analyzer,
                                                       SZrLspProjectIndex *projectIndex,
                                                       SZrArray *bindings,
                                                       SZrAstNode *node,
                                                       SZrFileRange queryRange,
                                                       SZrLspSemanticImportChainHit *outHit) {
    if (node == ZR_NULL || outHit == ZR_NULL) {
        return ZR_FALSE;
    }

    if (semantic_import_chain_resolve_primary_expression(state,
                                                         provider,
                                                         analyzer,
                                                         projectIndex,
                                                         bindings,
                                                         node,
                                                         queryRange,
                                                         outHit)) {
        return ZR_TRUE;
    }

    switch (node->type) {
        case ZR_AST_SCRIPT:
            return semantic_import_chain_resolve_in_node_array(state,
                                                               provider,
                                                               analyzer,
                                                               projectIndex,
                                                               bindings,
                                                               node->data.script.statements,
                                                               queryRange,
                                                               outHit);
        case ZR_AST_BLOCK:
            return semantic_import_chain_resolve_in_node_array(state,
                                                               provider,
                                                               analyzer,
                                                               projectIndex,
                                                               bindings,
                                                               node->data.block.body,
                                                               queryRange,
                                                               outHit);
        case ZR_AST_FUNCTION_DECLARATION:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.functionDeclaration.body,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_STRUCT_METHOD:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.structMethod.body,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_STRUCT_META_FUNCTION:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.structMetaFunction.body,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_CLASS_DECLARATION:
            return semantic_import_chain_resolve_in_node_array(state, provider, analyzer, projectIndex,
                                                               bindings, node->data.classDeclaration.members,
                                                               queryRange, outHit);
        case ZR_AST_CLASS_METHOD:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.classMethod.body,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_CLASS_META_FUNCTION:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.classMetaFunction.body,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_PROPERTY_GET:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.propertyGet.body,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_PROPERTY_SET:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.propertySet.body,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_CLASS_PROPERTY:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.classProperty.modifier,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_VARIABLE_DECLARATION:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.variableDeclaration.value,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_STRUCT_FIELD:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.structField.init,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_CLASS_FIELD:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.classField.init,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_ENUM_MEMBER:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.enumMember.value,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_RETURN_STATEMENT:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.returnStatement.expr,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_EXPRESSION_STATEMENT:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.expressionStatement.expr,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_USING_STATEMENT:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.usingStatement.resource,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.usingStatement.body,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_BREAK_CONTINUE_STATEMENT:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.breakContinueStatement.expr,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_THROW_STATEMENT:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.throwStatement.expr,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_OUT_STATEMENT:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.outStatement.expr,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_TRY_CATCH_FINALLY_STATEMENT:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.tryCatchFinallyStatement.block,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_in_node_array(state,
                                                               provider,
                                                               analyzer,
                                                               projectIndex,
                                                               bindings,
                                                               node->data.tryCatchFinallyStatement.catchClauses,
                                                               queryRange,
                                                               outHit) ||
                   semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.tryCatchFinallyStatement.finallyBlock,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_CATCH_CLAUSE:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.catchClause.block,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_ASSIGNMENT_EXPRESSION:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.assignmentExpression.left,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.assignmentExpression.right,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_BINARY_EXPRESSION:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.binaryExpression.left,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.binaryExpression.right,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_LOGICAL_EXPRESSION:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.logicalExpression.left,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.logicalExpression.right,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_CONDITIONAL_EXPRESSION:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.conditionalExpression.test,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.conditionalExpression.consequent,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.conditionalExpression.alternate,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_UNARY_EXPRESSION:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.unaryExpression.argument,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_TYPE_CAST_EXPRESSION:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.typeCastExpression.expression,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_LAMBDA_EXPRESSION:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.lambdaExpression.block,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_IF_EXPRESSION:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.ifExpression.condition,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.ifExpression.thenExpr,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.ifExpression.elseExpr,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_SWITCH_EXPRESSION:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.switchExpression.expr,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_in_node_array(state,
                                                               provider,
                                                               analyzer,
                                                               projectIndex,
                                                               bindings,
                                                               node->data.switchExpression.cases,
                                                               queryRange,
                                                               outHit) ||
                   semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.switchExpression.defaultCase,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_SWITCH_CASE:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.switchCase.value,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.switchCase.block,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_SWITCH_DEFAULT:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.switchDefault.block,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_FUNCTION_CALL:
            return semantic_import_chain_resolve_in_node_array(state,
                                                               provider,
                                                               analyzer,
                                                               projectIndex,
                                                               bindings,
                                                               node->data.functionCall.args,
                                                               queryRange,
                                                               outHit);
        case ZR_AST_CONSTRUCT_EXPRESSION:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.constructExpression.target,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_in_node_array(state,
                                                               provider,
                                                               analyzer,
                                                               projectIndex,
                                                               bindings,
                                                               node->data.constructExpression.args,
                                                               queryRange,
                                                               outHit);
        case ZR_AST_PRIMARY_EXPRESSION:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.primaryExpression.property,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_in_node_array(state,
                                                               provider,
                                                               analyzer,
                                                               projectIndex,
                                                               bindings,
                                                               node->data.primaryExpression.members,
                                                               queryRange,
                                                               outHit);
        case ZR_AST_MEMBER_EXPRESSION:
            return node->data.memberExpression.computed
                       ? semantic_import_chain_resolve_recursive(state,
                                                                 provider,
                                                                 analyzer,
                                                                 projectIndex,
                                                                 bindings,
                                                                 node->data.memberExpression.property,
                                                                 queryRange,
                                                                 outHit)
                       : ZR_FALSE;
        case ZR_AST_ARRAY_LITERAL:
            return semantic_import_chain_resolve_in_node_array(state,
                                                               provider,
                                                               analyzer,
                                                               projectIndex,
                                                               bindings,
                                                               node->data.arrayLiteral.elements,
                                                               queryRange,
                                                               outHit);
        case ZR_AST_OBJECT_LITERAL:
            return semantic_import_chain_resolve_in_node_array(state,
                                                               provider,
                                                               analyzer,
                                                               projectIndex,
                                                               bindings,
                                                               node->data.objectLiteral.properties,
                                                               queryRange,
                                                               outHit);
        case ZR_AST_KEY_VALUE_PAIR:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.keyValuePair.key,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.keyValuePair.value,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_WHILE_LOOP:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.whileLoop.cond,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.whileLoop.block,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_FOR_LOOP:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.forLoop.init,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.forLoop.cond,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.forLoop.step,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.forLoop.block,
                                                           queryRange,
                                                           outHit);
        case ZR_AST_FOREACH_LOOP:
            return semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.foreachLoop.expr,
                                                           queryRange,
                                                           outHit) ||
                   semantic_import_chain_resolve_recursive(state,
                                                           provider,
                                                           analyzer,
                                                           projectIndex,
                                                           bindings,
                                                           node->data.foreachLoop.block,
                                                           queryRange,
                                                           outHit);
        default:
            break;
    }

    return ZR_FALSE;
}

/** @brief 遍历当前 AST 子树，收集匹配导入成员的所有位置，供项目导航聚合。
 *  BUG: 多子节点分支把有副作用的递归调用放在 || 左侧；例如二元表达式左侧命中后右侧不再访问，
 *  导致同一表达式中第二处成员引用遗漏。入口为项目导航的描述符成员引用查询。 */
static TZrBool semantic_import_chain_append_recursive(SZrState *state,
                                                      SZrLspMetadataProvider *provider,
                                                      SZrSemanticAnalyzer *analyzer,
                                                      SZrLspProjectIndex *projectIndex,
                                                      SZrArray *bindings,
                                                      SZrAstNode *node,
                                                      SZrString *uri,
                                                      SZrString *targetModuleName,
                                                      SZrString *targetMemberName,
                                                      SZrArray *result) {
    TZrBool appended = ZR_FALSE;

    if (node == ZR_NULL) {
        return ZR_FALSE;
    }

    appended = semantic_import_chain_append_primary_expression_matches(state,
                                                                       provider,
                                                                       analyzer,
                                                                       projectIndex,
                                                                       bindings,
                                                                       node,
                                                                       uri,
                                                                       targetModuleName,
                                                                       targetMemberName,
                                                                       ZR_NULL,
                                                                       result) ||
               appended;

    switch (node->type) {
        case ZR_AST_SCRIPT:
            return semantic_import_chain_append_in_node_array(state,
                                                              provider,
                                                              analyzer,
                                                              projectIndex,
                                                              bindings,
                                                              node->data.script.statements,
                                                              uri,
                                                              targetModuleName,
                                                              targetMemberName,
                                                              result) || appended;
        case ZR_AST_BLOCK:
            return semantic_import_chain_append_in_node_array(state,
                                                              provider,
                                                              analyzer,
                                                              projectIndex,
                                                              bindings,
                                                              node->data.block.body,
                                                              uri,
                                                              targetModuleName,
                                                              targetMemberName,
                                                              result) || appended;
        case ZR_AST_FUNCTION_DECLARATION:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.functionDeclaration.body,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_STRUCT_METHOD:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.structMethod.body,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_STRUCT_META_FUNCTION:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.structMetaFunction.body,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_CLASS_DECLARATION:
            return semantic_import_chain_append_in_node_array(state, provider, analyzer, projectIndex,
                                                              bindings, node->data.classDeclaration.members,
                                                              uri, targetModuleName, targetMemberName, result) || appended;
        case ZR_AST_CLASS_METHOD:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.classMethod.body,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_CLASS_META_FUNCTION:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.classMetaFunction.body,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_PROPERTY_GET:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.propertyGet.body,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_PROPERTY_SET:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.propertySet.body,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_CLASS_PROPERTY:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.classProperty.modifier,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_VARIABLE_DECLARATION:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.variableDeclaration.value,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_STRUCT_FIELD:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.structField.init,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_CLASS_FIELD:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.classField.init,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_ENUM_MEMBER:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.enumMember.value,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_RETURN_STATEMENT:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.returnStatement.expr,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_EXPRESSION_STATEMENT:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.expressionStatement.expr,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_USING_STATEMENT:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.usingStatement.resource,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.usingStatement.body,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   appended;
        case ZR_AST_BREAK_CONTINUE_STATEMENT:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.breakContinueStatement.expr,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_THROW_STATEMENT:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.throwStatement.expr,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_OUT_STATEMENT:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.outStatement.expr,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_TRY_CATCH_FINALLY_STATEMENT:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.tryCatchFinallyStatement.block,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_in_node_array(state,
                                                              provider,
                                                              analyzer,
                                                              projectIndex,
                                                              bindings,
                                                              node->data.tryCatchFinallyStatement.catchClauses,
                                                              uri,
                                                              targetModuleName,
                                                              targetMemberName,
                                                              result) ||
                   semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.tryCatchFinallyStatement.finallyBlock,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   appended;
        case ZR_AST_CATCH_CLAUSE:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.catchClause.block,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_ASSIGNMENT_EXPRESSION:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.assignmentExpression.left,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.assignmentExpression.right,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   appended;
        case ZR_AST_BINARY_EXPRESSION:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.binaryExpression.left,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.binaryExpression.right,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   appended;
        case ZR_AST_LOGICAL_EXPRESSION:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.logicalExpression.left,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.logicalExpression.right,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   appended;
        case ZR_AST_CONDITIONAL_EXPRESSION:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.conditionalExpression.test,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.conditionalExpression.consequent,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.conditionalExpression.alternate,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   appended;
        case ZR_AST_UNARY_EXPRESSION:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.unaryExpression.argument,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_TYPE_CAST_EXPRESSION:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.typeCastExpression.expression,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_LAMBDA_EXPRESSION:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.lambdaExpression.block,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_IF_EXPRESSION:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.ifExpression.condition,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.ifExpression.thenExpr,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.ifExpression.elseExpr,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   appended;
        case ZR_AST_SWITCH_EXPRESSION:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.switchExpression.expr,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_in_node_array(state,
                                                              provider,
                                                              analyzer,
                                                              projectIndex,
                                                              bindings,
                                                              node->data.switchExpression.cases,
                                                              uri,
                                                              targetModuleName,
                                                              targetMemberName,
                                                              result) ||
                   semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.switchExpression.defaultCase,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   appended;
        case ZR_AST_SWITCH_CASE:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.switchCase.value,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.switchCase.block,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   appended;
        case ZR_AST_SWITCH_DEFAULT:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.switchDefault.block,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) || appended;
        case ZR_AST_FUNCTION_CALL:
            return semantic_import_chain_append_in_node_array(state,
                                                              provider,
                                                              analyzer,
                                                              projectIndex,
                                                              bindings,
                                                              node->data.functionCall.args,
                                                              uri,
                                                              targetModuleName,
                                                              targetMemberName,
                                                              result) || appended;
        case ZR_AST_CONSTRUCT_EXPRESSION:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.constructExpression.target,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_in_node_array(state,
                                                              provider,
                                                              analyzer,
                                                              projectIndex,
                                                              bindings,
                                                              node->data.constructExpression.args,
                                                              uri,
                                                              targetModuleName,
                                                              targetMemberName,
                                                              result) ||
                   appended;
        case ZR_AST_PRIMARY_EXPRESSION:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.primaryExpression.property,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_in_node_array(state,
                                                              provider,
                                                              analyzer,
                                                              projectIndex,
                                                              bindings,
                                                              node->data.primaryExpression.members,
                                                              uri,
                                                              targetModuleName,
                                                              targetMemberName,
                                                              result) ||
                   appended;
        case ZR_AST_MEMBER_EXPRESSION:
            return node->data.memberExpression.computed
                       ? semantic_import_chain_append_recursive(state,
                                                                 provider,
                                                                 analyzer,
                                                                 projectIndex,
                                                                 bindings,
                                                                 node->data.memberExpression.property,
                                                                 uri,
                                                                 targetModuleName,
                                                                 targetMemberName,
                                                                 result) ||
                             appended
                       : appended;
        case ZR_AST_ARRAY_LITERAL:
            return semantic_import_chain_append_in_node_array(state,
                                                              provider,
                                                              analyzer,
                                                              projectIndex,
                                                              bindings,
                                                              node->data.arrayLiteral.elements,
                                                              uri,
                                                              targetModuleName,
                                                              targetMemberName,
                                                              result) || appended;
        case ZR_AST_OBJECT_LITERAL:
            return semantic_import_chain_append_in_node_array(state,
                                                              provider,
                                                              analyzer,
                                                              projectIndex,
                                                              bindings,
                                                              node->data.objectLiteral.properties,
                                                              uri,
                                                              targetModuleName,
                                                              targetMemberName,
                                                              result) || appended;
        case ZR_AST_KEY_VALUE_PAIR:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.keyValuePair.key,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.keyValuePair.value,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   appended;
        case ZR_AST_WHILE_LOOP:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.whileLoop.cond,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.whileLoop.block,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   appended;
        case ZR_AST_FOR_LOOP:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.forLoop.init,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.forLoop.cond,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.forLoop.step,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.forLoop.block,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   appended;
        case ZR_AST_FOREACH_LOOP:
            return semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.foreachLoop.expr,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          node->data.foreachLoop.block,
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   appended;
        default:
            break;
    }

    return appended;
}

/** @brief 对数组中的所有 AST 节点收集引用；局部命中不会提前结束整组扫描。 */
static TZrBool semantic_import_chain_append_in_node_array(SZrState *state,
                                                          SZrLspMetadataProvider *provider,
                                                          SZrSemanticAnalyzer *analyzer,
                                                          SZrLspProjectIndex *projectIndex,
                                                          SZrArray *bindings,
                                                          SZrAstNodeArray *nodes,
                                                          SZrString *uri,
                                                          SZrString *targetModuleName,
                                                          SZrString *targetMemberName,
                                                          SZrArray *result) {
    TZrBool appended = ZR_FALSE;

    if (nodes == ZR_NULL || nodes->nodes == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < nodes->count; index++) {
        appended = semantic_import_chain_append_recursive(state,
                                                          provider,
                                                          analyzer,
                                                          projectIndex,
                                                          bindings,
                                                          nodes->nodes[index],
                                                          uri,
                                                          targetModuleName,
                                                          targetMemberName,
                                                          result) ||
                   appended;
    }

    return appended;
}

/** @brief 在尚未形成完整 AST 成员节点的补全位置，从文本前缀还原导入子模块链。
 *  TODO: 当前按单字节 ctype 规则识别字母、数字及下划线；需对照词法器的标识符规则和补全用例，
 *  确认非 ASCII 别名或成员是否应进入此元数据路径。 */
static TZrBool semantic_import_chain_resolve_completion_module_internal(SZrState *state,
                                                                        SZrLspMetadataProvider *provider,
                                                                        SZrSemanticAnalyzer *analyzer,
                                                                        SZrLspProjectIndex *projectIndex,
                                                                        SZrArray *bindings,
                                                                        const TZrChar *content,
                                                                        TZrSize contentLength,
                                                                        TZrSize cursorOffset,
                                                                        SZrLspResolvedImportedModule *outResolvedModule) {
    TZrSize chainEnd;
    TZrSize chainStart;
    TZrSize parseIndex;
    SZrString *aliasName;
    SZrLspImportBinding *binding;
    SZrString *currentModuleName;

    if (outResolvedModule != ZR_NULL) {
        memset(outResolvedModule, 0, sizeof(*outResolvedModule));
    }
    if (state == ZR_NULL || provider == ZR_NULL || analyzer == ZR_NULL || bindings == ZR_NULL ||
        content == ZR_NULL || cursorOffset == 0 || cursorOffset > contentLength || outResolvedModule == ZR_NULL) {
        return ZR_FALSE;
    }

    chainEnd = cursorOffset;
    while (chainEnd > 0 &&
           isspace((unsigned char)content[chainEnd - 1]) &&
           content[chainEnd - 1] != '\n' &&
           content[chainEnd - 1] != '\r') {
        chainEnd--;
    }
    if (chainEnd == 0 || content[chainEnd - 1] != '.') {
        return ZR_FALSE;
    }

    chainEnd--;
    while (chainEnd > 0 &&
           isspace((unsigned char)content[chainEnd - 1]) &&
           content[chainEnd - 1] != '\n' &&
           content[chainEnd - 1] != '\r') {
        chainEnd--;
    }
    if (chainEnd == 0) {
        return ZR_FALSE;
    }

    chainStart = chainEnd;
    while (chainStart > 0) {
        TZrChar current = content[chainStart - 1];
        if (!isalnum((unsigned char)current) && current != '_' && current != '.') {
            break;
        }
        chainStart--;
    }
    if (chainStart >= chainEnd ||
        (!isalpha((unsigned char)content[chainStart]) && content[chainStart] != '_')) {
        return ZR_FALSE;
    }

    parseIndex = chainStart;
    while (parseIndex < chainEnd &&
           (isalnum((unsigned char)content[parseIndex]) || content[parseIndex] == '_')) {
        parseIndex++;
    }
    if (parseIndex == chainStart) {
        return ZR_FALSE;
    }

    aliasName = ZrCore_String_Create(state,
                                     (TZrNativeString)(content + chainStart),
                                     parseIndex - chainStart);
    if (aliasName == ZR_NULL) {
        return ZR_FALSE;
    }

    binding = ZrLanguageServer_LspProject_FindImportBindingByAlias(bindings, aliasName);
    if (binding == ZR_NULL) {
        return ZR_FALSE;
    }

    currentModuleName = binding->moduleName;
    while (parseIndex < chainEnd) {
        TZrSize memberStart;
        SZrString *memberName;
        SZrLspResolvedMetadataMember resolvedMember;
        SZrString *nextModuleName = ZR_NULL;

        if (content[parseIndex] != '.') {
            return ZR_FALSE;
        }
        parseIndex++;
        memberStart = parseIndex;
        while (parseIndex < chainEnd &&
               (isalnum((unsigned char)content[parseIndex]) || content[parseIndex] == '_')) {
            parseIndex++;
        }
        if (parseIndex == memberStart) {
            return ZR_FALSE;
        }

        memberName = ZrCore_String_Create(state,
                                          (TZrNativeString)(content + memberStart),
                                          parseIndex - memberStart);
        if (memberName == ZR_NULL) {
            return ZR_FALSE;
        }

        if (!semantic_import_chain_resolve_linked_member_internal(state,
                                                                  provider,
                                                                  analyzer,
                                                                  projectIndex,
                                                                  currentModuleName,
                                                                  memberName,
                                                                  &resolvedMember,
                                                                  &nextModuleName) ||
            nextModuleName == ZR_NULL) {
            return ZR_FALSE;
        }

        currentModuleName = nextModuleName;
    }

    return ZrLanguageServer_LspMetadataProvider_ResolveImportedModule(provider,
                                                                      analyzer,
                                                                      projectIndex,
                                                                      currentModuleName,
                                                                      outResolvedModule);
}

/** @brief 对外提供逐段元数据解析；由包装层建立 provider 后复用内部实现。 */
TZrBool ZrLanguageServer_LspSemanticImportChain_ResolveLinkedMember(
    SZrState *state,
    SZrLspContext *context,
    SZrSemanticAnalyzer *analyzer,
    SZrLspProjectIndex *projectIndex,
    SZrString *moduleName,
    SZrString *memberName,
    SZrLspResolvedMetadataMember *outResolvedMember,
    SZrString **outNextModuleName) {
    SZrLspMetadataProvider provider;

    if (state == ZR_NULL || context == ZR_NULL || analyzer == ZR_NULL || outResolvedMember == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrLanguageServer_LspMetadataProvider_Init(&provider, state, context);
    return semantic_import_chain_resolve_linked_member_internal(state,
                                                                &provider,
                                                                analyzer,
                                                                projectIndex,
                                                                moduleName,
                                                                memberName,
                                                                outResolvedMember,
                                                                outNextModuleName);
}

/** @brief 供语义补全入口把光标前的导入链指向可枚举成员的模块。 */
TZrBool ZrLanguageServer_LspSemanticImportChain_ResolveCompletionModuleAtOffset(
    SZrState *state,
    SZrLspContext *context,
    SZrLspProjectIndex *projectIndex,
    SZrSemanticAnalyzer *analyzer,
    SZrArray *bindings,
    const TZrChar *content,
    TZrSize contentLength,
    TZrSize cursorOffset,
    SZrLspResolvedImportedModule *outResolvedModule) {
    SZrLspMetadataProvider provider;

    if (state == ZR_NULL || context == ZR_NULL || analyzer == ZR_NULL || bindings == ZR_NULL ||
        outResolvedModule == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrLanguageServer_LspMetadataProvider_Init(&provider, state, context);
    return semantic_import_chain_resolve_completion_module_internal(state,
                                                                    &provider,
                                                                    analyzer,
                                                                    projectIndex,
                                                                    bindings,
                                                                    content,
                                                                    contentLength,
                                                                    cursorOffset,
                                                                    outResolvedModule);
}

typedef struct SZrHostTypeAtCursor {
    SZrState *state;
    SZrLspMetadataProvider *provider;
    SZrSemanticAnalyzer *analyzer;
    SZrLspProjectIndex *project;
    SZrArray *bindings;
    const SZrFileRange *cursor;
    SZrLspSemanticImportChainHit *hit;
    TZrBool found;
} SZrHostTypeAtCursor;

static TZrBool semantic_import_chain_visit_type_at_cursor(const SZrAstNode *node, void *userData) {
    SZrHostTypeAtCursor *query = userData;
    const SZrType *type;
    for (TZrSize i = 0; !query->found && (type = semantic_import_chain_written_type(node, i)); ++i) {
        SZrLspSemanticImportChainHit hit = {0};
        if (semantic_import_chain_host_type(query->state, query->provider, query->analyzer, query->project,
                                            query->bindings, type, query->cursor, ZR_NULL, &hit) &&
            semantic_import_chain_type_fits(node, &hit)) {
            *query->hit = hit;
            query->found = ZR_TRUE;
        }
    }
    return !query->found;
}

/** @brief 在当前 analyzer 的 AST 中找到光标上的导入链段；命中别名时不构造成员元数据。 */
TZrBool ZrLanguageServer_LspSemanticImportChain_ResolveAtRange(SZrState *state,
                                                               SZrLspContext *context,
                                                               SZrLspProjectIndex *projectIndex,
                                                               SZrSemanticAnalyzer *analyzer,
                                                               SZrArray *bindings,
                                                               SZrFileRange queryRange,
                                                               SZrLspSemanticImportChainHit *outHit) {
    SZrLspMetadataProvider provider;

    if (outHit != ZR_NULL) {
        memset(outHit, 0, sizeof(*outHit));
    }
    if (state == ZR_NULL || context == ZR_NULL || analyzer == ZR_NULL || analyzer->ast == ZR_NULL ||
        bindings == ZR_NULL || outHit == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrLanguageServer_LspMetadataProvider_Init(&provider, state, context);
    if (semantic_import_chain_resolve_recursive(state,
                                                   &provider,
                                                   analyzer,
                                                   projectIndex,
                                                   bindings,
                                                   analyzer->ast,
                                                   queryRange,
                                                   outHit)) {
        return ZR_TRUE;
    }

    SZrHostTypeAtCursor query = {.state = state, .provider = &provider, .analyzer = analyzer,
                                 .project = projectIndex, .bindings = bindings, .cursor = &queryRange, .hit = outHit};
    if (projectIndex != ZR_NULL && projectIndex->hostCatalog != ZR_NULL) {
        (void)ZrParser_Ast_Visit(analyzer->ast, semantic_import_chain_visit_type_at_cursor, &query);
    }
    return query.found;
}

typedef struct SZrHostReferenceScan {
    SZrLspMetadataProvider provider;
    SZrState *state;
    SZrLspProjectIndex *project;
    SZrString *module;
    SZrString *member;
    const ZrLibModuleDescriptor *host;
    SZrArray *result;
    SZrString *uri;
    SZrSemanticAnalyzer *analyzer;
    SZrArray bindings;
} SZrHostReferenceScan;

/* Finding a reference must not short-circuit siblings or nested arguments. */
static TZrBool semantic_import_chain_visit_host(const SZrAstNode *node, void *userData) {
    SZrHostReferenceScan *scan = userData;
    if (node->type == ZR_AST_PRIMARY_EXPRESSION) {
        semantic_import_chain_append_primary_expression_matches(
                scan->state, &scan->provider, scan->analyzer, scan->project, &scan->bindings,
                node, scan->uri, scan->module, scan->member, scan->host, scan->result);
    }
    const SZrType *type;
    for (TZrSize i = 0; scan->host->typeCount && (type = semantic_import_chain_written_type(node, i)); ++i) {
        SZrLspSemanticImportChainHit hit = {0};
        if (semantic_import_chain_host_type(scan->state, &scan->provider, scan->analyzer, scan->project,
                                            &scan->bindings, type, ZR_NULL, scan->member, &hit) &&
            hit.resolvedMember.module.nativeDescriptor == scan->host &&
            semantic_import_chain_type_fits(node, &hit)) {
            semantic_import_chain_append_location(scan->state, &scan->provider, scan->result,
                                                  scan->uri, hit.location);
        }
    }
    return !ZrLanguageServer_LspContext_IsRequestCancellationRequested(scan->provider.context);
}

TZrBool ZrLanguageServer_LspSemanticImportChain_AppendHostReferences(
        SZrState *state, SZrLspContext *context, SZrLspProjectIndex *project,
        SZrString *module, SZrString *member, const ZrLibModuleDescriptor *host, SZrArray *result) {
    SZrHostReferenceScan scan = {.state = state, .project = project, .module = module,
                                 .member = member, .host = host, .result = result};
    SZrArray uris = {0};
    TZrBool ok = ZrLanguageServer_LspProject_CollectOwnedSourceUris(state, context, project, &uris);
    ZrLanguageServer_LspMetadataProvider_Init(&scan.provider, state, context);
    for (TZrSize i = 0; ok && i < uris.length; ++i) {
        scan.uri = *(SZrString **)ZrCore_Array_Get(&uris, i);
        if (!ZrLanguageServer_LspSemanticQuery_TryGetAnalyzerForUri(state, context, scan.uri, &scan.analyzer) ||
            !scan.analyzer || !scan.analyzer->ast || !scan.analyzer->semanticContext) {
            continue;
        }
        SZrFileVersion *version = ZrLanguageServer_Lsp_GetDocumentFileVersion(context, scan.uri);
        /* Error recovery can attach a shadowed receiver to the outer import. */
        if (!version || version->usesFallbackAst || version->parserDiagnostics.length) {
            continue;
        }
        ZrCore_Array_Init(state, &scan.bindings, sizeof(SZrLspImportBinding *), ZR_LSP_SMALL_ARRAY_INITIAL_CAPACITY);
        ZrLanguageServer_LspProject_CollectImportBindings(state, scan.analyzer->ast, &scan.bindings);
        ok = ZrParser_Ast_Visit(scan.analyzer->ast, semantic_import_chain_visit_host, &scan);
        ZrLanguageServer_LspProject_FreeImportBindings(state, &scan.bindings);
    }
    ZrCore_Array_Free(state, &uris);
    return ok && result->length > 0;
}

/** @brief 从项目源文件收集某模块成员的语义导入链引用，必要时先建立目标 URI 的 analyzer。
 *  BUG: 无匹配文件返回 FALSE，而项目导航的单文件回调将 FALSE 解释为扫描失败并停止目录遍历；
 *  项目中先遇到不引用该成员的 .zr 文件时，后续文件的真实引用会被漏掉。 */
TZrBool ZrLanguageServer_LspSemanticImportChain_AppendMatchingLocationsForUri(SZrState *state,
                                                                              SZrLspContext *context,
                                                                              SZrLspProjectIndex *projectIndex,
                                                                              SZrString *uri,
                                                                              SZrString *moduleName,
                                                                              SZrString *memberName,
                                                                              SZrArray *result) {
    SZrSemanticAnalyzer *analyzer = ZR_NULL;
    SZrArray bindings;
    SZrLspMetadataProvider provider;
    TZrBool appended = ZR_FALSE;

    if (state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL || moduleName == ZR_NULL ||
        memberName == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!semantic_import_chain_try_get_analyzer_for_uri(state, context, uri, &analyzer) ||
        analyzer == ZR_NULL || analyzer->ast == ZR_NULL) {
        return ZR_FALSE;
    }

    if (projectIndex == ZR_NULL) {
        projectIndex = ZrLanguageServer_Lsp_ProjectEnsureProjectForUri(state, context, uri);
    }

    ZrCore_Array_Init(state, &bindings, sizeof(SZrLspImportBinding *), ZR_LSP_SMALL_ARRAY_INITIAL_CAPACITY);
    ZrLanguageServer_LspProject_CollectImportBindings(state, analyzer->ast, &bindings);
    ZrLanguageServer_LspMetadataProvider_Init(&provider, state, context);
    appended = semantic_import_chain_append_recursive(state,
                                                      &provider,
                                                      analyzer,
                                                      projectIndex,
                                                      &bindings,
                                                      analyzer->ast,
                                                      uri,
                                                      moduleName,
                                                      memberName,
                                                      result);
    ZrLanguageServer_LspProject_FreeImportBindings(state, &bindings);
    return appended;
}

/** @brief 光标解析只需首个匹配节点；用于解析器产生的语句和表达式数组。 */
static TZrBool semantic_import_chain_resolve_in_node_array(SZrState *state,
                                                           SZrLspMetadataProvider *provider,
                                                           SZrSemanticAnalyzer *analyzer,
                                                           SZrLspProjectIndex *projectIndex,
                                                           SZrArray *bindings,
                                                           SZrAstNodeArray *nodes,
                                                           SZrFileRange queryRange,
                                                           SZrLspSemanticImportChainHit *outHit) {
    if (nodes == ZR_NULL || nodes->nodes == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < nodes->count; index++) {
        if (semantic_import_chain_resolve_recursive(state,
                                                    provider,
                                                    analyzer,
                                                    projectIndex,
                                                    bindings,
                                                    nodes->nodes[index],
                                                    queryRange,
                                                    outHit)) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}
