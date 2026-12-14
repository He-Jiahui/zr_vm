#include "zr_vm_parser/formatter.h"
#include <stdlib.h>
#include <string.h>

static TZrBool lsp_text_builder_reserve(SZrLspTextBuilder *builder, TZrSize extra) {
    TZrSize required;
    TZrSize nextCapacity;
    TZrChar *nextData;

    if (builder == ZR_NULL) {
        return ZR_FALSE;
    }

    if (extra >= (TZrSize)-1 - builder->length) return ZR_FALSE;
    required = builder->length + extra + 1;
    if (required <= builder->capacity) {
        return ZR_TRUE;
    }

    nextCapacity = builder->capacity > 0 ? builder->capacity : 128;
    while (nextCapacity < required) {
        if (nextCapacity > (TZrSize)-1 / 2) return ZR_FALSE;
        nextCapacity *= 2;
    }

    nextData = (TZrChar *)realloc(builder->data, nextCapacity);
    if (nextData == ZR_NULL) {
        return ZR_FALSE;
    }

    builder->data = nextData;
    builder->capacity = nextCapacity;
    return ZR_TRUE;
}

/* 格式化和导入整理共用追加契约；零长度输入无需读取 text。 */
TZrBool lsp_text_builder_append_range(SZrLspTextBuilder *builder,
                                      const TZrChar *text,
                                      TZrSize length) {
    if (length == 0) {
        return ZR_TRUE;
    }
    if (builder == ZR_NULL || text == ZR_NULL || !lsp_text_builder_reserve(builder, length)) {
        return ZR_FALSE;
    }

    memcpy(builder->data + builder->length, text, length);
    builder->length += length;
    builder->data[builder->length] = '\0';
    return ZR_TRUE;
}

/* 单字符追加保持与文本追加相同的容量及失败处理。 */
TZrBool lsp_text_builder_append_char(SZrLspTextBuilder *builder, TZrChar value) {
    return lsp_text_builder_append_range(builder, &value, 1);
}

/* 未转义的反引号结束整个模板 token。插值里尚未闭合的代码花括号在此补发闭合事件，
 * 使未写完的 `${` 不会让后续真实代码的括号配对错位。 */
static TZrBool lsp_editor_scan_end_template(SZrLspEditorScanState *state,
                                            TZrSize offset,
                                            TZrLspEditorStructuralCharCallback callback,
                                            void *userData) {
    TZrBool ok = ZR_TRUE;

    while (state->interpolationDepth > 0) {
        TZrSize level = state->interpolationDepth - 1;
        while (state->interpolationBraceDepth[level] > 0) {
            state->interpolationBraceDepth[level]--;
            if (ok && callback != ZR_NULL && !callback('}', offset, userData)) {
                ok = ZR_FALSE;
            }
        }
        state->interpolationNested[level] = ZR_FALSE;
        state->interpolationDepth--;
    }
    state->mode = ZR_LSP_EDITOR_SCAN_CODE;
    state->escaped = ZR_FALSE;
    state->templateNested = ZR_FALSE;
    return ok;
}

/* 消费一个词法步进。代码态花括号才回调；模板 `${` 重新进入代码，其定界符不回调。 */
static TZrBool lsp_editor_scan_consume(const TZrChar *content,
                                       TZrSize endOffset,
                                       TZrSize *cursor,
                                       SZrLspEditorScanState *state,
                                       TZrLspEditorStructuralCharCallback callback,
                                       void *userData,
                                       TZrBool *outCodeByte) {
    TZrSize index;
    TZrChar current;

    if (content == ZR_NULL || cursor == ZR_NULL || state == ZR_NULL || *cursor >= endOffset) {
        return ZR_FALSE;
    }

    index = *cursor;
    current = content[index];
    if (outCodeByte != ZR_NULL) {
        *outCodeByte = state->mode == ZR_LSP_EDITOR_SCAN_CODE ? ZR_TRUE : ZR_FALSE;
    }

    /* 插值里的代码、字符串和注释仍在同一个模板 token 内，反引号规则先于各自的词法。 */
    if (state->interpolationDepth > 0 && state->mode != ZR_LSP_EDITOR_SCAN_TEMPLATE_STRING) {
        TZrBool inQuoted = state->mode == ZR_LSP_EDITOR_SCAN_STRING ||
                           state->mode == ZR_LSP_EDITOR_SCAN_CHAR;
        if (current == '`' && !(inQuoted && state->escaped)) {
            if (outCodeByte != ZR_NULL) {
                *outCodeByte = ZR_FALSE;
            }
            *cursor = index + 1;
            return lsp_editor_scan_end_template(state, index, callback, userData);
        }
        if (!inQuoted && current == '\\' && index + 1 < endOffset && content[index + 1] == '`') {
            /* 转义反引号在插值代码里打开嵌套模板；注释里的只是被跳过的文本。 */
            if (outCodeByte != ZR_NULL) {
                *outCodeByte = ZR_FALSE;
            }
            if (state->mode == ZR_LSP_EDITOR_SCAN_CODE) {
                state->mode = ZR_LSP_EDITOR_SCAN_TEMPLATE_STRING;
                state->templateNested = ZR_TRUE;
                state->escaped = ZR_FALSE;
            }
            *cursor = index + 2;
            return ZR_TRUE;
        }
    }

    switch (state->mode) {
        case ZR_LSP_EDITOR_SCAN_CODE:
            if (current == '/' && index + 1 < endOffset && content[index + 1] == '/') {
                state->mode = ZR_LSP_EDITOR_SCAN_LINE_COMMENT;
                *cursor = index + 2;
                return ZR_TRUE;
            }
            if (current == '/' && index + 1 < endOffset && content[index + 1] == '*') {
                state->mode = ZR_LSP_EDITOR_SCAN_BLOCK_COMMENT;
                *cursor = index + 2;
                return ZR_TRUE;
            }
            if (current == '"') {
                state->mode = ZR_LSP_EDITOR_SCAN_STRING;
                state->escaped = ZR_FALSE;
            } else if (current == '\'') {
                state->mode = ZR_LSP_EDITOR_SCAN_CHAR;
                state->escaped = ZR_FALSE;
            } else if (current == '`') {
                state->mode = ZR_LSP_EDITOR_SCAN_TEMPLATE_STRING;
                state->escaped = ZR_FALSE;
            } else if (current == '{') {
                if (state->interpolationDepth > 0) {
                    state->interpolationBraceDepth[state->interpolationDepth - 1]++;
                }
                if (callback != ZR_NULL && !callback(current, index, userData)) {
                    return ZR_FALSE;
                }
            } else if (current == '}') {
                if (state->interpolationDepth > 0 &&
                    state->interpolationBraceDepth[state->interpolationDepth - 1] == 0) {
                    state->interpolationDepth--;
                    state->mode = ZR_LSP_EDITOR_SCAN_TEMPLATE_STRING;
                    state->templateNested = state->interpolationNested[state->interpolationDepth];
                    state->escaped = ZR_FALSE;
                } else {
                    if (state->interpolationDepth > 0) {
                        state->interpolationBraceDepth[state->interpolationDepth - 1]--;
                    }
                    if (callback != ZR_NULL && !callback(current, index, userData)) {
                        return ZR_FALSE;
                    }
                }
            }
            *cursor = index + 1;
            return ZR_TRUE;

        case ZR_LSP_EDITOR_SCAN_LINE_COMMENT:
            if (current == '\n') {
                state->mode = ZR_LSP_EDITOR_SCAN_CODE;
                state->escaped = ZR_FALSE;
            }
            *cursor = index + 1;
            return ZR_TRUE;

        case ZR_LSP_EDITOR_SCAN_BLOCK_COMMENT:
            if (current == '*' && index + 1 < endOffset && content[index + 1] == '/') {
                state->mode = ZR_LSP_EDITOR_SCAN_CODE;
                state->escaped = ZR_FALSE;
                *cursor = index + 2;
                return ZR_TRUE;
            }
            *cursor = index + 1;
            return ZR_TRUE;

        case ZR_LSP_EDITOR_SCAN_STRING:
            if (state->escaped) {
                state->escaped = ZR_FALSE;
            } else if (current == '\\') {
                state->escaped = ZR_TRUE;
            } else if (current == '"' || current == '\n' || current == '\r') {
                state->mode = ZR_LSP_EDITOR_SCAN_CODE;
            }
            *cursor = index + 1;
            return ZR_TRUE;

        case ZR_LSP_EDITOR_SCAN_CHAR:
            if (state->escaped) {
                state->escaped = ZR_FALSE;
            } else if (current == '\\') {
                state->escaped = ZR_TRUE;
            } else if (current == '\'' || current == '\n' || current == '\r') {
                state->mode = ZR_LSP_EDITOR_SCAN_CODE;
            }
            *cursor = index + 1;
            return ZR_TRUE;

        case ZR_LSP_EDITOR_SCAN_TEMPLATE_STRING:
            if (state->escaped) {
                state->escaped = ZR_FALSE;
            } else if (current == '\\') {
                if (state->templateNested && index + 1 < endOffset && content[index + 1] == '`') {
                    /* 转义反引号关闭插值里的嵌套模板，回到外层插值代码。 */
                    state->mode = ZR_LSP_EDITOR_SCAN_CODE;
                    state->templateNested = ZR_FALSE;
                    *cursor = index + 2;
                    return ZR_TRUE;
                }
                state->escaped = ZR_TRUE;
            } else if (current == '`') {
                *cursor = index + 1;
                return lsp_editor_scan_end_template(state, index, callback, userData);
            } else if (current == '$' &&
                       index + 1 < endOffset &&
                       content[index + 1] == '{' &&
                       state->interpolationDepth < ZR_LSP_EDITOR_INTERPOLATION_MAX_DEPTH) {
                state->interpolationBraceDepth[state->interpolationDepth] = 0;
                state->interpolationNested[state->interpolationDepth] = state->templateNested;
                state->templateNested = ZR_FALSE;
                state->interpolationDepth++;
                state->mode = ZR_LSP_EDITOR_SCAN_CODE;
                state->escaped = ZR_FALSE;
                *cursor = index + 2;
                return ZR_TRUE;
            }
            *cursor = index + 1;
            return ZR_TRUE;
    }

    return ZR_FALSE;
}

/* 将花括号作为仅在代码区有效的事件，供缩进和折叠调用者共享。 */
TZrBool lsp_editor_scan_structural_chars(const TZrChar *content,
                                         TZrSize contentLength,
                                         TZrSize startOffset,
                                         TZrSize endOffset,
                                         SZrLspEditorScanState *scanState,
                                         TZrLspEditorStructuralCharCallback callback,
                                         void *userData) {
    SZrLspEditorScanState localState = ZR_LSP_EDITOR_SCAN_STATE_CODE_INIT;
    SZrLspEditorScanState *state = scanState != ZR_NULL ? scanState : &localState;

    if (content == ZR_NULL || startOffset > contentLength) {
        return ZR_FALSE;
    }
    if (endOffset > contentLength) {
        endOffset = contentLength;
    }
    if (endOffset < startOffset) {
        endOffset = startOffset;
    }

    for (TZrSize index = startOffset; index < endOffset;) {
        if (!lsp_editor_scan_consume(content,
                                     endOffset,
                                     &index,
                                     state,
                                     callback,
                                     userData,
                                     ZR_NULL)) {
            return ZR_FALSE;
        }
    }

    return ZR_TRUE;
}

/* 与结构扫描共用词法步进，只把仍处于代码态的字节交给调用方。 */
TZrBool lsp_editor_visit_code_bytes(const TZrChar *content,
                                    TZrSize contentLength,
                                    TZrSize startOffset,
                                    TZrSize endOffset,
                                    SZrLspEditorScanState *scanState,
                                    TZrLspEditorCodeByteCallback callback,
                                    void *userData) {
    SZrLspEditorScanState localState = ZR_LSP_EDITOR_SCAN_STATE_CODE_INIT;
    SZrLspEditorScanState *state = scanState != ZR_NULL ? scanState : &localState;

    if (content == ZR_NULL || startOffset > contentLength) {
        return ZR_FALSE;
    }
    if (endOffset > contentLength) {
        endOffset = contentLength;
    }
    if (endOffset < startOffset) {
        endOffset = startOffset;
    }

    for (TZrSize index = startOffset; index < endOffset;) {
        TZrSize at = index;
        TZrBool codeByte = ZR_FALSE;
        if (!lsp_editor_scan_consume(content,
                                     endOffset,
                                     &index,
                                     state,
                                     ZR_NULL,
                                     ZR_NULL,
                                     &codeByte)) {
            return ZR_FALSE;
        }
        if (codeByte && callback != ZR_NULL && !callback(at, userData)) {
            return ZR_FALSE;
        }
    }

    return ZR_TRUE;
}

/* 文本搜索到候选后再核对词法上下文，避免向编辑器暴露注释/字面量中的假目标。 */
TZrBool lsp_editor_offset_is_code(const TZrChar *content,
                                  TZrSize contentLength,
                                  TZrSize offset) {
    SZrLspEditorScanState scanState = ZR_LSP_EDITOR_SCAN_STATE_CODE_INIT;

    if (content == ZR_NULL || offset > contentLength) {
        return ZR_FALSE;
    }
    if (!lsp_editor_scan_structural_chars(content,
                                          contentLength,
                                          0,
                                          offset,
                                          &scanState,
                                          ZR_NULL,
                                          ZR_NULL)) {
        return ZR_FALSE;
    }

    return scanState.mode == ZR_LSP_EDITOR_SCAN_CODE;
}

static TZrBool lsp_text_builder_append_indent(SZrLspTextBuilder *builder,
                                              TZrInt32 indentLevel,
                                              SZrFormatOptions options) {
    for (TZrInt32 level = 0; level < indentLevel; level++) {
        if (!options.insertSpaces) {
            if (!lsp_text_builder_append_char(builder, '\t')) {
                return ZR_FALSE;
            }
            continue;
        }
        for (TZrInt32 space = 0; space < options.tabSize; space++) {
            if (!lsp_text_builder_append_char(builder, ' ')) {
                return ZR_FALSE;
            }
        }
    }
    return ZR_TRUE;
}

/* code action 与格式化都经此处生成原生编辑；调用方随后用 FreeTextEdits 清理。 */
typedef struct SZrLspIndentScanData {
    TZrInt32 *indent;
} SZrLspIndentScanData;

/* 只消费代码区花括号，确保字符串和注释不改变下一行的缩进提案。 */
static TZrBool lsp_editor_indent_scan_callback(TZrChar value, TZrSize offset, void *userData) {
    SZrLspIndentScanData *data = (SZrLspIndentScanData *)userData;

    ZR_UNUSED_PARAMETER(offset);
    if (data == ZR_NULL || data->indent == ZR_NULL) {
        return ZR_FALSE;
    }

    if (value == '{') {
        (*data->indent)++;
    } else if (value == '}' && *data->indent > 0) {
        (*data->indent)--;
    }
    return ZR_TRUE;
}

/* 区间格式化从此前的完整文档重建缩进状态，防止选中段丢失外层块级。 */
static TZrInt32 lsp_editor_indent_before_offset(const TZrChar *content,
                                                TZrSize contentLength,
                                                TZrSize offset,
                                                SZrLspEditorScanState *scanState) {
    TZrInt32 indent = 0;
    SZrLspIndentScanData data;

    if (scanState != ZR_NULL) {
        memset(scanState, 0, sizeof(*scanState));
        scanState->mode = ZR_LSP_EDITOR_SCAN_CODE;
    }
    if (content == ZR_NULL) {
        return indent;
    }
    if (offset > contentLength) {
        offset = contentLength;
    }

    data.indent = &indent;
    (void)lsp_editor_scan_structural_chars(content,
                                           contentLength,
                                           0,
                                           offset,
                                           scanState,
                                           lsp_editor_indent_scan_callback,
                                           &data);
    return indent;
}

/* 全文和区间格式化共享逐行文本提案；结果为 malloc 缓冲，由入口转成 VM 编辑后释放。 */
TZrChar *ZrParser_FormatSegment(const TZrChar *content,
                                          TZrSize contentLength,
                                          TZrSize startOffset,
                                          TZrSize endOffset,
                                          SZrFormatOptions options,
                                          TZrSize *outLength) {
    SZrLintConfig config = {.tabSize = options.tabSize, .insertSpaces = options.insertSpaces,
                           .trimTrailingWhitespace = ZR_TRUE};
    return ZrParser_LintSegment(content, contentLength, startOffset, endOffset, config, outLength, NULL, NULL);
}

TZrChar *ZrParser_LintSegment(const TZrChar *content, TZrSize contentLength,
                             TZrSize startOffset, TZrSize endOffset, SZrLintConfig config,
                             TZrSize *outLength, FZrLintReport report, void *user) {
    SZrFormatOptions options = {config.tabSize, config.insertSpaces};
    SZrLspTextBuilder builder = {0};
    TZrSize cursor;
    TZrInt32 indent;
    SZrLspEditorScanState scanState;

    if (outLength != ZR_NULL) {
        *outLength = 0;
    }
    if (options.tabSize < 1 || options.tabSize > 32 || content == ZR_NULL || outLength == ZR_NULL || startOffset > contentLength) {
        return ZR_NULL;
    }
    if (endOffset > contentLength) {
        endOffset = contentLength;
    }
    if (endOffset < startOffset) {
        endOffset = startOffset;
    }

    indent = lsp_editor_indent_before_offset(content, contentLength, startOffset, &scanState);
    cursor = startOffset;
    while (cursor < endOffset) {
        TZrSize lineStart = cursor;
        TZrSize lineEnd = cursor;
        TZrSize trimStart;
        TZrSize trimEnd;
        TZrSize newlineStart;
        TZrSize newlineLength = 0;

        while (lineEnd < endOffset && content[lineEnd] != '\n') {
            lineEnd++;
        }
        newlineStart = lineEnd;
        if (lineEnd < endOffset && content[lineEnd] == '\n') {
            newlineLength = 1;
            if (lineEnd > lineStart && content[lineEnd - 1] == '\r') {
                newlineStart = lineEnd - 1;
                newlineLength = 2;
                lineEnd = newlineStart;
            }
        }

        if (report && config.maxLineLength > 0) {
            TZrSize columns = 0;
            for (TZrSize at = lineStart; at < lineEnd; ++at) {
                if (((unsigned char)content[at] & 0xc0) == 0x80) continue;
                if (++columns > (TZrSize)config.maxLineLength) {
                    report(user, "zrlint.maxLineLength", "Line exceeds maxLineLength", at, lineEnd, NULL, 0);
                    break;
                }
            }
        }
        trimStart = lineStart;
        trimEnd = lineEnd;
        /* 行首已在多行模板文本或块注释内部：整行是字面内容，原样保留（不剪空白、不加缩进、
         * 不做行首 `}` 降级），只推进扫描状态，让行内闭合的模板或插值继续影响后续行。
         * 置 trimEnd = trimStart 使下方代码行路径跳过本行。 */
        if (scanState.mode == ZR_LSP_EDITOR_SCAN_STRING || scanState.mode == ZR_LSP_EDITOR_SCAN_CHAR ||
            scanState.mode == ZR_LSP_EDITOR_SCAN_TEMPLATE_STRING ||
            scanState.mode == ZR_LSP_EDITOR_SCAN_BLOCK_COMMENT) {
            SZrLspIndentScanData literalData;

            literalData.indent = &indent;
            if (!lsp_text_builder_append_range(&builder, content + lineStart, lineEnd - lineStart) ||
                !lsp_editor_scan_structural_chars(content,
                                                  contentLength,
                                                  lineStart,
                                                  lineEnd,
                                                  &scanState,
                                                  lsp_editor_indent_scan_callback,
                                                  &literalData)) {
                free(builder.data);
                return ZR_NULL;
            }
            trimEnd = trimStart;
        }
        while (trimStart < trimEnd &&
               (content[trimStart] == ' ' || content[trimStart] == '\t')) {
            trimStart++;
        }
        while (trimEnd > trimStart &&
               (content[trimEnd - 1] == ' ' || content[trimEnd - 1] == '\t')) {
            trimEnd--;
        }

        if (trimStart == lineEnd && lineEnd > lineStart) {
            if (!config.trimTrailingWhitespace) {
                if (!lsp_text_builder_append_range(&builder, content + lineStart, lineEnd - lineStart)) goto fail;
            } else if (report) {
                report(user, "zrlint.trailingWhitespace", "Remove trailing whitespace", lineStart, lineEnd, "", 0);
            }
        } else if (trimStart < trimEnd) {
            TZrSize scanStart = trimStart;
            SZrLspIndentScanData data;

            /* 闭合块须先降低该行缩进，再让剩余结构字符更新后续行的状态。
             * 插值结束的 `}` 不是代码块，必须留给扫描器切回模板，不能提前吞掉。 */
            if (scanState.mode == ZR_LSP_EDITOR_SCAN_CODE && content[trimStart] == '}') {
                TZrBool closesInterpolation = scanState.interpolationDepth > 0 &&
                                              scanState.interpolationBraceDepth[scanState.interpolationDepth - 1] == 0;
                if (!closesInterpolation) {
                    if (indent > 0) {
                        indent--;
                    }
                    if (scanState.interpolationDepth > 0) {
                        scanState.interpolationBraceDepth[scanState.interpolationDepth - 1]--;
                    }
                    scanStart++;
                }
            }

            TZrSize prefix = builder.length;
            /* Bound expansion for deeply nested, incomplete editor buffers. */
            if (indent > 4096 || (prefix > 1024 * 1024 && prefix / 64 > contentLength) ||
                !lsp_text_builder_append_indent(&builder, indent, options)) goto fail;
            TZrSize width = builder.length - prefix;
            const char *spaces = width ? builder.data + prefix : "";
            if (report && (width != trimStart - lineStart || memcmp(content + lineStart, spaces, width))) {
                report(user, "zrlint.indentation", "Fix indentation", lineStart, trimStart, spaces, width);
            }
            /* Scan to the physical end so literal whitespace survives. Only add spaces
             * at code tokens, never between the bytes of a compound operator. */
            data.indent = &indent;
            TZrSize copied = trimStart;
            for (TZrSize p = scanStart; p < lineEnd;) {
                if (scanState.mode == ZR_LSP_EDITOR_SCAN_CODE && !scanState.interpolationDepth && p < trimEnd) {
                    char before = p > trimStart ? content[p - 1] : ' ';
                    char after = p + 1 < trimEnd ? content[p + 1] : ' ';
                    TZrBool comma = config.spaceAfterComma && content[p] == ',' && !strchr(" \t)]}", after);
                    TZrBool equals = config.spaceAroundAssignment && content[p] == '=' &&
                                     !strchr("+-*/%!=<>", before) && after != '=' && after != '>';
                    TZrBool left = equals && before != ' ' && before != '\t';
                    TZrBool right = comma || (equals && after != ' ' && after != '\t');
                    if (left || right) {
                        const char *edit = comma ? ", " : left ? (right ? " = " : " =") : "= ";
                        if (!lsp_text_builder_append_range(&builder, content + copied, p - copied) ||
                            !lsp_text_builder_append_range(&builder, edit, strlen(edit))) goto fail;
                        if (report) report(user, comma ? "zrlint.spaceAfterComma" : "zrlint.spaceAroundAssignment",
                                           comma ? "Add space after comma" : "Add space around assignment",
                                           p, p + 1, edit, strlen(edit));
                        copied = p + 1;
                    }
                }
                if (!lsp_editor_scan_consume(content, lineEnd, &p, &scanState,
                                             lsp_editor_indent_scan_callback, &data, NULL)) goto fail;
            }
            if (!lsp_text_builder_append_range(&builder, content + copied, trimEnd - copied)) goto fail;
            if (trimEnd < lineEnd) {
                if (!config.trimTrailingWhitespace || scanState.mode == ZR_LSP_EDITOR_SCAN_TEMPLATE_STRING ||
                    scanState.mode == ZR_LSP_EDITOR_SCAN_BLOCK_COMMENT || scanState.mode == ZR_LSP_EDITOR_SCAN_STRING ||
                    scanState.mode == ZR_LSP_EDITOR_SCAN_CHAR) {
                    if (!lsp_text_builder_append_range(&builder, content + trimEnd, lineEnd - trimEnd)) goto fail;
                } else if (report) {
                    report(user, "zrlint.trailingWhitespace", "Remove trailing whitespace", trimEnd, lineEnd, "", 0);
                }
            }
        }

        if (newlineLength > 0 &&
            !lsp_text_builder_append_range(&builder, content + newlineStart, newlineLength)) {
            free(builder.data);
            return ZR_NULL;
        }
        if (newlineLength > 0) {
            /* Consume the newline too: an escaped LF continues a quoted literal. */
            if (!lsp_editor_scan_structural_chars(content, contentLength, newlineStart,
                    newlineStart + newlineLength, &scanState, NULL, NULL)) goto fail;
        }
        cursor = lineEnd + newlineLength;
    }

    if (config.insertFinalNewline && endOffset == contentLength && builder.length &&
        builder.data[builder.length - 1] != '\n' && scanState.mode != ZR_LSP_EDITOR_SCAN_TEMPLATE_STRING &&
        scanState.mode != ZR_LSP_EDITOR_SCAN_STRING && scanState.mode != ZR_LSP_EDITOR_SCAN_CHAR) {
        const char *first = memchr(content, '\n', contentLength);
        const char *eol = first && first > content && first[-1] == '\r' ? "\r\n" : "\n";
        if (!lsp_text_builder_append_range(&builder, eol, strlen(eol))) goto fail;
        if (report) report(user, "zrlint.finalNewline", "Insert final newline", endOffset, endOffset, eol, strlen(eol));
    }

    if (builder.data == ZR_NULL) {
        builder.data = (TZrChar *)malloc(1);
        if (builder.data == ZR_NULL) {
            return ZR_NULL;
        }
        builder.data[0] = '\0';
    }

    *outLength = builder.length;
    return builder.data;
fail:
    free(builder.data);
    return NULL;
}
