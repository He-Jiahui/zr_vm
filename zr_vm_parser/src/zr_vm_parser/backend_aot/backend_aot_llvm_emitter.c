#include "zr_vm_common/zr_atomic_file.h"
/* LLVM writer 依次建立 ExecIR、发射函数体并发布模块描述符；失败路径须释放临时表。 */
/* TODO: 归档 README 称后端退出主构建，但 parser CMake 当前仍收集本目录源码；
 * 核对预期支持边界并同步构建配置或归档说明。 */
#include "backend_aot/backend_aot_llvm_emitter.h"

#include "backend_aot/backend_aot_llvm_function_body.h"
#include "backend_aot/backend_aot_llvm_module_artifacts.h"
#include "backend_aot/backend_aot_llvm_call_bindings.h"
#include "backend_aot/backend_aot_llvm_scalar_function.h"
#include "zr_vm_core/log.h"

/* 每个退出路径都由调用方结束目标布局；file 只写入，由调用方发布或丢弃。 */
static TZrBool backend_aot_llvm_write_module_body(FILE *file,
                                                  SZrState *state,
                                                  SZrFunction *function,
                                                  const SZrAotWriterOptions *options,
                                                  EZrAotBackendKind backendKind) {
    SZrAotExecIrModule module = {0};
    SZrAotFunctionTable functionTable = {0};
    SZrAotLlvmScalarFunctions scalarFunctions;
    const TZrChar *moduleName;
    const TZrChar *sourceHash;
    const TZrChar *zroHash;
    const TZrChar *inputHash;
    TZrUInt32 inputKind;
    TZrUInt32 callBindingRowCount;
    SZrAotUnsupportedReport report = {0};
    TZrBool stripGeneratedSymbols;
    TZrBool written;

    if (!backend_aot_exec_ir_build_module(state, function, &module)) {
        return ZR_FALSE;
    }

    if (!backend_aot_build_function_table(state, function, &functionTable)) {
        backend_aot_exec_ir_release_module(state, &module);
        return ZR_FALSE;
    }
    if (!backend_aot_c_validate_call_bindings(state, &functionTable, &callBindingRowCount)) {
        backend_aot_release_function_table(state, &functionTable);
        backend_aot_exec_ir_release_module(state, &module);
        return ZR_FALSE;
    }
    if (!backend_aot_llvm_scalar_functions_init(&scalarFunctions, state, &functionTable)) {
        backend_aot_llvm_scalar_functions_free(&scalarFunctions);
        backend_aot_release_function_table(state, &functionTable);
        backend_aot_exec_ir_release_module(state, &module);
        return ZR_FALSE;
    }

    moduleName = backend_aot_option_text(options, options != ZR_NULL ? options->moduleName : ZR_NULL, "__entry__");
    sourceHash = backend_aot_option_text(options, options != ZR_NULL ? options->sourceHash : ZR_NULL, "unknown");
    zroHash = backend_aot_option_text(options, options != ZR_NULL ? options->zroHash : ZR_NULL, "unknown");
    inputKind = backend_aot_option_input_kind(options);
    inputHash = backend_aot_option_input_hash(options, sourceHash, zroHash);
    report.backend = backendKind == ZR_AOT_BACKEND_KIND_NATIVE ? "aot_native" : "aot_llvm";
    report.policy = options ? options->unsupportedPolicy : ZR_AOT_UNSUPPORTED_LEGACY;
    if (options && options->requireFullAot) report.policy = ZR_AOT_UNSUPPORTED_ERROR;
    if (options && options->bytecodeFallbackRequested) *options->bytecodeFallbackRequested = ZR_FALSE;
    stripGeneratedSymbols = backend_aot_option_strip_generated_symbols(options);

    /* 可执行产物不能把未覆盖指令留到运行时才发现；拒绝时移除已打开的输出文件。 */
    report.module = moduleName;
    /* Legacy callers keep their unknown-opcode rejection contract. Explicit policies
     * are driven by the emitter that actually produces the module, below. */
    if (report.policy == ZR_AOT_UNSUPPORTED_LEGACY) {
        for (TZrUInt32 index = 0; index < functionTable.count; ++index) {
            const SZrAotFunctionEntry *entry = &functionTable.entries[index];
            if (!entry->function || backend_aot_function_is_executable_subset(entry->function)) continue;
            for (TZrUInt32 pc = 0; pc < entry->function->instructionsLength; ++pc) {
                if (!backend_aot_instruction_in_legacy_subset(&entry->function->instructionsList[pc]))
                    backend_aot_note_unsupported(&report, entry, pc, entry->function->instructionsList[pc].instruction.operationCode);
            }
        }
        if (report.count) report.policy = ZR_AOT_UNSUPPORTED_ERROR;
    }

    fprintf(file, "; ZR AOT LLVM Backend\n");
    fprintf(file, "; SemIR overlay + generated exec thunks.\n");
    fprintf(file, "; symbol_stripping.generatedSymbols = %u\n", stripGeneratedSymbols ? 1u : 0u);
    if (options != ZR_NULL && options->targetTriple != ZR_NULL) {
        fprintf(file, "target triple = \"%s\"\n", options->targetTriple);
    }
    backend_aot_llvm_write_module_prelude(file, &module, moduleName, inputHash, options);
    written = backend_aot_llvm_write_scalar_functions(file, &scalarFunctions);

    for (TZrUInt32 functionIndex = 0; functionIndex < functionTable.count; functionIndex++) {
        backend_aot_write_llvm_function_body(file,
                                             state,
                                             &functionTable,
                                             &scalarFunctions,
                                             &functionTable.entries[functionIndex],
                                             stripGeneratedSymbols, &report);
    }

    backend_aot_llvm_write_function_thunk_table(file, &functionTable, stripGeneratedSymbols);
    written = (TZrBool)(written &&
                        backend_aot_llvm_write_call_bindings(file, state, &functionTable, callBindingRowCount));
    if (written) {
        backend_aot_llvm_write_module_exports(file,
                                              backendKind,
                                              moduleName,
                                              inputKind,
                                              inputHash,
                                              &functionTable,
                                              options,
                                              callBindingRowCount,
                                              stripGeneratedSymbols);
        /* 缓冲写入的失败（如磁盘写满）可能拖到 flush 才暴露；调用方不能发布截断的模块。 */
        written = (TZrBool)(fflush(file) == 0 && ferror(file) == 0 &&
                            !backend_aot_reject_unsupported(&report, options));
    }
    backend_aot_llvm_scalar_functions_free(&scalarFunctions);
    backend_aot_release_function_table(state, &functionTable);
    backend_aot_exec_ir_release_module(state, &module);
    return written;
}

TZrBool backend_aot_llvm_write_module(FILE *file,
                                      SZrState *state,
                                      SZrFunction *function,
                                      const SZrAotWriterOptions *options,
                                      EZrAotBackendKind backendKind) {
    TZrBool written;

    if (!backend_aot_llvm_target_begin(options != ZR_NULL ? options->targetTriple : ZR_NULL)) {
        ZrCore_Log_Error(state, "AOT target triple is not valid\n");
        return ZR_FALSE;
    }
    written = backend_aot_llvm_write_module_body(file, state, function, options, backendKind);
    backend_aot_llvm_target_end();
    return written;
}

ZR_PARSER_API TZrBool ZrParser_Writer_WriteAotLlvmFileWithOptions(SZrState *state,
                                                                  SZrFunction *function,
                                                                  const TZrChar *filename,
                                                                  const SZrAotWriterOptions *options) {
    ZrAtomicFile output;
    FILE *file;
    TZrBool written;

    if (state == ZR_NULL || function == ZR_NULL || filename == ZR_NULL) {
        return ZR_FALSE;
    }
    file = ZrAtomicFile_Open(&output, filename);
    if (file == ZR_NULL) {
        return ZR_FALSE;
    }
    written = backend_aot_llvm_write_module(file, state, function, options, ZR_AOT_BACKEND_KIND_LLVM);
    /* Finish 在 written 为假时删除临时文件，已有产物保持不变。 */
    return (TZrBool)(ZrAtomicFile_Finish(&output, written) != 0 && written);
}

ZR_PARSER_API TZrBool ZrParser_Writer_WriteAotLlvmFile(SZrState *state,
                                                       SZrFunction *function,
                                                       const TZrChar *filename) {
    return ZrParser_Writer_WriteAotLlvmFileWithOptions(state, function, filename, ZR_NULL);
}
