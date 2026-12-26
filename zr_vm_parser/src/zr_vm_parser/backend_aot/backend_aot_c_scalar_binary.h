#ifndef ZR_VM_PARSER_BACKEND_AOT_C_SCALAR_BINARY_H
#define ZR_VM_PARSER_BACKEND_AOT_C_SCALAR_BINARY_H

#include <stdio.h>

#include "backend_aot/backend_aot_exec_ir.h"

/** @brief 尝试按 SemIR 类型和执行操作码生成标量算术；不匹配时交还通用 lowering。 */
TZrBool backend_aot_try_write_c_scalar_binary(FILE *file,
                                              const SZrAotExecIrFunction *functionIr,
                                              const SZrAotExecIrInstruction *semIrInstruction,
                                              const TZrInstruction *execInstruction,
                                              EZrStaticCType staticCType);

/** @brief Before a fused instruction reads its value slots, stores the operands that so far exist only as C locals. */
void backend_aot_write_c_fused_signed_sources(FILE *file,
                                              const SZrAotExecIrFunction *functionIr,
                                              const TZrInstruction *instruction,
                                              TZrUInt32 instructionIndex);

/** @brief After a fused instruction wrote its value slots, updates the C locals of those slots. */
void backend_aot_write_c_fused_signed_results(FILE *file,
                                              const SZrAotExecIrFunction *functionIr,
                                              const TZrInstruction *instruction);

#endif
