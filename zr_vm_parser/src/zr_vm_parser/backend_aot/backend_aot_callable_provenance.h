#ifndef ZR_VM_PARSER_BACKEND_AOT_CALLABLE_PROVENANCE_H
#define ZR_VM_PARSER_BACKEND_AOT_CALLABLE_PROVENANCE_H

#include "backend_aot/backend_aot_function_table.h"

/** @brief Function that a stack slot is certain to hold just before an instruction.
 *  @pre instructionLimit is at most function->instructionsLength.
 *  @return An index only when every path to the instruction, exception handlers included, leaves the same
 *          function in the slot; otherwise the invalid index, and the call must read the slot at run time. */
TZrUInt32 backend_aot_resolve_callable_slot_function_index_before_instruction(const SZrAotFunctionTable *table,
                                                                              SZrState *state,
                                                                              const SZrFunction *function,
                                                                              TZrUInt32 instructionLimit,
                                                                              TZrUInt32 slotIndex);

#endif
