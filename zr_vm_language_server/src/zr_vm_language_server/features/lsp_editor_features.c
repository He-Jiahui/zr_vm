#include "features/lsp_editor_features_internal.h"
#include "semantic/query/lsp_semantic_implementation_query.h"
#include "zr_vm_parser/legacy_migration.h"
#include "zr_vm_language_server/lsp_uri.h"
#include "interface/lsp_interface_internal.h"

#include <stdlib.h>
#include <string.h>

/* 统一编辑结果的 VM 字符串创建路径，供 CodeLens、链接和 code action 使用。 */
SZrString *lsp_editor_create_string(SZrState *state, const TZrChar *text, TZrSize length) {
    if (state == ZR_NULL || text == ZR_NULL) {
        return ZR_NULL;
    }
    return ZrCore_String_Create(state, (TZrNativeString)text, length);
}

/* 只定位增量解析器中的版本；调用者不能把该句柄当成内容的长期所有权。 */
SZrFileVersion *lsp_editor_get_file_version(SZrLspContext *context, SZrString *uri) {
    if (context == ZR_NULL || context->parser == ZR_NULL || uri == ZR_NULL) {
        return ZR_NULL;
    }
    return ZrLanguageServer_IncrementalParser_GetFileVersion(context->parser, uri);
}

/* 格式化和选择范围从同一版本的 owned 内容取数，所有成功路径都须配对 Free。 */
static TZrBool lsp_editor_acquire_content_snapshot(SZrState *state,
                                                   SZrLspContext *context,
                                                   SZrString *uri,
                                                   SZrFileVersionContentSnapshot *outSnapshot) {
    SZrFileVersion *fileVersion;

    if (state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL || outSnapshot == ZR_NULL) {
        return ZR_FALSE;
    }

    fileVersion = lsp_editor_get_file_version(context, uri);
    return ZrLanguageServer_FileVersionContentSnapshot_Acquire(state, fileVersion, outSnapshot);
}

/* 格式化入口复用解析器迁移计划过滤已登记的旧语法，避免自动改写这些输入。 */
static TZrBool lsp_editor_source_is_current_syntax(
        SZrState *state,
        SZrString *uri,
        const TZrChar *content,
        TZrSize contentLength,
        TZrBool *outIsCurrent) {
    SZrLegacyMigrationPlan plan = {0};

    if (state == ZR_NULL || uri == ZR_NULL || content == ZR_NULL ||
        outIsCurrent == ZR_NULL) {
        return ZR_FALSE;
    }
    *outIsCurrent = ZR_FALSE;
    if (!ZrParser_LegacyMigration_PlanSource(
                state, content, contentLength, uri, &plan)) {
        return ZR_FALSE;
    }
    *outIsCurrent = plan.items.length == 0U;
    ZrParser_LegacyMigration_PlanFree(state, &plan);
    return ZR_TRUE;
}

/* 格式化、折叠和编辑提案共用此投影，输入偏移必须属于同一份快照。 */
SZrLspPosition lsp_editor_position_from_offset(const TZrChar *content,
                                               TZrSize contentLength,
                                               TZrSize offset) {
    return ZrLanguageServer_LspPositionCodec_ByteOffsetToUtf16Position(content, contentLength, offset);
}

/* 按整行规划编辑的入口先对齐行首；越界请求被限制在文末。 */
TZrSize lsp_editor_line_start_offset(const TZrChar *content,
                                     TZrSize contentLength,
                                     TZrInt32 line) {
    TZrInt32 currentLine = 0;

    if (content == ZR_NULL || line <= 0) {
        return 0;
    }

    for (TZrSize index = 0; index < contentLength; index++) {
        if (content[index] == '\n') {
            currentLine++;
            if (currentLine == line) {
                return index + 1;
            }
        }
    }

    return contentLength;
}

/* 与行首 helper 配对，保持替换区间不含 CRLF，除非上层显式扩到下一行。 */
TZrSize lsp_editor_line_end_offset(const TZrChar *content,
                                   TZrSize contentLength,
                                   TZrInt32 line) {
    TZrSize offset = lsp_editor_line_start_offset(content, contentLength, line);

    while (offset < contentLength && content[offset] != '\n') {
        offset++;
    }
    if (offset > 0 && content[offset - 1] == '\r') {
        offset--;
    }
    return offset;
}

/* 全文格式化返回单个替换编辑，范围须覆盖输入快照的整个可见文档。 */
static SZrLspRange lsp_editor_full_document_range(const TZrChar *content, TZrSize contentLength) {
    SZrLspRange range;
    range.start.line = 0;
    range.start.character = 0;
    range.end = lsp_editor_position_from_offset(content, contentLength, contentLength);
    return range;
}

/* 把字节范围交给编辑器协议；列号沿用同一份快照的 UTF-16 编解码。 */
SZrLspRange lsp_editor_range_from_offsets(const TZrChar *content,
                                          TZrSize contentLength,
                                          TZrSize startOffset,
                                          TZrSize endOffset) {
    SZrLspRange range;
    range.start = lsp_editor_position_from_offset(content, contentLength, startOffset);
    range.end = lsp_editor_position_from_offset(content, contentLength, endOffset);
    return range;
}

/* 临时格式化输出在转成 VM 字符串前使用 malloc 所有权，失败时保留旧缓冲。 */
#define ZR_LSP_FORMATTING_DEFAULT_TAB_SIZE 4
#define ZR_LSP_FORMATTING_MAX_TAB_SIZE 32

/* NULL 保持既有四空格；显式选项只接受 1 到 32 的 tabSize，其余回退到默认宽度。 */
static SZrLspFormattingOptions lsp_editor_formatting_options_or_default(
        const SZrLspFormattingOptions *options) {
    SZrLspFormattingOptions resolved;

    resolved.tabSize = ZR_LSP_FORMATTING_DEFAULT_TAB_SIZE;
    resolved.insertSpaces = ZR_TRUE;
    if (options == ZR_NULL) {
        return resolved;
    }
    if (options->tabSize >= 1 && options->tabSize <= ZR_LSP_FORMATTING_MAX_TAB_SIZE) {
        resolved.tabSize = options->tabSize;
    }
    resolved.insertSpaces = options->insertSpaces ? ZR_TRUE : ZR_FALSE;
    return resolved;
}

/* 缩进深度由调用方确定；insertSpaces 为假时每级写一个制表符。 */
TZrBool lsp_editor_append_text_edit(SZrState *state,
                                    SZrArray *result,
                                    SZrLspRange range,
                                    const TZrChar *newText,
                                    TZrSize newTextLength) {
    SZrLspTextEdit *edit;

    if (state == ZR_NULL || result == ZR_NULL || newText == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!result->isValid) {
        ZrCore_Array_Init(state, result, sizeof(SZrLspTextEdit *), ZR_LSP_SMALL_ARRAY_INITIAL_CAPACITY);
    }

    edit = (SZrLspTextEdit *)ZrCore_Memory_RawMalloc(state->global, sizeof(SZrLspTextEdit));
    if (edit == ZR_NULL) {
        return ZR_FALSE;
    }

    edit->range = range;
    edit->newText = lsp_editor_create_string(state, newText, newTextLength);
    if (edit->newText == ZR_NULL) {
        ZrCore_Memory_RawFree(state->global, edit, sizeof(SZrLspTextEdit));
        return ZR_FALSE;
    }

    ZrCore_Array_Push(state, result, &edit);
    return ZR_TRUE;
}

/* 折叠式扫描回调的短期上下文；只在一次扫描调用期间借用 indent。 */
/* 片段末尾不带 LF 的 \r 既不是 LF 也不是 CRLF，共享 codec 也不把它计成一列：
 * 编辑范围的终点会落在它前面。把片段终点收到这些 \r 之前，替换文本才与范围对应同一段字节，
 * 否则客户端应用编辑后会多出一个 \r。 */
static TZrSize lsp_editor_trim_trailing_lone_cr(const TZrChar *content,
                                                TZrSize startOffset,
                                                TZrSize endOffset) {
    while (endOffset > startOffset && content[endOffset - 1] == '\r') {
        endOffset--;
    }
    return endOffset;
}

/* No config preserves the caller's FormattingOptions and keeps diagnostics opt-in. */
static const char *lint_settings(SZrFileVersion *file, SZrLintConfig *config, TZrBool *found) {
    *found = ZR_FALSE;
    if (!file) return NULL;
    if (file->hasClientLintConfig) {
        *found = ZR_TRUE;
        if (!file->clientLintError) *config = file->clientLintConfig;
        return file->clientLintError;
    }
    char path[ZR_LIBRARY_MAX_PATH_LENGTH], resolved[ZR_LIBRARY_MAX_PATH_LENGTH];
    if (!ZrLanguageServer_LspUri_FileToNativePath(file->uri, path, sizeof(path))) return NULL;
    const char *suffix = strrchr(path, '.');
    if (!suffix || strcmp(suffix, ".zr")) return NULL;
    SZrLintConfig settings;
    const char *error = ZrLint_LoadConfig(path, NULL, &settings, resolved);
    if (!error && *resolved) {
        *found = ZR_TRUE;
        *config = settings;
    }
    return error;
}

typedef struct LintTarget {
    SZrState *state;
    SZrArray *result;
    SZrLspLineIndex lines;
    SZrFileVersionContentSnapshot snapshot;
    TZrSize count;
} LintTarget;

static void append_lint_issue(void *user, const char *code, const char *message, TZrSize start,
                              TZrSize end, const char *replacement, TZrSize length) {
    LintTarget *target = user;
    SZrState *state = target->state;
    if (target->count++ >= 500) return;
    SZrLspDiagnostic *issue = ZrCore_Memory_RawMalloc(state->global, sizeof(*issue));
    if (!issue) return;
    memset(issue, 0, sizeof(*issue));
    issue->severity = !strcmp(code, "zrlint.config") ? 1 : 2;
    issue->code = lsp_editor_create_string(state, code, strlen(code));
    issue->message = lsp_editor_create_string(state, message, strlen(message));
    SZrFileVersionContentSnapshot *s = &target->snapshot;
    issue->range.start = ZrLanguageServer_LspLineIndex_ByteOffsetToUtf16Position(&target->lines, s->content, s->contentLength, start);
    issue->range.end = ZrLanguageServer_LspLineIndex_ByteOffsetToUtf16Position(&target->lines, s->content, s->contentLength, end);
    if (replacement && ZrCore_Array_TryInit(state, &issue->fixes, sizeof(SZrLspDiagnosticFix), 1)) {
        SZrLspDiagnosticFix fix = {issue->message, issue->range, lsp_editor_create_string(state, replacement, length),
                                   ZR_DIAGNOSTIC_FIX_MACHINE_APPLICABLE};
        if (fix.editText) ZrCore_Array_TryPush(state, &issue->fixes, &fix);
    }
    if (!issue->message || !issue->code || !ZrCore_Array_TryPush(state, target->result, &issue)) {
        if (issue->fixes.isValid) ZrCore_Array_Free(state, &issue->fixes);
        ZrCore_Memory_RawFree(state->global, issue, sizeof(*issue));
    }
}

void lsp_append_lint_diagnostics(SZrState *state, SZrFileVersion *file, SZrArray *result) {
    SZrLintConfig config;
    TZrBool found;
    const char *error = lint_settings(file, &config, &found);
    if (!found && !error) return;
    LintTarget target = {.state = state, .result = result};
    SZrFileVersionContentSnapshot *s = &target.snapshot;
    if (!ZrLanguageServer_FileVersionContentSnapshot_Acquire(state, file, s)) return;
    if (error) {
        append_lint_issue(&target, "zrlint.config", error, 0, 0, NULL, 0);
    } else {
        TZrSize length;
        ZrLanguageServer_LspLineIndex_Build(state, &target.lines, s->content, s->contentLength);
        free(ZrParser_LintSegment(s->content, s->contentLength, 0, s->contentLength, config,
                                  &length, append_lint_issue, &target));
        ZrLanguageServer_LspLineIndex_Free(state, &target.lines);
    }
    ZrLanguageServer_FileVersionContentSnapshot_Free(state, s);
}

static char *format_snapshot(SZrLspContext *context, SZrFileVersionContentSnapshot *snapshot,
                             TZrSize start, TZrSize end, SZrLspFormattingOptions options, TZrSize *length) {
    SZrLintConfig config = {.tabSize = options.tabSize, .insertSpaces = options.insertSpaces,
                           .trimTrailingWhitespace = ZR_TRUE};
    TZrBool found;
    if (lint_settings(lsp_editor_get_file_version(context, snapshot->uri), &config, &found)) return NULL;
    return ZrParser_LintSegment(snapshot->content, snapshot->contentLength, start, end, config, length, NULL, NULL);
}

/**
 * @brief 供 stdio、WASM 和测试请求全文格式化；未检出旧语法迁移项且文本有差异时追加单个编辑。
 * @note result 可为已初始化数组；无修改时成功返回空增量，调用方须用 FreeTextEdits 清理。
 * @note options 为 NULL 时使用四空格；换行符按原文的 LF 或 CRLF 逐行保留。
 * @note 文末不带 LF 的 \r 留在编辑之外，原样保留。
 */
TZrBool ZrLanguageServer_Lsp_GetFormatting(SZrState *state,
                                           SZrLspContext *context,
                                           SZrString *uri,
                                           const SZrLspFormattingOptions *options,
                                           SZrArray *result) {
    SZrFileVersionContentSnapshot snapshot;
    SZrLspFormattingOptions resolvedOptions;
    TZrChar *formatted;
    TZrSize formattedLength;
    TZrSize formatEnd;
    SZrLspRange range;
    TZrBool isCurrentSyntax;

    if (state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!result->isValid) {
        ZrCore_Array_Init(state, result, sizeof(SZrLspTextEdit *), ZR_LSP_SMALL_ARRAY_INITIAL_CAPACITY);
    }

    if (!lsp_editor_acquire_content_snapshot(state, context, uri, &snapshot)) {
        return ZR_FALSE;
    }
    if (!lsp_editor_source_is_current_syntax(
                state,
                uri,
                snapshot.content,
                snapshot.contentLength,
                &isCurrentSyntax)) {
        ZrLanguageServer_FileVersionContentSnapshot_Free(state, &snapshot);
        return ZR_FALSE;
    }
    if (!isCurrentSyntax) {
        ZrLanguageServer_FileVersionContentSnapshot_Free(state, &snapshot);
        return ZR_TRUE;
    }

    resolvedOptions = lsp_editor_formatting_options_or_default(options);
    formatEnd = lsp_editor_trim_trailing_lone_cr(snapshot.content, 0, snapshot.contentLength);
    formatted = format_snapshot(context, &snapshot, 0, formatEnd, resolvedOptions, &formattedLength);
    if (formatted == ZR_NULL) {
        ZrLanguageServer_FileVersionContentSnapshot_Free(state, &snapshot);
        return ZR_FALSE;
    }

    if (formattedLength == formatEnd &&
        memcmp(formatted, snapshot.content, formattedLength) == 0) {
        free(formatted);
        ZrLanguageServer_FileVersionContentSnapshot_Free(state, &snapshot);
        return ZR_TRUE;
    }

    /* 文末的 \r 不占列，全文范围的终点与 formatEnd 是同一个位置。 */
    range = lsp_editor_full_document_range(snapshot.content, snapshot.contentLength);
    if (!lsp_editor_append_text_edit(state, result, range, formatted, formattedLength)) {
        free(formatted);
        ZrLanguageServer_FileVersionContentSnapshot_Free(state, &snapshot);
        return ZR_FALSE;
    }

    free(formatted);
    ZrLanguageServer_FileVersionContentSnapshot_Free(state, &snapshot);
    return ZR_TRUE;
}

/**
 * @brief 供 stdio 单区间和多区间适配器请求整行范围格式化。
 * @note 结果替换区间会扩到整行并包含该行的 LF 或 CRLF；多区间调用方须先合并相交行。
 * @note options 与全文格式化共用；NULL 表示四空格。文末不带 LF 的 \r 留在编辑之外。
 */
TZrBool ZrLanguageServer_Lsp_GetRangeFormatting(SZrState *state,
                                                SZrLspContext *context,
                                                SZrString *uri,
                                                SZrLspRange range,
                                                const SZrLspFormattingOptions *options,
                                                SZrArray *result) {
    SZrFileVersionContentSnapshot snapshot;
    SZrLspFormattingOptions resolvedOptions;
    TZrSize startOffset;
    TZrSize endOffset;
    TZrChar *formatted;
    TZrSize formattedLength;
    SZrLspRange editRange;
    TZrBool isCurrentSyntax;

    if (state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!result->isValid) {
        ZrCore_Array_Init(state, result, sizeof(SZrLspTextEdit *), ZR_LSP_SMALL_ARRAY_INITIAL_CAPACITY);
    }

    if (!lsp_editor_acquire_content_snapshot(state, context, uri, &snapshot)) {
        return ZR_FALSE;
    }
    if (!lsp_editor_source_is_current_syntax(
                state,
                uri,
                snapshot.content,
                snapshot.contentLength,
                &isCurrentSyntax)) {
        ZrLanguageServer_FileVersionContentSnapshot_Free(state, &snapshot);
        return ZR_FALSE;
    }
    if (!isCurrentSyntax) {
        ZrLanguageServer_FileVersionContentSnapshot_Free(state, &snapshot);
        return ZR_TRUE;
    }

    startOffset = lsp_editor_line_start_offset(snapshot.content, snapshot.contentLength, range.start.line);
    endOffset = lsp_editor_line_end_offset(snapshot.content, snapshot.contentLength, range.end.line);
    /* 只把成对的 CRLF 或单独的 LF 纳入替换；文末不带 LF 的 \r 留在编辑之外。 */
    if (endOffset + 1 < snapshot.contentLength &&
        snapshot.content[endOffset] == '\r' &&
        snapshot.content[endOffset + 1] == '\n') {
        endOffset += 2;
    } else if (endOffset < snapshot.contentLength && snapshot.content[endOffset] == '\n') {
        endOffset++;
    } else {
        endOffset = lsp_editor_trim_trailing_lone_cr(snapshot.content, startOffset, endOffset);
    }
    /* 起始行越过文末时行尾 helper 可能退到文末 \r 之前；空片段不能算成负长度。 */
    if (endOffset < startOffset) {
        endOffset = startOffset;
    }

    resolvedOptions = lsp_editor_formatting_options_or_default(options);
    formatted = format_snapshot(context, &snapshot, startOffset, endOffset, resolvedOptions, &formattedLength);
    if (formatted == ZR_NULL) {
        ZrLanguageServer_FileVersionContentSnapshot_Free(state, &snapshot);
        return ZR_FALSE;
    }

    if (formattedLength == endOffset - startOffset &&
        memcmp(formatted, snapshot.content + startOffset, formattedLength) == 0) {
        free(formatted);
        ZrLanguageServer_FileVersionContentSnapshot_Free(state, &snapshot);
        return ZR_TRUE;
    }

    editRange = lsp_editor_range_from_offsets(snapshot.content,
                                              snapshot.contentLength,
                                              startOffset,
                                              endOffset);
    if (!lsp_editor_append_text_edit(state, result, editRange, formatted, formattedLength)) {
        free(formatted);
        ZrLanguageServer_FileVersionContentSnapshot_Free(state, &snapshot);
        return ZR_FALSE;
    }

    free(formatted);
    ZrLanguageServer_FileVersionContentSnapshot_Free(state, &snapshot);
    return ZR_TRUE;
}

/* 选择范围的最小层只按 ASCII 标识符字符扩展；由更大层覆盖整行。 */
/* TODO: 语言词法器可接受的非 ASCII 标识符边界是否也应作为最小选择层，需与 parser 规则核对。 */
static TZrBool lsp_editor_is_word_char(TZrChar value) {
    return (value >= 'a' && value <= 'z') ||
           (value >= 'A' && value <= 'Z') ||
           (value >= '0' && value <= '9') ||
           value == '_';
}

/* 选择范围的祖先必须包含后代；相等范围不另开一层。比较使用与响应相同的列坐标。 */
static int lsp_editor_compare_position(SZrLspPosition left, SZrLspPosition right) {
    if (left.line != right.line) {
        return left.line < right.line ? -1 : 1;
    }
    if (left.character != right.character) {
        return left.character < right.character ? -1 : 1;
    }
    return 0;
}

static TZrBool lsp_editor_range_contains(SZrLspRange outer, SZrLspRange inner) {
    return lsp_editor_compare_position(outer.start, inner.start) <= 0 &&
           lsp_editor_compare_position(outer.end, inner.end) >= 0;
}

static TZrBool lsp_editor_range_strictly_contains(SZrLspRange outer, SZrLspRange inner) {
    return lsp_editor_range_contains(outer, inner) &&
           (lsp_editor_compare_position(outer.start, inner.start) != 0 ||
            lsp_editor_compare_position(outer.end, inner.end) != 0);
}

/* 选择范围的块候选只接受代码态花括号。超出深度的开括号与对应闭括号成对丢弃。 */
typedef struct SZrLspSelectionBlockScan {
    TZrSize stack[ZR_LSP_AST_RECURSION_MAX_DEPTH];
    TZrSize stackLength;
    TZrSize discarded;
    TZrSize offset;
    TZrSize lineStart;
    TZrSize lineEnd;
    TZrSize bestStart;
    TZrSize bestEnd;
    TZrBool found;
} SZrLspSelectionBlockScan;

static TZrBool lsp_editor_selection_block_callback(TZrChar value, TZrSize braceOffset, void *userData) {
    SZrLspSelectionBlockScan *data = (SZrLspSelectionBlockScan *)userData;

    if (data == ZR_NULL) {
        return ZR_FALSE;
    }
    if (value == '{') {
        if (data->stackLength < ZR_LSP_AST_RECURSION_MAX_DEPTH) {
            data->stack[data->stackLength++] = braceOffset;
        } else {
            data->discarded++;
        }
        return ZR_TRUE;
    }
    if (value != '}') {
        return ZR_TRUE;
    }
    if (data->discarded > 0) {
        data->discarded--;
        return ZR_TRUE;
    }
    if (data->stackLength == 0) {
        return ZR_TRUE;
    }

    {
        TZrSize openOffset = data->stack[--data->stackLength];
        TZrBool containsOffset = openOffset <= data->offset && data->offset <= braceOffset;
        TZrBool opensOnLine = openOffset >= data->lineStart &&
                              openOffset <= data->lineEnd &&
                              braceOffset >= data->offset;
        if ((containsOffset || opensOnLine) && (!data->found || openOffset > data->bestStart)) {
            data->bestStart = openOffset;
            data->bestEnd = braceOffset + 1;
            data->found = ZR_TRUE;
        }
    }
    return ZR_TRUE;
}

/* 为选择范围找最近的花括号块，调用结果会成为整行范围的上层候选。 */
static TZrBool lsp_editor_find_selection_block_range(const TZrChar *content,
                                                     TZrSize contentLength,
                                                     TZrSize offset,
                                                     TZrSize lineStart,
                                                     TZrSize lineEnd,
                                                     SZrLspRange *outRange) {
    SZrLspEditorScanState scanState = ZR_LSP_EDITOR_SCAN_STATE_CODE_INIT;
    SZrLspSelectionBlockScan data;

    if (content == ZR_NULL || outRange == ZR_NULL) {
        return ZR_FALSE;
    }

    memset(&data, 0, sizeof(data));
    data.offset = offset;
    data.lineStart = lineStart;
    data.lineEnd = lineEnd;
    if (!lsp_editor_scan_structural_chars(content,
                                          contentLength,
                                          0,
                                          contentLength,
                                          &scanState,
                                          lsp_editor_selection_block_callback,
                                          &data) ||
        !data.found) {
        return ZR_FALSE;
    }

    *outRange = lsp_editor_range_from_offsets(content, contentLength, data.bestStart, data.bestEnd);
    return ZR_TRUE;
}

/**
 * @brief 为 stdio 和 WASM 的每个光标生成词层及可用的行、块上层选择建议。
 * @note 输入 positions 在调用期间借用；输出与输入顺序一致，由 FreeSelectionRanges 回收。
 */
TZrBool ZrLanguageServer_Lsp_GetSelectionRanges(SZrState *state,
                                                SZrLspContext *context,
                                                SZrString *uri,
                                                const SZrLspPosition *positions,
                                                TZrSize positionCount,
                                                SZrArray *result) {
    SZrFileVersionContentSnapshot snapshot;

    if (state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL ||
        positions == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }
    if (!result->isValid) {
        ZrCore_Array_Init(state, result, sizeof(SZrLspSelectionRange *), ZR_LSP_ARRAY_INITIAL_CAPACITY);
    }

    if (!lsp_editor_acquire_content_snapshot(state, context, uri, &snapshot)) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < positionCount; index++) {
        SZrLspSelectionRange *selection;
        TZrSize offset = ZrLanguageServer_Lsp_CalculateOffsetFromLineColumn(snapshot.content,
                                                                            snapshot.contentLength,
                                                                            positions[index].line,
                                                                            positions[index].character);
        TZrSize wordStart = offset;
        TZrSize wordEnd = offset;
        TZrSize lineStart = lsp_editor_line_start_offset(snapshot.content,
                                                         snapshot.contentLength,
                                                         positions[index].line);
        TZrSize lineEnd = lsp_editor_line_end_offset(snapshot.content,
                                                     snapshot.contentLength,
                                                     positions[index].line);
        TZrSize blockSearchLineStart = lineStart;
        TZrSize blockSearchLineEnd = lineEnd;
        SZrLspRange blockRange;
        TZrBool hasBlockRange;

        while (wordStart > lineStart && lsp_editor_is_word_char(snapshot.content[wordStart - 1])) {
            wordStart--;
        }
        while (wordEnd < lineEnd && lsp_editor_is_word_char(snapshot.content[wordEnd])) {
            wordEnd++;
        }
        if (wordEnd == wordStart && wordEnd < lineEnd) {
            wordEnd++;
        }

        selection = (SZrLspSelectionRange *)ZrCore_Memory_RawMalloc(state->global,
                                                                    sizeof(SZrLspSelectionRange));
        if (selection == ZR_NULL) {
            ZrLanguageServer_FileVersionContentSnapshot_Free(state, &snapshot);
            return ZR_FALSE;
        }
        /* 行层保留行首空白，使落在缩进里的词层仍被父范围包含。 */
        selection->range = lsp_editor_range_from_offsets(snapshot.content,
                                                         snapshot.contentLength,
                                                         wordStart,
                                                         wordEnd);
        selection->parentRange = lsp_editor_range_from_offsets(snapshot.content,
                                                               snapshot.contentLength,
                                                               lineStart,
                                                               lineEnd);
        selection->hasParent = lsp_editor_range_strictly_contains(selection->parentRange, selection->range);
        hasBlockRange = lsp_editor_find_selection_block_range(snapshot.content,
                                                              snapshot.contentLength,
                                                              offset,
                                                              blockSearchLineStart,
                                                              blockSearchLineEnd,
                                                              &blockRange);
        /* 声明头所在行的块从行中的 `{` 开始；把块层起点扩到行首，
         * 保留“词、行、块”三层，同时让块层包含行层。 */
        if (hasBlockRange &&
            !lsp_editor_range_contains(blockRange, selection->parentRange) &&
            lsp_editor_compare_position(blockRange.start, selection->parentRange.start) >= 0 &&
            lsp_editor_compare_position(blockRange.start, selection->parentRange.end) <= 0 &&
            lsp_editor_compare_position(blockRange.end, selection->parentRange.end) > 0) {
            blockRange.start = selection->parentRange.start;
        }
        selection->hasGrandParent = selection->hasParent &&
                                    hasBlockRange &&
                                    lsp_editor_range_strictly_contains(blockRange, selection->parentRange);
        selection->grandParentRange = selection->hasGrandParent ? blockRange : selection->parentRange;
        ZrCore_Array_Push(state, result, &selection);
    }

    ZrLanguageServer_FileVersionContentSnapshot_Free(state, &snapshot);
    return ZR_TRUE;
}

/**
 * @brief 暴露声明导航的公共入口，沿用定义查询的 Location 所有权契约。
 * @note TODO: 仓内未见独立调用方；后续需确认声明与定义是否应使用不同语义目标。
 */
TZrBool ZrLanguageServer_Lsp_GetDeclaration(SZrState *state,
                                            SZrLspContext *context,
                                            SZrString *uri,
                                            SZrLspPosition position,
                                            SZrArray *result) {
    return ZrLanguageServer_Lsp_GetDefinition(state, context, uri, position, result);
}

/**
 * @brief 暴露类型定义导航入口，目前沿用普通定义查询。
 * @note TODO: 仓内未见独立调用方；需核对类型定义与符号定义目标分离的产品约定。
 */
TZrBool ZrLanguageServer_Lsp_GetTypeDefinition(SZrState *state,
                                               SZrLspContext *context,
                                               SZrString *uri,
                                               SZrLspPosition position,
                                               SZrArray *result) {
    return ZrLanguageServer_Lsp_GetDefinition(state, context, uri, position, result);
}

/** @brief stdio implementation 请求经语义关系查询器取实际实现；结果按 Location 契约释放。 */
TZrBool ZrLanguageServer_Lsp_GetImplementation(SZrState *state,
                                               SZrLspContext *context,
                                               SZrString *uri,
                                               SZrLspPosition position,
                                               SZrArray *result) {
    return ZrLanguageServer_LspSemanticImplementationQuery_Append(
            state, context, uri, position, result);
}

/* stdio/WASM 序列化后释放原生编辑；嵌套 newText 随 VM state 生命周期管理。 */
void ZrLanguageServer_Lsp_FreeTextEdits(SZrState *state, SZrArray *result) {
    if (state == ZR_NULL || result == ZR_NULL) {
        return;
    }
    for (TZrSize index = 0; index < result->length; index++) {
        SZrLspTextEdit **editPtr = (SZrLspTextEdit **)ZrCore_Array_Get(result, index);
        if (editPtr != ZR_NULL && *editPtr != ZR_NULL) {
            ZrCore_Memory_RawFree(state->global, *editPtr, sizeof(SZrLspTextEdit));
        }
    }
    ZrCore_Array_Free(state, result);
}

/* 诊断查询失败或响应完成后统一回收原生项及其中的值数组。 */
void ZrLanguageServer_Lsp_FreeDiagnostics(SZrState *state, SZrArray *result) {
    if (state == ZR_NULL || result == ZR_NULL) {
        return;
    }
    for (TZrSize index = 0U; index < result->length; index++) {
        SZrLspDiagnostic **diagnosticPtr =
                (SZrLspDiagnostic **)ZrCore_Array_Get(result, index);
        if (diagnosticPtr == ZR_NULL || *diagnosticPtr == ZR_NULL) {
            continue;
        }
        if ((*diagnosticPtr)->relatedInformation.isValid) {
            ZrCore_Array_Free(
                    state, &(*diagnosticPtr)->relatedInformation);
        }
        if ((*diagnosticPtr)->fixes.isValid) {
            ZrCore_Array_Free(state, &(*diagnosticPtr)->fixes);
        }
        ZrCore_Memory_RawFree(
                state->global,
                *diagnosticPtr,
                sizeof(SZrLspDiagnostic));
    }
    ZrCore_Array_Free(state, result);
}

/* CodeAction 拥有编辑数组，必须先释放嵌套编辑再释放动作本体。 */
void ZrLanguageServer_Lsp_FreeCodeActions(SZrState *state, SZrArray *result) {
    if (state == ZR_NULL || result == ZR_NULL) {
        return;
    }
    for (TZrSize index = 0; index < result->length; index++) {
        SZrLspCodeAction **actionPtr = (SZrLspCodeAction **)ZrCore_Array_Get(result, index);
        if (actionPtr != ZR_NULL && *actionPtr != ZR_NULL) {
            ZrLanguageServer_Lsp_FreeTextEdits(state, &(*actionPtr)->edits);
            ZrCore_Memory_RawFree(state->global, *actionPtr, sizeof(SZrLspCodeAction));
        }
    }
    ZrCore_Array_Free(state, result);
}

/* 折叠范围在 stdio/WASM 复制到响应后回收；kind 字符串归 VM state。 */
void ZrLanguageServer_Lsp_FreeFoldingRanges(SZrState *state, SZrArray *result) {
    if (state == ZR_NULL || result == ZR_NULL) {
        return;
    }
    for (TZrSize index = 0; index < result->length; index++) {
        SZrLspFoldingRange **rangePtr = (SZrLspFoldingRange **)ZrCore_Array_Get(result, index);
        if (rangePtr != ZR_NULL && *rangePtr != ZR_NULL) {
            ZrCore_Memory_RawFree(state->global, *rangePtr, sizeof(SZrLspFoldingRange));
        }
    }
    ZrCore_Array_Free(state, result);
}

/* 选择范围的父、祖父层为内嵌值，释放每个顶层原生项即可。 */
void ZrLanguageServer_Lsp_FreeSelectionRanges(SZrState *state, SZrArray *result) {
    if (state == ZR_NULL || result == ZR_NULL) {
        return;
    }
    for (TZrSize index = 0; index < result->length; index++) {
        SZrLspSelectionRange **rangePtr = (SZrLspSelectionRange **)ZrCore_Array_Get(result, index);
        if (rangePtr != ZR_NULL && *rangePtr != ZR_NULL) {
            ZrCore_Memory_RawFree(state->global, *rangePtr, sizeof(SZrLspSelectionRange));
        }
    }
    ZrCore_Array_Free(state, result);
}

/* 文档链接的目标和提示为 VM 字符串；此处只回收原生链接项与数组。 */
void ZrLanguageServer_Lsp_FreeDocumentLinks(SZrState *state, SZrArray *result) {
    if (state == ZR_NULL || result == ZR_NULL) {
        return;
    }
    for (TZrSize index = 0; index < result->length; index++) {
        SZrLspDocumentLink **linkPtr = (SZrLspDocumentLink **)ZrCore_Array_Get(result, index);
        if (linkPtr != ZR_NULL && *linkPtr != ZR_NULL) {
            ZrCore_Memory_RawFree(state->global, *linkPtr, sizeof(SZrLspDocumentLink));
        }
    }
    ZrCore_Array_Free(state, result);
}

/* prepareCall/TypeHierarchy 的独立导航项由调用方在序列化后集中释放。 */
void ZrLanguageServer_Lsp_FreeHierarchyItems(SZrState *state, SZrArray *result) {
    if (state == ZR_NULL || result == ZR_NULL) {
        return;
    }
    for (TZrSize index = 0; index < result->length; index++) {
        SZrLspHierarchyItem **itemPtr = (SZrLspHierarchyItem **)ZrCore_Array_Get(result, index);
        if (itemPtr != ZR_NULL && *itemPtr != ZR_NULL) {
            ZrCore_Memory_RawFree(state->global, *itemPtr, sizeof(SZrLspHierarchyItem));
        }
    }
    ZrCore_Array_Free(state, result);
}

/* incoming/outgoing 调用边拥有子项和 fromRanges；与 prepare 阶段的独立数组分开释放。 */
void ZrLanguageServer_Lsp_FreeHierarchyCalls(SZrState *state, SZrArray *result) {
    if (state == ZR_NULL || result == ZR_NULL) {
        return;
    }
    for (TZrSize index = 0; index < result->length; index++) {
        SZrLspHierarchyCall **callPtr = (SZrLspHierarchyCall **)ZrCore_Array_Get(result, index);
        if (callPtr != ZR_NULL && *callPtr != ZR_NULL) {
            ZrCore_Array_Free(state, &(*callPtr)->fromRanges);
            if ((*callPtr)->item != ZR_NULL) {
                ZrCore_Memory_RawFree(state->global, (*callPtr)->item, sizeof(SZrLspHierarchyItem));
            }
            ZrCore_Memory_RawFree(state->global, *callPtr, sizeof(SZrLspHierarchyCall));
        }
    }
    ZrCore_Array_Free(state, result);
}
