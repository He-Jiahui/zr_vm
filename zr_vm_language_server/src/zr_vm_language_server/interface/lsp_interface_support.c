//
// Created by Auto on 2025/01/XX.
//

#include "interface/lsp_interface_internal.h"
#include "interface/lsp_canonical_symbol_display.h"
#include "interface/lsp_diagnostic_fixes.h"
#include "metadata/lsp_metadata_provider.h"
#include "module/lsp_module_metadata.h"
#include "project/lsp_project_internal.h"
#include "semantic/query/lsp_semantic_import_chain.h"
#include "semantic/lsp_property_contract.h"
#include "semantic/analyzer/semantic_analyzer_internal.h"
#include "zr_vm_language_server/lsp_uri.h"

#include "zr_vm_parser/type_inference.h"
#include "type_inference_internal.h"
#include "zr_vm_library/file.h"

static TZrBool symbol_name_matches(SZrSymbol *symbol, SZrString *name);
static TZrInt32 completion_metadata_symbol_priority(SZrSymbol *symbol);
static TZrBool completion_metadata_symbol_is_better(SZrSymbol *candidate, SZrSymbol *best);
static SZrSymbol *find_symbol_for_completion_metadata(SZrSymbolTable *table, SZrString *name);
static const SZrTypePrototypeInfo *find_type_prototype_by_text(SZrSemanticAnalyzer *analyzer,
                                                               const TZrChar *typeName);
static void append_type_prototype_member_completions(SZrState *state,
                                                     SZrSemanticAnalyzer *analyzer,
                                                     const SZrTypePrototypeInfo *prototype,
                                                     TZrBool wantStatic,
                                                     TZrSize depth,
                                                     SZrArray *result);
static TZrBool extract_base_type_name(const TZrChar *typeName,
                                      TZrChar *buffer,
                                      TZrSize bufferSize);

/* 递归枚举继承成员时识别直接回边；调用方仍以深度上限兜底更长的类型环。 */
static TZrBool type_prototype_matches_name(const SZrTypePrototypeInfo *prototype, SZrString *typeName) {
    return prototype != ZR_NULL && prototype->name != ZR_NULL && typeName != ZR_NULL &&
           ZrCore_String_Equal(prototype->name, typeName);
}

/* 本文件的名称匹配、Markdown 拼接共用此视图；返回的指针借用原 SZrString，不能独立释放。 */
static void get_string_view(SZrString *value, TZrNativeString *text, TZrSize *length) {
    if (text == ZR_NULL || length == ZR_NULL) {
        return;
    }

    *text = ZR_NULL;
    *length = 0;
    if (value == ZR_NULL) {
        return;
    }

    if (value->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
        *text = ZrCore_String_GetNativeStringShort(value);
        *length = value->shortStringLength;
    } else {
        *text = ZrCore_String_GetNativeString(value);
        *length = value->longStringLength;
    }
}

/* 接收者补全仅接受足以约束成员集合的类型文本，避免把 object/unknown 当作精确类型。 */
static TZrBool receiver_type_text_is_specific(const TZrChar *text) {
    return text != ZR_NULL && text[0] != '\0' &&
           strcmp(text, "cannot infer exact type") != 0 &&
           strcmp(text, "object") != 0 &&
           strcmp(text, "unknown") != 0;
}

/* 补全和导航以声明符号区分类型名的静态成员与实例成员，不能仅凭名称猜测。 */
static TZrBool receiver_symbol_is_type_declaration(const SZrSymbol *symbol) {
    if (symbol == ZR_NULL) {
        return ZR_FALSE;
    }

    return symbol->type == ZR_SYMBOL_CLASS ||
           symbol->type == ZR_SYMBOL_STRUCT ||
           symbol->type == ZR_SYMBOL_INTERFACE ||
           symbol->type == ZR_SYMBOL_ENUM;
}

/* extern 声明归属判定优先用字节偏移，缺失偏移时才按行列比较；两端 source 需可比。 */
static TZrBool lsp_interface_support_file_range_contains_range(SZrFileRange outer, SZrFileRange inner) {
    if (!ZrLanguageServer_Lsp_StringsEqual(outer.source, inner.source) &&
        outer.source != ZR_NULL &&
        inner.source != ZR_NULL) {
        return ZR_FALSE;
    }

    if (outer.start.offset > 0 && outer.end.offset > 0 &&
        inner.start.offset > 0 && inner.end.offset > 0) {
        return outer.start.offset <= inner.start.offset &&
               inner.end.offset <= outer.end.offset;
    }

    return ((outer.start.line < inner.start.line) ||
            (outer.start.line == inner.start.line && outer.start.column <= inner.start.column)) &&
           ((inner.end.line < outer.end.line) ||
            (inner.end.line == outer.end.line && inner.end.column <= outer.end.column));
}

/* 为无项目文件记录的接收者声明追溯 extern 块，以免把 FFI 包装声明误报为普通项目源码。 */
static TZrBool receiver_project_range_is_declared_in_extern_block(SZrAstNode *node, SZrFileRange range) {
    if (node == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (node->type) {
        case ZR_AST_SCRIPT:
            if (node->data.script.statements != ZR_NULL && node->data.script.statements->nodes != ZR_NULL) {
                for (TZrSize index = 0; index < node->data.script.statements->count; index++) {
                    if (receiver_project_range_is_declared_in_extern_block(node->data.script.statements->nodes[index],
                                                                           range)) {
                        return ZR_TRUE;
                    }
                }
            }
            return ZR_FALSE;

        case ZR_AST_COMPILE_TIME_DECLARATION:
            return node->data.compileTimeDeclaration.declaration != ZR_NULL &&
                   receiver_project_range_is_declared_in_extern_block(node->data.compileTimeDeclaration.declaration,
                                                                      range);

        case ZR_AST_BLOCK:
            if (node->data.block.body != ZR_NULL && node->data.block.body->nodes != ZR_NULL) {
                for (TZrSize index = 0; index < node->data.block.body->count; index++) {
                    if (receiver_project_range_is_declared_in_extern_block(node->data.block.body->nodes[index],
                                                                           range)) {
                        return ZR_TRUE;
                    }
                }
            }
            return ZR_FALSE;

        case ZR_AST_EXTERN_BLOCK:
            if (node->data.externBlock.declarations != ZR_NULL &&
                node->data.externBlock.declarations->nodes != ZR_NULL) {
                for (TZrSize index = 0; index < node->data.externBlock.declarations->count; index++) {
                    SZrAstNode *declaration = node->data.externBlock.declarations->nodes[index];

                    if (declaration != ZR_NULL &&
                        lsp_interface_support_file_range_contains_range(declaration->location, range)) {
                        return ZR_TRUE;
                    }
                }
            }
            return ZR_FALSE;

        default:
            return ZR_FALSE;
    }
}

/* 元数据来源分类的 AST 回退路径：直接 extern 声明和 extern 块内声明都属于 FFI 包装。 */
static TZrBool receiver_project_declaration_is_ffi_wrapper(SZrSemanticAnalyzer *analyzer,
                                                           SZrAstNode *declarationNode,
                                                           SZrFileRange declarationRange) {
    if (declarationNode != ZR_NULL &&
        (declarationNode->type == ZR_AST_EXTERN_FUNCTION_DECLARATION ||
         declarationNode->type == ZR_AST_EXTERN_DELEGATE_DECLARATION)) {
        return ZR_TRUE;
    }

    if (analyzer == ZR_NULL || analyzer->ast == ZR_NULL) {
        return ZR_FALSE;
    }

    if ((declarationRange.end.offset <= declarationRange.start.offset &&
         declarationRange.end.line <= declarationRange.start.line &&
         declarationRange.source == ZR_NULL) &&
        declarationNode != ZR_NULL) {
        declarationRange = declarationNode->location;
    }

    return receiver_project_range_is_declared_in_extern_block(analyzer->ast, declarationRange);
}

/* 优先信任项目索引的文件来源，再从声明 AST 推断；后续悬停和导航按来源选择投影路径。 */
static EZrLspImportedModuleSourceKind receiver_project_member_source_kind(
    SZrSemanticAnalyzer *analyzer,
    SZrLspProjectFileRecord *sourceRecord,
    SZrAstNode *declarationNode,
    SZrFileRange declarationRange) {
    if (sourceRecord != ZR_NULL) {
        return sourceRecord->isFfiWrapperSource
                   ? ZR_LSP_IMPORTED_MODULE_SOURCE_FFI_SOURCE_WRAPPER
                   : ZR_LSP_IMPORTED_MODULE_SOURCE_PROJECT_SOURCE;
    }

    return receiver_project_declaration_is_ffi_wrapper(analyzer, declarationNode, declarationRange)
               ? ZR_LSP_IMPORTED_MODULE_SOURCE_FFI_SOURCE_WRAPPER
               : ZR_LSP_IMPORTED_MODULE_SOURCE_PROJECT_SOURCE;
}

/* 接收者语义查询统一将当前文档的字节偏移转换为解析器坐标。 */
static SZrFilePosition lsp_interface_support_file_position_from_offset(const TZrChar *content,
                                                                       TZrSize contentLength,
                                                                       TZrSize offset) {
    if (content == ZR_NULL) {
        return ZrParser_FilePosition_Create(offset, 1, 1);
    }

    return ZrLanguageServer_LspPositionCodec_ByteOffsetToFilePosition(content, contentLength, offset);
}

/* 项目索引、快照与符号查询共用的值相等判定；两个空指针视为同一缺失值。 */
TZrBool ZrLanguageServer_Lsp_StringsEqual(SZrString *left, SZrString *right) {
    TZrNativeString leftText;
    TZrNativeString rightText;
    TZrSize leftLength;
    TZrSize rightLength;

    get_string_view(left, &leftText, &leftLength);
    get_string_view(right, &rightText, &rightLength);

    if (leftText == ZR_NULL || rightText == ZR_NULL) {
        return left == right;
    }

    return leftLength == rightLength && memcmp(leftText, rightText, leftLength) == 0;
}

/* 编辑器 URI 别名比较交给 URI 层，供文档缓存和跨文件导航保持同一物理文件身份。 */
TZrBool ZrLanguageServer_Lsp_UrisResolveToSameNativePath(SZrString *left, SZrString *right) {
    return ZrLanguageServer_LspUri_Equivalent(left, right);
}

/* 打开文档和增量解析器在哈希键不一致时仍需找到物理路径等价的现存条目；返回借用键值对。 */
SZrHashKeyValuePair *ZrLanguageServer_Lsp_FindEquivalentUriKeyPair(SZrState *state,
                                                                   SZrHashSet *set,
                                                                   SZrString *uri) {
    TZrSize bucketIndex;

    ZR_UNUSED_PARAMETER(state);

    if (set == ZR_NULL || uri == ZR_NULL || !set->isValid || set->buckets == ZR_NULL) {
        return ZR_NULL;
    }

    for (bucketIndex = 0; bucketIndex < set->capacity; bucketIndex++) {
        SZrHashKeyValuePair *pair = set->buckets[bucketIndex];
        while (pair != ZR_NULL) {
            SZrRawObject *rawObject = ZrCore_Value_GetRawObject(&pair->key);
            SZrString *storedUri = rawObject != ZR_NULL ? (SZrString *)rawObject : ZR_NULL;

            if (storedUri != ZR_NULL && ZrLanguageServer_Lsp_UrisResolveToSameNativePath(storedUri, uri)) {
                return pair;
            }

            pair = pair->next;
        }
    }

    return ZR_NULL;
}

/* workspace/symbol 的宽松 ASCII 字节筛选；不提供 Unicode 大小写折叠语义。 */
TZrBool ZrLanguageServer_Lsp_StringContainsCaseInsensitive(SZrString *haystack, SZrString *needle) {
    TZrNativeString haystackText;
    TZrNativeString needleText;
    TZrSize haystackLength;
    TZrSize needleLength;
    TZrSize startIndex;

    get_string_view(haystack, &haystackText, &haystackLength);
    get_string_view(needle, &needleText, &needleLength);

    if (needleText == ZR_NULL || needleLength == 0) {
        return ZR_TRUE;
    }

    if (haystackText == ZR_NULL || haystackLength < needleLength) {
        return ZR_FALSE;
    }

    for (startIndex = 0; startIndex + needleLength <= haystackLength; startIndex++) {
        TZrSize offset;
        TZrBool matched = ZR_TRUE;
        for (offset = 0; offset < needleLength; offset++) {
            TZrChar haystackChar = (TZrChar)tolower((unsigned char)haystackText[startIndex + offset]);
            TZrChar needleChar = (TZrChar)tolower((unsigned char)needleText[offset]);
            if (haystackChar != needleChar) {
                matched = ZR_FALSE;
                break;
            }
        }
        if (matched) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

/* 某些符号名称位置退化为零宽结束点时，尽量恢复可点击的标识符区间。 */
static SZrFileRange lsp_symbol_normalize_name_range(SZrSymbol *symbol, SZrFileRange range) {
    TZrNativeString nameText;
    TZrSize nameLength;

    if (symbol == ZR_NULL || symbol->name == ZR_NULL ||
        range.end.offset > range.start.offset ||
        range.end.line > range.start.line ||
        range.end.column > range.start.column) {
        return range;
    }

    get_string_view(symbol->name, &nameText, &nameLength);
    if (nameText == ZR_NULL || nameLength == 0) {
        return range;
    }

    range = ZrParser_FileRange_WithoutEvidence(range);
    if (range.start.offset >= nameLength) {
        range.start.offset -= nameLength;
    }
    if (range.start.line == range.end.line && range.start.column > (TZrInt32)nameLength) {
        range.start.column -= (TZrInt32)nameLength;
    }
    return range;
}

/* 定义、引用及元数据投影共用的符号选择区间；优先 AST 名称位置，再退回语义选择范围。 */
SZrFileRange ZrLanguageServer_Lsp_GetSymbolLookupRange(SZrSymbol *symbol) {
    if (symbol == ZR_NULL) {
        return ZrParser_FileRange_Create(ZrParser_FilePosition_Create(0, 0, 0),
                                         ZrParser_FilePosition_Create(0, 0, 0),
                                         ZR_NULL);
    }

    if (symbol->astNode != ZR_NULL) {
        switch (symbol->astNode->type) {
            case ZR_AST_FUNCTION_DECLARATION:
                return lsp_symbol_normalize_name_range(symbol,
                                                       symbol->astNode->data.functionDeclaration.nameLocation);
            case ZR_AST_VARIABLE_DECLARATION:
                if (symbol->astNode->data.variableDeclaration.pattern != ZR_NULL &&
                    symbol->astNode->data.variableDeclaration.pattern->type == ZR_AST_IDENTIFIER_LITERAL) {
                    return lsp_symbol_normalize_name_range(symbol,
                                                           symbol->astNode->data.variableDeclaration.pattern->location);
                }
                break;
            default:
                break;
        }
    }

    if (symbol->selectionRange.end.offset > symbol->selectionRange.start.offset ||
        symbol->selectionRange.end.line > symbol->selectionRange.start.line ||
        symbol->selectionRange.end.column > symbol->selectionRange.start.column) {
        return symbol->selectionRange;
    }

    return symbol->location;
}

/* 悬停与补全详情使用同一面向编辑器的符号类别名称。 */
static const TZrChar *symbol_type_to_display_name(EZrSymbolType type) {
    switch (type) {
        case ZR_SYMBOL_MODULE: return "module";
        case ZR_SYMBOL_CLASS: return "class";
        case ZR_SYMBOL_METHOD: return "method";
        case ZR_SYMBOL_PROPERTY: return "property";
        case ZR_SYMBOL_FIELD: return "field";
        case ZR_SYMBOL_ENUM: return "enum";
        case ZR_SYMBOL_INTERFACE: return "interface";
        case ZR_SYMBOL_FUNCTION: return "function";
        case ZR_SYMBOL_VARIABLE: return "variable";
        case ZR_SYMBOL_PARAMETER: return "parameter";
        case ZR_SYMBOL_ENUM_MEMBER: return "enum member";
        case ZR_SYMBOL_STRUCT: return "struct";
        default: return "symbol";
    }
}

/* 注释提取优先信任解析器偏移，缺失时用行列从当前文档重建。 */
static TZrSize resolve_file_offset(const TZrChar *content,
                                   TZrSize contentLength,
                                   SZrFilePosition position) {
    if (position.offset > 0 && position.offset <= contentLength) {
        return position.offset;
    }

    return ZrLanguageServer_Lsp_CalculateOffsetFromLineColumn(content,
                                             contentLength,
                                             (position.line > 0 ? position.line - 1 : 0),
                                             (position.column > 0 ? position.column - 1 : 0));
}

/* 向前扫描相邻声明注释时定位当前行边界；调用方保证 offset 位于 content 内。 */
static TZrSize find_line_start_offset(const TZrChar *content, TZrSize offset) {
    while (offset > 0 && content[offset - 1] != '\n' && content[offset - 1] != '\r') {
        offset--;
    }

    return offset;
}

/* 悬停注释显示仅剔除行首空白，保留注释正文的原始内容。 */
static TZrSize trim_line_start_offset(const TZrChar *content, TZrSize start, TZrSize end) {
    while (start < end && isspace((unsigned char)content[start])) {
        start++;
    }

    return start;
}

/* 与行首裁剪配合，限制注释正文范围而不修改文档缓冲区。 */
static TZrSize trim_line_end_offset(const TZrChar *content, TZrSize start, TZrSize end) {
    while (end > start && isspace((unsigned char)content[end - 1])) {
        end--;
    }

    return end;
}

/* 处理 LF/CRLF 后退边界，确保只检查紧贴声明的上一行注释。 */
static TZrSize skip_line_breaks_backward(const TZrChar *content, TZrSize offset) {
    while (offset > 0 && (content[offset - 1] == '\n' || content[offset - 1] == '\r')) {
        offset--;
    }

    return offset;
}

/* 有界识别块注释界符，避免在未终止的文档切片上使用 C 字符串搜索。 */
static TZrBool line_contains_literal(const TZrChar *content,
                                     TZrSize start,
                                     TZrSize end,
                                     const TZrChar *literal) {
    TZrSize literalLength = literal != ZR_NULL ? strlen(literal) : 0;

    if (content == ZR_NULL || literal == ZR_NULL || literalLength == 0 || end < start ||
        literalLength > end - start) {
        return ZR_FALSE;
    }

    for (TZrSize index = start; index + literalLength <= end; index++) {
        if (memcmp(content + index, literal, literalLength) == 0) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

/* 各种悬停文本都走同一有界拼接契约；超出固定缓冲容量的尾部会被截断。 */
static void append_buffer_slice(TZrChar *buffer,
                                TZrSize bufferSize,
                                TZrSize *used,
                                const TZrChar *text,
                                TZrSize length) {
    TZrSize available;
    TZrSize writeLength;

    if (buffer == ZR_NULL || used == ZR_NULL || bufferSize == 0 || text == ZR_NULL || length == 0) {
        return;
    }

    if (*used >= bufferSize - 1) {
        buffer[bufferSize - 1] = '\0';
        return;
    }

    available = bufferSize - 1 - *used;
    writeLength = length < available ? length : available;
    memcpy(buffer + *used, text, writeLength);
    *used += writeLength;
    buffer[*used] = '\0';
}

/* 仅供已终止的静态文本及类型文本使用，最终容量仍由 append_buffer_slice 控制。 */
static void append_buffer_text(TZrChar *buffer,
                               TZrSize bufferSize,
                               TZrSize *used,
                               const TZrChar *text) {
    if (text == ZR_NULL) {
        return;
    }

    append_buffer_slice(buffer, bufferSize, used, text, strlen(text));
}

/* 把符号表承载的 FFI 来源说明纳入悬停正文，避免项目来源在展示层丢失。 */
static void append_symbol_ffi_hover_metadata(SZrSymbol *symbol,
                                             TZrChar *buffer,
                                             TZrSize bufferSize,
                                             TZrSize *used) {
    TZrNativeString metadataText;
    TZrSize metadataLength;

    if (symbol == ZR_NULL || symbol->ffiHoverMetadata == ZR_NULL || buffer == ZR_NULL || used == ZR_NULL ||
        bufferSize == 0) {
        return;
    }

    get_string_view(symbol->ffiHoverMetadata, &metadataText, &metadataLength);
    if (metadataText == ZR_NULL || metadataLength == 0) {
        return;
    }
    append_buffer_slice(buffer, bufferSize, used, metadataText, metadataLength);
}

/* 元数据提供者的补充入口；若基础 Markdown 已含相同 FFI 说明，则保留原对象。 */
SZrString *ZrLanguageServer_Lsp_AppendSymbolFfiMetadataMarkdown(SZrState *state,
                                                                SZrString *base,
                                                                SZrSymbol *symbol) {
    TZrNativeString baseText;
    TZrSize baseLength;
    TZrChar metadataBuffer[ZR_LSP_COMMENT_BUFFER_LENGTH];
    TZrChar combinedBuffer[ZR_LSP_DOCUMENTATION_BUFFER_LENGTH];
    TZrSize metadataUsed = 0;
    TZrSize combinedUsed = 0;

    if (state == ZR_NULL || base == ZR_NULL || symbol == ZR_NULL) {
        return base;
    }

    metadataBuffer[0] = '\0';
    append_symbol_ffi_hover_metadata(symbol, metadataBuffer, sizeof(metadataBuffer), &metadataUsed);
    if (metadataUsed == 0) {
        return base;
    }

    get_string_view(base, &baseText, &baseLength);
    if (baseText == ZR_NULL || baseLength == 0 || strstr(baseText, metadataBuffer) != ZR_NULL) {
        return base;
    }

    combinedBuffer[0] = '\0';
    append_buffer_slice(combinedBuffer, sizeof(combinedBuffer), &combinedUsed, baseText, baseLength);
    append_buffer_slice(combinedBuffer, sizeof(combinedBuffer), &combinedUsed, metadataBuffer, metadataUsed);
    return ZrCore_String_Create(state, combinedBuffer, strlen(combinedBuffer));
}

/* 悬停文档消费连续 // 行时去掉标记，并用换行保持原有段落顺序。 */
static void append_cleaned_line_comment(const TZrChar *content,
                                        TZrSize lineStart,
                                        TZrSize lineEnd,
                                        TZrChar *buffer,
                                        TZrSize bufferSize,
                                        TZrSize *used) {
    TZrSize start = trim_line_start_offset(content, lineStart, lineEnd);
    TZrSize end = trim_line_end_offset(content, start, lineEnd);

    if (end <= start + 2 || content[start] != '/' || content[start + 1] != '/') {
        return;
    }

    start += 2;
    if (start < end && content[start] == ' ') {
        start++;
    }

    if (*used > 0) {
        append_buffer_text(buffer, bufferSize, used, "\n");
    }
    append_buffer_slice(buffer, bufferSize, used, content + start, end - start);
}

/* 悬停文档消费块注释时去掉边界与星号，保留声明前原有说明。 */
static void append_cleaned_block_comment_line(const TZrChar *content,
                                              TZrSize lineStart,
                                              TZrSize lineEnd,
                                              TZrBool isFirstLine,
                                              TZrBool isLastLine,
                                              TZrChar *buffer,
                                              TZrSize bufferSize,
                                              TZrSize *used) {
    TZrSize start = trim_line_start_offset(content, lineStart, lineEnd);
    TZrSize end = trim_line_end_offset(content, start, lineEnd);

    if (end <= start) {
        return;
    }

    if (isFirstLine) {
        for (TZrSize index = start; index + 1 < end; index++) {
            if (content[index] == '/' && content[index + 1] == '*') {
                start = index + 2;
                while (start < end && isspace((unsigned char)content[start])) {
                    start++;
                }
                if (start < end && content[start] == '*') {
                    start++;
                    if (start < end && content[start] == ' ') {
                        start++;
                    }
                }
                break;
            }
        }
    } else if (start < end && content[start] == '*') {
        start++;
        if (start < end && content[start] == ' ') {
            start++;
        }
    }

    if (isLastLine) {
        for (TZrSize index = start; index + 1 < end; index++) {
            if (content[index] == '*' && content[index + 1] == '/') {
                end = index;
                break;
            }
        }
        end = trim_line_end_offset(content, start, end);
    }

    if (end <= start) {
        return;
    }

    if (*used > 0) {
        append_buffer_text(buffer, bufferSize, used, "\n");
    }
    append_buffer_slice(buffer, bufferSize, used, content + start, end - start);
}

/* 只读取紧贴符号声明的有限行数，防止悬停吸入与声明无关的文件头或前一段代码。 */
static TZrBool extract_leading_comment_text(const TZrChar *content,
                                            TZrSize contentLength,
                                            SZrFileRange range,
                                            TZrChar *buffer,
                                            TZrSize bufferSize) {
    TZrSize declarationStart;
    TZrSize declarationLineStart;
    TZrSize previousLineEnd;
    TZrSize lineStart;
    TZrSize trimmedStart;
    TZrSize trimmedEnd;
    TZrSize used = 0;

    if (buffer == ZR_NULL || bufferSize == 0) {
        return ZR_FALSE;
    }

    buffer[0] = '\0';
    if (content == ZR_NULL || contentLength == 0) {
        return ZR_FALSE;
    }

    declarationStart = resolve_file_offset(content, contentLength, range.start);
    if (declarationStart > contentLength) {
        declarationStart = contentLength;
    }
    declarationLineStart = find_line_start_offset(content, declarationStart);
    previousLineEnd = skip_line_breaks_backward(content, declarationLineStart);
    if (previousLineEnd == 0) {
        return ZR_FALSE;
    }

    lineStart = find_line_start_offset(content, previousLineEnd);
    trimmedStart = trim_line_start_offset(content, lineStart, previousLineEnd);
    trimmedEnd = trim_line_end_offset(content, trimmedStart, previousLineEnd);
    if (trimmedStart >= trimmedEnd) {
        return ZR_FALSE;
    }

    if (trimmedEnd - trimmedStart >= 2 &&
        content[trimmedStart] == '/' && content[trimmedStart + 1] == '/') {
        TZrSize lineStarts[ZR_LSP_COMMENT_SCAN_LINE_LIMIT];
        TZrSize lineEnds[ZR_LSP_COMMENT_SCAN_LINE_LIMIT];
        TZrSize count = 0;
        TZrSize cursor = declarationLineStart;

        while (cursor > 0 && count < ZR_LSP_COMMENT_SCAN_LINE_LIMIT) {
            TZrSize rawLineEnd = skip_line_breaks_backward(content, cursor);
            TZrSize rawLineStart = find_line_start_offset(content, rawLineEnd);
            TZrSize rawTrimmedStart = trim_line_start_offset(content, rawLineStart, rawLineEnd);
            TZrSize rawTrimmedEnd = trim_line_end_offset(content, rawTrimmedStart, rawLineEnd);

            if (rawTrimmedStart >= rawTrimmedEnd ||
                rawTrimmedEnd - rawTrimmedStart < 2 ||
                content[rawTrimmedStart] != '/' || content[rawTrimmedStart + 1] != '/') {
                break;
            }

            lineStarts[count] = rawLineStart;
            lineEnds[count] = rawLineEnd;
            count++;
            cursor = rawLineStart;
        }

        for (TZrSize index = count; index > 0; index--) {
            append_cleaned_line_comment(content,
                                        lineStarts[index - 1],
                                        lineEnds[index - 1],
                                        buffer,
                                        bufferSize,
                                        &used);
        }

        return used > 0;
    }

    if (line_contains_literal(content, trimmedStart, trimmedEnd, "*/")) {
        TZrSize lineStarts[ZR_LSP_COMMENT_SCAN_LINE_LIMIT];
        TZrSize lineEnds[ZR_LSP_COMMENT_SCAN_LINE_LIMIT];
        TZrSize count = 0;
        TZrBool foundStart = ZR_FALSE;
        TZrSize cursor = declarationLineStart;

        while (cursor > 0 && count < ZR_LSP_COMMENT_SCAN_LINE_LIMIT) {
            TZrSize rawLineEnd = skip_line_breaks_backward(content, cursor);
            TZrSize rawLineStart = find_line_start_offset(content, rawLineEnd);

            lineStarts[count] = rawLineStart;
            lineEnds[count] = rawLineEnd;
            count++;

            if (line_contains_literal(content, rawLineStart, rawLineEnd, "/*")) {
                foundStart = ZR_TRUE;
                break;
            }

            cursor = rawLineStart;
        }

        if (!foundStart) {
            return ZR_FALSE;
        }

        for (TZrSize index = count; index > 0; index--) {
            append_cleaned_block_comment_line(content,
                                              lineStarts[index - 1],
                                              lineEnds[index - 1],
                                              index == count,
                                              index == 1,
                                              buffer,
                                              bufferSize,
                                              &used);
        }

        return used > 0;
    }

    return ZR_FALSE;
}

/* 供本地和规范化悬停复用声明前注释；返回新建的 GC 字符串或空值。 */
SZrString *ZrLanguageServer_Lsp_ExtractLeadingCommentMarkdown(SZrState *state,
                                                              SZrSymbol *symbol,
                                                              const TZrChar *content,
                                                              TZrSize contentLength) {
    TZrChar commentBuffer[ZR_LSP_COMMENT_BUFFER_LENGTH];

    if (state == ZR_NULL || symbol == ZR_NULL) {
        return ZR_NULL;
    }

    if (!extract_leading_comment_text(content,
                                      contentLength,
                                      symbol->location,
                                      commentBuffer,
                                      sizeof(commentBuffer))) {
        return ZR_NULL;
    }

    return ZrCore_String_Create(state, commentBuffer, strlen(commentBuffer));
}

/* 补全和悬停共用的声明展示：汇合属性签名、推断类型、FFI 来源及邻接注释。 */
SZrString *ZrLanguageServer_Lsp_BuildSymbolMarkdownDocumentation(SZrState *state,
                                                                 SZrSemanticAnalyzer *analyzer,
                                                                 SZrSymbol *symbol,
                                                                 const TZrChar *content,
                                                                 TZrSize contentLength) {
    TZrNativeString nameText;
    TZrSize nameLength;
    const TZrChar *kindText;
    TZrChar commentBuffer[ZR_LSP_COMMENT_BUFFER_LENGTH];
    TZrChar markdownBuffer[ZR_LSP_DOCUMENTATION_BUFFER_LENGTH];
    TZrChar typeBuffer[ZR_LSP_TYPE_BUFFER_LENGTH];
    TZrSize used = 0;
    SZrString *propertySignature = ZR_NULL;

    if (state == ZR_NULL || symbol == ZR_NULL || symbol->name == ZR_NULL) {
        return ZR_NULL;
    }

    kindText = symbol_type_to_display_name(symbol->type);
    get_string_view(symbol->name, &nameText, &nameLength);
    if (nameText == ZR_NULL || nameLength == 0) {
        return ZR_NULL;
    }

    markdownBuffer[0] = '\0';
    propertySignature = ZrLanguageServer_LspPropertyContract_FormatSignature(
            state,
            analyzer,
            symbol);
    if (propertySignature != ZR_NULL) {
        append_buffer_text(markdownBuffer,
                           sizeof(markdownBuffer),
                           &used,
                           semantic_string_native(propertySignature));
    } else {
        append_buffer_text(markdownBuffer, sizeof(markdownBuffer), &used, "**");
        append_buffer_text(markdownBuffer, sizeof(markdownBuffer), &used, kindText);
        append_buffer_text(markdownBuffer, sizeof(markdownBuffer), &used, "** `");
        append_buffer_slice(markdownBuffer, sizeof(markdownBuffer), &used, nameText, nameLength);
        append_buffer_text(markdownBuffer, sizeof(markdownBuffer), &used, "`");
    }

    if (propertySignature == ZR_NULL &&
        symbol->type != ZR_SYMBOL_FUNCTION && symbol->type != ZR_SYMBOL_METHOD &&
        ZrLanguageServer_Lsp_FormatSymbolCanonicalDeclarationType(
                analyzer, symbol, typeBuffer, sizeof(typeBuffer))) {
        append_buffer_text(markdownBuffer, sizeof(markdownBuffer), &used, "\n\nType: ");
        append_buffer_text(markdownBuffer, sizeof(markdownBuffer), &used, typeBuffer);
    }

    append_symbol_ffi_hover_metadata(symbol, markdownBuffer, sizeof(markdownBuffer), &used);

    if (extract_leading_comment_text(content,
                                     contentLength,
                                     symbol->location,
                                     commentBuffer,
                                     sizeof(commentBuffer))) {
        append_buffer_text(markdownBuffer, sizeof(markdownBuffer), &used, "\n\n");
        append_buffer_text(markdownBuffer, sizeof(markdownBuffer), &used, commentBuffer);
    }

    return ZrCore_String_Create(state, markdownBuffer, strlen(markdownBuffer));
}

/* 补全详情在同名接收者上附加精确推断类型，重复请求时避免重复写入该事实。 */
static SZrString *append_resolved_type_to_detail(SZrState *state,
                                                 SZrString *detail,
                                                 SZrString *resolvedTypeText) {
    TZrNativeString detailText;
    TZrNativeString resolvedText;
    TZrSize detailLength;
    TZrSize resolvedLength;
    const TZrChar *prefix = "Resolved Type: ";
    TZrSize prefixLength = strlen(prefix);
    TZrChar buffer[ZR_LSP_LONG_TEXT_BUFFER_LENGTH];
    TZrSize used = 0;

    if (state == ZR_NULL || resolvedTypeText == ZR_NULL) {
        return detail;
    }

    get_string_view(detail, &detailText, &detailLength);
    get_string_view(resolvedTypeText, &resolvedText, &resolvedLength);
    if (resolvedText == ZR_NULL || resolvedLength == 0) {
        return detail;
    }

    if (detailText != ZR_NULL) {
        static const TZrChar unresolvedMarker[] = "cannot infer exact type";
        TZrSize unresolvedLength = sizeof(unresolvedMarker) - 1U;

        /* 签名已经标明类型未确定时，规范格式会把猜测名写回来，补全不能再附加。 */
        if (detailLength >= unresolvedLength) {
            for (TZrSize index = 0; index + unresolvedLength <= detailLength; index++) {
                if (memcmp(detailText + index, unresolvedMarker, unresolvedLength) == 0) {
                    return detail;
                }
            }
        }
        for (TZrSize index = 0; index + prefixLength + resolvedLength <= detailLength; index++) {
            if (memcmp(detailText + index, prefix, prefixLength) == 0 &&
                memcmp(detailText + index + prefixLength, resolvedText, resolvedLength) == 0) {
                return detail;
            }
        }
    }

    buffer[0] = '\0';
    if (detailText != ZR_NULL && detailLength > 0) {
        append_buffer_slice(buffer, sizeof(buffer), &used, detailText, detailLength);
        append_buffer_text(buffer, sizeof(buffer), &used, "\n");
    }
    append_buffer_text(buffer, sizeof(buffer), &used, prefix);
    append_buffer_slice(buffer, sizeof(buffer), &used, resolvedText, resolvedLength);
    return ZrCore_String_Create(state, buffer, strlen(buffer));
}

/* 语义补全结果统一补入符号详情、文档和语义事实；已有文档由上游决定，不能覆盖。 */
void ZrLanguageServer_Lsp_EnrichCompletionItemMetadata(SZrState *state,
                                            SZrSemanticAnalyzer *analyzer,
                                            SZrCompletionItem *item,
                                            SZrString *hoveredSymbolName,
                                            SZrString *resolvedTypeText,
                                            const TZrChar *content,
                                            TZrSize contentLength) {
    SZrSymbol *symbol;

    if (state == ZR_NULL || analyzer == ZR_NULL || analyzer->symbolTable == ZR_NULL || item == ZR_NULL ||
        item->label == ZR_NULL) {
        return;
    }

    symbol = find_symbol_for_completion_metadata(analyzer->symbolTable, item->label);
    if (symbol != ZR_NULL && item->detail == ZR_NULL) {
        const TZrChar *kindText = symbol_type_to_display_name(symbol->type);
        item->detail = ZrCore_String_Create(state, (TZrNativeString)kindText, strlen(kindText));
    }

    if (symbol != ZR_NULL && item->documentation == ZR_NULL) {
        item->documentation = ZrLanguageServer_Lsp_BuildSymbolMarkdownDocumentation(
                state, analyzer, symbol, content, contentLength);
    }

    ZrLanguageServer_Lsp_EnrichCompletionItemSemanticFacts(state, analyzer, symbol, item);

    if (hoveredSymbolName != ZR_NULL &&
        resolvedTypeText != ZR_NULL &&
        ZrLanguageServer_Lsp_StringsEqual(item->label, hoveredSymbolName)) {
        item->detail = append_resolved_type_to_detail(state, item->detail, resolvedTypeText);
    }
}

/* 仅屏蔽 parser 已明确标识的旧模块语法提示，避免兼容文本干扰编辑器诊断。 */
static TZrBool should_suppress_parser_diagnostic(SZrDiagnostic *diag) {
    TZrNativeString codeText;
    TZrSize codeLength;
    TZrNativeString messageText;
    TZrSize messageLength;
    static const TZrChar parserSyntaxCode[] = "parser_syntax_error";
    static const TZrChar legacyModuleMessage[] = "Legacy module syntax is not supported; use `module dotted.name;`";

    if (diag == ZR_NULL || diag->code == ZR_NULL || diag->message == ZR_NULL) {
        return ZR_FALSE;
    }

    get_string_view(diag->code, &codeText, &codeLength);
    if (codeText == ZR_NULL || codeLength != strlen(parserSyntaxCode) ||
        memcmp(codeText, parserSyntaxCode, codeLength) != 0) {
        return ZR_FALSE;
    }

    get_string_view(diag->message, &messageText, &messageLength);
    if (messageText == ZR_NULL) {
        return ZR_FALSE;
    }

    if (messageLength == strlen(legacyModuleMessage) &&
        memcmp(messageText, legacyModuleMessage, messageLength) == 0) {
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

/* 将原因和建议并入 LSP 消息；原始诊断仍归解析器/分析器所有，返回 GC 字符串。 */
static SZrString *lsp_diagnostic_message_with_context(SZrState *state, SZrDiagnostic *diag) {
    TZrNativeString messageText;
    TZrNativeString causeText = ZR_NULL;
    TZrNativeString suggestionText = ZR_NULL;
    TZrSize messageLength;
    TZrSize causeLength = 0;
    TZrSize suggestionLength = 0;
    TZrSize totalLength;
    TZrSize offset = 0;
    TZrChar *buffer;
    SZrString *result;
    static const TZrChar causePrefix[] = "\nCause: ";
    static const TZrChar suggestionPrefix[] = "\nSuggestion: ";

    if (state == ZR_NULL || diag == ZR_NULL || diag->message == ZR_NULL ||
        (diag->cause == ZR_NULL && diag->suggestion == ZR_NULL)) {
        return diag != ZR_NULL ? diag->message : ZR_NULL;
    }

    get_string_view(diag->message, &messageText, &messageLength);
    if (messageText == ZR_NULL) {
        return diag->message;
    }
    if (diag->cause != ZR_NULL) {
        get_string_view(diag->cause, &causeText, &causeLength);
    }
    if (diag->suggestion != ZR_NULL) {
        get_string_view(diag->suggestion, &suggestionText, &suggestionLength);
    }
    if (causeText == ZR_NULL && suggestionText == ZR_NULL) {
        return diag->message;
    }

    totalLength = messageLength;
    if (causeText != ZR_NULL) {
        totalLength += strlen(causePrefix) + causeLength;
    }
    if (suggestionText != ZR_NULL) {
        totalLength += strlen(suggestionPrefix) + suggestionLength;
    }

    buffer = (TZrChar *)ZrCore_Memory_RawMalloc(state->global, totalLength + 1);
    if (buffer == ZR_NULL) {
        return diag->message;
    }

    memcpy(buffer + offset, messageText, messageLength);
    offset += messageLength;
    if (causeText != ZR_NULL) {
        TZrSize prefixLength = strlen(causePrefix);
        memcpy(buffer + offset, causePrefix, prefixLength);
        offset += prefixLength;
        memcpy(buffer + offset, causeText, causeLength);
        offset += causeLength;
    }
    if (suggestionText != ZR_NULL) {
        TZrSize prefixLength = strlen(suggestionPrefix);
        memcpy(buffer + offset, suggestionPrefix, prefixLength);
        offset += prefixLength;
        memcpy(buffer + offset, suggestionText, suggestionLength);
        offset += suggestionLength;
    }
    buffer[offset] = '\0';

    result = ZrCore_String_Create(state, buffer, offset);
    ZrCore_Memory_RawFree(state->global, buffer, totalLength + 1);
    return result != ZR_NULL ? result : diag->message;
}

/* 各导航/诊断提供者的 UTF-16 投影入口；读取目标 URI 的内容快照，失败时返回零范围。 */
SZrLspRange ZrLanguageServer_Lsp_RangeFromFileRangeForDocument(SZrLspContext *context,
                                                               SZrString *uri,
                                                               SZrFileRange range) {
    SZrString *rangeUri;
    SZrFileVersion *fileVersion;
    SZrFileVersionContentSnapshot snapshot;
    SZrLspRange lspRange;
    SZrLspPosition emptyPosition;

    rangeUri = range.source != ZR_NULL ? range.source : uri;
    if (context != ZR_NULL && rangeUri != ZR_NULL) {
        fileVersion = ZrLanguageServer_Lsp_GetDocumentFileVersion(context, rangeUri);
        if (ZrLanguageServer_FileVersionContentSnapshot_Acquire(context->state, fileVersion, &snapshot)) {
            lspRange = ZrLanguageServer_LspRange_FromFileRangeWithContent(range,
                                                                          snapshot.content,
                                                                          snapshot.contentLength);
            ZrLanguageServer_FileVersionContentSnapshot_Free(context->state, &snapshot);
            return lspRange;
        }
        {
            SZrString *virtualText = ZR_NULL;
            if (ZrLanguageServer_Lsp_GetNativeDeclarationDocument(
                        context->state, context, rangeUri, &virtualText) && virtualText != ZR_NULL) {
                const TZrChar *content = ZrCore_String_GetNativeString(virtualText);
                return ZrLanguageServer_LspRange_FromFileRangeWithContent(
                        range, content, strlen(content));
            }
        }
    }

    emptyPosition.line = 0;
    emptyPosition.character = 0;
    lspRange.start = emptyPosition;
    lspRange.end = emptyPosition;
    return lspRange;
}

/* inlay hint 等单点位置沿用目标文档快照，保证协议列号与编辑器 UTF-16 模型一致。 */
TZrBool ZrLanguageServer_Lsp_TryPositionForDocument(SZrLspContext *context, SZrString *uri,
                                                     SZrFilePosition position, SZrLspPosition *out) {
    if (!context || !uri || !out) return ZR_FALSE;
    SZrFileVersionContentSnapshot snapshot;
    SZrFileVersion *version = ZrLanguageServer_Lsp_GetDocumentFileVersion(context, uri);
    if (!ZrLanguageServer_FileVersionContentSnapshot_Acquire(context->state, version, &snapshot)) return ZR_FALSE;
    *out = ZrLanguageServer_LspPosition_FromFilePositionWithContent(position, snapshot.content, snapshot.contentLength);
    ZrLanguageServer_FileVersionContentSnapshot_Free(context->state, &snapshot);
    return ZR_TRUE;
}

SZrLspPosition ZrLanguageServer_Lsp_PositionFromFilePositionForDocument(SZrLspContext *context,
                                                                        SZrString *uri, SZrFilePosition position) {
    SZrLspPosition out = {0};
    (void)ZrLanguageServer_Lsp_TryPositionForDocument(context, uri, position, &out);
    return out;
}

/* 诊断发布共同入口：先投影范围，再关联原因、补充位置和修复建议；结果项由调用方释放。 */
static void lsp_append_diagnostic_internal(SZrState *state,
                                           SZrLspContext *context,
                                           SZrString *uri,
                                           SZrArray *result,
                                           SZrDiagnostic *diag) {
    SZrLspDiagnostic *lspDiag;

    if (state == ZR_NULL || result == ZR_NULL || diag == ZR_NULL || should_suppress_parser_diagnostic(diag)) {
        return;
    }

    lspDiag = (SZrLspDiagnostic *)ZrCore_Memory_RawMalloc(state->global, sizeof(SZrLspDiagnostic));
    if (lspDiag == ZR_NULL) {
        return;
    }

    lspDiag->range = ZrLanguageServer_Lsp_RangeFromFileRangeForDocument(context, uri, diag->location);
    lspDiag->severity = (TZrInt32)diag->severity + 1;
    lspDiag->code = diag->code;
    lspDiag->message = lsp_diagnostic_message_with_context(state, diag);
    lspDiag->codeDescriptionHref = diag->codeDescriptionHref;
    lspDiag->noFixReason = diag->noFixReason;
    ZrCore_Array_Init(state,
                      &lspDiag->relatedInformation,
                      sizeof(SZrLspDiagnosticRelatedInformation),
                      diag->relatedInformation.length > 0 ? (TZrSize)diag->relatedInformation.length : 0);
    for (TZrSize index = 0; index < diag->relatedInformation.length; index++) {
        SZrDiagnosticRelatedInformation *related =
            (SZrDiagnosticRelatedInformation *)ZrCore_Array_Get(&diag->relatedInformation, index);
        SZrLspDiagnosticRelatedInformation lspRelated;

        if (related == ZR_NULL) {
            continue;
        }

        memset(&lspRelated, 0, sizeof(lspRelated));
        lspRelated.location.uri = related->location.source != ZR_NULL ? related->location.source : uri;
        lspRelated.location.range = ZrLanguageServer_Lsp_RangeFromFileRangeForDocument(context,
                                                                                       uri,
                                                                                       related->location);
        lspRelated.message = related->message;
        ZrCore_Array_Push(state, &lspDiag->relatedInformation, &lspRelated);
    }
    ZrLanguageServer_Lsp_CopyDiagnosticFixes(state, context, uri, diag, lspDiag);
    ZrCore_Array_Push(state, result, &lspDiag);
}

/* 无文档上下文的诊断投影接口；仓内未发现调用，保留给直接使用 LSP C API 的消费者。 */
void ZrLanguageServer_Lsp_AppendDiagnostic(SZrState *state, SZrArray *result, SZrDiagnostic *diag) {
    lsp_append_diagnostic_internal(state, ZR_NULL, ZR_NULL, result, diag);
}

/* GetDiagnostics 将解析器、语义和导入诊断汇入此入口，以当前文档内容投影 UTF-16 范围。 */
void ZrLanguageServer_Lsp_AppendDiagnosticForDocument(SZrState *state,
                                                      SZrLspContext *context,
                                                      SZrString *uri,
                                                      SZrArray *result,
                                                      SZrDiagnostic *diag) {
    lsp_append_diagnostic_internal(state, context, uri, result, diag);
}

/* 文档符号及工作区符号共享的类别投影；未知内部类型退回变量类别。 */
static TZrInt32 symbol_type_to_lsp_kind(EZrSymbolType type) {
    switch (type) {
        case ZR_SYMBOL_MODULE: return ZR_LSP_SYMBOL_KIND_MODULE;
        case ZR_SYMBOL_CLASS: return ZR_LSP_SYMBOL_KIND_CLASS;
        case ZR_SYMBOL_METHOD: return ZR_LSP_SYMBOL_KIND_METHOD;
        case ZR_SYMBOL_PROPERTY: return ZR_LSP_SYMBOL_KIND_PROPERTY;
        case ZR_SYMBOL_FIELD: return ZR_LSP_SYMBOL_KIND_FIELD;
        case ZR_SYMBOL_ENUM: return ZR_LSP_SYMBOL_KIND_ENUM;
        case ZR_SYMBOL_INTERFACE: return ZR_LSP_SYMBOL_KIND_INTERFACE;
        case ZR_SYMBOL_FUNCTION: return ZR_LSP_SYMBOL_KIND_FUNCTION;
        case ZR_SYMBOL_VARIABLE:
        case ZR_SYMBOL_PARAMETER: return ZR_LSP_SYMBOL_KIND_VARIABLE;
        case ZR_SYMBOL_ENUM_MEMBER: return ZR_LSP_SYMBOL_KIND_ENUM_MEMBER;
        case ZR_SYMBOL_STRUCT: return ZR_LSP_SYMBOL_KIND_STRUCT;
        default: return ZR_LSP_SYMBOL_KIND_VARIABLE;
    }
}

/* 对外符号结果借用符号名称和 URI，范围投影依赖当前文档或原生声明虚拟文档。 */
static SZrLspSymbolInformation *lsp_create_symbol_information_internal(SZrState *state,
                                                                       SZrLspContext *context,
                                                                       SZrString *uri,
                                                                       SZrSymbol *symbol) {
    SZrLspSymbolInformation *info;
    if (state == ZR_NULL || symbol == ZR_NULL) {
        return ZR_NULL;
    }

    info = (SZrLspSymbolInformation *)ZrCore_Memory_RawMalloc(state->global, sizeof(SZrLspSymbolInformation));
    if (info == ZR_NULL) {
        return ZR_NULL;
    }

    info->name = symbol->name;
    info->kind = symbol_type_to_lsp_kind(symbol->type);
    info->containerName = ZR_NULL;
    info->location.uri = symbol->location.source;
    info->location.range = ZrLanguageServer_Lsp_RangeFromFileRangeForDocument(context,
                                                                              uri,
                                                                              symbol->location);
    return info;
}

/* BUG: 项目工作区符号在 lsp_project.c 的调用没有 context，范围转换必定得到 0:0-0:0；
 * 应核对现有 workspace/symbol UTF-16 用例并将目标文件内容传给投影入口。 */
SZrLspSymbolInformation *ZrLanguageServer_Lsp_CreateSymbolInformation(SZrState *state, SZrSymbol *symbol) {
    return lsp_create_symbol_information_internal(state, ZR_NULL, ZR_NULL, symbol);
}

/* 打开文档的 document/workspace symbol 路径携带 URI 与上下文，以便按实际内容计算选择范围。 */
SZrLspSymbolInformation *ZrLanguageServer_Lsp_CreateSymbolInformationForDocument(
    SZrState *state,
    SZrLspContext *context,
    SZrString *uri,
    SZrSymbol *symbol) {
    return lsp_create_symbol_information_internal(state, context, uri, symbol);
}

/* 变量原型回退仅能按简单标识符关联声明；复杂解构由语义事实路径负责。 */
static SZrString *extract_identifier_name_from_node(SZrAstNode *node) {
    if (node != ZR_NULL && node->type == ZR_AST_IDENTIFIER_LITERAL) {
        return node->data.identifier.name;
    }

    return ZR_NULL;
}

/* 在构造表达式缺少可用推断事实时，从目标 AST 提取供原型查询使用的类型名。 */
static SZrString *extract_construct_target_type_name_from_node(SZrAstNode *node) {
    if (node == ZR_NULL) {
        return ZR_NULL;
    }

    switch (node->type) {
        case ZR_AST_IDENTIFIER_LITERAL:
            return node->data.identifier.name;

        case ZR_AST_TYPE:
            if (node->data.type.name == ZR_NULL) {
                return ZR_NULL;
            }
            if (node->data.type.name->type == ZR_AST_IDENTIFIER_LITERAL) {
                return node->data.type.name->data.identifier.name;
            }
            if (node->data.type.name->type == ZR_AST_GENERIC_TYPE &&
                node->data.type.name->data.genericType.name != ZR_NULL) {
                return node->data.type.name->data.genericType.name->name;
            }
            return ZR_NULL;

        case ZR_AST_PROTOTYPE_REFERENCE_EXPRESSION:
            return extract_construct_target_type_name_from_node(node->data.prototypeReferenceExpression.target);

        case ZR_AST_PRIMARY_EXPRESSION: {
            SZrPrimaryExpression *primary = &node->data.primaryExpression;

            if (primary->members != ZR_NULL && primary->members->nodes != ZR_NULL) {
                for (TZrSize index = primary->members->count; index > 0; index--) {
                    SZrAstNode *memberNode = primary->members->nodes[index - 1];
                    if (memberNode != ZR_NULL &&
                        memberNode->type == ZR_AST_MEMBER_EXPRESSION &&
                        memberNode->data.memberExpression.property != ZR_NULL &&
                        memberNode->data.memberExpression.property->type == ZR_AST_IDENTIFIER_LITERAL) {
                        return memberNode->data.memberExpression.property->data.identifier.name;
                    }
                }
            }

            return extract_construct_target_type_name_from_node(primary->property);
        }

        default:
            return ZR_NULL;
    }
}

/* 构造变量补全借用编译器的目标推断；优先精确原型，声明类型名只是回退线索。 */
static const SZrTypePrototypeInfo *resolve_construct_target_prototype_from_node(
        SZrSemanticAnalyzer *analyzer,
        SZrAstNode *node,
        TZrChar *buffer,
        TZrSize bufferSize) {
    SZrTypePrototypeInfo *prototype = ZR_NULL;
    SZrString *resolvedTypeName = ZR_NULL;
    EZrObjectPrototypeType prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_INVALID;
    TZrBool allowValueConstruction = ZR_FALSE;
    TZrBool allowBoxedConstruction = ZR_FALSE;

    if (buffer != ZR_NULL && bufferSize > 0) {
        buffer[0] = '\0';
    }
    if (analyzer == ZR_NULL || analyzer->compilerState == ZR_NULL || node == ZR_NULL) {
        return ZR_NULL;
    }

    if (!resolve_prototype_target_inference(analyzer->compilerState, node, &prototype, &resolvedTypeName) &&
        !resolve_source_type_declaration_target_inference(analyzer->compilerState,
                                                          node,
                                                          &resolvedTypeName,
                                                          &prototypeType,
                                                          &allowValueConstruction,
                                                          &allowBoxedConstruction)) {
        return ZR_NULL;
    }

    if (resolvedTypeName != ZR_NULL && buffer != ZR_NULL && bufferSize > 0) {
        snprintf(buffer, bufferSize, "%s", ZrCore_String_GetNativeString(resolvedTypeName));
    }

    if (prototype != ZR_NULL) {
        return prototype;
    }

    if (resolvedTypeName == ZR_NULL) {
        return ZR_NULL;
    }

    return find_type_prototype_by_text(analyzer, ZrCore_String_GetNativeString(resolvedTypeName));
}

/* AST 类成员补全要展示属性名，而非生成的 getter/setter 符号名。 */
static SZrString *get_class_property_name(SZrAstNode *memberNode) {
    if (memberNode == ZR_NULL || memberNode->type != ZR_AST_CLASS_PROPERTY ||
        memberNode->data.classProperty.modifier == ZR_NULL) {
        return ZR_NULL;
    }

    if (memberNode->data.classProperty.modifier->type == ZR_AST_PROPERTY_GET &&
        memberNode->data.classProperty.modifier->data.propertyGet.name != ZR_NULL) {
        return memberNode->data.classProperty.modifier->data.propertyGet.name->name;
    }

    if (memberNode->data.classProperty.modifier->type == ZR_AST_PROPERTY_SET &&
        memberNode->data.classProperty.modifier->data.propertySet.name != ZR_NULL) {
        return memberNode->data.classProperty.modifier->data.propertySet.name->name;
    }

    return ZR_NULL;
}

/* 多来源成员补全以显示标签去重，防止继承链重复建议同名成员。 */
static TZrBool completion_items_contains_label(SZrArray *items, SZrString *label) {
    TZrSize index;

    if (items == ZR_NULL || label == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 0; index < items->length; index++) {
        SZrCompletionItem **itemPtr = (SZrCompletionItem **)ZrCore_Array_Get(items, index);
        if (itemPtr != ZR_NULL && *itemPtr != ZR_NULL && ZrLanguageServer_Lsp_StringsEqual((*itemPtr)->label, label)) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

/* 补全元数据允许属性展示名匹配编译器生成的访问器名；普通符号仍按全名匹配。 */
static TZrBool symbol_name_matches(SZrSymbol *symbol, SZrString *name) {
    TZrNativeString symbolText;
    TZrNativeString nameText;
    TZrSize symbolLength;
    TZrSize nameLength;
    static const TZrChar getterPrefix[] = "__get_";
    static const TZrChar setterPrefix[] = "__set_";
    const TZrSize accessorPrefixLength = 6;

    if (symbol == ZR_NULL || symbol->name == ZR_NULL || name == ZR_NULL) {
        return ZR_FALSE;
    }

    if (ZrLanguageServer_Lsp_StringsEqual(symbol->name, name)) {
        return ZR_TRUE;
    }

    get_string_view(symbol->name, &symbolText, &symbolLength);
    get_string_view(name, &nameText, &nameLength);
    if (symbolText == ZR_NULL || nameText == ZR_NULL || nameLength == 0 ||
        symbolLength != accessorPrefixLength + nameLength) {
        return ZR_FALSE;
    }

    return ((memcmp(symbolText, getterPrefix, accessorPrefixLength) == 0 ||
             memcmp(symbolText, setterPrefix, accessorPrefixLength) == 0) &&
            memcmp(symbolText + accessorPrefixLength, nameText, nameLength) == 0);
}

/* 同一展示名存在属性、访问器和字段时，文档应以用户可见属性契约优先。 */
static TZrInt32 completion_metadata_symbol_priority(SZrSymbol *symbol) {
    if (symbol == ZR_NULL) {
        return -1;
    }

    switch (symbol->type) {
        case ZR_SYMBOL_PROPERTY:
            return 4;
        case ZR_SYMBOL_METHOD:
            return 3;
        case ZR_SYMBOL_FIELD:
            return 2;
        default:
            return 1;
    }
}

/* 全作用域搜寻同名候选时只替换更适合展示的符号，维持稳定的元数据来源。 */
static TZrBool completion_metadata_symbol_is_better(SZrSymbol *candidate, SZrSymbol *best) {
    if (candidate == ZR_NULL) {
        return ZR_FALSE;
    }
    if (best == ZR_NULL) {
        return ZR_TRUE;
    }

    return completion_metadata_symbol_priority(candidate) > completion_metadata_symbol_priority(best);
}

/* 补全标签缺少符号指针时再回查作用域；优先直接可见符号，再考虑属性访问器别名。 */
static SZrSymbol *find_symbol_for_completion_metadata(SZrSymbolTable *table, SZrString *name) {
    SZrSymbol *best = ZR_NULL;

    if (table == ZR_NULL || name == ZR_NULL) {
        return ZR_NULL;
    }

    best = ZrLanguageServer_SymbolTable_Lookup(table, name, ZR_NULL);
    if (best != ZR_NULL) {
        return best;
    }

    for (TZrSize scopeIndex = 0; scopeIndex < table->allScopes.length; scopeIndex++) {
        SZrSymbolScope **scopePtr = (SZrSymbolScope **)ZrCore_Array_Get(&table->allScopes, scopeIndex);
        if (scopePtr == ZR_NULL || *scopePtr == ZR_NULL) {
            continue;
        }

        for (TZrSize symbolIndex = 0; symbolIndex < (*scopePtr)->symbols.length; symbolIndex++) {
            SZrSymbol **symbolPtr = (SZrSymbol **)ZrCore_Array_Get(&(*scopePtr)->symbols, symbolIndex);
            if (symbolPtr == ZR_NULL || *symbolPtr == ZR_NULL || !symbol_name_matches(*symbolPtr, name)) {
                continue;
            }

            if (completion_metadata_symbol_is_better(*symbolPtr, best)) {
                best = *symbolPtr;
            }
        }
    }

    return best;
}

/* AST/原型/原生描述符的成员枚举统一创建展示项；result 须为已初始化的指针数组。 */
static void append_completion_item_for_symbol_name(SZrState *state,
                                                   SZrArray *result,
                                                   SZrString *name,
                                                   const TZrChar *kind) {
    TZrNativeString labelText;
    TZrSize labelLength;
    SZrCompletionItem *item;

    if (state == ZR_NULL || result == ZR_NULL || name == ZR_NULL || kind == ZR_NULL ||
        completion_items_contains_label(result, name)) {
        return;
    }

    get_string_view(name, &labelText, &labelLength);
    if (labelText == ZR_NULL) {
        return;
    }

    item = ZrLanguageServer_CompletionItem_New(state, labelText, kind, ZR_NULL, ZR_NULL, ZR_NULL);
    if (item != ZR_NULL) {
        ZrCore_Array_Push(state, result, &item);
    }
}

/* 编译器原型中的属性访问器投影为属性补全，并跳过已有 propertySymbolId 的访问器副本。 */
static SZrString *completion_type_member_display_name(SZrState *state,
                                                      const SZrTypeMemberInfo *member,
                                                      const TZrChar **outKind) {
    const TZrChar *memberName;
    const TZrChar *propertyPrefix = ZR_NULL;
    TZrSize propertyPrefixLength = 0;

    if (outKind != ZR_NULL) {
        *outKind = ZR_NULL;
    }

    if (state == ZR_NULL || member == ZR_NULL || member->name == ZR_NULL) {
        return ZR_NULL;
    }
    if (member->propertySymbolId != ZR_SEMANTIC_ID_INVALID &&
        member->accessorRole != ZR_PROPERTY_ACCESSOR_ROLE_NONE) {
        return ZR_NULL;
    }

    memberName = ZrCore_String_GetNativeStringShort(member->name);
    if (memberName == ZR_NULL) {
        memberName = ZrCore_String_GetNativeString(member->name);
    }
    if (memberName == ZR_NULL) {
        return member->name;
    }

    if (member->propertySymbolId == ZR_SEMANTIC_ID_INVALID &&
        strncmp(memberName, "__get_", 6) == 0) {
        propertyPrefix = "__get_";
        propertyPrefixLength = 6;
    } else if (member->propertySymbolId == ZR_SEMANTIC_ID_INVALID &&
               strncmp(memberName, "__set_", 6) == 0) {
        propertyPrefix = "__set_";
        propertyPrefixLength = 6;
    }

    if (propertyPrefix != ZR_NULL && memberName[propertyPrefixLength] != '\0') {
        if (outKind != ZR_NULL) {
            *outKind = "property";
        }
        return ZrCore_String_Create(state,
                                    (TZrNativeString)(memberName + propertyPrefixLength),
                                    strlen(memberName + propertyPrefixLength));
    }

    return member->name;
}

/* 原型信息不足时从类 AST 恢复本类和基类成员；静态/实例筛选与深度上限由调用方传入。 */
static void append_class_member_completions_recursive(SZrState *state,
                                                      SZrSemanticAnalyzer *analyzer,
                                                      SZrSymbol *classSymbol,
                                                      TZrBool wantStatic,
                                                      TZrSize depth,
                                                      SZrArray *result) {
    SZrClassDeclaration *classDecl;
    TZrSize memberIndex;

    if (state == ZR_NULL || analyzer == ZR_NULL || classSymbol == ZR_NULL || result == ZR_NULL ||
        depth > ZR_LSP_MEMBER_RECURSION_MAX_DEPTH || classSymbol->type != ZR_SYMBOL_CLASS ||
        classSymbol->astNode == ZR_NULL ||
        classSymbol->astNode->type != ZR_AST_CLASS_DECLARATION) {
        return;
    }

    classDecl = &classSymbol->astNode->data.classDeclaration;
    if (classDecl->members != ZR_NULL && classDecl->members->nodes != ZR_NULL) {
        for (memberIndex = 0; memberIndex < classDecl->members->count; memberIndex++) {
            SZrAstNode *memberNode = classDecl->members->nodes[memberIndex];
            if (memberNode == ZR_NULL) {
                continue;
            }

            if (memberNode->type == ZR_AST_CLASS_FIELD &&
                memberNode->data.classField.isStatic == wantStatic &&
                memberNode->data.classField.name != ZR_NULL) {
                append_completion_item_for_symbol_name(state,
                                                       result,
                                                       memberNode->data.classField.name->name,
                                                       "field");
            } else if (memberNode->type == ZR_AST_CLASS_METHOD &&
                       memberNode->data.classMethod.isStatic == wantStatic &&
                       memberNode->data.classMethod.name != ZR_NULL) {
                append_completion_item_for_symbol_name(state,
                                                       result,
                                                       memberNode->data.classMethod.name->name,
                                                       "method");
            } else if (memberNode->type == ZR_AST_CLASS_PROPERTY &&
                       memberNode->data.classProperty.isStatic == wantStatic) {
                append_completion_item_for_symbol_name(state,
                                                       result,
                                                       get_class_property_name(memberNode),
                                                       "property");
            } else if (memberNode->type == ZR_AST_PROPERTY_DECLARATION &&
                       memberNode->data.propertyDeclaration.isStatic == wantStatic &&
                       memberNode->data.propertyDeclaration.name != ZR_NULL) {
                append_completion_item_for_symbol_name(
                        state,
                        result,
                        memberNode->data.propertyDeclaration.name->name,
                        "property");
            }
        }
    }

    if (classDecl->inherits != ZR_NULL && classDecl->inherits->nodes != ZR_NULL) {
        for (memberIndex = 0; memberIndex < classDecl->inherits->count; memberIndex++) {
            SZrAstNode *inheritNode = classDecl->inherits->nodes[memberIndex];
            if (inheritNode != ZR_NULL && inheritNode->type == ZR_AST_TYPE &&
                inheritNode->data.type.name != ZR_NULL &&
                inheritNode->data.type.name->type == ZR_AST_IDENTIFIER_LITERAL) {
                SZrString *baseName = inheritNode->data.type.name->data.identifier.name;
                SZrSymbol *baseClass = ZrLanguageServer_SymbolTable_Lookup(analyzer->symbolTable,
                                                                           baseName,
                                                                           ZR_NULL);
                if (baseClass != ZR_NULL && baseClass != classSymbol) {
                    append_class_member_completions_recursive(state,
                                                              analyzer,
                                                              baseClass,
                                                              wantStatic,
                                                              depth + 1,
                                                              result);
                }
            }
        }
    }
}

/* 结构体补全的 AST 回退路径，供显式类型及构造变量接收者共享。 */
static void append_struct_member_completions_recursive(SZrState *state,
                                                       SZrSemanticAnalyzer *analyzer,
                                                       SZrSymbol *structSymbol,
                                                       TZrBool wantStatic,
                                                       TZrSize depth,
                                                       SZrArray *result) {
    SZrStructDeclaration *structDecl;
    TZrSize memberIndex;

    if (state == ZR_NULL || analyzer == ZR_NULL || structSymbol == ZR_NULL || result == ZR_NULL ||
        depth > ZR_LSP_MEMBER_RECURSION_MAX_DEPTH || structSymbol->type != ZR_SYMBOL_STRUCT ||
        structSymbol->astNode == ZR_NULL ||
        structSymbol->astNode->type != ZR_AST_STRUCT_DECLARATION) {
        return;
    }

    structDecl = &structSymbol->astNode->data.structDeclaration;
    if (structDecl->members != ZR_NULL && structDecl->members->nodes != ZR_NULL) {
        for (memberIndex = 0; memberIndex < structDecl->members->count; memberIndex++) {
            SZrAstNode *memberNode = structDecl->members->nodes[memberIndex];
            if (memberNode == ZR_NULL) {
                continue;
            }

            if (memberNode->type == ZR_AST_STRUCT_FIELD &&
                memberNode->data.structField.isStatic == wantStatic &&
                memberNode->data.structField.name != ZR_NULL) {
                append_completion_item_for_symbol_name(state,
                                                       result,
                                                       memberNode->data.structField.name->name,
                                                       "field");
            } else if (memberNode->type == ZR_AST_STRUCT_METHOD &&
                       memberNode->data.structMethod.isStatic == wantStatic &&
                       memberNode->data.structMethod.name != ZR_NULL) {
                append_completion_item_for_symbol_name(state,
                                                       result,
                                                       memberNode->data.structMethod.name->name,
                                                       "method");
            } else if (memberNode->type == ZR_AST_PROPERTY_DECLARATION &&
                       memberNode->data.propertyDeclaration.isStatic == wantStatic &&
                       memberNode->data.propertyDeclaration.name != ZR_NULL) {
                append_completion_item_for_symbol_name(
                        state,
                        result,
                        memberNode->data.propertyDeclaration.name->name,
                        "property");
            }
        }
    }

    if (structDecl->inherits != ZR_NULL && structDecl->inherits->nodes != ZR_NULL) {
        for (memberIndex = 0; memberIndex < structDecl->inherits->count; memberIndex++) {
            SZrAstNode *inheritNode = structDecl->inherits->nodes[memberIndex];
            if (inheritNode != ZR_NULL && inheritNode->type == ZR_AST_TYPE &&
                inheritNode->data.type.name != ZR_NULL &&
                inheritNode->data.type.name->type == ZR_AST_IDENTIFIER_LITERAL) {
                SZrString *baseName = inheritNode->data.type.name->data.identifier.name;
                SZrSymbol *baseStruct = ZrLanguageServer_SymbolTable_Lookup(analyzer->symbolTable,
                                                                            baseName,
                                                                            ZR_NULL);
                if (baseStruct != ZR_NULL && baseStruct != structSymbol) {
                    append_struct_member_completions_recursive(state,
                                                               analyzer,
                                                               baseStruct,
                                                               wantStatic,
                                                               depth + 1,
                                                               result);
                }
            }
        }
    }
}

/* 将推断出的泛型或限定类型文本定位到源码类型符号，作为原型与原生描述符之间的回退。 */
static TZrBool append_type_symbol_member_completions_by_name(SZrState *state,
                                                             SZrSemanticAnalyzer *analyzer,
                                                             const TZrChar *typeText,
                                                             TZrBool wantStatic,
                                                             SZrArray *result) {
    TZrChar baseTypeName[ZR_LSP_TYPE_BUFFER_LENGTH];
    SZrString *typeName;
    SZrSymbol *typeSymbol;

    if (state == ZR_NULL || analyzer == ZR_NULL || analyzer->symbolTable == ZR_NULL ||
        typeText == ZR_NULL || typeText[0] == '\0' || result == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!extract_base_type_name(typeText, baseTypeName, sizeof(baseTypeName))) {
        return ZR_FALSE;
    }

    typeName = ZrCore_String_Create(state, (TZrNativeString)baseTypeName, strlen(baseTypeName));
    if (typeName == ZR_NULL) {
        return ZR_FALSE;
    }

    typeSymbol = ZrLanguageServer_SymbolTable_Lookup(analyzer->symbolTable, typeName, ZR_NULL);
    if (typeSymbol == ZR_NULL) {
        return ZR_FALSE;
    }

    if (typeSymbol->type == ZR_SYMBOL_CLASS) {
        append_class_member_completions_recursive(state, analyzer, typeSymbol, wantStatic, 0, result);
    } else if (typeSymbol->type == ZR_SYMBOL_STRUCT) {
        append_struct_member_completions_recursive(state, analyzer, typeSymbol, wantStatic, 0, result);
    }

    return result->length > 0;
}

/* 接收者成员查询复用编译器原型；同名时优先当前源码定义，仍可回退导入的原生原型。 */
static const SZrTypePrototypeInfo *find_type_prototype_by_text(SZrSemanticAnalyzer *analyzer,
                                                               const TZrChar *typeName) {
    SZrCompilerState *compilerState;
    const SZrTypePrototypeInfo *bestMatch = ZR_NULL;
    SZrString *typeNameString;
    TZrChar normalizedTypeName[ZR_LSP_TEXT_BUFFER_LENGTH];
    const TZrChar *prototypeTypeName = typeName;
    const TZrChar *genericStart;

    if (analyzer == ZR_NULL || analyzer->compilerState == ZR_NULL || typeName == ZR_NULL) {
        return ZR_NULL;
    }

    genericStart = strpbrk(typeName, "<[");
    if (genericStart != ZR_NULL && genericStart > typeName) {
        TZrSize normalizedLength = (TZrSize)(genericStart - typeName);
        if (normalizedLength >= sizeof(normalizedTypeName)) {
            return ZR_NULL;
        }
        memcpy(normalizedTypeName, typeName, normalizedLength);
        normalizedTypeName[normalizedLength] = '\0';
        prototypeTypeName = normalizedTypeName;
    }

    compilerState = analyzer->compilerState;
    for (TZrSize index = 0; index < compilerState->typePrototypes.length; index++) {
        const SZrTypePrototypeInfo *prototype =
            (const SZrTypePrototypeInfo *)ZrCore_Array_Get(&compilerState->typePrototypes, index);
        if (prototype != ZR_NULL &&
            prototype->name != ZR_NULL &&
            strcmp(ZrCore_String_GetNativeString(prototype->name), prototypeTypeName) == 0) {
            if (bestMatch == ZR_NULL || (bestMatch->isImportedNative && !prototype->isImportedNative)) {
                bestMatch = prototype;
                if (!prototype->isImportedNative) {
                    return prototype;
                }
            }
        }
    }

    if (compilerState->currentTypePrototypeInfo != ZR_NULL &&
        compilerState->currentTypePrototypeInfo->name != ZR_NULL &&
        strcmp(ZrCore_String_GetNativeString(compilerState->currentTypePrototypeInfo->name), prototypeTypeName) == 0 &&
        (bestMatch == ZR_NULL ||
         (bestMatch->isImportedNative && !compilerState->currentTypePrototypeInfo->isImportedNative))) {
        bestMatch = compilerState->currentTypePrototypeInfo;
        if (!bestMatch->isImportedNative) {
            return bestMatch;
        }
    }

    if (bestMatch != ZR_NULL) {
        return bestMatch;
    }

    typeNameString = compilerState->state != ZR_NULL
                             ? ZrCore_String_Create(compilerState->state,
                                                    (TZrNativeString)prototypeTypeName,
                                                    strlen(prototypeTypeName))
                             : ZR_NULL;
    if (typeNameString == ZR_NULL || !find_compiler_type_prototype_inference(compilerState, typeNameString)) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < compilerState->typePrototypes.length; index++) {
        const SZrTypePrototypeInfo *prototype =
            (const SZrTypePrototypeInfo *)ZrCore_Array_Get(&compilerState->typePrototypes, index);
        if (prototype != ZR_NULL &&
            prototype->name != ZR_NULL &&
            strcmp(ZrCore_String_GetNativeString(prototype->name), prototypeTypeName) == 0 &&
            (bestMatch == ZR_NULL || (bestMatch->isImportedNative && !prototype->isImportedNative))) {
            bestMatch = prototype;
            if (!prototype->isImportedNative) {
                return prototype;
            }
        }
    }

    if (compilerState->currentTypePrototypeInfo != ZR_NULL &&
        compilerState->currentTypePrototypeInfo->name != ZR_NULL &&
        strcmp(ZrCore_String_GetNativeString(compilerState->currentTypePrototypeInfo->name), prototypeTypeName) == 0 &&
        (bestMatch == ZR_NULL ||
         (bestMatch->isImportedNative && !compilerState->currentTypePrototypeInfo->isImportedNative))) {
        bestMatch = compilerState->currentTypePrototypeInfo;
    }

    return bestMatch;
}

/* 符号表与原生描述符以基础类型名索引；在泛型/数组修饰与模块前缀后提取该键。 */
static TZrBool extract_base_type_name(const TZrChar *typeName,
                                      TZrChar *buffer,
                                      TZrSize bufferSize) {
    const TZrChar *start;
    const TZrChar *end;
    const TZrChar *cursor;
    TZrSize length;

    if (typeName == ZR_NULL || buffer == ZR_NULL || bufferSize == 0) {
        return ZR_FALSE;
    }

    start = typeName;
    end = typeName + strlen(typeName);
    for (cursor = typeName; *cursor != '\0'; cursor++) {
        if (*cursor == '<' || *cursor == '[') {
            end = cursor;
            break;
        }
    }

    for (cursor = end; cursor > start; cursor--) {
        if (cursor[-1] == '.') {
            start = cursor;
            break;
        }
    }

    length = (TZrSize)(end - start);
    if (length == 0 || length >= bufferSize) {
        return ZR_FALSE;
    }

    memcpy(buffer, start, length);
    buffer[length] = '\0';
    return ZR_TRUE;
}

/* 模块限定查找只返回其直接声明的类型描述符，链接模块由上层图搜索处理。 */
static const ZrLibTypeDescriptor *find_native_type_descriptor_in_module(const ZrLibModuleDescriptor *module,
                                                                        const TZrChar *typeName) {
    TZrChar baseName[ZR_LSP_TYPE_BUFFER_LENGTH];

    if (module == ZR_NULL || typeName == ZR_NULL || !extract_base_type_name(typeName, baseName, sizeof(baseName))) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < module->typeCount; index++) {
        const ZrLibTypeDescriptor *typeDescriptor = &module->types[index];
        if (typeDescriptor->name != ZR_NULL && strcmp(typeDescriptor->name, baseName) == 0) {
            return typeDescriptor;
        }
    }

    return ZR_NULL;
}

/* 对某个导入模块及其链接模块查类型，避免直接退到全局同名类型造成来源混淆。 */
static const ZrLibTypeDescriptor *find_native_type_descriptor_in_module_graph(
    SZrState *state,
    SZrLspProjectIndex *projectIndex,
    const ZrLibModuleDescriptor *module,
    const TZrChar *typeName,
    const ZrLibModuleDescriptor **outModule,
    TZrSize depth) {
    const ZrLibTypeDescriptor *typeDescriptor;

    if (outModule != ZR_NULL) {
        *outModule = ZR_NULL;
    }
    if (state == ZR_NULL || module == ZR_NULL || typeName == ZR_NULL ||
        depth > ZR_LSP_MEMBER_RECURSION_MAX_DEPTH) {
        return ZR_NULL;
    }

    typeDescriptor = find_native_type_descriptor_in_module(module, typeName);
    if (typeDescriptor != ZR_NULL) {
        if (outModule != ZR_NULL) {
            *outModule = module;
        }
        return typeDescriptor;
    }

    for (TZrSize index = 0; index < module->moduleLinkCount; index++) {
        const ZrLibModuleLinkDescriptor *link = &module->moduleLinks[index];
        const ZrLibModuleDescriptor *linkedModule;
        const ZrLibTypeDescriptor *linkedTypeDescriptor;

        if (link->moduleName == ZR_NULL || link->moduleName[0] == '\0') {
            continue;
        }

        linkedModule = ZrLanguageServer_LspModuleMetadata_ResolveNativeModuleDescriptor(state,
                                                                                        projectIndex,
                                                                                        link->moduleName,
                                                                                        ZR_NULL);
        if (linkedModule == ZR_NULL || linkedModule == module) {
            continue;
        }

        linkedTypeDescriptor = find_native_type_descriptor_in_module_graph(state,
                                                                           projectIndex,
                                                                           linkedModule,
                                                                           typeName,
                                                                           outModule,
                                                                           depth + 1);
        if (linkedTypeDescriptor != ZR_NULL) {
            return linkedTypeDescriptor;
        }
    }

    return ZR_NULL;
}

/* 接收者原生类型解析按当前文件导入来源优先，最后才查已注册模块的全局描述符。 */
static const ZrLibTypeDescriptor *find_native_type_descriptor_across_modules(SZrState *state,
                                                                             SZrLspProjectIndex *projectIndex,
                                                                             SZrSemanticAnalyzer *analyzer,
                                                                             SZrAstNode *ast,
                                                                             const TZrChar *typeName,
                                                                             const ZrLibModuleDescriptor **outModule) {
    if (state == ZR_NULL || analyzer == ZR_NULL || ast == ZR_NULL) {
        return ZrLanguageServer_LspModuleMetadata_FindNativeTypeDescriptor(state, projectIndex, typeName, outModule);
    }

    {
        SZrArray bindings;
        const ZrLibTypeDescriptor *typeDescriptor = ZR_NULL;

        ZrCore_Array_Init(state, &bindings, sizeof(SZrLspImportBinding *), ZR_LSP_SMALL_ARRAY_INITIAL_CAPACITY);
        ZrLanguageServer_LspProject_CollectImportBindings(state, ast, &bindings);
        for (TZrSize index = 0; index < bindings.length; index++) {
            SZrLspImportBinding **bindingPtr =
                (SZrLspImportBinding **)ZrCore_Array_Get(&bindings, index);
            SZrLspResolvedImportedModule resolvedModule;

            if (bindingPtr == ZR_NULL || *bindingPtr == ZR_NULL || (*bindingPtr)->moduleName == ZR_NULL) {
                continue;
            }

            memset(&resolvedModule, 0, sizeof(resolvedModule));
            if (!ZrLanguageServer_LspModuleMetadata_ResolveImportedModule(state,
                                                                          analyzer,
                                                                          projectIndex,
                                                                          (*bindingPtr)->moduleName,
                                                                          &resolvedModule) ||
                resolvedModule.nativeDescriptor == ZR_NULL) {
                continue;
            }

            typeDescriptor = find_native_type_descriptor_in_module_graph(state,
                                                                         projectIndex,
                                                                         resolvedModule.nativeDescriptor,
                                                                         typeName,
                                                                         outModule,
                                                                         0);
            if (typeDescriptor != ZR_NULL) {
                ZrLanguageServer_LspProject_FreeImportBindings(state, &bindings);
                return typeDescriptor;
            }
        }
        ZrLanguageServer_LspProject_FreeImportBindings(state, &bindings);
    }

    return ZrLanguageServer_LspModuleMetadata_FindNativeTypeDescriptor(state, projectIndex, typeName, outModule);
}

/* A base in another module must be linked or written with its module name. A bare name alone proves nothing. */
static const ZrLibTypeDescriptor *find_native_base_type(SZrState *state,
                                                        SZrLspProjectIndex *projectIndex,
                                                        const ZrLibModuleDescriptor *module,
                                                        const TZrChar *baseText,
                                                        const ZrLibModuleDescriptor **outModule) {
    const TZrChar *generic = strchr(baseText, '<');
    TZrSize length = generic != ZR_NULL ? (TZrSize)(generic - baseText) : strlen(baseText);
    TZrChar name[ZR_LSP_TYPE_BUFFER_LENGTH];
    const ZrLibTypeDescriptor *type;

    if (length == 0 || length >= sizeof(name)) {
        return ZR_NULL;
    }
    memcpy(name, baseText, length);
    name[length] = '\0';
    if (strchr(name, '.') != ZR_NULL &&
        (type = ZrLanguageServer_LspModuleMetadata_FindNativeTypeDescriptor(
                 state, projectIndex, name, outModule)) != ZR_NULL) {
        return type;
    }
    return find_native_type_descriptor_in_module_graph(state, projectIndex, module, name, outModule, 0);
}

static void specialize_native_member_type(const TZrChar *typeText,
                                          const ZrLibTypeDescriptor *owner,
                                          const TZrChar *ownerText,
                                          TZrChar *buffer,
                                          TZrSize bufferSize);

/* The member's type is shown as seen from ownerText: T of Series<Camera> is Camera. */
static void append_native_member_completion(SZrState *state,
                                            const ZrLibTypeDescriptor *owner,
                                            const TZrChar *ownerText,
                                            const TZrChar *name,
                                            const TZrChar *kind,
                                            const TZrChar *typeName,
                                            const TZrChar *documentation,
                                            SZrArray *result) {
    TZrChar typeText[ZR_LSP_TEXT_BUFFER_LENGTH];
    TZrChar detail[ZR_LSP_DETAIL_BUFFER_LENGTH];
    SZrString *label = name != ZR_NULL ? ZrCore_String_Create(state, (TZrNativeString)name, strlen(name)) : ZR_NULL;
    SZrCompletionItem *item;

    if (label == ZR_NULL || completion_items_contains_label(result, label)) {
        return;
    }
    specialize_native_member_type(typeName, owner, ownerText, typeText, sizeof(typeText));
    if (strcmp(kind, "method") == 0) {
        snprintf(detail, sizeof(detail), "%s(...): %.200s", name, typeText[0] != '\0' ? typeText : "void");
    } else {
        snprintf(detail, sizeof(detail), "%s %.200s", kind, typeText);
    }
    item = ZrLanguageServer_CompletionItem_New(state, name, kind, detail, documentation, ZR_NULL);
    if (item != ZR_NULL) {
        ZrCore_Array_Push(state, result, &item);
    }
}

/* 原生方法/字段补全追踪 extends 与 implements 描述符；返回项使用显示名去重。 */
static void append_native_type_descriptor_member_completions(SZrState *state,
                                                             SZrLspProjectIndex *projectIndex,
                                                             const ZrLibModuleDescriptor *module,
                                                             const ZrLibTypeDescriptor *type,
                                                             const TZrChar *typeText,
                                                             TZrBool wantStatic,
                                                             TZrSize depth,
                                                             SZrArray *result) {
    if (state == ZR_NULL || module == ZR_NULL || type == ZR_NULL || result == ZR_NULL ||
        depth > ZR_LSP_MEMBER_RECURSION_MAX_DEPTH) {
        return;
    }

    for (TZrSize index = 0; !wantStatic && index < type->fieldCount; index++) {
        const ZrLibFieldDescriptor *field = &type->fields[index];
        append_native_member_completion(
                state, type, typeText, field->name, "field", field->typeName, field->documentation, result);
    }
    for (TZrSize index = 0; wantStatic && index < type->enumMemberCount; index++) {
        const ZrLibEnumMemberDescriptor *member = &type->enumMembers[index];
        append_native_member_completion(
                state, type, typeText, member->name, "field", type->name, member->documentation, result);
    }
    for (TZrSize index = 0; index < type->methodCount; index++) {
        const ZrLibMethodDescriptor *method = &type->methods[index];
        if (method->isStatic == wantStatic) {
            append_native_member_completion(
                    state, type, typeText, method->name, "method", method->returnTypeName, method->documentation, result);
        }
    }

    for (TZrSize index = 0; !wantStatic && index <= type->implementsTypeCount; index++) {
        const TZrChar *baseText = index == 0 ? type->extendsTypeName : type->implementsTypeNames[index - 1];
        const ZrLibModuleDescriptor *baseModule = ZR_NULL;
        const ZrLibTypeDescriptor *base =
                baseText != ZR_NULL ? find_native_base_type(state, projectIndex, module, baseText, &baseModule)
                                    : ZR_NULL;
        TZrChar seenBase[ZR_LSP_TEXT_BUFFER_LENGTH];

        if (base != ZR_NULL && base != type) {
            specialize_native_member_type(baseText, type, typeText, seenBase, sizeof(seenBase));
            append_native_type_descriptor_member_completions(
                    state, projectIndex, baseModule, base, seenBase, wantStatic, depth + 1, result);
        }
    }
}

/* 仅在已解析到具体原生类型描述符时填充接收者成员，供静态与实例补全共用。 */
static TZrBool append_receiver_native_type_completions(SZrState *state,
                                                       SZrLspProjectIndex *projectIndex,
                                                       SZrSemanticAnalyzer *analyzer,
                                                       SZrAstNode *ast,
                                                       const TZrChar *typeName,
                                                       TZrBool wantStatic,
                                                       SZrArray *result) {
    const ZrLibModuleDescriptor *module;
    const ZrLibTypeDescriptor *typeDescriptor;

    if (state == ZR_NULL || state->global == ZR_NULL || typeName == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    typeDescriptor = find_native_type_descriptor_across_modules(state,
                                                                projectIndex,
                                                                analyzer,
                                                                ast,
                                                                typeName,
                                                                &module);
    if (typeDescriptor == ZR_NULL) {
        return ZR_FALSE;
    }

    append_native_type_descriptor_member_completions(
            state, projectIndex, module, typeDescriptor, typeName, wantStatic, 0, result);
    return result->length > 0;
}

static void find_receiver_variable_prototype_recursive(SZrState *state,
                                                       SZrSemanticAnalyzer *analyzer,
                                                       SZrAstNode *node,
                                                       const TZrChar *receiverText,
                                                       TZrSize receiverLength,
                                                       TZrSize cursorOffset,
                                                       const SZrTypePrototypeInfo **bestPrototype,
                                                       TZrChar *bestTypeName,
                                                       TZrSize bestTypeNameSize,
                                                       TZrSize *bestOffset);

/* 精确符号查找成功后，从符号类型信息提取接收者类型；写入调用方提供的定长缓冲区。 */
static TZrBool copy_type_text_from_symbol(SZrState *state,
                                          SZrSymbol *symbol,
                                          TZrChar *buffer,
                                          TZrSize bufferSize) {
    TZrChar typeBuffer[ZR_LSP_TEXT_BUFFER_LENGTH];
    const TZrChar *typeText;

    if (state == ZR_NULL || symbol == ZR_NULL || symbol->typeInfo == ZR_NULL ||
        buffer == ZR_NULL || bufferSize == 0) {
        return ZR_FALSE;
    }

    typeText = ZrParser_TypeNameString_Get(state, symbol->typeInfo, typeBuffer, sizeof(typeBuffer));
    if (typeText == ZR_NULL || typeText[0] == '\0') {
        return ZR_FALSE;
    }

    snprintf(buffer, bufferSize, "%s", typeText);
    return ZR_TRUE;
}

/* 符号类型缺失时使用编译器变量环境；临时 SZrInferredType 由本函数释放。 */
static TZrBool copy_type_text_from_type_env(SZrState *state,
                                            SZrSemanticAnalyzer *analyzer,
                                            SZrString *receiverName,
                                            TZrChar *buffer,
                                            TZrSize bufferSize) {
    SZrInferredType inferredType;
    const TZrChar *typeText;
    TZrChar typeBuffer[ZR_LSP_TEXT_BUFFER_LENGTH];
    TZrBool foundType;

    if (state == ZR_NULL || analyzer == ZR_NULL || analyzer->compilerState == ZR_NULL ||
        analyzer->compilerState->typeEnv == ZR_NULL || receiverName == ZR_NULL ||
        buffer == ZR_NULL || bufferSize == 0) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(state, &inferredType, ZR_VALUE_TYPE_OBJECT);
    foundType = ZrParser_TypeEnvironment_LookupVariable(state,
                                                        analyzer->compilerState->typeEnv,
                                                        receiverName,
                                                        &inferredType);
    if (!foundType) {
        ZrParser_InferredType_Free(state, &inferredType);
        return ZR_FALSE;
    }

    typeText = ZrParser_TypeNameString_Get(state, &inferredType, typeBuffer, sizeof(typeBuffer));
    if (typeText != ZR_NULL && typeText[0] != '\0') {
        snprintf(buffer, bufferSize, "%s", typeText);
    }
    ZrParser_InferredType_Free(state, &inferredType);
    return typeText != ZR_NULL && typeText[0] != '\0';
}

/* 语义引用事实优于名称级推断，可避免局部遮蔽时取到同名变量的错误类型。 */
static TZrBool copy_type_text_from_reference_fact(
        SZrSemanticAnalyzer *analyzer,
        SZrString *uri,
        const TZrChar *content,
        TZrSize contentLength,
        const TZrChar *receiverText,
        TZrChar *buffer,
        TZrSize bufferSize) {
    SZrFilePosition position;
    SZrFileRange range;
    const SZrSemanticReferenceFact *fact;
    TZrSize receiverOffset;

    if (analyzer == ZR_NULL || analyzer->semanticContext == ZR_NULL ||
        content == ZR_NULL || receiverText == ZR_NULL || receiverText < content ||
        receiverText >= content + contentLength || buffer == ZR_NULL || bufferSize == 0u) {
        return ZR_FALSE;
    }
    receiverOffset = (TZrSize)(receiverText - content);
    position = lsp_interface_support_file_position_from_offset(
            content, contentLength, receiverOffset);
    range = ZrParser_FileRange_Create(position, position, uri);
    fact = ZrParser_SemanticFacts_FindReferenceAtPosition(
            analyzer->semanticContext, range);
    return fact != ZR_NULL && fact->typeId != ZR_SEMANTIC_ID_INVALID &&
           ZrLanguageServer_SemanticAnalyzer_FormatTypeId(
                   analyzer->semanticContext, fact->typeId, buffer, bufferSize) &&
           receiver_type_text_is_specific(buffer);
}

static TZrBool copy_receiver_type_text_from_expression_fact(
        SZrSemanticAnalyzer *analyzer,
        SZrAstNode *ast,
        TZrSize cursorOffset,
        TZrChar *buffer,
        TZrSize bufferSize,
        TZrBool *outRequiresExactFact);

/* 裸类型名补全需查编译器的类型绑定，防止把同名普通变量当作静态接收者。 */
static TZrBool receiver_name_is_explicit_type_binding(SZrSemanticAnalyzer *analyzer, SZrString *receiverName) {
    if (analyzer == ZR_NULL || analyzer->compilerState == ZR_NULL ||
        analyzer->compilerState->typeEnv == ZR_NULL || receiverName == ZR_NULL) {
        return ZR_FALSE;
    }

    return ZrParser_TypeEnvironment_LookupType(analyzer->compilerState->typeEnv, receiverName);
}

/* 当接收者是显式类型绑定时依次尝试原型、源码符号与原生描述符的静态成员。 */
static TZrBool append_receiver_explicit_type_binding_completions(SZrState *state,
                                                                 SZrLspProjectIndex *projectIndex,
                                                                 SZrSemanticAnalyzer *analyzer,
                                                                 SZrAstNode *ast,
                                                                 SZrString *receiverName,
                                                                 SZrArray *result) {
    const TZrChar *typeText;
    const SZrTypePrototypeInfo *prototype;

    if (state == ZR_NULL || analyzer == ZR_NULL || receiverName == ZR_NULL || result == ZR_NULL ||
        !receiver_name_is_explicit_type_binding(analyzer, receiverName)) {
        return ZR_FALSE;
    }

    typeText = ZrCore_String_GetNativeString(receiverName);
    if (typeText == ZR_NULL || typeText[0] == '\0') {
        return ZR_FALSE;
    }

    prototype = find_type_prototype_by_text(analyzer, typeText);
    if (prototype != ZR_NULL) {
        append_type_prototype_member_completions(state, analyzer, prototype, ZR_TRUE, 0, result);
        if (result->length > 0) {
            return ZR_TRUE;
        }
    }

    if (append_type_symbol_member_completions_by_name(state, analyzer, typeText, ZR_TRUE, result)) {
        return ZR_TRUE;
    }

    return append_receiver_native_type_completions(state,
                                                   projectIndex,
                                                   analyzer,
                                                   ast,
                                                   typeText,
                                                   ZR_TRUE,
                                                   result);
}

/* 跨编译器原型读取数组前验证元素布局，以免将不同版本的成员数组误解释为当前类型。 */
static TZrBool prototype_array_layout_matches(const SZrArray *array, TZrSize elementSize) {
    if (array == ZR_NULL || !array->isValid || array->elementSize != elementSize) {
        return ZR_FALSE;
    }

    if (array->length == 0) {
        return ZR_TRUE;
    }

    return array->head != ZR_NULL && array->capacity >= array->length;
}

/* 用接收者使用位置而非全局名称定位变量；只在缺少位置上下文时退回普通查找。 */
static SZrSymbol *lookup_receiver_symbol_at_offset(SZrSemanticAnalyzer *analyzer,
                                                   SZrString *uri,
                                                   const TZrChar *content,
                                                   TZrSize contentLength,
                                                   TZrSize cursorOffset,
                                                   SZrString *receiverName) {
    SZrFilePosition filePosition;
    SZrFileRange fileRange;

    if (analyzer == ZR_NULL || analyzer->symbolTable == ZR_NULL || receiverName == ZR_NULL ||
        uri == ZR_NULL || content == ZR_NULL || cursorOffset > contentLength) {
        return analyzer != ZR_NULL
                   ? ZrLanguageServer_SymbolTable_Lookup(analyzer->symbolTable, receiverName, ZR_NULL)
                   : ZR_NULL;
    }

    filePosition = lsp_interface_support_file_position_from_offset(content, contentLength, cursorOffset);
    fileRange = ZrParser_FileRange_Create(filePosition, filePosition, uri);
    return ZrLanguageServer_SymbolTable_LookupAtPosition(analyzer->symbolTable, receiverName, fileRange);
}

/* 普通标识符接收者的事实优先链：引用事实、符号/类型环境、声明 AST 构造回退。 */
static TZrBool resolve_receiver_type_text(SZrState *state,
                                          SZrSemanticAnalyzer *analyzer,
                                          SZrString *uri,
                                          SZrAstNode *ast,
                                          const TZrChar *content,
                                          TZrSize contentLength,
                                          SZrString *receiverName,
                                          const TZrChar *receiverText,
                                          TZrSize receiverLength,
                                          TZrSize cursorOffset,
                                          TZrChar *buffer,
                                          TZrSize bufferSize) {
    SZrSymbol *receiverSymbol;
    const SZrTypePrototypeInfo *receiverPrototype = ZR_NULL;
    TZrSize bestOffset = 0;

    if (state == ZR_NULL || analyzer == ZR_NULL || ast == ZR_NULL || receiverName == ZR_NULL ||
        receiverText == ZR_NULL || buffer == ZR_NULL || bufferSize == 0) {
        return ZR_FALSE;
    }

    buffer[0] = '\0';
    if (copy_type_text_from_reference_fact(
                analyzer,
                uri,
                content,
                contentLength,
                receiverText,
                buffer,
                bufferSize)) {
        return ZR_TRUE;
    }
    receiverSymbol = lookup_receiver_symbol_at_offset(analyzer,
                                                      uri,
                                                      content,
                                                      contentLength,
                                                      cursorOffset,
                                                      receiverName);
    if (copy_type_text_from_symbol(state, receiverSymbol, buffer, bufferSize) ||
        copy_type_text_from_type_env(state, analyzer, receiverName, buffer, bufferSize)) {
        if (receiver_type_text_is_specific(buffer)) {
            return ZR_TRUE;
        }
        buffer[0] = '\0';
    }

    find_receiver_variable_prototype_recursive(state,
                                               analyzer,
                                               ast,
                                               receiverText,
                                               receiverLength,
                                               cursorOffset,
                                               &receiverPrototype,
                                               buffer,
                                               bufferSize,
                                               &bestOffset);
    if (buffer[0] != '\0') {
        return ZR_TRUE;
    }

    if (receiverPrototype != ZR_NULL && receiverPrototype->name != ZR_NULL) {
        snprintf(buffer, bufferSize, "%s", ZrCore_String_GetNativeString(receiverPrototype->name));
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

/* 项目成员解析优先导航到名称 token，避免把整条声明范围当成可点击标识符。 */
static SZrFileRange receiver_project_member_lookup_range(SZrAstNode *declarationNode) {
    if (declarationNode == ZR_NULL) {
        return ZrParser_FileRange_Create(ZrParser_FilePosition_Create(0, 0, 0),
                                         ZrParser_FilePosition_Create(0, 0, 0),
                                         ZR_NULL);
    }

    switch (declarationNode->type) {
        case ZR_AST_FUNCTION_DECLARATION:
            return declarationNode->data.functionDeclaration.nameLocation;
        case ZR_AST_VARIABLE_DECLARATION:
            if (declarationNode->data.variableDeclaration.pattern != ZR_NULL &&
                declarationNode->data.variableDeclaration.pattern->type == ZR_AST_IDENTIFIER_LITERAL) {
                return declarationNode->data.variableDeclaration.pattern->location;
            }
            break;
        case ZR_AST_CLASS_FIELD:
            return declarationNode->data.classField.nameLocation;
        case ZR_AST_CLASS_METHOD:
            return declarationNode->data.classMethod.nameLocation;
        case ZR_AST_CLASS_PROPERTY:
            if (declarationNode->data.classProperty.modifier != ZR_NULL) {
                return receiver_project_member_lookup_range(declarationNode->data.classProperty.modifier);
            }
            break;
        case ZR_AST_PROPERTY_GET:
            return declarationNode->data.propertyGet.nameLocation;
        case ZR_AST_PROPERTY_SET:
            return declarationNode->data.propertySet.nameLocation;
        default:
            break;
    }

    return declarationNode->location;
}

/* 源码文本回退查找需确认完整标识符边界，避免命中较长名称的子串。 */
static TZrBool receiver_project_identifier_boundary(const TZrChar *content,
                                                    TZrSize contentLength,
                                                    TZrSize offset) {
    if (content == ZR_NULL || offset >= contentLength) {
        return ZR_TRUE;
    }

    return !(isalnum((unsigned char)content[offset]) || content[offset] == '_');
}

/* 某些 AST 成员没有名称专属位置，限定在声明行内恢复导航区间。 */
static TZrBool receiver_project_try_member_name_range(const TZrChar *content,
                                                      TZrSize contentLength,
                                                      SZrString *uri,
                                                      SZrAstNode *declarationNode,
                                                      SZrString *memberName,
                                                      SZrFileRange *outRange) {
    TZrNativeString memberText;
    TZrSize memberLength;
    TZrSize searchStart;
    TZrSize searchEnd;

    if (content == ZR_NULL || declarationNode == ZR_NULL || memberName == ZR_NULL || outRange == ZR_NULL) {
        return ZR_FALSE;
    }

    get_string_view(memberName, &memberText, &memberLength);
    if (memberText == ZR_NULL || memberLength == 0) {
        return ZR_FALSE;
    }

    searchStart = declarationNode->location.start.offset <= contentLength
                      ? declarationNode->location.start.offset
                      : contentLength;
    searchEnd = declarationNode->location.end.offset > searchStart &&
                        declarationNode->location.end.offset <= contentLength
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

        if (!receiver_project_identifier_boundary(content, contentLength, index == 0 ? contentLength : index - 1) ||
            !receiver_project_identifier_boundary(content, contentLength, index + memberLength)) {
            continue;
        }

        *outRange = ZrParser_FileRange_Create(
            lsp_interface_support_file_position_from_offset(content, contentLength, index),
            lsp_interface_support_file_position_from_offset(content, contentLength, index + memberLength),
            uri);
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

/* 项目成员悬停/导航统一选择声明名称范围；对缺失 AST 位置的 struct/enum 用文本回退。 */
static SZrFileRange receiver_project_member_declaration_range(SZrString *uri,
                                                              const TZrChar *content,
                                                              TZrSize contentLength,
                                                              SZrAstNode *declarationNode,
                                                              SZrString *memberName) {
    SZrFileRange range;

    if (declarationNode == ZR_NULL) {
        return ZrParser_FileRange_Create(ZrParser_FilePosition_Create(0, 0, 0),
                                         ZrParser_FilePosition_Create(0, 0, 0),
                                         ZR_NULL);
    }

    switch (declarationNode->type) {
        case ZR_AST_FUNCTION_DECLARATION:
            range = declarationNode->data.functionDeclaration.nameLocation;
            break;

        case ZR_AST_VARIABLE_DECLARATION:
            if (declarationNode->data.variableDeclaration.pattern != ZR_NULL &&
                declarationNode->data.variableDeclaration.pattern->type == ZR_AST_IDENTIFIER_LITERAL) {
                range = declarationNode->data.variableDeclaration.pattern->location;
                break;
            }
            range = declarationNode->location;
            break;

        case ZR_AST_CLASS_FIELD:
            range = declarationNode->data.classField.nameLocation;
            break;

        case ZR_AST_STRUCT_FIELD:
            if (receiver_project_try_member_name_range(content, contentLength, uri, declarationNode, memberName, &range)) {
                return range;
            }
            range = declarationNode->location;
            break;

        case ZR_AST_CLASS_METHOD:
            range = declarationNode->data.classMethod.nameLocation;
            break;

        case ZR_AST_STRUCT_METHOD:
            if (receiver_project_try_member_name_range(content, contentLength, uri, declarationNode, memberName, &range)) {
                return range;
            }
            range = declarationNode->location;
            break;

        case ZR_AST_CLASS_PROPERTY:
            if (declarationNode->data.classProperty.modifier != ZR_NULL) {
                return receiver_project_member_declaration_range(uri,
                                                                 content,
                                                                 contentLength,
                                                                 declarationNode->data.classProperty.modifier,
                                                                 memberName);
            }
            range = declarationNode->location;
            break;

        case ZR_AST_PROPERTY_GET:
            range = declarationNode->data.propertyGet.nameLocation;
            break;

        case ZR_AST_PROPERTY_SET:
            range = declarationNode->data.propertySet.nameLocation;
            break;

        case ZR_AST_ENUM_MEMBER:
            if (receiver_project_try_member_name_range(content, contentLength, uri, declarationNode, memberName, &range)) {
                return range;
            }
            range = declarationNode->location;
            break;

        default:
            range = declarationNode->location;
            break;
    }

    if (range.source == ZR_NULL) {
        range.source = uri;
    }
    return range;
}

/* 接收者类型名与当前文件 AST 声明核对，避免直接以同名外部原型替换本地类型。 */
static TZrBool receiver_project_node_declares_type(SZrAstNode *node, SZrString *typeName) {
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

        case ZR_AST_ENUM_DECLARATION:
            return node->data.enumDeclaration.name != ZR_NULL &&
                   node->data.enumDeclaration.name->name != ZR_NULL &&
                   ZrLanguageServer_Lsp_StringsEqual(node->data.enumDeclaration.name->name, typeName);

        default:
            return ZR_FALSE;
    }
}

static SZrAstNode *receiver_project_find_type_declaration_recursive(SZrAstNode *node, SZrString *typeName);

/* AST 子列表查询复用类型声明递归搜索，并保留首个命中的声明身份。 */
static SZrAstNode *receiver_project_find_type_declaration_in_array(SZrAstNodeArray *nodes, SZrString *typeName) {
    if (nodes == ZR_NULL || nodes->nodes == ZR_NULL || typeName == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < nodes->count; index++) {
        SZrAstNode *match = receiver_project_find_type_declaration_recursive(nodes->nodes[index], typeName);
        if (match != ZR_NULL) {
            return match;
        }
    }

    return ZR_NULL;
}

/* 当前文档类型声明搜索覆盖脚本、块与编译期包装；项目跨文件来源由元数据提供者补齐。 */
static SZrAstNode *receiver_project_find_type_declaration_recursive(SZrAstNode *node, SZrString *typeName) {
    if (node == ZR_NULL || typeName == ZR_NULL) {
        return ZR_NULL;
    }

    if (receiver_project_node_declares_type(node, typeName)) {
        return node;
    }

    switch (node->type) {
        case ZR_AST_SCRIPT:
            return receiver_project_find_type_declaration_in_array(node->data.script.statements, typeName);

        case ZR_AST_BLOCK:
            return receiver_project_find_type_declaration_in_array(node->data.block.body, typeName);

        case ZR_AST_COMPILE_TIME_DECLARATION:
            return receiver_project_find_type_declaration_recursive(node->data.compileTimeDeclaration.declaration,
                                                                    typeName);

        case ZR_AST_EXTERN_BLOCK:
            return receiver_project_find_type_declaration_in_array(node->data.externBlock.declarations, typeName);

        default:
            return ZR_NULL;
    }
}

/* 类型 AST 成员反查服务于源码定义位置；只有与查询名称一致的成员可向外宣称 hasDeclaration。 */
static SZrAstNode *receiver_project_find_type_member_declaration(SZrAstNode *typeDeclaration,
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

/* 编译器原型成员类别投影到元数据提供者的悬停/导航类别。 */
static EZrLspMetadataMemberKind receiver_project_member_kind(const SZrTypeMemberInfo *memberInfo) {
    if (memberInfo == ZR_NULL) {
        return ZR_LSP_METADATA_MEMBER_NONE;
    }

    switch (memberInfo->memberType) {
        case ZR_AST_CLASS_FIELD:
        case ZR_AST_STRUCT_FIELD:
        case ZR_AST_CLASS_PROPERTY:
            return ZR_LSP_METADATA_MEMBER_FIELD;
        case ZR_AST_PROPERTY_DECLARATION:
            return memberInfo->declarationNode == ZR_NULL
                       ? ZR_LSP_METADATA_MEMBER_PROPERTY
                       : ZR_LSP_METADATA_MEMBER_NONE;
        case ZR_AST_CLASS_METHOD:
        case ZR_AST_STRUCT_METHOD:
            return ZR_LSP_METADATA_MEMBER_METHOD;
        default:
            return ZR_LSP_METADATA_MEMBER_NONE;
    }
}

/* 在源码原型及继承链中找同名成员，供 AST 位置缺失时仍可建立类型与成员身份。 */
static const SZrTypeMemberInfo *find_receiver_project_member_recursive(SZrCompilerState *compilerState,
                                                                       SZrTypePrototypeInfo *prototype,
                                                                       SZrString *memberName,
                                                                       TZrUInt32 depth) {
    SZrArray membersSnapshot;
    SZrArray inheritsSnapshot;
    SZrString *prototypeName;
    SZrString *extendsTypeName;

    if (compilerState == ZR_NULL || prototype == ZR_NULL || memberName == ZR_NULL ||
        depth > ZR_LSP_MEMBER_RECURSION_MAX_DEPTH) {
        return ZR_NULL;
    }

    membersSnapshot = prototype->members;
    inheritsSnapshot = prototype->inherits;
    prototypeName = prototype->name;
    extendsTypeName = prototype->extendsTypeName;

    for (TZrSize index = 0; index < membersSnapshot.length; index++) {
        const SZrTypeMemberInfo *memberInfo =
            (const SZrTypeMemberInfo *)ZrCore_Array_Get(&membersSnapshot, index);
        if (memberInfo == ZR_NULL || memberInfo->name == ZR_NULL ||
            memberInfo->isMetaMethod ||
            receiver_project_member_kind(memberInfo) == ZR_LSP_METADATA_MEMBER_NONE) {
            continue;
        }

        if (ZrLanguageServer_Lsp_StringsEqual(memberInfo->name, memberName)) {
            return memberInfo;
        }
    }

    if (extendsTypeName != ZR_NULL) {
        SZrTypePrototypeInfo *basePrototype =
            find_compiler_type_prototype_inference(compilerState, extendsTypeName);
        const SZrTypeMemberInfo *memberInfo;

        if (basePrototype != ZR_NULL && !type_prototype_matches_name(basePrototype, prototypeName)) {
            memberInfo = find_receiver_project_member_recursive(compilerState,
                                                                basePrototype,
                                                                memberName,
                                                                depth + 1);
            if (memberInfo != ZR_NULL) {
                return memberInfo;
            }
        }
    }

    for (TZrSize index = 0; index < inheritsSnapshot.length; index++) {
        SZrString **inheritTypeNamePtr = (SZrString **)ZrCore_Array_Get(&inheritsSnapshot, index);
        SZrTypePrototypeInfo *inheritPrototype;
        const SZrTypeMemberInfo *memberInfo;

        if (inheritTypeNamePtr == ZR_NULL || *inheritTypeNamePtr == ZR_NULL) {
            continue;
        }

        inheritPrototype = find_compiler_type_prototype_inference(compilerState, *inheritTypeNamePtr);
        if (inheritPrototype == ZR_NULL || type_prototype_matches_name(inheritPrototype, prototypeName)) {
            continue;
        }

        memberInfo = find_receiver_project_member_recursive(compilerState,
                                                            inheritPrototype,
                                                            memberName,
                                                            depth + 1);
        if (memberInfo != ZR_NULL) {
            return memberInfo;
        }
    }

    return ZR_NULL;
}

/* 导入原生属性必须按语义 propertySymbolId 而非拼写匹配，防止同名成员串线。 */
static const SZrTypeMemberInfo *find_receiver_project_property_by_symbol_id_recursive(
        SZrCompilerState *compilerState,
        SZrTypePrototypeInfo *prototype,
        TZrSymbolId propertySymbolId,
        TZrUInt32 depth) {
    SZrArray membersSnapshot;
    SZrArray inheritsSnapshot;
    SZrString *prototypeName;
    SZrString *extendsTypeName;

    if (compilerState == ZR_NULL || prototype == ZR_NULL ||
        propertySymbolId == ZR_SEMANTIC_ID_INVALID ||
        depth > ZR_LSP_MEMBER_RECURSION_MAX_DEPTH) {
        return ZR_NULL;
    }

    membersSnapshot = prototype->members;
    inheritsSnapshot = prototype->inherits;
    prototypeName = prototype->name;
    extendsTypeName = prototype->extendsTypeName;
    for (TZrSize index = 0U; index < membersSnapshot.length; index++) {
        const SZrTypeMemberInfo *memberInfo =
            (const SZrTypeMemberInfo *)ZrCore_Array_Get(&membersSnapshot, index);

        if (memberInfo != ZR_NULL &&
            memberInfo->memberType == ZR_AST_PROPERTY_DECLARATION &&
            memberInfo->accessorRole == ZR_PROPERTY_ACCESSOR_ROLE_NONE &&
            memberInfo->propertySymbolId == propertySymbolId) {
            return memberInfo;
        }
    }

    if (extendsTypeName != ZR_NULL) {
        SZrTypePrototypeInfo *basePrototype =
            find_compiler_type_prototype_inference(compilerState, extendsTypeName);
        const SZrTypeMemberInfo *memberInfo;

        if (basePrototype != ZR_NULL &&
            !type_prototype_matches_name(basePrototype, prototypeName)) {
            memberInfo = find_receiver_project_property_by_symbol_id_recursive(
                    compilerState,
                    basePrototype,
                    propertySymbolId,
                    depth + 1U);
            if (memberInfo != ZR_NULL) {
                return memberInfo;
            }
        }
    }

    for (TZrSize index = 0U; index < inheritsSnapshot.length; index++) {
        SZrString **inheritTypeNamePtr =
            (SZrString **)ZrCore_Array_Get(&inheritsSnapshot, index);
        SZrTypePrototypeInfo *inheritPrototype;
        const SZrTypeMemberInfo *memberInfo;

        if (inheritTypeNamePtr == ZR_NULL || *inheritTypeNamePtr == ZR_NULL) {
            continue;
        }
        inheritPrototype = find_compiler_type_prototype_inference(
                compilerState,
                *inheritTypeNamePtr);
        if (inheritPrototype == ZR_NULL ||
            type_prototype_matches_name(inheritPrototype, prototypeName)) {
            continue;
        }
        memberInfo = find_receiver_project_property_by_symbol_id_recursive(
                compilerState,
                inheritPrototype,
                propertySymbolId,
                depth + 1U);
        if (memberInfo != ZR_NULL) {
            return memberInfo;
        }
    }
    return ZR_NULL;
}

/* 从导入链事实还原接收者的模块身份，供二进制元数据和跨项目源码声明解析。 */
static TZrBool resolve_receiver_imported_type_at_offset(
        SZrState *state,
        SZrLspContext *context,
        SZrLspProjectIndex *projectIndex,
        SZrSemanticAnalyzer *analyzer,
        SZrAstNode *ast,
        SZrString *uri,
        const TZrChar *content,
        TZrSize contentLength,
        TZrSize receiverStart,
        SZrLspSemanticImportChainHit *outHit) {
    SZrArray bindings;
    SZrFilePosition queryPosition;
    SZrFileRange queryRange;
    TZrBool resolved;

    if (outHit != ZR_NULL) {
        memset(outHit, 0, sizeof(*outHit));
    }
    if (state == ZR_NULL || context == ZR_NULL || projectIndex == ZR_NULL ||
        analyzer == ZR_NULL || ast == ZR_NULL || uri == ZR_NULL ||
        content == ZR_NULL || receiverStart >= contentLength || outHit == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrCore_Array_Init(state,
                      &bindings,
                      sizeof(SZrLspImportBinding *),
                      ZR_LSP_SMALL_ARRAY_INITIAL_CAPACITY);
    ZrLanguageServer_LspProject_CollectImportBindings(state, ast, &bindings);
    queryPosition = lsp_interface_support_file_position_from_offset(
            content,
            contentLength,
            receiverStart);
    queryRange = ZrParser_FileRange_Create(queryPosition, queryPosition, uri);
    resolved = ZrLanguageServer_LspSemanticImportChain_ResolveAtRange(
            state,
            context,
            projectIndex,
            analyzer,
            &bindings,
            queryRange,
            outHit) &&
        outHit->resolvedMember.memberKind == ZR_LSP_METADATA_MEMBER_TYPE;
    ZrLanguageServer_LspProject_FreeImportBindings(state, &bindings);
    if (!resolved) {
        memset(outHit, 0, sizeof(*outHit));
    }
    return resolved;
}

/* 成员原型已识别后填充展示类型，不能把该类型文本代替声明来源证据。 */
static void receiver_project_member_set_type_text(SZrState *state,
                                                  const SZrTypeMemberInfo *memberInfo,
                                                  SZrLspResolvedMetadataMember *outResolved) {
    const TZrChar *typeText = ZR_NULL;

    if (state == ZR_NULL || memberInfo == ZR_NULL || outResolved == ZR_NULL) {
        return;
    }

    switch (receiver_project_member_kind(memberInfo)) {
        case ZR_LSP_METADATA_MEMBER_FIELD:
        case ZR_LSP_METADATA_MEMBER_PROPERTY:
            typeText = memberInfo->fieldTypeName != ZR_NULL
                           ? ZrCore_String_GetNativeString(memberInfo->fieldTypeName)
                           : ZR_NULL;
            break;
        case ZR_LSP_METADATA_MEMBER_METHOD:
            typeText = memberInfo->returnTypeName != ZR_NULL
                           ? ZrCore_String_GetNativeString(memberInfo->returnTypeName)
                           : ZR_NULL;
            break;
        default:
            break;
    }

    if (typeText != ZR_NULL && typeText[0] != '\0') {
        outResolved->resolvedTypeText = ZrCore_String_Create(state, (TZrNativeString)typeText, strlen(typeText));
    }
}

/* 取得本地声明符号后补充精确类型文本，供悬停与签名消费者显示。 */
static void receiver_project_set_type_text_from_symbol(
        SZrState *state,
        SZrSemanticAnalyzer *analyzer,
        SZrSymbol *symbol,
        SZrLspResolvedMetadataMember *outResolved) {
    TZrChar typeBuffer[ZR_LSP_TYPE_BUFFER_LENGTH];

    if (state == ZR_NULL || analyzer == ZR_NULL || symbol == ZR_NULL ||
        outResolved == ZR_NULL ||
        outResolved->resolvedTypeText != ZR_NULL) {
        return;
    }

    if (ZrLanguageServer_Lsp_FormatSymbolCanonicalDeclarationType(
                analyzer,
                symbol,
                typeBuffer,
                sizeof(typeBuffer))) {
        outResolved->resolvedTypeText = ZrCore_String_Create(
                state,
                (TZrNativeString)typeBuffer,
                strlen(typeBuffer));
    }
}

/* 原生成员的返回/字段类型特化需要从接收者类型文本提取实参；数量受固定上限约束。 */
static TZrBool type_text_parse_generic_arguments(const TZrChar *typeText,
                                                 TZrChar arguments[ZR_LSP_NATIVE_GENERIC_ARGUMENT_MAX]
                                                                  [ZR_LSP_NATIVE_GENERIC_TEXT_MAX],
                                                 TZrSize *argumentCount) {
    const TZrChar *genericStart;
    const TZrChar *cursor;
    const TZrChar *segmentStart;
    TZrSize count = 0;
    TZrInt32 depth = 0;

    if (arguments == ZR_NULL || argumentCount == ZR_NULL) {
        return ZR_FALSE;
    }

    *argumentCount = 0;
    if (typeText == ZR_NULL) {
        return ZR_FALSE;
    }

    genericStart = strchr(typeText, '<');
    if (genericStart == ZR_NULL) {
        return ZR_TRUE;
    }

    segmentStart = genericStart + 1;
    for (cursor = genericStart + 1; *cursor != '\0'; cursor++) {
        if (*cursor == '<') {
            depth++;
            continue;
        }

        if (*cursor == '>') {
            if (depth == 0) {
                const TZrChar *trimStart = segmentStart;
                const TZrChar *trimEnd = cursor;

                while (trimStart < trimEnd && isspace((unsigned char)*trimStart)) {
                    trimStart++;
                }
                while (trimEnd > trimStart && isspace((unsigned char)trimEnd[-1])) {
                    trimEnd--;
                }

                if (trimEnd > trimStart && count < ZR_LSP_NATIVE_GENERIC_ARGUMENT_MAX) {
                    TZrSize length = (TZrSize)(trimEnd - trimStart);
                    if (length >= ZR_LSP_NATIVE_GENERIC_TEXT_MAX) {
                        length = ZR_LSP_NATIVE_GENERIC_TEXT_MAX - 1;
                    }
                    memcpy(arguments[count], trimStart, length);
                    arguments[count][length] = '\0';
                    count++;
                }
                *argumentCount = count;
                return ZR_TRUE;
            }

            depth--;
            continue;
        }

        if (*cursor == ',' && depth == 0) {
            const TZrChar *trimStart = segmentStart;
            const TZrChar *trimEnd = cursor;

            while (trimStart < trimEnd && isspace((unsigned char)*trimStart)) {
                trimStart++;
            }
            while (trimEnd > trimStart && isspace((unsigned char)trimEnd[-1])) {
                trimEnd--;
            }

            if (trimEnd > trimStart && count < ZR_LSP_NATIVE_GENERIC_ARGUMENT_MAX) {
                TZrSize length = (TZrSize)(trimEnd - trimStart);
                if (length >= ZR_LSP_NATIVE_GENERIC_TEXT_MAX) {
                    length = ZR_LSP_NATIVE_GENERIC_TEXT_MAX - 1;
                }
                memcpy(arguments[count], trimStart, length);
                arguments[count][length] = '\0';
                count++;
            }
            segmentStart = cursor + 1;
        }
    }

    return ZR_FALSE;
}

/* 悬停光标两侧的成员名扫描使用与接收者补全相同的 ASCII 标识符边界。 */
static TZrBool native_hover_is_identifier_char(TZrChar ch) {
    return (TZrBool)(isalnum((unsigned char)ch) || ch == '_');
}

/* 原生泛型描述符的展示类型按接收者实参特化，仅改变悬停文本，不改变类型系统事实。 */
static void specialize_native_type_text(const TZrChar *templateText,
                                        const ZrLibGenericParameterDescriptor *genericParameters,
                                        TZrSize genericParameterCount,
                                        TZrChar arguments[ZR_LSP_NATIVE_GENERIC_ARGUMENT_MAX]
                                                         [ZR_LSP_NATIVE_GENERIC_TEXT_MAX],
                                        TZrSize argumentCount,
                                        TZrChar *buffer,
                                        TZrSize bufferSize) {
    TZrSize used = 0;
    const TZrChar *cursor;

    if (buffer == ZR_NULL || bufferSize == 0) {
        return;
    }

    buffer[0] = '\0';
    if (templateText == ZR_NULL) {
        return;
    }

    if (genericParameterCount == 0 || argumentCount == 0 || genericParameterCount != argumentCount) {
        append_buffer_text(buffer, bufferSize, &used, templateText);
        return;
    }

    cursor = templateText;
    while (*cursor != '\0') {
        TZrBool replaced = ZR_FALSE;

        for (TZrSize index = 0; index < genericParameterCount; index++) {
            const TZrChar *parameterName = genericParameters[index].name;
            TZrSize parameterLength;
            TZrChar previousChar;
            TZrChar nextChar;

            if (parameterName == ZR_NULL) {
                continue;
            }

            parameterLength = strlen(parameterName);
            if (parameterLength == 0 || strncmp(cursor, parameterName, parameterLength) != 0) {
                continue;
            }

            previousChar = cursor == templateText ? '\0' : cursor[-1];
            nextChar = cursor[parameterLength];
            if ((previousChar != '\0' && native_hover_is_identifier_char(previousChar)) ||
                (nextChar != '\0' && native_hover_is_identifier_char(nextChar))) {
                continue;
            }

            append_buffer_text(buffer, bufferSize, &used, arguments[index]);
            cursor += parameterLength;
            replaced = ZR_TRUE;
            break;
        }

        if (!replaced) {
            append_buffer_slice(buffer, bufferSize, &used, cursor, 1);
            cursor++;
        }
    }
}

/* Where a native member is declared. ownerText is the owner as seen from the receiver, such as Base<int>. */
typedef struct SZrLspNativeMemberHit {
    const ZrLibModuleDescriptor *module;
    const ZrLibTypeDescriptor *owner;
    const ZrLibFieldDescriptor *field;
    const ZrLibMethodDescriptor *method;
    const ZrLibEnumMemberDescriptor *enumMember;
    TZrChar ownerText[ZR_LSP_TEXT_BUFFER_LENGTH];
} SZrLspNativeMemberHit;

static void specialize_native_member_type(const TZrChar *typeText,
                                          const ZrLibTypeDescriptor *owner,
                                          const TZrChar *ownerText,
                                          TZrChar *buffer,
                                          TZrSize bufferSize) {
    TZrChar arguments[ZR_LSP_NATIVE_GENERIC_ARGUMENT_MAX][ZR_LSP_NATIVE_GENERIC_TEXT_MAX];
    TZrSize count = 0;

    type_text_parse_generic_arguments(ownerText, arguments, &count);
    specialize_native_type_text(
            typeText, owner->genericParameters, owner->genericParameterCount, arguments, count, buffer, bufferSize);
}

/* An enum member has the type of its enum. */
static const TZrChar *native_member_type_name(const SZrLspNativeMemberHit *hit) {
    return hit->method != ZR_NULL ? hit->method->returnTypeName
           : hit->field != ZR_NULL ? hit->field->typeName
                                   : hit->owner->name;
}

/* The receiver's own members hide inherited ones. The class chain comes before interfaces. */
static TZrBool find_native_member(SZrState *state,
                                  SZrLspProjectIndex *projectIndex,
                                  const ZrLibModuleDescriptor *module,
                                  const ZrLibTypeDescriptor *type,
                                  const TZrChar *memberName,
                                  TZrSize depth,
                                  SZrLspNativeMemberHit *hit) {
    TZrChar receiverText[ZR_LSP_TEXT_BUFFER_LENGTH];

    if (module == ZR_NULL || type == ZR_NULL || memberName == ZR_NULL || depth > ZR_LSP_MEMBER_RECURSION_MAX_DEPTH) {
        return ZR_FALSE;
    }
    hit->module = module;
    hit->owner = type;
    for (TZrSize index = 0; index < type->methodCount; index++) {
        if (type->methods[index].name != ZR_NULL && strcmp(type->methods[index].name, memberName) == 0) {
            hit->method = &type->methods[index];
            return ZR_TRUE;
        }
    }
    for (TZrSize index = 0; index < type->fieldCount; index++) {
        if (type->fields[index].name != ZR_NULL && strcmp(type->fields[index].name, memberName) == 0) {
            hit->field = &type->fields[index];
            return ZR_TRUE;
        }
    }
    for (TZrSize index = 0; index < type->enumMemberCount; index++) {
        if (type->enumMembers[index].name != ZR_NULL && strcmp(type->enumMembers[index].name, memberName) == 0) {
            hit->enumMember = &type->enumMembers[index];
            return ZR_TRUE;
        }
    }

    snprintf(receiverText, sizeof(receiverText), "%s", hit->ownerText);
    for (TZrSize index = 0; index <= type->implementsTypeCount; index++) {
        const TZrChar *baseText = index == 0 ? type->extendsTypeName : type->implementsTypeNames[index - 1];
        const ZrLibModuleDescriptor *baseModule = ZR_NULL;
        const ZrLibTypeDescriptor *base =
                baseText != ZR_NULL ? find_native_base_type(state, projectIndex, module, baseText, &baseModule)
                                    : ZR_NULL;

        if (base == ZR_NULL || base == type) {
            continue;
        }
        specialize_native_member_type(baseText, type, receiverText, hit->ownerText, sizeof(hit->ownerText));
        if (find_native_member(state, projectIndex, baseModule, base, memberName, depth + 1, hit)) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

/* AST 接收者链只在光标处于成员 token 范围内时作为精确事实查询入口。 */
static TZrBool receiver_range_contains_offset(SZrFileRange range, TZrSize offset) {
    if (range.start.offset > 0 && range.end.offset > 0) {
        return range.start.offset <= offset && offset <= range.end.offset;
    }

    return ZR_FALSE;
}

/* 临时 AST 只借用原节点及其成员数组前缀，让类型推断看到成员访问前的接收者。 */
static TZrBool receiver_build_primary_prefix(SZrAstNode *primaryNode,
                                             TZrSize prefixMemberCount,
                                             SZrAstNode *tempNode,
                                             SZrPrimaryExpression *tempPrimary,
                                             SZrAstNodeArray *tempMembers) {
    SZrPrimaryExpression *originalPrimary;

    if (primaryNode == ZR_NULL ||
        primaryNode->type != ZR_AST_PRIMARY_EXPRESSION ||
        tempNode == ZR_NULL ||
        tempPrimary == ZR_NULL ||
        tempMembers == ZR_NULL) {
        return ZR_FALSE;
    }

    originalPrimary = &primaryNode->data.primaryExpression;
    memset(tempNode, 0, sizeof(*tempNode));
    memset(tempPrimary, 0, sizeof(*tempPrimary));
    memset(tempMembers, 0, sizeof(*tempMembers));

    tempNode->type = ZR_AST_PRIMARY_EXPRESSION;
    tempNode->location = primaryNode->location;
    tempNode->data.primaryExpression = *tempPrimary;
    tempNode->data.primaryExpression.property = originalPrimary->property;

    if (prefixMemberCount > 0 && originalPrimary->members != ZR_NULL) {
        tempMembers->nodes = originalPrimary->members->nodes;
        tempMembers->count = prefixMemberCount;
        tempMembers->capacity = prefixMemberCount;
        tempNode->data.primaryExpression.members = tempMembers;
    } else {
        tempNode->data.primaryExpression.members = ZR_NULL;
    }

    return ZR_TRUE;
}

/* 在 AST 中定位光标所指成员及前缀位置；精确表达式类型查询依赖这一上下文。 */
static TZrBool find_receiver_member_context_recursive(SZrAstNode *node,
                                                      TZrSize cursorOffset,
                                                      SZrAstNode **outPrimaryNode,
                                                      TZrSize *outMemberIndex,
                                                      SZrString **outMemberName) {
    if (node == ZR_NULL || outPrimaryNode == ZR_NULL || outMemberIndex == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (node->type) {
        case ZR_AST_SCRIPT:
            if (node->data.script.statements != ZR_NULL) {
                for (TZrSize index = 0; index < node->data.script.statements->count; index++) {
                    if (find_receiver_member_context_recursive(node->data.script.statements->nodes[index],
                                                               cursorOffset,
                                                               outPrimaryNode,
                                                               outMemberIndex,
                                                               outMemberName)) {
                        return ZR_TRUE;
                    }
                }
            }
            return ZR_FALSE;

        case ZR_AST_BLOCK:
            if (node->data.block.body != ZR_NULL) {
                for (TZrSize index = 0; index < node->data.block.body->count; index++) {
                    if (find_receiver_member_context_recursive(node->data.block.body->nodes[index],
                                                               cursorOffset,
                                                               outPrimaryNode,
                                                               outMemberIndex,
                                                               outMemberName)) {
                        return ZR_TRUE;
                    }
                }
            }
            return ZR_FALSE;

        case ZR_AST_FUNCTION_DECLARATION:
            return find_receiver_member_context_recursive(node->data.functionDeclaration.body,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName);

        case ZR_AST_COMPILE_TIME_DECLARATION:
            return find_receiver_member_context_recursive(node->data.compileTimeDeclaration.declaration,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName);

        case ZR_AST_CLASS_DECLARATION:
            if (node->data.classDeclaration.members != ZR_NULL) {
                for (TZrSize index = 0; index < node->data.classDeclaration.members->count; index++) {
                    if (find_receiver_member_context_recursive(node->data.classDeclaration.members->nodes[index],
                                                               cursorOffset,
                                                               outPrimaryNode,
                                                               outMemberIndex,
                                                               outMemberName)) {
                        return ZR_TRUE;
                    }
                }
            }
            return ZR_FALSE;

        case ZR_AST_STRUCT_DECLARATION:
            if (node->data.structDeclaration.members != ZR_NULL) {
                for (TZrSize index = 0; index < node->data.structDeclaration.members->count; index++) {
                    if (find_receiver_member_context_recursive(node->data.structDeclaration.members->nodes[index],
                                                               cursorOffset,
                                                               outPrimaryNode,
                                                               outMemberIndex,
                                                               outMemberName)) {
                        return ZR_TRUE;
                    }
                }
            }
            return ZR_FALSE;

        case ZR_AST_CLASS_METHOD:
            return find_receiver_member_context_recursive(node->data.classMethod.body,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName);

        case ZR_AST_CLASS_META_FUNCTION:
            return find_receiver_member_context_recursive(node->data.classMetaFunction.body,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName);

        case ZR_AST_STRUCT_METHOD:
            return find_receiver_member_context_recursive(node->data.structMethod.body,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName);

        case ZR_AST_STRUCT_META_FUNCTION:
            return find_receiver_member_context_recursive(node->data.structMetaFunction.body,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName);

        case ZR_AST_CLASS_PROPERTY:
            return find_receiver_member_context_recursive(node->data.classProperty.modifier,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName);

        case ZR_AST_PROPERTY_GET:
            return find_receiver_member_context_recursive(node->data.propertyGet.body,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName);

        case ZR_AST_PROPERTY_SET:
            return find_receiver_member_context_recursive(node->data.propertySet.body,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName);

        case ZR_AST_VARIABLE_DECLARATION:
            return find_receiver_member_context_recursive(node->data.variableDeclaration.value,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName);

        case ZR_AST_RETURN_STATEMENT:
            return find_receiver_member_context_recursive(node->data.returnStatement.expr,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName);

        case ZR_AST_EXPRESSION_STATEMENT:
            return find_receiver_member_context_recursive(node->data.expressionStatement.expr,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName);

        case ZR_AST_ASSIGNMENT_EXPRESSION:
            return find_receiver_member_context_recursive(node->data.assignmentExpression.left,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName) ||
                   find_receiver_member_context_recursive(node->data.assignmentExpression.right,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName);

        case ZR_AST_BINARY_EXPRESSION:
            return find_receiver_member_context_recursive(node->data.binaryExpression.left,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName) ||
                   find_receiver_member_context_recursive(node->data.binaryExpression.right,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName);

        case ZR_AST_UNARY_EXPRESSION:
            return find_receiver_member_context_recursive(node->data.unaryExpression.argument,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName);

        case ZR_AST_FUNCTION_CALL:
            if (node->data.functionCall.args != ZR_NULL) {
                for (TZrSize index = 0; index < node->data.functionCall.args->count; index++) {
                    if (find_receiver_member_context_recursive(node->data.functionCall.args->nodes[index],
                                                               cursorOffset,
                                                               outPrimaryNode,
                                                               outMemberIndex,
                                                               outMemberName)) {
                        return ZR_TRUE;
                    }
                }
            }
            return ZR_FALSE;

        case ZR_AST_CONSTRUCT_EXPRESSION:
            if (find_receiver_member_context_recursive(node->data.constructExpression.target,
                                                       cursorOffset,
                                                       outPrimaryNode,
                                                       outMemberIndex,
                                                       outMemberName)) {
                return ZR_TRUE;
            }
            if (node->data.constructExpression.args != ZR_NULL) {
                for (TZrSize index = 0; index < node->data.constructExpression.args->count; index++) {
                    if (find_receiver_member_context_recursive(node->data.constructExpression.args->nodes[index],
                                                               cursorOffset,
                                                               outPrimaryNode,
                                                               outMemberIndex,
                                                               outMemberName)) {
                        return ZR_TRUE;
                    }
                }
            }
            return ZR_FALSE;

        case ZR_AST_LAMBDA_EXPRESSION:
            return find_receiver_member_context_recursive(node->data.lambdaExpression.block,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName);

        case ZR_AST_PRIMARY_EXPRESSION:
            if (node->data.primaryExpression.property != ZR_NULL &&
                find_receiver_member_context_recursive(node->data.primaryExpression.property,
                                                       cursorOffset,
                                                       outPrimaryNode,
                                                       outMemberIndex,
                                                       outMemberName)) {
                return ZR_TRUE;
            }

            if (node->data.primaryExpression.members != ZR_NULL) {
                for (TZrSize index = 0; index < node->data.primaryExpression.members->count; index++) {
                    SZrAstNode *memberNode = node->data.primaryExpression.members->nodes[index];

                    if (memberNode != ZR_NULL &&
                        memberNode->type == ZR_AST_MEMBER_EXPRESSION &&
                        memberNode->data.memberExpression.property != ZR_NULL &&
                        memberNode->data.memberExpression.property->type == ZR_AST_IDENTIFIER_LITERAL &&
                        receiver_range_contains_offset(memberNode->data.memberExpression.property->location,
                                                      cursorOffset)) {
                        *outPrimaryNode = node;
                        *outMemberIndex = index;
                        if (outMemberName != ZR_NULL) {
                            *outMemberName = memberNode->data.memberExpression.property->data.identifier.name;
                        }
                        return ZR_TRUE;
                    }

                    if (find_receiver_member_context_recursive(memberNode,
                                                               cursorOffset,
                                                               outPrimaryNode,
                                                               outMemberIndex,
                                                               outMemberName)) {
                        return ZR_TRUE;
                    }
                }
            }
            return ZR_FALSE;

        case ZR_AST_MEMBER_EXPRESSION:
            return find_receiver_member_context_recursive(node->data.memberExpression.property,
                                                          cursorOffset,
                                                          outPrimaryNode,
                                                          outMemberIndex,
                                                          outMemberName);

        default:
            return ZR_FALSE;
    }
}

/* 成员链或非标识符接收者要求精确表达式事实；调用者收到该要求后应关闭猜测性回退。 */
static TZrBool copy_receiver_type_text_from_expression_fact(
        SZrSemanticAnalyzer *analyzer,
        SZrAstNode *ast,
        TZrSize cursorOffset,
        TZrChar *buffer,
        TZrSize bufferSize,
        TZrBool *outRequiresExactFact) {
    SZrAstNode *primaryNode = ZR_NULL;
    SZrAstNode *receiverNode = ZR_NULL;
    TZrSize memberIndex = 0u;

    if (outRequiresExactFact != ZR_NULL) {
        *outRequiresExactFact = ZR_FALSE;
    }
    if (analyzer == ZR_NULL || analyzer->semanticContext == ZR_NULL ||
        ast == ZR_NULL || buffer == ZR_NULL || bufferSize == 0u) {
        return ZR_FALSE;
    }

    buffer[0] = '\0';
    if (!find_receiver_member_context_recursive(ast,
                                                cursorOffset,
                                                &primaryNode,
                                                &memberIndex,
                                                ZR_NULL) ||
        primaryNode == ZR_NULL || primaryNode->type != ZR_AST_PRIMARY_EXPRESSION) {
        return ZR_FALSE;
    }

    if (memberIndex == 0u) {
        receiverNode = primaryNode->data.primaryExpression.property;
    } else if (primaryNode->data.primaryExpression.members != ZR_NULL &&
               memberIndex <= primaryNode->data.primaryExpression.members->count) {
        receiverNode = primaryNode->data.primaryExpression.members->nodes[memberIndex - 1u];
    }
    if (receiverNode == ZR_NULL) {
        return ZR_FALSE;
    }
    if (outRequiresExactFact != ZR_NULL &&
        (memberIndex > 0u || receiverNode->type != ZR_AST_IDENTIFIER_LITERAL)) {
        *outRequiresExactFact = ZR_TRUE;
    }

    return ZrLanguageServer_Lsp_FormatExactExpressionType(
                   analyzer, receiverNode, buffer, bufferSize) &&
                   receiver_type_text_is_specific(buffer);
}

/* 项目成员解析在精确事实缺失后可借临时 AST 推断接收者前缀；临时节点与推断结果本地释放。 */
static TZrBool try_infer_receiver_type_text_from_ast(SZrState *state,
                                                     SZrSemanticAnalyzer *analyzer,
                                                     SZrAstNode *ast,
                                                     TZrSize cursorOffset,
                                                     TZrChar *buffer,
                                                     TZrSize bufferSize) {
    SZrAstNode *primaryNode = ZR_NULL;
    TZrSize memberIndex = 0;
    SZrAstNode *tempNode;
    SZrPrimaryExpression tempPrimary;
    SZrAstNodeArray tempMembers;
    SZrInferredType receiverType;
    const TZrChar *typeText;
    TZrChar typeBuffer[ZR_LSP_TEXT_BUFFER_LENGTH];

    if (state == ZR_NULL || analyzer == ZR_NULL || ast == ZR_NULL || buffer == ZR_NULL || bufferSize == 0) {
        return ZR_FALSE;
    }

    buffer[0] = '\0';
    if (!find_receiver_member_context_recursive(ast, cursorOffset, &primaryNode, &memberIndex, ZR_NULL)) {
        return ZR_FALSE;
    }

    tempNode = (SZrAstNode *)ZrCore_Memory_RawMalloc(state->global, sizeof(SZrAstNode));
    if (tempNode == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(state, &receiverType, ZR_VALUE_TYPE_OBJECT);
    memset(&tempPrimary, 0, sizeof(tempPrimary));
    memset(&tempMembers, 0, sizeof(tempMembers));
    if (!receiver_build_primary_prefix(primaryNode, memberIndex, tempNode, &tempPrimary, &tempMembers) ||
        analyzer->compilerState == ZR_NULL ||
        !ZrParser_ExpressionType_Infer(analyzer->compilerState, tempNode, &receiverType)) {
        ZrParser_InferredType_Free(state, &receiverType);
        ZrCore_Memory_RawFree(state->global, tempNode, sizeof(SZrAstNode));
        return ZR_FALSE;
    }

    typeText = ZrParser_TypeNameString_Get(state, &receiverType, typeBuffer, sizeof(typeBuffer));
    if (typeText != ZR_NULL && typeText[0] != '\0') {
        snprintf(buffer, bufferSize, "%s", typeText);
    }

    ZrParser_InferredType_Free(state, &receiverType);
    ZrCore_Memory_RawFree(state->global, tempNode, sizeof(SZrAstNode));
    return buffer[0] != '\0';
}

typedef enum EZrLspNativeReceiverKind {
    ZR_LSP_NATIVE_RECEIVER_VALUE,
    ZR_LSP_NATIVE_RECEIVER_TYPE,
    ZR_LSP_NATIVE_RECEIVER_MODULE
} EZrLspNativeReceiverKind;

typedef struct SZrLspNativeReceiver {
    EZrLspNativeReceiverKind kind;
    const ZrLibModuleDescriptor *module;
    const ZrLibTypeDescriptor *type;
    TZrChar typeText[ZR_LSP_TEXT_BUFFER_LENGTH];
} SZrLspNativeReceiver;

typedef struct SZrLspNativeReceiverQuery {
    SZrState *state;
    SZrLspProjectIndex *projectIndex;
    SZrSemanticAnalyzer *analyzer;
    SZrString *uri;
    SZrAstNode *ast;
    const TZrChar *content;
    TZrSize contentLength;
} SZrLspNativeReceiverQuery;

/* Strings and comments may hold a parenthesis; refusing them is safer than guessing where the call starts. */
static TZrBool native_receiver_call_start(const TZrChar *content, TZrSize end, TZrSize *outStart) {
    TZrSize depth = 0;

    while (end > 0) {
        TZrChar ch = content[--end];
        if (ch == '"' || ch == '\'' || ch == '`' || ch == ';' || ch == '{' || ch == '}') {
            return ZR_FALSE;
        }
        depth += ch == ')';
        if (ch == '(' && --depth == 0) {
            *outStart = end;
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

/* An alias counts only while no nearer declaration hides it. */
static const ZrLibModuleDescriptor *native_receiver_imported_module(const SZrLspNativeReceiverQuery *query,
                                                                    SZrString *name,
                                                                    TZrSize offset) {
    SZrSymbol *symbol = lookup_receiver_symbol_at_offset(
            query->analyzer, query->uri, query->content, query->contentLength, offset, name);
    const ZrLibModuleDescriptor *module = ZR_NULL;
    SZrLspImportBinding *binding;
    SZrArray bindings;

    ZrCore_Array_Init(
            query->state, &bindings, sizeof(SZrLspImportBinding *), ZR_LSP_SMALL_ARRAY_INITIAL_CAPACITY);
    ZrLanguageServer_LspProject_CollectImportBindings(query->state, query->ast, &bindings);
    binding = ZrLanguageServer_LspProject_FindImportBindingByAlias(&bindings, name);
    if (binding != ZR_NULL && binding->moduleName != ZR_NULL &&
        (symbol == ZR_NULL ||
         symbol->selectionRange.start.offset == binding->aliasLocation.start.offset)) {
        module = ZrLanguageServer_LspModuleMetadata_ResolveNativeModuleDescriptor(
                query->state, query->projectIndex, ZrCore_String_GetNativeString(binding->moduleName), ZR_NULL);
    }
    ZrLanguageServer_LspProject_FreeImportBindings(query->state, &bindings);
    return module;
}

/* Member types are written relative to the module that declares them. */
static TZrBool native_receiver_set_value(const SZrLspNativeReceiverQuery *query,
                                         const ZrLibModuleDescriptor *declaringModule,
                                         SZrLspNativeReceiver *receiver) {
    receiver->kind = ZR_LSP_NATIVE_RECEIVER_VALUE;
    receiver->type = declaringModule != ZR_NULL ? find_native_base_type(query->state,
                                                                        query->projectIndex,
                                                                        declaringModule,
                                                                        receiver->typeText,
                                                                        &receiver->module)
                                                : ZR_NULL;
    if (receiver->type == ZR_NULL) {
        receiver->type = find_native_type_descriptor_across_modules(query->state,
                                                                    query->projectIndex,
                                                                    query->analyzer,
                                                                    query->ast,
                                                                    receiver->typeText,
                                                                    &receiver->module);
    }
    return receiver->type != ZR_NULL;
}

static TZrBool native_receiver_step_module(const SZrLspNativeReceiverQuery *query,
                                           const TZrChar *name,
                                           TZrBool isCall,
                                           SZrLspNativeReceiver *receiver) {
    const ZrLibModuleDescriptor *module = receiver->module;

    for (TZrSize index = 0; isCall && index < module->functionCount; index++) {
        if (module->functions[index].name != ZR_NULL && strcmp(module->functions[index].name, name) == 0) {
            if (module->functions[index].returnTypeName == ZR_NULL) {
                return ZR_FALSE;
            }
            snprintf(receiver->typeText, sizeof(receiver->typeText), "%s", module->functions[index].returnTypeName);
            return native_receiver_set_value(query, module, receiver);
        }
    }
    if (isCall) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0; index < module->typeCount; index++) {
        if (module->types[index].name != ZR_NULL && strcmp(module->types[index].name, name) == 0) {
            receiver->kind = ZR_LSP_NATIVE_RECEIVER_TYPE;
            receiver->type = &module->types[index];
            snprintf(receiver->typeText, sizeof(receiver->typeText), "%s", name);
            return ZR_TRUE;
        }
    }
    for (TZrSize index = 0; index < module->constantCount; index++) {
        if (module->constants[index].name != ZR_NULL && module->constants[index].typeName != ZR_NULL &&
            strcmp(module->constants[index].name, name) == 0) {
            snprintf(receiver->typeText, sizeof(receiver->typeText), "%s", module->constants[index].typeName);
            return native_receiver_set_value(query, module, receiver);
        }
    }
    for (TZrSize index = 0; index < module->moduleLinkCount; index++) {
        if (module->moduleLinks[index].name != ZR_NULL && module->moduleLinks[index].moduleName != ZR_NULL &&
            strcmp(module->moduleLinks[index].name, name) == 0) {
            receiver->module = ZrLanguageServer_LspModuleMetadata_ResolveNativeModuleDescriptor(
                    query->state, query->projectIndex, module->moduleLinks[index].moduleName, ZR_NULL);
            return receiver->module != ZR_NULL;
        }
    }
    return ZR_FALSE;
}

/* Types the text that ends at `end`, such as graph.cameras().first(). It reads the text rather than the syntax
 * tree because the tree is from before the edit while a chain is being typed. */
static TZrBool resolve_native_receiver_text(const SZrLspNativeReceiverQuery *query,
                                            TZrSize end,
                                            TZrSize depth,
                                            SZrLspNativeReceiver *receiver) {
    TZrChar name[ZR_LSP_TYPE_BUFFER_LENGTH];
    TZrSize start;
    TZrBool isCall;
    SZrLspNativeMemberHit hit;

    if (depth > ZR_LSP_MEMBER_RECURSION_MAX_DEPTH || end == 0) {
        return ZR_FALSE;
    }
    isCall = query->content[end - 1] == ')';
    if (isCall && !native_receiver_call_start(query->content, end, &end)) {
        return ZR_FALSE;
    }
    start = end;
    while (start > 0 && native_hover_is_identifier_char(query->content[start - 1])) {
        start--;
    }
    if (start == end || end - start >= sizeof(name)) {
        return ZR_FALSE;
    }
    memcpy(name, query->content + start, end - start);
    name[end - start] = '\0';

    if (start == 0 || query->content[start - 1] != '.') {
        SZrString *head = isCall ? ZR_NULL : ZrCore_String_Create(query->state, name, end - start);
        if (head == ZR_NULL) {
            return ZR_FALSE;
        }
        receiver->module = native_receiver_imported_module(query, head, start);
        if (receiver->module != ZR_NULL) {
            receiver->kind = ZR_LSP_NATIVE_RECEIVER_MODULE;
            return ZR_TRUE;
        }
        /* Look the name up first. While typing, the facts at this offset can belong to another expression. */
        if (copy_type_text_from_symbol(query->state,
                                       lookup_receiver_symbol_at_offset(query->analyzer,
                                                                        query->uri,
                                                                        query->content,
                                                                        query->contentLength,
                                                                        start,
                                                                        head),
                                       receiver->typeText,
                                       sizeof(receiver->typeText)) &&
            native_receiver_set_value(query, ZR_NULL, receiver)) {
            return ZR_TRUE;
        }
        return resolve_receiver_type_text(query->state,
                                          query->analyzer,
                                          query->uri,
                                          query->ast,
                                          query->content,
                                          query->contentLength,
                                          head,
                                          query->content + start,
                                          end - start,
                                          start,
                                          receiver->typeText,
                                          sizeof(receiver->typeText)) &&
               native_receiver_set_value(query, ZR_NULL, receiver);
    }

    if (!resolve_native_receiver_text(query, start - 1, depth + 1, receiver)) {
        return ZR_FALSE;
    }
    if (receiver->kind == ZR_LSP_NATIVE_RECEIVER_MODULE) {
        return native_receiver_step_module(query, name, isCall, receiver);
    }
    memset(&hit, 0, sizeof(hit));
    snprintf(hit.ownerText, sizeof(hit.ownerText), "%s", receiver->typeText);
    if (!find_native_member(query->state, query->projectIndex, receiver->module, receiver->type, name, 0, &hit) ||
        (hit.method != ZR_NULL) != isCall) {
        return ZR_FALSE;
    }
    specialize_native_member_type(native_member_type_name(&hit),
                                  hit.owner,
                                  hit.ownerText,
                                  receiver->typeText,
                                  sizeof(receiver->typeText));
    return native_receiver_set_value(query, hit.module, receiver);
}

/* Types a receiver of a host description. The compiler issues no facts for unfinished or chained access to such
 * types. Compiled native types do have facts, and must stay unresolved when a fact is missing. */
static TZrBool resolve_host_receiver(const SZrLspNativeReceiverQuery *query,
                                     TZrSize dotOffset,
                                     SZrLspNativeReceiver *receiver) {
    memset(receiver, 0, sizeof(*receiver));
    return resolve_native_receiver_text(query, dotOffset, 0, receiver) &&
           receiver->kind != ZR_LSP_NATIVE_RECEIVER_MODULE && receiver->module->isContractOnly;
}

/* 点号前不是简单标识符且无精确事实时，阻止全局补全混入无关成员。 */
TZrBool ZrLanguageServer_Lsp_ShouldFailClosedReceiverCompletion(
        SZrState *state,
        SZrLspProjectIndex *projectIndex,
        SZrString *uri,
        SZrSemanticAnalyzer *analyzer,
        SZrAstNode *ast,
        const TZrChar *content,
        TZrSize contentLength,
        TZrSize cursorOffset) {
    TZrSize memberDotOffset;
    TZrSize receiverStart;
    SZrLspNativeReceiverQuery query = {state, projectIndex, analyzer, uri, ast, content, contentLength};
    SZrLspNativeReceiver receiver;
    TZrChar receiverTypeName[ZR_LSP_TEXT_BUFFER_LENGTH];

    if (analyzer == ZR_NULL || ast == ZR_NULL || content == ZR_NULL ||
        cursorOffset > contentLength) {
        return ZR_FALSE;
    }
    if (cursorOffset < contentLength && content[cursorOffset] == '.') {
        memberDotOffset = cursorOffset;
    } else if (cursorOffset > 0u && content[cursorOffset - 1u] == '.') {
        memberDotOffset = cursorOffset - 1u;
    } else {
        return ZR_FALSE;
    }

    receiverStart = memberDotOffset;
    while (receiverStart > 0u) {
        TZrChar ch = content[receiverStart - 1u];
        if (!isalnum((unsigned char)ch) && ch != '_') {
            break;
        }
        receiverStart--;
    }
    if (receiverStart != memberDotOffset) {
        return ZR_FALSE;
    }

    return !copy_receiver_type_text_from_expression_fact(analyzer,
                                                          ast,
                                                          cursorOffset,
                                                          receiverTypeName,
                                                          sizeof(receiverTypeName),
                                                          ZR_NULL) &&
           !resolve_host_receiver(&query, memberDotOffset, &receiver);
}

/* 语义查询的原生成员回退：由接收者精确类型锁定模块描述符，并返回带声明来源的成员身份。 */
TZrBool ZrLanguageServer_Lsp_TryResolveReceiverNativeMember(SZrState *state,
                                                            SZrLspContext *context,
                                                            SZrLspProjectIndex *projectIndex,
                                                            SZrSemanticAnalyzer *analyzer,
                                                            SZrString *uri,
                                                            SZrAstNode *ast,
                                                            const TZrChar *content,
                                                            TZrSize contentLength,
                                                            TZrSize cursorOffset,
                                                            SZrLspResolvedMetadataMember *outResolved) {
    TZrSize memberStart;
    TZrSize memberEnd;
    TZrSize receiverStart;
    TZrSize receiverEnd;
    TZrChar memberName[ZR_LSP_TYPE_BUFFER_LENGTH];
    TZrChar receiverNameText[ZR_LSP_TYPE_BUFFER_LENGTH];
    TZrChar receiverTypeText[ZR_LSP_TEXT_BUFFER_LENGTH];
    const ZrLibModuleDescriptor *module = ZR_NULL;
    const ZrLibTypeDescriptor *typeDescriptor = ZR_NULL;
    SZrLspNativeReceiverQuery query = {state, projectIndex, analyzer, uri, ast, content, contentLength};
    SZrLspNativeReceiver receiver;
    TZrBool receiverResolved;
    SZrLspNativeMemberHit hit;
    SZrString *receiverName;
    TZrChar specializedType[ZR_LSP_TEXT_BUFFER_LENGTH];
    EZrLspImportedModuleSourceKind sourceKind = ZR_LSP_IMPORTED_MODULE_SOURCE_UNRESOLVED;
    SZrLspMetadataProvider provider;
    TZrBool receiverRequiresExactFact = ZR_FALSE;

    if (state == ZR_NULL || analyzer == ZR_NULL || ast == ZR_NULL || content == ZR_NULL ||
        cursorOffset >= contentLength || outResolved == ZR_NULL) {
        return ZR_FALSE;
    }

    memset(outResolved, 0, sizeof(*outResolved));

    memberStart = cursorOffset;
    while (memberStart > 0 && native_hover_is_identifier_char(content[memberStart - 1])) {
        memberStart--;
    }
    memberEnd = cursorOffset;
    while (memberEnd < contentLength && native_hover_is_identifier_char(content[memberEnd])) {
        memberEnd++;
    }
    if (memberEnd <= memberStart || memberStart == 0 || content[memberStart - 1] != '.') {
        return ZR_FALSE;
    }

    receiverEnd = memberStart - 1;
    receiverStart = receiverEnd;
    while (receiverStart > 0 && native_hover_is_identifier_char(content[receiverStart - 1])) {
        receiverStart--;
    }
    if (memberEnd - memberStart >= sizeof(memberName)) {
        return ZR_FALSE;
    }

    memcpy(memberName, content + memberStart, memberEnd - memberStart);
    memberName[memberEnd - memberStart] = '\0';

    receiverTypeText[0] = '\0';
    receiverResolved = resolve_host_receiver(&query, receiverEnd, &receiver);
    if (receiverResolved) {
        snprintf(receiverTypeText, sizeof(receiverTypeText), "%s", receiver.typeText);
    } else if (!copy_receiver_type_text_from_expression_fact(analyzer,
                                                             ast,
                                                             cursorOffset,
                                                             receiverTypeText,
                                                             sizeof(receiverTypeText),
                                                             &receiverRequiresExactFact) &&
               (receiverRequiresExactFact || receiverEnd <= receiverStart ||
                receiverEnd - receiverStart >= sizeof(receiverNameText))) {
        return ZR_FALSE;
    }
    if (!receiver_type_text_is_specific(receiverTypeText)) {
        receiverTypeText[0] = '\0';
    }

    if (receiverTypeText[0] == '\0') {
        if (receiverEnd <= receiverStart || receiverEnd - receiverStart >= sizeof(receiverNameText)) {
            return ZR_FALSE;
        }
        memcpy(receiverNameText, content + receiverStart, receiverEnd - receiverStart);
        receiverNameText[receiverEnd - receiverStart] = '\0';

        receiverName = ZrCore_String_Create(state,
                                            (TZrNativeString)receiverNameText,
                                            strlen(receiverNameText));
        if (receiverName == ZR_NULL ||
            !resolve_receiver_type_text(state,
                                        analyzer,
                                        uri,
                                        ast,
                                        content,
                                        contentLength,
                                        receiverName,
                                        receiverNameText,
                                        strlen(receiverNameText),
                                        cursorOffset,
                                        receiverTypeText,
                                        sizeof(receiverTypeText))) {
            return ZR_FALSE;
        }
    }

    if (receiverResolved) {
        module = receiver.module;
        typeDescriptor = receiver.type;
    } else {
        typeDescriptor = find_native_type_descriptor_across_modules(
                state, projectIndex, analyzer, ast, receiverTypeText, &module);
    }
    memset(&hit, 0, sizeof(hit));
    snprintf(hit.ownerText, sizeof(hit.ownerText), "%s", receiverTypeText);
    if (typeDescriptor == ZR_NULL ||
        !find_native_member(state, projectIndex, module, typeDescriptor, memberName, 0, &hit)) {
        return ZR_FALSE;
    }

    module = hit.module;
    if (module->moduleName != ZR_NULL) {
        outResolved->module.moduleName =
            ZrCore_String_Create(state, (TZrNativeString)module->moduleName, strlen(module->moduleName));
        ZrLanguageServer_LspModuleMetadata_ResolveNativeModuleDescriptor(
                state, projectIndex, module->moduleName, &sourceKind);
        outResolved->module.nativeDescriptor = module;
    }
    outResolved->module.sourceKind = sourceKind;
    outResolved->memberName = ZrCore_String_Create(state, (TZrNativeString)memberName, strlen(memberName));
    outResolved->ownerTypeName =
        ZrCore_String_Create(state, (TZrNativeString)receiverTypeText, strlen(receiverTypeText));
    outResolved->ownerTypeDescriptor = hit.owner;
    outResolved->typeDescriptor = typeDescriptor;
    outResolved->memberKind = hit.method != ZR_NULL ? ZR_LSP_METADATA_MEMBER_METHOD : ZR_LSP_METADATA_MEMBER_FIELD;
    outResolved->methodDescriptor = hit.method;
    outResolved->fieldDescriptor = hit.field;
    outResolved->enumMemberDescriptor = hit.enumMember;
    specialize_native_member_type(native_member_type_name(&hit),
                                  hit.owner,
                                  hit.ownerText,
                                  specializedType,
                                  sizeof(specializedType));
    if (specializedType[0] != '\0') {
        outResolved->resolvedTypeText =
            ZrCore_String_Create(state, (TZrNativeString)specializedType, strlen(specializedType));
    }
    ZrLanguageServer_LspMetadataProvider_Init(&provider, state, context);
    ZrLanguageServer_LspMetadataProvider_ResolveNativeTypeMemberDeclaration(&provider, projectIndex, outResolved);
    return outResolved->memberName != ZR_NULL;
}

/* 语义查询优先解析源码项目成员；只有成员类别可确定时才交付悬停/导航消费者。 */
TZrBool ZrLanguageServer_Lsp_TryResolveReceiverProjectMember(SZrState *state,
                                                             SZrLspContext *context,
                                                             SZrLspProjectIndex *projectIndex,
                                                             SZrSemanticAnalyzer *analyzer,
                                                             SZrString *uri,
                                                             SZrAstNode *ast,
                                                             const TZrChar *content,
                                                             TZrSize contentLength,
                                                             TZrSize cursorOffset,
                                                             SZrLspResolvedMetadataMember *outResolved) {
    TZrSize memberStart;
    TZrSize memberEnd;
    TZrSize receiverStart;
    TZrSize receiverEnd;
    TZrChar receiverTypeText[ZR_LSP_TEXT_BUFFER_LENGTH];
    TZrChar receiverNameText[ZR_LSP_TYPE_BUFFER_LENGTH];
    SZrString *receiverName = ZR_NULL;
    SZrSymbol *receiverSymbol = ZR_NULL;
    SZrString *typeName = ZR_NULL;
    SZrString *memberName = ZR_NULL;
    SZrTypePrototypeInfo *prototype = ZR_NULL;
    SZrString *prototypeName = ZR_NULL;
    SZrString *prototypeImportModuleName = ZR_NULL;
    EZrObjectPrototypeType prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_INVALID;
    TZrBool prototypeIsImportedNative = ZR_FALSE;
    const SZrTypeMemberInfo *memberInfo = ZR_NULL;
    SZrAstNode *typeDeclaration = ZR_NULL;
    SZrAstNode *memberDeclaration = ZR_NULL;
    EZrLspMetadataMemberKind memberDeclarationKind = ZR_LSP_METADATA_MEMBER_NONE;
    SZrFileRange declarationRange;
    SZrString *declarationUri;
    SZrLspProjectFileRecord *sourceRecord = ZR_NULL;
    SZrLspMetadataProvider provider;
    SZrParserSemanticPropertyQuery propertyQuery;
    SZrLspSemanticImportChainHit importedTypeHit;
    SZrLspResolvedImportedModule importedModule;
    TZrBool hasPropertyQuery = ZR_FALSE;
    TZrBool hasImportedTypeHit = ZR_FALSE;
    TZrBool hasImportedModule = ZR_FALSE;
    TZrBool receiverRequiresExactFact = ZR_FALSE;

    if (outResolved != ZR_NULL) {
        memset(outResolved, 0, sizeof(*outResolved));
    }
    memset(&propertyQuery, 0, sizeof(propertyQuery));
    memset(&importedTypeHit, 0, sizeof(importedTypeHit));
    memset(&importedModule, 0, sizeof(importedModule));
    if (state == ZR_NULL || analyzer == ZR_NULL || ast == ZR_NULL ||
        uri == ZR_NULL || content == ZR_NULL || cursorOffset >= contentLength || outResolved == ZR_NULL) {
        return ZR_FALSE;
    }

    memberStart = cursorOffset;
    while (memberStart > 0 && native_hover_is_identifier_char(content[memberStart - 1])) {
        memberStart--;
    }
    memberEnd = cursorOffset;
    while (memberEnd < contentLength && native_hover_is_identifier_char(content[memberEnd])) {
        memberEnd++;
    }
    if (memberEnd <= memberStart || memberStart == 0 || content[memberStart - 1] != '.') {
        return ZR_FALSE;
    }

    receiverEnd = memberStart - 1;
    receiverStart = receiverEnd;
    while (receiverStart > 0 && native_hover_is_identifier_char(content[receiverStart - 1])) {
        receiverStart--;
    }

    receiverTypeText[0] = '\0';
    if (!copy_receiver_type_text_from_expression_fact(analyzer,
                                                       ast,
                                                       cursorOffset,
                                                       receiverTypeText,
                                                       sizeof(receiverTypeText),
                                                       &receiverRequiresExactFact) &&
        receiverRequiresExactFact) {
        SZrFilePosition propertyStart =
                lsp_interface_support_file_position_from_offset(
                        content,
                        contentLength,
                        memberStart);
        SZrFilePosition propertyEnd =
                lsp_interface_support_file_position_from_offset(
                        content,
                        contentLength,
                        memberEnd);
        SZrFileRange propertyRange =
                ZrParser_FileRange_Create(propertyStart, propertyEnd, uri);

        if (analyzer->semanticContext == ZR_NULL ||
            !ZrParser_SemanticQuery_PropertyAt(
                    analyzer->semanticContext,
                    propertyRange,
                    ZR_NULL,
                    &propertyQuery) ||
            propertyQuery.propertySymbolId == ZR_SEMANTIC_ID_INVALID ||
            propertyQuery.propertyTypeId == ZR_SEMANTIC_ID_INVALID) {
            return ZR_FALSE;
        }
        hasPropertyQuery = ZR_TRUE;
    }
    if (!receiver_type_text_is_specific(receiverTypeText)) {
        receiverTypeText[0] = '\0';
    }
    if (receiverTypeText[0] == '\0' &&
        !try_infer_receiver_type_text_from_ast(state,
                                                analyzer,
                                                ast,
                                                cursorOffset,
                                                receiverTypeText,
                                                sizeof(receiverTypeText)) &&
        (receiverEnd <= receiverStart ||
         receiverEnd - receiverStart >= sizeof(receiverNameText))) {
        return ZR_FALSE;
    }
    if (!receiver_type_text_is_specific(receiverTypeText)) {
        receiverTypeText[0] = '\0';
    }

    if (receiverTypeText[0] == '\0') {
        memcpy(receiverNameText, content + receiverStart, receiverEnd - receiverStart);
        receiverNameText[receiverEnd - receiverStart] = '\0';
        receiverName = ZrCore_String_Create(state,
                                            (TZrNativeString)receiverNameText,
                                            strlen(receiverNameText));
        if (receiverName == ZR_NULL ||
            !resolve_receiver_type_text(state,
                                        analyzer,
                                        uri,
                                        ast,
                                        content,
                                        contentLength,
                                        receiverName,
                                        receiverNameText,
                                        strlen(receiverNameText),
                                        cursorOffset,
                                        receiverTypeText,
                                        sizeof(receiverTypeText)) ||
            !receiver_type_text_is_specific(receiverTypeText)) {
            return ZR_FALSE;
        }
    }

    if (receiverName != ZR_NULL) {
        receiverSymbol = lookup_receiver_symbol_at_offset(analyzer,
                                                          uri,
                                                          content,
                                                          contentLength,
                                                          cursorOffset,
                                                          receiverName);
    }

    if ((receiverSymbol != ZR_NULL && receiver_symbol_is_type_declaration(receiverSymbol)) ||
        (receiverSymbol == ZR_NULL && receiverName != ZR_NULL &&
         receiver_name_is_explicit_type_binding(analyzer, receiverName))) {
        typeName = receiverName;
    } else {
        typeName = ZrCore_String_Create(state, (TZrNativeString)receiverTypeText, strlen(receiverTypeText));
    }
    memberName = ZrCore_String_Create(state,
                                      (TZrNativeString)(content + memberStart),
                                      memberEnd - memberStart);
    if (typeName == ZR_NULL || memberName == ZR_NULL || analyzer->compilerState == ZR_NULL) {
        return ZR_FALSE;
    }

    prototype = find_compiler_type_prototype_inference(analyzer->compilerState, typeName);
    if (prototype != ZR_NULL) {
        prototypeName = prototype->name;
        prototypeImportModuleName = prototype->importModuleName;
        prototypeType = prototype->type;
        prototypeIsImportedNative = prototype->isImportedNative;
    }
    if (prototypeName != ZR_NULL &&
        prototypeType != ZR_OBJECT_PROTOTYPE_TYPE_MODULE &&
        prototypeType != ZR_OBJECT_PROTOTYPE_TYPE_ENUM) {
        if (!prototypeIsImportedNative) {
            memberInfo = find_receiver_project_member_recursive(
                    analyzer->compilerState,
                    prototype,
                    memberName,
                    0);
        } else if (analyzer->semanticContext != ZR_NULL) {
            SZrFilePosition propertyStart =
                lsp_interface_support_file_position_from_offset(
                        content,
                        contentLength,
                        memberStart);
            SZrFilePosition propertyEnd =
                lsp_interface_support_file_position_from_offset(
                        content,
                        contentLength,
                        memberEnd);
            SZrFileRange propertyRange =
                ZrParser_FileRange_Create(propertyStart, propertyEnd, uri);

            hasPropertyQuery = ZrParser_SemanticQuery_PropertyAt(
                    analyzer->semanticContext,
                    propertyRange,
                    ZR_NULL,
                    &propertyQuery);
            if (hasPropertyQuery) {
                memberInfo = find_receiver_project_property_by_symbol_id_recursive(
                        analyzer->compilerState,
                        prototype,
                        propertyQuery.propertySymbolId,
                        0U);
                if (memberInfo == ZR_NULL ||
                    memberInfo->propertyValueTypeId != propertyQuery.propertyTypeId) {
                    memberInfo = ZR_NULL;
                    hasPropertyQuery = ZR_FALSE;
                }
            }
            if (memberInfo != ZR_NULL && context != ZR_NULL && projectIndex != ZR_NULL) {
                hasImportedTypeHit = resolve_receiver_imported_type_at_offset(
                        state,
                        context,
                        projectIndex,
                        analyzer,
                        ast,
                        uri,
                        content,
                        contentLength,
                        receiverStart,
                        &importedTypeHit);
                if (hasImportedTypeHit &&
                    (importedTypeHit.resolvedMember.memberName == ZR_NULL ||
                     !ZrCore_String_Equal(
                             importedTypeHit.resolvedMember.memberName,
                             prototypeName))) {
                    memset(&importedTypeHit, 0, sizeof(importedTypeHit));
                    hasImportedTypeHit = ZR_FALSE;
                }
                if (hasImportedTypeHit) {
                    importedModule = importedTypeHit.resolvedMember.module;
                    hasImportedModule = ZR_TRUE;
                } else if (prototypeImportModuleName != ZR_NULL) {
                    ZrLanguageServer_LspMetadataProvider_Init(&provider, state, context);
                    hasImportedModule =
                        ZrLanguageServer_LspMetadataProvider_ResolveImportedModule(
                                &provider,
                                analyzer,
                                projectIndex,
                                prototypeImportModuleName,
                                &importedModule);
                }
            }
        }
    }

    typeDeclaration = receiver_project_find_type_declaration_recursive(ast,
                                                                       prototypeName != ZR_NULL ? prototypeName : typeName);
    memberDeclaration = receiver_project_find_type_member_declaration(typeDeclaration,
                                                                      memberName,
                                                                      &memberDeclarationKind);
    if (memberDeclaration != ZR_NULL && memberDeclarationKind != ZR_LSP_METADATA_MEMBER_NONE) {
        outResolved->memberName = memberName;
        outResolved->memberKind = memberDeclarationKind;
        outResolved->ownerTypeName = prototypeName != ZR_NULL ? prototypeName : typeName;

        if (memberDeclaration->type == ZR_AST_ENUM_MEMBER) {
            declarationRange = receiver_project_member_declaration_range(uri,
                                                                         content,
                                                                         contentLength,
                                                                         memberDeclaration,
                                                                         memberName);
        } else {
            declarationRange = receiver_project_member_lookup_range(memberDeclaration);
            if (declarationRange.source == ZR_NULL) {
                declarationRange.source = uri;
            }
        }
        declarationUri = declarationRange.source != ZR_NULL ? declarationRange.source : uri;
        if (declarationUri != ZR_NULL) {
            declarationRange.source = declarationUri;
            if (projectIndex != ZR_NULL) {
                sourceRecord = ZrLanguageServer_LspProject_FindRecordByUri(projectIndex, declarationUri);
                outResolved->module.projectIndex = projectIndex;
                outResolved->module.sourceRecord = sourceRecord;
                outResolved->module.sourceKind = receiver_project_member_source_kind(analyzer,
                                                                                     sourceRecord,
                                                                                     memberDeclaration,
                                                                                     declarationRange);
                if (sourceRecord != ZR_NULL) {
                    outResolved->module.moduleName = sourceRecord->moduleName;
                }
            }
            if (outResolved->module.sourceKind == ZR_LSP_IMPORTED_MODULE_SOURCE_UNRESOLVED) {
                outResolved->module.sourceKind = receiver_project_member_source_kind(analyzer,
                                                                                     sourceRecord,
                                                                                     memberDeclaration,
                                                                                     declarationRange);
            }
            outResolved->declarationAnalyzer = analyzer;
            outResolved->declarationUri = declarationUri;
            outResolved->declarationRange = declarationRange;
            outResolved->hasDeclaration = ZR_TRUE;
            outResolved->declarationSymbol =
                ZrLanguageServer_Lsp_FindSymbolAtUsageOrDefinition(analyzer, declarationRange);
            receiver_project_set_type_text_from_symbol(
                    state,
                    analyzer,
                    outResolved->declarationSymbol,
                    outResolved);
        }
    }

    if (memberInfo != ZR_NULL &&
        !outResolved->hasDeclaration &&
        receiver_project_member_kind(memberInfo) != ZR_LSP_METADATA_MEMBER_NONE) {
        outResolved->memberName = memberName;
        outResolved->memberKind = receiver_project_member_kind(memberInfo);
        outResolved->ownerTypeName = prototypeName != ZR_NULL ? prototypeName : typeName;
        outResolved->typeMemberInfo = memberInfo;
        if (hasPropertyQuery) {
            outResolved->propertyContract = propertyQuery;
            outResolved->hasPropertyContract = ZR_TRUE;
        }
        if (hasImportedModule) {
            outResolved->module = importedModule;
        }
        receiver_project_member_set_type_text(state, memberInfo, outResolved);

        if (memberInfo->declarationNode != ZR_NULL) {
            declarationRange = receiver_project_member_lookup_range(memberInfo->declarationNode);
            declarationUri = declarationRange.source;
            if (declarationUri == ZR_NULL) {
                declarationUri = uri;
                declarationRange.source = uri;
            }
            if (declarationUri != ZR_NULL) {
                if (projectIndex != ZR_NULL) {
                    sourceRecord = ZrLanguageServer_LspProject_FindRecordByUri(projectIndex, declarationUri);
                    outResolved->module.projectIndex = projectIndex;
                    outResolved->module.sourceRecord = sourceRecord;
                    outResolved->module.sourceKind = receiver_project_member_source_kind(analyzer,
                                                                                         sourceRecord,
                                                                                         memberInfo->declarationNode,
                                                                                         declarationRange);
                    if (sourceRecord != ZR_NULL) {
                        outResolved->module.moduleName = sourceRecord->moduleName;
                    }
                }
                if (outResolved->module.sourceKind == ZR_LSP_IMPORTED_MODULE_SOURCE_UNRESOLVED) {
                    outResolved->module.sourceKind = receiver_project_member_source_kind(analyzer,
                                                                                         sourceRecord,
                                                                                         memberInfo->declarationNode,
                                                                                         declarationRange);
                }
                outResolved->declarationAnalyzer = analyzer;
                outResolved->declarationUri = declarationUri;
                outResolved->declarationRange = declarationRange;
                outResolved->hasDeclaration = ZR_TRUE;
                outResolved->declarationSymbol =
                    ZrLanguageServer_Lsp_FindSymbolAtUsageOrDefinition(analyzer, declarationRange);
                receiver_project_set_type_text_from_symbol(
                        state,
                        analyzer,
                        outResolved->declarationSymbol,
                        outResolved);
            }
        }
    }

    if (!outResolved->hasDeclaration && hasImportedModule &&
        outResolved->module.sourceKind == ZR_LSP_IMPORTED_MODULE_SOURCE_BINARY_METADATA &&
        context != ZR_NULL && projectIndex != ZR_NULL) {
        ZrLanguageServer_LspMetadataProvider_Init(&provider, state, context);
        ZrLanguageServer_LspMetadataProvider_ResolveBinaryTypeMemberDeclaration(
                &provider,
                projectIndex,
                outResolved);
    }

    if (!outResolved->hasDeclaration &&
        context != ZR_NULL &&
        projectIndex != ZR_NULL &&
        (!hasImportedModule ||
         outResolved->module.sourceKind == ZR_LSP_IMPORTED_MODULE_SOURCE_PROJECT_SOURCE ||
         outResolved->module.sourceKind == ZR_LSP_IMPORTED_MODULE_SOURCE_FFI_SOURCE_WRAPPER)) {
        ZrLanguageServer_LspMetadataProvider_Init(&provider, state, context);
        ZrLanguageServer_LspMetadataProvider_ResolveProjectTypeMemberDeclaration(&provider,
                                                                                 projectIndex,
                                                                                 typeName,
                                                                                 memberName,
                                                                                 outResolved);
    }

    if (outResolved->ownerTypeName == ZR_NULL && receiverTypeText[0] != '\0') {
        outResolved->ownerTypeName = ZrCore_String_Create(state,
                                                          (TZrNativeString)receiverTypeText,
                                                          strlen(receiverTypeText));
    }

    return outResolved->memberName != ZR_NULL &&
           outResolved->memberKind != ZR_LSP_METADATA_MEMBER_NONE;
}

/* 从编译器原型统一输出静态/实例成员，并沿继承链补齐；成员数组布局需先验校验。 */
static void append_type_prototype_member_completions(SZrState *state,
                                                     SZrSemanticAnalyzer *analyzer,
                                                     const SZrTypePrototypeInfo *prototype,
                                                     TZrBool wantStatic,
                                                     TZrSize depth,
                                                     SZrArray *result) {
    SZrArray membersSnapshot;
    SZrArray inheritsSnapshot;
    SZrString *prototypeName;
    SZrString *extendsTypeName;

    if (state == ZR_NULL || analyzer == ZR_NULL || prototype == ZR_NULL || result == ZR_NULL ||
        depth > ZR_LSP_MEMBER_RECURSION_MAX_DEPTH) {
        return;
    }

    membersSnapshot = prototype->members;
    inheritsSnapshot = prototype->inherits;
    prototypeName = prototype->name;
    extendsTypeName = prototype->extendsTypeName;

    if (prototype_array_layout_matches(&membersSnapshot, sizeof(SZrTypeMemberInfo))) {
        for (TZrSize index = 0; index < membersSnapshot.length; index++) {
            const SZrTypeMemberInfo *member =
                (const SZrTypeMemberInfo *)ZrCore_Array_Get(&membersSnapshot, index);
            const TZrChar *kind = ZR_NULL;
            SZrString *displayName = ZR_NULL;

            if (member == ZR_NULL || member->name == ZR_NULL || member->isMetaMethod ||
                member->isStatic != wantStatic) {
                continue;
            }

            displayName = completion_type_member_display_name(state, member, &kind);
            switch (member->memberType) {
                case ZR_AST_CLASS_FIELD:
                case ZR_AST_STRUCT_FIELD:
                    kind = "field";
                    break;
                case ZR_AST_CLASS_PROPERTY:
                case ZR_AST_PROPERTY_DECLARATION:
                    kind = "property";
                    break;
                case ZR_AST_CLASS_METHOD:
                case ZR_AST_STRUCT_METHOD:
                    if (kind == ZR_NULL) {
                        kind = "method";
                    }
                    break;
                default:
                    break;
            }

            if (kind != ZR_NULL && displayName != ZR_NULL) {
                append_completion_item_for_symbol_name(state, result, displayName, kind);
            }
        }
    }

    if (extendsTypeName != ZR_NULL) {
        const SZrTypePrototypeInfo *basePrototype =
            find_type_prototype_by_text(analyzer, ZrCore_String_GetNativeString(extendsTypeName));
        if (basePrototype != ZR_NULL && !type_prototype_matches_name(basePrototype, prototypeName)) {
            append_type_prototype_member_completions(state,
                                                     analyzer,
                                                     basePrototype,
                                                     wantStatic,
                                                     depth + 1,
                                                     result);
        }
    }

    if (prototype_array_layout_matches(&inheritsSnapshot, sizeof(SZrString *))) {
        for (TZrSize index = 0; index < inheritsSnapshot.length; index++) {
            SZrString **inheritPtr = (SZrString **)ZrCore_Array_Get(&inheritsSnapshot, index);
            const SZrTypePrototypeInfo *basePrototype;

            if (inheritPtr == ZR_NULL || *inheritPtr == ZR_NULL) {
                continue;
            }

            basePrototype = find_type_prototype_by_text(analyzer, ZrCore_String_GetNativeString(*inheritPtr));
            if (basePrototype != ZR_NULL && !type_prototype_matches_name(basePrototype, prototypeName)) {
                append_type_prototype_member_completions(state,
                                                         analyzer,
                                                         basePrototype,
                                                         wantStatic,
                                                         depth + 1,
                                                         result);
            }
        }
    }
}

/* 接收者符号携带类型时先查源码/导入原型，再查 AST 和原生描述符。 */
static TZrBool append_receiver_symbol_type_completions(SZrState *state,
                                                       SZrLspProjectIndex *projectIndex,
                                                       SZrSemanticAnalyzer *analyzer,
                                                       SZrAstNode *ast,
                                                       SZrSymbol *receiverSymbol,
                                                       TZrBool wantStatic,
                                                       SZrArray *result) {
    TZrChar typeBuffer[ZR_LSP_TEXT_BUFFER_LENGTH];
    const TZrChar *typeText;
    const SZrTypePrototypeInfo *prototype;

    if (state == ZR_NULL || analyzer == ZR_NULL || receiverSymbol == ZR_NULL ||
        receiverSymbol->typeInfo == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    typeText = ZrParser_TypeNameString_Get(state, receiverSymbol->typeInfo, typeBuffer, sizeof(typeBuffer));
    if (typeText == ZR_NULL || typeText[0] == '\0') {
        return ZR_FALSE;
    }

    prototype = find_type_prototype_by_text(analyzer, typeText);
    if (prototype != ZR_NULL) {
        append_type_prototype_member_completions(state, analyzer, prototype, wantStatic, 0, result);
        if (result->length > 0) {
            return ZR_TRUE;
        }
    }

    if (append_type_symbol_member_completions_by_name(state, analyzer, typeText, wantStatic, result)) {
        return ZR_TRUE;
    }

    return append_receiver_native_type_completions(state,
                                                   projectIndex,
                                                   analyzer,
                                                   ast,
                                                   typeText,
                                                   wantStatic,
                                                   result);
}

/* 符号没有可用类型时，从编译器变量环境取推断类型，并共享相同的成员来源优先级。 */
static TZrBool append_receiver_name_type_env_completions(SZrState *state,
                                                         SZrLspProjectIndex *projectIndex,
                                                         SZrSemanticAnalyzer *analyzer,
                                                         SZrAstNode *ast,
                                                         SZrString *receiverName,
                                                         TZrBool wantStatic,
                                                         SZrArray *result) {
    SZrInferredType inferredType;
    TZrChar typeBuffer[ZR_LSP_TEXT_BUFFER_LENGTH];
    const TZrChar *typeText;
    const SZrTypePrototypeInfo *prototype;
    TZrBool foundType;

    if (state == ZR_NULL || analyzer == ZR_NULL || analyzer->compilerState == ZR_NULL ||
        analyzer->compilerState->typeEnv == ZR_NULL || receiverName == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(state, &inferredType, ZR_VALUE_TYPE_OBJECT);
    foundType = ZrParser_TypeEnvironment_LookupVariable(state,
                                                        analyzer->compilerState->typeEnv,
                                                        receiverName,
                                                        &inferredType);
    if (!foundType) {
        ZrParser_InferredType_Free(state, &inferredType);
        return ZR_FALSE;
    }

    typeText = ZrParser_TypeNameString_Get(state, &inferredType, typeBuffer, sizeof(typeBuffer));
    if (typeText == ZR_NULL || typeText[0] == '\0') {
        ZrParser_InferredType_Free(state, &inferredType);
        return ZR_FALSE;
    }

    prototype = find_type_prototype_by_text(analyzer, typeText);
    if (prototype != ZR_NULL) {
        append_type_prototype_member_completions(state, analyzer, prototype, wantStatic, 0, result);
        if (result->length > 0) {
            ZrParser_InferredType_Free(state, &inferredType);
            return ZR_TRUE;
        }
    }

    if (append_type_symbol_member_completions_by_name(state, analyzer, typeText, wantStatic, result)) {
        ZrParser_InferredType_Free(state, &inferredType);
        return ZR_TRUE;
    }

    append_receiver_native_type_completions(state,
                                            projectIndex,
                                            analyzer,
                                            ast,
                                            typeText,
                                            wantStatic,
                                            result);
    ZrParser_InferredType_Free(state, &inferredType);
    return result->length > 0;
}

/* 导入链区分二进制类型与跨文件源码类型，再向各自声明分析器请求静态成员。 */
static TZrBool append_imported_type_receiver_completions(SZrState *state,
                                                         SZrLspContext *context,
                                                         SZrLspProjectIndex *projectIndex,
                                                         SZrSemanticAnalyzer *analyzer,
                                                         SZrAstNode *ast,
                                                         SZrString *uri,
                                                         const TZrChar *content,
                                                         TZrSize contentLength,
                                                         TZrSize receiverStart,
                                                         SZrArray *result) {
    SZrLspSemanticImportChainHit hit;
    const SZrTypePrototypeInfo *prototype;
    SZrSemanticAnalyzer *declarationAnalyzer;
    SZrSymbol *declarationSymbol;
    TZrBool appended = ZR_FALSE;

    if (state == ZR_NULL || context == ZR_NULL || analyzer == ZR_NULL || ast == ZR_NULL ||
        uri == ZR_NULL || content == ZR_NULL || result == ZR_NULL || receiverStart >= contentLength) {
        return ZR_FALSE;
    }

    if (projectIndex == ZR_NULL) {
        projectIndex = ZrLanguageServer_Lsp_ProjectEnsureProjectForUri(state, context, uri);
    }
    if (projectIndex == ZR_NULL) {
        return ZR_FALSE;
    }

    memset(&hit, 0, sizeof(hit));
    if (!resolve_receiver_imported_type_at_offset(state,
                                                  context,
                                                  projectIndex,
                                                  analyzer,
                                                  ast,
                                                  uri,
                                                  content,
                                                  contentLength,
                                                  receiverStart,
                                                  &hit)) {
        return ZR_FALSE;
    }

    if (hit.resolvedMember.module.sourceKind ==
            ZR_LSP_IMPORTED_MODULE_SOURCE_BINARY_METADATA &&
        analyzer->compilerState != ZR_NULL &&
        hit.resolvedMember.memberName != ZR_NULL) {
        prototype = find_compiler_type_prototype_inference(
                analyzer->compilerState,
                hit.resolvedMember.memberName);
        if (prototype != ZR_NULL && prototype->isImportedNative) {
            append_type_prototype_member_completions(
                    state,
                    analyzer,
                    prototype,
                    ZR_TRUE,
                    0U,
                    result);
            return result->length > 0U;
        }
    }

    declarationAnalyzer = hit.resolvedMember.declarationAnalyzer;
    declarationSymbol = hit.resolvedMember.declarationSymbol;
    if (declarationAnalyzer == ZR_NULL &&
        hit.resolvedMember.module.sourceRecord != ZR_NULL &&
        hit.resolvedMember.module.sourceRecord->uri != ZR_NULL) {
        declarationAnalyzer = ZrLanguageServer_Lsp_GetOrCreateAnalyzer(state,
                                                                       context,
                                                                       hit.resolvedMember.module.sourceRecord->uri);
    }
    if (declarationSymbol == ZR_NULL &&
        declarationAnalyzer != ZR_NULL &&
        declarationAnalyzer->symbolTable != ZR_NULL &&
        hit.resolvedMember.memberName != ZR_NULL) {
        declarationSymbol = ZrLanguageServer_SymbolTable_Lookup(declarationAnalyzer->symbolTable,
                                                                hit.resolvedMember.memberName,
                                                                ZR_NULL);
    }
    if (declarationAnalyzer == ZR_NULL || declarationSymbol == ZR_NULL) {
        return ZR_FALSE;
    }

    if (declarationSymbol->type == ZR_SYMBOL_CLASS) {
        append_class_member_completions_recursive(state,
                                                  declarationAnalyzer,
                                                  declarationSymbol,
                                                  ZR_TRUE,
                                                  0,
                                                  result);
        appended = result->length > 0;
    } else if (declarationSymbol->type == ZR_SYMBOL_STRUCT &&
               declarationSymbol->name != ZR_NULL) {
        prototype = find_type_prototype_by_text(declarationAnalyzer,
                                                ZrCore_String_GetNativeString(declarationSymbol->name));
        if (prototype != ZR_NULL) {
            append_type_prototype_member_completions(state,
                                                     declarationAnalyzer,
                                                     prototype,
                                                     ZR_TRUE,
                                                     0,
                                                     result);
            appended = result->length > 0;
        } else {
            append_struct_member_completions_recursive(state,
                                                       declarationAnalyzer,
                                                       declarationSymbol,
                                                       ZR_TRUE,
                                                       0,
                                                       result);
            appended = result->length > 0;
        }
    }

    return appended;
}

/* 无语义事实时按光标之前最近的同名变量声明回退；只用于恢复补全，不可当作精确绑定。
 * TODO: 此回退未核对词法作用域；需以跨函数同名变量的成员补全用例验证是否选错声明。 */
static void find_receiver_variable_prototype_recursive(SZrState *state,
                                                       SZrSemanticAnalyzer *analyzer,
                                                       SZrAstNode *node,
                                                       const TZrChar *receiverText,
                                                       TZrSize receiverLength,
                                                       TZrSize cursorOffset,
                                                       const SZrTypePrototypeInfo **bestPrototype,
                                                       TZrChar *bestTypeName,
                                                       TZrSize bestTypeNameSize,
                                                       TZrSize *bestOffset) {
    if (state == ZR_NULL || analyzer == ZR_NULL || node == ZR_NULL || receiverText == ZR_NULL ||
        bestPrototype == ZR_NULL || bestOffset == ZR_NULL) {
        return;
    }

    switch (node->type) {
        case ZR_AST_SCRIPT: {
            SZrScript *script = &node->data.script;
            if (script->statements != ZR_NULL && script->statements->nodes != ZR_NULL) {
                for (TZrSize index = 0; index < script->statements->count; index++) {
                    find_receiver_variable_prototype_recursive(state,
                                                               analyzer,
                                                               script->statements->nodes[index],
                                                               receiverText,
                                                               receiverLength,
                                                               cursorOffset,
                                                               bestPrototype,
                                                               bestTypeName,
                                                               bestTypeNameSize,
                                                               bestOffset);
                }
            }
            break;
        }

        case ZR_AST_BLOCK: {
            SZrBlock *block = &node->data.block;
            if (block->body != ZR_NULL && block->body->nodes != ZR_NULL) {
                for (TZrSize index = 0; index < block->body->count; index++) {
                    find_receiver_variable_prototype_recursive(state,
                                                               analyzer,
                                                               block->body->nodes[index],
                                                               receiverText,
                                                               receiverLength,
                                                               cursorOffset,
                                                               bestPrototype,
                                                               bestTypeName,
                                                               bestTypeNameSize,
                                                               bestOffset);
                }
            }
            break;
        }

        case ZR_AST_FUNCTION_DECLARATION:
            if (node->data.functionDeclaration.body != ZR_NULL) {
                find_receiver_variable_prototype_recursive(state,
                                                           analyzer,
                                                           node->data.functionDeclaration.body,
                                                           receiverText,
                                                           receiverLength,
                                                           cursorOffset,
                                                           bestPrototype,
                                                           bestTypeName,
                                                           bestTypeNameSize,
                                                           bestOffset);
            }
            break;

        case ZR_AST_EXPRESSION_STATEMENT:
            if (node->data.expressionStatement.expr != ZR_NULL) {
                find_receiver_variable_prototype_recursive(state,
                                                           analyzer,
                                                           node->data.expressionStatement.expr,
                                                           receiverText,
                                                           receiverLength,
                                                           cursorOffset,
                                                           bestPrototype,
                                                           bestTypeName,
                                                           bestTypeNameSize,
                                                           bestOffset);
            }
            break;

        case ZR_AST_USING_STATEMENT:
            if (node->data.usingStatement.resource != ZR_NULL) {
                find_receiver_variable_prototype_recursive(state,
                                                           analyzer,
                                                           node->data.usingStatement.resource,
                                                           receiverText,
                                                           receiverLength,
                                                           cursorOffset,
                                                           bestPrototype,
                                                           bestTypeName,
                                                           bestTypeNameSize,
                                                           bestOffset);
            }
            if (node->data.usingStatement.body != ZR_NULL) {
                find_receiver_variable_prototype_recursive(state,
                                                           analyzer,
                                                           node->data.usingStatement.body,
                                                           receiverText,
                                                           receiverLength,
                                                           cursorOffset,
                                                           bestPrototype,
                                                           bestTypeName,
                                                           bestTypeNameSize,
                                                           bestOffset);
            }
            break;

        case ZR_AST_RETURN_STATEMENT:
            if (node->data.returnStatement.expr != ZR_NULL) {
                find_receiver_variable_prototype_recursive(state,
                                                           analyzer,
                                                           node->data.returnStatement.expr,
                                                           receiverText,
                                                           receiverLength,
                                                           cursorOffset,
                                                           bestPrototype,
                                                           bestTypeName,
                                                           bestTypeNameSize,
                                                           bestOffset);
            }
            break;

        case ZR_AST_LAMBDA_EXPRESSION:
            if (node->data.lambdaExpression.block != ZR_NULL) {
                find_receiver_variable_prototype_recursive(state,
                                                           analyzer,
                                                           node->data.lambdaExpression.block,
                                                           receiverText,
                                                           receiverLength,
                                                           cursorOffset,
                                                           bestPrototype,
                                                           bestTypeName,
                                                           bestTypeNameSize,
                                                           bestOffset);
            }
            break;

        case ZR_AST_PRIMARY_EXPRESSION:
            if (node->data.primaryExpression.property != ZR_NULL) {
                find_receiver_variable_prototype_recursive(state,
                                                           analyzer,
                                                           node->data.primaryExpression.property,
                                                           receiverText,
                                                           receiverLength,
                                                           cursorOffset,
                                                           bestPrototype,
                                                           bestTypeName,
                                                           bestTypeNameSize,
                                                           bestOffset);
            }
            if (node->data.primaryExpression.members != ZR_NULL &&
                node->data.primaryExpression.members->nodes != ZR_NULL) {
                for (TZrSize index = 0; index < node->data.primaryExpression.members->count; index++) {
                    find_receiver_variable_prototype_recursive(state,
                                                               analyzer,
                                                               node->data.primaryExpression.members->nodes[index],
                                                               receiverText,
                                                               receiverLength,
                                                               cursorOffset,
                                                               bestPrototype,
                                                               bestTypeName,
                                                               bestTypeNameSize,
                                                               bestOffset);
                }
            }
            break;

        case ZR_AST_FUNCTION_CALL:
            if (node->data.functionCall.args != ZR_NULL && node->data.functionCall.args->nodes != ZR_NULL) {
                for (TZrSize index = 0; index < node->data.functionCall.args->count; index++) {
                    find_receiver_variable_prototype_recursive(state,
                                                               analyzer,
                                                               node->data.functionCall.args->nodes[index],
                                                               receiverText,
                                                               receiverLength,
                                                               cursorOffset,
                                                               bestPrototype,
                                                               bestTypeName,
                                                               bestTypeNameSize,
                                                               bestOffset);
                }
            }
            break;

        case ZR_AST_CONSTRUCT_EXPRESSION:
            if (node->data.constructExpression.target != ZR_NULL) {
                find_receiver_variable_prototype_recursive(state,
                                                           analyzer,
                                                           node->data.constructExpression.target,
                                                           receiverText,
                                                           receiverLength,
                                                           cursorOffset,
                                                           bestPrototype,
                                                           bestTypeName,
                                                           bestTypeNameSize,
                                                           bestOffset);
            }
            if (node->data.constructExpression.args != ZR_NULL &&
                node->data.constructExpression.args->nodes != ZR_NULL) {
                for (TZrSize index = 0; index < node->data.constructExpression.args->count; index++) {
                    find_receiver_variable_prototype_recursive(state,
                                                               analyzer,
                                                               node->data.constructExpression.args->nodes[index],
                                                               receiverText,
                                                               receiverLength,
                                                               cursorOffset,
                                                               bestPrototype,
                                                               bestTypeName,
                                                               bestTypeNameSize,
                                                               bestOffset);
                }
            }
            break;

        case ZR_AST_VARIABLE_DECLARATION: {
            SZrVariableDeclaration *varDecl = &node->data.variableDeclaration;
            SZrString *patternName = extract_identifier_name_from_node(varDecl->pattern);
            TZrNativeString patternText;
            TZrSize patternLength;
            SZrInferredType inferredType;
            const TZrChar *typeText = ZR_NULL;
            TZrChar typeBuffer[ZR_LSP_TEXT_BUFFER_LENGTH];
            const SZrTypePrototypeInfo *prototype;
            TZrBool hasType = ZR_FALSE;

            if (node->location.start.offset > cursorOffset || patternName == ZR_NULL) {
                break;
            }

            get_string_view(patternName, &patternText, &patternLength);
            if (patternText == ZR_NULL || patternLength != receiverLength ||
                memcmp(patternText, receiverText, receiverLength) != 0) {
                break;
            }

            ZrParser_InferredType_Init(state, &inferredType, ZR_VALUE_TYPE_OBJECT);
            if (varDecl->typeInfo != ZR_NULL) {
                hasType = ZrLanguageServer_SemanticAnalyzer_BuildDeclaredTypeInferredType(analyzer,
                                                                                          ZR_NULL,
                                                                                          ZR_NULL,
                                                                                          varDecl->typeInfo,
                                                                                          &inferredType);
            } else if (varDecl->value != ZR_NULL && varDecl->value->type == ZR_AST_CONSTRUCT_EXPRESSION) {
                prototype = resolve_construct_target_prototype_from_node(
                        analyzer,
                        varDecl->value->data.constructExpression.target,
                        typeBuffer,
                        sizeof(typeBuffer));
                if (prototype != ZR_NULL) {
                    typeText = prototype->name != ZR_NULL ? ZrCore_String_GetNativeString(prototype->name) : typeBuffer;
                } else if (typeBuffer[0] != '\0') {
                    typeText = typeBuffer;
                }
            } else if (varDecl->value != ZR_NULL) {
                hasType = ZrParser_ExpressionType_Infer(analyzer->compilerState,
                                                        varDecl->value,
                                                        &inferredType);
            }

            if (!hasType) {
                if (varDecl->value != ZR_NULL && varDecl->value->type == ZR_AST_CONSTRUCT_EXPRESSION) {
                    prototype = resolve_construct_target_prototype_from_node(
                            analyzer,
                            varDecl->value->data.constructExpression.target,
                            typeBuffer,
                            sizeof(typeBuffer));
                    if (prototype != ZR_NULL) {
                        typeText =
                                prototype->name != ZR_NULL ? ZrCore_String_GetNativeString(prototype->name) : typeBuffer;
                    } else if (typeBuffer[0] != '\0') {
                        typeText = typeBuffer;
                    }
                }
                if (typeText == ZR_NULL || typeText[0] == '\0') {
                    ZrParser_InferredType_Free(state, &inferredType);
                    break;
                }
            } else {
                typeText = ZrParser_TypeNameString_Get(state, &inferredType, typeBuffer, sizeof(typeBuffer));
            }

            if ((typeText == ZR_NULL || typeText[0] == '\0' ||
                 find_type_prototype_by_text(analyzer, typeText) == ZR_NULL) &&
                varDecl->value != ZR_NULL && varDecl->value->type == ZR_AST_CONSTRUCT_EXPRESSION) {
                prototype = resolve_construct_target_prototype_from_node(analyzer,
                                                                         varDecl->value->data.constructExpression.target,
                                                                         typeBuffer,
                                                                         sizeof(typeBuffer));
                if (prototype != ZR_NULL) {
                    typeText = prototype->name != ZR_NULL ? ZrCore_String_GetNativeString(prototype->name) : typeBuffer;
                } else if (typeBuffer[0] != '\0') {
                    typeText = typeBuffer;
                }
            }

            prototype = typeText != ZR_NULL ? find_type_prototype_by_text(analyzer, typeText) : ZR_NULL;
            if (typeText != ZR_NULL && node->location.start.offset >= *bestOffset) {
                *bestPrototype = prototype;
                *bestOffset = node->location.start.offset;
                if (bestTypeName != ZR_NULL && bestTypeNameSize > 0) {
                    snprintf(bestTypeName, bestTypeNameSize, "%s", typeText);
                }
            }
            ZrParser_InferredType_Free(state, &inferredType);
            break;
        }

        default:
            break;
    }
}

/* 旧式构造赋值回退：从最近的同名变量声明寻找类符号，供最终 AST 成员枚举使用。 */
static void find_construct_initialized_class_symbol_recursive(SZrState *state,
                                                              SZrSemanticAnalyzer *analyzer,
                                                              SZrAstNode *node,
                                                              const TZrChar *receiverText,
                                                              TZrSize receiverLength,
                                                              TZrSize cursorOffset,
                                                              SZrSymbol **bestClassSymbol,
                                                              TZrSize *bestOffset) {
    if (state == ZR_NULL || analyzer == ZR_NULL || node == ZR_NULL || receiverText == ZR_NULL ||
        bestClassSymbol == ZR_NULL || bestOffset == ZR_NULL) {
        return;
    }

    switch (node->type) {
        case ZR_AST_SCRIPT: {
            SZrScript *script = &node->data.script;
            if (script->statements != ZR_NULL && script->statements->nodes != ZR_NULL) {
                for (TZrSize i = 0; i < script->statements->count; i++) {
                    find_construct_initialized_class_symbol_recursive(state,
                                                                      analyzer,
                                                                      script->statements->nodes[i],
                                                                      receiverText,
                                                                      receiverLength,
                                                                      cursorOffset,
                                                                      bestClassSymbol,
                                                                      bestOffset);
                }
            }
            break;
        }

        case ZR_AST_BLOCK: {
            SZrBlock *block = &node->data.block;
            if (block->body != ZR_NULL && block->body->nodes != ZR_NULL) {
                for (TZrSize i = 0; i < block->body->count; i++) {
                    find_construct_initialized_class_symbol_recursive(state,
                                                                      analyzer,
                                                                      block->body->nodes[i],
                                                                      receiverText,
                                                                      receiverLength,
                                                                      cursorOffset,
                                                                      bestClassSymbol,
                                                                      bestOffset);
                }
            }
            break;
        }

        case ZR_AST_VARIABLE_DECLARATION: {
            SZrVariableDeclaration *varDecl = &node->data.variableDeclaration;
            SZrString *patternName = extract_identifier_name_from_node(varDecl->pattern);
            TZrNativeString patternText;
            TZrSize patternLength;

            if (node->location.start.offset > cursorOffset || patternName == ZR_NULL ||
                varDecl->value == ZR_NULL || varDecl->value->type != ZR_AST_CONSTRUCT_EXPRESSION) {
                break;
            }

            get_string_view(patternName, &patternText, &patternLength);
            if (patternText == ZR_NULL || patternLength != receiverLength ||
                memcmp(patternText, receiverText, receiverLength) != 0) {
                break;
            }

            if (varDecl->value->data.constructExpression.target != ZR_NULL) {
                SZrString *className =
                    extract_construct_target_type_name_from_node(varDecl->value->data.constructExpression.target);
                SZrSymbol *classSymbol = className != ZR_NULL
                                             ? ZrLanguageServer_SymbolTable_Lookup(analyzer->symbolTable,
                                                                                   className,
                                                                                   ZR_NULL)
                                             : ZR_NULL;
                if (classSymbol != ZR_NULL && classSymbol->type == ZR_SYMBOL_CLASS &&
                    node->location.start.offset >= *bestOffset) {
                    *bestClassSymbol = classSymbol;
                    *bestOffset = node->location.start.offset;
                }
            }
            break;
        }

        default:
            break;
    }
}

/* Completion 请求的接收者分流：导入链、精确事实、符号/类型环境和声明 AST 顺序回退。 */
TZrBool ZrLanguageServer_Lsp_TryCollectReceiverCompletions(SZrState *state,
                                                           SZrLspContext *context,
                                                           SZrLspProjectIndex *projectIndex,
                                                           SZrSemanticAnalyzer *analyzer,
                                                           SZrString *uri,
                                                           SZrAstNode *ast,
                                                           const TZrChar *content,
                                                           TZrSize contentLength,
                                                           TZrSize cursorOffset,
                                                           SZrArray *result,
                                                           TZrBool *outFailClosed) {
    TZrSize memberDotOffset;
    TZrSize receiverEnd;
    TZrSize receiverStart;
    TZrSize receiverLength;
    SZrString *receiverName;
    SZrSymbol *receiverSymbol;
    SZrLspNativeReceiverQuery nativeQuery = {state, projectIndex, analyzer, uri, ast, content, contentLength};
    SZrLspNativeReceiver nativeReceiver = {0};
    TZrBool wantStatic = ZR_FALSE;
    SZrSymbol *classSymbol = ZR_NULL;
    const SZrTypePrototypeInfo *receiverPrototype = ZR_NULL;
    TZrChar receiverTypeName[ZR_LSP_TEXT_BUFFER_LENGTH];

    if (outFailClosed != ZR_NULL) {
        *outFailClosed = ZR_FALSE;
    }
    if (state == ZR_NULL || analyzer == ZR_NULL || ast == ZR_NULL || content == ZR_NULL ||
        result == ZR_NULL || cursorOffset > contentLength) {
        return ZR_FALSE;
    }

    if (cursorOffset < contentLength && content[cursorOffset] == '.') {
        memberDotOffset = cursorOffset;
    } else if (cursorOffset > 0 && content[cursorOffset - 1] == '.') {
        memberDotOffset = cursorOffset - 1;
    } else {
        return ZR_FALSE;
    }

    receiverEnd = memberDotOffset;
    receiverTypeName[0] = '\0';
    receiverStart = receiverEnd;
    while (receiverStart > 0) {
        TZrChar ch = content[receiverStart - 1];
        if (!isalnum((unsigned char)ch) && ch != '_') {
            break;
        }
        receiverStart--;
    }

    receiverLength = receiverEnd - receiverStart;
    if (resolve_host_receiver(&nativeQuery, memberDotOffset, &nativeReceiver)) {
        append_native_type_descriptor_member_completions(state,
                                                         projectIndex,
                                                         nativeReceiver.module,
                                                         nativeReceiver.type,
                                                         nativeReceiver.typeText,
                                                         nativeReceiver.kind == ZR_LSP_NATIVE_RECEIVER_TYPE,
                                                         0,
                                                         result);
        if (result->length > 0) {
            return ZR_TRUE;
        }
    }
    if (receiverLength == 0) {
        if (copy_receiver_type_text_from_expression_fact(analyzer,
                                                         ast,
                                                         cursorOffset,
                                                         receiverTypeName,
                                                         sizeof(receiverTypeName),
                                                         ZR_NULL)) {
            receiverPrototype = find_type_prototype_by_text(analyzer, receiverTypeName);
            if (receiverPrototype != ZR_NULL) {
                append_type_prototype_member_completions(state,
                                                         analyzer,
                                                         receiverPrototype,
                                                         ZR_FALSE,
                                                         0,
                                                         result);
                if (result->length > 0) {
                    return ZR_TRUE;
                }
            }
            return append_receiver_native_type_completions(state,
                                                           projectIndex,
                                                           analyzer,
                                                           ast,
                                                           receiverTypeName,
                                                           ZR_FALSE,
                                                           result);
        }
        if (outFailClosed != ZR_NULL) {
            *outFailClosed = ZR_TRUE;
        }
        return ZR_FALSE;
    }

    receiverName = ZrCore_String_Create(state,
                                        (TZrNativeString)(content + receiverStart),
                                        receiverLength);
    if (receiverName == ZR_NULL) {
        return ZR_FALSE;
    }

    receiverSymbol = lookup_receiver_symbol_at_offset(analyzer,
                                                      uri,
                                                      content,
                                                      contentLength,
                                                      cursorOffset,
                                                      receiverName);
    if (receiverSymbol != ZR_NULL && receiver_symbol_is_type_declaration(receiverSymbol)) {
        if (receiverSymbol->type == ZR_SYMBOL_CLASS) {
            classSymbol = receiverSymbol;
        }
        wantStatic = ZR_TRUE;
    } else if (receiverSymbol == ZR_NULL &&
               receiver_name_is_explicit_type_binding(analyzer, receiverName)) {
        wantStatic = ZR_TRUE;
        if (append_receiver_explicit_type_binding_completions(state,
                                                              projectIndex,
                                                              analyzer,
                                                              ast,
                                                              receiverName,
                                                               result)) {
            return ZR_TRUE;
        }
    }

    if (analyzer->compilerState != ZR_NULL) {
        const SZrTypePrototypeInfo *importedPrototype =
            find_compiler_type_prototype_inference(
                    analyzer->compilerState,
                    receiverName);
        if (importedPrototype != ZR_NULL &&
            importedPrototype->isImportedNative &&
            importedPrototype->importModuleName != ZR_NULL) {
            /*
             * Binary imported type declarations do not have a source symbol.
             * The compiler prototype still carries exact type and module
             * identity, so a bare imported type receiver is static without
             * consulting a member/property spelling.
             */
            if (receiverSymbol == ZR_NULL) {
                wantStatic = ZR_TRUE;
            }
        }
        if (wantStatic && importedPrototype != ZR_NULL &&
            importedPrototype->isImportedNative &&
            importedPrototype->importModuleName != ZR_NULL) {
            append_type_prototype_member_completions(
                    state,
                    analyzer,
                    importedPrototype,
                    ZR_TRUE,
                    0U,
                    result);
            if (result->length > 0U) {
                return ZR_TRUE;
            }
        }
    }

    if (receiverSymbol == ZR_NULL &&
        append_imported_type_receiver_completions(state,
                                                  context,
                                                  projectIndex,
                                                  analyzer,
                                                  ast,
                                                  uri,
                                                  content,
                                                  contentLength,
                                                  receiverStart,
                                                  result)) {
        return ZR_TRUE;
    }

    if (!wantStatic) {
        if (copy_type_text_from_reference_fact(analyzer,
                                               uri,
                                               content,
                                               contentLength,
                                               content + receiverStart,
                                               receiverTypeName,
                                               sizeof(receiverTypeName))) {
            receiverPrototype = find_type_prototype_by_text(analyzer, receiverTypeName);
            if (receiverPrototype != ZR_NULL) {
                append_type_prototype_member_completions(state,
                                                         analyzer,
                                                         receiverPrototype,
                                                         ZR_FALSE,
                                                         0,
                                                         result);
                if (result->length > 0) {
                    return ZR_TRUE;
                }
            }
            if (append_type_symbol_member_completions_by_name(state,
                                                              analyzer,
                                                              receiverTypeName,
                                                              ZR_FALSE,
                                                              result) ||
                append_receiver_native_type_completions(state,
                                                        projectIndex,
                                                        analyzer,
                                                        ast,
                                                        receiverTypeName,
                                                        ZR_FALSE,
                                                        result)) {
                return ZR_TRUE;
            }
        }
    }

    if (append_receiver_symbol_type_completions(state,
                                                projectIndex,
                                                analyzer,
                                                ast,
                                                receiverSymbol,
                                                wantStatic,
                                                result)) {
        return ZR_TRUE;
    }
    if (append_receiver_name_type_env_completions(state,
                                                 projectIndex,
                                                 analyzer,
                                                 ast,
                                                 receiverName,
                                                 wantStatic,
                                                 result)) {
        return ZR_TRUE;
    }

    {
        SZrSymbol *resolvedClassSymbol = classSymbol;
        TZrSize resolvedBestOffset = 0;

        if (resolvedClassSymbol == ZR_NULL) {
            if (append_imported_type_receiver_completions(state,
                                                          context,
                                                          projectIndex,
                                                          analyzer,
                                                          ast,
                                                          uri,
                                                          content,
                                                          contentLength,
                                                          receiverStart,
                                                          result)) {
                return ZR_TRUE;
            }

            find_construct_initialized_class_symbol_recursive(state,
                                                              analyzer,
                                                              ast,
                                                              content + receiverStart,
                                                              receiverLength,
                                                              cursorOffset,
                                                              &resolvedClassSymbol,
                                                              &resolvedBestOffset);
        }

        if (resolvedClassSymbol == ZR_NULL) {
            return ZR_FALSE;
        }

        append_class_member_completions_recursive(state, analyzer, resolvedClassSymbol, wantStatic, 0, result);
        return result->length > 0;
    }
}

/* 悬停/导航先尊重属性契约的源码符号，再查普通语义定义，避免 getter/setter 吞掉属性身份。 */
SZrSymbol *ZrLanguageServer_Lsp_FindSymbolAtUsageOrDefinition(SZrSemanticAnalyzer *analyzer, SZrFileRange position) {
    if (analyzer == ZR_NULL) {
        return ZR_NULL;
    }

    {
        SZrSymbol *property = ZrLanguageServer_LspPropertyContract_FindSourceSymbolAt(
                analyzer,
                position);
        if (property != ZR_NULL) {
            return property;
        }
    }

    {
        SZrSymbol *definition = ZrLanguageServer_SemanticAnalyzer_GetSymbolAt(analyzer, position);
        if (definition != ZR_NULL) {
            return definition;
        }
    }
    return ZR_NULL;
}

// 更新文档
