#ifndef ZR_VM_CLI_REPL_LINE_H
#define ZR_VM_CLI_REPL_LINE_H

#include "repl/repl_complete.h"
#include "repl/repl_history.h"

typedef enum EZrCliReplLineStatus {
    ZR_CLI_REPL_LINE_OK = 1,
    ZR_CLI_REPL_LINE_EOF = 0,
    ZR_CLI_REPL_LINE_INTERRUPT = -2,
    ZR_CLI_REPL_LINE_ERROR = -1,
    ZR_CLI_REPL_LINE_HELP = -3,
    ZR_CLI_REPL_LINE_BINDINGS = -4,
    ZR_CLI_REPL_LINE_ESCAPE = -5,
    ZR_CLI_REPL_LINE_PAGE_UP = -6,
    ZR_CLI_REPL_LINE_PAGE_DOWN = -7
} EZrCliReplLineStatus;

typedef void (*FZrCliReplCompleteHook)(void *userData,
                                       const TZrChar *line,
                                       TZrSize cursor,
                                       ZrCliReplCompleteList *list);

/** @brief 在原始终端上读取一行，支持历史、光标移动和 Tab 补全。
 *  @note 成功时 *outLine 指向内部缓冲，调用方不得释放；下次读取会覆盖。
 */
int ZrCli_ReplLine_Read(const TZrChar *prompt,
                        TZrChar **outLine,
                        ZrCliReplHistory *history,
                        FZrCliReplCompleteHook completeHook,
                        void *completeUserData);

#endif
