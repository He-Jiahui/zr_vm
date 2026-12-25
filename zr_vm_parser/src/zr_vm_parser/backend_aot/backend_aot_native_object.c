/* Native object writer: the module text of the LLVM backend is read back as platform
 * IR and encoded by the machine-code layer that the host JIT also uses.  No C or
 * LLVM tool runs. */
#include "backend_aot/backend_aot_llvm_emitter.h"

#include "zr_vm_common/zr_atomic_file.h"
#include "zr_vm_core/log.h"
#include "zr_vm_core/machine_code.h"

#include <stdlib.h>

static TZrChar *backend_aot_native_read_back(const ZrAtomicFile *text, TZrSize *length) {
    FILE *input = fopen(text->temporary, "rb");
    TZrChar *bytes = ZR_NULL;
    long size;

    if (input == ZR_NULL) {
        return ZR_NULL;
    }
    if (fseek(input, 0, SEEK_END) == 0 && (size = ftell(input)) > 0 && fseek(input, 0, SEEK_SET) == 0) {
        bytes = (TZrChar *)malloc((size_t)size + 1u);
        if (bytes != ZR_NULL && fread(bytes, 1u, (size_t)size, input) != (size_t)size) {
            free(bytes);
            bytes = ZR_NULL;
        }
        if (bytes != ZR_NULL) {
            bytes[size] = '\0';
            *length = (TZrSize)size;
        }
    }
    fclose(input);
    return bytes;
}

/* The intermediate text sits beside the object and is always removed. */
static TZrChar *backend_aot_native_module_text(SZrState *state,
                                               SZrFunction *function,
                                               const TZrChar *filename,
                                               const SZrAotWriterOptions *options,
                                               TZrSize *length) {
    ZrAtomicFile text;
    FILE *file = ZrAtomicFile_Open(&text, filename);
    TZrChar *bytes = ZR_NULL;

    if (file == ZR_NULL) {
        return ZR_NULL;
    }
    if (backend_aot_llvm_write_module(file, state, function, options, ZR_AOT_BACKEND_KIND_NATIVE)) {
        bytes = backend_aot_native_read_back(&text, length);
    }
    ZrAtomicFile_Finish(&text, 0);
    return bytes;
}

static TZrBool backend_aot_native_publish(const TZrChar *filename, const TZrByte *bytes, TZrSize size) {
    ZrAtomicFile output;
    FILE *file = ZrAtomicFile_Open(&output, filename);
    TZrBool written;

    if (file == ZR_NULL) {
        return ZR_FALSE;
    }
    written = (TZrBool)(fwrite(bytes, 1u, size, file) == size);
    return (TZrBool)(ZrAtomicFile_Finish(&output, written) != 0 && written);
}

ZR_PARSER_API TZrBool ZrParser_Writer_WriteAotObjectFileWithOptions(SZrState *state,
                                                                    SZrFunction *function,
                                                                    const TZrChar *filename,
                                                                    const SZrAotWriterOptions *options) {
    const TZrChar *triple = options != ZR_NULL ? options->targetTriple : ZR_NULL;
    SZrMachineTarget target = {ZR_MACHINE_ARCH_NONE, ZR_MACHINE_OS_NONE};
    SZrMachineDiagnostic diagnostic = {0};
    SZrMirModule module = {0};
    SZrMachineObject object = {0};
    TZrChar *text;
    TZrSize textLength = 0u;
    TZrByte *bytes = ZR_NULL;
    TZrSize size = 0u;
    EZrMachineStatus status;
    TZrBool written = ZR_FALSE;

    if (state == ZR_NULL || function == ZR_NULL || filename == ZR_NULL) {
        return ZR_FALSE;
    }
    if (triple != ZR_NULL ? !ZrCore_MachineTarget_FromTriple(triple, &target) : !ZrCore_MachineTarget_Host(&target)) {
        ZrCore_Log_Error(state,
                         "AOT native backend has no encoder for target '%s'; use the LLVM backend\n",
                         triple != ZR_NULL ? triple : "host");
        return ZR_FALSE;
    }
    text = backend_aot_native_module_text(state, function, filename, options, &textLength);
    if (text == ZR_NULL) {
        return ZR_FALSE;
    }

    status = ZrCore_MachineIr_ParseText(text, textLength, &module, &diagnostic);
    free(text);
    if (status == ZR_MACHINE_OK) {
        status = ZrCore_MachineCode_Compile(&module, &target, &object, &diagnostic);
    }
    if (status == ZR_MACHINE_OK) {
        status = ZrCore_MachineObject_Serialize(&object, &bytes, &size, &diagnostic);
    }
    if (status == ZR_MACHINE_OK) {
        written = backend_aot_native_publish(filename, bytes, size);
    } else {
        ZrCore_Log_Error(state,
                         "AOT native backend failed: %s: %s (function %u, line %u)\n",
                         ZrCore_Machine_StatusName(status),
                         diagnostic.message,
                         (unsigned)diagnostic.function,
                         (unsigned)diagnostic.line);
    }
    free(bytes);
    ZrCore_MachineObject_Free(&object);
    ZrCore_MachineIr_Free(&module);
    return written;
}

ZR_PARSER_API TZrBool ZrParser_Writer_WriteAotObjectFile(SZrState *state,
                                                         SZrFunction *function,
                                                         const TZrChar *filename) {
    return ZrParser_Writer_WriteAotObjectFileWithOptions(state, function, filename, ZR_NULL);
}
