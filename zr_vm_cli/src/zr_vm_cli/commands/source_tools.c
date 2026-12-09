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

int ZrCli_FormatFile(const char *path) {
    char *source = NULL;
    size_t n = strlen(path);
    TZrSize length = 0, outputLength = 0;
    if (n < 3 || strcmp(path + n - 3, ".zr")) { fprintf(stderr, "expected a .zr file\nsee `zr help fmt`\n"); return 2; }
    if (!ZrCli_Project_ReadTextFile(path, &source, &length)) { fprintf(stderr, "cannot read %s\n", path); return 1; }
    char *formatted = ZrParser_FormatSegment(source, length, 0, length, (SZrFormatOptions){4, ZR_TRUE}, &outputLength);
    int ok = formatted != NULL;
    if (ok && (outputLength != length || memcmp(source, formatted, length) != 0)) {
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
    if (!ok) fprintf(stderr, "could not format %s\n", path);
    free(source); free(formatted); return ok ? 0 : 1;
}
