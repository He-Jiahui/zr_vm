/* Emits the points where generated code lets the collector and other threads interrupt it. */
#ifndef ZR_VM_PARSER_BACKEND_AOT_LLVM_SAFEPOINT_H
#define ZR_VM_PARSER_BACKEND_AOT_LLVM_SAFEPOINT_H

#include "backend_aot/backend_aot_internal.h"

typedef struct SZrAotLlvmSafepoints {
    /* One entry per instruction, set for targets of backward jumps. */
    TZrBool *loopHeaders;
    TZrBool hasLoops;
    /* Recursion needs a call, so a function without calls does not poll on entry. */
    TZrBool pollOnEntry;
} SZrAotLlvmSafepoints;

TZrBool backend_aot_llvm_safepoints_init(SZrAotLlvmSafepoints *safepoints, const SZrFunction *function);
void backend_aot_llvm_safepoints_free(SZrAotLlvmSafepoints *safepoints);
/* In the entry block. */
void backend_aot_llvm_write_safepoint_budget(FILE *file, const SZrAotLlvmSafepoints *safepoints);
/* In the block that runs once the frame is ready. */
void backend_aot_llvm_write_entry_safepoint(FILE *file, const SZrAotLlvmSafepoints *safepoints);
/* In the full step of an instruction, before its helper: instructions that allocate poll each time, as they do in
 * the interpreter, so that the collector keeps pace. */
void backend_aot_llvm_write_allocation_safepoint(FILE *file, TZrUInt32 opcode);
/* At the label of an instruction, before anything else. */
void backend_aot_llvm_write_loop_safepoint(FILE *file,
                                           TZrUInt32 *tempCounter,
                                           const SZrAotLlvmSafepoints *safepoints,
                                           TZrUInt32 instructionIndex);

#endif
