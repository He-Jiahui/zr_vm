#include "repl/repl.h"
#include "repl/repl_complete.h"
#include "repl/repl_history.h"
#include "repl/repl_input_scan.h"
#include "repl/repl_line.h"
#include "repl/repl_lsp.h"
#include "repl/repl_search.h"
#include "repl/repl_session.h"
#include "repl/repl_term.h"
#include "repl/repl_tui.h"
#include "repl/repl_workspace.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zr_vm_cli/conf.h"
#include "zr_vm_core/log.h"

typedef struct ZrCliReplController {
    ZrCliReplSession session;
    ZrCliReplHistory history;
    ZrCliReplLsp lsp;
    ZrCliReplWorkspace workspace;
    TZrChar *buffer;
    TZrSize bufferLength;
    TZrSize bufferCapacity;
    TZrBool interactive;
    TZrBool preferTui;
    TZrBool requestTui;
    TZrBool requestLineMode;
    TZrChar *openedSource;
} ZrCliReplController;

static void zr_cli_repl_prepare_stdio(void) {
    static TZrBool prepared = ZR_FALSE;

    if (prepared) {
        return;
    }

    (void)setvbuf(stdout, ZR_NULL, _IONBF, 0);
    (void)setvbuf(stderr, ZR_NULL, _IONBF, 0);
    prepared = ZR_TRUE;
}

static void zr_cli_repl_write_help(void) {
    ZrCore_Log_Helpf(ZR_NULL,
                     "Available commands:\n"
                     "  :help   Show this help text.\n"
                     "  :reset  Clear the pending input buffer.\n"
                     "  :type   Show inferred type and local semantic facts for an expression.\n"
                     "  :quit   Exit the REPL.\n"
                     "  :bindings  Show persisted names and types in the current generation.\n"
                     "  :history   Show submitted cells and commands from this session.\n"
                     "  :load   Compile and run a source file in the current session.\n"
                     "  :clear  Clear the interactive screen when a terminal is attached.\n"
                     "  :tui    Enter the full-screen REPL when the terminal is large enough.\n"
                     "  :workspace [path]  Open a workspace root and refresh the file list.\n"
                     "  :project [path]    Select a .zrp/.zr project inside the workspace.\n"
                     "  :files   List workspace .zr/.zrp files.\n"
                     "  :open    Load a workspace file into the editor buffer without running it.\n"
                     "  :symbols [query]   Search workspace symbols through the language server.\n"
                     "  :search  Run a network search and print the hits.\n");
}

static TZrChar *zr_cli_repl_build_return_wrapper(const TZrChar *code) {
    static const TZrChar prefix[] = "return ";
    static const TZrChar suffix[] = ";";
    const TZrChar *begin;
    const TZrChar *end;
    TZrSize expressionLength;
    TZrSize prefixLength;
    TZrSize suffixLength;
    TZrSize wrapperLength;
    TZrChar *wrapper;

    begin = ZrCli_ReplInput_SkipSpace(code);
    if (begin == ZR_NULL || *begin == '\0') {
        return ZR_NULL;
    }

    end = begin + strlen(begin);
    while (end > begin && ZrCli_ReplInput_IsSpace(end[-1])) {
        --end;
    }
    if (end > begin && end[-1] == ';') {
        --end;
        while (end > begin && ZrCli_ReplInput_IsSpace(end[-1])) {
            --end;
        }
    }
    if (end == begin) {
        return ZR_NULL;
    }

    expressionLength = (TZrSize)(end - begin);
    prefixLength = strlen(prefix);
    suffixLength = strlen(suffix);
    wrapperLength = prefixLength + expressionLength + suffixLength;
    wrapper = (TZrChar *)malloc(wrapperLength + 1u);
    if (wrapper == ZR_NULL) {
        return ZR_NULL;
    }

    memcpy(wrapper, prefix, prefixLength);
    memcpy(wrapper + prefixLength, begin, expressionLength);
    memcpy(wrapper + prefixLength + expressionLength, suffix, suffixLength);
    wrapper[wrapperLength] = '\0';
    return wrapper;
}

static int zr_cli_repl_submit_session(ZrCliReplSession *session, const TZrChar *code) {
    TZrChar *wrappedExpressionCode = ZR_NULL;
    const TZrChar *compileCode = code;
    int result;

    if (session == ZR_NULL || code == ZR_NULL || code[0] == '\0') {
        return 0;
    }

    if (ZrCli_ReplInput_ShouldWrapExpression(code)) {
        wrappedExpressionCode = zr_cli_repl_build_return_wrapper(code);
        if (wrappedExpressionCode == ZR_NULL) {
            return 1;
        }
        compileCode = wrappedExpressionCode;
    }

    result = ZrCli_ReplSession_Submit(session, compileCode);
    free(wrappedExpressionCode);
    return result;
}

static int zr_cli_repl_read_pipe_line(TZrChar **line, TZrSize *capacity) {
    TZrSize length = 0u;
    int character;
    while ((character = fgetc(stdin)) != EOF) {
        if (length + 1u >= *capacity) {
            TZrSize nextCapacity = *capacity == 0u ? ZR_CLI_REPL_LINE_BUFFER_LENGTH : *capacity * 2u;
            TZrChar *next = (TZrChar *)realloc(*line, nextCapacity);
            if (next == ZR_NULL) {
                return -1;
            }
            *line = next;
            *capacity = nextCapacity;
        }
        (*line)[length++] = (TZrChar)character;
        if (character == '\n') {
            break;
        }
    }
    if (length == 0u) {
        return 0;
    }
    (*line)[length] = '\0';
    return 1;
}

static TZrBool zr_cli_repl_append_buffer(ZrCliReplController *controller, const TZrChar *line, TZrSize lineLength) {
    TZrChar *newBuffer;
    TZrSize newCapacity;

    if (controller->bufferLength + lineLength + 2u > controller->bufferCapacity) {
        newCapacity = controller->bufferCapacity == 0u ? ZR_CLI_REPL_BUFFER_INITIAL_CAPACITY
                                                       : controller->bufferCapacity * ZR_CLI_COLLECTION_GROWTH_FACTOR;
        while (newCapacity < controller->bufferLength + lineLength + 2u) {
            newCapacity *= ZR_CLI_COLLECTION_GROWTH_FACTOR;
        }
        newBuffer = (TZrChar *)realloc(controller->buffer, newCapacity);
        if (newBuffer == ZR_NULL) {
            return ZR_FALSE;
        }
        controller->buffer = newBuffer;
        controller->bufferCapacity = newCapacity;
    }

    memcpy(controller->buffer + controller->bufferLength, line, lineLength);
    controller->bufferLength += lineLength;
    controller->buffer[controller->bufferLength++] = '\n';
    controller->buffer[controller->bufferLength] = '\0';
    return ZR_TRUE;
}

static void zr_cli_repl_clear_buffer(ZrCliReplController *controller) {
    controller->bufferLength = 0u;
    if (controller->buffer != ZR_NULL) {
        controller->buffer[0] = '\0';
    }
}

static void zr_cli_repl_submit_buffer(ZrCliReplController *controller) {
    if (controller->bufferLength == 0u) {
        return;
    }
    (void)ZrCli_ReplHistory_Add(&controller->history, controller->buffer);
    /* A rejected cell leaves the session available for the next submission. */
    (void)zr_cli_repl_submit_session(&controller->session, controller->buffer);
    zr_cli_repl_clear_buffer(controller);
    ZrCore_Log_FlushDefaultSinks();
}

static TZrChar *zr_cli_repl_read_file(const TZrChar *path) {
    FILE *file;
    TZrChar *buffer;
    long size;
    TZrSize nread;

    file = fopen(path, "rb");
    if (file == ZR_NULL) {
        return ZR_NULL;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return ZR_NULL;
    }
    size = ftell(file);
    if (size < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return ZR_NULL;
    }
    buffer = (TZrChar *)malloc((TZrSize)size + 1u);
    if (buffer == ZR_NULL) {
        fclose(file);
        return ZR_NULL;
    }
    nread = fread(buffer, 1, (TZrSize)size, file);
    fclose(file);
    buffer[nread] = '\0';
    if (nread >= 3u && (unsigned char)buffer[0] == 0xEFu && (unsigned char)buffer[1] == 0xBBu &&
        (unsigned char)buffer[2] == 0xBFu) {
        memmove(buffer, buffer + 3u, nread - 2u);
    }
    return buffer;
}

static int zr_cli_repl_load_file(ZrCliReplController *controller, const TZrChar *path) {
    TZrChar *source;
    const TZrChar *trimmed = ZrCli_ReplInput_SkipSpace(path);
    int result;

    if (trimmed == ZR_NULL || *trimmed == '\0') {
        ZrCore_Log_Error(ZR_NULL, "usage: :load <file>\n");
        return 1;
    }
    source = zr_cli_repl_read_file(trimmed);
    if (source == ZR_NULL) {
        ZrCore_Log_Error(ZR_NULL, "unable to read %s\n", trimmed);
        return 1;
    }
    (void)ZrCli_ReplHistory_Add(&controller->history, source);
    result = zr_cli_repl_submit_session(&controller->session, source);
    free(source);
    return result;
}

static void zr_cli_repl_clear_opened(ZrCliReplController *controller) {
    free(controller->openedSource);
    controller->openedSource = ZR_NULL;
}

static int zr_cli_repl_open_file(ZrCliReplController *controller, const TZrChar *path) {
    TZrChar *source;
    const TZrChar *trimmed = ZrCli_ReplInput_SkipSpace(path);
    TZrSize length;

    if (trimmed == ZR_NULL || *trimmed == '\0') {
        trimmed = ZrCli_ReplWorkspace_SelectedPath(&controller->workspace);
    }
    if (trimmed == ZR_NULL || *trimmed == '\0') {
        ZrCore_Log_Error(ZR_NULL, "usage: :open <file>\n");
        return 1;
    }
    source = zr_cli_repl_read_file(trimmed);
    if (source == ZR_NULL) {
        ZrCore_Log_Error(ZR_NULL, "unable to read %s\n", trimmed);
        return 1;
    }
    zr_cli_repl_clear_buffer(controller);
    length = strlen(source);
    while (length > 0u && (source[length - 1u] == '\n' || source[length - 1u] == '\r')) {
        source[--length] = '\0';
    }
    if (length > 0u && !zr_cli_repl_append_buffer(controller, source, length)) {
        free(source);
        ZrCore_Log_Error(ZR_NULL, "out of memory\n");
        return 1;
    }
    zr_cli_repl_clear_opened(controller);
    controller->openedSource = source;
    ZrCore_Log_Resultf(ZR_NULL, "opened %s\n", trimmed);
    return 0;
}

static int zr_cli_repl_handle_command(ZrCliReplController *controller, const TZrChar *line, TZrBool *quit) {
    if (quit != ZR_NULL) {
        *quit = ZR_FALSE;
    }
    if (strcmp(line, ":help") == 0) {
        zr_cli_repl_write_help();
    } else if (strcmp(line, ":quit") == 0) {
        if (quit != ZR_NULL) {
            *quit = ZR_TRUE;
        }
        return 0;
    } else if (strcmp(line, ":reset") == 0) {
        zr_cli_repl_clear_buffer(controller);
        (void)ZrCli_ReplSession_Reset(&controller->session);
    } else if (ZrCli_ReplInput_StartsWithKeyword(line, ":type")) {
        (void)ZrCli_ReplSession_TypeQuery(&controller->session, line + 5);
    } else if (strcmp(line, ":bindings") == 0) {
        (void)ZrCli_ReplSession_WriteBindings(&controller->session);
    } else if (strcmp(line, ":history") == 0) {
        ZrCli_ReplHistory_Write(&controller->history);
    } else if (ZrCli_ReplInput_StartsWithKeyword(line, ":load")) {
        (void)zr_cli_repl_load_file(controller, line + 5);
    } else if (strcmp(line, ":clear") == 0) {
        if (controller->interactive) {
            ZrCli_ReplTerm_Write("\x1b[2J\x1b[H");
        }
    } else if (strcmp(line, ":tui") == 0) {
        if (controller->interactive) {
            controller->requestTui = ZR_TRUE;
        } else {
            ZrCore_Log_Helpf(ZR_NULL, "TUI needs an interactive terminal.\n");
        }
    } else if (ZrCli_ReplInput_StartsWithKeyword(line, ":workspace")) {
        const TZrChar *path = ZrCli_ReplInput_SkipSpace(line + 10);
        if (!ZrCli_ReplWorkspace_Open(&controller->workspace, path)) {
            ZrCore_Log_Error(ZR_NULL, "unable to open workspace\n");
        } else {
            (void)ZrCli_ReplLsp_OpenWorkspace(&controller->lsp, &controller->session, controller->workspace.root);
            ZrCli_ReplWorkspace_WriteSummary(&controller->workspace);
        }
    } else if (ZrCli_ReplInput_StartsWithKeyword(line, ":project")) {
        const TZrChar *path = ZrCli_ReplInput_SkipSpace(line + 8);
        if (path != ZR_NULL && path[0] != '\0') {
            snprintf(controller->workspace.project, sizeof(controller->workspace.project), "%s", path);
        }
        ZrCli_ReplWorkspace_WriteSummary(&controller->workspace);
    } else if (strcmp(line, ":files") == 0) {
        TZrSize index;
        if (controller->workspace.root[0] == '\0') {
            (void)ZrCli_ReplWorkspace_Open(&controller->workspace, ZR_NULL);
            (void)ZrCli_ReplLsp_OpenWorkspace(&controller->lsp, &controller->session, controller->workspace.root);
        }
        for (index = 0u; index < controller->workspace.fileCount; index++) {
            ZrCore_Log_Resultf(ZR_NULL, "%s\n", controller->workspace.files[index]);
        }
    } else if (ZrCli_ReplInput_StartsWithKeyword(line, ":open")) {
        (void)zr_cli_repl_open_file(controller, line + 5);
    } else if (ZrCli_ReplInput_StartsWithKeyword(line, ":symbols")) {
        ZrCliReplCompleteList list;
        TZrSize index;
        const TZrChar *query = ZrCli_ReplInput_SkipSpace(line + 8);
        ZrCli_ReplComplete_Init(&list);
        if (!ZrCli_ReplLsp_WorkspaceSymbols(&controller->lsp, &controller->session, query != ZR_NULL ? query : "", &list)) {
            ZrCore_Log_Helpf(ZR_NULL, "workspace symbols unavailable\n");
        } else {
            for (index = 0u; index < list.count; index++) {
                ZrCore_Log_Resultf(ZR_NULL, "%s\n", list.items[index]);
            }
        }
        ZrCli_ReplComplete_Free(&list);
    } else if (ZrCli_ReplInput_StartsWithKeyword(line, ":search")) {
        TZrChar result[4096];
        const TZrChar *query = ZrCli_ReplInput_SkipSpace(line + 7);
        if (query == ZR_NULL || query[0] == '\0') {
            ZrCore_Log_Error(ZR_NULL, "usage: :search <query>\n");
        } else if (!ZrCli_ReplSearch_Query(query, result, sizeof(result))) {
            ZrCore_Log_Error(ZR_NULL, "%s", result[0] != '\0' ? result : "search failed\n");
        } else {
            ZrCore_Log_Resultf(ZR_NULL, "%s", result);
        }
    } else {
        ZrCore_Log_Error(ZR_NULL, "unknown REPL command: %s\n", line);
    }
    ZrCore_Log_FlushDefaultSinks();
    return 0;
}

static int zr_cli_repl_accept_line(ZrCliReplController *controller,
                                   const TZrChar *line,
                                   TZrBool autoSubmit,
                                   TZrBool *quit) {
    TZrSize lineLength = strlen(line);

    if (quit != ZR_NULL) {
        *quit = ZR_FALSE;
    }
    if (controller->bufferLength == 0u && line[0] == ':') {
        (void)ZrCli_ReplHistory_Add(&controller->history, line);
        return zr_cli_repl_handle_command(controller, line, quit);
    }
    if (lineLength == 0u) {
        zr_cli_repl_submit_buffer(controller);
        return 0;
    }
    if (!zr_cli_repl_append_buffer(controller, line, lineLength)) {
        ZrCore_Log_Error(ZR_NULL, "out of memory\n");
        return 1;
    }
    if (autoSubmit && !ZrCli_ReplInput_NeedsMoreInput(controller->buffer)) {
        zr_cli_repl_submit_buffer(controller);
    }
    return 0;
}

static const TZrChar *zr_cli_repl_prompt(const ZrCliReplController *controller) {
    return controller->bufferLength == 0u ? "zr> " : "... ";
}

static void zr_cli_repl_complete(void *userData,
                                 const TZrChar *line,
                                 TZrSize cursor,
                                 ZrCliReplCompleteList *list) {
    ZrCliReplController *controller = (ZrCliReplController *)userData;
    (void)ZrCli_ReplComplete_Collect(list, controller != ZR_NULL ? &controller->session : ZR_NULL, line, cursor);
}

static int zr_cli_repl_tui_handle_line(void *userData, const TZrChar *line, TZrBool *quit) {
    ZrCliReplController *controller = (ZrCliReplController *)userData;
    return zr_cli_repl_accept_line(controller, line, ZR_TRUE, quit);
}

static const TZrChar *zr_cli_repl_tui_opened_source(void *userData) {
    ZrCliReplController *controller = (ZrCliReplController *)userData;
    return controller != ZR_NULL ? controller->openedSource : ZR_NULL;
}

static void zr_cli_repl_tui_clear_opened(void *userData) {
    ZrCliReplController *controller = (ZrCliReplController *)userData;
    if (controller != ZR_NULL) {
        zr_cli_repl_clear_buffer(controller);
        zr_cli_repl_clear_opened(controller);
    }
}

static const TZrChar *zr_cli_repl_tui_prompt(void *userData) {
    return zr_cli_repl_prompt((ZrCliReplController *)userData);
}

static int zr_cli_repl_run_pipe(ZrCliReplController *controller) {
    TZrChar *line = ZR_NULL;
    TZrSize lineCapacity = 0u;

    for (;;) {
        TZrSize lineLength;
        TZrBool quit = ZR_FALSE;
        int readStatus = zr_cli_repl_read_pipe_line(&line, &lineCapacity);
        if (readStatus <= 0) {
            free(line);
            if (readStatus < 0) {
                ZrCore_Log_Error(ZR_NULL, "out of memory\n");
                return 1;
            }
            return 0;
        }

        lineLength = strlen(line);
        while (lineLength > 0u && (line[lineLength - 1u] == '\n' || line[lineLength - 1u] == '\r')) {
            line[--lineLength] = '\0';
        }
        if (zr_cli_repl_accept_line(controller, line, ZR_FALSE, &quit) != 0) {
            free(line);
            return 1;
        }
        if (quit) {
            free(line);
            return 0;
        }
    }
}

static int zr_cli_repl_run_interactive(ZrCliReplController *controller) {
    if (!ZrCli_ReplTerm_EnableRaw()) {
        controller->interactive = ZR_FALSE;
        return zr_cli_repl_run_pipe(controller);
    }

    for (;;) {
        TZrChar *line = ZR_NULL;
        TZrBool quit = ZR_FALSE;
        int readStatus = ZrCli_ReplLine_Read(
                zr_cli_repl_prompt(controller), &line, &controller->history, zr_cli_repl_complete, controller);
        if (readStatus == ZR_CLI_REPL_LINE_INTERRUPT) {
            zr_cli_repl_clear_buffer(controller);
            continue;
        }
        if (readStatus == ZR_CLI_REPL_LINE_HELP) {
            zr_cli_repl_write_help();
            ZrCore_Log_FlushDefaultSinks();
            continue;
        }
        if (readStatus == ZR_CLI_REPL_LINE_BINDINGS) {
            (void)ZrCli_ReplSession_WriteBindings(&controller->session);
            ZrCore_Log_FlushDefaultSinks();
            continue;
        }
        if (readStatus == ZR_CLI_REPL_LINE_ESCAPE || readStatus == ZR_CLI_REPL_LINE_PAGE_UP ||
            readStatus == ZR_CLI_REPL_LINE_PAGE_DOWN) {
            continue;
        }
        if (readStatus <= 0) {
            ZrCli_ReplTerm_DisableRaw();
            return readStatus == ZR_CLI_REPL_LINE_ERROR ? 1 : 0;
        }
        if (zr_cli_repl_accept_line(controller, line, ZR_TRUE, &quit) != 0) {
            ZrCli_ReplTerm_DisableRaw();
            return 1;
        }
        if (quit) {
            ZrCli_ReplTerm_DisableRaw();
            return 0;
        }
        if (controller->requestTui) {
            ZrCli_ReplTerm_DisableRaw();
            return 0;
        }
    }
}

static int zr_cli_repl_run_tui(ZrCliReplController *controller) {
    ZrCliReplTuiHost host;
    int result;

    memset(&host, 0, sizeof(host));
    host.session = &controller->session;
    host.history = &controller->history;
    host.lsp = &controller->lsp;
    host.workspace = &controller->workspace;
    host.userData = controller;
    host.handleLine = zr_cli_repl_tui_handle_line;
    host.prompt = zr_cli_repl_tui_prompt;
    host.complete = zr_cli_repl_complete;
    host.openedSource = zr_cli_repl_tui_opened_source;
    host.clearOpened = zr_cli_repl_tui_clear_opened;
    result = ZrCli_ReplTui_Run(&host);
    if (result == 2) {
        controller->requestLineMode = ZR_TRUE;
        controller->preferTui = ZR_FALSE;
        return 0;
    }
    return result;
}

int ZrCli_Repl_RunWithOptions(TZrBool preferTui) {
    ZrCliReplController controller;
    int result = 0;

    memset(&controller, 0, sizeof(controller));
    zr_cli_repl_prepare_stdio();
    if (ZrCli_ReplSession_Init(&controller.session) != 0) {
        return 1;
    }
    ZrCli_ReplHistory_Init(&controller.history);
    ZrCli_ReplWorkspace_Init(&controller.workspace);
    controller.interactive = ZrCli_ReplTerm_IsInteractive();
    controller.preferTui = preferTui;

    ZrCore_Log_Helpf(ZR_NULL,
                     "ZR VM REPL\n"
                     "Enter code, then submit with an empty line. Type :help for commands.\n");
    ZrCore_Log_FlushDefaultSinks();
    (void)ZrCli_ReplLsp_Init(&controller.lsp, &controller.session);
    if (controller.interactive) {
        ZrCore_Log_Helpf(ZR_NULL,
                         "Interactive editing is on. Tab completes, Up/Down walks history, :tui opens the TUI.\n");
    } else if (preferTui) {
        ZrCore_Log_Helpf(ZR_NULL, "TUI needs an interactive terminal; using line mode.\n");
    }
    ZrCore_Log_FlushDefaultSinks();

    for (;;) {
        controller.requestTui = ZR_FALSE;
        controller.requestLineMode = ZR_FALSE;
        if (controller.interactive && controller.preferTui) {
            result = zr_cli_repl_run_tui(&controller);
            if (result == 1) {
                controller.preferTui = ZR_FALSE;
                ZrCore_Log_Helpf(ZR_NULL, "TUI is unavailable; using line mode.\n");
                ZrCore_Log_FlushDefaultSinks();
                continue;
            }
            if (result != 0) {
                break;
            }
            if (controller.requestLineMode) {
                continue;
            }
            break;
        }
        if (controller.interactive) {
            result = zr_cli_repl_run_interactive(&controller);
            if (controller.requestTui) {
                controller.preferTui = ZR_TRUE;
                continue;
            }
            break;
        }
        result = zr_cli_repl_run_pipe(&controller);
        break;
    }

    ZrCore_Log_FlushDefaultSinks();
    ZrCli_ReplTerm_DisableRaw();
    free(controller.buffer);
    zr_cli_repl_clear_opened(&controller);
    ZrCli_ReplHistory_Free(&controller.history);
    ZrCli_ReplLsp_Free(&controller.lsp, &controller.session);
    ZrCli_ReplWorkspace_Free(&controller.workspace);
    ZrCli_ReplSession_Free(&controller.session);
    return result;
}

int ZrCli_Repl_Run(void) {
    return ZrCli_Repl_RunWithOptions(ZR_FALSE);
}
