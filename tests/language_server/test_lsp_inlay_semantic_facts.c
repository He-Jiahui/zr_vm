//
// Focused LSP inlay hint semantic fact regression tests.
//

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "interface/lsp_interface_internal.h"
#include "zr_vm_common/zr_common_conf.h"
#include "zr_vm_core/callback.h"
#include "zr_vm_core/global.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/string.h"
#include "zr_vm_language_server.h"

/* 各回归用例单独计时；时长只用于报告，不参与语义结果判定。 */
typedef struct SZrTestTimer {
    clock_t startTime;
    clock_t endTime;
} SZrTestTimer;

/* 各片段共用失败计数，main 在运行完全部场景后给 CTest 退出状态。 */
static int g_failures = 0;

/* 启动当前场景的时间和日志；调用点需提供 timer 与 summary。 */
#define TEST_START(summary) do { \
    timer.startTime = clock(); \
    printf("Unit Test - %s\n", summary); \
    fflush(stdout); \
} while (0)

/* 仅报告成功及耗时，不改聚合失败状态。 */
#define TEST_PASS(timerValue, summary) do { \
    (timerValue).endTime = clock(); \
    double elapsed = ((double)((timerValue).endTime - (timerValue).startTime) / CLOCKS_PER_SEC) * 1000.0; \
    printf("Pass - Cost Time:%.3fms - %s\n", elapsed, summary); \
    fflush(stdout); \
} while (0)

/* 把场景失败计入聚合结果，使后续场景仍能继续运行。 */
#define TEST_FAIL(timerValue, summary, reason) do { \
    (timerValue).endTime = clock(); \
    double elapsed = ((double)((timerValue).endTime - (timerValue).startTime) / CLOCKS_PER_SEC) * 1000.0; \
    printf("Fail - Cost Time:%.3fms - %s:\n %s\n", elapsed, summary, reason); \
    fflush(stdout); \
    g_failures++; \
} while (0)

/* 为 inlay、补全及签名的共用 VM 状态提供测试分配回调。 */
static TZrPtr test_allocator(TZrPtr userData,
                             TZrPtr pointer,
                             TZrSize originalSize,
                             TZrSize newSize,
                             TZrInt64 flag) {
    ZR_UNUSED_PARAMETER(userData);
    ZR_UNUSED_PARAMETER(flag);

    if (newSize == 0) {
        if (pointer != ZR_NULL &&
            (TZrPtr)pointer >= (TZrPtr)0x1000 &&
            originalSize > 0 &&
            originalSize < 1024 * 1024 * 1024) {
            free(pointer);
        }
        return ZR_NULL;
    }

    if (pointer == ZR_NULL) {
        return malloc(newSize);
    }
    if ((TZrPtr)pointer >= (TZrPtr)0x1000 &&
        originalSize > 0 &&
        originalSize < 1024 * 1024 * 1024) {
        return realloc(pointer, newSize);
    }
    return malloc(newSize);
}

/* 把可选 VM 字符串借给断言读取，不改变结果对象所有权。 */
static const TZrChar *test_string_ptr(SZrString *value) {
    if (value == ZR_NULL) {
        return ZR_NULL;
    }
    return value->shortStringLength < ZR_VM_LONG_STRING_FLAG
               ? ZrCore_String_GetNativeStringShort(value)
               : ZrCore_String_GetNativeString(value);
}

/* 按同一提示标签的两个片段比对复合类型，避免两个不同提示分别满足断言。 */
static TZrBool inlay_hint_array_contains_label_fragments(SZrArray *hints,
                                                         const TZrChar *firstFragment,
                                                         const TZrChar *secondFragment) {
    if (hints == ZR_NULL || firstFragment == ZR_NULL || secondFragment == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < hints->length; index++) {
        SZrLspInlayHint **hintPtr = (SZrLspInlayHint **)ZrCore_Array_Get(hints, index);
        const TZrChar *labelText;
        if (hintPtr == ZR_NULL || *hintPtr == ZR_NULL || (*hintPtr)->label == ZR_NULL) {
            continue;
        }
        labelText = test_string_ptr((*hintPtr)->label);
        if (labelText != ZR_NULL &&
            strstr(labelText, firstFragment) != ZR_NULL &&
            strstr(labelText, secondFragment) != ZR_NULL) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

/* 人为撤销声明身份事实，验证 inlay 不转用旧符号表作回退。 */
static TZrBool invalidate_declaration_fact_for_name(SZrSemanticAnalyzer *analyzer,
                                                     const TZrChar *name) {
    if (analyzer == ZR_NULL || analyzer->semanticContext == ZR_NULL || name == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < analyzer->semanticContext->referenceFacts.length; index++) {
        SZrSemanticReferenceFact *fact = (SZrSemanticReferenceFact *)ZrCore_Array_Get(
                &analyzer->semanticContext->referenceFacts, index);
        const TZrChar *factName;

        if (fact == ZR_NULL || fact->kind != ZR_SEMANTIC_REFERENCE_DECLARATION ||
            !fact->isResolved || fact->typeId == ZR_SEMANTIC_ID_INVALID) {
            continue;
        }

        factName = test_string_ptr(fact->name);
        if (factName != ZR_NULL && strcmp(factName, name) == 0) {
            fact->isResolved = ZR_FALSE;
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

/* 按标签找到需检查 detail 的补全项，结果由补全数组持有。 */
static SZrLspCompletionItem *completion_item_find_by_label(SZrArray *items, const TZrChar *label) {
    if (items == ZR_NULL || label == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < items->length; index++) {
        SZrLspCompletionItem **itemPtr = (SZrLspCompletionItem **)ZrCore_Array_Get(items, index);
        const TZrChar *itemLabel;
        if (itemPtr == ZR_NULL || *itemPtr == ZR_NULL || (*itemPtr)->label == ZR_NULL) {
            continue;
        }
        itemLabel = test_string_ptr((*itemPtr)->label);
        if (itemLabel != ZR_NULL && strcmp(itemLabel, label) == 0) {
            return *itemPtr;
        }
    }

    return ZR_NULL;
}

/* 读取首签名指定参数的文档，检验实参事实是否传递到提示。 */
static const TZrChar *signature_parameter_documentation(SZrLspSignatureHelp *help, TZrSize parameterIndex) {
    SZrLspSignatureInformation **signaturePtr;
    SZrLspParameterInformation **parameterPtr;

    if (help == ZR_NULL || help->signatures.length == 0) {
        return ZR_NULL;
    }

    signaturePtr = (SZrLspSignatureInformation **)ZrCore_Array_Get(&help->signatures, 0);
    if (signaturePtr == ZR_NULL ||
        *signaturePtr == ZR_NULL ||
        parameterIndex >= (*signaturePtr)->parameters.length) {
        return ZR_NULL;
    }

    parameterPtr =
        (SZrLspParameterInformation **)ZrCore_Array_Get(&(*signaturePtr)->parameters, parameterIndex);
    if (parameterPtr == ZR_NULL || *parameterPtr == ZR_NULL || (*parameterPtr)->documentation == ZR_NULL) {
        return ZR_NULL;
    }

    return test_string_ptr((*parameterPtr)->documentation);
}

/* 在 ASCII fixture 中按出现次序定位请求点，并允许落在匹配片段内部。 */
static TZrBool find_position_for_substring(const TZrChar *content,
                                           const TZrChar *needle,
                                           TZrSize occurrence,
                                           TZrInt32 extraCharacterOffset,
                                           SZrLspPosition *outPosition) {
    const TZrChar *match;
    TZrSize currentOccurrence = 0;
    TZrInt32 line = 0;
    TZrInt32 character = 0;
    const TZrChar *cursor = content;

    if (content == ZR_NULL || needle == ZR_NULL || outPosition == ZR_NULL) {
        return ZR_FALSE;
    }

    match = strstr(content, needle);
    while (match != ZR_NULL && currentOccurrence < occurrence) {
        match = strstr(match + 1, needle);
        currentOccurrence++;
    }
    if (match == ZR_NULL) {
        return ZR_FALSE;
    }

    while (cursor < match) {
        if (*cursor == '\n') {
            line++;
            character = 0;
        } else {
            character++;
        }
        cursor++;
    }

    outPosition->line = line;
    outPosition->character = character + extraCharacterOffset;
    return ZR_TRUE;
}

/* 变量初始值的数值事实应决定 inlay 类型标签。 */
static void test_inlay_hint_uses_initializer_numeric_fact(SZrState *state) {
    const TZrChar *summary = "LSP Inlay Hint Uses Initializer Numeric Fact";
    const TZrChar *uriText = "file:///inlay_initializer_numeric_fact.zr";
    const TZrChar *content =
        "fn calc(): void {\n"
        "    var sum = 1 + 2;\n"
        "}\n";
    SZrTestTimer timer;
    SZrLspContext *context;
    SZrString *uri;
    SZrLspRange range;
    SZrArray hints;
    TZrChar reason[512];

    TEST_START(summary);

    context = ZrLanguageServer_LspContext_New(state);
    uri = ZrCore_String_Create(state, (TZrNativeString)uriText, strlen(uriText));
    if (context == ZR_NULL ||
        uri == ZR_NULL ||
        !ZrLanguageServer_Lsp_UpdateDocument(state, context, uri, content, strlen(content), 1)) {
        if (context != ZR_NULL) {
            ZrLanguageServer_LspContext_Free(state, context);
        }
        TEST_FAIL(timer, summary, "Failed to prepare inlay hint fixture");
        return;
    }

    range.start.line = 0;
    range.start.character = 0;
    range.end.line = 4;
    range.end.character = 0;
    ZrCore_Array_Init(state, &hints, sizeof(SZrLspInlayHint *), 4);
    if (!ZrLanguageServer_Lsp_GetInlayHints(state, context, uri, range, &hints) ||
        !inlay_hint_array_contains_label_fragments(&hints, ": int", "range 3..3")) {
        snprintf(reason,
                 sizeof(reason),
                 "Expected local type inlay hint to include initializer numeric range from semantic facts; hintCount=%llu",
                 (unsigned long long)hints.length);
        ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, reason);
        return;
    }

    ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
    ZrLanguageServer_LspContext_Free(state, context);
    TEST_PASS(timer, summary);
}

/* 声明身份被撤销时 inlay 应失败关闭，而非按名字猜测类型。 */
static void test_inlay_hint_fails_closed_without_resolved_declaration_fact(SZrState *state) {
    const TZrChar *summary = "LSP Inlay Hint Fails Closed Without Resolved Declaration Fact";
    const TZrChar *uriText = "file:///inlay_canonical_type_fail_closed.zr";
    const TZrChar *content =
        "fn run(): void {\n"
        "    var exact = 1;\n"
        "}\n";
    SZrTestTimer timer;
    SZrLspContext *context;
    SZrString *uri;
    SZrSemanticAnalyzer *analyzer;
    SZrLspRange range;
    SZrArray hints;
    TZrChar reason[512];

    TEST_START(summary);

    context = ZrLanguageServer_LspContext_New(state);
    uri = ZrCore_String_Create(state, (TZrNativeString)uriText, strlen(uriText));
    if (context == ZR_NULL || uri == ZR_NULL ||
        !ZrLanguageServer_Lsp_UpdateDocument(state, context, uri, content, strlen(content), 1)) {
        if (context != ZR_NULL) {
            ZrLanguageServer_LspContext_Free(state, context);
        }
        TEST_FAIL(timer, summary, "Failed to prepare canonical inlay fixture");
        return;
    }

    analyzer = ZrLanguageServer_Lsp_FindAnalyzer(state, context, uri);
    if (!invalidate_declaration_fact_for_name(analyzer, "exact")) {
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, "Failed to invalidate the exact declaration fact");
        return;
    }

    range.start.line = 0;
    range.start.character = 0;
    range.end.line = 4;
    range.end.character = 0;
    ZrCore_Array_Init(state, &hints, sizeof(SZrLspInlayHint *), 4);
    if (!ZrLanguageServer_Lsp_GetInlayHints(state, context, uri, range, &hints)) {
        ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, "Inlay hint request failed");
        return;
    }

    if (inlay_hint_array_contains_label_fragments(&hints, ": int", "int")) {
        snprintf(reason,
                 sizeof(reason),
                 "Unavailable declaration identity must not fall back to inferred type text; hintCount=%llu",
                 (unsigned long long)hints.length);
        ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, reason);
        return;
    }

    ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
    ZrLanguageServer_LspContext_Free(state, context);
    TEST_PASS(timer, summary);
}

/* 补全 detail 应复用初始化数值范围事实。 */
static void test_completion_detail_uses_initializer_numeric_fact(SZrState *state) {
    const TZrChar *summary = "LSP Completion Detail Uses Initializer Numeric Fact";
    const TZrChar *uriText = "file:///completion_initializer_numeric_fact.zr";
    const TZrChar *content =
        "fn calc(): int {\n"
        "    var sum = 1 + 2;\n"
        "    su\n"
        "    return sum;\n"
        "}\n";
    SZrTestTimer timer;
    SZrLspContext *context;
    SZrString *uri;
    SZrLspPosition position;
    SZrArray completions;
    SZrLspCompletionItem *sumItem;
    const TZrChar *detailText;
    TZrChar reason[768];

    TEST_START(summary);

    context = ZrLanguageServer_LspContext_New(state);
    uri = ZrCore_String_Create(state, (TZrNativeString)uriText, strlen(uriText));
    if (context == ZR_NULL ||
        uri == ZR_NULL ||
        !ZrLanguageServer_Lsp_UpdateDocument(state, context, uri, content, strlen(content), 1) ||
        !find_position_for_substring(content, "su", 1, 2, &position)) {
        if (context != ZR_NULL) {
            ZrLanguageServer_LspContext_Free(state, context);
        }
        TEST_FAIL(timer, summary, "Failed to prepare completion semantic fact fixture");
        return;
    }

    ZrCore_Array_Init(state, &completions, sizeof(SZrLspCompletionItem *), 8);
    /* BUG: GetCompletion 命中项逐项 RawMalloc；本案只 Array_Free 外层数组，原生项泄漏，后续须逐项 RawFree。 */
    if (!ZrLanguageServer_Lsp_GetCompletion(state, context, uri, position, &completions)) {
        ZrCore_Array_Free(state, &completions);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, "Completion request failed");
        return;
    }

    sumItem = completion_item_find_by_label(&completions, "sum");
    detailText = sumItem != ZR_NULL && sumItem->detail != ZR_NULL ? test_string_ptr(sumItem->detail) : ZR_NULL;
    if (sumItem == ZR_NULL ||
        detailText == ZR_NULL ||
        strstr(detailText, "int") == ZR_NULL ||
        strstr(detailText, "range 3..3") == ZR_NULL) {
        snprintf(reason,
                 sizeof(reason),
                 "Expected sum completion detail to include inferred type and initializer numeric range; item=%p detail=%s count=%llu",
                 (void *)sumItem,
                 detailText != ZR_NULL ? detailText : "<null>",
                 (unsigned long long)completions.length);
        ZrCore_Array_Free(state, &completions);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, reason);
        return;
    }

    ZrCore_Array_Free(state, &completions);
    ZrLanguageServer_LspContext_Free(state, context);
    TEST_PASS(timer, summary);
}

/* 同一分段数值事实须贯穿 inlay、补全和签名文档。 */
static void test_lsp_surfaces_segmented_numeric_range_in_inlay_completion_and_signature(SZrState *state) {
    const TZrChar *summary = "LSP Surfaces Segmented Numeric Range In Inlay Completion And Signature";
    const TZrChar *expectedRange =
        "range 2..12 (segments 2..2, 4..4, 6..6, 8..8, ... +2 more)";
    const TZrChar *symbolUriText = "file:///segmented_numeric_fact_symbol_surfaces.zr";
    const TZrChar *symbolContent =
        "fn pick(value: int): int {\n"
        "    return value;\n"
        "}\n"
        "fn calc(seed: u8): int {\n"
        "    if (seed == 1 || seed == 3 || seed == 5 || seed == 7 || seed == 9 || seed == 11) {\n"
        "        var segmented = seed + 1;\n"
        "        seg\n"
        "        return pick(segmented);\n"
        "    }\n"
        "    return 0;\n"
        "}\n";
    const TZrChar *signatureUriText = "file:///segmented_numeric_fact_signature_surface.zr";
    const TZrChar *signatureContent =
        "fn pick(value: int): int {\n"
        "    return value;\n"
        "}\n"
        "fn calc(seed: u8): int {\n"
        "    if (seed == 1 || seed == 3 || seed == 5 || seed == 7 || seed == 9 || seed == 11) {\n"
        "        return pick(seed + 1);\n"
        "    }\n"
        "    return 0;\n"
        "}\n";
    SZrTestTimer timer;
    SZrLspContext *context;
    SZrString *uri;
    SZrLspRange range;
    SZrLspPosition completionPosition;
    SZrArray hints;
    SZrArray completions;
    SZrLspCompletionItem *segmentedItem;
    SZrLspInlayHint **firstHintPtr;
    const TZrChar *firstHintLabel;
    const TZrChar *detailText;
    SZrLspContext *signatureContext;
    SZrString *signatureUri;
    SZrLspPosition signaturePosition;
    SZrLspSignatureHelp *signatureHelp = ZR_NULL;
    const TZrChar *signatureDoc;
    TZrChar reason[1536];

    TEST_START(summary);

    context = ZrLanguageServer_LspContext_New(state);
    uri = ZrCore_String_Create(state, (TZrNativeString)symbolUriText, strlen(symbolUriText));
    if (context == ZR_NULL ||
        uri == ZR_NULL ||
        !ZrLanguageServer_Lsp_UpdateDocument(state,
                                             context,
                                             uri,
                                             symbolContent,
                                             strlen(symbolContent),
                                             1) ||
        !find_position_for_substring(symbolContent, "        seg\n", 0, 11, &completionPosition)) {
        if (context != ZR_NULL) {
            ZrLanguageServer_LspContext_Free(state, context);
        }
        TEST_FAIL(timer, summary, "Failed to prepare segmented numeric symbol fixture");
        return;
    }

    range.start.line = 0;
    range.start.character = 0;
    range.end.line = 12;
    range.end.character = 0;
    ZrCore_Array_Init(state, &hints, sizeof(SZrLspInlayHint *), 4);
    if (!ZrLanguageServer_Lsp_GetInlayHints(state, context, uri, range, &hints) ||
        !inlay_hint_array_contains_label_fragments(&hints, ": int", expectedRange)) {
        firstHintPtr = hints.length > 0 ? (SZrLspInlayHint **)ZrCore_Array_Get(&hints, 0) : ZR_NULL;
        firstHintLabel = firstHintPtr != ZR_NULL && *firstHintPtr != ZR_NULL && (*firstHintPtr)->label != ZR_NULL
                             ? test_string_ptr((*firstHintPtr)->label)
                             : ZR_NULL;
        snprintf(reason,
                 sizeof(reason),
                 "Expected inlay hint to include segmented numeric range; hintCount=%llu firstLabel=%s",
                 (unsigned long long)hints.length,
                 firstHintLabel != ZR_NULL ? firstHintLabel : "<null>");
        ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, reason);
        return;
    }
    ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);

    ZrCore_Array_Init(state, &completions, sizeof(SZrLspCompletionItem *), 8);
    /* BUG: GetCompletion 命中项逐项 RawMalloc；本案只 Array_Free 外层数组，原生项泄漏，后续须逐项 RawFree。 */
    if (!ZrLanguageServer_Lsp_GetCompletion(state, context, uri, completionPosition, &completions)) {
        ZrCore_Array_Free(state, &completions);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, "Completion request failed for segmented numeric fixture");
        return;
    }
    segmentedItem = completion_item_find_by_label(&completions, "segmented");
    detailText = segmentedItem != ZR_NULL && segmentedItem->detail != ZR_NULL
                     ? test_string_ptr(segmentedItem->detail)
                     : ZR_NULL;
    if (segmentedItem == ZR_NULL ||
        detailText == ZR_NULL ||
        strstr(detailText, expectedRange) == ZR_NULL) {
        snprintf(reason,
                 sizeof(reason),
                 "Expected completion detail to include segmented numeric range; item=%p detail=%s count=%llu",
                 (void *)segmentedItem,
                 detailText != ZR_NULL ? detailText : "<null>",
                 (unsigned long long)completions.length);
        ZrCore_Array_Free(state, &completions);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, reason);
        return;
    }
    ZrCore_Array_Free(state, &completions);
    ZrLanguageServer_LspContext_Free(state, context);

    signatureContext = ZrLanguageServer_LspContext_New(state);
    signatureUri = ZrCore_String_Create(state, (TZrNativeString)signatureUriText, strlen(signatureUriText));
    if (signatureContext == ZR_NULL ||
        signatureUri == ZR_NULL ||
        !ZrLanguageServer_Lsp_UpdateDocument(state,
                                             signatureContext,
                                             signatureUri,
                                             signatureContent,
                                             strlen(signatureContent),
                                             1) ||
        !find_position_for_substring(signatureContent, "seed + 1", 0, 2, &signaturePosition)) {
        if (signatureContext != ZR_NULL) {
            ZrLanguageServer_LspContext_Free(state, signatureContext);
        }
        TEST_FAIL(timer, summary, "Failed to prepare segmented numeric signature fixture");
        return;
    }

    if (!ZrLanguageServer_Lsp_GetSignatureHelp(state,
                                               signatureContext,
                                               signatureUri,
                                               signaturePosition,
                                               &signatureHelp)) {
        ZrLanguageServer_LspContext_Free(state, signatureContext);
        TEST_FAIL(timer, summary, "Signature help request failed for segmented numeric fixture");
        return;
    }

    signatureDoc = signature_parameter_documentation(signatureHelp, 0);
    if (signatureDoc == ZR_NULL || strstr(signatureDoc, expectedRange) == ZR_NULL) {
        snprintf(reason,
                 sizeof(reason),
                 "Expected signature documentation to include segmented numeric range; doc=%s",
                 signatureDoc != ZR_NULL ? signatureDoc : "<null>");
        ZrLanguageServer_LspSignatureHelp_Free(state, signatureHelp);
        ZrLanguageServer_LspContext_Free(state, signatureContext);
        TEST_FAIL(timer, summary, reason);
        return;
    }

    ZrLanguageServer_LspSignatureHelp_Free(state, signatureHelp);
    ZrLanguageServer_LspContext_Free(state, signatureContext);
    TEST_PASS(timer, summary);
}

/* 补全 detail 应显示初始表达式的类型与精确性事实。 */
static void test_completion_detail_uses_initializer_expression_fact(SZrState *state) {
    const TZrChar *summary = "LSP Completion Detail Uses Initializer Expression Fact";
    SZrTestTimer timer;
    const TZrChar *uriText = "file:///completion_initializer_expression_fact.zr";
    const TZrChar *content =
        "fn calc(): int {\n"
        "    var sum = 1 + 2;\n"
        "    su\n"
        "    return sum;\n"
        "}\n";
    SZrLspContext *context;
    SZrString *uri;
    SZrLspPosition position;
    SZrArray completions;
    SZrLspCompletionItem *sumItem;
    const TZrChar *detailText;
    TZrChar reason[1024];

    TEST_START(summary);

    context = ZrLanguageServer_LspContext_New(state);
    uri = ZrCore_String_Create(state, (TZrNativeString)uriText, strlen(uriText));
    position.line = 2;
    position.character = 6;
    if (context == ZR_NULL ||
        uri == ZR_NULL ||
        !ZrLanguageServer_Lsp_UpdateDocument(state, context, uri, content, strlen(content), 1)) {
        if (context != ZR_NULL) {
            ZrLanguageServer_LspContext_Free(state, context);
        }
        TEST_FAIL(timer, summary, "Failed to prepare completion expression fact fixture");
        return;
    }

    ZrCore_Array_Init(state, &completions, sizeof(SZrLspCompletionItem *), 8);
    /* BUG: GetCompletion 命中项逐项 RawMalloc；本案只 Array_Free 外层数组，原生项泄漏，后续须逐项 RawFree。 */
    if (!ZrLanguageServer_Lsp_GetCompletion(state, context, uri, position, &completions)) {
        ZrCore_Array_Free(state, &completions);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, "Completion request failed");
        return;
    }

    sumItem = completion_item_find_by_label(&completions, "sum");
    detailText = sumItem != ZR_NULL && sumItem->detail != ZR_NULL ? test_string_ptr(sumItem->detail) : ZR_NULL;
    if (sumItem == ZR_NULL ||
        detailText == ZR_NULL ||
        strstr(detailText, "int") == ZR_NULL ||
        strstr(detailText, "expression binary exact") == ZR_NULL ||
        strstr(detailText, "constant 3") == ZR_NULL ||
        strstr(detailText, "range 3..3") == ZR_NULL) {
        snprintf(reason,
                 sizeof(reason),
                 "Expected sum completion detail to include initializer expression fact and numeric fact; "
                 "item=%p detail=%s count=%llu",
                 (void *)sumItem,
                 detailText != ZR_NULL ? detailText : "<null>",
                 (unsigned long long)completions.length);
        ZrCore_Array_Free(state, &completions);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, reason);
        return;
    }

    ZrCore_Array_Free(state, &completions);
    ZrLanguageServer_LspContext_Free(state, context);
    TEST_PASS(timer, summary);
}

/* 字符串初始值在补全 detail 中必须保留并转义。 */
static void test_completion_detail_escapes_initializer_string_expression_fact(SZrState *state) {
    const TZrChar *summary = "LSP Completion Detail Escapes Initializer String Expression Fact";
    SZrTestTimer timer;
    const TZrChar *uriText = "file:///completion_initializer_string_expression_fact.zr";
    const TZrChar *content =
        "fn text(): string {\n"
        "    var label = \"a\\\"b\\\\c\\n\\t\";\n"
        "    la\n"
        "    return label;\n"
        "}\n";
    const TZrChar *expectedConstant = "constant \"a\\\"b\\\\c\\n\\t\"";
    SZrLspContext *context;
    SZrString *uri;
    SZrLspPosition position;
    SZrArray completions;
    SZrLspCompletionItem *labelItem;
    const TZrChar *detailText;
    TZrChar reason[1024];

    TEST_START(summary);

    context = ZrLanguageServer_LspContext_New(state);
    uri = ZrCore_String_Create(state, (TZrNativeString)uriText, strlen(uriText));
    position.line = 2;
    position.character = 6;
    if (context == ZR_NULL ||
        uri == ZR_NULL ||
        !ZrLanguageServer_Lsp_UpdateDocument(state, context, uri, content, strlen(content), 1)) {
        if (context != ZR_NULL) {
            ZrLanguageServer_LspContext_Free(state, context);
        }
        TEST_FAIL(timer, summary, "Failed to prepare completion string expression fact fixture");
        return;
    }

    ZrCore_Array_Init(state, &completions, sizeof(SZrLspCompletionItem *), 8);
    /* BUG: GetCompletion 命中项逐项 RawMalloc；本案只 Array_Free 外层数组，原生项泄漏，后续须逐项 RawFree。 */
    if (!ZrLanguageServer_Lsp_GetCompletion(state, context, uri, position, &completions)) {
        ZrCore_Array_Free(state, &completions);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, "Completion request failed");
        return;
    }

    labelItem = completion_item_find_by_label(&completions, "label");
    detailText = labelItem != ZR_NULL && labelItem->detail != ZR_NULL ? test_string_ptr(labelItem->detail) : ZR_NULL;
    if (labelItem == ZR_NULL ||
        detailText == ZR_NULL ||
        strstr(detailText, "string") == ZR_NULL ||
        strstr(detailText, "expression literal exact") == ZR_NULL ||
        strstr(detailText, expectedConstant) == ZR_NULL ||
        strstr(detailText, "constant \"a\"b") != ZR_NULL) {
        snprintf(reason,
                 sizeof(reason),
                 "Expected label completion detail to include escaped initializer string constant; "
                 "item=%p detail=%s count=%llu",
                 (void *)labelItem,
                 detailText != ZR_NULL ? detailText : "<null>",
                 (unsigned long long)completions.length);
        ZrCore_Array_Free(state, &completions);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, reason);
        return;
    }

    ZrCore_Array_Free(state, &completions);
    ZrLanguageServer_LspContext_Free(state, context);
    TEST_PASS(timer, summary);
}

/* 布尔初始化事实应进入补全说明，不借类型名替代。 */
static void test_completion_detail_uses_initializer_logical_fact(SZrState *state) {
    const TZrChar *summary = "LSP Completion Detail Uses Initializer Logical Fact";
    const TZrChar *uriText = "file:///completion_initializer_logical_fact.zr";
    const TZrChar *content =
        "fn calc(): bool {\n"
        "    let flag = true || false;\n"
        "    fl\n"
        "    return flag;\n"
        "}\n";
    SZrTestTimer timer;
    SZrLspContext *context;
    SZrString *uri;
    SZrLspPosition position;
    SZrArray completions;
    SZrLspCompletionItem *flagItem;
    const TZrChar *detailText;
    TZrChar reason[768];

    TEST_START(summary);

    context = ZrLanguageServer_LspContext_New(state);
    uri = ZrCore_String_Create(state, (TZrNativeString)uriText, strlen(uriText));
    if (context == ZR_NULL ||
        uri == ZR_NULL ||
        !ZrLanguageServer_Lsp_UpdateDocument(state, context, uri, content, strlen(content), 1) ||
        !find_position_for_substring(content, "fl", 1, 2, &position)) {
        if (context != ZR_NULL) {
            ZrLanguageServer_LspContext_Free(state, context);
        }
        TEST_FAIL(timer, summary, "Failed to prepare completion logical fact fixture");
        return;
    }

    ZrCore_Array_Init(state, &completions, sizeof(SZrLspCompletionItem *), 8);
    /* BUG: GetCompletion 命中项逐项 RawMalloc；本案只 Array_Free 外层数组，原生项泄漏，后续须逐项 RawFree。 */
    if (!ZrLanguageServer_Lsp_GetCompletion(state, context, uri, position, &completions)) {
        ZrCore_Array_Free(state, &completions);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, "Completion request failed");
        return;
    }

    flagItem = completion_item_find_by_label(&completions, "flag");
    detailText = flagItem != ZR_NULL && flagItem->detail != ZR_NULL ? test_string_ptr(flagItem->detail) : ZR_NULL;
    if (flagItem == ZR_NULL ||
        detailText == ZR_NULL ||
        strstr(detailText, "bool") == ZR_NULL ||
        strstr(detailText, "logical true") == ZR_NULL ||
        strstr(detailText, "short-circuits") == ZR_NULL) {
        snprintf(reason,
                 sizeof(reason),
                 "Expected flag completion detail to include inferred type and initializer logical fact; item=%p detail=%s count=%llu",
                 (void *)flagItem,
                 detailText != ZR_NULL ? detailText : "<null>",
                 (unsigned long long)completions.length);
        ZrCore_Array_Free(state, &completions);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, reason);
        return;
    }

    ZrCore_Array_Free(state, &completions);
    ZrLanguageServer_LspContext_Free(state, context);
    TEST_PASS(timer, summary);
}

/* 所有权初始化事实应进入补全说明，保持资源语义可见。 */
static void test_completion_detail_uses_initializer_ownership_fact(SZrState *state) {
    const TZrChar *summary = "LSP Completion Detail Uses Initializer Ownership Fact";
    const TZrChar *uriText = "file:///completion_initializer_ownership_fact.zr";
    const TZrChar *content =
        "resource class Resource {\n"
        "}\n"
        "var owner: Unique<Resource>;\n"
        "var plainFromUnique: Resource = owner;\n"
        "pla\n";
    SZrTestTimer timer;
    SZrLspContext *context;
    SZrString *uri;
    SZrLspPosition position;
    SZrArray completions;
    SZrLspCompletionItem *plainItem;
    const TZrChar *detailText;
    TZrChar reason[1024];

    TEST_START(summary);

    context = ZrLanguageServer_LspContext_New(state);
    uri = ZrCore_String_Create(state, (TZrNativeString)uriText, strlen(uriText));
    if (context == ZR_NULL ||
        uri == ZR_NULL ||
        !ZrLanguageServer_Lsp_UpdateDocument(state, context, uri, content, strlen(content), 1) ||
        !find_position_for_substring(content, "pla", 1, 3, &position)) {
        if (context != ZR_NULL) {
            ZrLanguageServer_LspContext_Free(state, context);
        }
        TEST_FAIL(timer, summary, "Failed to prepare completion ownership fact fixture");
        return;
    }

    ZrCore_Array_Init(state, &completions, sizeof(SZrLspCompletionItem *), 8);
    /* BUG: GetCompletion 命中项逐项 RawMalloc；本案只 Array_Free 外层数组，原生项泄漏，后续须逐项 RawFree。 */
    if (!ZrLanguageServer_Lsp_GetCompletion(state, context, uri, position, &completions)) {
        ZrCore_Array_Free(state, &completions);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, "Completion request failed");
        return;
    }

    plainItem = completion_item_find_by_label(&completions, "plainFromUnique");
    detailText = plainItem != ZR_NULL && plainItem->detail != ZR_NULL ? test_string_ptr(plainItem->detail) : ZR_NULL;
    if (plainItem == ZR_NULL ||
        detailText == ZR_NULL ||
        strstr(detailText, "Resource") == ZR_NULL ||
        strstr(detailText, "ownership violation") == ZR_NULL ||
        strstr(detailText, "Owned value cannot flow into a plain GC value implicitly") == ZR_NULL) {
        snprintf(reason,
                 sizeof(reason),
                 "Expected plainFromUnique completion detail to include ownership violation fact; item=%p detail=%s count=%llu",
                 (void *)plainItem,
                 detailText != ZR_NULL ? detailText : "<null>",
                 (unsigned long long)completions.length);
        ZrCore_Array_Free(state, &completions);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, reason);
        return;
    }

    ZrCore_Array_Free(state, &completions);
    ZrLanguageServer_LspContext_Free(state, context);
    TEST_PASS(timer, summary);
}

/* 签名参数文档应利用调用实参的语义事实，而非仅显示声明类型。 */
static void test_signature_help_parameter_docs_use_argument_semantic_facts(SZrState *state) {
    const TZrChar *summary = "LSP Signature Help Parameter Docs Use Argument Semantic Facts";
    const TZrChar *uriText = "file:///signature_argument_semantic_facts.zr";
    const TZrChar *content =
        "fn pick(value: int, flag: bool): int {\n"
        "    return value;\n"
        "}\n"
        "fn calc(): int {\n"
        "    return pick(1 + 2, true || false);\n"
        "}\n";
    SZrTestTimer timer;
    SZrLspContext *context;
    SZrString *uri;
    SZrLspPosition numericPosition;
    SZrLspPosition logicalPosition;
    SZrLspSignatureHelp *numericHelp = ZR_NULL;
    SZrLspSignatureHelp *logicalHelp = ZR_NULL;
    const TZrChar *numericDoc;
    const TZrChar *logicalDoc;
    TZrChar reason[1024];

    TEST_START(summary);

    context = ZrLanguageServer_LspContext_New(state);
    uri = ZrCore_String_Create(state, (TZrNativeString)uriText, strlen(uriText));
    if (context == ZR_NULL ||
        uri == ZR_NULL ||
        !ZrLanguageServer_Lsp_UpdateDocument(state, context, uri, content, strlen(content), 1) ||
        !find_position_for_substring(content, "1 + 2", 0, 2, &numericPosition) ||
        !find_position_for_substring(content, "true || false", 0, 5, &logicalPosition)) {
        if (context != ZR_NULL) {
            ZrLanguageServer_LspContext_Free(state, context);
        }
        TEST_FAIL(timer, summary, "Failed to prepare signature semantic fact fixture");
        return;
    }

    if (!ZrLanguageServer_Lsp_GetSignatureHelp(state, context, uri, numericPosition, &numericHelp) ||
        !ZrLanguageServer_Lsp_GetSignatureHelp(state, context, uri, logicalPosition, &logicalHelp)) {
        if (numericHelp != ZR_NULL) {
            ZrLanguageServer_LspSignatureHelp_Free(state, numericHelp);
        }
        if (logicalHelp != ZR_NULL) {
            ZrLanguageServer_LspSignatureHelp_Free(state, logicalHelp);
        }
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, "Signature help request failed");
        return;
    }

    numericDoc = signature_parameter_documentation(numericHelp, 0);
    logicalDoc = signature_parameter_documentation(logicalHelp, 1);
    if (numericDoc == ZR_NULL ||
        strstr(numericDoc, "expression binary exact") == ZR_NULL ||
        strstr(numericDoc, "constant 3") == ZR_NULL ||
        strstr(numericDoc, "range 3..3") == ZR_NULL ||
        logicalDoc == ZR_NULL ||
        strstr(logicalDoc, "logical true") == ZR_NULL ||
        strstr(logicalDoc, "short-circuits") == ZR_NULL) {
        snprintf(reason,
                 sizeof(reason),
                 "Expected signature parameter docs to include argument semantic facts; numeric=%s logical=%s",
                 numericDoc != ZR_NULL ? numericDoc : "<null>",
                 logicalDoc != ZR_NULL ? logicalDoc : "<null>");
        ZrLanguageServer_LspSignatureHelp_Free(state, numericHelp);
        ZrLanguageServer_LspSignatureHelp_Free(state, logicalHelp);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, reason);
        return;
    }

    ZrLanguageServer_LspSignatureHelp_Free(state, numericHelp);
    ZrLanguageServer_LspSignatureHelp_Free(state, logicalHelp);
    ZrLanguageServer_LspContext_Free(state, context);
    TEST_PASS(timer, summary);
}

/* 补全与签名共同消费所有权内建操作事实，避免两种提示分歧。 */
static void test_completion_and_signature_use_ownership_intrinsic_fact(SZrState *state) {
    const TZrChar *summary = "LSP Completion And Signature Use Ownership Intrinsic Fact";
    const TZrChar *uriText = "file:///ownership_intrinsic_tooling_facts.zr";
    const TZrChar *content =
        "resource class Resource { }\n"
        "fn observe(value: Shared<Resource>): void { }\n"
        "fn run(ownerA: Unique<Resource>, ownerB: Unique<Resource>): void {\n"
        "    var sharedValue = share(ownerA);\n"
        "    observe(share(ownerB));\n"
        "    sharedVal\n"
        "}\n";
    SZrTestTimer timer;
    SZrLspContext *context;
    SZrString *uri;
    SZrLspPosition completionPosition;
    SZrLspPosition signaturePosition;
    SZrArray completions;
    SZrLspCompletionItem *sharedItem;
    SZrLspSignatureHelp *help = ZR_NULL;
    const TZrChar *detail;
    const TZrChar *documentation;
    TZrChar reason[1024];

    TEST_START(summary);
    context = ZrLanguageServer_LspContext_New(state);
    uri = ZrCore_String_Create(state, (TZrNativeString)uriText, strlen(uriText));
    if (context == ZR_NULL || uri == ZR_NULL ||
        !ZrLanguageServer_Lsp_UpdateDocument(
                state, context, uri, content, strlen(content), 1) ||
        !find_position_for_substring(content, "sharedVal", 1u, 6, &completionPosition) ||
        !find_position_for_substring(content, "observe(share(ownerB))", 0u, 14, &signaturePosition)) {
        if (context != ZR_NULL) {
            ZrLanguageServer_LspContext_Free(state, context);
        }
        TEST_FAIL(timer, summary, "Failed to prepare ownership intrinsic tooling fixture");
        return;
    }

    ZrCore_Array_Init(state, &completions, sizeof(SZrLspCompletionItem *), 16u);
    /* BUG: GetCompletion 命中项逐项 RawMalloc；本案只 Array_Free 外层数组，原生项泄漏，后续须逐项 RawFree。 */
    if (!ZrLanguageServer_Lsp_GetCompletion(
                state, context, uri, completionPosition, &completions) ||
        !ZrLanguageServer_Lsp_GetSignatureHelp(
                state, context, uri, signaturePosition, &help)) {
        ZrCore_Array_Free(state, &completions);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, "Completion or signature request failed");
        return;
    }

    sharedItem = completion_item_find_by_label(&completions, "sharedValue");
    detail = sharedItem != ZR_NULL && sharedItem->detail != ZR_NULL
                 ? test_string_ptr(sharedItem->detail)
                 : ZR_NULL;
    documentation = signature_parameter_documentation(help, 0u);
    if (detail == ZR_NULL ||
        strstr(detail, "ownership intrinsic share") == ZR_NULL ||
        strstr(detail, "consuming") == ZR_NULL ||
        documentation == ZR_NULL ||
        strstr(documentation, "ownership intrinsic share") == ZR_NULL ||
        strstr(documentation, "consuming") == ZR_NULL) {
        snprintf(reason,
                 sizeof(reason),
                 "Expected fact-owned intrinsic detail; completion=%s signature=%s",
                 detail != ZR_NULL ? detail : "<null>",
                 documentation != ZR_NULL ? documentation : "<null>");
        ZrCore_Array_Free(state, &completions);
        ZrLanguageServer_LspSignatureHelp_Free(state, help);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, reason);
        return;
    }

    ZrCore_Array_Free(state, &completions);
    ZrLanguageServer_LspSignatureHelp_Free(state, help);
    ZrLanguageServer_LspContext_Free(state, context);
    TEST_PASS(timer, summary);
}

static void test_signature_before_unrelated_parse_error(SZrState *state) {
    const TZrChar *summary = "LSP Local Signature Before Unrelated Parse Error On First Open";
    const TZrChar *uriText = "file:///signature_before_parse_error.zr";
    const TZrChar *content =
        "fn pick(value: int): void { }\n"
        "fn run(): void {\n"
        "    pick(1 + 2);\n"
        "    unfinished\n"
        "}\n";
    SZrTestTimer timer;
    SZrLspPosition position;
    SZrLspSignatureHelp *help = ZR_NULL;
    const TZrChar *failure = ZR_NULL;

    TEST_START(summary);
    SZrLspContext *context = ZrLanguageServer_LspContext_New(state);
    SZrString *uri = ZrCore_String_Create(state, (TZrNativeString)uriText, strlen(uriText));
    if (!context || !uri || !ZrLanguageServer_Lsp_UpdateDocument(state, context, uri, content, strlen(content), 1) ||
        !find_position_for_substring(content, "1 + 2", 0, 2, &position)) {
        failure = "Failed to prepare the first-open document";
    } else {
        SZrFileVersion *version = ZrLanguageServer_Lsp_GetDocumentFileVersion(context, uri);
        if (!version || !version->ast || version->usesFallbackAst || !version->parserDiagnostics.length) {
            failure = "Expected a current AST and a missing-semicolon diagnostic";
        } else if (!ZrLanguageServer_Lsp_GetSignatureHelp(state, context, uri, position, &help) || !help) {
            failure = "Lost the complete local call before the diagnostic";
        } else {
            const TZrChar *doc = signature_parameter_documentation(help, 0);
            if (help->activeParameter != 0 || !doc || !strstr(doc, "constant 3")) {
                failure = "Expected the current call's argument fact on parameter zero";
            }
        }
    }
    if (help) {
        ZrLanguageServer_LspSignatureHelp_Free(state, help);
    }
    if (context) {
        ZrLanguageServer_LspContext_Free(state, context);
    }
    if (failure) {
        TEST_FAIL(timer, summary, failure);
    } else {
        TEST_PASS(timer, summary);
    }
}

static const TZrChar *inlay_hint_edit_text(SZrLspInlayHint *hint) {
    SZrLspTextEdit **editPtr;

    if (hint == ZR_NULL || !hint->textEdits.isValid || hint->textEdits.length == 0) {
        return ZR_NULL;
    }
    editPtr = (SZrLspTextEdit **)ZrCore_Array_Get(&hint->textEdits, 0);
    return editPtr != ZR_NULL && *editPtr != ZR_NULL ? test_string_ptr((*editPtr)->newText) : ZR_NULL;
}

static SZrLspInlayHint *inlay_hint_with_label(SZrArray *hints, const TZrChar *label, TZrInt32 line) {
    if (hints == ZR_NULL || label == ZR_NULL) {
        return ZR_NULL;
    }
    for (TZrSize index = 0; index < hints->length; index++) {
        SZrLspInlayHint **hintPtr = (SZrLspInlayHint **)ZrCore_Array_Get(hints, index);
        const TZrChar *hintLabel;
        if (hintPtr == ZR_NULL || *hintPtr == ZR_NULL) {
            continue;
        }
        hintLabel = test_string_ptr((*hintPtr)->label);
        if (hintLabel != ZR_NULL && strcmp(hintLabel, label) == 0 &&
            (line < 0 || (*hintPtr)->position.line == line)) {
            return *hintPtr;
        }
    }
    return ZR_NULL;
}

static void test_inlay_exact_edit_and_exclusive_range(SZrState *state) {
    const TZrChar *summary = "LSP Inlay Exact Type Edit Uses Exclusive Range";
    const TZrChar *content =
        "fn run(): void {\n"
        "    var inferred = 1;\n"
        "}\n";
    const TZrChar *uriText = "file:///inlay_exact_edit_exclusive_range.zr";
    SZrTestTimer timer;
    SZrLspContext *context;
    SZrString *uri;
    SZrLspRange range;
    SZrArray hints;
    SZrLspInlayHint *hint;
    const TZrChar *editText;
    TZrChar reason[512];

    TEST_START(summary);
    context = ZrLanguageServer_LspContext_New(state);
    uri = ZrCore_String_Create(state, (TZrNativeString)uriText, strlen(uriText));
    if (context == ZR_NULL || uri == ZR_NULL ||
        !ZrLanguageServer_Lsp_UpdateDocument(state, context, uri, content, strlen(content), 1)) {
        if (context != ZR_NULL) {
            ZrLanguageServer_LspContext_Free(state, context);
        }
        TEST_FAIL(timer, summary, "Failed to prepare exact inlay edit fixture");
        return;
    }

    memset(&range, 0, sizeof(range));
    range.end.line = 4;
    ZrCore_Array_Init(state, &hints, sizeof(SZrLspInlayHint *), 4);
    if (!ZrLanguageServer_Lsp_GetInlayHints(state, context, uri, range, &hints)) {
        ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, "Inlay request failed");
        return;
    }
    hint = inlay_hint_with_label(&hints, ": int", 1);
    if (hint == ZR_NULL) {
        for (TZrSize index = 0; index < hints.length; index++) {
            SZrLspInlayHint **hintPtr = (SZrLspInlayHint **)ZrCore_Array_Get(&hints, index);
            const TZrChar *label = hintPtr != ZR_NULL && *hintPtr != ZR_NULL
                                       ? test_string_ptr((*hintPtr)->label)
                                       : ZR_NULL;
            if (label != ZR_NULL && strstr(label, ": int") == label &&
                (*hintPtr)->position.line == 1) {
                hint = *hintPtr;
                break;
            }
        }
    }
    editText = inlay_hint_edit_text(hint);
    if (hint == ZR_NULL || hint->position.character != 16 || editText == ZR_NULL ||
        strcmp(editText, ": int") != 0 || strstr(editText, "range") != ZR_NULL) {
        snprintf(reason, sizeof(reason),
                 "Expected exclusive-ready type edit ': int' at 1:16; label=%s edit=%s",
                 hint != ZR_NULL && hint->label != ZR_NULL ? test_string_ptr(hint->label) : "<null>",
                 editText != ZR_NULL ? editText : "<null>");
        ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, reason);
        return;
    }

    range.start = hint->position;
    range.end = hint->position;
    ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
    ZrCore_Array_Init(state, &hints, sizeof(SZrLspInlayHint *), 4);
    if (!ZrLanguageServer_Lsp_GetInlayHints(state, context, uri, range, &hints) || hints.length != 0) {
        snprintf(reason, sizeof(reason),
                 "Empty range at the hint position included %llu hint(s)",
                 (unsigned long long)hints.length);
        ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, reason);
        return;
    }
    ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);

    range.end.character = range.start.character + 1;
    ZrCore_Array_Init(state, &hints, sizeof(SZrLspInlayHint *), 4);
    hint = ZR_NULL;
    if (ZrLanguageServer_Lsp_GetInlayHints(state, context, uri, range, &hints)) {
        for (TZrSize index = 0; index < hints.length; index++) {
            SZrLspInlayHint **hintPtr = (SZrLspInlayHint **)ZrCore_Array_Get(&hints, index);
            const TZrChar *label = hintPtr != ZR_NULL && *hintPtr != ZR_NULL
                                       ? test_string_ptr((*hintPtr)->label)
                                       : ZR_NULL;
            if (label != ZR_NULL && strstr(label, ": int") == label && (*hintPtr)->position.line == 1) {
                hint = *hintPtr;
                break;
            }
        }
    }
    if (hint == ZR_NULL) {
        SZrLspInlayHint **firstPtr = hints.length > 0
                                         ? (SZrLspInlayHint **)ZrCore_Array_Get(&hints, 0)
                                         : ZR_NULL;
        snprintf(reason, sizeof(reason),
                 "Range starting at the hint excluded the exact type; count=%llu label=%s",
                 (unsigned long long)hints.length,
                 firstPtr != ZR_NULL && *firstPtr != ZR_NULL ? test_string_ptr((*firstPtr)->label) : "<null>");
        ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, reason);
        return;
    }

    ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
    ZrLanguageServer_LspContext_Free(state, context);
    TEST_PASS(timer, summary);
}

static void test_inlay_parameter_names_and_no_guessed_type(SZrState *state) {
    const TZrChar *summary = "LSP Inlay Parameter Names And No Guessed Type";
    const TZrChar *calls =
        "fn add(left: int, right: int): int {\n"
        "    return left + right;\n"
        "}\n"
        "fn main(): int {\n"
        "    return add(1, 2);\n"
        "}\n";
    const TZrChar *named =
        "fn add(left: int, right: int): int {\n"
        "    return left + right;\n"
        "}\n"
        "fn main(): int {\n"
        "    return add(left: 1, right: 2);\n"
        "}\n";
    const TZrChar *unresolved =
        "fn main(): int {\n"
        "    return missing(1, 2);\n"
        "}\n";
    const TZrChar *untyped =
        "fn main(): int {\n"
        "    var missing;\n"
        "    return 0;\n"
        "}\n";
    SZrTestTimer timer;
    SZrLspContext *context;
    SZrString *uri;
    SZrLspRange range;
    SZrArray hints;
    SZrLspInlayHint *leftHint;
    SZrLspInlayHint *rightHint;
    const TZrChar *leftEdit;
    const TZrChar *rightEdit;
    TZrBool namedClean = ZR_FALSE;
    TZrBool unresolvedClean = ZR_FALSE;
    TZrBool untypedClean = ZR_FALSE;
    TZrChar reason[768];

    TEST_START(summary);
    context = ZrLanguageServer_LspContext_New(state);
    uri = ZrCore_String_Create(state, (TZrNativeString)"file:///inlay_parameter_names.zr",
                               strlen("file:///inlay_parameter_names.zr"));
    memset(&range, 0, sizeof(range));
    range.end.line = 8;
    ZrCore_Array_Init(state, &hints, sizeof(SZrLspInlayHint *), 8);
    if (context == ZR_NULL || uri == ZR_NULL ||
        !ZrLanguageServer_Lsp_UpdateDocument(state, context, uri, calls, strlen(calls), 1) ||
        !ZrLanguageServer_Lsp_GetInlayHints(state, context, uri, range, &hints)) {
        ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
        if (context != ZR_NULL) {
            ZrLanguageServer_LspContext_Free(state, context);
        }
        TEST_FAIL(timer, summary, "Failed to collect parameter inlays");
        return;
    }
    leftHint = inlay_hint_with_label(&hints, "left:", 4);
    rightHint = inlay_hint_with_label(&hints, "right:", 4);
    leftEdit = inlay_hint_edit_text(leftHint);
    rightEdit = inlay_hint_edit_text(rightHint);
    if (leftHint == ZR_NULL || rightHint == ZR_NULL ||
        leftHint->kind != ZR_LSP_INLAY_HINT_KIND_PARAMETER ||
        rightHint->kind != ZR_LSP_INLAY_HINT_KIND_PARAMETER ||
        leftEdit != ZR_NULL ||
        rightEdit == ZR_NULL || strcmp(rightEdit, "right: ") != 0) {
        /* add(left: 1, 2) 不是合法调用，所以只有最后一个位置实参带编辑。 */
        snprintf(reason, sizeof(reason),
                 "Expected left:/right: labels with an edit only on the last positional argument; count=%llu left=%s right=%s",
                 (unsigned long long)hints.length,
                 leftEdit != ZR_NULL ? leftEdit : "<null>",
                 rightEdit != ZR_NULL ? rightEdit : "<null>");
        ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
        ZrLanguageServer_LspContext_Free(state, context);
        TEST_FAIL(timer, summary, reason);
        return;
    }
    ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
    ZrLanguageServer_LspContext_Free(state, context);

    context = ZrLanguageServer_LspContext_New(state);
    uri = ZrCore_String_Create(state, (TZrNativeString)"file:///inlay_named_arguments.zr",
                               strlen("file:///inlay_named_arguments.zr"));
    ZrCore_Array_Init(state, &hints, sizeof(SZrLspInlayHint *), 8);
    if (context != ZR_NULL && uri != ZR_NULL &&
        ZrLanguageServer_Lsp_UpdateDocument(state, context, uri, named, strlen(named), 1) &&
        ZrLanguageServer_Lsp_GetInlayHints(state, context, uri, range, &hints)) {
        namedClean = inlay_hint_with_label(&hints, "left:", -1) == ZR_NULL &&
                     inlay_hint_with_label(&hints, "right:", -1) == ZR_NULL;
    }
    ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
    if (context != ZR_NULL) {
        ZrLanguageServer_LspContext_Free(state, context);
    }

    context = ZrLanguageServer_LspContext_New(state);
    uri = ZrCore_String_Create(state, (TZrNativeString)"file:///inlay_unresolved_call.zr",
                               strlen("file:///inlay_unresolved_call.zr"));
    ZrCore_Array_Init(state, &hints, sizeof(SZrLspInlayHint *), 4);
    if (context != ZR_NULL && uri != ZR_NULL &&
        ZrLanguageServer_Lsp_UpdateDocument(state, context, uri, unresolved, strlen(unresolved), 1) &&
        ZrLanguageServer_Lsp_GetInlayHints(state, context, uri, range, &hints)) {
        unresolvedClean = ZR_TRUE;
        for (TZrSize index = 0; index < hints.length; index++) {
            SZrLspInlayHint **hintPtr = (SZrLspInlayHint **)ZrCore_Array_Get(&hints, index);
            if (hintPtr != ZR_NULL && *hintPtr != ZR_NULL &&
                (*hintPtr)->kind == ZR_LSP_INLAY_HINT_KIND_PARAMETER) {
                unresolvedClean = ZR_FALSE;
            }
        }
    }
    ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
    if (context != ZR_NULL) {
        ZrLanguageServer_LspContext_Free(state, context);
    }

    context = ZrLanguageServer_LspContext_New(state);
    uri = ZrCore_String_Create(state, (TZrNativeString)"file:///inlay_untyped_local.zr",
                               strlen("file:///inlay_untyped_local.zr"));
    ZrCore_Array_Init(state, &hints, sizeof(SZrLspInlayHint *), 4);
    if (context != ZR_NULL && uri != ZR_NULL &&
        ZrLanguageServer_Lsp_UpdateDocument(state, context, uri, untyped, strlen(untyped), 1) &&
        ZrLanguageServer_Lsp_GetInlayHints(state, context, uri, range, &hints)) {
        untypedClean = ZR_TRUE;
        for (TZrSize index = 0; index < hints.length; index++) {
            SZrLspInlayHint **hintPtr = (SZrLspInlayHint **)ZrCore_Array_Get(&hints, index);
            const TZrChar *edit = hintPtr != ZR_NULL ? inlay_hint_edit_text(*hintPtr) : ZR_NULL;
            if (edit != ZR_NULL) {
                untypedClean = ZR_FALSE;
            }
        }
    }
    ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
    if (context != ZR_NULL) {
        ZrLanguageServer_LspContext_Free(state, context);
    }

    if (!namedClean || !unresolvedClean || !untypedClean) {
        snprintf(reason, sizeof(reason),
                 "Named/unresolved/untyped inlay policy failed; named=%d unresolved=%d untyped=%d",
                 namedClean, unresolvedClean, untypedClean);
        TEST_FAIL(timer, summary, reason);
        return;
    }
    TEST_PASS(timer, summary);
}

typedef struct SZrInlayEditExpectation {
    TZrInt32 line;
    const TZrChar *labelPrefix;
    const TZrChar *editText;
} SZrInlayEditExpectation;

/* 每个带编辑的提示单独接受后都必须还是合法源码；不能按展示拼写写回的类型只保留标签。 */
static void test_inlay_edits_only_offer_source_writable_types(SZrState *state) {
    const TZrChar *summary = "LSP Inlay Edits Only Offer Source Writable Types";
    const TZrChar *content =
        "var container = import(\"zr.container\");\n"
        "class Box<T> {\n"
        "    pub @constructor() { }\n"
        "}\n"
        "struct Point {\n"
        "    pub var x = 3;\n"
        "}\n"
        "fn nothing() {\n"
        "}\n"
        "fn ratio() {\n"
        "    return 1.5;\n"
        "}\n"
        "fn count() {\n"
        "    return 42;\n"
        "}\n"
        "var number = 1;\n"
        "var text = \"a\";\n"
        "var boxed = new Box<int>();\n"
        "var items = [1, 2];\n"
        "var half = 1.5;\n"
        "var empty = null;\n"
        "var list = new container.LinkedList<int>();\n";
    static const SZrInlayEditExpectation expectations[] = {
        {0, ": zr.container", ZR_NULL},
        {5, ": object", ZR_NULL},
        {7, ": null", ZR_NULL},
        {9, ": double", ZR_NULL},
        {12, ": int", ": int "},
        {15, ": int", ": int"},
        {16, ": string", ": string"},
        {17, ": Box<int>", ": Box<int>"},
        {18, ": int[]", ": int[]"},
        {19, ": double", ZR_NULL},
        {20, ": null", ZR_NULL},
        {21, ": LinkedList<int>", ZR_NULL},
    };
    SZrTestTimer timer;
    SZrLspContext *context;
    SZrString *uri;
    SZrLspRange range;
    SZrArray hints;
    TZrChar reason[512];

    TEST_START(summary);
    context = ZrLanguageServer_LspContext_New(state);
    uri = ZrCore_String_Create(state, (TZrNativeString)"file:///inlay_source_writable_types.zr",
                               strlen("file:///inlay_source_writable_types.zr"));
    memset(&range, 0, sizeof(range));
    range.end.line = 40;
    ZrCore_Array_Init(state, &hints, sizeof(SZrLspInlayHint *), 16);
    if (context == ZR_NULL || uri == ZR_NULL ||
        !ZrLanguageServer_Lsp_UpdateDocument(state, context, uri, content, strlen(content), 1) ||
        !ZrLanguageServer_Lsp_GetInlayHints(state, context, uri, range, &hints)) {
        ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
        if (context != ZR_NULL) {
            ZrLanguageServer_LspContext_Free(state, context);
        }
        TEST_FAIL(timer, summary, "Failed to collect type inlays");
        return;
    }

    for (TZrSize expected = 0; expected < sizeof(expectations) / sizeof(expectations[0]); expected++) {
        const SZrInlayEditExpectation *want = &expectations[expected];
        SZrLspInlayHint *found = ZR_NULL;
        const TZrChar *edit;

        for (TZrSize index = 0; index < hints.length && found == ZR_NULL; index++) {
            SZrLspInlayHint **hintPtr = (SZrLspInlayHint **)ZrCore_Array_Get(&hints, index);
            const TZrChar *label = hintPtr != ZR_NULL && *hintPtr != ZR_NULL
                                       ? test_string_ptr((*hintPtr)->label)
                                       : ZR_NULL;
            if (label != ZR_NULL && (*hintPtr)->kind == ZR_LSP_INLAY_HINT_KIND_TYPE &&
                strncmp(label, want->labelPrefix, strlen(want->labelPrefix)) == 0 &&
                (want->line == 5 ? (*hintPtr)->position.line >= 5 && (*hintPtr)->position.line <= 6
                                 : (*hintPtr)->position.line == want->line)) {
                found = *hintPtr;
            }
        }
        edit = inlay_hint_edit_text(found);
        if (found == ZR_NULL ||
            (want->editText == ZR_NULL ? edit != ZR_NULL
                                       : edit == ZR_NULL || strcmp(edit, want->editText) != 0)) {
            snprintf(reason, sizeof(reason),
                     "Line %d expected label '%s' with edit '%s'; found=%d edit='%s'",
                     (int)want->line,
                     want->labelPrefix,
                     want->editText != ZR_NULL ? want->editText : "<none>",
                     found != ZR_NULL,
                     edit != ZR_NULL ? edit : "<none>");
            ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
            ZrLanguageServer_LspContext_Free(state, context);
            TEST_FAIL(timer, summary, reason);
            return;
        }
    }

    ZrLanguageServer_Lsp_FreeInlayHints(state, &hints);
    ZrLanguageServer_LspContext_Free(state, context);
    TEST_PASS(timer, summary);
}

#include "test_lsp_inlay_canonical_declaration_cases.h"
#include "test_lsp_completion_snapshot_fact_cases.h"
#include "test_lsp_signature_snapshot_fact_cases.h"

/* 运行本文件与三个 include 片段的 inlay、补全和签名用例，聚合失败交给 CTest。 */
int main(void) {
    SZrCallbackGlobal callbacks;
    SZrGlobalState *global;
    SZrState *state;

    printf("ZR VM LSP Inlay Semantic Fact Tests\n");
    printf("===================================\n\n");

    memset(&callbacks, 0, sizeof(callbacks));
    global = ZrCore_GlobalState_New(test_allocator, ZR_NULL, 12345, &callbacks);
    if (global == ZR_NULL) {
        printf("Failed to create global state\n");
        return 1;
    }

    state = global->mainThreadState;
    if (state == ZR_NULL) {
        ZrCore_GlobalState_Free(global);
        printf("Failed to get main state\n");
        return 1;
    }
    ZrCore_GlobalState_InitRegistry(state, global);

    test_inlay_hint_uses_initializer_numeric_fact(state);
    test_inlay_exact_edit_and_exclusive_range(state);
    test_inlay_parameter_names_and_no_guessed_type(state);
    test_inlay_edits_only_offer_source_writable_types(state);
    test_inlay_hint_fails_closed_without_resolved_declaration_fact(state);
    test_completion_detail_uses_initializer_numeric_fact(state);
    test_lsp_surfaces_segmented_numeric_range_in_inlay_completion_and_signature(state);
    test_completion_detail_uses_initializer_expression_fact(state);
    test_completion_detail_escapes_initializer_string_expression_fact(state);
    test_completion_detail_uses_initializer_logical_fact(state);
    test_completion_detail_uses_initializer_ownership_fact(state);
    test_signature_help_parameter_docs_use_argument_semantic_facts(state);
    test_completion_and_signature_use_ownership_intrinsic_fact(state);
    test_signature_before_unrelated_parse_error(state);
    test_inlay_hint_enumerates_canonical_declarations_without_symbol_table(state);
    test_inlay_hint_generic_inferred_return_uses_source_parameter_name(state);
    test_inlay_hint_nested_generic_inferred_return_uses_source_parameter_name(state);
    test_completion_does_not_materialize_missing_snapshot_facts(state);
    test_signature_does_not_materialize_missing_snapshot_facts(state);
    test_inlay_hint_range_end_is_exclusive_for_adjacent_ranges(state);

    ZrCore_GlobalState_Free(global);

    printf("\n==========\n");
    printf("All LSP Inlay Semantic Fact Tests Completed\n");
    printf("==========\n");
    return g_failures == 0 ? 0 : 1;
}
