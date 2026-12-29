#include "semantic/analyzer/semantic_analyzer_internal.h"

#include <string.h>

/** 将 parser 的结构化修复复制进 LSP 诊断，供 code action 投影读取。 */
TZrBool ZrLanguageServer_Diagnostic_AddFix(
        SZrState *state,
        SZrDiagnostic *diagnostic,
        const SZrStructuredDiagnosticFix *structuredFix) {
    SZrDiagnosticFix fix;
    const TZrChar *title;
    const TZrChar *editText;

    if (state == ZR_NULL || diagnostic == ZR_NULL || structuredFix == ZR_NULL ||
        structuredFix->title == ZR_NULL || structuredFix->editText == ZR_NULL) {
        return ZR_FALSE;
    }

    title = ZrCore_String_GetNativeString(structuredFix->title);
    editText = ZrCore_String_GetNativeString(structuredFix->editText);
    if (title == ZR_NULL || editText == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!diagnostic->fixes.isValid) {
        ZrCore_Array_Init(state,
                          &diagnostic->fixes,
                          sizeof(SZrDiagnosticFix),
                          ZR_LSP_SMALL_ARRAY_INITIAL_CAPACITY);
    }

    memset(&fix, 0, sizeof(fix));
    fix.title = ZrCore_String_Create(state, (TZrNativeString)title, strlen(title));
    fix.editRange = structuredFix->editRange;
    fix.editText = ZrCore_String_Create(state, (TZrNativeString)editText, strlen(editText));
    fix.applicability = structuredFix->applicability;
    SZrString *strings[] = {fix.editRange.source, fix.title, fix.editText};
    if (fix.title == ZR_NULL || fix.editText == ZR_NULL ||
        !ZrLanguageServer_Diagnostic_HoldStrings(state, diagnostic, strings, ZR_ARRAY_COUNT(strings))) {
        return ZR_FALSE;
    }

    ZrCore_Array_Push(state, &diagnostic->fixes, &fix);
    return ZR_TRUE;
}
