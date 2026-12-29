#ifndef ZR_VM_CLI_REPL_HISTORY_H
#define ZR_VM_CLI_REPL_HISTORY_H

#include "zr_vm_common.h"

typedef struct ZrCliReplHistory {
    TZrChar **items;
    TZrSize count;
    TZrSize capacity;
    TZrSize cursor;
} ZrCliReplHistory;

void ZrCli_ReplHistory_Init(ZrCliReplHistory *history);
void ZrCli_ReplHistory_Free(ZrCliReplHistory *history);
TZrBool ZrCli_ReplHistory_Add(ZrCliReplHistory *history, const TZrChar *text);
void ZrCli_ReplHistory_ResetCursor(ZrCliReplHistory *history);
const TZrChar *ZrCli_ReplHistory_Previous(ZrCliReplHistory *history);
const TZrChar *ZrCli_ReplHistory_Next(ZrCliReplHistory *history);
void ZrCli_ReplHistory_Write(const ZrCliReplHistory *history);

#endif
