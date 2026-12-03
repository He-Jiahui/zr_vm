#include "project/lsp_project_internal.h"
#include "zr_vm_language_server/lsp_uri.h"

#ifdef ZR_CACHE_LSP_READER
#include "runtime/cache_storage.h"
typedef struct CacheQuery {
    SZrState *state;
    SZrLspContext *context;
} CacheQuery;

static int use_disk(void *data, const char *path) {
    CacheQuery *q = data;
    SZrString *uri = ZrLanguageServer_LspUri_FromNativePath(q->state, path);
    if (!uri)
        return 0;
    SZrFileVersion *version = ZrLanguageServer_Lsp_GetDocumentFileVersion(q->context, uri);
    return !version || !version->isOpenDocument;
}
#endif

TZrBool ZrLanguageServer_Lsp_GetCachedModuleMetadata(SZrState *state, SZrLspContext *context,
        SZrString *projectUri, SZrString *moduleName, char signature[17], size_t *exportCount) {
#ifdef ZR_CACHE_LSP_READER
    if (!state || !context || !projectUri || !moduleName || !signature || !exportCount)
        return ZR_FALSE;
    SZrLspProjectIndex *index = ZrLanguageServer_LspProject_FindProjectByProjectUri(context, projectUri, NULL);
    SZrFileVersion *manifest = ZrLanguageServer_Lsp_GetDocumentFileVersion(context, projectUri);
    if (index && index->project && (!manifest || !manifest->isOpenDocument)) {
        CacheQuery q = {state, context};
        return zr_cache_read_metadata(state, index->project, ZrCore_String_GetNativeString(moduleName),
                                      use_disk, &q, signature, exportCount);
    }
#else
    (void)state; (void)context; (void)projectUri; (void)moduleName; (void)signature; (void)exportCount;
#endif
    return ZR_FALSE;
}
