#ifndef ZR_VM_CLI_REPL_COMPLETE_H
#define ZR_VM_CLI_REPL_COMPLETE_H

#include "repl/repl_session.h"

typedef struct ZrCliReplCompleteList {
    TZrChar **items;
    TZrSize count;
    TZrSize capacity;
} ZrCliReplCompleteList;

void ZrCli_ReplComplete_Init(ZrCliReplCompleteList *list);
void ZrCli_ReplComplete_Free(ZrCliReplCompleteList *list);
/** @brief 按当前行前缀收集命令、关键字和会话 binding；结果按字典序去重。 */
TZrBool ZrCli_ReplComplete_Collect(ZrCliReplCompleteList *list,
                                   const ZrCliReplSession *session,
                                   const TZrChar *line,
                                   TZrSize cursor);
/** @brief 返回所有候选项的最长公共前缀长度，供 Tab 一次补全。 */
TZrSize ZrCli_ReplComplete_CommonPrefix(const ZrCliReplCompleteList *list, const TZrChar *prefix);

#endif
