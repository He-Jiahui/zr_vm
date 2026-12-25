#include "metadata/lsp_metadata_provider.h"
#include "metadata/lsp_virtual_document_identity.h"
#include "interface/lsp_canonical_symbol_display.h"
#include "interface/lsp_interface_internal.h"
#include "features/lsp_virtual_documents.h"
#include "metadata/lsp_native_declaration_projection.h"
#include "semantic/lsp_external_callable_contract.h"
#include "semantic/lsp_property_contract.h"

#include "zr_vm_library/file.h"
#include "zr_vm_library/native_registry.h"
#include "zr_vm_parser/semantic_query.h"
#include "zr_vm_parser/type_inference.h"

#include <ctype.h>
#include <string.h>

/* 本层把 parser 原型、项目源码、二进制元数据和原生 descriptor 合成 LSP 视图；
 * provider 本身只借用请求上下文，缓存与对象生命期仍归各来源管理。 */
static const TZrChar *metadata_provider_string_text(SZrString *value);
static TZrBool metadata_provider_try_get_analyzer_for_uri(SZrState *state,
                                                          SZrLspContext *context,
                                                          SZrString *uri,
                                                          SZrSemanticAnalyzer **outAnalyzer);

/* 类型不可精确推断时明确展示失败，避免 hover/补全把 object 误称为确切类型。 */
static const TZrChar *metadata_provider_exact_type_failure_text(void) {
    return "cannot infer exact type";
}

static TZrBool metadata_provider_type_text_is_specific(const TZrChar *typeText) {
    return typeText != ZR_NULL && typeText[0] != '\0' &&
           strcmp(typeText, metadata_provider_exact_type_failure_text()) != 0 &&
           strcmp(typeText, "object") != 0 &&
           strcmp(typeText, "unknown") != 0;
}

static SZrFileRange metadata_provider_module_entry_range(SZrString *uri) {
    SZrFilePosition start = ZrParser_FilePosition_Create(0, 1, 1);
    return ZrParser_FileRange_Create(start, start, uri);
}

static const TZrChar *metadata_provider_string_text(SZrString *value) {
    if (value == ZR_NULL) {
        return ZR_NULL;
    }

    return value->shortStringLength < ZR_VM_LONG_STRING_FLAG
               ? ZrCore_String_GetNativeStringShort(value)
               : ZrCore_String_GetNativeString(value);
}

/* FFI 包装源码须在 hover 中保留其外部来源语义，而非伪装为普通项目源码。 */
static const TZrChar *metadata_provider_hover_source_text(const SZrLspResolvedMetadataMember *resolvedMember,
                                                          const TZrChar *defaultText) {
    if (resolvedMember != ZR_NULL &&
        resolvedMember->module.sourceKind == ZR_LSP_IMPORTED_MODULE_SOURCE_FFI_SOURCE_WRAPPER) {
        return "ffi extern";
    }

    return defaultText;
}

static const TZrChar *metadata_provider_type_text_or_failure(const TZrChar *typeText) {
    return metadata_provider_type_text_is_specific(typeText)
               ? typeText
               : metadata_provider_exact_type_failure_text();
}

/* 将借来的原生类型文本复制成 GC 字符串；后续可释放临时二进制来源。 */
static void metadata_provider_set_type_text(SZrState *state,
                                            SZrLspResolvedMetadataMember *outResolved,
                                            const TZrChar *typeText) {
    const TZrChar *storedTypeText;

    if (state == ZR_NULL || outResolved == ZR_NULL) {
        return;
    }

    storedTypeText = metadata_provider_type_text_or_failure(typeText);
    outResolved->resolvedTypeText =
        ZrCore_String_Create(state, (TZrNativeString)storedTypeText, strlen(storedTypeText));
}

static void metadata_provider_set_type_text_from_symbol(
        SZrState *state,
        SZrSemanticAnalyzer *analyzer,
        SZrLspResolvedMetadataMember *outResolved,
        SZrSymbol *symbol) {
    TZrChar typeBuffer[ZR_LSP_TYPE_BUFFER_LENGTH];

    if (state == ZR_NULL || analyzer == ZR_NULL || outResolved == ZR_NULL ||
        symbol == ZR_NULL) {
        return;
    }

    metadata_provider_set_type_text(state,
                                    outResolved,
                                    ZrLanguageServer_Lsp_FormatSymbolCanonicalDeclarationType(
                                        analyzer,
                                        symbol,
                                        typeBuffer,
                                        sizeof(typeBuffer))
                                        ? typeBuffer
                                        : ZR_NULL);
}

static SZrString *metadata_provider_create_markdown_text(SZrState *state, const TZrChar *text) {
    return state != ZR_NULL && text != ZR_NULL
               ? ZrCore_String_Create(state, (TZrNativeString)text, strlen(text))
               : ZR_NULL;
}

/* AST 偏移与文档快照按字节对齐，LSP UTF-16 坐标在输出边界再转换。 */
static SZrFilePosition metadata_provider_file_position_from_offset(const TZrChar *content,
                                                                   TZrSize contentLength,
                                                                   TZrSize offset) {
    TZrInt32 line = 1;
    TZrInt32 column = 1;

    if (content == ZR_NULL) {
        return ZrParser_FilePosition_Create(offset, 1, 1);
    }

    if (offset > contentLength) {
        offset = contentLength;
    }

    for (TZrSize index = 0; index < offset; index++) {
        if (content[index] == '\n') {
            line++;
            column = 1;
        } else {
            column++;
        }
    }

    return ZrParser_FilePosition_Create(offset, line, column);
}

static TZrBool metadata_provider_identifier_boundary(const TZrChar *content, TZrSize contentLength, TZrSize offset) {
    if (content == ZR_NULL || offset >= contentLength) {
        return ZR_TRUE;
    }

    return !(isalnum((unsigned char)content[offset]) || content[offset] == '_');
}

/* 仅在所借快照的声明行附近补找枚举成员名；回退前必须释放快照。 */
static TZrBool metadata_provider_try_member_name_range(SZrLspMetadataProvider *provider,
                                                       SZrString *uri,
                                                       SZrAstNode *declarationNode,
                                                       SZrString *memberName,
                                                       SZrFileRange *outRange) {
    SZrFileVersion *fileVersion;
    SZrFileVersionContentSnapshot snapshot = {0};
    const TZrChar *content;
    TZrSize contentLength;
    const TZrChar *memberText;
    TZrSize memberLength;
    TZrSize searchStart;
    TZrSize searchEnd;
    TZrBool hasSnapshot = ZR_FALSE;
    TZrBool found = ZR_FALSE;

    if (provider == ZR_NULL || provider->context == ZR_NULL || uri == ZR_NULL || declarationNode == ZR_NULL ||
        memberName == ZR_NULL || outRange == ZR_NULL) {
        return ZR_FALSE;
    }

    fileVersion = ZrLanguageServer_Lsp_GetDocumentFileVersion(provider->context, uri);
    if (!ZrLanguageServer_FileVersionContentSnapshot_Acquire(provider->state, fileVersion, &snapshot)) {
        return ZR_FALSE;
    }
    hasSnapshot = ZR_TRUE;

    content = snapshot.content;
    contentLength = snapshot.contentLength;
    memberText = metadata_provider_string_text(memberName);
    if (memberText == ZR_NULL || memberText[0] == '\0') {
        goto cleanup;
    }

    memberLength = strlen(memberText);
    searchStart = declarationNode->location.start.offset <= contentLength
                      ? declarationNode->location.start.offset
                      : contentLength;
    searchEnd = declarationNode->location.end.offset > searchStart && declarationNode->location.end.offset <= contentLength
                    ? declarationNode->location.end.offset
                    : searchStart;

    while (searchStart > 0 && content[searchStart - 1] != '\n' && content[searchStart - 1] != '\r') {
        searchStart--;
    }
    while (searchEnd < contentLength && content[searchEnd] != '\n' && content[searchEnd] != '\r') {
        searchEnd++;
    }

    for (TZrSize index = searchStart; index + memberLength <= searchEnd; index++) {
        if (memcmp(content + index, memberText, memberLength) != 0) {
            continue;
        }

        if (!metadata_provider_identifier_boundary(content, contentLength, index == 0 ? contentLength : index - 1) ||
            !metadata_provider_identifier_boundary(content, contentLength, index + memberLength)) {
            continue;
        }

        *outRange = ZrParser_FileRange_Create(metadata_provider_file_position_from_offset(content, contentLength, index),
                                              metadata_provider_file_position_from_offset(content,
                                                                                         contentLength,
                                                                                         index + memberLength),
                                              uri);
        found = ZR_TRUE;
        break;
    }

cleanup:
    if (hasSnapshot) {
        ZrLanguageServer_FileVersionContentSnapshot_Free(provider->state, &snapshot);
    }
    return found;
}

/* 不同 AST 成员的 nameLocation 布局不同；优先给编辑器准确名字范围。 */
static SZrFileRange metadata_provider_type_member_declaration_range(SZrLspMetadataProvider *provider,
                                                                    SZrString *uri,
                                                                    SZrAstNode *declarationNode,
                                                                    SZrString *memberName) {
    if (declarationNode == ZR_NULL) {
        return ZrParser_FileRange_Create(ZrParser_FilePosition_Create(0, 0, 0),
                                         ZrParser_FilePosition_Create(0, 0, 0),
                                         ZR_NULL);
    }

    switch (declarationNode->type) {
        case ZR_AST_CLASS_FIELD:
            return declarationNode->data.classField.nameLocation;
        case ZR_AST_STRUCT_FIELD:
            return declarationNode->location;
        case ZR_AST_CLASS_METHOD:
            return declarationNode->data.classMethod.nameLocation;
        case ZR_AST_STRUCT_METHOD:
            return declarationNode->location;
        case ZR_AST_CLASS_PROPERTY:
            if (declarationNode->data.classProperty.modifier != ZR_NULL) {
                return metadata_provider_type_member_declaration_range(provider,
                                                                      uri,
                                                                      declarationNode->data.classProperty.modifier,
                                                                      memberName);
            }
            break;
        case ZR_AST_PROPERTY_DECLARATION:
            return declarationNode->data.propertyDeclaration.nameLocation;
        case ZR_AST_PROPERTY_GET:
            return declarationNode->data.propertyGet.nameLocation;
        case ZR_AST_PROPERTY_SET:
            return declarationNode->data.propertySet.nameLocation;
        case ZR_AST_ENUM_MEMBER: {
            SZrFileRange range;
            if (metadata_provider_try_member_name_range(provider, uri, declarationNode, memberName, &range)) {
                return range;
            }
            break;
        }
        default:
            break;
    }

    return declarationNode->location;
}

static TZrBool metadata_provider_node_declares_type(SZrAstNode *node, SZrString *typeName) {
    if (node == ZR_NULL || typeName == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (node->type) {
        case ZR_AST_CLASS_DECLARATION:
            return node->data.classDeclaration.name != ZR_NULL &&
                   node->data.classDeclaration.name->name != ZR_NULL &&
                   ZrLanguageServer_Lsp_StringsEqual(node->data.classDeclaration.name->name, typeName);

        case ZR_AST_STRUCT_DECLARATION:
            return node->data.structDeclaration.name != ZR_NULL &&
                   node->data.structDeclaration.name->name != ZR_NULL &&
                   ZrLanguageServer_Lsp_StringsEqual(node->data.structDeclaration.name->name, typeName);

        case ZR_AST_INTERFACE_DECLARATION:
            return node->data.interfaceDeclaration.name != ZR_NULL &&
                   node->data.interfaceDeclaration.name->name != ZR_NULL &&
                   ZrLanguageServer_Lsp_StringsEqual(
                           node->data.interfaceDeclaration.name->name,
                           typeName);

        case ZR_AST_ENUM_DECLARATION:
            return node->data.enumDeclaration.name != ZR_NULL &&
                   node->data.enumDeclaration.name->name != ZR_NULL &&
                   ZrLanguageServer_Lsp_StringsEqual(node->data.enumDeclaration.name->name, typeName);

        default:
            return ZR_FALSE;
    }
}

static SZrAstNode *metadata_provider_find_type_declaration_recursive(SZrAstNode *node, SZrString *typeName);

static SZrAstNode *metadata_provider_find_type_declaration_in_array(SZrAstNodeArray *nodes, SZrString *typeName) {
    if (nodes == ZR_NULL || nodes->nodes == ZR_NULL || typeName == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < nodes->count; index++) {
        SZrAstNode *match = metadata_provider_find_type_declaration_recursive(nodes->nodes[index], typeName);
        if (match != ZR_NULL) {
            return match;
        }
    }

    return ZR_NULL;
}

/* 只沿可声明类型的脚本/块/extern 容器递归，避免把任意表达式中的同名节点当定义。 */
static SZrAstNode *metadata_provider_find_type_declaration_recursive(SZrAstNode *node, SZrString *typeName) {
    if (node == ZR_NULL || typeName == ZR_NULL) {
        return ZR_NULL;
    }

    if (metadata_provider_node_declares_type(node, typeName)) {
        return node;
    }

    switch (node->type) {
        case ZR_AST_SCRIPT:
            return metadata_provider_find_type_declaration_in_array(node->data.script.statements, typeName);

        case ZR_AST_BLOCK:
            return metadata_provider_find_type_declaration_in_array(node->data.block.body, typeName);

        case ZR_AST_COMPILE_TIME_DECLARATION:
            return metadata_provider_find_type_declaration_recursive(node->data.compileTimeDeclaration.declaration,
                                                                     typeName);

        case ZR_AST_EXTERN_BLOCK:
            return metadata_provider_find_type_declaration_in_array(node->data.externBlock.declarations, typeName);

        default:
            return ZR_NULL;
    }
}

static SZrAstNode *metadata_provider_find_type_declaration(SZrAstNode *ast, SZrString *typeName) {
    return metadata_provider_find_type_declaration_recursive(ast, typeName);
}

/* 源码类型成员导航按 AST 可见名字回查；此处不具备 parser 的重载身份。 */
static SZrAstNode *metadata_provider_find_type_member_declaration(SZrAstNode *typeDeclaration,
                                                                  SZrString *memberName,
                                                                  EZrLspMetadataMemberKind *outKind) {
    SZrAstNodeArray *members = ZR_NULL;

    if (outKind != ZR_NULL) {
        *outKind = ZR_LSP_METADATA_MEMBER_NONE;
    }
    if (typeDeclaration == ZR_NULL || memberName == ZR_NULL) {
        return ZR_NULL;
    }

    if (typeDeclaration->type == ZR_AST_CLASS_DECLARATION) {
        members = typeDeclaration->data.classDeclaration.members;
    } else if (typeDeclaration->type == ZR_AST_STRUCT_DECLARATION) {
        members = typeDeclaration->data.structDeclaration.members;
    } else if (typeDeclaration->type == ZR_AST_INTERFACE_DECLARATION) {
        members = typeDeclaration->data.interfaceDeclaration.members;
    } else if (typeDeclaration->type == ZR_AST_ENUM_DECLARATION) {
        members = typeDeclaration->data.enumDeclaration.members;
    } else {
        return ZR_NULL;
    }

    if (members == ZR_NULL || members->nodes == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < members->count; index++) {
        SZrAstNode *member = members->nodes[index];
        SZrString *name = ZR_NULL;
        EZrLspMetadataMemberKind kind = ZR_LSP_METADATA_MEMBER_NONE;

        if (member == ZR_NULL) {
            continue;
        }

        switch (member->type) {
            case ZR_AST_CLASS_FIELD:
                name = member->data.classField.name != ZR_NULL ? member->data.classField.name->name : ZR_NULL;
                kind = ZR_LSP_METADATA_MEMBER_FIELD;
                break;
            case ZR_AST_STRUCT_FIELD:
                name = member->data.structField.name != ZR_NULL ? member->data.structField.name->name : ZR_NULL;
                kind = ZR_LSP_METADATA_MEMBER_FIELD;
                break;
            case ZR_AST_CLASS_METHOD:
                name = member->data.classMethod.name != ZR_NULL ? member->data.classMethod.name->name : ZR_NULL;
                kind = ZR_LSP_METADATA_MEMBER_METHOD;
                break;
            case ZR_AST_STRUCT_METHOD:
                name = member->data.structMethod.name != ZR_NULL ? member->data.structMethod.name->name : ZR_NULL;
                kind = ZR_LSP_METADATA_MEMBER_METHOD;
                break;
            case ZR_AST_CLASS_PROPERTY:
                if (member->data.classProperty.modifier != ZR_NULL) {
                    if (member->data.classProperty.modifier->type == ZR_AST_PROPERTY_GET &&
                        member->data.classProperty.modifier->data.propertyGet.name != ZR_NULL) {
                        name = member->data.classProperty.modifier->data.propertyGet.name->name;
                        kind = ZR_LSP_METADATA_MEMBER_FIELD;
                    } else if (member->data.classProperty.modifier->type == ZR_AST_PROPERTY_SET &&
                               member->data.classProperty.modifier->data.propertySet.name != ZR_NULL) {
                        name = member->data.classProperty.modifier->data.propertySet.name->name;
                        kind = ZR_LSP_METADATA_MEMBER_FIELD;
                    }
                }
                break;
            case ZR_AST_PROPERTY_DECLARATION:
                name = member->data.propertyDeclaration.name != ZR_NULL
                               ? member->data.propertyDeclaration.name->name
                               : ZR_NULL;
                kind = ZR_LSP_METADATA_MEMBER_PROPERTY;
                break;
            case ZR_AST_ENUM_MEMBER:
                name = member->data.enumMember.name != ZR_NULL ? member->data.enumMember.name->name : ZR_NULL;
                kind = ZR_LSP_METADATA_MEMBER_CONSTANT;
                break;
            default:
                break;
        }

        if (name != ZR_NULL && ZrLanguageServer_Lsp_StringsEqual(name, memberName)) {
            if (outKind != ZR_NULL) {
                *outKind = kind;
            }
            return member;
        }
    }

    return ZR_NULL;
}

/* 将来源与额外文档去重后拼入 hover；缓冲不足时保留已有正文。 */
static SZrString *metadata_provider_append_markdown_section(SZrState *state, SZrString *base, SZrString *appendix) {
    TZrNativeString baseText;
    TZrNativeString appendixText;
    TZrSize baseLength;
    TZrSize appendixLength;
    TZrChar buffer[ZR_LSP_MARKDOWN_BUFFER_SIZE];
    TZrSize used = 0;

    if (state == ZR_NULL || base == ZR_NULL || appendix == ZR_NULL) {
        return base;
    }

    if (base->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
        baseText = ZrCore_String_GetNativeStringShort(base);
        baseLength = base->shortStringLength;
    } else {
        baseText = ZrCore_String_GetNativeString(base);
        baseLength = base->longStringLength;
    }

    if (appendix->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
        appendixText = ZrCore_String_GetNativeStringShort(appendix);
        appendixLength = appendix->shortStringLength;
    } else {
        appendixText = ZrCore_String_GetNativeString(appendix);
        appendixLength = appendix->longStringLength;
    }

    if (baseText == ZR_NULL || appendixText == ZR_NULL || appendixLength == 0 ||
        baseLength + appendixLength + 3 >= sizeof(buffer) || strstr(baseText, appendixText) != ZR_NULL) {
        return base;
    }

    memcpy(buffer + used, baseText, baseLength);
    used += baseLength;
    memcpy(buffer + used, "\n\n", 2);
    used += 2;
    memcpy(buffer + used, appendixText, appendixLength);
    used += appendixLength;
    buffer[used] = '\0';
    return ZrCore_String_Create(state, buffer, used);
}

/* 统一把 GC 文本和源范围包装为 LSP hover，范围在这里才转换为客户端坐标。 */
static TZrBool metadata_provider_create_hover(SZrLspMetadataProvider *provider,
                                              SZrString *content,
                                              SZrFileRange range,
                                              SZrLspHover **result) {
    SZrLspHover *hover;

    if (provider == ZR_NULL || provider->state == ZR_NULL || content == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    hover = (SZrLspHover *)ZrCore_Memory_RawMalloc(provider->state->global, sizeof(SZrLspHover));
    if (hover == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrCore_Array_Init(provider->state, &hover->contents, sizeof(SZrString *), 1);
    ZrCore_Array_Push(provider->state, &hover->contents, &content);
    hover->range = ZrLanguageServer_Lsp_RangeFromFileRangeForDocument(provider->context, range.source, range);
    *result = hover;
    return ZR_TRUE;
}

static TZrBool metadata_provider_uri_to_native_path(SZrString *uri, TZrChar *buffer, TZrSize bufferSize) {
    return ZrLanguageServer_Lsp_FileUriToNativePath(uri, buffer, bufferSize);
}

/* TODO: 本文件内已无调用，旧范围匹配路径是否仍需保留待核；当前导航走虚拟文档记录。 */
static TZrBool metadata_provider_file_range_contains_position(SZrFileRange range, SZrFileRange position) {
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

/* TODO: 此按索引合成坐标的静态辅助函数无调用；核对旧兼容需求后考虑移除。 */
static SZrFileRange metadata_provider_native_type_member_declaration_range(SZrString *uri,
                                                                           TZrSize typeIndex,
                                                                           TZrSize memberIndex,
                                                                           EZrLspMetadataMemberKind memberKind,
                                                                           const TZrChar *memberName) {
    TZrSize nameLength = memberName != ZR_NULL && memberName[0] != '\0' ? strlen(memberName) : 1;
    TZrInt32 startLine = (TZrInt32)(typeIndex + 2);
    TZrInt32 startColumn = (TZrInt32)((memberKind == ZR_LSP_METADATA_MEMBER_METHOD ? 129 : 1) + memberIndex * 8);
    TZrInt32 endColumn = startColumn + (TZrInt32)nameLength;
    SZrFilePosition start = ZrParser_FilePosition_Create(0, startLine, startColumn);
    SZrFilePosition end = ZrParser_FilePosition_Create(0, startLine, endColumn);

    return ZrParser_FileRange_Create(start, end, uri);
}

/* TODO: 以下三个按指针反查 descriptor 数组索引的辅助函数当前无调用；
 * 核对旧导航入口是否已由 NativeDeclarationProjection_Find 全面替代。 */
static TZrBool metadata_provider_try_get_native_type_index(const ZrLibModuleDescriptor *module,
                                                           const ZrLibTypeDescriptor *typeDescriptor,
                                                           TZrSize *outIndex) {
    if (outIndex != ZR_NULL) {
        *outIndex = 0;
    }
    if (module == ZR_NULL || typeDescriptor == ZR_NULL || outIndex == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < module->typeCount; index++) {
        if (&module->types[index] == typeDescriptor) {
            *outIndex = index;
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool metadata_provider_try_get_native_field_index(const ZrLibTypeDescriptor *typeDescriptor,
                                                            const ZrLibFieldDescriptor *fieldDescriptor,
                                                            TZrSize *outIndex) {
    if (outIndex != ZR_NULL) {
        *outIndex = 0;
    }
    if (typeDescriptor == ZR_NULL || fieldDescriptor == ZR_NULL || outIndex == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < typeDescriptor->fieldCount; index++) {
        if (&typeDescriptor->fields[index] == fieldDescriptor) {
            *outIndex = index;
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool metadata_provider_try_get_native_method_index(const ZrLibTypeDescriptor *typeDescriptor,
                                                             const ZrLibMethodDescriptor *methodDescriptor,
                                                             TZrSize *outIndex) {
    if (outIndex != ZR_NULL) {
        *outIndex = 0;
    }
    if (typeDescriptor == ZR_NULL || methodDescriptor == ZR_NULL || outIndex == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < typeDescriptor->methodCount; index++) {
        if (&typeDescriptor->methods[index] == methodDescriptor) {
            *outIndex = index;
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

/* 源文件可能未在编辑器打开：先查现有 analyzer，再借快照或读磁盘触发项目文档更新。
 * 返回真只表示更新路径未报错，调用方仍须检查 outAnalyzer 是否非空且 AST 可用。 */
static TZrBool metadata_provider_try_get_analyzer_for_uri(SZrState *state,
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

    fileVersion = ZrLanguageServer_Lsp_GetDocumentFileVersion(context, uri);
    /* 打开文档的快照优先于磁盘，避免未保存的编辑被旧文件覆盖。 */
    if (ZrLanguageServer_FileVersionContentSnapshot_Acquire(state, fileVersion, &snapshot)) {
        sourceBuffer = snapshot.content;
        sourceLength = snapshot.contentLength;
        sourceVersion = snapshot.version;
        hasSnapshot = ZR_TRUE;
    } else if (state->global != ZR_NULL && metadata_provider_uri_to_native_path(uri, nativePath, sizeof(nativePath))) {
        sourceBuffer = ZrLibrary_File_ReadAll(state->global, nativePath);
        sourceLength = sourceBuffer != ZR_NULL ? strlen(sourceBuffer) : 0;
        sourceVersion = fileVersion != ZR_NULL ? fileVersion->version : 0;
        loadedFromDisk = sourceBuffer != ZR_NULL;
    }

    if (sourceBuffer == ZR_NULL) {
        return ZR_TRUE;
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

    if (hasSnapshot) {
        ZrLanguageServer_FileVersionContentSnapshot_Free(state, &snapshot);
    }
    if (loadedFromDisk) {
        ZrCore_Memory_RawFreeWithType(state->global,
                                      sourceBuffer,
                                      sourceLength + 1,
                                      ZR_MEMORY_NATIVE_TYPE_NATIVE_STRING);
    }

    analyzer = ZrLanguageServer_Lsp_FindAnalyzer(state, context, uri);
    if (analyzer != ZR_NULL && analyzer->ast != ZR_NULL) {
        *outAnalyzer = analyzer;
    }

    return ZR_TRUE;
}

/* 源文件回查只接受公开全局符号，避免泄露同名私有定义到导入方。 */
static SZrSymbol *metadata_provider_find_public_global_symbol(SZrSemanticAnalyzer *analyzer,
                                                              SZrString *memberName) {
    if (analyzer == ZR_NULL || analyzer->symbolTable == ZR_NULL || analyzer->symbolTable->globalScope == ZR_NULL ||
        memberName == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < analyzer->symbolTable->globalScope->symbols.length; index++) {
        SZrSymbol **symbolPtr =
            (SZrSymbol **)ZrCore_Array_Get(&analyzer->symbolTable->globalScope->symbols, index);
        if (symbolPtr == ZR_NULL || *symbolPtr == ZR_NULL || (*symbolPtr)->name == ZR_NULL ||
            (*symbolPtr)->accessModifier != ZR_ACCESS_PUBLIC) {
            continue;
        }

        if (ZrLanguageServer_Lsp_StringsEqual((*symbolPtr)->name, memberName)) {
            return *symbolPtr;
        }
    }

    return ZR_NULL;
}

static const TZrChar *metadata_provider_symbol_kind_text(EZrSymbolType type) {
    switch (type) {
        case ZR_SYMBOL_MODULE: return "module";
        case ZR_SYMBOL_CLASS: return "class";
        case ZR_SYMBOL_STRUCT: return "struct";
        case ZR_SYMBOL_INTERFACE: return "interface";
        case ZR_SYMBOL_ENUM: return "enum";
        case ZR_SYMBOL_METHOD: return "method";
        case ZR_SYMBOL_PROPERTY: return "property";
        case ZR_SYMBOL_FIELD: return "field";
        case ZR_SYMBOL_FUNCTION: return "function";
        case ZR_SYMBOL_PARAMETER: return "parameter";
        default: return "variable";
    }
}

/* 来源文件 analyzer 可用时，以公开符号为准覆写展示类别与精确类型。 */
static void metadata_provider_resolve_symbol_descriptor(
        SZrState *state,
        SZrSemanticAnalyzer *analyzer,
        SZrSymbol *symbol,
        SZrLspResolvedMetadataMember *outResolved) {
    if (state == ZR_NULL || analyzer == ZR_NULL || symbol == ZR_NULL ||
        outResolved == ZR_NULL) {
        return;
    }

    outResolved->declarationSymbol = symbol;
    if (symbol->type == ZR_SYMBOL_FUNCTION || symbol->type == ZR_SYMBOL_METHOD ||
        (outResolved->memberKind == ZR_LSP_METADATA_MEMBER_FUNCTION &&
         outResolved->typeMemberInfo != ZR_NULL &&
         (outResolved->typeMemberInfo->memberType == ZR_AST_CLASS_METHOD ||
          outResolved->typeMemberInfo->memberType == ZR_AST_STRUCT_METHOD))) {
        outResolved->memberKind = ZR_LSP_METADATA_MEMBER_FUNCTION;
    } else if (symbol->type == ZR_SYMBOL_PROPERTY) {
        outResolved->memberKind = ZR_LSP_METADATA_MEMBER_PROPERTY;
    } else if (symbol->type == ZR_SYMBOL_CLASS || symbol->type == ZR_SYMBOL_STRUCT ||
               symbol->type == ZR_SYMBOL_INTERFACE || symbol->type == ZR_SYMBOL_ENUM) {
        outResolved->memberKind = ZR_LSP_METADATA_MEMBER_TYPE;
    } else {
        outResolved->memberKind = ZR_LSP_METADATA_MEMBER_CONSTANT;
    }

    metadata_provider_set_type_text_from_symbol(state, analyzer, outResolved, symbol);
}

static void metadata_provider_attach_native_hint_metadata(const ZrLibModuleDescriptor *descriptor,
                                                          SZrString *memberName,
                                                          SZrLspResolvedMetadataMember *outResolved) {
    const TZrChar *memberText = metadata_provider_string_text(memberName);

    if (descriptor == ZR_NULL || memberText == ZR_NULL || outResolved == ZR_NULL ||
        outResolved->memberKind == ZR_LSP_METADATA_MEMBER_NONE) {
        return;
    }

    for (TZrSize index = 0; index < descriptor->typeHintCount; index++) {
        const ZrLibTypeHintDescriptor *typeHint = &descriptor->typeHints[index];
        if (typeHint->symbolName != ZR_NULL && strcmp(typeHint->symbolName, memberText) == 0) {
            outResolved->typeHintDescriptor = typeHint;
            return;
        }
    }
}

/* 原生 descriptor 按模块链接、常量、函数、类型查名字；结果指针借用注册表。 */
static void metadata_provider_find_native_member(SZrState *state,
                                                 const ZrLibModuleDescriptor *descriptor,
                                                 SZrString *memberName,
                                                 SZrLspResolvedMetadataMember *outResolved) {
    const TZrChar *memberText = metadata_provider_string_text(memberName);

    if (state == ZR_NULL || descriptor == ZR_NULL || memberText == ZR_NULL || outResolved == ZR_NULL) {
        return;
    }

    for (TZrSize index = 0; index < descriptor->moduleLinkCount; index++) {
        const ZrLibModuleLinkDescriptor *moduleLink = &descriptor->moduleLinks[index];
        if (moduleLink->name != ZR_NULL && strcmp(moduleLink->name, memberText) == 0) {
            outResolved->memberKind = ZR_LSP_METADATA_MEMBER_MODULE;
            outResolved->moduleLinkDescriptor = moduleLink;
            metadata_provider_set_type_text(state, outResolved, moduleLink->moduleName);
            return;
        }
    }

    for (TZrSize index = 0; index < descriptor->constantCount; index++) {
        const ZrLibConstantDescriptor *constantDescriptor = &descriptor->constants[index];
        if (constantDescriptor->name != ZR_NULL && strcmp(constantDescriptor->name, memberText) == 0) {
            outResolved->memberKind = ZR_LSP_METADATA_MEMBER_CONSTANT;
            outResolved->constantDescriptor = constantDescriptor;
            metadata_provider_set_type_text(state, outResolved, constantDescriptor->typeName);
            return;
        }
    }

    /* BUG: 原生虚拟文档可分别渲染同名函数并保留 descriptor 身份，但这里仅按名字取首项；
     * 点击第二重载时 semantic_query 会恢复精确声明范围，却显示首项的类型/文档。
     * 见 test_lsp_virtual_declaration_projection_cases.h 的双函数 descriptor。 */
    for (TZrSize index = 0; index < descriptor->functionCount; index++) {
        const ZrLibFunctionDescriptor *functionDescriptor = &descriptor->functions[index];
        if (functionDescriptor->name != ZR_NULL && strcmp(functionDescriptor->name, memberText) == 0) {
            outResolved->memberKind = ZR_LSP_METADATA_MEMBER_FUNCTION;
            outResolved->functionDescriptor = functionDescriptor;
            metadata_provider_set_type_text(state, outResolved, functionDescriptor->returnTypeName);
            return;
        }
    }

    for (TZrSize index = 0; index < descriptor->typeCount; index++) {
        const ZrLibTypeDescriptor *typeDescriptor = &descriptor->types[index];
        if (typeDescriptor->name != ZR_NULL && strcmp(typeDescriptor->name, memberText) == 0) {
            outResolved->memberKind = ZR_LSP_METADATA_MEMBER_TYPE;
            outResolved->typeDescriptor = typeDescriptor;
            metadata_provider_set_type_text(state, outResolved, typeDescriptor->name);
            return;
        }
    }

    metadata_provider_attach_native_hint_metadata(descriptor, memberName, outResolved);
}

static const SZrTypePrototypeInfo *metadata_provider_find_type_prototype(SZrSemanticAnalyzer *analyzer,
                                                                         const TZrChar *typeName) {
    return ZrLanguageServer_LspModuleMetadata_FindTypePrototype(analyzer, typeName);
}

/* BUG: 合法同名重载在模块原型中各有令牌，此按名字取首项的接口会丢失第二重载。
 * ExternalMetadataIdentity_ResolveMember 精确命中第二项后会经此处回查并在复验时失败；
 * parser/module_init_analysis.c 允许同名函数导出，test_project_import_canonicalization.c 有 pick(true) 场景。 */
static const SZrTypeMemberInfo *metadata_provider_find_module_member(const SZrTypePrototypeInfo *modulePrototype,
                                                                     SZrString *memberName) {
    if (modulePrototype == ZR_NULL || memberName == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < modulePrototype->members.length; index++) {
        const SZrTypeMemberInfo *member =
            (const SZrTypeMemberInfo *)ZrCore_Array_Get((SZrArray *)&modulePrototype->members, index);
        if (member != ZR_NULL &&
            member->name != ZR_NULL &&
            !member->isMetaMethod &&
            ZrLanguageServer_Lsp_StringsEqual(member->name, memberName)) {
            return member;
        }
    }

    return ZR_NULL;
}

/* parser 原型成员可能代表值、模块、类型或可调用项；转换为 LSP 展示类别。 */
static const TZrChar *metadata_provider_module_member_kind_text(SZrSemanticAnalyzer *analyzer,
                                                                const SZrTypeMemberInfo *member) {
    const SZrTypePrototypeInfo *prototype;

    if (member == ZR_NULL) {
        return ZR_NULL;
    }

    if ((member->memberType == ZR_AST_CLASS_FIELD || member->memberType == ZR_AST_STRUCT_FIELD) &&
        member->fieldTypeName != ZR_NULL) {
        prototype = metadata_provider_find_type_prototype(analyzer, metadata_provider_string_text(member->fieldTypeName));
        if (prototype != ZR_NULL) {
            switch (prototype->type) {
                case ZR_OBJECT_PROTOTYPE_TYPE_CLASS: return "class";
                case ZR_OBJECT_PROTOTYPE_TYPE_STRUCT: return "struct";
                case ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE: return "interface";
                case ZR_OBJECT_PROTOTYPE_TYPE_MODULE: return "module";
                case ZR_OBJECT_PROTOTYPE_TYPE_ENUM: return "enum";
                case ZR_OBJECT_PROTOTYPE_TYPE_UNION: return "union";
                default:
                    break;
            }
        }
    }

    switch (member->memberType) {
        case ZR_AST_CLASS_METHOD:
        case ZR_AST_STRUCT_METHOD:
            return "function";
        case ZR_AST_CLASS_PROPERTY:
        case ZR_AST_PROPERTY_DECLARATION:
            return "property";
        case ZR_AST_CLASS_FIELD:
        case ZR_AST_STRUCT_FIELD:
            return "field";
        default:
            return ZR_NULL;
    }
}

/* 二进制类型引用借用读取器；只在本次调用栈中格式化，持久展示须再复制。 */
static const TZrChar *metadata_provider_binary_type_ref_text(const SZrIoFunctionTypedTypeRef *typeRef,
                                                             TZrChar *buffer,
                                                             TZrSize bufferSize) {
    const TZrChar *baseName = metadata_provider_exact_type_failure_text();

    if (buffer == ZR_NULL || bufferSize == 0) {
        return metadata_provider_exact_type_failure_text();
    }

    buffer[0] = '\0';
    if (typeRef == ZR_NULL) {
        return metadata_provider_exact_type_failure_text();
    }

    if (typeRef->isArray) {
        const TZrChar *elementName = typeRef->elementTypeName != ZR_NULL
                                         ? metadata_provider_string_text(typeRef->elementTypeName)
                                         : ZR_NULL;
        if (elementName == ZR_NULL || elementName[0] == '\0') {
            switch (typeRef->elementBaseType) {
                case ZR_VALUE_TYPE_BOOL: elementName = "bool"; break;
                case ZR_VALUE_TYPE_INT8: elementName = "i8"; break;
                case ZR_VALUE_TYPE_INT16: elementName = "i16"; break;
                case ZR_VALUE_TYPE_INT32: elementName = "i32"; break;
                case ZR_VALUE_TYPE_INT64: elementName = "int"; break;
                case ZR_VALUE_TYPE_UINT8: elementName = "u8"; break;
                case ZR_VALUE_TYPE_UINT16: elementName = "u16"; break;
                case ZR_VALUE_TYPE_UINT32: elementName = "u32"; break;
                case ZR_VALUE_TYPE_UINT64: elementName = "uint"; break;
                case ZR_VALUE_TYPE_FLOAT:
                case ZR_VALUE_TYPE_DOUBLE:
                    elementName = "float";
                    break;
                case ZR_VALUE_TYPE_STRING:
                    elementName = "string";
                    break;
                default:
                    elementName = metadata_provider_exact_type_failure_text();
                    break;
            }
        }
        snprintf(buffer, bufferSize, "%s[]", elementName);
        return buffer;
    }

    if (typeRef->typeName != ZR_NULL) {
        const TZrChar *typeName = metadata_provider_string_text(typeRef->typeName);
        if (typeName != ZR_NULL && typeName[0] != '\0') {
            return typeName;
        }
    }

    switch (typeRef->baseType) {
        case ZR_VALUE_TYPE_NULL: baseName = "null"; break;
        case ZR_VALUE_TYPE_BOOL: baseName = "bool"; break;
        case ZR_VALUE_TYPE_INT8: baseName = "i8"; break;
        case ZR_VALUE_TYPE_INT16: baseName = "i16"; break;
        case ZR_VALUE_TYPE_INT32: baseName = "i32"; break;
        case ZR_VALUE_TYPE_INT64: baseName = "int"; break;
        case ZR_VALUE_TYPE_UINT8: baseName = "u8"; break;
        case ZR_VALUE_TYPE_UINT16: baseName = "u16"; break;
        case ZR_VALUE_TYPE_UINT32: baseName = "u32"; break;
        case ZR_VALUE_TYPE_UINT64: baseName = "uint"; break;
        case ZR_VALUE_TYPE_FLOAT:
        case ZR_VALUE_TYPE_DOUBLE:
            baseName = "float";
            break;
        case ZR_VALUE_TYPE_STRING:
            baseName = "string";
            break;
        case ZR_VALUE_TYPE_ARRAY:
            baseName = "array";
            break;
        case ZR_VALUE_TYPE_CLOSURE:
        case ZR_VALUE_TYPE_FUNCTION:
            baseName = "function";
            break;
        default:
            baseName = metadata_provider_exact_type_failure_text();
            break;
    }

    snprintf(buffer, bufferSize, "%s", baseName);
    return buffer;
}

static TZrBool metadata_provider_binary_export_is_callable(const SZrIoFunctionTypedExportSymbol *symbol) {
    if (symbol == ZR_NULL) {
        return ZR_FALSE;
    }

    if (symbol->symbolKind == ZR_FUNCTION_TYPED_SYMBOL_FUNCTION) {
        return ZR_TRUE;
    }

    return symbol->valueType.baseType == ZR_VALUE_TYPE_FUNCTION ||
           symbol->valueType.baseType == ZR_VALUE_TYPE_CLOSURE;
}

/* 二进制导出只借用读取器到本次函数结束；输出仅复制展示用类型文本。 */
static void metadata_provider_resolve_binary_member(SZrState *state,
                                                    SZrIoSource *binarySource,
                                                    SZrString *memberName,
                                                    SZrLspResolvedMetadataMember *outResolved) {
    const SZrIoFunction *entryFunction;
    const TZrChar *memberText = metadata_provider_string_text(memberName);
    TZrChar typeBuffer[ZR_LSP_TYPE_BUFFER_LENGTH];

    if (state == ZR_NULL || binarySource == ZR_NULL || memberText == ZR_NULL || outResolved == ZR_NULL ||
        binarySource->modulesLength == 0 || binarySource->modules == ZR_NULL ||
        binarySource->modules[0].entryFunction == ZR_NULL) {
        return;
    }

    entryFunction = binarySource->modules[0].entryFunction;
    for (TZrSize index = 0; index < entryFunction->typedExportedSymbolsLength; index++) {
        const SZrIoFunctionTypedExportSymbol *symbol = &entryFunction->typedExportedSymbols[index];
        const TZrChar *symbolText = symbol->name != ZR_NULL ? metadata_provider_string_text(symbol->name) : ZR_NULL;

        if (symbolText == ZR_NULL || strcmp(symbolText, memberText) != 0) {
            continue;
        }

        outResolved->memberKind = metadata_provider_binary_export_is_callable(symbol)
                                      ? ZR_LSP_METADATA_MEMBER_FUNCTION
                                      : ZR_LSP_METADATA_MEMBER_CONSTANT;
        metadata_provider_set_type_text(state,
                                        outResolved,
                                        metadata_provider_binary_type_ref_text(&symbol->valueType,
                                                                               typeBuffer,
                                                                               sizeof(typeBuffer)));
        return;
    }
}

/* parser 原型补充目标类别和类型；名称查询不能提供重载的 token 精度。 */
static void metadata_provider_resolve_module_prototype_member(SZrState *state,
                                                              SZrSemanticAnalyzer *analyzer,
                                                              const SZrTypePrototypeInfo *modulePrototype,
                                                              SZrString *memberName,
                                                              SZrLspResolvedMetadataMember *outResolved) {
    const SZrTypeMemberInfo *member = metadata_provider_find_module_member(modulePrototype, memberName);
    const TZrChar *kindText = metadata_provider_module_member_kind_text(analyzer, member);

    if (state == ZR_NULL || member == ZR_NULL || kindText == ZR_NULL || outResolved == ZR_NULL) {
        return;
    }

    outResolved->typeMemberInfo = member;
    if (strcmp(kindText, "module") == 0) {
        outResolved->memberKind = ZR_LSP_METADATA_MEMBER_MODULE;
    } else if (strcmp(kindText, "function") == 0) {
        outResolved->memberKind = ZR_LSP_METADATA_MEMBER_FUNCTION;
    } else if (strcmp(kindText, "property") == 0) {
        outResolved->memberKind = ZR_LSP_METADATA_MEMBER_PROPERTY;
    } else if (strcmp(kindText, "class") == 0 || strcmp(kindText, "struct") == 0 ||
               strcmp(kindText, "interface") == 0 || strcmp(kindText, "enum") == 0 ||
               strcmp(kindText, "union") == 0) {
        outResolved->memberKind = ZR_LSP_METADATA_MEMBER_TYPE;
    } else {
        outResolved->memberKind = ZR_LSP_METADATA_MEMBER_CONSTANT;
    }
    if (outResolved->resolvedTypeText == ZR_NULL) {
        metadata_provider_set_type_text(state,
                                        outResolved,
                                        strcmp(kindText, "function") == 0
                                            ? metadata_provider_string_text(member->returnTypeName)
                                            : metadata_provider_string_text(member->fieldTypeName));
    }
}

static void metadata_provider_append_project_symbol_completion(
        SZrState *state,
        SZrSemanticAnalyzer *analyzer,
        SZrSymbol *symbol,
        SZrArray *result) {
    TZrChar detail[ZR_LSP_DETAIL_BUFFER_LENGTH];
    TZrChar typeBuffer[ZR_LSP_TYPE_BUFFER_LENGTH];
    const TZrChar *typeText = metadata_provider_exact_type_failure_text();
    SZrCompletionItem *item;

    if (state == ZR_NULL || analyzer == ZR_NULL || symbol == ZR_NULL ||
        result == ZR_NULL || symbol->name == ZR_NULL) {
        return;
    }

    if (ZrLanguageServer_Lsp_FormatSymbolCanonicalDeclarationType(
            analyzer, symbol, typeBuffer, sizeof(typeBuffer))) {
        typeText = typeBuffer;
    }

    snprintf(detail,
             sizeof(detail),
             "%s %s",
             metadata_provider_symbol_kind_text(symbol->type),
             metadata_provider_type_text_or_failure(typeText));
    item = ZrLanguageServer_CompletionItem_New(state,
                                               metadata_provider_string_text(symbol->name),
                                               metadata_provider_symbol_kind_text(symbol->type),
                                               detail,
                                               ZR_NULL,
                                               symbol->typeInfo);
    if (item != ZR_NULL) {
        ZrCore_Array_Push(state, result, &item);
    }
}

static TZrBool metadata_provider_completion_items_contain_label(SZrArray *items, const TZrChar *label) {
    if (items == ZR_NULL || label == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < items->length; index++) {
        SZrCompletionItem **itemPtr = (SZrCompletionItem **)ZrCore_Array_Get(items, index);
        const TZrChar *itemLabel;

        if (itemPtr == ZR_NULL || *itemPtr == ZR_NULL || (*itemPtr)->label == ZR_NULL) {
            continue;
        }

        itemLabel = metadata_provider_string_text((*itemPtr)->label);
        if (itemLabel != ZR_NULL && strcmp(itemLabel, label) == 0) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

/* 没有既有来源时按原型顺序追加同名导出；已有二进制或原生补全时按 label 去重补缺。 */
static void metadata_provider_append_module_prototype_completions(SZrState *state,
                                                                  SZrSemanticAnalyzer *analyzer,
                                                                  const SZrTypePrototypeInfo *modulePrototype,
                                                                  SZrArray *result,
                                                                  TZrBool missingOnly) {
    if (state == ZR_NULL || modulePrototype == ZR_NULL || result == ZR_NULL) {
        return;
    }

    for (TZrSize index = 0; index < modulePrototype->members.length; index++) {
        const SZrTypeMemberInfo *member =
            (const SZrTypeMemberInfo *)ZrCore_Array_Get((SZrArray *)&modulePrototype->members, index);
        const TZrChar *kind = metadata_provider_module_member_kind_text(analyzer, member);
        const TZrChar *detailType = metadata_provider_exact_type_failure_text();
        const TZrChar *label;
        TZrChar detail[ZR_LSP_DETAIL_BUFFER_LENGTH];
        SZrCompletionItem *item;

        if (member == ZR_NULL || member->name == ZR_NULL || member->isMetaMethod || kind == ZR_NULL) {
            continue;
        }

        label = metadata_provider_string_text(member->name);
        if (label == ZR_NULL || (missingOnly && metadata_provider_completion_items_contain_label(result, label))) {
            continue;
        }

        if (strcmp(kind, "function") == 0) {
            detailType = metadata_provider_string_text(member->returnTypeName);
            snprintf(detail,
                     sizeof(detail),
                     "%s(...): %s",
                     label,
                     metadata_provider_type_text_or_failure(detailType));
        } else {
            detailType = metadata_provider_string_text(member->fieldTypeName);
            snprintf(detail,
                     sizeof(detail),
                     "%s %s",
                     kind,
                     metadata_provider_type_text_or_failure(detailType));
        }

        item = ZrLanguageServer_CompletionItem_New(state, label, kind, detail, ZR_NULL, ZR_NULL);
        if (item != ZR_NULL) {
            ZrCore_Array_Push(state, result, &item);
        }
    }
}

/* 把短命二进制读取器的导出复制成独立补全项，释放读取器后仍可展示。 */
static void metadata_provider_append_binary_module_completions(SZrState *state,
                                                               const SZrIoFunction *entryFunction,
                                                               SZrArray *result) {
    if (state == ZR_NULL || entryFunction == ZR_NULL || result == ZR_NULL) {
        return;
    }

    for (TZrSize index = 0; index < entryFunction->typedExportedSymbolsLength; index++) {
        const SZrIoFunctionTypedExportSymbol *symbol = &entryFunction->typedExportedSymbols[index];
        const TZrChar *kind = metadata_provider_binary_export_is_callable(symbol) ? "function" : "field";
        const TZrChar *name = symbol->name != ZR_NULL ? metadata_provider_string_text(symbol->name) : ZR_NULL;
        TZrChar detail[ZR_LSP_DETAIL_BUFFER_LENGTH];
        TZrChar typeBuffer[ZR_LSP_TYPE_BUFFER_LENGTH];
        SZrCompletionItem *item;

        if (name == ZR_NULL) {
            continue;
        }

        if (metadata_provider_binary_export_is_callable(symbol)) {
            snprintf(detail,
                     sizeof(detail),
                     "%s(...): %s",
                     name,
                     metadata_provider_binary_type_ref_text(&symbol->valueType, typeBuffer, sizeof(typeBuffer)));
        } else {
            snprintf(detail,
                     sizeof(detail),
                     "field %s",
                     metadata_provider_binary_type_ref_text(&symbol->valueType, typeBuffer, sizeof(typeBuffer)));
        }

        item = ZrLanguageServer_CompletionItem_New(state, name, kind, detail, ZR_NULL, ZR_NULL);
        if (item != ZR_NULL) {
            ZrCore_Array_Push(state, result, &item);
        }
    }

    for (TZrSize index = 0; index < entryFunction->classesLength; index++) {
        const SZrIoClass *classInfo = &entryFunction->classes[index];
        const TZrChar *name = classInfo->name != ZR_NULL ? metadata_provider_string_text(classInfo->name) : ZR_NULL;
        SZrCompletionItem *item;

        if (name == ZR_NULL || name[0] == '\0' || metadata_provider_completion_items_contain_label(result, name)) {
            continue;
        }

        item = ZrLanguageServer_CompletionItem_New(state, name, "class", name, ZR_NULL, ZR_NULL);
        if (item != ZR_NULL) {
            ZrCore_Array_Push(state, result, &item);
        }
    }

    for (TZrSize index = 0; index < entryFunction->structsLength; index++) {
        const SZrIoStruct *structInfo = &entryFunction->structs[index];
        const TZrChar *name = structInfo->name != ZR_NULL ? metadata_provider_string_text(structInfo->name) : ZR_NULL;
        SZrCompletionItem *item;

        if (name == ZR_NULL || name[0] == '\0' || metadata_provider_completion_items_contain_label(result, name)) {
            continue;
        }

        item = ZrLanguageServer_CompletionItem_New(state, name, "struct", name, ZR_NULL, ZR_NULL);
        if (item != ZR_NULL) {
            ZrCore_Array_Push(state, result, &item);
        }
    }
}

static const TZrChar *metadata_provider_native_type_kind(const ZrLibTypeDescriptor *type) {
    switch (type->prototypeType) {
        case ZR_OBJECT_PROTOTYPE_TYPE_CLASS:
            return "class";
        case ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE:
            return "interface";
        case ZR_OBJECT_PROTOTYPE_TYPE_ENUM:
            return "enum";
        default:
            return "struct";
    }
}

/* 原生 descriptor 的链接、常量、函数和类型共用本次补全请求的结果数组。 */
static void metadata_provider_append_native_module_completions(SZrState *state,
                                                               const ZrLibModuleDescriptor *descriptor,
                                                               SZrArray *result) {
    if (state == ZR_NULL || descriptor == ZR_NULL || result == ZR_NULL) {
        return;
    }

    for (TZrSize index = 0; index < descriptor->moduleLinkCount; index++) {
        const ZrLibModuleLinkDescriptor *link = &descriptor->moduleLinks[index];
        TZrChar detail[ZR_LSP_DETAIL_BUFFER_LENGTH];
        SZrCompletionItem *item;

        if (link->name == ZR_NULL || link->moduleName == ZR_NULL) {
            continue;
        }

        snprintf(detail, sizeof(detail), "module <%s>", link->moduleName);
        item = ZrLanguageServer_CompletionItem_New(state,
                                                   link->name,
                                                   "module",
                                                   detail,
                                                   link->documentation,
                                                   ZR_NULL);
        if (item != ZR_NULL) {
            ZrCore_Array_Push(state, result, &item);
        }
    }

    for (TZrSize index = 0; index < descriptor->constantCount; index++) {
        const ZrLibConstantDescriptor *constantDescriptor = &descriptor->constants[index];
        TZrChar detail[ZR_LSP_DETAIL_BUFFER_LENGTH];
        SZrCompletionItem *item;

        if (constantDescriptor->name == ZR_NULL) {
            continue;
        }

        snprintf(detail,
                 sizeof(detail),
                 "constant %s",
                 metadata_provider_type_text_or_failure(constantDescriptor->typeName));
        item = ZrLanguageServer_CompletionItem_New(state,
                                                   constantDescriptor->name,
                                                   "constant",
                                                   detail,
                                                   constantDescriptor->documentation,
                                                   ZR_NULL);
        if (item != ZR_NULL) {
            ZrCore_Array_Push(state, result, &item);
        }
    }

    for (TZrSize index = 0; index < descriptor->functionCount; index++) {
        const ZrLibFunctionDescriptor *functionDescriptor = &descriptor->functions[index];
        TZrChar detail[ZR_LSP_DETAIL_BUFFER_LENGTH];
        SZrCompletionItem *item;

        if (functionDescriptor->name == ZR_NULL) {
            continue;
        }

        snprintf(detail,
                 sizeof(detail),
                 "%s(...): %s",
                 functionDescriptor->name,
                 metadata_provider_type_text_or_failure(functionDescriptor->returnTypeName));
        item = ZrLanguageServer_CompletionItem_New(state,
                                                   functionDescriptor->name,
                                                   "function",
                                                   detail,
                                                   functionDescriptor->documentation,
                                                   ZR_NULL);
        if (item != ZR_NULL) {
            ZrCore_Array_Push(state, result, &item);
        }
    }

    for (TZrSize index = 0; index < descriptor->typeCount; index++) {
        const ZrLibTypeDescriptor *typeDescriptor = &descriptor->types[index];
        const TZrChar *kind;
        TZrChar detail[ZR_LSP_DETAIL_BUFFER_LENGTH];
        SZrCompletionItem *item;

        if (typeDescriptor->name == ZR_NULL) {
            continue;
        }

        kind = metadata_provider_native_type_kind(typeDescriptor);
        snprintf(detail, sizeof(detail), "%s %s", kind, typeDescriptor->name);
        item = ZrLanguageServer_CompletionItem_New(state,
                                                   typeDescriptor->name,
                                                   kind,
                                                   detail,
                                                   typeDescriptor->documentation,
                                                   ZR_NULL);
        if (item != ZR_NULL) {
            ZrCore_Array_Push(state, result, &item);
        }
    }

}

/* 请求内构造轻量 provider；这里不获取 context/state 的所有权。 */
void ZrLanguageServer_LspMetadataProvider_Init(SZrLspMetadataProvider *provider,
                                               SZrState *state,
                                               SZrLspContext *context) {
    if (provider == ZR_NULL) {
        return;
    }

    memset(provider, 0, sizeof(*provider));
    provider->state = state;
    provider->context = context;
}

/* 项目索引缺记录时先按模块名按需加载，再统一交给 module metadata 判定来源。 */
TZrBool ZrLanguageServer_LspMetadataProvider_ResolveImportedModule(SZrLspMetadataProvider *provider,
                                                                   SZrSemanticAnalyzer *analyzer,
                                                                   SZrLspProjectIndex *projectIndex,
                                                                   SZrString *moduleName,
                                                                   SZrLspResolvedImportedModule *outResolved) {
    if (provider == ZR_NULL) {
        return ZR_FALSE;
    }

    if (provider->state != ZR_NULL &&
        provider->context != ZR_NULL &&
        projectIndex != ZR_NULL &&
        moduleName != ZR_NULL &&
        ZrLanguageServer_LspProject_FindRecordByModuleName(projectIndex, moduleName) == ZR_NULL) {
        ZrLanguageServer_LspProject_EnsureModuleLoadedByName(provider->state,
                                                             provider->context,
                                                             projectIndex,
                                                             moduleName);
    }

    return ZrLanguageServer_LspModuleMetadata_ResolveImportedModule(provider->state,
                                                                    analyzer,
                                                                    projectIndex,
                                                                    moduleName,
                                                                    outResolved);
}

/* 模块入口按来源选导航坐标：源码用源码 URI，二进制用物理 .zro URI，原生模块可用虚拟声明 URI。
 * 仅无源码的二进制关系另携带项目作用域虚拟身份，不改变导航坐标。 */
TZrBool ZrLanguageServer_LspMetadataProvider_ResolveImportedModuleEntry(SZrLspMetadataProvider *provider,
                                                                        SZrSemanticAnalyzer *analyzer,
                                                                        SZrLspProjectIndex *projectIndex,
                                                                        SZrString *moduleName,
                                                                        SZrLspResolvedImportedModuleEntry *outResolved) {
    if (outResolved != ZR_NULL) {
        memset(outResolved, 0, sizeof(*outResolved));
    }
    if (provider == ZR_NULL || outResolved == ZR_NULL ||
        !ZrLanguageServer_LspMetadataProvider_ResolveImportedModule(provider,
                                                                    analyzer,
                                                                    projectIndex,
                                                                    moduleName,
                                                                    &outResolved->module)) {
        return ZR_FALSE;
    }

    if (outResolved->module.sourceRecord != ZR_NULL && outResolved->module.sourceRecord->uri != ZR_NULL) {
        outResolved->declarationUri = outResolved->module.sourceRecord->uri;
        outResolved->declarationRange = metadata_provider_module_entry_range(outResolved->declarationUri);
        outResolved->hasDeclaration = ZR_TRUE;
    } else if (outResolved->module.sourceKind == ZR_LSP_IMPORTED_MODULE_SOURCE_BINARY_METADATA &&
               ZrLanguageServer_LspMetadataProvider_ResolveBinaryModuleUri(provider,
                                                                           projectIndex,
                                                                           moduleName,
                                                                           &outResolved->declarationUri) &&
               outResolved->declarationUri != ZR_NULL) {
        outResolved->declarationRange = metadata_provider_module_entry_range(outResolved->declarationUri);
        outResolved->hasDeclaration = ZR_TRUE;
        /* 现有坐标投影仍指向物理 .zro；无源码声明的 parser 关系另携带项目作用域身份。 */
        (void)ZrLanguageServer_LspVirtualDocumentIdentity_ResolveBinaryUri(
                provider->state,
                provider->context,
                projectIndex,
                moduleName,
                &outResolved->virtualDeclarationUri);
    } else if (ZrLanguageServer_LspMetadataProvider_ResolveNativeModuleUri(provider,
                                                                           projectIndex,
                                                                           moduleName,
                                                                           &outResolved->declarationUri) &&
               outResolved->declarationUri != ZR_NULL) {
        if (ZrLanguageServer_LspVirtualDocuments_IsDeclarationUri(outResolved->declarationUri)) {
            outResolved->hasDeclaration = ZrLanguageServer_LspNativeDeclarationProjection_Find(
                    provider->state, outResolved->module.nativeDescriptor,
                    outResolved->declarationUri, ZR_LSP_VIRTUAL_DECLARATION_MODULE,
                    outResolved->module.nativeDescriptor, &outResolved->declarationRange);
        } else {
            outResolved->declarationRange = metadata_provider_module_entry_range(outResolved->declarationUri);
            outResolved->hasDeclaration = ZR_TRUE;
        }
    }

    return ZR_TRUE;
}

/* 二进制读取器由调用方释放；此 provider 只转发当前项目定位。 */
TZrBool ZrLanguageServer_LspMetadataProvider_LoadBinaryModuleSource(SZrLspMetadataProvider *provider,
                                                                    SZrLspProjectIndex *projectIndex,
                                                                    SZrString *moduleName,
                                                                    SZrIoSource **outSource) {
    if (provider == ZR_NULL) {
        return ZR_FALSE;
    }

    return ZrLanguageServer_LspModuleMetadata_LoadBinaryModuleSource(provider->state,
                                                                     projectIndex,
                                                                     moduleName,
                                                                     outSource);
}

TZrBool ZrLanguageServer_LspMetadataProvider_ResolveBinaryModuleUri(SZrLspMetadataProvider *provider,
                                                                    SZrLspProjectIndex *projectIndex,
                                                                    SZrString *moduleName,
                                                                    SZrString **outUri) {
    if (provider == ZR_NULL) {
        return ZR_FALSE;
    }

    return ZrLanguageServer_LspModuleMetadata_ResolveBinaryModuleUri(provider->state,
                                                                     projectIndex,
                                                                     moduleName,
                                                                     outUri);
}

/* 精确导出范围优先；失败时外层成员/模块入口路径可回退到物理 .zro 首位。 */
TZrBool ZrLanguageServer_LspMetadataProvider_ResolveBinaryExportDeclaration(
    SZrLspMetadataProvider *provider,
    SZrLspProjectIndex *projectIndex,
    SZrString *moduleName,
    SZrString *memberName,
    SZrString **outUri,
    SZrFileRange *outRange) {
    if (provider == ZR_NULL) {
        return ZR_FALSE;
    }

    return ZrLanguageServer_LspModuleMetadata_ResolveBinaryExportDeclaration(provider->state,
                                                                             projectIndex,
                                                                             moduleName,
                                                                             memberName,
                                                                             outUri,
                                                                             outRange);
}

TZrBool ZrLanguageServer_LspMetadataProvider_ResolveNativeModuleUri(SZrLspMetadataProvider *provider,
                                                                    SZrLspProjectIndex *projectIndex,
                                                                    SZrString *moduleName,
                                                                    SZrString **outUri) {
    if (provider == ZR_NULL) {
        return ZR_FALSE;
    }

    return ZrLanguageServer_LspVirtualDocumentIdentity_ResolveNativeUri(
            provider->state, provider->context, projectIndex, moduleName, outUri);
}

/* 原生字段/方法必须用 descriptor 指针定位，避免同名成员错跳；失败清除旧声明状态。 */
TZrBool ZrLanguageServer_LspMetadataProvider_ResolveNativeTypeMemberDeclaration(
    SZrLspMetadataProvider *provider,
    SZrLspProjectIndex *projectIndex,
    SZrLspResolvedMetadataMember *resolvedMember) {
    const void *declarationIdentity;

    if (resolvedMember != ZR_NULL) {
        resolvedMember->hasDeclaration = ZR_FALSE;
        resolvedMember->declarationUri = ZR_NULL;
        memset(&resolvedMember->declarationRange, 0, sizeof(resolvedMember->declarationRange));
    }

    if (provider == ZR_NULL || provider->state == ZR_NULL || resolvedMember == ZR_NULL ||
        resolvedMember->module.moduleName == ZR_NULL || resolvedMember->ownerTypeDescriptor == ZR_NULL ||
        resolvedMember->module.nativeDescriptor == ZR_NULL ||
        (resolvedMember->memberKind != ZR_LSP_METADATA_MEMBER_FIELD &&
         resolvedMember->memberKind != ZR_LSP_METADATA_MEMBER_METHOD)) {
        return ZR_FALSE;
    }

    declarationIdentity = resolvedMember->memberKind == ZR_LSP_METADATA_MEMBER_FIELD
            ? (resolvedMember->fieldDescriptor != ZR_NULL ? (const void *)resolvedMember->fieldDescriptor
                                                           : (const void *)resolvedMember->enumMemberDescriptor)
            : (const void *)resolvedMember->methodDescriptor;
    if (!ZrLanguageServer_LspMetadataProvider_ResolveNativeModuleUri(provider,
                                                                     projectIndex,
                                                                     resolvedMember->module.moduleName,
                                                                     &resolvedMember->declarationUri) ||
        resolvedMember->declarationUri == ZR_NULL ||
        !ZrLanguageServer_LspVirtualDocuments_FindTypeMemberDeclaration(provider->state,
                                                                        resolvedMember->module.nativeDescriptor,
                                                                        resolvedMember->declarationUri,
                                                                        resolvedMember->ownerTypeDescriptor,
                                                                        declarationIdentity,
                                                                        resolvedMember->memberKind,
                                                                        &resolvedMember->declarationRange)) {
        return ZR_FALSE;
    }

    resolvedMember->hasDeclaration = ZR_TRUE;
    return ZR_TRUE;
}

/* 跨项目文件寻找当前 AST 中的类型成员；结果借用 analyzer 和项目记录，不可跨更新缓存。 */
TZrBool ZrLanguageServer_LspMetadataProvider_ResolveProjectTypeMemberDeclaration(
    SZrLspMetadataProvider *provider,
    SZrLspProjectIndex *projectIndex,
    SZrString *ownerTypeName,
    SZrString *memberName,
    SZrLspResolvedMetadataMember *outResolved) {
    if (provider == ZR_NULL || provider->state == ZR_NULL || provider->context == ZR_NULL ||
        projectIndex == ZR_NULL || ownerTypeName == ZR_NULL || memberName == ZR_NULL ||
        outResolved == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < projectIndex->files.length; index++) {
        SZrLspProjectFileRecord **recordPtr =
            (SZrLspProjectFileRecord **)ZrCore_Array_Get(&projectIndex->files, index);
        SZrLspProjectFileRecord *record;
        SZrSemanticAnalyzer *targetAnalyzer = ZR_NULL;
        SZrAstNode *typeDeclaration;
        SZrAstNode *memberDeclaration;
        EZrLspMetadataMemberKind memberKind = ZR_LSP_METADATA_MEMBER_NONE;

        if (recordPtr == ZR_NULL || *recordPtr == ZR_NULL) {
            continue;
        }

        record = *recordPtr;
        if (record->uri == ZR_NULL ||
            !metadata_provider_try_get_analyzer_for_uri(provider->state,
                                                        provider->context,
                                                        record->uri,
                                                        &targetAnalyzer) ||
            targetAnalyzer == ZR_NULL ||
            targetAnalyzer->ast == ZR_NULL) {
            continue;
        }

        typeDeclaration = metadata_provider_find_type_declaration(targetAnalyzer->ast, ownerTypeName);
        if (typeDeclaration == ZR_NULL) {
            continue;
        }

        /* TODO: 此路径按 ownerTypeName/memberName 遍历项目文件并取首项；跨模块同名类型和
         * 同名方法重载均缺来源/签名身份。需核对上层是否可把已选目标导向这里，再按
         * canonical module/type/member identity 约束候选。 */
        memberDeclaration = metadata_provider_find_type_member_declaration(typeDeclaration, memberName, &memberKind);
        if (memberDeclaration == ZR_NULL || memberKind == ZR_LSP_METADATA_MEMBER_NONE) {
            continue;
        }

        outResolved->module.projectIndex = projectIndex;
        outResolved->module.sourceRecord = record;
        outResolved->module.moduleName = record->moduleName;
        outResolved->module.sourceKind = record->isFfiWrapperSource
                                             ? ZR_LSP_IMPORTED_MODULE_SOURCE_FFI_SOURCE_WRAPPER
                                             : ZR_LSP_IMPORTED_MODULE_SOURCE_PROJECT_SOURCE;
        outResolved->memberName = memberName;
        outResolved->memberKind = memberKind;
        outResolved->ownerTypeName = ownerTypeName;
        outResolved->declarationAnalyzer = targetAnalyzer;
        outResolved->declarationUri = record->uri;
        outResolved->declarationRange =
            metadata_provider_type_member_declaration_range(provider, record->uri, memberDeclaration, memberName);
        outResolved->hasDeclaration = outResolved->declarationUri != ZR_NULL;
        outResolved->declarationSymbol =
            ZrLanguageServer_Lsp_FindSymbolAtUsageOrDefinition(targetAnalyzer, outResolved->declarationRange);
        if (outResolved->resolvedTypeText == ZR_NULL && outResolved->declarationSymbol != ZR_NULL) {
            metadata_provider_set_type_text_from_symbol(provider->state,
                                                        targetAnalyzer,
                                                        outResolved,
                                                        outResolved->declarationSymbol);
        }
        return outResolved->hasDeclaration;
    }

    return ZR_FALSE;
}

/* 二进制属性用 PropertySymbol 身份防止按名字误认；缺嵌套坐标时定位模块入口。 */
TZrBool ZrLanguageServer_LspMetadataProvider_ResolveBinaryTypeMemberDeclaration(
    SZrLspMetadataProvider *provider,
    SZrLspProjectIndex *projectIndex,
    SZrLspResolvedMetadataMember *resolvedMember) {
    if (provider == ZR_NULL || projectIndex == ZR_NULL || resolvedMember == ZR_NULL ||
        resolvedMember->module.sourceKind != ZR_LSP_IMPORTED_MODULE_SOURCE_BINARY_METADATA ||
        resolvedMember->module.moduleName == ZR_NULL ||
        resolvedMember->memberKind != ZR_LSP_METADATA_MEMBER_PROPERTY ||
        resolvedMember->typeMemberInfo == ZR_NULL ||
        !resolvedMember->hasPropertyContract ||
        resolvedMember->typeMemberInfo->propertySymbolId !=
            resolvedMember->propertyContract.propertySymbolId ||
        resolvedMember->typeMemberInfo->propertyValueTypeId !=
            resolvedMember->propertyContract.propertyTypeId ||
        !ZrLanguageServer_LspMetadataProvider_ResolveBinaryModuleUri(
            provider,
            projectIndex,
            resolvedMember->module.moduleName,
            &resolvedMember->declarationUri) ||
        resolvedMember->declarationUri == ZR_NULL) {
        return ZR_FALSE;
    }

    /* executable v34 元数据有精确属性/访问器身份，却没有嵌套源码坐标表；
     * 因此声明落到所属二进制模块入口，身份选择仍只依据 PropertySymbol。 */
    resolvedMember->declarationRange =
        metadata_provider_module_entry_range(resolvedMember->declarationUri);
    resolvedMember->hasDeclaration = ZR_TRUE;
    return ZR_TRUE;
}

/* 虚拟文档反向导航直接使用渲染记录的指针身份，再回填借用的 descriptor。 */
TZrBool ZrLanguageServer_LspMetadataProvider_FindNativeTypeMemberDeclaration(
    SZrLspMetadataProvider *provider,
    SZrLspProjectIndex *projectIndex,
    SZrString *uri,
    SZrLspPosition position,
    SZrLspResolvedMetadataMember *outResolved) {
    const ZrLibModuleDescriptor *descriptor = ZR_NULL;
    EZrLspImportedModuleSourceKind sourceKind = ZR_LSP_IMPORTED_MODULE_SOURCE_UNRESOLVED;
    TZrChar moduleNameBuffer[ZR_LIBRARY_MAX_PATH_LENGTH];
    SZrString *moduleName;
    SZrLspVirtualDeclarationMatch match;
    const ZrLibTypeDescriptor *ownerTypeDescriptor = ZR_NULL;

    if (outResolved != ZR_NULL) {
        memset(outResolved, 0, sizeof(*outResolved));
    }
    if (provider == ZR_NULL || provider->state == ZR_NULL || uri == ZR_NULL || outResolved == ZR_NULL ||
        !ZrLanguageServer_LspVirtualDocuments_ResolveDescriptorForUri(provider->state,
                                                                      provider->context,
                                                                      projectIndex,
                                                                      uri,
                                                                      &descriptor,
                                                                      &sourceKind,
                                                                      moduleNameBuffer,
                                                                      sizeof(moduleNameBuffer))) {
        return ZR_FALSE;
    }

    memset(&match, 0, sizeof(match));
    if (!ZrLanguageServer_LspVirtualDocuments_FindDeclarationAtPosition(provider->state,
                                                                        descriptor,
                                                                        uri,
                                                                        position,
                                                                        &match) ||
        (match.kind != ZR_LSP_VIRTUAL_DECLARATION_FIELD &&
         match.kind != ZR_LSP_VIRTUAL_DECLARATION_METHOD)) {
        return ZR_FALSE;
    }

    moduleName = ZrCore_String_Create(provider->state,
                                      (TZrNativeString)moduleNameBuffer,
                                      strlen(moduleNameBuffer));
    if (moduleName == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!ZrLanguageServer_LspMetadataProvider_ResolveImportedModule(provider,
                                                                    ZR_NULL,
                                                                    projectIndex,
                                                                    moduleName,
                                                                    &outResolved->module)) {
        memset(&outResolved->module, 0, sizeof(outResolved->module));
        outResolved->module.projectIndex = projectIndex;
        outResolved->module.moduleName = moduleName;
        outResolved->module.nativeDescriptor = descriptor;
        outResolved->module.sourceKind = sourceKind;
    }
    if (outResolved->module.nativeDescriptor == ZR_NULL) {
        outResolved->module.nativeDescriptor = descriptor;
        outResolved->module.moduleName = moduleName;
        outResolved->module.sourceKind = sourceKind;
    }

    ownerTypeDescriptor = match.ownerTypeDescriptor;
    if (ownerTypeDescriptor == ZR_NULL || ownerTypeDescriptor->name == ZR_NULL ||
        match.name == ZR_NULL || match.declarationIdentity == ZR_NULL) {
        return ZR_FALSE;
    }

    outResolved->module.moduleName = moduleName;
    outResolved->memberName = ZrCore_String_Create(provider->state,
                                                   (TZrNativeString)match.name,
                                                   strlen(match.name));
    outResolved->ownerTypeDescriptor = ownerTypeDescriptor;
    outResolved->typeDescriptor = ownerTypeDescriptor;
    outResolved->ownerTypeName = ZrCore_String_Create(provider->state,
                                                      (TZrNativeString)ownerTypeDescriptor->name,
                                                      strlen(ownerTypeDescriptor->name));
    outResolved->declarationUri = uri;
    outResolved->declarationRange = match.range;

    /* The projection records enum members as FIELD too, with the enum member as identity. */
    if (match.kind == ZR_LSP_VIRTUAL_DECLARATION_FIELD) {
        outResolved->memberKind = ZR_LSP_METADATA_MEMBER_FIELD;
        for (TZrSize fieldIndex = 0; fieldIndex < ownerTypeDescriptor->fieldCount; fieldIndex++) {
            const ZrLibFieldDescriptor *fieldDescriptor = &ownerTypeDescriptor->fields[fieldIndex];
            if (fieldDescriptor == match.declarationIdentity) {
                outResolved->fieldDescriptor = fieldDescriptor;
                outResolved->hasDeclaration = ZR_TRUE;
                metadata_provider_set_type_text(provider->state, outResolved, fieldDescriptor->typeName);
                return ZR_TRUE;
            }
        }
        for (TZrSize memberIndex = 0; memberIndex < ownerTypeDescriptor->enumMemberCount; memberIndex++) {
            if (&ownerTypeDescriptor->enumMembers[memberIndex] == match.declarationIdentity) {
                outResolved->enumMemberDescriptor = &ownerTypeDescriptor->enumMembers[memberIndex];
                outResolved->hasDeclaration = ZR_TRUE;
                metadata_provider_set_type_text(provider->state, outResolved, ownerTypeDescriptor->name);
                return ZR_TRUE;
            }
        }
    } else {
        outResolved->memberKind = ZR_LSP_METADATA_MEMBER_METHOD;
        for (TZrSize methodIndex = 0; methodIndex < ownerTypeDescriptor->methodCount; methodIndex++) {
            const ZrLibMethodDescriptor *methodDescriptor = &ownerTypeDescriptor->methods[methodIndex];
            if (methodDescriptor == match.declarationIdentity) {
                outResolved->methodDescriptor = methodDescriptor;
                outResolved->hasDeclaration = ZR_TRUE;
                metadata_provider_set_type_text(provider->state, outResolved, methodDescriptor->returnTypeName);
                return ZR_TRUE;
            }
        }
    }

    return ZR_FALSE;
}

const TZrChar *ZrLanguageServer_LspMetadataProvider_SourceKindLabel(EZrLspImportedModuleSourceKind sourceKind) {
    return ZrLanguageServer_LspModuleMetadata_SourceKindLabel(sourceKind);
}

/* 依次汇集 parser 原型、原生 descriptor、项目源码及二进制导出；成功可能只意味着模块解析成功。 */
TZrBool ZrLanguageServer_LspMetadataProvider_ResolveImportedMember(SZrLspMetadataProvider *provider,
                                                                   SZrSemanticAnalyzer *analyzer,
                                                                   SZrLspProjectIndex *projectIndex,
                                                                   SZrString *moduleName,
                                                                   SZrString *memberName,
                                                                   SZrLspResolvedMetadataMember *outResolved) {
    SZrIoSource *binarySource = ZR_NULL;

    if (outResolved == ZR_NULL) {
        return ZR_FALSE;
    }

    memset(outResolved, 0, sizeof(*outResolved));
    outResolved->memberName = memberName;
    outResolved->declarationRange = metadata_provider_module_entry_range(ZR_NULL);
    if (provider == ZR_NULL || provider->state == ZR_NULL || moduleName == ZR_NULL || memberName == ZR_NULL ||
        !ZrLanguageServer_LspMetadataProvider_ResolveImportedModule(provider,
                                                                    analyzer,
                                                                    projectIndex,
                                                                    moduleName,
                                                                    &outResolved->module)) {
        return ZR_FALSE;
    }

    if (outResolved->module.modulePrototype != ZR_NULL) {
        metadata_provider_resolve_module_prototype_member(provider->state,
                                                          analyzer,
                                                          outResolved->module.modulePrototype,
                                                          memberName,
                                                          outResolved);
    }

    if (outResolved->module.nativeDescriptor != ZR_NULL) {
        metadata_provider_find_native_member(provider->state,
                                             outResolved->module.nativeDescriptor,
                                             memberName,
                                             outResolved);
    }

    /* 源码 analyzer 可重建并覆盖原型展示；借出的 symbol 与 AST 只在项目缓存有效期内可用。 */
    if (outResolved->module.sourceRecord != ZR_NULL && outResolved->module.sourceRecord->uri != ZR_NULL &&
        provider->context != ZR_NULL) {
        metadata_provider_try_get_analyzer_for_uri(provider->state,
                                                   provider->context,
                                                   outResolved->module.sourceRecord->uri,
                                                   &outResolved->declarationAnalyzer);
        if (outResolved->declarationAnalyzer != ZR_NULL) {
            outResolved->declarationSymbol =
                metadata_provider_find_public_global_symbol(outResolved->declarationAnalyzer, memberName);
        }
        if (outResolved->declarationSymbol != ZR_NULL) {
            metadata_provider_resolve_symbol_descriptor(provider->state,
                                                        outResolved->declarationAnalyzer,
                                                        outResolved->declarationSymbol,
                                                        outResolved);
            outResolved->declarationUri = outResolved->module.sourceRecord->uri;
            outResolved->declarationRange = ZrLanguageServer_Lsp_GetSymbolLookupRange(outResolved->declarationSymbol);
            outResolved->hasDeclaration = ZR_TRUE;
            return ZR_TRUE;
        }
    }

    if (outResolved->module.sourceKind == ZR_LSP_IMPORTED_MODULE_SOURCE_BINARY_METADATA &&
        ZrLanguageServer_LspMetadataProvider_LoadBinaryModuleSource(provider,
                                                                    projectIndex,
                                                                    moduleName,
                                                                    &binarySource) &&
        binarySource != ZR_NULL) {
        metadata_provider_resolve_binary_member(provider->state, binarySource, memberName, outResolved);
    }

    /* 读取器释放前必须把任何返回给调用方的类型文本转成 GC 字符串。 */
    if (binarySource != ZR_NULL) {
        ZrLanguageServer_LspModuleMetadata_FreeBinaryModuleSource(provider->state->global, binarySource);
    }

    if (outResolved->module.sourceKind == ZR_LSP_IMPORTED_MODULE_SOURCE_BINARY_METADATA &&
        ZrLanguageServer_LspMetadataProvider_ResolveBinaryExportDeclaration(provider,
                                                                            projectIndex,
                                                                            moduleName,
                                                                            memberName,
                                                                            &outResolved->declarationUri,
                                                                            &outResolved->declarationRange)) {
        outResolved->hasDeclaration = ZR_TRUE;
    } else if (outResolved->module.sourceKind == ZR_LSP_IMPORTED_MODULE_SOURCE_BINARY_METADATA &&
               ZrLanguageServer_LspMetadataProvider_ResolveBinaryModuleUri(provider,
                                                                           projectIndex,
                                                                           moduleName,
                                                                           &outResolved->declarationUri) &&
               outResolved->declarationUri != ZR_NULL) {
        outResolved->declarationRange = metadata_provider_module_entry_range(outResolved->declarationUri);
        outResolved->hasDeclaration = ZR_TRUE;
    } else if (ZrLanguageServer_LspMetadataProvider_ResolveNativeModuleUri(provider,
                                                                           projectIndex,
                                                                           moduleName,
                                                                           &outResolved->declarationUri) &&
               outResolved->declarationUri != ZR_NULL) {
        if (ZrLanguageServer_LspVirtualDocuments_IsDeclarationUri(outResolved->declarationUri)) {
            outResolved->hasDeclaration =
                    ZrLanguageServer_LspNativeDeclarationProjection_ResolveMember(
                            provider->state, outResolved);
        } else {
            outResolved->declarationRange = metadata_provider_module_entry_range(outResolved->declarationUri);
            outResolved->hasDeclaration = ZR_TRUE;
        }
    }

    return ZR_TRUE;
}

/* 模块 hover 只说明名称与来源；具体成员文档由成员入口补充。 */
TZrBool ZrLanguageServer_LspMetadataProvider_CreateImportedModuleHover(SZrLspMetadataProvider *provider,
                                                                       const SZrLspResolvedImportedModule *resolvedModule,
                                                                       SZrFileRange range,
                                                                       SZrLspHover **result) {
    const TZrChar *moduleText;
    const TZrChar *sourceKind;
    TZrChar buffer[ZR_LSP_TEXT_BUFFER_LENGTH];

    if (provider == ZR_NULL || resolvedModule == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    moduleText = metadata_provider_string_text(resolvedModule->moduleName);
    sourceKind = ZrLanguageServer_LspMetadataProvider_SourceKindLabel(resolvedModule->sourceKind);
    snprintf(buffer,
             sizeof(buffer),
             "module <%s>\n\nSource: %s",
             moduleText != ZR_NULL ? moduleText : "",
             sourceKind != ZR_NULL ? sourceKind : "unresolved");
    return metadata_provider_create_hover(provider,
                                          metadata_provider_create_markdown_text(provider->state, buffer),
                                          range,
                                          result);
}

/* hover 优先使用来源文件的文档快照和符号说明；外部元数据再按类别给保底信息。 */
TZrBool ZrLanguageServer_LspMetadataProvider_CreateImportedMemberHover(SZrLspMetadataProvider *provider,
                                                                       SZrSemanticAnalyzer *analyzer,
                                                                       const SZrLspResolvedMetadataMember *resolvedMember,
                                                                       SZrFileRange range,
                                                                       SZrLspHover **result) {
    const TZrChar *sourceKind;
    const TZrChar *hoverSourceText;
    const TZrChar *memberText;
    TZrChar buffer[ZR_LSP_LONG_TEXT_BUFFER_LENGTH];
    SZrString *content = ZR_NULL;
    SZrString *sourceSection;
    SZrString *hoverUri = ZR_NULL;
    SZrFileVersion *fileVersion = ZR_NULL;
    SZrFileVersionContentSnapshot snapshot = {0};
    TZrChar sourceBuffer[ZR_LSP_TEXT_BUFFER_LENGTH];
    TZrBool hasSnapshot = ZR_FALSE;
    TZrBool useExternalSourceHover;
    SZrSemanticAnalyzer *targetAnalyzer = analyzer;

    if (provider == ZR_NULL || resolvedMember == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    memberText = metadata_provider_string_text(resolvedMember->memberName);
    sourceKind = ZrLanguageServer_LspMetadataProvider_SourceKindLabel(resolvedMember->module.sourceKind);
    hoverSourceText = metadata_provider_hover_source_text(resolvedMember,
                                                           sourceKind != ZR_NULL ? sourceKind : "project source");
    useExternalSourceHover =
            resolvedMember->module.sourceKind != ZR_LSP_IMPORTED_MODULE_SOURCE_PROJECT_SOURCE;
    if (resolvedMember->declarationUri != ZR_NULL) {
        hoverUri = resolvedMember->declarationUri;
    } else if (resolvedMember->module.sourceRecord != ZR_NULL) {
        hoverUri = resolvedMember->module.sourceRecord->uri;
    }
    if (resolvedMember->declarationAnalyzer != ZR_NULL) {
        targetAnalyzer = resolvedMember->declarationAnalyzer;
    } else if (hoverUri != ZR_NULL && provider->context != ZR_NULL) {
        metadata_provider_try_get_analyzer_for_uri(provider->state, provider->context, hoverUri, &targetAnalyzer);
    }
    if (useExternalSourceHover && resolvedMember->declarationSymbol != ZR_NULL &&
        hoverUri != ZR_NULL &&
        provider->context != ZR_NULL) {
        fileVersion = ZrLanguageServer_Lsp_GetDocumentFileVersion(provider->context, hoverUri);
        /* TODO: 此分支可能重建 analyzer；当前调用者通常成对保存 declarationAnalyzer 和
         * declarationSymbol，需在缓存失效/并发更新场景验证旧 symbol 是否仍覆盖后续文档读取。 */
        if (!ZrLanguageServer_FileVersionContentSnapshot_Acquire(provider->state, fileVersion, &snapshot)) {
            metadata_provider_try_get_analyzer_for_uri(provider->state, provider->context, hoverUri, &targetAnalyzer);
            fileVersion = ZrLanguageServer_Lsp_GetDocumentFileVersion(provider->context, hoverUri);
            hasSnapshot =
                ZrLanguageServer_FileVersionContentSnapshot_Acquire(provider->state, fileVersion, &snapshot);
        } else {
            hasSnapshot = ZR_TRUE;
        }

        if (hasSnapshot) {
            content = ZrLanguageServer_Lsp_BuildSymbolMarkdownDocumentation(provider->state,
                                                                            targetAnalyzer,
                                                                            resolvedMember->declarationSymbol,
                                                                            snapshot.content,
                                                                            snapshot.contentLength);

            content = ZrLanguageServer_Lsp_AppendSymbolFfiMetadataMarkdown(provider->state,
                                                                           content,
                                                                           resolvedMember->declarationSymbol);

            snprintf(sourceBuffer,
                     sizeof(sourceBuffer),
                     "Source: %s",
                     hoverSourceText != ZR_NULL ? hoverSourceText : "project source");
            sourceSection = metadata_provider_create_markdown_text(provider->state, sourceBuffer);
            content = metadata_provider_append_markdown_section(provider->state, content, sourceSection);
            content = metadata_provider_append_markdown_section(provider->state,
                                                                content,
                                                                ZrLanguageServer_Lsp_ExtractLeadingCommentMarkdown(
                                                                    provider->state,
                                                                    resolvedMember->declarationSymbol,
                                                                    snapshot.content,
                                                                    snapshot.contentLength));
        }
    }
    if (hasSnapshot) {
        ZrLanguageServer_FileVersionContentSnapshot_Free(provider->state, &snapshot);
    }

    if (content == ZR_NULL) {
        switch (resolvedMember->memberKind) {
            case ZR_LSP_METADATA_MEMBER_MODULE:
                snprintf(buffer,
                         sizeof(buffer),
                         "module <%s>\n\nSource: %s",
                         resolvedMember->moduleLinkDescriptor != ZR_NULL &&
                                  resolvedMember->moduleLinkDescriptor->moduleName != ZR_NULL
                              ? resolvedMember->moduleLinkDescriptor->moduleName
                              : "",
                         hoverSourceText != ZR_NULL ? hoverSourceText : "unresolved");
                break;
            case ZR_LSP_METADATA_MEMBER_CONSTANT:
                snprintf(buffer,
                         sizeof(buffer),
                         "**constant** `%s`\n\nType: %s\n\nSource: %s%s%s",
                         memberText != ZR_NULL ? memberText : "",
                         resolvedMember->resolvedTypeText != ZR_NULL
                             ? metadata_provider_string_text(resolvedMember->resolvedTypeText)
                             : metadata_provider_exact_type_failure_text(),
                         hoverSourceText != ZR_NULL ? hoverSourceText : "unresolved",
                         resolvedMember->constantDescriptor != ZR_NULL && resolvedMember->constantDescriptor->documentation != ZR_NULL
                             ? "\n\n"
                             : (resolvedMember->typeHintDescriptor != ZR_NULL &&
                                         resolvedMember->typeHintDescriptor->documentation != ZR_NULL
                                     ? "\n\n"
                                    : ""),
                         resolvedMember->constantDescriptor != ZR_NULL && resolvedMember->constantDescriptor->documentation != ZR_NULL
                             ? resolvedMember->constantDescriptor->documentation
                             : (resolvedMember->typeHintDescriptor != ZR_NULL &&
                                        resolvedMember->typeHintDescriptor->documentation != ZR_NULL
                                    ? resolvedMember->typeHintDescriptor->documentation
                                    : ""));
                break;
            case ZR_LSP_METADATA_MEMBER_FUNCTION: {
                SZrLspExternalCallableContract callableContract;
                TZrChar signatureBuffer[ZR_LSP_TEXT_BUFFER_LENGTH];
                const TZrChar *documentation =
                        resolvedMember->functionDescriptor != ZR_NULL &&
                                resolvedMember->functionDescriptor->documentation !=
                                        ZR_NULL
                                ? resolvedMember->functionDescriptor->documentation
                                : (resolvedMember->typeHintDescriptor != ZR_NULL &&
                                           resolvedMember->typeHintDescriptor
                                                   ->documentation != ZR_NULL
                                           ? resolvedMember->typeHintDescriptor
                                                     ->documentation
                                           : "");

                if (ZrLanguageServer_LspExternalCallableContract_FromResolvedMember(
                            resolvedMember, &callableContract) &&
                    ZrLanguageServer_LspExternalCallableContract_Format(
                            &callableContract,
                            signatureBuffer,
                            sizeof(signatureBuffer))) {
                    snprintf(buffer,
                             sizeof(buffer),
                             "**function** `%s`\n\nSignature: %s\n\nSource: %s%s%s",
                             memberText != ZR_NULL ? memberText : "",
                             signatureBuffer,
                             hoverSourceText != ZR_NULL ? hoverSourceText
                                                        : "unresolved",
                             documentation[0] != '\0' ? "\n\n" : "",
                             documentation);
                } else {
                    snprintf(buffer,
                             sizeof(buffer),
                             "**function** `%s`\n\nType: %s\n\nSource: %s%s%s",
                             memberText != ZR_NULL ? memberText : "",
                             resolvedMember->resolvedTypeText != ZR_NULL
                                     ? metadata_provider_string_text(
                                               resolvedMember->resolvedTypeText)
                                     : metadata_provider_exact_type_failure_text(),
                             hoverSourceText != ZR_NULL ? hoverSourceText
                                                        : "unresolved",
                             documentation[0] != '\0' ? "\n\n" : "",
                             documentation);
                }
                break;
            }
            case ZR_LSP_METADATA_MEMBER_TYPE:
                snprintf(buffer,
                         sizeof(buffer),
                         "**%s** `%s`\n\nType: %s\n\nSource: %s%s%s",
                         resolvedMember->typeDescriptor != ZR_NULL
                             ? metadata_provider_native_type_kind(resolvedMember->typeDescriptor)
                         : resolvedMember->typeHintDescriptor != ZR_NULL &&
                                         resolvedMember->typeHintDescriptor->symbolKind != ZR_NULL
                                 ? resolvedMember->typeHintDescriptor->symbolKind
                                 : "type",
                         memberText != ZR_NULL ? memberText : "",
                         resolvedMember->resolvedTypeText != ZR_NULL
                             ? metadata_provider_string_text(resolvedMember->resolvedTypeText)
                             : metadata_provider_exact_type_failure_text(),
                         hoverSourceText != ZR_NULL ? hoverSourceText : "unresolved",
                         resolvedMember->typeDescriptor != ZR_NULL && resolvedMember->typeDescriptor->documentation != ZR_NULL
                             ? "\n\n"
                             : (resolvedMember->typeHintDescriptor != ZR_NULL &&
                                         resolvedMember->typeHintDescriptor->documentation != ZR_NULL
                                     ? "\n\n"
                                    : ""),
                         resolvedMember->typeDescriptor != ZR_NULL && resolvedMember->typeDescriptor->documentation != ZR_NULL
                             ? resolvedMember->typeDescriptor->documentation
                             : (resolvedMember->typeHintDescriptor != ZR_NULL &&
                                        resolvedMember->typeHintDescriptor->documentation != ZR_NULL
                                    ? resolvedMember->typeHintDescriptor->documentation
                                    : ""));
                break;
            case ZR_LSP_METADATA_MEMBER_FIELD: {
                const TZrChar *documentation =
                        resolvedMember->fieldDescriptor != ZR_NULL ? resolvedMember->fieldDescriptor->documentation
                        : resolvedMember->enumMemberDescriptor != ZR_NULL
                                ? resolvedMember->enumMemberDescriptor->documentation
                                : ZR_NULL;

                snprintf(buffer,
                         sizeof(buffer),
                         "**%s** `%s`\n\nType: %s\n\nReceiver: %s\n\nSource: %s%s%s",
                         resolvedMember->enumMemberDescriptor != ZR_NULL ? "enum member" : "field",
                         memberText != ZR_NULL ? memberText : "",
                         resolvedMember->resolvedTypeText != ZR_NULL
                             ? metadata_provider_string_text(resolvedMember->resolvedTypeText)
                             : metadata_provider_exact_type_failure_text(),
                         resolvedMember->ownerTypeName != ZR_NULL
                             ? metadata_provider_string_text(resolvedMember->ownerTypeName)
                             : metadata_provider_exact_type_failure_text(),
                         hoverSourceText != ZR_NULL ? hoverSourceText : "unresolved",
                         documentation != ZR_NULL ? "\n\n" : "",
                         documentation != ZR_NULL ? documentation : "");
                break;
            }
            case ZR_LSP_METADATA_MEMBER_PROPERTY:
                if (!resolvedMember->hasPropertyContract ||
                    resolvedMember->resolvedTypeText == ZR_NULL) {
                    return ZR_FALSE;
                }
                content = ZrLanguageServer_LspPropertyContract_FormatQuery(
                        provider->state,
                        resolvedMember->memberName,
                        metadata_provider_string_text(resolvedMember->resolvedTypeText),
                        &resolvedMember->propertyContract);
                if (content == ZR_NULL) {
                    return ZR_FALSE;
                }
                snprintf(sourceBuffer,
                         sizeof(sourceBuffer),
                         "Source: %s",
                         hoverSourceText != ZR_NULL ? hoverSourceText : "unresolved");
                content = metadata_provider_append_markdown_section(
                        provider->state,
                        content,
                        metadata_provider_create_markdown_text(provider->state, sourceBuffer));
                if (resolvedMember->typeMemberInfo != ZR_NULL &&
                    resolvedMember->typeMemberInfo->contractRole ==
                            ZR_MEMBER_CONTRACT_ROLE_POOL_REF_PROJECTION) {
                    content = metadata_provider_append_markdown_section(
                            provider->state,
                            content,
                            metadata_provider_create_markdown_text(
                                    provider->state,
                                    resolvedMember->propertyContract.referenceAccess ==
                                                    ZR_REFERENCE_ACCESS_WRITABLE
                                            ? "Stable-slot projection: getter-only writable reference; valid only within the active stable-slot guard."
                                            : "Stable-slot projection: getter-only readonly reference; valid only within the active stable-slot guard."));
                }
                return metadata_provider_create_hover(
                        provider,
                        content,
                        range,
                        result);
            case ZR_LSP_METADATA_MEMBER_METHOD: {
                SZrParserSemanticCallQuery callQuery;
                SZrLspExternalCallableContract callableContract;
                TZrChar signatureBuffer[ZR_LSP_TEXT_BUFFER_LENGTH];
                TZrChar parameterBuffer[ZR_LSP_TEXT_BUFFER_LENGTH];
                TZrSize parameterUsed = 0;
                const TZrChar *documentation = "";
                parameterBuffer[0] = '\0';

                if (resolvedMember->methodDescriptor != ZR_NULL &&
                    !resolvedMember->methodDescriptor->isStatic &&
                    analyzer != ZR_NULL &&
                    analyzer->semanticContext != ZR_NULL &&
                    ZrParser_SemanticQuery_CallAt(
                            analyzer->semanticContext,
                            range,
                            ZR_NULL,
                            &callQuery)) {
                    if (!ZrLanguageServer_LspExternalCallableContract_FromResolvedMethod(
                                resolvedMember,
                                analyzer->semanticContext,
                                callQuery.callableTypeId,
                                &callableContract) ||
                        !ZrLanguageServer_LspExternalCallableContract_Format(
                                &callableContract,
                                signatureBuffer,
                                sizeof(signatureBuffer))) {
                        return ZR_FALSE;
                    }
                    documentation =
                            resolvedMember->methodDescriptor->documentation !=
                                    ZR_NULL
                                    ? resolvedMember->methodDescriptor
                                              ->documentation
                                    : "";
                    snprintf(
                            buffer,
                            sizeof(buffer),
                            "**method** `%s`\n\nSignature: %s\n\nReceiver: %s\n\nSource: %s%s%s",
                            memberText != ZR_NULL ? memberText : "",
                            signatureBuffer,
                            resolvedMember->ownerTypeName != ZR_NULL
                                    ? metadata_provider_string_text(
                                              resolvedMember->ownerTypeName)
                                    : metadata_provider_exact_type_failure_text(),
                            hoverSourceText != ZR_NULL ? hoverSourceText
                                                       : "unresolved",
                            documentation[0] != '\0' ? "\n\n" : "",
                            documentation);
                    break;
                }

                if (resolvedMember->methodDescriptor != ZR_NULL) {
                    for (TZrSize index = 0; index < resolvedMember->methodDescriptor->parameterCount; index++) {
                        const ZrLibParameterDescriptor *parameter = &resolvedMember->methodDescriptor->parameters[index];
                        TZrInt32 written;

                        written = snprintf(parameterBuffer + parameterUsed,
                                           sizeof(parameterBuffer) - parameterUsed,
                                           "%s%s%s%s",
                                           index > 0 ? ", " : "",
                                           parameter->name != ZR_NULL ? parameter->name : "",
                                           parameter->name != ZR_NULL ? ": " : "",
                                           metadata_provider_type_text_or_failure(parameter->typeName));
                        if (written <= 0 || (TZrSize)written >= sizeof(parameterBuffer) - parameterUsed) {
                            break;
                        }
                        parameterUsed += (TZrSize)written;
                    }
                    documentation = resolvedMember->methodDescriptor->documentation != ZR_NULL
                                        ? resolvedMember->methodDescriptor->documentation
                                        : "";
                }

                snprintf(buffer,
                         sizeof(buffer),
                         "**method** `%s`\n\nSignature: %s(%s): %s\n\nReceiver: %s\n\nSource: %s%s%s",
                         memberText != ZR_NULL ? memberText : "",
                         resolvedMember->methodDescriptor != ZR_NULL && resolvedMember->methodDescriptor->name != ZR_NULL
                             ? resolvedMember->methodDescriptor->name
                             : (memberText != ZR_NULL ? memberText : ""),
                         parameterBuffer,
                         resolvedMember->resolvedTypeText != ZR_NULL
                             ? metadata_provider_string_text(resolvedMember->resolvedTypeText)
                             : metadata_provider_exact_type_failure_text(),
                         resolvedMember->ownerTypeName != ZR_NULL
                             ? metadata_provider_string_text(resolvedMember->ownerTypeName)
                             : metadata_provider_exact_type_failure_text(),
                         hoverSourceText != ZR_NULL ? hoverSourceText : "unresolved",
                         documentation[0] != '\0' ? "\n\n" : "",
                         documentation);
                break;
            }
            default:
                return ZR_FALSE;
        }

        content = metadata_provider_create_markdown_text(provider->state, buffer);
    }

    return metadata_provider_create_hover(provider,
                                          content,
                                          range,
                                          result);
}

/* 源码 analyzer、二进制读取器、原生 descriptor、parser 原型按来源可用性投影；
 * 二进制读取器在函数退出前释放，结果项应持有自己的文本。 */
TZrBool ZrLanguageServer_LspMetadataProvider_AppendImportedModuleCompletions(
    SZrLspMetadataProvider *provider,
    SZrSemanticAnalyzer *analyzer,
    const SZrLspResolvedImportedModule *resolvedModule,
    SZrArray *result) {
    SZrIoSource *binarySource = ZR_NULL;

    if (provider == ZR_NULL || resolvedModule == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    if (resolvedModule->sourceRecord != ZR_NULL && resolvedModule->sourceRecord->uri != ZR_NULL &&
        provider->context != ZR_NULL) {
        SZrSemanticAnalyzer *targetAnalyzer = ZR_NULL;

        metadata_provider_try_get_analyzer_for_uri(provider->state,
                                                   provider->context,
                                                   resolvedModule->sourceRecord->uri,
                                                   &targetAnalyzer);
        if (targetAnalyzer != ZR_NULL &&
            targetAnalyzer->symbolTable != ZR_NULL &&
            targetAnalyzer->symbolTable->globalScope != ZR_NULL) {
            for (TZrSize index = 0; index < targetAnalyzer->symbolTable->globalScope->symbols.length; index++) {
                SZrSymbol **symbolPtr =
                    (SZrSymbol **)ZrCore_Array_Get(&targetAnalyzer->symbolTable->globalScope->symbols, index);
                if (symbolPtr != ZR_NULL && *symbolPtr != ZR_NULL &&
                    (*symbolPtr)->accessModifier == ZR_ACCESS_PUBLIC) {
                    metadata_provider_append_project_symbol_completion(provider->state,
                                                                       targetAnalyzer,
                                                                       *symbolPtr,
                                                                       result);
                }
            }
        }
        return ZR_TRUE;
    }

    if (resolvedModule->sourceKind == ZR_LSP_IMPORTED_MODULE_SOURCE_BINARY_METADATA &&
        ZrLanguageServer_LspMetadataProvider_LoadBinaryModuleSource(provider,
                                                                    resolvedModule->projectIndex,
                                                                    resolvedModule->moduleName,
                                                                    &binarySource) &&
        binarySource != ZR_NULL &&
        binarySource->modulesLength > 0 &&
        binarySource->modules != ZR_NULL &&
        binarySource->modules[0].entryFunction != ZR_NULL) {
        metadata_provider_append_binary_module_completions(provider->state, binarySource->modules[0].entryFunction, result);
    }

    if (resolvedModule->nativeDescriptor != ZR_NULL) {
        metadata_provider_append_native_module_completions(provider->state, resolvedModule->nativeDescriptor, result);
    }

    if (resolvedModule->modulePrototype != ZR_NULL) {
        metadata_provider_append_module_prototype_completions(provider->state,
                                                              analyzer,
                                                              resolvedModule->modulePrototype,
                                                              result,
                                                              result->length > 0);
    }

    if (binarySource != ZR_NULL) {
        ZrLanguageServer_LspModuleMetadata_FreeBinaryModuleSource(provider->state->global, binarySource);
    }
    return result->length > 0;
}
