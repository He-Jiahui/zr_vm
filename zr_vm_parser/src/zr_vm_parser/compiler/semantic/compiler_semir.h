#ifndef ZR_VM_PARSER_COMPILER_SEMIR_H
#define ZR_VM_PARSER_COMPILER_SEMIR_H

#include "zr_vm_core/function.h"

/** @brief Finds the EZrSemIrOpcode of a typed scalar instruction.
 *  @return ZR_FALSE for every other instruction. */
TZrBool compiler_semir_typed_opcode(EZrInstructionCode opcode, TZrUInt32 *outSemIrOpcode);

#endif
