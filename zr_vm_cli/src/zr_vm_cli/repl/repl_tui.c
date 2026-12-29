#include "repl/repl_tui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "repl/repl_screen.h"
#include "repl/repl_term.h"
#include "repl/repl_vim.h"
#include "zr_vm_core/log.h"

#define ZR_CLI_REPL_TUI_MIN_ROWS 16u
#define ZR_CLI_REPL_TUI_MIN_COLUMNS 60u

typedef struct ZrCliReplTuiState {
    TZrChar *output;
    TZrSize outputLength;
    TZrSize outputCapacity;
    TZrUInt32 rows;
    TZrUInt32 columns;
    TZrUInt32 scroll;
    TZrBool showBindings;
    TZrBool showHelp;
    TZrBool showFiles;
    TZrBool showHover;
    TZrChar *lastQuery;
    TZrSize lastCursor;
    TZrBool dirty;
    ZrCliReplScreen screen;
    ZrCliReplVim vim;
} ZrCliReplTuiState;

static TZrBool tui_reserve(ZrCliReplTuiState *state, TZrSize needed) {
    TZrChar *grown;
    TZrSize capacity = state->outputCapacity == 0u ? 1024u : state->outputCapacity;
    if (needed <= state->outputCapacity) {
        return ZR_TRUE;
    }
    while (capacity < needed) {
        capacity *= 2u;
    }
    grown = (TZrChar *)realloc(state->output, capacity);
    if (grown == ZR_NULL) {
        return ZR_FALSE;
    }
    state->output = grown;
    state->outputCapacity = capacity;
    return ZR_TRUE;
}

static TZrBool tui_append(ZrCliReplTuiState *state, const TZrChar *text, TZrSize length) {
    if (text == ZR_NULL || length == 0u) {
        return ZR_TRUE;
    }
    if (!tui_reserve(state, state->outputLength + length + 1u)) {
        return ZR_FALSE;
    }
    memcpy(state->output + state->outputLength, text, length);
    state->outputLength += length;
    state->output[state->outputLength] = '\0';
    return ZR_TRUE;
}

static TZrBool tui_drain_capture(ZrCliReplTuiState *state) {
    TZrChar chunk[512];
    TZrBool drained = ZR_FALSE;
    for (;;) {
        TZrSize nread = ZrCli_ReplTerm_CaptureRead(chunk, sizeof(chunk));
        if (nread == 0u) {
            break;
        }
        (void)tui_append(state, chunk, nread);
        drained = ZR_TRUE;
    }
    return drained;
}

static TZrSize tui_count_lines(const TZrChar *text, TZrSize length) {
    TZrSize lines = 1u;
    TZrSize index;
    if (text == ZR_NULL || length == 0u) {
        return 0u;
    }
    for (index = 0u; index < length; index++) {
        if (text[index] == '\n') {
            lines++;
        }
    }
    if (text[length - 1u] == '\n' && lines > 0u) {
        lines--;
    }
    return lines;
}

static void tui_compose(ZrCliReplTuiState *state, ZrCliReplTuiHost *host) {
    TZrUInt32 rows = state->rows;
    TZrUInt32 columns = state->columns;
    TZrUInt32 fileWidth = state->showFiles && columns >= 90u ? 22u : 0u;
    TZrUInt32 sideWidth = (state->showBindings || state->showHover) && columns >= 80u ? 28u : 0u;
    TZrUInt32 editorRows = 5u;
    TZrUInt32 outputRows;
    TZrUInt32 paneLeft = fileWidth > 0u ? fileWidth + 1u : 0u;
    TZrUInt32 paneWidth;
    TZrSize fileFirst = 0u;
    TZrSize totalLines;
    TZrSize firstLine;
    TZrSize cursor = 0u;
    TZrSize lineIndex = 0u;
    TZrUInt32 row;
    TZrChar header[192];
    TZrChar status[192];
    TZrChar typeBuffer[128];
    const TZrChar *prompt = host->prompt != ZR_NULL ? host->prompt(host->userData) : "zr> ";

    if (rows < 8u || columns < 20u) {
        return;
    }
    if (rows < 18u) {
        editorRows = 3u;
    }
    outputRows = rows - editorRows - 3u;
    paneWidth = columns - paneLeft - (sideWidth > 0u ? sideWidth + 1u : 0u);
    totalLines = tui_count_lines(state->output, state->outputLength);
    firstLine = totalLines > outputRows + state->scroll ? totalLines - outputRows - state->scroll : 0u;
    if (fileWidth > 0u && host->workspace != ZR_NULL && outputRows > 2u &&
        host->workspace->selected + 1u >= outputRows) {
        fileFirst = host->workspace->selected + 2u - outputRows;
    }

    ZrCli_ReplScreen_Clear(&state->screen, ZR_CLI_REPL_COLOR_TEXT);
    snprintf(header,
             sizeof(header),
             " ZR TUI  %ux%u  %s  gen %llu  lsp %s  F1 help F2 bind F3 files F4 hover",
             columns,
             rows,
             ZrCli_ReplVim_ModeName(&state->vim),
             (unsigned long long)(host->session != ZR_NULL ? host->session->environmentGeneration : 0u),
             host->lsp != ZR_NULL && host->lsp->available ? "on" : "off");
    ZrCli_ReplScreen_Fill(&state->screen, 0u, 0u, columns, ZR_CLI_REPL_COLOR_HEADER);
    ZrCli_ReplScreen_Put(&state->screen, 0u, 0u, header, ZR_CLI_REPL_COLOR_HEADER);

    if (state->output != ZR_NULL) {
        while (cursor < state->outputLength && lineIndex < firstLine) {
            if (state->output[cursor++] == '\n') {
                lineIndex++;
            }
        }
    }

    for (row = 0u; row < outputRows; row++) {
        TZrChar line[512];
        TZrSize lineLength = 0u;
        TZrUInt32 screenRow = row + 1u;
        if (fileWidth > 0u) {
            TZrChar fileLine[64];
            if (row == 0u) {
                ZrCli_ReplScreen_Put(&state->screen, screenRow, 0u, " files", ZR_CLI_REPL_COLOR_ACCENT);
            } else if (host->workspace != ZR_NULL && fileFirst + row - 1u < host->workspace->fileCount) {
                TZrSize fileIndex = fileFirst + row - 1u;
                const TZrChar *path = host->workspace->files[fileIndex];
                const TZrChar *name = strrchr(path, '/');
                const TZrChar *alt = strrchr(path, '\\');
                if (alt != ZR_NULL && (name == ZR_NULL || alt > name)) {
                    name = alt;
                }
                snprintf(fileLine, sizeof(fileLine), " %s", name != ZR_NULL ? name + 1 : path);
                ZrCli_ReplScreen_Put(&state->screen,
                                     screenRow,
                                     0u,
                                     fileLine,
                                     fileIndex == host->workspace->selected ? ZR_CLI_REPL_COLOR_SELECT
                                                                           : ZR_CLI_REPL_COLOR_MUTED);
            }
            ZrCli_ReplScreen_Put(&state->screen, screenRow, fileWidth, "|", ZR_CLI_REPL_COLOR_MUTED);
        }
        if (state->showHelp && row < 8u) {
            static const TZrChar *helpLines[] = {
                    "Vim: i/a/o insert, hjkl wbe 0$, dd/dw, yy/p, v, u, / n, :w/:q",
                    "Ctrl-S or Normal Enter submits the cell. Esc leaves insert.",
                    "Tab LSP/keyword completion. K queries hover in Normal.",
                    ":workspace :project :files :open :search :symbols",
                    "F3 files, [ ] select, Ctrl-O open, F4 hover, PgUp/PgDn scroll.",
                    "Z leaves TUI. Pipe stdin keeps the empty-line protocol.",
                    "",
                    ""};
            ZrCli_ReplScreen_Put(&state->screen, screenRow, paneLeft, helpLines[row], ZR_CLI_REPL_COLOR_OK);
        } else {
            while (state->output != ZR_NULL && cursor < state->outputLength && state->output[cursor] != '\n' &&
                   lineLength + 1u < sizeof(line)) {
                line[lineLength++] = state->output[cursor++];
            }
            if (state->output != ZR_NULL && cursor < state->outputLength && state->output[cursor] == '\n') {
                cursor++;
            }
            line[lineLength] = '\0';
            ZrCli_ReplScreen_HighlightZr(&state->screen, screenRow, paneLeft, paneWidth, line);
        }
        if (sideWidth > 0u) {
            TZrUInt32 sideCol = columns - sideWidth;
            ZrCli_ReplScreen_Put(&state->screen, screenRow, sideCol - 1u, "|", ZR_CLI_REPL_COLOR_MUTED);
            if (state->showHover && host->lsp != ZR_NULL) {
                if (row == 0u) {
                    ZrCli_ReplScreen_Put(&state->screen, screenRow, sideCol, " hover", ZR_CLI_REPL_COLOR_ACCENT);
                } else if (row == 1u) {
                    ZrCli_ReplScreen_Put(&state->screen, screenRow, sideCol, host->lsp->hover, ZR_CLI_REPL_COLOR_TEXT);
                } else if (row == 2u) {
                    ZrCli_ReplScreen_Put(&state->screen, screenRow, sideCol, host->lsp->signature, ZR_CLI_REPL_COLOR_OK);
                } else if (row == 3u) {
                    ZrCli_ReplScreen_Put(&state->screen, screenRow, sideCol, host->lsp->diagnostic, ZR_CLI_REPL_COLOR_ERROR);
                }
            } else if (row == 0u) {
                ZrCli_ReplScreen_Put(&state->screen, screenRow, sideCol, " bindings", ZR_CLI_REPL_COLOR_ACCENT);
            } else if (host->session != ZR_NULL && row - 1u < ZrCli_ReplSession_BindingCount(host->session)) {
                TZrChar bindLine[64];
                const TZrChar *name = ZrCli_ReplSession_BindingName(host->session, row - 1u);
                (void)ZrCli_ReplSession_BindingTypeName(host->session, row - 1u, typeBuffer, sizeof(typeBuffer));
                snprintf(bindLine, sizeof(bindLine), " %s: %s", name != ZR_NULL ? name : "?", typeBuffer);
                ZrCli_ReplScreen_Put(&state->screen, screenRow, sideCol, bindLine, ZR_CLI_REPL_COLOR_TEXT);
            }
        }
    }

    {
        TZrUInt32 editorTop = rows - editorRows - 1u;
        TZrSize lineStart = 0u;
        TZrUInt32 editorRow = 0u;
        ZrCli_ReplScreen_Fill(&state->screen, editorTop - 1u, 0u, columns, ZR_CLI_REPL_COLOR_HEADER);
        ZrCli_ReplScreen_Put(&state->screen, editorTop - 1u, 0u, prompt, ZR_CLI_REPL_COLOR_HEADER);
        while (editorRow < editorRows) {
            TZrChar line[512];
            TZrSize lineLength = 0u;
            TZrSize index = lineStart;
            while (state->vim.text != ZR_NULL && index < state->vim.length && state->vim.text[index] != '\n' &&
                   lineLength + 1u < sizeof(line)) {
                line[lineLength++] = state->vim.text[index++];
            }
            line[lineLength] = '\0';
            ZrCli_ReplScreen_HighlightZr(&state->screen, editorTop + editorRow, 0u, columns, line);
            if (state->vim.cursor >= lineStart &&
                (state->vim.cursor <= index || (index < state->vim.length && state->vim.text[index] == '\n' &&
                                                state->vim.cursor == index))) {
                TZrUInt32 caret = ZrCli_ReplScreen_TextWidth(line);
                if (state->vim.cursor < index) {
                    TZrChar prefix[512];
                    TZrSize prefixLength = state->vim.cursor - lineStart;
                    if (prefixLength >= sizeof(prefix)) {
                        prefixLength = sizeof(prefix) - 1u;
                    }
                    memcpy(prefix, state->vim.text + lineStart, prefixLength);
                    prefix[prefixLength] = '\0';
                    caret = ZrCli_ReplScreen_TextWidth(prefix);
                }
                if (caret < columns) {
                    ZrCli_ReplScreen_Put(&state->screen, editorTop + editorRow, caret, "▏", ZR_CLI_REPL_COLOR_ACCENT);
                }
            }
            if (index >= state->vim.length) {
                break;
            }
            lineStart = index + 1u;
            editorRow++;
        }
    }

    snprintf(status,
             sizeof(status),
             " %s  %s  diag %llu  %s",
             ZrCli_ReplVim_ModeName(&state->vim),
             host->workspace != ZR_NULL && host->workspace->root[0] != '\0' ? host->workspace->root : "no-workspace",
             (unsigned long long)(host->lsp != ZR_NULL ? host->lsp->diagnosticCount : 0u),
             state->vim.mode == ZR_CLI_REPL_VIM_COMMAND ? state->vim.command : "Ctrl-S submit");
    ZrCli_ReplScreen_Fill(&state->screen, rows - 1u, 0u, columns, ZR_CLI_REPL_COLOR_HEADER);
    ZrCli_ReplScreen_Put(&state->screen, rows - 1u, 0u, status, ZR_CLI_REPL_COLOR_HEADER);
    ZrCli_ReplScreen_Blit(&state->screen);
}

int ZrCli_ReplTui_Run(ZrCliReplTuiHost *host) {
    ZrCliReplTuiState state;
    TZrUInt32 rows = 0u;
    TZrUInt32 columns = 0u;
    int result = 0;
    TZrBool leaveToLineMode = ZR_FALSE;

    if (host == ZR_NULL || host->session == ZR_NULL || host->handleLine == ZR_NULL) {
        return 1;
    }
    if (!ZrCli_ReplTerm_GetSize(&rows, &columns) || rows < ZR_CLI_REPL_TUI_MIN_ROWS ||
        columns < ZR_CLI_REPL_TUI_MIN_COLUMNS) {
        return 1;
    }
    if (!ZrCli_ReplTerm_EnableRaw()) {
        return 1;
    }

    memset(&state, 0, sizeof(state));
    state.rows = rows;
    state.columns = columns;
    state.showBindings = ZR_TRUE;
    state.showFiles = ZR_TRUE;
    state.dirty = ZR_TRUE;
    ZrCli_ReplVim_Init(&state.vim);
    if (!ZrCli_ReplScreen_Resize(&state.screen, rows, columns)) {
        ZrCli_ReplVim_Free(&state.vim);
        ZrCli_ReplTerm_DisableRaw();
        return 1;
    }
    (void)tui_append(&state,
                     "ZR VM REPL TUI\nVim insert mode is on. Ctrl-S submits. Esc enters Normal.\n",
                     strlen("ZR VM REPL TUI\nVim insert mode is on. Ctrl-S submits. Esc enters Normal.\n"));
    if (host->workspace != ZR_NULL && host->workspace->root[0] == '\0') {
        (void)ZrCli_ReplWorkspace_Open(host->workspace, ZR_NULL);
        if (host->lsp != ZR_NULL && host->workspace->root[0] != '\0') {
            (void)ZrCli_ReplLsp_OpenWorkspace(host->lsp, host->session, host->workspace->root);
        }
    }

    if (!ZrCli_ReplTerm_CaptureBegin()) {
        ZrCli_ReplScreen_Free(&state.screen);
        ZrCli_ReplVim_Free(&state.vim);
        ZrCli_ReplTerm_DisableRaw();
        return 1;
    }

    ZrCli_ReplTerm_Write("\x1b[?1049h\x1b[2J\x1b[H");
    for (;;) {
        SZrCliReplKey key;
        ZrCliReplCompleteList completions;
        TZrBool quit = ZR_FALSE;
        TZrBool gotKey;

        if (tui_drain_capture(&state)) {
            state.dirty = ZR_TRUE;
        }
        if (ZrCli_ReplTerm_PollResize(&rows, &columns)) {
            state.rows = rows;
            state.columns = columns;
            (void)ZrCli_ReplScreen_Resize(&state.screen, rows, columns);
            state.dirty = ZR_TRUE;
        }
        if (host->lsp != ZR_NULL) {
            const TZrChar *text = state.vim.text != ZR_NULL ? state.vim.text : "";
            if (state.lastQuery == ZR_NULL || strcmp(state.lastQuery, text) != 0 || state.lastCursor != state.vim.cursor) {
                TZrSize length = strlen(text);
                TZrChar *copy = (TZrChar *)realloc(state.lastQuery, length + 1u);
                (void)ZrCli_ReplLsp_Query(host->lsp, host->session, text, state.vim.cursor);
                if (copy != ZR_NULL) {
                    memcpy(copy, text, length + 1u);
                    state.lastQuery = copy;
                    state.lastCursor = state.vim.cursor;
                }
                state.dirty = ZR_TRUE;
            }
        }
        if (state.dirty) {
            tui_compose(&state, host);
            state.dirty = ZR_FALSE;
        }
        gotKey = ZrCli_ReplTerm_ReadKeyTimeout(&key, 80u);
        if (!gotKey) {
            continue;
        }
        state.dirty = ZR_TRUE;
        if (key.kind == ZR_CLI_REPL_KEY_RESIZE) {
            continue;
        }
        if (key.kind == ZR_CLI_REPL_KEY_F1) {
            state.showHelp = (TZrBool)!state.showHelp;
            continue;
        }
        if (key.kind == ZR_CLI_REPL_KEY_F2) {
            state.showBindings = (TZrBool)!state.showBindings;
            state.showHover = ZR_FALSE;
            continue;
        }
        if (key.kind == ZR_CLI_REPL_KEY_F3) {
            state.showFiles = (TZrBool)!state.showFiles;
            if (state.showFiles && host->workspace != ZR_NULL && host->workspace->root[0] == '\0') {
                (void)ZrCli_ReplWorkspace_Open(host->workspace, ZR_NULL);
            }
            continue;
        }
        if (key.kind == ZR_CLI_REPL_KEY_F4) {
            state.showHover = (TZrBool)!state.showHover;
            continue;
        }
        if (key.kind == ZR_CLI_REPL_KEY_PAGE_UP) {
            state.scroll += 5u;
            continue;
        }
        if (key.kind == ZR_CLI_REPL_KEY_PAGE_DOWN) {
            state.scroll = state.scroll > 5u ? state.scroll - 5u : 0u;
            continue;
        }
        if (key.kind == ZR_CLI_REPL_KEY_EOF) {
            break;
        }
        if (state.showFiles && host->workspace != ZR_NULL && state.vim.mode == ZR_CLI_REPL_VIM_NORMAL) {
            if (key.kind == ZR_CLI_REPL_KEY_CHAR && key.text[0] == ']') {
                ZrCli_ReplWorkspace_Move(host->workspace, 1);
                continue;
            }
            if (key.kind == ZR_CLI_REPL_KEY_CHAR && key.text[0] == '[') {
                ZrCli_ReplWorkspace_Move(host->workspace, -1);
                continue;
            }
            if (key.kind == ZR_CLI_REPL_KEY_CTRL && key.ctrl == 'o') {
                const TZrChar *path = ZrCli_ReplWorkspace_SelectedPath(host->workspace);
                TZrBool openQuit = ZR_FALSE;
                TZrChar command[4200];
                if (path != ZR_NULL) {
                    snprintf(command, sizeof(command), ":open %s", path);
                    (void)host->handleLine(host->userData, command, &openQuit);
                    tui_drain_capture(&state);
                    if (host->openedSource != ZR_NULL) {
                        const TZrChar *opened = host->openedSource(host->userData);
                        if (opened != ZR_NULL) {
                            ZrCli_ReplVim_SetText(&state.vim, opened);
                            state.vim.mode = ZR_CLI_REPL_VIM_NORMAL;
                        }
                        if (host->clearOpened != ZR_NULL) {
                            host->clearOpened(host->userData);
                        }
                    }
                }
                continue;
            }
        }
        ZrCli_ReplComplete_Init(&completions);
        if (key.kind == ZR_CLI_REPL_KEY_TAB) {
            if (host->lsp != ZR_NULL) {
                (void)ZrCli_ReplLsp_Complete(host->lsp, host->session, state.vim.text, state.vim.cursor, &completions);
            }
            if (completions.count == 0u && host->complete != ZR_NULL) {
                host->complete(host->userData, state.vim.text, state.vim.cursor, &completions);
            }
        }
        if (state.vim.mode == ZR_CLI_REPL_VIM_NORMAL && key.kind == ZR_CLI_REPL_KEY_CHAR && key.text[0] == 'K' &&
            host->lsp != ZR_NULL) {
            state.showHover = ZR_TRUE;
            (void)ZrCli_ReplLsp_Query(host->lsp, host->session, state.vim.text, state.vim.cursor);
            ZrCli_ReplComplete_Free(&completions);
            continue;
        }
        (void)ZrCli_ReplVim_HandleKey(&state.vim, &key, host->history, &completions);
        ZrCli_ReplComplete_Free(&completions);
        if (state.vim.leaveTuiRequested) {
            leaveToLineMode = ZR_TRUE;
            break;
        }
        if (state.vim.quitRequested) {
            break;
        }
        if (state.vim.submitRequested && state.vim.text != ZR_NULL) {
            (void)tui_append(&state, state.vim.text, state.vim.length);
            (void)tui_append(&state, "\n", 1u);
            if (host->handleLine(host->userData, state.vim.text, &quit) != 0) {
                result = 1;
                break;
            }
            ZrCore_Log_FlushDefaultSinks();
            tui_drain_capture(&state);
            ZrCli_ReplVim_SetText(&state.vim, "");
            state.vim.mode = ZR_CLI_REPL_VIM_INSERT;
            if (host->openedSource != ZR_NULL) {
                const TZrChar *opened = host->openedSource(host->userData);
                if (opened != ZR_NULL) {
                    ZrCli_ReplVim_SetText(&state.vim, opened);
                    state.vim.mode = ZR_CLI_REPL_VIM_NORMAL;
                    if (host->clearOpened != ZR_NULL) {
                        host->clearOpened(host->userData);
                    }
                }
            }
            if (quit) {
                break;
            }
        }
    }

    ZrCli_ReplTerm_Write("\x1b[?1049l\x1b[?25h");
    ZrCli_ReplTerm_CaptureEnd();
    ZrCli_ReplTerm_DisableRaw();
    ZrCli_ReplScreen_Free(&state.screen);
    ZrCli_ReplVim_Free(&state.vim);
    free(state.output);
    free(state.lastQuery);
    return leaveToLineMode ? 2 : result;
}
