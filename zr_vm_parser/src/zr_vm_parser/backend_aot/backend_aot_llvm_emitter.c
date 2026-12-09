#include "zr_vm_common/zr_atomic_file.h"
/* LLVM writer 依次建立 ExecIR、发射函数体并发布模块描述符；失败路径须释放临时表。 */
/* TODO: 归档 README 称后端退出主构建，但 parser CMake 当前仍收集本目录源码；
 * 核对预期支持边界并同步构建配置或归档说明。 */
#include "backend_aot/backend_aot_llvm_emitter.h"

#include "backend_aot/backend_aot_llvm_function_body.h"
#include "backend_aot/backend_aot_llvm_module_artifacts.h"
#include "backend_aot/backend_aot_llvm_call_bindings.h"

ZR_PARSER_API TZrBool ZrParser_Writer_WriteAotLlvmFileWithOptions(SZrState *state,
                                                                  SZrFunction *function,
                                                                  const TZrChar *filename,
                                                                  const SZrAotWriterOptions *options) {
    SZrAotExecIrModule module = {0};
    SZrAotFunctionTable functionTable = {0};
    FILE *file;
    const TZrChar *moduleName;
    const TZrChar *sourceHash;
    const TZrChar *zroHash;
    const TZrChar *inputHash;
    TZrUInt32 inputKind;
    TZrUInt32 callBindingRowCount;
    SZrAotUnsupportedReport report = {0};
    TZrBool stripGeneratedSymbols;

    if (state == ZR_NULL || function == ZR_NULL || filename == ZR_NULL) {
        return ZR_FALSE;
    }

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

    ZrAtomicFile output;
    file = ZrAtomicFile_Open(&output, filename);
    if (file == ZR_NULL) {
        backend_aot_release_function_table(state, &functionTable);
        backend_aot_exec_ir_release_module(state, &module);
        return ZR_FALSE;
    }

    moduleName = backend_aot_option_text(options, options != ZR_NULL ? options->moduleName : ZR_NULL, "__entry__");
    sourceHash = backend_aot_option_text(options, options != ZR_NULL ? options->sourceHash : ZR_NULL, "unknown");
    zroHash = backend_aot_option_text(options, options != ZR_NULL ? options->zroHash : ZR_NULL, "unknown");
    inputKind = backend_aot_option_input_kind(options);
    inputHash = backend_aot_option_input_hash(options, sourceHash, zroHash);
    report.backend = "aot_llvm";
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
    backend_aot_llvm_write_module_prelude(file, &module, moduleName, inputHash, options);

    for (TZrUInt32 functionIndex = 0; functionIndex < functionTable.count; functionIndex++) {
        backend_aot_write_llvm_function_body(file,
                                             state,
                                             &functionTable,
                                             &functionTable.entries[functionIndex],
                                             stripGeneratedSymbols, &report);
    }

    backend_aot_llvm_write_function_thunk_table(file, &functionTable, stripGeneratedSymbols);
    if (!backend_aot_llvm_write_call_bindings(file, state, &functionTable, callBindingRowCount)) {
        ZrAtomicFile_Finish(&output, 0);
        backend_aot_release_function_table(state, &functionTable);
        backend_aot_exec_ir_release_module(state, &module);
        return ZR_FALSE;
    }
    backend_aot_llvm_write_module_exports(file,
                                          moduleName,
                                          inputKind,
                                          inputHash,
                                          &functionTable,
                                          options,
                                          callBindingRowCount,
                                          stripGeneratedSymbols);

    /* 缓冲写入的失败（如磁盘写满）可能拖到 flush 或 close 才暴露；任一步失败都尝试删除
     * 已截断的产物并返回失败，调用方不能把空白或截断的 LLVM 文件当成功产物。 */
    if (fflush(file) != 0 || ferror(file) != 0 || backend_aot_reject_unsupported(&report, options)) {
        ZrAtomicFile_Finish(&output, 0);
        backend_aot_release_function_table(state, &functionTable);
        backend_aot_exec_ir_release_module(state, &module);
        return ZR_FALSE;
    }
    if (!ZrAtomicFile_Finish(&output, 1)) {
        backend_aot_release_function_table(state, &functionTable);
        backend_aot_exec_ir_release_module(state, &module);
        return ZR_FALSE;
    }
    backend_aot_release_function_table(state, &functionTable);
    backend_aot_exec_ir_release_module(state, &module);
    return ZR_TRUE;
}

ZR_PARSER_API TZrBool ZrParser_Writer_WriteAotLlvmFile(SZrState *state,
                                                       SZrFunction *function,
                                                       const TZrChar *filename) {
    return ZrParser_Writer_WriteAotLlvmFileWithOptions(state, function, filename, ZR_NULL);
}
