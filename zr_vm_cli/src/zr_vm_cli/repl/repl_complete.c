#include "repl/repl_complete.h"

#include <stdlib.h>
#include <string.h>

static const TZrChar *const g_zr_cli_repl_commands[] = {
        ":bindings", ":clear",  ":files", ":help",  ":history", ":load",   ":open",
        ":project",  ":quit",   ":reset", ":search", ":symbols", ":tui",    ":type",
        ":workspace"};

static const TZrChar *const g_zr_cli_repl_keywords[] = {
        "break",     "catch",    "class",     "const",     "continue", "else",     "enum",
        "false",     "finally",  "fn",        "for",       "if",       "import",   "in",
        "interface", "let",      "module",    "new",       "null",     "out",      "pri",
        "pro",       "pub",      "ref",       "return",    "struct",   "switch",   "throw",
        "true",      "try",      "typeof",    "using",     "var",      "while"};

void ZrCli_ReplComplete_Init(ZrCliReplCompleteList *list) {
    if (list != ZR_NULL) {
        memset(list, 0, sizeof(*list));
    }
}

void ZrCli_ReplComplete_Free(ZrCliReplCompleteList *list) {
    TZrSize index;

    if (list == ZR_NULL) {
        return;
    }
    for (index = 0u; index < list->count; index++) {
        free(list->items[index]);
    }
    free(list->items);
    memset(list, 0, sizeof(*list));
}

static TZrBool complete_is_ident_char(TZrChar ch) {
    return (TZrBool)((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
                     ch == '_' || ch == ':');
}

static TZrBool complete_add(ZrCliReplCompleteList *list, const TZrChar *text) {
    TZrChar *copy;
    TZrChar **grown;
    TZrSize nextCapacity;
    TZrSize index;

    if (list == ZR_NULL || text == ZR_NULL || text[0] == '\0') {
        return ZR_FALSE;
    }
    for (index = 0u; index < list->count; index++) {
        if (strcmp(list->items[index], text) == 0) {
            return ZR_TRUE;
        }
    }
    copy = (TZrChar *)malloc(strlen(text) + 1u);
    if (copy == ZR_NULL) {
        return ZR_FALSE;
    }
    memcpy(copy, text, strlen(text) + 1u);
    if (list->count + 1u > list->capacity) {
        nextCapacity = list->capacity == 0u ? 16u : list->capacity * 2u;
        grown = (TZrChar **)realloc(list->items, nextCapacity * sizeof(TZrChar *));
        if (grown == ZR_NULL) {
            free(copy);
            return ZR_FALSE;
        }
        list->items = grown;
        list->capacity = nextCapacity;
    }
    list->items[list->count++] = copy;
    return ZR_TRUE;
}

static int complete_compare(const void *left, const void *right) {
    const TZrChar *const *leftText = (const TZrChar *const *)left;
    const TZrChar *const *rightText = (const TZrChar *const *)right;
    return strcmp(*leftText, *rightText);
}

static TZrBool complete_starts_with(const TZrChar *text, const TZrChar *prefix, TZrSize prefixLength) {
    return (TZrBool)(strncmp(text, prefix, prefixLength) == 0);
}

TZrBool ZrCli_ReplComplete_Collect(ZrCliReplCompleteList *list,
                                   const ZrCliReplSession *session,
                                   const TZrChar *line,
                                   TZrSize cursor) {
    TZrSize start;
    TZrSize prefixLength;
    TZrSize index;
    const TZrChar *prefix;

    if (list == ZR_NULL || line == ZR_NULL) {
        return ZR_FALSE;
    }
    ZrCli_ReplComplete_Free(list);
    ZrCli_ReplComplete_Init(list);

    if (cursor > strlen(line)) {
        cursor = strlen(line);
    }
    start = cursor;
    while (start > 0u && complete_is_ident_char(line[start - 1u])) {
        start--;
    }
    prefix = line + start;
    prefixLength = cursor - start;

    if (prefixLength > 0u && prefix[0] == ':') {
        for (index = 0u; index < sizeof(g_zr_cli_repl_commands) / sizeof(g_zr_cli_repl_commands[0]); index++) {
            if (complete_starts_with(g_zr_cli_repl_commands[index], prefix, prefixLength)) {
                if (!complete_add(list, g_zr_cli_repl_commands[index])) {
                    return ZR_FALSE;
                }
            }
        }
    } else {
        for (index = 0u; index < sizeof(g_zr_cli_repl_keywords) / sizeof(g_zr_cli_repl_keywords[0]); index++) {
            if (prefixLength == 0u || complete_starts_with(g_zr_cli_repl_keywords[index], prefix, prefixLength)) {
                if (prefixLength > 0u && !complete_add(list, g_zr_cli_repl_keywords[index])) {
                    return ZR_FALSE;
                }
            }
        }
        if (session != ZR_NULL) {
            for (index = 0u; index < ZrCli_ReplSession_BindingCount(session); index++) {
                const TZrChar *name = ZrCli_ReplSession_BindingName(session, index);
                if (name != ZR_NULL && (prefixLength == 0u || complete_starts_with(name, prefix, prefixLength))) {
                    if (prefixLength > 0u && !complete_add(list, name)) {
                        return ZR_FALSE;
                    }
                }
            }
        }
    }

    if (list->count > 1u) {
        qsort(list->items, list->count, sizeof(TZrChar *), complete_compare);
    }
    return ZR_TRUE;
}

TZrSize ZrCli_ReplComplete_CommonPrefix(const ZrCliReplCompleteList *list, const TZrChar *prefix) {
    TZrSize length;
    TZrSize index;
    TZrSize prefixLength;

    if (list == ZR_NULL || list->count == 0u || list->items[0] == ZR_NULL) {
        return 0u;
    }
    prefixLength = prefix != ZR_NULL ? strlen(prefix) : 0u;
    length = strlen(list->items[0]);
    for (index = 1u; index < list->count; index++) {
        TZrSize current = 0u;
        while (current < length && list->items[index][current] != '\0' &&
               list->items[0][current] == list->items[index][current]) {
            current++;
        }
        length = current;
    }
    return length < prefixLength ? prefixLength : length;
}
