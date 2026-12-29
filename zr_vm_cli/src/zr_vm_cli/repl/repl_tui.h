#ifndef ZR_VM_CLI_REPL_TUI_H
#define ZR_VM_CLI_REPL_TUI_H

#include "repl/repl_complete.h"
#include "repl/repl_history.h"
#include "repl/repl_lsp.h"
#include "repl/repl_session.h"
#include "repl/repl_workspace.h"

typedef struct ZrCliReplTuiHost {
    ZrCliReplSession *session;
    ZrCliReplHistory *history;
    ZrCliReplLsp *lsp;
    ZrCliReplWorkspace *workspace;
    void *userData;
    int (*handleLine)(void *userData, const TZrChar *line, TZrBool *quit);
    const TZrChar *(*prompt)(void *userData);
    void (*complete)(void *userData, const TZrChar *line, TZrSize cursor, ZrCliReplCompleteList *list);
    const TZrChar *(*openedSource)(void *userData);
    void (*clearOpened)(void *userData);
} ZrCliReplTuiHost;

/** @brief 终端足够大时进入全屏 REPL；失败时返回非 0，由调用方回退到行模式。 */
int ZrCli_ReplTui_Run(ZrCliReplTuiHost *host);

#endif
