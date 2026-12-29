#include "repl/repl_line.h"

#include <stdlib.h>
#include <string.h>

#include "repl/repl_term.h"

static TZrChar *g_zr_cli_repl_line_buffer = ZR_NULL;
static TZrSize g_zr_cli_repl_line_capacity = 0u;

static TZrBool repl_line_reserve(TZrSize needed) {
    TZrChar *grown;
    TZrSize capacity = g_zr_cli_repl_line_capacity == 0u ? 128u : g_zr_cli_repl_line_capacity;

    if (needed <= g_zr_cli_repl_line_capacity) {
        return ZR_TRUE;
    }
    while (capacity < needed) {
        capacity *= 2u;
    }
    grown = (TZrChar *)realloc(g_zr_cli_repl_line_buffer, capacity);
    if (grown == ZR_NULL) {
        return ZR_FALSE;
    }
    g_zr_cli_repl_line_buffer = grown;
    g_zr_cli_repl_line_capacity = capacity;
    return ZR_TRUE;
}

static TZrSize repl_line_prev_char(const TZrChar *text, TZrSize cursor) {
    if (cursor == 0u) {
        return 0u;
    }
    cursor--;
    while (cursor > 0u && (((unsigned char)text[cursor] & 0xC0) == 0x80)) {
        cursor--;
    }
    return cursor;
}

static TZrSize repl_line_next_char(const TZrChar *text, TZrSize length, TZrSize cursor) {
    if (cursor >= length) {
        return length;
    }
    cursor++;
    while (cursor < length && (((unsigned char)text[cursor] & 0xC0) == 0x80)) {
        cursor++;
    }
    return cursor;
}

static void repl_line_redraw(const TZrChar *prompt, const TZrChar *text, TZrSize cursor) {
    ZrCli_ReplTerm_Write("\r");
    ZrCli_ReplTerm_Write(prompt != ZR_NULL ? prompt : "");
    ZrCli_ReplTerm_Write(text != ZR_NULL ? text : "");
    ZrCli_ReplTerm_Write("\x1b[K");
    if (text != ZR_NULL && cursor < strlen(text)) {
        ZrCli_ReplTerm_Writef("\x1b[%lluD", (unsigned long long)(strlen(text) - cursor));
    }
}

static TZrBool repl_line_set_text(TZrSize *length, TZrSize *cursor, const TZrChar *text) {
    TZrSize textLength = text != ZR_NULL ? strlen(text) : 0u;
    if (!repl_line_reserve(textLength + 1u)) {
        return ZR_FALSE;
    }
    if (textLength > 0u) {
        memcpy(g_zr_cli_repl_line_buffer, text, textLength);
    }
    g_zr_cli_repl_line_buffer[textLength] = '\0';
    *length = textLength;
    *cursor = textLength;
    return ZR_TRUE;
}

static TZrBool repl_line_insert(TZrSize *length, TZrSize *cursor, const TZrChar *text) {
    TZrSize insertLength = text != ZR_NULL ? strlen(text) : 0u;
    if (insertLength == 0u) {
        return ZR_TRUE;
    }
    if (!repl_line_reserve(*length + insertLength + 1u)) {
        return ZR_FALSE;
    }
    memmove(g_zr_cli_repl_line_buffer + *cursor + insertLength,
            g_zr_cli_repl_line_buffer + *cursor,
            *length - *cursor + 1u);
    memcpy(g_zr_cli_repl_line_buffer + *cursor, text, insertLength);
    *length += insertLength;
    *cursor += insertLength;
    return ZR_TRUE;
}

static void repl_line_delete_range(TZrSize *length, TZrSize start, TZrSize end) {
    if (end <= start || end > *length) {
        return;
    }
    memmove(g_zr_cli_repl_line_buffer + start,
            g_zr_cli_repl_line_buffer + end,
            *length - end + 1u);
    *length -= (end - start);
}

int ZrCli_ReplLine_Read(const TZrChar *prompt,
                        TZrChar **outLine,
                        ZrCliReplHistory *history,
                        FZrCliReplCompleteHook completeHook,
                        void *completeUserData) {
    TZrSize length = 0u;
    TZrSize cursor = 0u;
    TZrChar *draft = ZR_NULL;

    if (outLine == ZR_NULL) {
        return ZR_CLI_REPL_LINE_ERROR;
    }
    *outLine = ZR_NULL;
    if (!repl_line_reserve(1u)) {
        return ZR_CLI_REPL_LINE_ERROR;
    }
    g_zr_cli_repl_line_buffer[0] = '\0';
    ZrCli_ReplHistory_ResetCursor(history);
    repl_line_redraw(prompt, g_zr_cli_repl_line_buffer, cursor);

    for (;;) {
        SZrCliReplKey key;
        if (!ZrCli_ReplTerm_ReadKey(&key)) {
            free(draft);
            return ZR_CLI_REPL_LINE_ERROR;
        }
        if (key.kind == ZR_CLI_REPL_KEY_NONE || key.kind == ZR_CLI_REPL_KEY_RESIZE) {
            repl_line_redraw(prompt, g_zr_cli_repl_line_buffer, cursor);
            continue;
        }
        if (key.kind == ZR_CLI_REPL_KEY_INTERRUPT) {
            ZrCli_ReplTerm_Write("^C\n");
            free(draft);
            return ZR_CLI_REPL_LINE_INTERRUPT;
        }
        if (key.kind == ZR_CLI_REPL_KEY_EOF) {
            if (length == 0u) {
                ZrCli_ReplTerm_Write("\n");
                free(draft);
                return ZR_CLI_REPL_LINE_EOF;
            }
            continue;
        }
        if (key.kind == ZR_CLI_REPL_KEY_F1) {
            free(draft);
            return ZR_CLI_REPL_LINE_HELP;
        }
        if (key.kind == ZR_CLI_REPL_KEY_F2) {
            free(draft);
            return ZR_CLI_REPL_LINE_BINDINGS;
        }
        if (key.kind == ZR_CLI_REPL_KEY_ESCAPE) {
            free(draft);
            return ZR_CLI_REPL_LINE_ESCAPE;
        }
        if (key.kind == ZR_CLI_REPL_KEY_PAGE_UP) {
            free(draft);
            return ZR_CLI_REPL_LINE_PAGE_UP;
        }
        if (key.kind == ZR_CLI_REPL_KEY_PAGE_DOWN) {
            free(draft);
            return ZR_CLI_REPL_LINE_PAGE_DOWN;
        }
        if (key.kind == ZR_CLI_REPL_KEY_ENTER) {
            ZrCli_ReplTerm_Write("\n");
            *outLine = g_zr_cli_repl_line_buffer;
            free(draft);
            return ZR_CLI_REPL_LINE_OK;
        }
        if (key.kind == ZR_CLI_REPL_KEY_CHAR) {
            if (!repl_line_insert(&length, &cursor, key.text)) {
                free(draft);
                return ZR_CLI_REPL_LINE_ERROR;
            }
        } else if (key.kind == ZR_CLI_REPL_KEY_BACKSPACE) {
            TZrSize start = repl_line_prev_char(g_zr_cli_repl_line_buffer, cursor);
            repl_line_delete_range(&length, start, cursor);
            cursor = start;
        } else if (key.kind == ZR_CLI_REPL_KEY_DELETE) {
            TZrSize end = repl_line_next_char(g_zr_cli_repl_line_buffer, length, cursor);
            repl_line_delete_range(&length, cursor, end);
        } else if (key.kind == ZR_CLI_REPL_KEY_LEFT) {
            cursor = repl_line_prev_char(g_zr_cli_repl_line_buffer, cursor);
        } else if (key.kind == ZR_CLI_REPL_KEY_RIGHT) {
            cursor = repl_line_next_char(g_zr_cli_repl_line_buffer, length, cursor);
        } else if (key.kind == ZR_CLI_REPL_KEY_HOME) {
            cursor = 0u;
        } else if (key.kind == ZR_CLI_REPL_KEY_END) {
            cursor = length;
        } else if (key.kind == ZR_CLI_REPL_KEY_CLEAR) {
            ZrCli_ReplTerm_Write("\x1b[2J\x1b[H");
        } else if (key.kind == ZR_CLI_REPL_KEY_UP) {
            const TZrChar *item;
            if (history != ZR_NULL && history->cursor == history->count) {
                free(draft);
                draft = (TZrChar *)malloc(length + 1u);
                if (draft != ZR_NULL) {
                    memcpy(draft, g_zr_cli_repl_line_buffer, length + 1u);
                }
            }
            item = ZrCli_ReplHistory_Previous(history);
            if (item != ZR_NULL && !repl_line_set_text(&length, &cursor, item)) {
                free(draft);
                return ZR_CLI_REPL_LINE_ERROR;
            }
        } else if (key.kind == ZR_CLI_REPL_KEY_DOWN) {
            const TZrChar *item = ZrCli_ReplHistory_Next(history);
            if (item != ZR_NULL) {
                const TZrChar *text = item[0] == '\0' && draft != ZR_NULL ? draft : item;
                if (!repl_line_set_text(&length, &cursor, text)) {
                    free(draft);
                    return ZR_CLI_REPL_LINE_ERROR;
                }
            }
        } else if (key.kind == ZR_CLI_REPL_KEY_TAB && completeHook != ZR_NULL) {
            ZrCliReplCompleteList list;
            TZrSize start = cursor;
            TZrSize prefixLength;
            TZrSize common;
            ZrCli_ReplComplete_Init(&list);
            completeHook(completeUserData, g_zr_cli_repl_line_buffer, cursor, &list);
            while (start > 0u) {
                TZrChar ch = g_zr_cli_repl_line_buffer[start - 1u];
                if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
                      ch == '_' || ch == ':')) {
                    break;
                }
                start--;
            }
            prefixLength = cursor - start;
            common = ZrCli_ReplComplete_CommonPrefix(&list, g_zr_cli_repl_line_buffer + start);
            if (list.count == 1u) {
                repl_line_delete_range(&length, start, cursor);
                cursor = start;
                if (!repl_line_insert(&length, &cursor, list.items[0])) {
                    ZrCli_ReplComplete_Free(&list);
                    free(draft);
                    return ZR_CLI_REPL_LINE_ERROR;
                }
            } else if (common > prefixLength) {
                TZrChar saved = list.items[0][common];
                list.items[0][common] = '\0';
                repl_line_delete_range(&length, start, cursor);
                cursor = start;
                if (!repl_line_insert(&length, &cursor, list.items[0])) {
                    list.items[0][common] = saved;
                    ZrCli_ReplComplete_Free(&list);
                    free(draft);
                    return ZR_CLI_REPL_LINE_ERROR;
                }
                list.items[0][common] = saved;
            } else if (list.count > 1u) {
                TZrSize index;
                ZrCli_ReplTerm_Write("\n");
                for (index = 0u; index < list.count; index++) {
                    ZrCli_ReplTerm_Write(list.items[index]);
                    ZrCli_ReplTerm_Write(index + 1u == list.count ? "\n" : "  ");
                }
            }
            ZrCli_ReplComplete_Free(&list);
        }
        repl_line_redraw(prompt, g_zr_cli_repl_line_buffer, cursor);
    }
}
