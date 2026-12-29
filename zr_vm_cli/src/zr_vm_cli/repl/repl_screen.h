#ifndef ZR_VM_CLI_REPL_SCREEN_H
#define ZR_VM_CLI_REPL_SCREEN_H

#include "zr_vm_common.h"

typedef enum EZrCliReplColor {
    ZR_CLI_REPL_COLOR_DEFAULT = 0,
    ZR_CLI_REPL_COLOR_TEXT = 1,
    ZR_CLI_REPL_COLOR_MUTED = 2,
    ZR_CLI_REPL_COLOR_ACCENT = 3,
    ZR_CLI_REPL_COLOR_KEYWORD = 4,
    ZR_CLI_REPL_COLOR_STRING = 5,
    ZR_CLI_REPL_COLOR_COMMENT = 6,
    ZR_CLI_REPL_COLOR_NUMBER = 7,
    ZR_CLI_REPL_COLOR_ERROR = 8,
    ZR_CLI_REPL_COLOR_OK = 9,
    ZR_CLI_REPL_COLOR_HEADER = 10,
    ZR_CLI_REPL_COLOR_SELECT = 11
} EZrCliReplColor;

typedef struct ZrCliReplScreen {
    TZrUInt32 rows;
    TZrUInt32 columns;
    TZrChar *glyphs;
    TZrUInt8 *widths;
    TZrUInt8 *colors;
} ZrCliReplScreen;

TZrBool ZrCli_ReplScreen_Resize(ZrCliReplScreen *screen, TZrUInt32 rows, TZrUInt32 columns);
void ZrCli_ReplScreen_Free(ZrCliReplScreen *screen);
void ZrCli_ReplScreen_Clear(ZrCliReplScreen *screen, EZrCliReplColor color);
void ZrCli_ReplScreen_Put(ZrCliReplScreen *screen,
                          TZrUInt32 row,
                          TZrUInt32 column,
                          const TZrChar *text,
                          EZrCliReplColor color);
void ZrCli_ReplScreen_Fill(ZrCliReplScreen *screen,
                           TZrUInt32 row,
                           TZrUInt32 column,
                           TZrUInt32 width,
                           EZrCliReplColor color);
void ZrCli_ReplScreen_HighlightZr(ZrCliReplScreen *screen,
                                  TZrUInt32 row,
                                  TZrUInt32 column,
                                  TZrUInt32 width,
                                  const TZrChar *text);
void ZrCli_ReplScreen_Blit(const ZrCliReplScreen *screen);
TZrUInt32 ZrCli_ReplScreen_TextWidth(const TZrChar *text);

#endif
