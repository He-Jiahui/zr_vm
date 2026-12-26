#ifndef ZR_VM_PARSER_BACKEND_AOT_C_OPERAND_SLOTS_H
#define ZR_VM_PARSER_BACKEND_AOT_C_OPERAND_SLOTS_H

#include <stdio.h>

#include "backend_aot/backend_aot_exec_ir.h"

/*
 * A number may exist only in a C local when every reader is typed. The direct emitters for typed
 * instructions work on value slots, so these functions keep slots and locals equal around them.
 */

/** @brief Stores the operands held in C locals to the value slots that the instruction's direct emitter reads. */
void backend_aot_write_c_operand_slots(FILE *file,
                                       const SZrAotExecIrFunction *functionIr,
                                       const TZrInstruction *instruction,
                                       TZrUInt32 instructionIndex);

/** @brief Updates the C locals of the value slots that the instruction's direct emitter wrote. */
void backend_aot_write_c_result_locals(FILE *file,
                                       const SZrAotExecIrFunction *functionIr,
                                       const TZrInstruction *instruction);

/** @brief Stores what a fused instruction loads besides its result, for emitters that compute from C locals. */
void backend_aot_write_c_fused_loads(FILE *file,
                                     const SZrAotExecIrFunction *functionIr,
                                     const TZrInstruction *instruction,
                                     TZrUInt32 instructionIndex);

#endif
