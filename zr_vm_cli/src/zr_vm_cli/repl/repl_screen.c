#include "repl/repl_screen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "repl/repl_term.h"

static const TZrChar *screen_color_sgr(EZrCliReplColor color) {
    switch (color) {
        case ZR_CLI_REPL_COLOR_MUTED:
            return "\x1b[38;2;140;148;160m";
        case ZR_CLI_REPL_COLOR_ACCENT:
            return "\x1b[38;2;86;182;194m";
        case ZR_CLI_REPL_COLOR_KEYWORD:
            return "\x1b[38;2;198;120;221m";
        case ZR_CLI_REPL_COLOR_STRING:
            return "\x1b[38;2;152;195;121m";
        case ZR_CLI_REPL_COLOR_COMMENT:
            return "\x1b[38;2;92;99;112m";
        case ZR_CLI_REPL_COLOR_NUMBER:
            return "\x1b[38;2;209;154;102m";
        case ZR_CLI_REPL_COLOR_ERROR:
            return "\x1b[38;2;224;108;117m";
        case ZR_CLI_REPL_COLOR_OK:
            return "\x1b[38;2;229;192;123m";
        case ZR_CLI_REPL_COLOR_HEADER:
            return "\x1b[48;2;40;44;52m\x1b[38;2;220;223;228m";
        case ZR_CLI_REPL_COLOR_SELECT:
            return "\x1b[48;2;62;68;81m\x1b[38;2;220;223;228m";
        case ZR_CLI_REPL_COLOR_TEXT:
        case ZR_CLI_REPL_COLOR_DEFAULT:
        default:
            return "\x1b[38;2;220;223;228m";
    }
}

static TZrUInt32 screen_decode(const TZrChar *text, TZrUInt32 *codepoint) {
    unsigned char lead = (unsigned char)text[0];
    if (lead < 0x80) {
        *codepoint = lead;
        return 1u;
    }
    if ((lead & 0xE0) == 0xC0 && text[1] != '\0') {
        *codepoint = ((lead & 0x1Fu) << 6) | ((unsigned char)text[1] & 0x3Fu);
        return 2u;
    }
    if ((lead & 0xF0) == 0xE0 && text[1] != '\0' && text[2] != '\0') {
        *codepoint = ((lead & 0x0Fu) << 12) | (((unsigned char)text[1] & 0x3Fu) << 6) |
                     ((unsigned char)text[2] & 0x3Fu);
        return 3u;
    }
    if ((lead & 0xF8) == 0xF0 && text[1] != '\0' && text[2] != '\0' && text[3] != '\0') {
        *codepoint = ((lead & 0x07u) << 18) | (((unsigned char)text[1] & 0x3Fu) << 12) |
                     (((unsigned char)text[2] & 0x3Fu) << 6) | ((unsigned char)text[3] & 0x3Fu);
        return 4u;
    }
    *codepoint = lead;
    return 1u;
}

static TZrUInt32 screen_width_of(TZrUInt32 codepoint) {
    if (codepoint == 0u) {
        return 0u;
    }
    if (codepoint < 32u || (codepoint >= 0x7Fu && codepoint < 0xA0u)) {
        return 0u;
    }
    if ((codepoint >= 0x1100u && codepoint <= 0x115Fu) || (codepoint >= 0x2E80u && codepoint <= 0xA4CFu) ||
        (codepoint >= 0xAC00u && codepoint <= 0xD7A3u) || (codepoint >= 0xF900u && codepoint <= 0xFAFFu) ||
        (codepoint >= 0xFE10u && codepoint <= 0xFE6Fu) || (codepoint >= 0xFF00u && codepoint <= 0xFF60u) ||
        (codepoint >= 0xFFE0u && codepoint <= 0xFFE6u) || codepoint >= 0x1F300u) {
        return 2u;
    }
    return 1u;
}

TZrUInt32 ZrCli_ReplScreen_TextWidth(const TZrChar *text) {
    TZrUInt32 width = 0u;
    if (text == ZR_NULL) {
        return 0u;
    }
    while (*text != '\0') {
        TZrUInt32 codepoint = 0u;
        TZrUInt32 used = screen_decode(text, &codepoint);
        width += screen_width_of(codepoint);
        text += used;
    }
    return width;
}

TZrBool ZrCli_ReplScreen_Resize(ZrCliReplScreen *screen, TZrUInt32 rows, TZrUInt32 columns) {
    TZrSize cells;
    TZrChar *glyphs;
    TZrUInt8 *widths;
    TZrUInt8 *colors;

    if (screen == ZR_NULL || rows == 0u || columns == 0u) {
        return ZR_FALSE;
    }
    cells = (TZrSize)rows * (TZrSize)columns;
    glyphs = (TZrChar *)calloc(cells * 4u, 1u);
    widths = (TZrUInt8 *)calloc(cells, 1u);
    colors = (TZrUInt8 *)calloc(cells, 1u);
    if (glyphs == ZR_NULL || widths == ZR_NULL || colors == ZR_NULL) {
        free(glyphs);
        free(widths);
        free(colors);
        return ZR_FALSE;
    }
    ZrCli_ReplScreen_Free(screen);
    screen->rows = rows;
    screen->columns = columns;
    screen->glyphs = glyphs;
    screen->widths = widths;
    screen->colors = colors;
    ZrCli_ReplScreen_Clear(screen, ZR_CLI_REPL_COLOR_TEXT);
    return ZR_TRUE;
}

void ZrCli_ReplScreen_Free(ZrCliReplScreen *screen) {
    if (screen == ZR_NULL) {
        return;
    }
    free(screen->glyphs);
    free(screen->widths);
    free(screen->colors);
    memset(screen, 0, sizeof(*screen));
}

void ZrCli_ReplScreen_Clear(ZrCliReplScreen *screen, EZrCliReplColor color) {
    TZrSize cells;
    TZrSize index;
    if (screen == ZR_NULL || screen->glyphs == ZR_NULL) {
        return;
    }
    cells = (TZrSize)screen->rows * (TZrSize)screen->columns;
    memset(screen->glyphs, 0, cells * 4u);
    memset(screen->widths, 1, cells);
    for (index = 0u; index < cells; index++) {
        screen->glyphs[index * 4u] = ' ';
        screen->colors[index] = (TZrUInt8)color;
    }
}

void ZrCli_ReplScreen_Fill(ZrCliReplScreen *screen,
                           TZrUInt32 row,
                           TZrUInt32 column,
                           TZrUInt32 width,
                           EZrCliReplColor color) {
    TZrUInt32 index;
    if (screen == ZR_NULL || row >= screen->rows) {
        return;
    }
    for (index = 0u; index < width && column + index < screen->columns; index++) {
        TZrSize cell = (TZrSize)row * screen->columns + column + index;
        screen->glyphs[cell * 4u] = ' ';
        screen->glyphs[cell * 4u + 1u] = '\0';
        screen->widths[cell] = 1u;
        screen->colors[cell] = (TZrUInt8)color;
    }
}

void ZrCli_ReplScreen_Put(ZrCliReplScreen *screen,
                          TZrUInt32 row,
                          TZrUInt32 column,
                          const TZrChar *text,
                          EZrCliReplColor color) {
    if (screen == ZR_NULL || text == ZR_NULL || row >= screen->rows) {
        return;
    }
    while (*text != '\0' && column < screen->columns) {
        TZrUInt32 codepoint = 0u;
        TZrUInt32 used = screen_decode(text, &codepoint);
        TZrUInt32 width = screen_width_of(codepoint);
        TZrSize cell;
        if (width == 0u) {
            text += used;
            continue;
        }
        if (column + width > screen->columns) {
            break;
        }
        cell = (TZrSize)row * screen->columns + column;
        memset(screen->glyphs + cell * 4u, 0, 4u);
        memcpy(screen->glyphs + cell * 4u, text, used);
        screen->widths[cell] = (TZrUInt8)width;
        screen->colors[cell] = (TZrUInt8)color;
        if (width == 2u && column + 1u < screen->columns) {
            TZrSize next = cell + 1u;
            screen->glyphs[next * 4u] = '\0';
            screen->widths[next] = 0u;
            screen->colors[next] = (TZrUInt8)color;
        }
        column += width;
        text += used;
    }
}

static TZrBool screen_is_ident(TZrChar ch) {
    return (TZrBool)((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_');
}

static TZrBool screen_is_keyword(const TZrChar *text, TZrSize length) {
    static const TZrChar *keywords[] = {"break",  "catch", "class",  "const", "continue", "else",  "enum",
                                        "false",  "fn",    "for",    "if",    "import",   "in",    "interface",
                                        "let",    "module", "new",   "null",  "out",      "pri",   "pro",
                                        "pub",    "return","struct", "switch","true",     "try",   "typeof",
                                        "using",  "var",   "while"};
    TZrSize index;
    for (index = 0u; index < sizeof(keywords) / sizeof(keywords[0]); index++) {
        if (strlen(keywords[index]) == length && strncmp(keywords[index], text, length) == 0) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

void ZrCli_ReplScreen_HighlightZr(ZrCliReplScreen *screen,
                                  TZrUInt32 row,
                                  TZrUInt32 column,
                                  TZrUInt32 width,
                                  const TZrChar *text) {
    TZrUInt32 cursor = column;
    TZrUInt32 limit = column + width;
    if (screen == ZR_NULL || text == ZR_NULL) {
        return;
    }
    ZrCli_ReplScreen_Fill(screen, row, column, width, ZR_CLI_REPL_COLOR_TEXT);
    while (*text != '\0' && cursor < limit && cursor < screen->columns) {
        if (text[0] == '/' && text[1] == '/') {
            ZrCli_ReplScreen_Put(screen, row, cursor, text, ZR_CLI_REPL_COLOR_COMMENT);
            return;
        }
        if (*text == '"' || *text == '\'') {
            TZrChar quote = *text;
            TZrChar chunk[128];
            TZrSize n = 0u;
            chunk[n++] = *text++;
            while (*text != '\0' && n + 1u < sizeof(chunk)) {
                chunk[n++] = *text;
                if (*text == quote) {
                    text++;
                    break;
                }
                text++;
            }
            chunk[n] = '\0';
            ZrCli_ReplScreen_Put(screen, row, cursor, chunk, ZR_CLI_REPL_COLOR_STRING);
            cursor += ZrCli_ReplScreen_TextWidth(chunk);
            continue;
        }
        if (*text >= '0' && *text <= '9') {
            TZrChar chunk[32];
            TZrSize n = 0u;
            while (((*text >= '0' && *text <= '9') || *text == '.') && n + 1u < sizeof(chunk)) {
                chunk[n++] = *text++;
            }
            chunk[n] = '\0';
            ZrCli_ReplScreen_Put(screen, row, cursor, chunk, ZR_CLI_REPL_COLOR_NUMBER);
            cursor += ZrCli_ReplScreen_TextWidth(chunk);
            continue;
        }
        if (screen_is_ident(*text)) {
            TZrChar chunk[64];
            TZrSize n = 0u;
            while (screen_is_ident(*text) && n + 1u < sizeof(chunk)) {
                chunk[n++] = *text++;
            }
            chunk[n] = '\0';
            ZrCli_ReplScreen_Put(screen,
                                 row,
                                 cursor,
                                 chunk,
                                 screen_is_keyword(chunk, n) ? ZR_CLI_REPL_COLOR_KEYWORD : ZR_CLI_REPL_COLOR_TEXT);
            cursor += ZrCli_ReplScreen_TextWidth(chunk);
            continue;
        }
        {
            TZrChar chunk[8];
            TZrUInt32 codepoint = 0u;
            TZrUInt32 used = screen_decode(text, &codepoint);
            memcpy(chunk, text, used);
            chunk[used] = '\0';
            ZrCli_ReplScreen_Put(screen, row, cursor, chunk, ZR_CLI_REPL_COLOR_ACCENT);
            cursor += screen_width_of(codepoint);
            text += used;
        }
    }
}

static TZrBool screen_blit_append(TZrChar **buffer, TZrSize *used, TZrSize *capacity, const TZrChar *text, TZrSize length) {
    TZrChar *grown;
    if (text == ZR_NULL || length == 0u) {
        return ZR_TRUE;
    }
    if (*used + length + 1u > *capacity) {
        TZrSize next = *capacity == 0u ? 4096u : *capacity * 2u;
        while (next < *used + length + 1u) {
            next *= 2u;
        }
        grown = (TZrChar *)realloc(*buffer, next);
        if (grown == ZR_NULL) {
            return ZR_FALSE;
        }
        *buffer = grown;
        *capacity = next;
    }
    memcpy(*buffer + *used, text, length);
    *used += length;
    (*buffer)[*used] = '\0';
    return ZR_TRUE;
}

void ZrCli_ReplScreen_Blit(const ZrCliReplScreen *screen) {
    TZrUInt32 row;
    TZrUInt32 column;
    EZrCliReplColor last = ZR_CLI_REPL_COLOR_DEFAULT;
    TZrChar *buffer = ZR_NULL;
    TZrSize used = 0u;
    TZrSize capacity = 0u;
    TZrChar cursorMove[32];
    if (screen == ZR_NULL || screen->glyphs == ZR_NULL) {
        return;
    }
    if (!screen_blit_append(&buffer,
                            &used,
                            &capacity,
                            "\x1b[?25l\x1b[H\x1b[48;2;30;33;40m",
                            strlen("\x1b[?25l\x1b[H\x1b[48;2;30;33;40m"))) {
        free(buffer);
        return;
    }
    for (row = 0u; row < screen->rows; row++) {
        int written = snprintf(cursorMove, sizeof(cursorMove), "\x1b[%u;1H", row + 1u);
        if (written > 0) {
            (void)screen_blit_append(&buffer, &used, &capacity, cursorMove, (TZrSize)written);
        }
        last = ZR_CLI_REPL_COLOR_DEFAULT;
        for (column = 0u; column < screen->columns; column++) {
            TZrSize cell = (TZrSize)row * screen->columns + column;
            if (screen->widths[cell] == 0u) {
                continue;
            }
            if ((EZrCliReplColor)screen->colors[cell] != last) {
                const TZrChar *sgr;
                last = (EZrCliReplColor)screen->colors[cell];
                sgr = screen_color_sgr(last);
                (void)screen_blit_append(&buffer, &used, &capacity, sgr, strlen(sgr));
            }
            if (screen->glyphs[cell * 4u] == '\0') {
                (void)screen_blit_append(&buffer, &used, &capacity, " ", 1u);
            } else {
                TZrSize glyphUsed = 0u;
                while (glyphUsed < 4u && screen->glyphs[cell * 4u + glyphUsed] != '\0') {
                    glyphUsed++;
                }
                (void)screen_blit_append(&buffer, &used, &capacity, screen->glyphs + cell * 4u, glyphUsed);
            }
        }
    }
    (void)screen_blit_append(&buffer, &used, &capacity, "\x1b[0m\x1b[?25h", strlen("\x1b[0m\x1b[?25h"));
    if (buffer != ZR_NULL) {
        ZrCli_ReplTerm_Write(buffer);
    }
    free(buffer);
}
