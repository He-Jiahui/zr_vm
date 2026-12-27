/* 声明逐指令步进和异常恢复分派的 LLVM 文本接口。 */
#ifndef ZR_VM_PARSER_BACKEND_AOT_LLVM_TEXT_FLOW_H
#define ZR_VM_PARSER_BACKEND_AOT_LLVM_TEXT_FLOW_H

#include "backend_aot/backend_aot_llvm_text_call_result.h"
#include "backend_aot/backend_aot_llvm_text_terminal.h"

struct SZrAotLlvmLoweringContext;

void backend_aot_llvm_write_begin_instruction(FILE *file,
                                              TZrUInt32 *tempCounter,
                                              TZrUInt32 instructionIndex,
                                              TZrUInt32 stepFlags,
                                              const TZrChar *bodyLabel,
                                              const TZrChar *failLabel);
void backend_aot_llvm_write_resume_dispatch(const struct SZrAotLlvmLoweringContext *context,
                                            const TZrChar *fallthroughLabel);
void backend_aot_llvm_write_resume_switch(const struct SZrAotLlvmLoweringContext *context);

#endif
