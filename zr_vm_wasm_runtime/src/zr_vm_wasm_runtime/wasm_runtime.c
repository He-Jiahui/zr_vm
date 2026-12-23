#include "zr_vm_wasm_runtime/wasm_runtime.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zr_vm_core/closure.h"
#include "zr_vm_core/conversion.h"
#include "zr_vm_core/exception.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/global.h"
#include "zr_vm_core/io.h"
#include "zr_vm_core/module.h"
#include "zr_vm_core/reflection.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"
#include "zr_vm_parser/compiler.h"
#include "zr_vm_parser/writer.h"

#define ZR_WASM_RUNTIME_HASH_SEED 0x1234567890ABCDEFULL

typedef struct SZrWasmText {
    char *data;
    size_t length;
    size_t capacity;
    int failed;
} SZrWasmText;

typedef struct SZrWasmInput {
    const unsigned char *bytes;
    size_t length;
    int consumed;
} SZrWasmInput;

typedef struct SZrWasmRun {
    SZrIoSource *source;
    const char *moduleName;
    SZrFunction *function;
    TZrBool functionIgnored;
    TZrBool completed;
    const char *type;
    SZrWasmText value;
    SZrWasmText error;
} SZrWasmRun;

static void text_append(SZrWasmText *text, const char *bytes, size_t length) {
    if (text->failed) return;
    if (length >= text->capacity - text->length) {
        size_t capacity = text->capacity == 0u ? 128u : text->capacity;
        char *grown;
        while (capacity - text->length <= length) capacity *= 2u;
        grown = (char *)realloc(text->data, capacity);
        if (grown == NULL) {
            text->failed = 1;
            return;
        }
        text->data = grown;
        text->capacity = capacity;
    }
    memcpy(text->data + text->length, bytes, length);
    text->length += length;
    text->data[text->length] = '\0';
}

static void text_append_string(SZrWasmText *text, const char *value) {
    text_append(text, value, strlen(value));
}

/* Append a quoted JSON string; UTF-8 bytes pass through unchanged. */
static void text_append_json(SZrWasmText *text, const char *value) {
    text_append(text, "\"", 1u);
    for (const char *cursor = value; *cursor != '\0'; ++cursor) {
        unsigned char byte = (unsigned char)*cursor;
        char escaped[8];
        if (byte == '"' || byte == '\\') {
            escaped[0] = '\\';
            escaped[1] = (char)byte;
            text_append(text, escaped, 2u);
        } else if (byte < 0x20u) {
            snprintf(escaped, sizeof(escaped), "\\u%04x", (unsigned)byte);
            text_append(text, escaped, 6u);
        } else {
            text_append(text, cursor, 1u);
        }
    }
    text_append(text, "\"", 1u);
}

static TZrPtr runtime_allocator(TZrPtr userData, TZrPtr pointer, TZrSize originalSize, TZrSize newSize, TZrInt64 flag) {
    ZR_UNUSED_PARAMETER(userData);
    ZR_UNUSED_PARAMETER(originalSize);
    ZR_UNUSED_PARAMETER(flag);
    /* Same low-address guard as ZrLibrary_CommonState_BuiltinAllocator. */
    if ((uintptr_t)pointer < (uintptr_t)ZR_RUNTIME_INVALID_POINTER_GUARD_LOW_BOUND) pointer = ZR_NULL;
    if (newSize == 0u) {
        free(pointer);
        return ZR_NULL;
    }
    return realloc(pointer, newSize);
}

static SZrState *runtime_state_new(void) {
    SZrCallbackGlobal callbacks = {0};
    SZrGlobalState *global =
            ZrCore_GlobalState_New(runtime_allocator, ZR_NULL, ZR_WASM_RUNTIME_HASH_SEED, &callbacks);
    if (global == ZR_NULL) return ZR_NULL;
    if (global->mainThreadState == ZR_NULL) {
        ZrCore_GlobalState_Free(global);
        return ZR_NULL;
    }
    ZrCore_GlobalState_InitRegistry(global->mainThreadState, global);
    return global->mainThreadState;
}

static TZrBytePtr input_read(SZrState *state, TZrPtr argument, TZrSize *size) {
    SZrWasmInput *input = (SZrWasmInput *)argument;
    ZR_UNUSED_PARAMETER(state);
    if (input->consumed) {
        *size = 0u;
        return ZR_NULL;
    }
    input->consumed = 1;
    *size = input->length;
    return (TZrBytePtr)input->bytes;
}

/* Rebuild the entry and its prototypes the way the CLI does before running it. */
static void run_load_body(SZrState *state, TZrPtr argument) {
    SZrWasmRun *run = (SZrWasmRun *)argument;
    SZrObjectModule *module;
    SZrString *path;

    run->function = ZrCore_Io_LoadEntryFunctionToRuntime(state, run->source);
    if (run->function == ZR_NULL) return;
    run->functionIgnored =
            ZrCore_GarbageCollector_IgnoreObject(state, ZR_CAST_RAW_OBJECT_AS_SUPER(run->function));
    module = ZrCore_Module_Create(state);
    if (module == ZR_NULL) return;
    path = ZrCore_String_CreateFromNative(state, (TZrNativeString)run->moduleName);
    ZrCore_Module_SetInfo(state, module, ZR_NULL, ZrCore_Module_CalculatePathHash(state, path), path);
    ZrCore_Reflection_AttachModuleRuntimeMetadata(state, module, run->function);
    ZrCore_Module_CreatePrototypesFromConstants(state, module, run->function);
    run->completed = ZR_TRUE;
}

/* Copy the result out before anything else can move or collect it. */
static void run_store_result(SZrState *state, SZrWasmRun *run, const SZrTypeValue *value) {
    char number[64];
    ZR_UNUSED_PARAMETER(state);
    if (ZR_VALUE_IS_TYPE_NULL(value->type)) {
        run->type = "null";
    } else if (ZR_VALUE_IS_TYPE_BOOL(value->type)) {
        run->type = "bool";
        text_append_string(&run->value, value->value.nativeObject.nativeBool ? "true" : "false");
    } else if (ZR_VALUE_IS_TYPE_SIGNED_INT(value->type)) {
        run->type = "int";
        snprintf(number, sizeof(number), "%lld", (long long)value->value.nativeObject.nativeInt64);
        text_append_string(&run->value, number);
    } else if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(value->type)) {
        run->type = "uint";
        snprintf(number, sizeof(number), "%llu", (unsigned long long)value->value.nativeObject.nativeUInt64);
        text_append_string(&run->value, number);
    } else if (ZR_VALUE_IS_TYPE_FLOAT(value->type)) {
        run->type = "float";
        snprintf(number, sizeof(number), "%.17g", (double)value->value.nativeObject.nativeDouble);
        text_append_string(&run->value, number);
    } else if (ZR_VALUE_IS_TYPE_STRING(value->type)) {
        run->type = "string";
        text_append_string(&run->value,
                           ZrCore_String_GetNativeString(ZR_CAST_STRING(state, value->value.object)));
    } else {
        run->type = "other";
    }
}

static void run_execute_body(SZrState *state, TZrPtr argument) {
    SZrWasmRun *run = (SZrWasmRun *)argument;
    TZrStackValuePointer base = state->stackTop.valuePointer;
    SZrFunctionStackAnchor anchor;
    SZrTypeValue *closure;

    base = ZrCore_Function_CheckStackAndAnchor(state, run->function->stackSize + 1, base, base, &anchor);
    ZrCore_Closure_PushToStack(state, run->function, ZR_NULL, base, state->stackTop.valuePointer);
    closure = ZrCore_Stack_GetValue(state->stackTop.valuePointer);
    if (closure == ZR_NULL || closure->value.object == ZR_NULL) return;
    closure->type = ZR_VALUE_TYPE_CLOSURE;
    closure->isGarbageCollectable = ZR_TRUE;
    closure->isNative = ZR_FALSE;
    state->stackTop.valuePointer++;

    base = ZrCore_Function_CallAndRestoreAnchor(state, &anchor, 1);
    if (state->threadStatus != ZR_THREAD_STATUS_FINE || base == ZR_NULL) return;
    run_store_result(state, run, ZrCore_Stack_GetValue(base));
    run->completed = ZR_TRUE;
}

static void run_store_error(SZrState *state, SZrWasmRun *run, EZrThreadStatus status) {
    char buffer[256];
    size_t count;
    FILE *stream;

    if (status == ZR_THREAD_STATUS_FINE) status = state->threadStatus;
    if (status == ZR_THREAD_STATUS_FINE) status = ZR_THREAD_STATUS_RUNTIME_ERROR;
    if (!state->hasCurrentException) (void)ZrCore_Exception_NormalizeStatus(state, status);
    stream = state->hasCurrentException ? tmpfile() : NULL;
    if (stream == NULL) {
        snprintf(buffer, sizeof(buffer), "VM stopped with thread status %d", (int)status);
        text_append_string(&run->error, buffer);
        return;
    }
    ZrCore_Exception_PrintUnhandled(state, &state->currentException, stream);
    rewind(stream);
    while ((count = fread(buffer, 1u, sizeof(buffer), stream)) > 0u) text_append(&run->error, buffer, count);
    fclose(stream);
}

static char *run_to_json(SZrWasmRun *run, const char *status, const SZrGarbageCollectorStatsSnapshot *gc) {
    SZrWasmText json = {0};
    char counters[128];

    text_append_string(&json, "{\"status\":");
    text_append_json(&json, status);
    text_append_string(&json, ",\"type\":");
    text_append_json(&json, run->type);
    text_append_string(&json, ",\"value\":");
    text_append_json(&json, run->value.data != NULL ? run->value.data : "");
    text_append_string(&json, ",\"error\":");
    text_append_json(&json, run->error.data != NULL ? run->error.data : "");
    snprintf(counters, sizeof(counters), ",\"collections\":%llu,\"managedBytes\":%llu}",
             (unsigned long long)(gc->minorCollectionCount + gc->majorCollectionCount + gc->fullCollectionCount),
             (unsigned long long)gc->managedMemoryBytes);
    text_append_string(&json, counters);
    if (json.failed || run->value.failed || run->error.failed) {
        free(json.data);
        json.data = NULL;
    }
    return json.data;
}

int ZrWasmRuntime_PointerBytes(void) {
    return (int)sizeof(void *);
}

int ZrWasmRuntime_Compile(const char *source, const char *moduleName, const char *artifactPath) {
    SZrBinaryWriterOptions options = {0};
    SZrState *state;
    SZrFunction *function;
    TZrBool written = ZR_FALSE;

    if (source == NULL || moduleName == NULL || artifactPath == NULL) return 0;
    state = runtime_state_new();
    if (state == ZR_NULL) return 0;
    function = ZrParser_Source_Compile(state, source, strlen(source),
                                       ZrCore_String_CreateFromNative(state, (TZrNativeString)moduleName));
    if (function != ZR_NULL) {
        options.moduleName = moduleName;
        written = ZrParser_Writer_WriteBinaryFileWithOptions(state, function, artifactPath, &options);
        ZrCore_Function_Free(state, function);
    }
    ZrCore_GlobalState_Free(state->global);
    return written ? 1 : 0;
}

char *ZrWasmRuntime_RunArtifact(const unsigned char *bytes, size_t length, const char *moduleName) {
    SZrGarbageCollectorStatsSnapshot gc = {0};
    SZrWasmInput input = {bytes, length, 0};
    SZrWasmRun run = {0};
    const char *outcome = "load_error";
    SZrState *state;
    SZrIo io;
    EZrThreadStatus status;
    char *json;

    if (bytes == NULL || moduleName == NULL) return NULL;
    state = runtime_state_new();
    if (state == ZR_NULL) return NULL;
    run.moduleName = moduleName;
    run.type = "none";

    ZrCore_Io_Init(state, &io, input_read, ZR_NULL, &input);
    io.isBinary = ZR_TRUE;
    run.source = ZrCore_Io_ReadSourceNew(&io);
    if (run.source != ZR_NULL) {
        status = ZrCore_Exception_TryRun(state, run_load_body, &run);
        ZrCore_Io_ReadSourceFree(state->global, run.source);
        run.source = ZR_NULL;
        if (status != ZR_THREAD_STATUS_FINE) {
            run_store_error(state, &run, status);
        } else if (run.completed) {
            run.completed = ZR_FALSE;
            status = ZrCore_Exception_TryRun(state, run_execute_body, &run);
            outcome = run.completed && status == ZR_THREAD_STATUS_FINE ? "ok" : "throw";
            ZrCore_GarbageCollector_GetStatsSnapshot(state->global, &gc);
            if (outcome[0] == 't') run_store_error(state, &run, status);
        }
        if (run.functionIgnored) {
            ZrCore_GarbageCollector_UnignoreObject(state->global, ZR_CAST_RAW_OBJECT_AS_SUPER(run.function));
        }
        if (run.function != ZR_NULL) ZrCore_Function_ReleaseHostRoot(state, run.function);
    }
    json = run_to_json(&run, outcome, &gc);
    free(run.value.data);
    free(run.error.data);
    ZrCore_GlobalState_Free(state->global);
    return json;
}

void ZrWasmRuntime_FreeText(char *text) {
    free(text);
}
