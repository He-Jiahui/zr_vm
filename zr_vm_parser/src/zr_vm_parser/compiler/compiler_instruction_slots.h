#ifndef ZR_VM_PARSER_COMPILER_INSTRUCTION_SLOTS_H
#define ZR_VM_PARSER_COMPILER_INSTRUCTION_SLOTS_H

#include "zr_vm_core/function.h"

/** @brief Whether an instruction may change a stack slot of its own frame.
 *  @return ZR_TRUE also when the target is only known at run time. */
TZrBool compiler_quickening_instruction_writes_slot(const TZrInstruction *instruction, TZrUInt32 slot);

#endif
