#include "repl/repl_vim.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static TZrBool vim_reserve(ZrCliReplVim *vim, TZrSize needed) {
    TZrChar *grown;
    TZrSize capacity = vim->capacity == 0u ? 128u : vim->capacity;
    if (needed <= vim->capacity) {
        return ZR_TRUE;
    }
    while (capacity < needed) {
        capacity *= 2u;
    }
    grown = (TZrChar *)realloc(vim->text, capacity);
    if (grown == ZR_NULL) {
        return ZR_FALSE;
    }
    vim->text = grown;
    vim->capacity = capacity;
    return ZR_TRUE;
}

static TZrSize vim_prev(const TZrChar *text, TZrSize cursor) {
    if (cursor == 0u) {
        return 0u;
    }
    cursor--;
    while (cursor > 0u && (((unsigned char)text[cursor] & 0xC0) == 0x80)) {
        cursor--;
    }
    return cursor;
}

static TZrSize vim_next(const TZrChar *text, TZrSize length, TZrSize cursor) {
    if (cursor >= length) {
        return length;
    }
    cursor++;
    while (cursor < length && (((unsigned char)text[cursor] & 0xC0) == 0x80)) {
        cursor++;
    }
    return cursor;
}

static TZrBool vim_is_word(TZrChar ch) {
    return (TZrBool)((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_');
}

static void vim_snapshot(ZrCliReplVim *vim) {
    free(vim->undo);
    vim->undo = (TZrChar *)malloc(vim->length + 1u);
    if (vim->undo != ZR_NULL) {
        memcpy(vim->undo, vim->text != ZR_NULL ? vim->text : "", vim->length);
        vim->undo[vim->length] = '\0';
        vim->undoLength = vim->length;
    }
}

static TZrBool vim_insert(ZrCliReplVim *vim, const TZrChar *text) {
    TZrSize insertLength = text != ZR_NULL ? strlen(text) : 0u;
    if (insertLength == 0u) {
        return ZR_TRUE;
    }
    if (!vim_reserve(vim, vim->length + insertLength + 1u)) {
        return ZR_FALSE;
    }
    memmove(vim->text + vim->cursor + insertLength, vim->text + vim->cursor, vim->length - vim->cursor + 1u);
    memcpy(vim->text + vim->cursor, text, insertLength);
    vim->length += insertLength;
    vim->cursor += insertLength;
    return ZR_TRUE;
}

static void vim_delete_range(ZrCliReplVim *vim, TZrSize start, TZrSize end) {
    if (end <= start || end > vim->length) {
        return;
    }
    if (end - start < sizeof(vim->yank)) {
        memcpy(vim->yank, vim->text + start, end - start);
        vim->yank[end - start] = '\0';
        vim->yankLength = end - start;
    }
    memmove(vim->text + start, vim->text + end, vim->length - end + 1u);
    vim->length -= (end - start);
    vim->cursor = start;
}

static TZrSize vim_line_start(const ZrCliReplVim *vim) {
    TZrSize cursor = vim->cursor;
    while (cursor > 0u && vim->text[cursor - 1u] != '\n') {
        cursor--;
    }
    return cursor;
}

static TZrSize vim_line_end(const ZrCliReplVim *vim) {
    TZrSize cursor = vim->cursor;
    while (cursor < vim->length && vim->text[cursor] != '\n') {
        cursor++;
    }
    return cursor;
}

static TZrSize vim_word_forward(const ZrCliReplVim *vim) {
    TZrSize cursor = vim->cursor;
    while (cursor < vim->length && vim_is_word(vim->text[cursor])) {
        cursor = vim_next(vim->text, vim->length, cursor);
    }
    while (cursor < vim->length && !vim_is_word(vim->text[cursor])) {
        cursor = vim_next(vim->text, vim->length, cursor);
    }
    return cursor;
}

static TZrSize vim_word_back(const ZrCliReplVim *vim) {
    TZrSize cursor = vim->cursor;
    if (cursor > 0u) {
        cursor = vim_prev(vim->text, cursor);
    }
    while (cursor > 0u && !vim_is_word(vim->text[cursor])) {
        cursor = vim_prev(vim->text, cursor);
    }
    while (cursor > 0u && vim_is_word(vim->text[vim_prev(vim->text, cursor)])) {
        cursor = vim_prev(vim->text, cursor);
    }
    return cursor;
}

static void vim_move_line(ZrCliReplVim *vim, TZrInt32 delta) {
    TZrSize column = vim->cursor - vim_line_start(vim);
    if (delta < 0) {
        TZrSize start = vim_line_start(vim);
        if (start == 0u) {
            return;
        }
        vim->cursor = start - 1u;
        start = vim_line_start(vim);
        vim->cursor = start + column;
        if (vim->cursor > vim_line_end(vim)) {
            vim->cursor = vim_line_end(vim);
        }
    } else {
        TZrSize end = vim_line_end(vim);
        if (end >= vim->length) {
            return;
        }
        vim->cursor = end + 1u + column;
        if (vim->cursor > vim_line_end(vim)) {
            vim->cursor = vim_line_end(vim);
        }
    }
}

void ZrCli_ReplVim_Init(ZrCliReplVim *vim) {
    if (vim == ZR_NULL) {
        return;
    }
    memset(vim, 0, sizeof(*vim));
    vim->mode = ZR_CLI_REPL_VIM_INSERT;
    (void)vim_reserve(vim, 1u);
    if (vim->text != ZR_NULL) {
        vim->text[0] = '\0';
    }
}

void ZrCli_ReplVim_Free(ZrCliReplVim *vim) {
    if (vim == ZR_NULL) {
        return;
    }
    free(vim->text);
    free(vim->undo);
    memset(vim, 0, sizeof(*vim));
}

void ZrCli_ReplVim_SetText(ZrCliReplVim *vim, const TZrChar *text) {
    TZrSize length = text != ZR_NULL ? strlen(text) : 0u;
    if (vim == ZR_NULL || !vim_reserve(vim, length + 1u)) {
        return;
    }
    if (length > 0u) {
        memcpy(vim->text, text, length);
    }
    vim->text[length] = '\0';
    vim->length = length;
    vim->cursor = length;
}

const TZrChar *ZrCli_ReplVim_ModeName(const ZrCliReplVim *vim) {
    if (vim == ZR_NULL) {
        return "INSERT";
    }
    switch (vim->mode) {
        case ZR_CLI_REPL_VIM_NORMAL:
            return "NORMAL";
        case ZR_CLI_REPL_VIM_VISUAL:
            return "VISUAL";
        case ZR_CLI_REPL_VIM_COMMAND:
            return "COMMAND";
        case ZR_CLI_REPL_VIM_INSERT:
        default:
            return "INSERT";
    }
}

void ZrCli_ReplVim_ApplyCompletion(ZrCliReplVim *vim, const TZrChar *item) {
    TZrSize start;
    if (vim == ZR_NULL || item == ZR_NULL) {
        return;
    }
    start = vim->cursor;
    while (start > 0u && vim_is_word(vim->text[start - 1u])) {
        start--;
    }
    vim_snapshot(vim);
    vim_delete_range(vim, start, vim->cursor);
    (void)vim_insert(vim, item);
}

static void vim_apply_motion_or_operator(ZrCliReplVim *vim, TZrChar motion) {
    TZrSize target = vim->cursor;
    if (motion == 'h') {
        target = vim_prev(vim->text, vim->cursor);
    } else if (motion == 'l') {
        target = vim_next(vim->text, vim->length, vim->cursor);
    } else if (motion == '0') {
        target = vim_line_start(vim);
    } else if (motion == '$') {
        target = vim_line_end(vim);
    } else if (motion == 'w') {
        target = vim_word_forward(vim);
    } else if (motion == 'b') {
        target = vim_word_back(vim);
    } else if (motion == 'e') {
        target = vim_word_forward(vim);
        if (target > 0u) {
            target = vim_prev(vim->text, target);
        }
    } else if (motion == 'j') {
        vim_move_line(vim, 1);
        return;
    } else if (motion == 'k') {
        vim_move_line(vim, -1);
        return;
    }
    if (vim->pending == 'd' || vim->pending == 'c' || vim->pending == 'y') {
        TZrSize start = vim->cursor < target ? vim->cursor : target;
        TZrSize end = vim->cursor < target ? target : vim->cursor;
        vim_snapshot(vim);
        if (vim->pending == 'y') {
            if (end - start < sizeof(vim->yank)) {
                memcpy(vim->yank, vim->text + start, end - start);
                vim->yank[end - start] = '\0';
                vim->yankLength = end - start;
            }
        } else {
            vim_delete_range(vim, start, end);
            if (vim->pending == 'c') {
                vim->mode = ZR_CLI_REPL_VIM_INSERT;
            }
        }
    } else {
        vim->cursor = target;
    }
    vim->pending = '\0';
}

TZrBool ZrCli_ReplVim_HandleKey(ZrCliReplVim *vim,
                                const SZrCliReplKey *key,
                                ZrCliReplHistory *history,
                                ZrCliReplCompleteList *completions) {
    if (vim == ZR_NULL || key == ZR_NULL) {
        return ZR_FALSE;
    }
    vim->submitRequested = ZR_FALSE;
    if (key->kind == ZR_CLI_REPL_KEY_INTERRUPT) {
        vim->mode = ZR_CLI_REPL_VIM_NORMAL;
        vim->pending = '\0';
        return ZR_TRUE;
    }
    if (vim->mode == ZR_CLI_REPL_VIM_COMMAND) {
        if (key->kind == ZR_CLI_REPL_KEY_ESCAPE) {
            vim->mode = ZR_CLI_REPL_VIM_NORMAL;
            vim->commandLength = 0u;
            vim->command[0] = '\0';
            return ZR_TRUE;
        }
        if (key->kind == ZR_CLI_REPL_KEY_ENTER) {
            if (strcmp(vim->command, "q") == 0 || strcmp(vim->command, "quit") == 0) {
                vim->quitRequested = ZR_TRUE;
            } else if (strcmp(vim->command, "w") == 0) {
                vim->submitRequested = ZR_TRUE;
            } else if (strcmp(vim->command, "wq") == 0) {
                vim->submitRequested = ZR_TRUE;
                vim->quitRequested = ZR_TRUE;
            } else if (vim->command[0] == '/') {
                snprintf(vim->search, sizeof(vim->search), "%s", vim->command + 1);
            }
            vim->mode = ZR_CLI_REPL_VIM_NORMAL;
            vim->commandLength = 0u;
            vim->command[0] = '\0';
            return ZR_TRUE;
        }
        if (key->kind == ZR_CLI_REPL_KEY_BACKSPACE && vim->commandLength > 0u) {
            vim->command[--vim->commandLength] = '\0';
            return ZR_TRUE;
        }
        if (key->kind == ZR_CLI_REPL_KEY_CHAR && vim->commandLength + 1u < sizeof(vim->command)) {
            vim->command[vim->commandLength++] = key->text[0];
            vim->command[vim->commandLength] = '\0';
        }
        return ZR_TRUE;
    }
    if (vim->mode == ZR_CLI_REPL_VIM_INSERT) {
        if (key->kind == ZR_CLI_REPL_KEY_ESCAPE) {
            vim->mode = ZR_CLI_REPL_VIM_NORMAL;
            if (vim->cursor > 0u) {
                vim->cursor = vim_prev(vim->text, vim->cursor);
            }
            return ZR_TRUE;
        }
        if (key->kind == ZR_CLI_REPL_KEY_ENTER) {
            vim_snapshot(vim);
            (void)vim_insert(vim, "\n");
            return ZR_TRUE;
        }
        if (key->kind == ZR_CLI_REPL_KEY_CHAR) {
            vim_snapshot(vim);
            return vim_insert(vim, key->text);
        }
        if (key->kind == ZR_CLI_REPL_KEY_BACKSPACE) {
            TZrSize start = vim_prev(vim->text, vim->cursor);
            vim_snapshot(vim);
            vim_delete_range(vim, start, vim->cursor);
            return ZR_TRUE;
        }
        if (key->kind == ZR_CLI_REPL_KEY_LEFT) {
            vim->cursor = vim_prev(vim->text, vim->cursor);
        } else if (key->kind == ZR_CLI_REPL_KEY_RIGHT) {
            vim->cursor = vim_next(vim->text, vim->length, vim->cursor);
        } else if (key->kind == ZR_CLI_REPL_KEY_TAB && completions != ZR_NULL && completions->count > 0u) {
            ZrCli_ReplVim_ApplyCompletion(vim, completions->items[0]);
        } else if (key->kind == ZR_CLI_REPL_KEY_UP) {
            const TZrChar *item = ZrCli_ReplHistory_Previous(history);
            if (item != ZR_NULL) {
                ZrCli_ReplVim_SetText(vim, item);
            }
        } else if (key->kind == ZR_CLI_REPL_KEY_DOWN) {
            const TZrChar *item = ZrCli_ReplHistory_Next(history);
            if (item != ZR_NULL) {
                ZrCli_ReplVim_SetText(vim, item);
            }
        } else if (key->kind == ZR_CLI_REPL_KEY_CTRL && key->ctrl == 's') {
            vim->submitRequested = ZR_TRUE;
        }
        return ZR_TRUE;
    }

    if (vim->mode == ZR_CLI_REPL_VIM_VISUAL) {
        if (key->kind == ZR_CLI_REPL_KEY_ESCAPE) {
            vim->mode = ZR_CLI_REPL_VIM_NORMAL;
            return ZR_TRUE;
        }
        if (key->kind == ZR_CLI_REPL_KEY_LEFT) {
            vim_apply_motion_or_operator(vim, 'h');
            return ZR_TRUE;
        }
        if (key->kind == ZR_CLI_REPL_KEY_RIGHT) {
            vim_apply_motion_or_operator(vim, 'l');
            return ZR_TRUE;
        }
        if (key->kind == ZR_CLI_REPL_KEY_UP) {
            vim_apply_motion_or_operator(vim, 'k');
            return ZR_TRUE;
        }
        if (key->kind == ZR_CLI_REPL_KEY_DOWN) {
            vim_apply_motion_or_operator(vim, 'j');
            return ZR_TRUE;
        }
        if (key->kind == ZR_CLI_REPL_KEY_CHAR) {
            TZrChar motion = key->text[0];
            if (motion == 'h' || motion == 'j' || motion == 'k' || motion == 'l' || motion == 'w' || motion == 'b' ||
                motion == 'e' || motion == '0' || motion == '$') {
                vim_apply_motion_or_operator(vim, motion);
                return ZR_TRUE;
            }
            if (motion == 'd' || motion == 'x' || motion == 'y' || motion == 'c') {
                TZrSize start = vim->cursor < vim->visualAnchor ? vim->cursor : vim->visualAnchor;
                TZrSize end = vim->cursor < vim->visualAnchor ? vim->visualAnchor : vim->cursor;
                end = vim_next(vim->text, vim->length, end);
                vim_snapshot(vim);
                if (motion == 'y') {
                    if (end - start < sizeof(vim->yank)) {
                        memcpy(vim->yank, vim->text + start, end - start);
                        vim->yank[end - start] = '\0';
                        vim->yankLength = end - start;
                    }
                } else {
                    vim_delete_range(vim, start, end);
                    if (motion == 'c') {
                        vim->mode = ZR_CLI_REPL_VIM_INSERT;
                        return ZR_TRUE;
                    }
                }
                vim->mode = ZR_CLI_REPL_VIM_NORMAL;
                return ZR_TRUE;
            }
        }
        return ZR_TRUE;
    }

    if (key->kind == ZR_CLI_REPL_KEY_ESCAPE) {
        vim->mode = ZR_CLI_REPL_VIM_NORMAL;
        vim->pending = '\0';
        return ZR_TRUE;
    }
    if (key->kind != ZR_CLI_REPL_KEY_CHAR && key->kind != ZR_CLI_REPL_KEY_ENTER) {
        if (key->kind == ZR_CLI_REPL_KEY_LEFT) {
            vim_apply_motion_or_operator(vim, 'h');
        } else if (key->kind == ZR_CLI_REPL_KEY_RIGHT) {
            vim_apply_motion_or_operator(vim, 'l');
        } else if (key->kind == ZR_CLI_REPL_KEY_UP) {
            vim_apply_motion_or_operator(vim, 'k');
        } else if (key->kind == ZR_CLI_REPL_KEY_DOWN) {
            vim_apply_motion_or_operator(vim, 'j');
        }
        return ZR_TRUE;
    }
    if (key->kind == ZR_CLI_REPL_KEY_ENTER) {
        vim->submitRequested = ZR_TRUE;
        return ZR_TRUE;
    }
    if (vim->pending != '\0') {
        if (key->text[0] == vim->pending && (vim->pending == 'd' || vim->pending == 'y')) {
            TZrSize start = vim_line_start(vim);
            TZrSize end = vim_line_end(vim);
            if (end < vim->length) {
                end++;
            }
            vim_snapshot(vim);
            if (vim->pending == 'y') {
                if (end - start < sizeof(vim->yank)) {
                    memcpy(vim->yank, vim->text + start, end - start);
                    vim->yank[end - start] = '\0';
                    vim->yankLength = end - start;
                }
            } else {
                vim_delete_range(vim, start, end);
            }
            vim->pending = '\0';
            return ZR_TRUE;
        }
        vim_apply_motion_or_operator(vim, key->text[0]);
        return ZR_TRUE;
    }
    switch (key->text[0]) {
        case 'h':
        case 'j':
        case 'k':
        case 'l':
        case 'w':
        case 'b':
        case 'e':
        case '0':
        case '$':
            vim_apply_motion_or_operator(vim, key->text[0]);
            break;
        case 'i':
            vim->mode = ZR_CLI_REPL_VIM_INSERT;
            break;
        case 'a':
            vim->cursor = vim_next(vim->text, vim->length, vim->cursor);
            vim->mode = ZR_CLI_REPL_VIM_INSERT;
            break;
        case 'I':
            vim->cursor = vim_line_start(vim);
            vim->mode = ZR_CLI_REPL_VIM_INSERT;
            break;
        case 'A':
            vim->cursor = vim_line_end(vim);
            vim->mode = ZR_CLI_REPL_VIM_INSERT;
            break;
        case 'o':
            vim->cursor = vim_line_end(vim);
            vim_snapshot(vim);
            (void)vim_insert(vim, "\n");
            vim->mode = ZR_CLI_REPL_VIM_INSERT;
            break;
        case 'x':
            vim_snapshot(vim);
            vim_delete_range(vim, vim->cursor, vim_next(vim->text, vim->length, vim->cursor));
            break;
        case 'd':
        case 'c':
        case 'y':
            vim->pending = key->text[0];
            break;
        case 'p':
            if (vim->yankLength > 0u) {
                vim_snapshot(vim);
                vim->cursor = vim_next(vim->text, vim->length, vim->cursor);
                (void)vim_insert(vim, vim->yank);
            }
            break;
        case 'u':
            if (vim->undo != ZR_NULL) {
                ZrCli_ReplVim_SetText(vim, vim->undo);
            }
            break;
        case 'v':
            vim->mode = ZR_CLI_REPL_VIM_VISUAL;
            vim->visualAnchor = vim->cursor;
            break;
        case ':':
            vim->mode = ZR_CLI_REPL_VIM_COMMAND;
            vim->command[0] = '\0';
            vim->commandLength = 0u;
            break;
        case '/':
            vim->mode = ZR_CLI_REPL_VIM_COMMAND;
            vim->command[0] = '/';
            vim->command[1] = '\0';
            vim->commandLength = 1u;
            break;
        case 'n':
            if (vim->search[0] != '\0') {
                const TZrChar *found = strstr(vim->text + vim->cursor + 1u, vim->search);
                if (found != ZR_NULL) {
                    vim->cursor = (TZrSize)(found - vim->text);
                }
            }
            break;
        case 'Z':
            vim->leaveTuiRequested = ZR_TRUE;
            break;
        default:
            break;
    }
    return ZR_TRUE;
}
