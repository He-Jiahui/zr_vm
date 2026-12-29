#include "repl/repl_lsp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zr_vm_core/array.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/string.h"

#if defined(ZR_VM_CLI_HAS_LANGUAGE_SERVER)
#include "zr_vm_language_server.h"
#include "project/lsp_workspace.h"
#endif

#if defined(ZR_VM_CLI_HAS_LANGUAGE_SERVER)
static SZrLspContext *g_zr_cli_repl_lsp_context = ZR_NULL;
static SZrString *g_zr_cli_repl_lsp_uri = ZR_NULL;

static void lsp_free_completions(SZrState *state, SZrArray *items) {
    TZrSize index;
    if (state == ZR_NULL || items == ZR_NULL) {
        return;
    }
    for (index = 0u; index < items->length; index++) {
        SZrLspCompletionItem **itemPtr = (SZrLspCompletionItem **)ZrCore_Array_Get(items, index);
        if (itemPtr != ZR_NULL && *itemPtr != ZR_NULL) {
            ZrCore_Memory_RawFree(state->global, *itemPtr, sizeof(SZrLspCompletionItem));
        }
    }
    ZrCore_Array_Free(state, items);
}

static void lsp_free_hover(SZrState *state, SZrLspHover *hover) {
    if (state == ZR_NULL || hover == ZR_NULL) {
        return;
    }
    ZrCore_Array_Free(state, &hover->contents);
    ZrCore_Memory_RawFree(state->global, hover, sizeof(SZrLspHover));
}

static SZrLspPosition lsp_position_from_cursor(const TZrChar *content, TZrSize cursor) {
    SZrFilePosition filePosition;
    memset(&filePosition, 0, sizeof(filePosition));
    filePosition.offset = cursor;
    filePosition.line = 1;
    filePosition.column = 1;
    return ZrLanguageServer_LspPosition_FromFilePositionWithContent(
            filePosition, content, content != ZR_NULL ? strlen(content) : 0u);
}

static TZrBool lsp_complete_add(ZrCliReplCompleteList *list, const TZrChar *text) {
    TZrSize index;
    TZrChar *copy;
    TZrChar **grown;
    TZrSize nextCapacity;
    if (list == ZR_NULL || text == ZR_NULL || text[0] == '\0') {
        return ZR_FALSE;
    }
    for (index = 0u; index < list->count; index++) {
        if (strcmp(list->items[index], text) == 0) {
            return ZR_TRUE;
        }
    }
    copy = (TZrChar *)malloc(strlen(text) + 1u);
    if (copy == ZR_NULL) {
        return ZR_FALSE;
    }
    memcpy(copy, text, strlen(text) + 1u);
    if (list->count + 1u > list->capacity) {
        nextCapacity = list->capacity == 0u ? 16u : list->capacity * 2u;
        grown = (TZrChar **)realloc(list->items, nextCapacity * sizeof(TZrChar *));
        if (grown == ZR_NULL) {
            free(copy);
            return ZR_FALSE;
        }
        list->items = grown;
        list->capacity = nextCapacity;
    }
    list->items[list->count++] = copy;
    return ZR_TRUE;
}
#endif

int ZrCli_ReplLsp_Init(ZrCliReplLsp *lsp, ZrCliReplSession *session) {
    if (lsp == ZR_NULL) {
        return 1;
    }
    memset(lsp, 0, sizeof(*lsp));
#if defined(ZR_VM_CLI_HAS_LANGUAGE_SERVER)
    if (session == ZR_NULL || session->state == ZR_NULL) {
        return 1;
    }
    g_zr_cli_repl_lsp_context = ZrLanguageServer_LspContext_New(session->state);
    g_zr_cli_repl_lsp_uri = ZrCore_String_CreateFromNative(session->state, "file:///repl/buffer.zr");
    if (g_zr_cli_repl_lsp_context == ZR_NULL || g_zr_cli_repl_lsp_uri == ZR_NULL) {
        ZrCli_ReplLsp_Free(lsp, session);
        return 1;
    }
    lsp->available = ZR_TRUE;
    lsp->version = 1u;
    return 0;
#else
    (void)session;
    return 1;
#endif
}

void ZrCli_ReplLsp_Free(ZrCliReplLsp *lsp, ZrCliReplSession *session) {
#if defined(ZR_VM_CLI_HAS_LANGUAGE_SERVER)
    if (session != ZR_NULL && session->state != ZR_NULL && g_zr_cli_repl_lsp_context != ZR_NULL) {
        ZrLanguageServer_LspContext_Free(session->state, g_zr_cli_repl_lsp_context);
    }
    g_zr_cli_repl_lsp_context = ZR_NULL;
    g_zr_cli_repl_lsp_uri = ZR_NULL;
#else
    (void)session;
#endif
    if (lsp != ZR_NULL) {
        memset(lsp, 0, sizeof(*lsp));
    }
}

TZrBool ZrCli_ReplLsp_Update(ZrCliReplLsp *lsp, ZrCliReplSession *session, const TZrChar *content) {
#if defined(ZR_VM_CLI_HAS_LANGUAGE_SERVER)
    if (lsp == ZR_NULL || !lsp->available || session == ZR_NULL || session->state == ZR_NULL || content == ZR_NULL) {
        return ZR_FALSE;
    }
    lsp->version++;
    return ZrLanguageServer_Lsp_UpdateDocument(
            session->state, g_zr_cli_repl_lsp_context, g_zr_cli_repl_lsp_uri, content, strlen(content), lsp->version);
#else
    (void)lsp;
    (void)session;
    (void)content;
    return ZR_FALSE;
#endif
}

TZrBool ZrCli_ReplLsp_Complete(ZrCliReplLsp *lsp,
                               ZrCliReplSession *session,
                               const TZrChar *content,
                               TZrSize cursor,
                               ZrCliReplCompleteList *list) {
#if defined(ZR_VM_CLI_HAS_LANGUAGE_SERVER)
    SZrArray items;
    SZrLspPosition position;
    TZrSize index;
    if (lsp == ZR_NULL || !lsp->available || session == ZR_NULL || list == ZR_NULL || content == ZR_NULL) {
        return ZR_FALSE;
    }
    if (!ZrCli_ReplLsp_Update(lsp, session, content)) {
        return ZR_FALSE;
    }
    memset(&items, 0, sizeof(items));
    if (!ZrCore_Array_TryInit(session->state, &items, sizeof(SZrLspCompletionItem *), 16u)) {
        return ZR_FALSE;
    }
    position = lsp_position_from_cursor(content, cursor);
    if (!ZrLanguageServer_Lsp_GetCompletion(
                session->state, g_zr_cli_repl_lsp_context, g_zr_cli_repl_lsp_uri, position, &items)) {
        lsp_free_completions(session->state, &items);
        return ZR_FALSE;
    }
    for (index = 0u; index < items.length; index++) {
        SZrLspCompletionItem **itemPtr = (SZrLspCompletionItem **)ZrCore_Array_Get(&items, index);
        if (itemPtr != ZR_NULL && *itemPtr != ZR_NULL && (*itemPtr)->label != ZR_NULL) {
            (void)lsp_complete_add(list, ZrCore_String_GetNativeString((*itemPtr)->label));
        }
    }
    lsp_free_completions(session->state, &items);
    return ZR_TRUE;
#else
    (void)lsp;
    (void)session;
    (void)content;
    (void)cursor;
    (void)list;
    return ZR_FALSE;
#endif
}

TZrBool ZrCli_ReplLsp_Query(ZrCliReplLsp *lsp,
                            ZrCliReplSession *session,
                            const TZrChar *content,
                            TZrSize cursor) {
#if defined(ZR_VM_CLI_HAS_LANGUAGE_SERVER)
    SZrLspHover *hover = ZR_NULL;
    SZrLspSignatureHelp *signature = ZR_NULL;
    SZrArray diagnostics;
    SZrLspPosition position;
    if (lsp == ZR_NULL || !lsp->available || session == ZR_NULL || content == ZR_NULL) {
        return ZR_FALSE;
    }
    lsp->hover[0] = '\0';
    lsp->signature[0] = '\0';
    lsp->diagnostic[0] = '\0';
    lsp->diagnosticCount = 0u;
    if (!ZrCli_ReplLsp_Update(lsp, session, content)) {
        return ZR_FALSE;
    }
    position = lsp_position_from_cursor(content, cursor);
    if (ZrLanguageServer_Lsp_GetHover(
                session->state, g_zr_cli_repl_lsp_context, g_zr_cli_repl_lsp_uri, position, &hover) &&
        hover != ZR_NULL && hover->contents.length > 0u) {
        SZrString **text = (SZrString **)ZrCore_Array_Get(&hover->contents, 0u);
        if (text != ZR_NULL && *text != ZR_NULL) {
            snprintf(lsp->hover, sizeof(lsp->hover), "%s", ZrCore_String_GetNativeString(*text));
        }
        lsp_free_hover(session->state, hover);
    }
    if (ZrLanguageServer_Lsp_GetSignatureHelp(
                session->state, g_zr_cli_repl_lsp_context, g_zr_cli_repl_lsp_uri, position, &signature) &&
        signature != ZR_NULL && signature->signatures.length > 0u) {
        SZrLspSignatureInformation **info =
                (SZrLspSignatureInformation **)ZrCore_Array_Get(&signature->signatures, 0u);
        if (info != ZR_NULL && *info != ZR_NULL && (*info)->label != ZR_NULL) {
            snprintf(lsp->signature, sizeof(lsp->signature), "%s", ZrCore_String_GetNativeString((*info)->label));
        }
        ZrLanguageServer_LspSignatureHelp_Free(session->state, signature);
    }
    memset(&diagnostics, 0, sizeof(diagnostics));
    if (ZrCore_Array_TryInit(session->state, &diagnostics, sizeof(SZrLspDiagnostic *), 8u) &&
        ZrLanguageServer_Lsp_GetDiagnostics(
                session->state, g_zr_cli_repl_lsp_context, g_zr_cli_repl_lsp_uri, &diagnostics)) {
        lsp->diagnosticCount = diagnostics.length;
        if (diagnostics.length > 0u) {
            SZrLspDiagnostic **item = (SZrLspDiagnostic **)ZrCore_Array_Get(&diagnostics, 0u);
            if (item != ZR_NULL && *item != ZR_NULL && (*item)->message != ZR_NULL) {
                snprintf(lsp->diagnostic, sizeof(lsp->diagnostic), "%s", ZrCore_String_GetNativeString((*item)->message));
            }
        }
    }
    ZrLanguageServer_Lsp_FreeDiagnostics(session->state, &diagnostics);
    return ZR_TRUE;
#else
    (void)lsp;
    (void)session;
    (void)content;
    (void)cursor;
    return ZR_FALSE;
#endif
}

TZrBool ZrCli_ReplLsp_OpenWorkspace(ZrCliReplLsp *lsp, ZrCliReplSession *session, const TZrChar *rootPath) {
#if defined(ZR_VM_CLI_HAS_LANGUAGE_SERVER)
    SZrString *uri;
    if (lsp == ZR_NULL || !lsp->available || session == ZR_NULL || rootPath == ZR_NULL) {
        return ZR_FALSE;
    }
    uri = ZrLanguageServer_LspUri_FromNativePath(session->state, rootPath);
    if (uri == ZR_NULL) {
        return ZR_FALSE;
    }
    return ZrLanguageServer_LspWorkspace_AddFolder(session->state, g_zr_cli_repl_lsp_context, uri);
#else
    (void)lsp;
    (void)session;
    (void)rootPath;
    return ZR_FALSE;
#endif
}

TZrBool ZrCli_ReplLsp_WorkspaceSymbols(ZrCliReplLsp *lsp,
                                       ZrCliReplSession *session,
                                       const TZrChar *query,
                                       ZrCliReplCompleteList *list) {
#if defined(ZR_VM_CLI_HAS_LANGUAGE_SERVER)
    SZrArray symbols;
    SZrString *queryString;
    TZrSize index;
    if (lsp == ZR_NULL || !lsp->available || session == ZR_NULL || query == ZR_NULL || list == ZR_NULL) {
        return ZR_FALSE;
    }
    queryString = ZrCore_String_CreateFromNative(session->state, (TZrNativeString)query);
    memset(&symbols, 0, sizeof(symbols));
    if (queryString == ZR_NULL || !ZrCore_Array_TryInit(session->state, &symbols, sizeof(SZrLspSymbolInformation *), 16u)) {
        return ZR_FALSE;
    }
    if (!ZrLanguageServer_Lsp_GetWorkspaceSymbols(session->state, g_zr_cli_repl_lsp_context, queryString, &symbols)) {
        ZrCore_Array_Free(session->state, &symbols);
        return ZR_FALSE;
    }
    for (index = 0u; index < symbols.length; index++) {
        SZrLspSymbolInformation **item = (SZrLspSymbolInformation **)ZrCore_Array_Get(&symbols, index);
        if (item != ZR_NULL && *item != ZR_NULL && (*item)->name != ZR_NULL) {
            (void)lsp_complete_add(list, ZrCore_String_GetNativeString((*item)->name));
        }
        if (item != ZR_NULL && *item != ZR_NULL) {
            ZrCore_Memory_RawFree(session->state->global, *item, sizeof(SZrLspSymbolInformation));
        }
    }
    ZrCore_Array_Free(session->state, &symbols);
    return ZR_TRUE;
#else
    (void)lsp;
    (void)session;
    (void)query;
    (void)list;
    return ZR_FALSE;
#endif
}
