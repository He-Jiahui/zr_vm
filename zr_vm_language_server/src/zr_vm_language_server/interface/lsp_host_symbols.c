#include "interface/lsp_interface_internal.h"
#include "metadata/lsp_native_declaration_projection.h"
#include "metadata/lsp_virtual_document_identity.h"
#include "module/lsp_host_catalog.h"

/* The published catalog contains module links, functions and top-level types.
 * Never infer additional symbols from parameter names or documentation. */
static TZrInt32 host_symbol_kind(const SZrLspVirtualRecord *record) {
    switch (record->kind) {
        case ZR_LSP_VIRTUAL_DECLARATION_MODULE:
        case ZR_LSP_VIRTUAL_DECLARATION_MODULE_LINK:
            return ZR_LSP_SYMBOL_KIND_MODULE;
        case ZR_LSP_VIRTUAL_DECLARATION_FUNCTION:
            return ZR_LSP_SYMBOL_KIND_FUNCTION;
        case ZR_LSP_VIRTUAL_DECLARATION_TYPE: {
            const ZrLibTypeDescriptor *type = record->declarationIdentity;
            return type->prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT
                    ? ZR_LSP_SYMBOL_KIND_STRUCT : ZR_LSP_SYMBOL_KIND_CLASS;
        }
        default:
            return 0;
    }
}

static SZrLspPosition host_position(const SZrLspLineIndex *lines, TZrSize offset) {
    return ZrLanguageServer_LspLineIndex_ByteOffsetToUtf16Position(
            lines, lines->content, lines->contentLength, offset);
}

/* Search and flat results navigate to exactly the name used by definition and
 * hover. Hierarchical outlines also carry the full rendered declaration. */
static TZrBool append_host_module(SZrState *state, SZrLspContext *context,
                                  const ZrLibModuleDescriptor *descriptor, SZrString *uri,
                                  SZrString *query, SZrArray *result, SZrArray *placements) {
    SZrArray records = {0};
    SZrLspLineIndex lines = {0};
    SZrString *text = ZR_NULL;
    TZrBool ok = ZR_FALSE;
    if (!ZrLanguageServer_LspNativeDeclarationProjection_Build(state, descriptor, uri, &text, &records) || !text) {
        goto cleanup;
    }
    const TZrChar *content = ZrCore_String_GetNativeString(text);
    if (!ZrLanguageServer_LspLineIndex_Build(state, &lines, content, strlen(content))) {
        goto cleanup;
    }
    SZrString *module = ZrCore_String_CreateFromNative(state, (TZrNativeString)descriptor->moduleName);
    if (!module) {
        goto cleanup;
    }
    TZrSize parent = result->length + 1;
    for (TZrSize i = 0; i < records.length; ++i) {
        if (ZrLanguageServer_LspContext_IsRequestCancellationRequested(context)) {
            goto cleanup;
        }
        const SZrLspVirtualRecord *record = ZrCore_Array_Get(&records, i);
        TZrBool root = record->kind == ZR_LSP_VIRTUAL_DECLARATION_MODULE;
        TZrInt32 kind = host_symbol_kind(record);
        /* A category has its own searchable declaration. Its root alias is
         * useful in the root outline, but would duplicate a workspace hit. */
        if (!kind || (query && record->kind == ZR_LSP_VIRTUAL_DECLARATION_MODULE_LINK)) {
            continue;
        }
        SZrString *name = root ? module : ZrCore_String_CreateFromNative(state, (TZrNativeString)record->name);
        if (!name) {
            goto cleanup;
        }
        if (query && !ZrLanguageServer_Lsp_StringContainsCaseInsensitive(name, query)) {
            continue;
        }
        SZrLspSymbolInformation *info = ZrCore_Memory_RawMalloc(state->global, sizeof(*info));
        if (!info) {
            goto cleanup;
        }
        info->name = name;
        info->kind = kind;
        info->containerName = root ? ZR_NULL : module;
        info->location.uri = uri;
        info->location.range.start = host_position(&lines, record->range.start.offset);
        info->location.range.end = host_position(&lines, record->range.end.offset);
        if (placements) {
            SZrLspDocumentSymbolPlacement placement = {info->location.range, root ? 0 : parent};
            TZrSize start = record->declarationStart, end = record->declarationEnd;
            while (start < end && content[start] == ' ') {
                ++start;
            }
            if (start < end && content[end - 1] == '\n') {
                --end;
            }
            info->location.range.start = host_position(&lines, start);
            info->location.range.end = host_position(&lines, end);
            ZrCore_Array_Push(state, placements, &placement);
        }
        ZrCore_Array_Push(state, result, &info);
    }
    ok = ZR_TRUE;
cleanup:
    ZrLanguageServer_LspLineIndex_Free(state, &lines);
    ZrCore_Array_Free(state, &records);
    return ok;
}

TZrBool ZrLanguageServer_LspHostSymbols_Outline(
        SZrState *state, SZrLspContext *context, SZrString *uri, SZrArray *result, SZrArray *placements) {
    SZrLspVirtualDocumentIdentity identity;
    const ZrLibModuleDescriptor *descriptor;
    /* Restrict this metadata-only path to host publications before resolving
     * the URI. Never load a physical descriptor plugin to answer an outline. */
    if (!ZrLanguageServer_LspVirtualDocumentIdentity_Parse(state, uri, &identity) ||
        !ZrLanguageServer_LspVirtualDocumentIdentity_IsHost(&identity) ||
        !ZrLanguageServer_LspVirtualDocumentIdentity_ResolveNativeDescriptor(
                state, context, uri, ZR_NULL, ZR_NULL, &descriptor)) {
        return ZR_FALSE;
    }
    return append_host_module(state, context, descriptor, uri, ZR_NULL, result, placements);
}

TZrBool ZrLanguageServer_LspHostSymbols_Search(
        SZrState *state, SZrLspContext *context, SZrString *query, SZrArray *result) {
    for (TZrSize i = 0; i < context->projectIndexes.length; ++i) {
        if (ZrLanguageServer_LspContext_IsRequestCancellationRequested(context)) {
            return ZR_FALSE;
        }
        SZrLspProjectIndex *project = *(SZrLspProjectIndex **)ZrCore_Array_Get(&context->projectIndexes, i);
        if (!project || !project->hostCatalog || !project->projectFileUri) {
            continue;
        }
        const ZrLibModuleDescriptor *descriptor;
        for (TZrSize j = 0; (descriptor = ZrLspHostCatalog_At(project->hostCatalog, j)) != ZR_NULL; ++j) {
            SZrString *name = ZrCore_String_CreateFromNative(state, (TZrNativeString)descriptor->moduleName);
            SZrString *uri = ZR_NULL;
            if (!name || !ZrLanguageServer_LspVirtualDocumentIdentity_ResolveNativeUri(
                    state, context, project, name, &uri) ||
                !append_host_module(state, context, descriptor, uri, query, result, ZR_NULL)) {
                return ZR_FALSE;
            }
        }
    }
    return ZR_TRUE;
}
