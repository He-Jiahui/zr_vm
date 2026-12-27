/* 每条指令先进入运行时步进检查，异常续执行使用显式目标索引分派。 */
#include "backend_aot/backend_aot_llvm_text_flow.h"

#include "backend_aot/backend_aot_llvm_emitter.h"

void backend_aot_llvm_write_begin_instruction(FILE *file,
                                              TZrUInt32 *tempCounter,
                                              TZrUInt32 instructionIndex,
                                              TZrUInt32 stepFlags,
                                              const TZrChar *bodyLabel,
                                              const TZrChar *failLabel) {
    TZrUInt32 tempValue;

    if (file == ZR_NULL || bodyLabel == ZR_NULL || failLabel == ZR_NULL) {
        return;
    }

    tempValue = backend_aot_llvm_next_temp(tempCounter);
    fprintf(file,
            "  %%t%u = call i1 @ZrLibrary_AotRuntime_BeginInstruction(ptr %%state, ptr %%frame, i32 %u, i32 %u)\n",
            (unsigned)tempValue,
            (unsigned)instructionIndex,
            (unsigned)stepFlags);
    fprintf(file,
            "  br i1 %%t%u, label %%%s, label %%%s\n",
            (unsigned)tempValue,
            bodyLabel,
            failLabel);
}

/* After a call that can leave the instruction order: normally the next instruction follows. */
void backend_aot_llvm_write_resume_dispatch(const SZrAotLlvmLoweringContext *context, const TZrChar *fallthroughLabel) {
    TZrUInt32 resumeTemp = backend_aot_llvm_next_temp(context->tempCounter);
    TZrUInt32 fallthroughTemp = backend_aot_llvm_next_temp(context->tempCounter);
    TZrChar resumeLabel[96];

    backend_aot_llvm_make_function_label(resumeLabel, sizeof(resumeLabel), context->entry->flatIndex, "resume");
    *context->usesResumeSwitch = ZR_TRUE;
    fprintf(context->file, "  %%t%u = load i32, ptr %%resume_instruction, align 4\n", (unsigned)resumeTemp);
    fprintf(context->file,
            "  %%t%u = icmp eq i32 %%t%u, %u\n",
            (unsigned)fallthroughTemp,
            (unsigned)resumeTemp,
            (unsigned)ZR_AOT_LLVM_RESUME_FALLTHROUGH);
    fprintf(context->file,
            "  br i1 %%t%u, label %%%s, label %%%s\n",
            (unsigned)fallthroughTemp,
            fallthroughLabel,
            resumeLabel);
}

/* One switch for the whole function. With one per call, the text would grow with calls times instructions. */
void backend_aot_llvm_write_resume_switch(const SZrAotLlvmLoweringContext *context) {
    TZrUInt32 functionIndex = context->entry->flatIndex;
    TZrUInt32 resumeTemp;
    TZrChar label[96];
    TZrChar unsupportedLabel[96];
    TZrChar resumeValueText[32];

    if (!*context->usesResumeSwitch) {
        return;
    }
    resumeTemp = backend_aot_llvm_next_temp(context->tempCounter);
    backend_aot_llvm_make_function_label(label, sizeof(label), functionIndex, "resume");
    backend_aot_llvm_make_function_label(
            unsupportedLabel, sizeof(unsupportedLabel), functionIndex, "resume_unsupported");
    fprintf(context->file, "%s:\n", label);
    fprintf(context->file, "  %%t%u = load i32, ptr %%resume_instruction, align 4\n", (unsigned)resumeTemp);
    fprintf(context->file, "  switch i32 %%t%u, label %%%s [\n", (unsigned)resumeTemp, unsupportedLabel);
    for (TZrUInt32 targetIndex = 0; targetIndex < context->instructionCount; targetIndex++) {
        backend_aot_llvm_make_instruction_label(label, sizeof(label), functionIndex, targetIndex, ZR_NULL);
        fprintf(context->file, "    i32 %u, label %%%s\n", (unsigned)targetIndex, label);
    }
    fprintf(context->file, "  ]\n%s:\n", unsupportedLabel);
    snprintf(resumeValueText, sizeof(resumeValueText), "%%t%u", (unsigned)resumeTemp);
    backend_aot_llvm_write_report_unsupported_value_return(
            context->file, context->tempCounter, functionIndex, resumeValueText, 0);
}
