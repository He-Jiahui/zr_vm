#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "commands/source_tools.h"
#include "project/project.h"
#include "zr_vm_common/zr_atomic_file.h"
#include "zr_vm_library/file.h"
#include "zr_vm_parser/formatter.h"
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define make_directory(p) _mkdir(p)
#else
#define make_directory(p) mkdir(p, 0777)
#endif

static int write_new(const char *path, const char *text) {
    FILE *file = fopen(path, "wbx");
    if (!file) return 0;
    int ok = fputs(text, file) >= 0;
    if (fclose(file) != 0) ok = 0;
    if (!ok) remove(path);
    return ok;
}

int ZrCli_NewProject(const char *name) {
    char manifestPath[256], text[512], src[256], mainFile[256], ignore[256];
    if (!*name || strlen(name) > 100 || strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != strlen(name)) {
        fprintf(stderr, "use a project name of 1–100 letters, digits, hyphens or underscores\nsee `zr help new`\n"); return 2;
    }
    snprintf(src, sizeof(src), "%s/src", name);
    snprintf(manifestPath, sizeof(manifestPath), "%s/%s.zrp", name, name);
    snprintf(mainFile, sizeof(mainFile), "%s/src/main.zr", name);
    snprintf(ignore, sizeof(ignore), "%s/.gitignore", name);
    snprintf(text, sizeof(text), "{\n  \"name\": \"%s\",\n  \"source\": \"src\",\n  \"binary\": \"bin\",\n  \"entry\": \"main\"\n}\n", name);
    if (make_directory(name) != 0) { perror(name); return 1; }
    if (make_directory(src) || !write_new(manifestPath, text) || !write_new(mainFile, "println(\"Hello, ZR!\");\n") ||
        !write_new(ignore, ".zrcache/\n.zr/deps/\nbin/\n")) { fprintf(stderr, "could not finish project %s\n", name); return 1; }
    printf("Created %s. Run: zr run %s\n", name, name);
    return 0;
}

int ZrCli_NewPlugin(const char *name) {
    const char *letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    int segment = 1;
    if (!*name || strlen(name)>100 || !strcmp(name,"zr") || !strncmp(name,"zr.",3)) goto invalid;
    for (const char *c=name; *c; ++c) {
        if (strchr(letters,*c)) segment=0;
        else if (!segment && (*c=='_' || (*c>='0' && *c<='9'))) continue;
        else if (!segment && *c=='.') segment=1;
        else goto invalid;
    }
    if (segment) goto invalid;
    if (make_directory(name)!=0) { perror(name); return 1; }
    char path[256],cmake[512];
    snprintf(path,sizeof(path),"%s/CMakeLists.txt",name);
    snprintf(cmake,sizeof(cmake),"cmake_minimum_required(VERSION 3.20)\nproject(zr_plugin C)\nfind_package(ZR CONFIG REQUIRED)\nzr_add_native_module(%s plugin.c)\n",name);
    if (!write_new(path,cmake)) return 1;
    snprintf(path,sizeof(path),"%s/plugin.c",name);
    if (!write_new(path,
        "#include <zr_vm_library/native_binding.h>\n\n"
        "static TZrBool answer(ZrLibCallContext *ctx, SZrTypeValue *result) {\n"
        "    if (!ZrLib_CallContext_CheckArity(ctx, 0, 0)) return ZrLib_CallContext_SetErrorMessage(ctx, \"answer takes no arguments\");\n"
        "    ZrLib_Value_SetInt(ctx->state, result, 42); return ZR_TRUE;\n}\n"
        "static const ZrLibFunctionDescriptor functions[] = {{ .name=\"answer\", .minArgumentCount=0, .maxArgumentCount=0, .callback=answer, .returnTypeName=\"int\" }};\n"
        "static const ZrLibModuleDescriptor module = { .abiVersion=ZR_VM_NATIVE_PLUGIN_ABI_VERSION, .moduleName=ZR_PLUGIN_NAME, .functions=functions, .functionCount=1, .moduleVersion=\"1.0.0\", .minRuntimeAbi=ZR_VM_NATIVE_RUNTIME_ABI_VERSION };\n"
        "#ifdef _WIN32\n__declspec(dllexport)\n#else\n__attribute__((visibility(\"default\")))\n#endif\n"
        "const ZrLibModuleDescriptor *ZrVm_GetNativeModule_v1(void) { return &module; }\n")) return 1;
    snprintf(path,sizeof(path),"%s/.gitignore",name);
    if (!write_new(path,"build/\n.zrcache/\n")) return 1;
    printf("Created native plugin %s. Configure with -DCMAKE_PREFIX_PATH=<ZR installation>.\n",name); return 0;
invalid:
    fprintf(stderr,"expected a dotted module name outside the reserved zr namespace\nsee `zr help new`\n"); return 2;
}

typedef struct LintOutput {
    const char *path;
    const char *text;
    size_t cursor, line, column;
    int found;
} LintOutput;

static void report_issue(void *user, const char *code, const char *message, TZrSize start, TZrSize end,
                         const char *replacement, TZrSize length) {
    LintOutput *out = user;
    (void)end; (void)replacement; (void)length;
    /* A line-length finding may precede the indentation finding for that line. */
    while (out->cursor > start) { --out->cursor; --out->column; }
    while (out->cursor < start) {
        if (out->text[out->cursor++] == '\n') { ++out->line; out->column = 1; }
        else ++out->column;
    }
    fprintf(stderr, "%s:%zu:%zu: warning[%s]: %s\n", out->path, out->line, out->column, code, message);
    out->found = 1;
}

static int lint_file(const char *path, const SZrLintConfig *override, int fix, int formatOnly) {
    char *source = NULL;
    TZrSize length = 0, outputLength = 0;
    char resolved[ZR_LIBRARY_MAX_PATH_LENGTH];
    SZrLintConfig config;
    if (override) {
        config = *override;
    } else {
        const char *error = ZrLint_LoadConfig(path, NULL, &config, resolved);
        if (error) {
            fprintf(stderr, "%s: %s\n", *resolved ? resolved : path, error);
            return 1;
        }
        if (formatOnly && !*resolved) {
            config.insertFinalNewline = ZR_FALSE;
            config.spaceAroundAssignment = ZR_FALSE;
            config.spaceAfterComma = ZR_FALSE;
        }
    }
    if (!ZrCli_Project_ReadTextFile(path, &source, &length)) { fprintf(stderr, "cannot read %s\n", path); return 1; }
    LintOutput out = {path, source, 0, 1, 1, 0};
    char *formatted = !memchr(source, 0, length) ? ZrParser_LintSegment(source, length, 0, length, config,
            &outputLength, fix ? NULL : report_issue, &out) : NULL;
    int ok = formatted != NULL;
    if (ok && fix && (outputLength != length || memcmp(source, formatted, length) != 0)) {
        ZrAtomicFile out;
#ifndef _WIN32
        struct stat original;
        ok = lstat(path, &original) == 0 && S_ISREG(original.st_mode) && access(path, W_OK) == 0;
#endif
        FILE *file = ok ? ZrAtomicFile_Open(&out, path) : NULL;
#ifndef _WIN32
        if (file) ok = fchmod(fileno(file), original.st_mode & 0777) == 0;
#endif
        ok = file && ZrAtomicFile_Finish(&out, ok && fwrite(formatted, 1, outputLength, file) == outputLength);
    }
    if (ok && fix && !formatOnly && config.maxLineLength) {
        out.text = formatted;
        TZrSize ignored;
        char *checked = ZrParser_LintSegment(formatted, outputLength, 0, outputLength, config,
                                              &ignored, report_issue, &out);
        ok = checked != NULL;
        free(checked);
    }
    if (!ok) fprintf(stderr, "could not format %s\n", path);
    free(source); free(formatted); return ok && !out.found ? 0 : 1;
}

static int is_source(const char *path) {
    const char *suffix = strrchr(path, '.');
    return suffix && !strcmp(suffix, ".zr");
}

int ZrCli_FormatFile(const char *path) {
    if (!is_source(path)) { fprintf(stderr, "expected a .zr file\nsee `zr help fmt`\n"); return 2; }
    return lint_file(path, NULL, 1, 1);
}

static int is_link(const char *path) {
#ifdef _WIN32
    return (GetFileAttributesA(path) & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    struct stat info;
    return lstat(path, &info) != 0 || S_ISLNK(info.st_mode);
#endif
}

static int lint_directory(const char *path, const SZrLintConfig *override, int fix) {
    SZrLibrary_File_List list = {0};
    if (!ZrLibrary_File_ListDirectory((char *)path, ZR_FALSE, &list)) {
        fprintf(stderr, "cannot list %s\n", path);
        return 1;
    }
    int failed = 0;
    for (size_t i = 0; i < list.count; ++i) {
        SZrLibrary_File_ListEntry *entry = &list.entries[i];
        if (is_link(entry->path)) continue;
        if (entry->existence == ZR_LIBRARY_FILE_IS_DIRECTORY) {
            const char *name = entry->path + strlen(entry->path);
            while (name > entry->path && name[-1] != '/' && name[-1] != '\\') --name;
            if (*name == '.' || !strcmp(name, "node_modules") || !strcmp(name, "build") || !strcmp(name, "bin")) continue;
            failed |= lint_directory(entry->path, override, fix);
        } else if (entry->existence == ZR_LIBRARY_FILE_IS_FILE && is_source(entry->path)) {
            failed |= lint_file(entry->path, override, fix, 0);
        }
    }
    ZrLibrary_File_List_Free(&list);
    return failed;
}

int ZrCli_Lint(const char *path, const char *configPath, int fix) {
    EZrLibrary_File_Exist kind = ZrLibrary_File_Exist((char *)path);
    if (kind == ZR_LIBRARY_FILE_NOT_EXIST || is_link(path)) {
        fprintf(stderr, "missing or linked lint input: %s\n", path);
        return 1;
    }
    SZrLintConfig config;
    if (configPath) {
        char resolved[ZR_LIBRARY_MAX_PATH_LENGTH];
        const char *error = ZrLint_LoadConfig(path, configPath, &config, resolved);
        if (error) {
            fprintf(stderr, "%s: %s\n", configPath, error);
            return 1;
        }
    }
    if (kind == ZR_LIBRARY_FILE_IS_DIRECTORY) return lint_directory(path, configPath ? &config : NULL, fix);
    if (kind != ZR_LIBRARY_FILE_IS_FILE || !is_source(path)) {
        fprintf(stderr, "expected a .zr file or directory\nsee `zr help lint`\n");
        return 2;
    }
    return lint_file(path, configPath ? &config : NULL, fix, 0);
}
