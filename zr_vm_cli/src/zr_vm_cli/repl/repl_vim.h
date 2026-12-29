#ifndef ZR_VM_CLI_REPL_VIM_H
#define ZR_VM_CLI_REPL_VIM_H

#include "repl/repl_complete.h"
#include "repl/repl_history.h"
#include "repl/repl_term.h"

typedef enum EZrCliReplVimMode {
    ZR_CLI_REPL_VIM_INSERT = 0,
    ZR_CLI_REPL_VIM_NORMAL = 1,
    ZR_CLI_REPL_VIM_VISUAL = 2,
    ZR_CLI_REPL_VIM_COMMAND = 3
} EZrCliReplVimMode;

typedef struct ZrCliReplVim {
    TZrChar *text;
    TZrSize length;
    TZrSize capacity;
    TZrSize cursor;
    TZrSize visualAnchor;
    EZrCliReplVimMode mode;
    TZrChar pending;
    TZrChar command[128];
    TZrSize commandLength;
    TZrChar search[128];
    TZrChar yank[1024];
    TZrSize yankLength;
    TZrChar *undo;
    TZrSize undoLength;
    TZrBool submitRequested;
    TZrBool quitRequested;
    TZrBool leaveTuiRequested;
} ZrCliReplVim;

void ZrCli_ReplVim_Init(ZrCliReplVim *vim);
void ZrCli_ReplVim_Free(ZrCliReplVim *vim);
void ZrCli_ReplVim_SetText(ZrCliReplVim *vim, const TZrChar *text);
const TZrChar *ZrCli_ReplVim_ModeName(const ZrCliReplVim *vim);
TZrBool ZrCli_ReplVim_HandleKey(ZrCliReplVim *vim,
                                const SZrCliReplKey *key,
                                ZrCliReplHistory *history,
                                ZrCliReplCompleteList *completions);
void ZrCli_ReplVim_ApplyCompletion(ZrCliReplVim *vim, const TZrChar *item);

#endif
