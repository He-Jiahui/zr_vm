#include "zr_vm_parser/diagnostic_render.h"
#include "zr_vm_core/string.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static void read_excerpt(const char *path, int line, char *out, size_t cap) {
    if (!path || path[0] == '<' || line < 1) return;
#ifdef _WIN32
    struct _stat st;
    if (_stat(path,&st) || (st.st_mode & _S_IFMT) != _S_IFREG) return;
#else
    struct stat st;
    if (stat(path,&st) || !S_ISREG(st.st_mode)) return;
#endif
    FILE *f = fopen(path, "rb"); if (!f) return;
    size_t n = 0;
    /* Diagnostics must remain cheap even if a generated file has huge lines. */
    for (size_t i = 0; i < 4u*1024u*1024u; ++i) {
        int c = fgetc(f); if (c == EOF) break;
        if (line == 1) {
            if (c == '\n' || c == '\r' || n+1 == cap) break;
            out[n++] = c == '\t' ? ' ' : (char)c;
        } else if (c == '\n') --line;
    }
    out[n] = 0; fclose(f);
}

void ZrParser_Diagnostic_Render(SZrState *state, EZrLogLevel level, const char *file,
        int line, int column, const char *fallbackCode, const char *message,
        const char *sourceLine, int caretColumn, const SZrStructuredDiagnostic *detail) {
    char excerpt[512] = {0};
    const char *code = detail && detail->code ? ZrCore_String_GetNativeString(detail->code) : fallbackCode;
    const char *severity = level == ZR_LOG_LEVEL_WARNING ? "warning" : level == ZR_LOG_LEVEL_INFO ? "info" : "error";
    ZrCore_Log_Diagnosticf(state, level, ZR_OUTPUT_CHANNEL_STDERR, "%s:%d:%d: %s[%s]: %s\n",
            file ? file : "<unknown>", line, column, severity, code, message ? message : "compilation failed");
    if (!sourceLine) { read_excerpt(file,line,excerpt,sizeof(excerpt)); sourceLine=excerpt; caretColumn=column; }
    if (sourceLine[0]) {
        size_t n=strlen(sourceLine); int pos=caretColumn>1 ? caretColumn-1 : 0;
        if ((size_t)pos > n) pos=(int)n;
        ZrCore_Log_Diagnosticf(state,level,ZR_OUTPUT_CHANNEL_STDERR,"  %s\n  %*s^\n",sourceLine,pos,"");
    }
    if (detail && detail->suggestion) ZrCore_Log_Diagnosticf(state,level,ZR_OUTPUT_CHANNEL_STDERR,"help: %s\n",ZrCore_String_GetNativeString(detail->suggestion));
    if (detail && detail->fixes.isValid) for(TZrSize i=0;i<detail->fixes.length;++i) {
        const SZrStructuredDiagnosticFix *fix=ZrCore_Array_Get((SZrArray*)&detail->fixes,i);
        if (fix && fix->title) ZrCore_Log_Diagnosticf(state,level,ZR_OUTPUT_CHANNEL_STDERR,"help: %s\n",ZrCore_String_GetNativeString(fix->title));
    }
    ZrCore_Log_Diagnosticf(state,level,ZR_OUTPUT_CHANNEL_STDERR,"  docs/wiki/06-reference/error-catalog.md#%s\n",code);
}
