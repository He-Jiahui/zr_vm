#ifndef ZR_VM_CLI_REPL_TERM_H
#define ZR_VM_CLI_REPL_TERM_H

#include "zr_vm_common.h"

typedef enum EZrCliReplKeyKind {
    ZR_CLI_REPL_KEY_NONE = 0,
    ZR_CLI_REPL_KEY_CHAR = 1,
    ZR_CLI_REPL_KEY_ENTER = 2,
    ZR_CLI_REPL_KEY_BACKSPACE = 3,
    ZR_CLI_REPL_KEY_DELETE = 4,
    ZR_CLI_REPL_KEY_LEFT = 5,
    ZR_CLI_REPL_KEY_RIGHT = 6,
    ZR_CLI_REPL_KEY_UP = 7,
    ZR_CLI_REPL_KEY_DOWN = 8,
    ZR_CLI_REPL_KEY_HOME = 9,
    ZR_CLI_REPL_KEY_END = 10,
    ZR_CLI_REPL_KEY_TAB = 11,
    ZR_CLI_REPL_KEY_INTERRUPT = 12,
    ZR_CLI_REPL_KEY_EOF = 13,
    ZR_CLI_REPL_KEY_CLEAR = 14,
    ZR_CLI_REPL_KEY_PAGE_UP = 15,
    ZR_CLI_REPL_KEY_PAGE_DOWN = 16,
    ZR_CLI_REPL_KEY_ESCAPE = 17,
    ZR_CLI_REPL_KEY_F1 = 18,
    ZR_CLI_REPL_KEY_F2 = 19,
    ZR_CLI_REPL_KEY_RESIZE = 20,
    ZR_CLI_REPL_KEY_CTRL = 21,
    ZR_CLI_REPL_KEY_F3 = 22,
    ZR_CLI_REPL_KEY_F4 = 23
} EZrCliReplKeyKind;

typedef struct SZrCliReplKey {
    EZrCliReplKeyKind kind;
    TZrChar text[8];
    TZrChar ctrl;
} SZrCliReplKey;

/** @brief stdin 与 stdout 都连到终端时才启用行编辑和 TUI。 */
TZrBool ZrCli_ReplTerm_IsInteractive(void);
/** @brief 读取当前终端行列；失败时写入保守默认值并返回 ZR_FALSE。 */
TZrBool ZrCli_ReplTerm_GetSize(TZrUInt32 *rows, TZrUInt32 *columns);
/** @brief 进入原始输入模式并尽量打开 VT 序列；失败时保持原终端状态。 */
TZrBool ZrCli_ReplTerm_EnableRaw(void);
/** @brief 恢复进入原始模式前的终端状态；重复调用安全。 */
void ZrCli_ReplTerm_DisableRaw(void);
/** @brief 阻塞读取一个按键；超时或中断时 kind 为 NONE 以外的控制键。 */
TZrBool ZrCli_ReplTerm_ReadKey(SZrCliReplKey *key);
/** @brief 在 timeoutMs 内读取按键；超时返回 ZR_FALSE 且 kind 为 NONE。 */
TZrBool ZrCli_ReplTerm_ReadKeyTimeout(SZrCliReplKey *key, TZrUInt32 timeoutMs);
/** @brief 若终端尺寸相对上次观察值变化则写回新尺寸并返回 ZR_TRUE。 */
TZrBool ZrCli_ReplTerm_PollResize(TZrUInt32 *rows, TZrUInt32 *columns);
/** @brief 向交互终端写文本；TUI 重定向标准流后仍写回原控制台。 */
void ZrCli_ReplTerm_Write(const TZrChar *text);
/** @brief 按 printf 格式写到交互终端。 */
void ZrCli_ReplTerm_Writef(const TZrChar *format, ...);
/** @brief 保存当前标准输出/错误，供 TUI 捕获日志后仍能绘制界面。 */
TZrBool ZrCli_ReplTerm_CaptureBegin(void);
/** @brief 从捕获管道取出已产生的输出；无数据时返回 0。 */
TZrSize ZrCli_ReplTerm_CaptureRead(TZrChar *buffer, TZrSize bufferSize);
/** @brief 结束捕获并恢复标准输出/错误。 */
void ZrCli_ReplTerm_CaptureEnd(void);

#endif
