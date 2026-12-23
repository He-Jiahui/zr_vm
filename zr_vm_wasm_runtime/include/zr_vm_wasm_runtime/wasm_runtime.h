#ifndef ZR_VM_WASM_RUNTIME_H
#define ZR_VM_WASM_RUNTIME_H

#include <stddef.h>

/* Host-neutral entry points for the standalone browser runtime. The same source
 * is compiled natively by the tests, so both sides report results identically. */

/** @brief Pointer width of this build, in bytes (4 for wasm32). */
int ZrWasmRuntime_PointerBytes(void);

/** @brief Compile one source text into a .zro for this build's pointer width.
 * @param moduleName Name recorded in the artifact and shown in stack traces.
 * @return 1 on success. Compiler diagnostics go to stderr. */
int ZrWasmRuntime_Compile(const char *source, const char *moduleName, const char *artifactPath);

/** @brief Load a .zro from memory into a fresh VM without a compiler and run its entry.
 * @return A JSON object the caller releases with ZrWasmRuntime_FreeText, or NULL
 * when out of memory. Fields:
 * - status: "ok", "throw" or "load_error"
 * - type, value: the returned value; integers are strings, so 64-bit values survive JavaScript
 * - error: the unhandled exception text, including its stack trace
 * - collections: completed GC cycles; managedBytes: heap left when the entry finished */
char *ZrWasmRuntime_RunArtifact(const unsigned char *bytes, size_t length, const char *moduleName);

void ZrWasmRuntime_FreeText(char *text);

#endif
