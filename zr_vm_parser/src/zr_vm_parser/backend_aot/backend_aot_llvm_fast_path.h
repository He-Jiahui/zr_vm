#ifndef ZR_VM_PARSER_BACKEND_AOT_LLVM_FAST_PATH_H
#define ZR_VM_PARSER_BACKEND_AOT_LLVM_FAST_PATH_H

#include "backend_aot/backend_aot_llvm_emitter.h"

/* Field of ZrAotGeneratedFrame that points to the word whose line bit asks for full steps. */
#define ZR_AOT_LLVM_FRAME_STEP_SIGNAL_FIELD 19u

typedef enum EZrAotLlvmFastPathKind {
    FAST_NONE = 0,
    FAST_COPY,
    FAST_CONSTANT,
    FAST_RESET_NULL,
    FAST_ADD,
    FAST_SUB,
    FAST_MUL,
    FAST_DIV,
    FAST_MOD,
    FAST_BITS,
    FAST_COMPARE_INT,
    FAST_COMPARE_FLOAT,
    FAST_FLOAT,
    FAST_JUMP,
    FAST_JUMP_IF_FALSE,
    FAST_JUMP_COMPARE
} EZrAotLlvmFastPathKind;

typedef struct SZrAotLlvmFastPathPlan {
    EZrAotLlvmFastPathKind kind;
    const TZrChar *operation; /* LLVM opcode or predicate, when the kind needs one */
    TZrBool rightIsConstant;
} SZrAotLlvmFastPathPlan;

/** @brief What the direct form of an opcode does; FAST_NONE when it has none. */
SZrAotLlvmFastPathPlan backend_aot_llvm_fast_path_plan(TZrUInt32 opcode);

/** @brief Writes the direct form of an instruction at the start of its block, if it has one.
 *
 * On return the stream is inside a block that falls to the full step: the
 * instruction's own block, or the block taken when the fast path does not
 * apply. The caller always writes the full step and lowering next.
 * @return True when a direct form was written, which makes the full step rare. */
TZrBool backend_aot_llvm_write_fast_path(const SZrAotLlvmLoweringContext *context,
                                         const SZrAotLlvmInstructionContext *instruction);

/** @brief Does the work of BeginInstruction in place and continues at bodyLabel, unless a debugger is attached.
 *
 * On return the stream is inside the block for that rare case, where the
 * caller writes the call. For instructions without a direct form. */
void backend_aot_llvm_write_direct_step(const SZrAotLlvmLoweringContext *context,
                                        const SZrAotLlvmInstructionContext *instruction, TZrUInt32 stepFlags,
                                        const TZrChar *bodyLabel);

/** @brief Copies one slot to another as part of a longer instruction and continues in a new block.
 *
 * Plain values are copied in place; the runtime copies all others. */
void backend_aot_llvm_write_slot_copy(const SZrAotLlvmLoweringContext *context,
                                      const SZrAotLlvmInstructionContext *instruction, TZrUInt32 destinationSlot,
                                      TZrUInt32 sourceSlot);

/** @brief In the entry block, reserves what calls to scalar functions share, when the function makes any. */
void backend_aot_llvm_write_scalar_run(const SZrAotLlvmLoweringContext *context);

#endif
