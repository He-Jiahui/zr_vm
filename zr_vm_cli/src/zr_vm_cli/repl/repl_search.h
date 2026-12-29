#ifndef ZR_VM_CLI_REPL_SEARCH_H
#define ZR_VM_CLI_REPL_SEARCH_H

#include "zr_vm_common.h"

/** @brief 联网搜索并把可读结果写入调用方缓冲；失败时写入原因。 */
TZrBool ZrCli_ReplSearch_Query(const TZrChar *query, TZrChar *outText, TZrSize outSize);

#endif
