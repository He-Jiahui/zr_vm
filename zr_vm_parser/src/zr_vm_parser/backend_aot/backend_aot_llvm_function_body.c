/* 逐条把函数指令发射为 LLVM 基本块，未识别的操作码显式报告 unsupported。 */
#include "backend_aot/backend_aot_llvm_function_body.h"

#include "backend_aot/backend_aot_llvm_emitter.h"
#include "backend_aot/backend_aot_llvm_fast_path.h"
#include "backend_aot/backend_aot_llvm_safepoint.h"

void backend_aot_write_llvm_function_body(FILE *file,
                                          SZrState *state,
                                          const SZrAotFunctionTable *functionTable,
                                          const SZrAotFunctionEntry *entry,
                                          TZrBool stripGeneratedSymbols, SZrAotUnsupportedReport *report) {
    TZrUInt32 tempCounter = 0;
    TZrBool publishExports;
    TZrUInt32 *callableSlotFunctionIndices;
    TZrChar functionSymbol[64];
    TZrChar failLabel[96];
    TZrChar endUnsupportedLabel[96];
    TZrChar startLabel[96];
    TZrUInt32 instructionCount;
    SZrAotLlvmLoweringContext loweringContext;
    SZrAotLlvmSafepoints safepoints;

    if (file == ZR_NULL || entry == ZR_NULL || entry->function == ZR_NULL) {
        return;
    }
    if (!backend_aot_llvm_safepoints_init(&safepoints, entry->function)) {
        /* The module then calls a function it does not define, so the build fails. */
        return;
    }

    publishExports = entry->flatIndex == ZR_AOT_FUNCTION_TREE_ROOT_INDEX &&
                     entry->function->exportedVariableLength > 0;
    instructionCount = entry->function->instructionsLength;
    callableSlotFunctionIndices = backend_aot_allocate_callable_slot_function_indices(state, entry->function);

    backend_aot_llvm_make_function_label(failLabel, sizeof(failLabel), entry->flatIndex, "fail");
    backend_aot_llvm_make_function_label(endUnsupportedLabel,
                                         sizeof(endUnsupportedLabel),
                                         entry->flatIndex,
                                         "end_unsupported");
    if (instructionCount > 0) {
        backend_aot_llvm_make_instruction_label(startLabel, sizeof(startLabel), entry->flatIndex, 0, ZR_NULL);
    } else {
        snprintf(startLabel, sizeof(startLabel), "%s", endUnsupportedLabel);
    }

    loweringContext.file = file;
    loweringContext.state = state;
    loweringContext.functionTable = functionTable;
    loweringContext.entry = entry;
    loweringContext.report = report;
    loweringContext.tempCounter = &tempCounter;
    loweringContext.callableSlotFunctionIndices = callableSlotFunctionIndices;
    loweringContext.failLabel = failLabel;
    loweringContext.instructionCount = instructionCount;
    loweringContext.publishExports = publishExports;
    loweringContext.stripGeneratedSymbols = stripGeneratedSymbols;

    backend_aot_llvm_format_function_symbol(functionSymbol,
                                            sizeof(functionSymbol),
                                            entry->flatIndex,
                                            stripGeneratedSymbols);
    fprintf(file, "define internal i64 @%s(ptr %%state) {\n", functionSymbol);
    fprintf(file, "entry:\n");
    fprintf(file, "  %%frame = alloca %%ZrAotGeneratedFrame, align 8\n");
    fprintf(file, "  %%direct_call = alloca %%ZrAotGeneratedDirectCall, align 8\n");
    fprintf(file, "  %%resume_instruction = alloca i32, align 4\n");
    fprintf(file, "  %%truthy_value = alloca i8, align 1\n");
    backend_aot_llvm_write_safepoint_budget(file, &safepoints);
    {
        TZrUInt32 beginTemp = backend_aot_llvm_next_temp(&tempCounter);
        TZrChar readyLabel[96];

        backend_aot_llvm_make_function_label(readyLabel, sizeof(readyLabel), entry->flatIndex, "ready");
        fprintf(file,
                "  %%t%u = call i1 @ZrLibrary_AotRuntime_BeginGeneratedFunction(ptr %%state, i32 %u, ptr %%frame)\n",
                (unsigned)beginTemp,
                (unsigned)entry->flatIndex);
        fprintf(file,
                "  br i1 %%t%u, label %%%s, label %%%s\n\n",
                (unsigned)beginTemp,
                readyLabel,
                failLabel);
        fprintf(file, "%s:\n", readyLabel);
        backend_aot_llvm_write_entry_safepoint(file, &safepoints);
        fprintf(file, "  br label %%%s\n\n", startLabel);
    }

    /* 普通值的直接路径先行；条件不满足时，指令仍从运行时步进点开始，以同步异常和恢复状态。 */
    for (TZrUInt32 instructionIndex = 0; instructionIndex < instructionCount; instructionIndex++) {
        const TZrInstruction *instruction = &entry->function->instructionsList[instructionIndex];
        SZrAotLlvmInstructionContext instructionContext;
        TZrChar instructionLabel[96];
        TZrChar bodyLabel[96];
        TZrChar nextLabel[96];

        instructionContext.instructionIndex = instructionIndex;
        instructionContext.opcode = instruction->instruction.operationCode;
        instructionContext.destinationSlot = instruction->instruction.operandExtra;
        instructionContext.operandA1 = instruction->instruction.operand.operand1[0];
        instructionContext.operandB1 = instruction->instruction.operand.operand1[1];
        instructionContext.operandA2 = instruction->instruction.operand.operand2[0];
        instructionContext.operandU8A = instruction->instruction.operand.operand0[0];
        instructionContext.operandU8B = instruction->instruction.operand.operand0[1];
        instructionContext.operandU8C = instruction->instruction.operand.operand0[2];

        backend_aot_llvm_make_instruction_label(instructionLabel,
                                                sizeof(instructionLabel),
                                                entry->flatIndex,
                                                instructionIndex,
                                                ZR_NULL);
        backend_aot_llvm_make_instruction_label(bodyLabel,
                                                sizeof(bodyLabel),
                                                entry->flatIndex,
                                                instructionIndex,
                                                "body");
        if (instructionIndex + 1 < instructionCount) {
            backend_aot_llvm_make_instruction_label(nextLabel,
                                                    sizeof(nextLabel),
                                                    entry->flatIndex,
                                                    instructionIndex + 1,
                                                    ZR_NULL);
        } else {
            snprintf(nextLabel, sizeof(nextLabel), "%s", endUnsupportedLabel);
        }
        instructionContext.nextLabel = nextLabel;

        fprintf(file, "%s:\n", instructionLabel);
        backend_aot_llvm_write_loop_safepoint(file, &tempCounter, &safepoints, instructionIndex);
        backend_aot_llvm_write_fast_path(&loweringContext, &instructionContext);
        backend_aot_llvm_write_begin_instruction(file,
                                                 &tempCounter,
                                                 instructionIndex,
                                                 backend_aot_c_step_flags_for_instruction(entry->function, instruction),
                                                 bodyLabel,
                                                 failLabel);
        fprintf(file, "%s:\n", bodyLabel);
        backend_aot_llvm_write_allocation_safepoint(file, instructionContext.opcode);

        if (!backend_aot_llvm_lower_value_instruction(&loweringContext, &instructionContext) &&
            !backend_aot_llvm_lower_call_instruction(&loweringContext, &instructionContext) &&
            !backend_aot_llvm_lower_control_instruction(&loweringContext, &instructionContext)) {
            backend_aot_note_unsupported(report, entry, instructionIndex, instructionContext.opcode);
            backend_aot_llvm_write_report_unsupported_return(file,
                                                             &tempCounter,
                                                             entry->flatIndex,
                                                             instructionIndex,
                                                             instructionContext.opcode);
        }
        fprintf(file, "\n");
    }

    fprintf(file, "%s:\n", endUnsupportedLabel);
    backend_aot_llvm_write_report_unsupported_return(file,
                                                     &tempCounter,
                                                     entry->flatIndex,
                                                     instructionCount,
                                                     0);
    fprintf(file, "\n");
    fprintf(file, "%s:\n", failLabel);
    /* A failed runtime helper may have left a handler in this frame. */
    if (entry->function->exceptionHandlerCount > 0) {
        TZrUInt32 resumeTemp = backend_aot_llvm_next_temp(&tempCounter);
        TZrChar resumeLabel[96];
        TZrChar failedLabel[96];

        backend_aot_llvm_make_function_label(resumeLabel, sizeof(resumeLabel), entry->flatIndex, "arith_resume");
        backend_aot_llvm_make_function_label(failedLabel, sizeof(failedLabel), entry->flatIndex, "failed");
        fprintf(file,
                "  %%t%u = call i1 @ZrLibrary_AotRuntime_TakeArithmeticResume(ptr %%frame, ptr %%resume_instruction)\n"
                "  br i1 %%t%u, label %%%s, label %%%s\n%s:\n",
                (unsigned)resumeTemp,
                (unsigned)resumeTemp,
                resumeLabel,
                failedLabel,
                resumeLabel);
        backend_aot_llvm_write_resume_dispatch(file,
                                               &tempCounter,
                                               entry->flatIndex,
                                               instructionCount,
                                               instructionCount,
                                               "%resume_instruction",
                                               failedLabel);
        fprintf(file, "%s:\n", failedLabel);
    }
    {
        TZrUInt32 failedTemp = backend_aot_llvm_next_temp(&tempCounter);
        fprintf(file,
                "  %%t%u = call i64 @ZrLibrary_AotRuntime_FailGeneratedFunction(ptr %%state, ptr %%frame)\n",
                (unsigned)failedTemp);
        fprintf(file, "  ret i64 %%t%u\n", (unsigned)failedTemp);
    }
    fprintf(file, "}\n\n");
    backend_aot_llvm_safepoints_free(&safepoints);
    backend_aot_release_callable_slot_function_indices(state, entry->function, callableSlotFunctionIndices);
}
