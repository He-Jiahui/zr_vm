#include "zr_vm_library/lint_config.h"
#include "zr_vm_library/file.h"
#include "cJSON/cJSON.h"
#include <stdlib.h>
#include <string.h>

/* cJSON accepts non-JSON number spellings, control bytes and embedded NULs.
 * Only flat scalar settings are supported; reject nesting before parsing. */
static int valid_tokens(const char *text) {
    int depth = 0;
    for (const char *p = text; *p; ++p) {
        if (*p == '"') {
            while (*++p != '"') {
                if ((unsigned char)*p < 32) return 0;
                if (*p == '\\') {
                    if (!*++p) return 0;
                    if (*p == 'u') {
                        if (strspn(p + 1, "0123456789abcdefABCDEF") < 4 || !strncmp(p + 1, "0000", 4)) return 0;
                        p += 4;
                    }
                }
            }
        } else if (*p == '{') {
            if (++depth > 1) return 0;
        } else if (*p == '}') {
            if (--depth < 0) return 0;
        } else if (*p == '[' || ((unsigned char)*p < 32 && !strchr("\r\n\t", *p))) {
            return 0;
        } else if (*p == '-' || (*p >= '0' && *p <= '9')) {
            if (*p == '-') ++p;
            if (*p < '0' || *p > '9') return 0;
            p += *p == '0' ? 1 : strspn(p, "0123456789");
            if (*p == '.') {
                if (!strspn(++p, "0123456789")) return 0;
                p += strspn(p, "0123456789");
            }
            if (*p == 'e' || *p == 'E') {
                ++p;
                if (*p == '+' || *p == '-') ++p;
                if (!strspn(p, "0123456789")) return 0;
                p += strspn(p, "0123456789");
            }
            if (*p && !strchr(" \r\n\t,}", *p)) return 0;
            --p;
        }
    }
    return depth == 0;
}

static const char *read_settings(const cJSON *root, SZrLintConfig *config) {
    if (!cJSON_IsObject(root)) return "expected a JSON object";
    const cJSON *item;
    cJSON_ArrayForEach(item, root) {
        const char *key = item->string;
        if (cJSON_GetObjectItemCaseSensitive(root, key) != item) return "duplicate .zrlint setting";
        if (!strcmp(key, "tabSize")) {
            if (!cJSON_IsNumber(item) || item->valuedouble != item->valueint || item->valueint < 1 ||
                item->valueint > 32) return "tabSize must be an integer from 1 to 32";
            config->tabSize = item->valueint;
        } else if (!strcmp(key, "maxLineLength")) {
            if (!cJSON_IsNumber(item) || item->valuedouble != item->valueint || item->valueint < 0 ||
                item->valueint > 10000) return "maxLineLength must be an integer from 0 to 10000";
            config->maxLineLength = item->valueint;
        } else {
            TZrBool *option;
            if (!strcmp(key, "insertSpaces")) option = &config->insertSpaces;
            else if (!strcmp(key, "trimTrailingWhitespace")) option = &config->trimTrailingWhitespace;
            else if (!strcmp(key, "insertFinalNewline")) option = &config->insertFinalNewline;
            else if (!strcmp(key, "spaceAfterComma")) option = &config->spaceAfterComma;
            else if (!strcmp(key, "spaceAroundAssignment")) option = &config->spaceAroundAssignment;
            else return "unknown .zrlint setting";
            if (!cJSON_IsBool(item)) return "expected a boolean .zrlint setting";
            *option = cJSON_IsTrue(item) ? ZR_TRUE : ZR_FALSE;
        }
    }
    return NULL;
}

const char *ZrLint_ParseConfig(const char *json, TZrSize size, SZrLintConfig *config) {
    if (size > ZR_LINT_CONFIG_LIMIT) return ".zrlint exceeds 64 KiB";
    if (!json || !config || memchr(json, 0, size)) return "invalid .zrlint JSON";
    char *text = malloc(size + 1);
    if (!text) return "out of memory reading .zrlint";
    memcpy(text, json, size);
    text[size] = 0;
    cJSON *root = valid_tokens(text) ? cJSON_ParseWithOpts(text, NULL, 1) : NULL;
    free(text);
    SZrLintConfig settings = ZR_LINT_DEFAULTS;
    const char *error = root ? read_settings(root, &settings) : "invalid .zrlint JSON";
    cJSON_Delete(root);
    if (!error) *config = settings;
    return error;
}

const char *ZrLint_LoadConfig(const char *source, const char *explicitPath, SZrLintConfig *config, char *resolved) {
    char directory[ZR_LIBRARY_MAX_PATH_LENGTH], parent[ZR_LIBRARY_MAX_PATH_LENGTH];
    *config = (SZrLintConfig)ZR_LINT_DEFAULTS;
    resolved[0] = 0;
    if (explicitPath) {
        const char *suffix = strrchr(explicitPath, '.');
        if (!suffix || strcmp(suffix, ".zrlint")) return "expected a .zrlint configuration file";
        if (!ZrLibrary_File_NormalizePath((char *)explicitPath, resolved, ZR_LIBRARY_MAX_PATH_LENGTH))
            return "invalid .zrlint path";
    } else {
        if (!ZrLibrary_File_GetDirectory((char *)source, directory)) return "invalid source path";
        while (*directory) {
            ZrLibrary_File_PathJoin(directory, ".zrlint", resolved);
            if (!*resolved) return ".zrlint path too long";
            if (ZrLibrary_File_Exist(resolved) != ZR_LIBRARY_FILE_NOT_EXIST) break;
            resolved[0] = 0;
            if (!ZrLibrary_File_GetDirectory(directory, parent) || !strcmp(parent, directory)) break;
            strcpy(directory, parent);
        }
        if (!*resolved) return NULL;
    }
    if (ZrLibrary_File_Exist(resolved) != ZR_LIBRARY_FILE_IS_FILE) return "expected a regular .zrlint file";
    FILE *file = fopen(resolved, "rb");
    if (!file) return "cannot open .zrlint";
    char *bytes = malloc(ZR_LINT_CONFIG_LIMIT + 1);
    size_t size = bytes ? fread(bytes, 1, ZR_LINT_CONFIG_LIMIT + 1, file) : 0;
    const char *error = !bytes || ferror(file) ? "cannot read .zrlint" : ZrLint_ParseConfig(bytes, size, config);
    fclose(file);
    free(bytes);
    return error;
}
