#ifndef ZR_VM_PARSER_BACKEND_AOT_LLVM_FAST_PATH_H
#define ZR_VM_PARSER_BACKEND_AOT_LLVM_FAST_PATH_H

#include "backend_aot/backend_aot_llvm_emitter.h"

/** @brief Writes the direct form of an instruction at the start of its block, if it has one.
 *
 * On return the stream is inside a block that falls to the full step: the
 * instruction's own block, or the block taken when the fast path does not
 * apply. The caller always writes the full step and lowering next. */
void backend_aot_llvm_write_fast_path(const SZrAotLlvmLoweringContext *context,
                                      const SZrAotLlvmInstructionContext *instruction);

#endif
