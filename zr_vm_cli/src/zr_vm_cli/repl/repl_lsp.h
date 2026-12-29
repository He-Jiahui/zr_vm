#ifndef ZR_VM_CLI_REPL_LSP_H
#define ZR_VM_CLI_REPL_LSP_H

#include "repl/repl_complete.h"
#include "repl/repl_session.h"

typedef struct ZrCliReplLsp {
    TZrBool available;
    TZrSize version;
    TZrChar hover[512];
    TZrChar signature[256];
    TZrChar diagnostic[256];
    TZrSize diagnosticCount;
} ZrCliReplLsp;

int ZrCli_ReplLsp_Init(ZrCliReplLsp *lsp, ZrCliReplSession *session);
void ZrCli_ReplLsp_Free(ZrCliReplLsp *lsp, ZrCliReplSession *session);
TZrBool ZrCli_ReplLsp_Update(ZrCliReplLsp *lsp, ZrCliReplSession *session, const TZrChar *content);
TZrBool ZrCli_ReplLsp_Complete(ZrCliReplLsp *lsp,
                               ZrCliReplSession *session,
                               const TZrChar *content,
                               TZrSize cursor,
                               ZrCliReplCompleteList *list);
TZrBool ZrCli_ReplLsp_Query(ZrCliReplLsp *lsp,
                            ZrCliReplSession *session,
                            const TZrChar *content,
                            TZrSize cursor);
TZrBool ZrCli_ReplLsp_OpenWorkspace(ZrCliReplLsp *lsp, ZrCliReplSession *session, const TZrChar *rootPath);
TZrBool ZrCli_ReplLsp_WorkspaceSymbols(ZrCliReplLsp *lsp,
                                       ZrCliReplSession *session,
                                       const TZrChar *query,
                                       ZrCliReplCompleteList *list);

#endif
