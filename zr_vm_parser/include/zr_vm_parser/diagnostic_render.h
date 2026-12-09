#ifndef ZR_PARSER_DIAGNOSTIC_RENDER_H
#define ZR_PARSER_DIAGNOSTIC_RENDER_H
#include "zr_vm_parser/diagnostic_builder.h"
#include "zr_vm_core/log.h"
/* Rendering borrows all inputs. sourceLine may be a cropped in-memory excerpt;
 * when absent an ordinary file is consulted, never required for diagnostics. */
ZR_PARSER_API void ZrParser_Diagnostic_Render(SZrState *state, EZrLogLevel level, const char *file,
        int line, int column, const char *fallbackCode, const char *message,
        const char *sourceLine, int caretColumn, const SZrStructuredDiagnostic *detail);
#endif
