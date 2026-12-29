#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "repl/repl_search.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#include <winhttp.h>
#endif

static void search_url_encode(const TZrChar *input, TZrChar *output, TZrSize outputSize) {
    static const TZrChar hex[] = "0123456789ABCDEF";
    TZrSize used = 0u;
    if (input == ZR_NULL || output == ZR_NULL || outputSize == 0u) {
        return;
    }
    while (*input != '\0' && used + 4u < outputSize) {
        unsigned char ch = (unsigned char)*input++;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' ||
            ch == '_' || ch == '.' || ch == '~') {
            output[used++] = (TZrChar)ch;
        } else if (ch == ' ') {
            output[used++] = '+';
        } else {
            output[used++] = '%';
            output[used++] = hex[ch >> 4];
            output[used++] = hex[ch & 0x0F];
        }
    }
    output[used] = '\0';
}

static void search_append(TZrChar *outText, TZrSize outSize, TZrSize *used, const TZrChar *text) {
    TZrSize length;
    if (outText == ZR_NULL || text == ZR_NULL || used == ZR_NULL || *used + 1u >= outSize) {
        return;
    }
    length = strlen(text);
    if (*used + length >= outSize) {
        length = outSize - *used - 1u;
    }
    memcpy(outText + *used, text, length);
    *used += length;
    outText[*used] = '\0';
}

static TZrBool search_parse_json_string(const TZrChar **cursor, TZrChar *out, TZrSize outSize) {
    const TZrChar *text;
    TZrSize used = 0u;
    if (cursor == ZR_NULL || *cursor == ZR_NULL || out == ZR_NULL || outSize == 0u) {
        return ZR_FALSE;
    }
    text = *cursor;
    while (*text == ' ' || *text == '\n' || *text == '\r' || *text == '\t') {
        text++;
    }
    if (*text != '"') {
        return ZR_FALSE;
    }
    text++;
    while (*text != '\0' && *text != '"') {
        TZrChar decoded = *text;
        if (*text == '\\' && text[1] != '\0') {
            text++;
            if (*text == 'n') {
                decoded = '\n';
            } else if (*text == 't') {
                decoded = '\t';
            } else if (*text == 'r') {
                decoded = '\r';
            } else {
                decoded = *text;
            }
        }
        if (used + 1u < outSize) {
            out[used++] = decoded;
        }
        text++;
    }
    if (*text != '"') {
        return ZR_FALSE;
    }
    out[used] = '\0';
    *cursor = text + 1;
    return ZR_TRUE;
}

static TZrBool search_already_listed(const TZrChar *outText, const TZrChar *value) {
    return (TZrBool)(outText != ZR_NULL && value != ZR_NULL && strstr(outText, value) != ZR_NULL);
}

static void search_take_key(const TZrChar *json,
                            const TZrChar *key,
                            TZrChar *outText,
                            TZrSize outSize,
                            TZrSize *used,
                            TZrSize *found) {
    TZrChar pattern[64];
    const TZrChar *cursor;
    TZrChar value[384];
    if (json == ZR_NULL || key == ZR_NULL || found == ZR_NULL || *found >= 12u) {
        return;
    }
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    cursor = json;
    while (*found < 12u && (cursor = strstr(cursor, pattern)) != ZR_NULL) {
        const TZrChar *valueCursor;
        cursor += strlen(pattern);
        valueCursor = cursor;
        while (*valueCursor == ' ' || *valueCursor == '\n' || *valueCursor == '\r' || *valueCursor == '\t') {
            valueCursor++;
        }
        if (*valueCursor != ':') {
            continue;
        }
        valueCursor++;
        if (!search_parse_json_string(&valueCursor, value, sizeof(value)) || value[0] == '\0') {
            cursor = valueCursor;
            continue;
        }
        if (!search_already_listed(outText, value)) {
            search_append(outText, outSize, used, "  - ");
            search_append(outText, outSize, used, value);
            search_append(outText, outSize, used, "\n");
            (*found)++;
        }
        cursor = valueCursor;
    }
}

static void search_extract_results(const TZrChar *json, TZrChar *outText, TZrSize outSize) {
    TZrSize used = 0u;
    TZrSize found = 0u;
    TZrSize index = 0u;

    outText[0] = '\0';
    search_append(outText, outSize, &used, "search results:\n");
    if (json == ZR_NULL) {
        return;
    }
    while (json[index] == ' ' || json[index] == '\n' || json[index] == '\r' || json[index] == '\t') {
        index++;
    }
    if (json[index] != '{' && json[index] != '[') {
        search_append(outText, outSize, &used, "  (search endpoint returned a non-JSON response)\n");
        return;
    }
    search_take_key(json, "Heading", outText, outSize, &used, &found);
    search_take_key(json, "AbstractText", outText, outSize, &used, &found);
    search_take_key(json, "AbstractURL", outText, outSize, &used, &found);
    search_take_key(json, "Answer", outText, outSize, &used, &found);
    search_take_key(json, "Definition", outText, outSize, &used, &found);
    search_take_key(json, "DefinitionURL", outText, outSize, &used, &found);
    search_take_key(json, "Text", outText, outSize, &used, &found);
    search_take_key(json, "FirstURL", outText, outSize, &used, &found);
    if (found == 0u) {
        search_append(outText, outSize, &used, "  (no parsed hits)\n");
    }
}

static TZrBool search_store_body(TZrChar **body, TZrSize *bodyLength, TZrSize *bodyCapacity, const TZrChar *chunk, TZrSize chunkLength) {
    TZrChar *grown;
    if (*bodyLength + chunkLength + 1u > *bodyCapacity) {
        TZrSize next = *bodyCapacity == 0u ? 4096u : *bodyCapacity * 2u;
        while (next < *bodyLength + chunkLength + 1u) {
            next *= 2u;
        }
        grown = (TZrChar *)realloc(*body, next);
        if (grown == ZR_NULL) {
            return ZR_FALSE;
        }
        *body = grown;
        *bodyCapacity = next;
    }
    memcpy(*body + *bodyLength, chunk, chunkLength);
    *bodyLength += chunkLength;
    (*body)[*bodyLength] = '\0';
    return ZR_TRUE;
}

TZrBool ZrCli_ReplSearch_Query(const TZrChar *query, TZrChar *outText, TZrSize outSize) {
    TZrChar encoded[512];
    TZrChar path[640];
    if (query == ZR_NULL || query[0] == '\0' || outText == ZR_NULL || outSize == 0u) {
        return ZR_FALSE;
    }
    outText[0] = '\0';
    search_url_encode(query, encoded, sizeof(encoded));
    snprintf(path, sizeof(path), "/?q=%s&format=json&no_html=1&skip_disambig=1", encoded);

#if defined(_WIN32)
    {
        HINTERNET session = ZR_NULL;
        HINTERNET connect = ZR_NULL;
        HINTERNET request = ZR_NULL;
        wchar_t widePath[640];
        TZrChar *body = ZR_NULL;
        TZrSize bodyLength = 0u;
        TZrSize bodyCapacity = 0u;
        DWORD available = 0;
        TZrBool ok = ZR_FALSE;
        int converted = MultiByteToWideChar(CP_UTF8, 0, path, -1, widePath, 640);
        if (converted <= 0) {
            snprintf(outText, outSize, "search failed: cannot encode query\n");
            return ZR_FALSE;
        }
        session = WinHttpOpen(L"zr_vm_cli/1.0 (ZR language REPL; +https://github.com/He-Jiahui/zr_vm)",
                              WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (session == ZR_NULL) {
            snprintf(outText, outSize, "search failed: WinHttpOpen\n");
            return ZR_FALSE;
        }
        (void)WinHttpSetTimeouts(session, 5000, 5000, 8000, 8000);
        connect = WinHttpConnect(session, L"api.duckduckgo.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
        if (connect != ZR_NULL) {
            request = WinHttpOpenRequest(connect, L"GET", widePath, ZR_NULL, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        }
        if (request != ZR_NULL &&
            WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(request, ZR_NULL)) {
            for (;;) {
                DWORD readCount = 0;
                TZrChar chunk[2048];
                if (!WinHttpQueryDataAvailable(request, &available) || available == 0) {
                    break;
                }
                if (available > sizeof(chunk)) {
                    available = sizeof(chunk);
                }
                if (!WinHttpReadData(request, chunk, available, &readCount) || readCount == 0) {
                    break;
                }
                if (!search_store_body(&body, &bodyLength, &bodyCapacity, chunk, readCount) ||
                    bodyLength > 256u * 1024u) {
                    break;
                }
            }
            if (body != ZR_NULL) {
                search_extract_results(body, outText, outSize);
                ok = ZR_TRUE;
            }
        }
        if (!ok) {
            snprintf(outText, outSize, "search failed: network or TLS error\n");
        }
        free(body);
        if (request != ZR_NULL) {
            WinHttpCloseHandle(request);
        }
        if (connect != ZR_NULL) {
            WinHttpCloseHandle(connect);
        }
        WinHttpCloseHandle(session);
        return ok;
    }
#else
    {
        TZrChar command[768];
        TZrChar *body = ZR_NULL;
        TZrSize bodyLength = 0u;
        TZrSize bodyCapacity = 0u;
        FILE *pipe;
        snprintf(command,
                 sizeof(command),
                 "curl -fsSL --max-time 8 \"https://api.duckduckgo.com%s\"",
                 path);
        pipe = popen(command, "r");
        if (pipe == ZR_NULL) {
            snprintf(outText, outSize, "search failed: curl is unavailable\n");
            return ZR_FALSE;
        }
        for (;;) {
            TZrChar chunk[2048];
            TZrSize nread = fread(chunk, 1u, sizeof(chunk), pipe);
            if (nread == 0u) {
                break;
            }
            if (!search_store_body(&body, &bodyLength, &bodyCapacity, chunk, nread) || bodyLength > 256u * 1024u) {
                break;
            }
        }
        (void)pclose(pipe);
        if (body == ZR_NULL) {
            snprintf(outText, outSize, "search failed: empty response\n");
            return ZR_FALSE;
        }
        search_extract_results(body, outText, outSize);
        free(body);
        return ZR_TRUE;
    }
#endif
}
