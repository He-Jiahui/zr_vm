#ifndef ZR_VM_PARSER_BACKEND_AOT_C_OPERAND_SLOTS_H
#define ZR_VM_PARSER_BACKEND_AOT_C_OPERAND_SLOTS_H

#include <stdio.h>

#include "backend_aot/backend_aot_exec_ir.h"

/*
 * A number may exist only in a C local when every reader is typed, but some emitters for typed
 * instructions still read value slots. The code of an instruction is therefore buffered: if it
 * refers to an operand's value slot, the slot is stored from the C local first.
 */
typedef struct SZrAotCInstructionText {
    FILE *buffer;
    FILE *output;
    const SZrAotExecIrFunction *functionIr;
    const TZrInstruction *instruction;
    TZrUInt32 instructionIndex;
} SZrAotCInstructionText;

/** @brief Starts the code of one instruction. Returns the file to write it to. */
FILE *backend_aot_c_instruction_text_begin(SZrAotCInstructionText *text,
                                           FILE *output,
                                           const SZrAotExecIrFunction *functionIr,
                                           const TZrInstruction *instruction,
                                           TZrUInt32 instructionIndex);

/** @brief Writes the operand slots that the buffered code needs, then the code. Does nothing without buffered code. */
void backend_aot_c_instruction_text_end(SZrAotCInstructionText *text);

/** @brief Closes the buffer. */
void backend_aot_c_instruction_text_free(SZrAotCInstructionText *text);

/** @brief Updates the C locals of the value slots that the instruction's direct emitter wrote. */
void backend_aot_write_c_result_locals(FILE *file,
                                       const SZrAotExecIrFunction *functionIr,
                                       const TZrInstruction *instruction);

/** @brief Lists the slots that a fused instruction writes besides its result, and returns their count. */
TZrUInt32 backend_aot_c_fused_load_slots(const TZrInstruction *instruction, TZrUInt32 outSlots[2]);

/** @brief Stores what a fused instruction loads besides its result, for emitters that compute from C locals. */
void backend_aot_write_c_fused_loads(FILE *file,
                                     const SZrAotExecIrFunction *functionIr,
                                     const TZrInstruction *instruction,
                                     TZrUInt32 instructionIndex);

#endif
