#ifndef ZR_VM_LIBRARY_LINT_CONFIG_H
#define ZR_VM_LIBRARY_LINT_CONFIG_H

#include "zr_vm_library/conf.h"

typedef struct SZrLintConfig {
    TZrInt32 tabSize;
    TZrBool insertSpaces;
    TZrBool trimTrailingWhitespace;
    TZrBool insertFinalNewline;
    TZrInt32 maxLineLength;
    TZrBool spaceAfterComma;
    TZrBool spaceAroundAssignment;
} SZrLintConfig;

#define ZR_LINT_DEFAULTS {4, ZR_TRUE, ZR_TRUE, ZR_TRUE, 0, ZR_TRUE, ZR_TRUE}
#define ZR_LINT_CONFIG_LIMIT 65536U

/* Return NULL on success or a static error message. Parse always starts from defaults. */
ZR_LIBRARY_API const char *ZrLint_ParseConfig(const char *json, TZrSize size, SZrLintConfig *config);
/* Nearest .zrlint wins. resolved (ZR_LIBRARY_MAX_PATH_LENGTH bytes) is empty if absent. */
ZR_LIBRARY_API const char *ZrLint_LoadConfig(const char *source, const char *explicitPath,
                                            SZrLintConfig *config, char *resolved);

#endif
