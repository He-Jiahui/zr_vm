#include "repl/repl_history.h"

#include <stdlib.h>
#include <string.h>

#include "zr_vm_core/log.h"

void ZrCli_ReplHistory_Init(ZrCliReplHistory *history) {
    if (history == ZR_NULL) {
        return;
    }
    memset(history, 0, sizeof(*history));
}

void ZrCli_ReplHistory_Free(ZrCliReplHistory *history) {
    TZrSize index;

    if (history == ZR_NULL) {
        return;
    }
    for (index = 0u; index < history->count; index++) {
        free(history->items[index]);
    }
    free(history->items);
    memset(history, 0, sizeof(*history));
}

TZrBool ZrCli_ReplHistory_Add(ZrCliReplHistory *history, const TZrChar *text) {
    TZrChar *copy;
    TZrChar **grown;
    TZrSize nextCapacity;
    TZrSize length;

    if (history == ZR_NULL || text == ZR_NULL || text[0] == '\0') {
        return ZR_FALSE;
    }
    length = strlen(text);
    while (length > 0u && (text[length - 1u] == '\n' || text[length - 1u] == '\r' ||
                           text[length - 1u] == ' ' || text[length - 1u] == '\t')) {
        length--;
    }
    if (length == 0u) {
        return ZR_FALSE;
    }
    if (history->count > 0u && strlen(history->items[history->count - 1u]) == length &&
        strncmp(history->items[history->count - 1u], text, length) == 0) {
        history->cursor = history->count;
        return ZR_TRUE;
    }

    copy = (TZrChar *)malloc(length + 1u);
    if (copy == ZR_NULL) {
        return ZR_FALSE;
    }
    memcpy(copy, text, length);
    copy[length] = '\0';

    if (history->count + 1u > history->capacity) {
        nextCapacity = history->capacity == 0u ? 16u : history->capacity * 2u;
        grown = (TZrChar **)realloc(history->items, nextCapacity * sizeof(TZrChar *));
        if (grown == ZR_NULL) {
            free(copy);
            return ZR_FALSE;
        }
        history->items = grown;
        history->capacity = nextCapacity;
    }

    history->items[history->count++] = copy;
    history->cursor = history->count;
    return ZR_TRUE;
}

void ZrCli_ReplHistory_ResetCursor(ZrCliReplHistory *history) {
    if (history != ZR_NULL) {
        history->cursor = history->count;
    }
}

const TZrChar *ZrCli_ReplHistory_Previous(ZrCliReplHistory *history) {
    if (history == ZR_NULL || history->count == 0u || history->cursor == 0u) {
        return ZR_NULL;
    }
    history->cursor--;
    return history->items[history->cursor];
}

const TZrChar *ZrCli_ReplHistory_Next(ZrCliReplHistory *history) {
    if (history == ZR_NULL || history->cursor >= history->count) {
        return ZR_NULL;
    }
    history->cursor++;
    if (history->cursor >= history->count) {
        return "";
    }
    return history->items[history->cursor];
}

void ZrCli_ReplHistory_Write(const ZrCliReplHistory *history) {
    TZrSize index;

    if (history == ZR_NULL || history->count == 0u) {
        ZrCore_Log_Resultf(ZR_NULL, "history: empty\n");
        return;
    }
    ZrCore_Log_Resultf(ZR_NULL, "history:\n");
    for (index = 0u; index < history->count; index++) {
        ZrCore_Log_Resultf(ZR_NULL, "  %llu  %s\n", (unsigned long long)(index + 1u), history->items[index]);
    }
}
