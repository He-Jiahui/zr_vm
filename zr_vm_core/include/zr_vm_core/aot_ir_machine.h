#ifndef ZR_VM_CORE_AOT_IR_MACHINE_H
#define ZR_VM_CORE_AOT_IR_MACHINE_H

#include "zr_vm_core/aot_ir.h"
#include "zr_vm_core/machine_ir.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Signature of a lowered function: 1 when *out holds the result, 0 when the
 * function faulted (signed overflow, division by zero).  *out is then untouched;
 * the body has no side effects, so the caller can run the interpreter instead
 * and let it raise the exception. */
typedef TZrInt32 (*FZrAotIrInt64Entry)(TZrInt64 *out);

/*
 * Lowers one NOARGS_I64 function to platform IR and adds it to machine as an
 * exported function called symbol.
 *
 * Accepted: any verified control flow (branches, switches, loops, phis) over
 * signed 64-bit and comparison values.  Everything that needs the runtime
 * (memory tokens, GC roots, calls, capabilities, effects other than THROW)
 * returns ZR_AOT_IR_UNSUPPORTED with the instruction in diagnostic.
 *
 * Loops contain no safepoint poll, so a caller that needs one per iteration must
 * not use this entry.  Free machine after a failure; it may be partly built.
 */
ZR_CORE_API EZrAotIrStatus ZrCore_AotIr_LowerScalarToMachineIr(const SZrAotIrModule *module,
                                                               TZrUInt32 functionId,
                                                               const TZrChar *symbol,
                                                               SZrMirModule *machine,
                                                               SZrAotIrDiagnostic *diagnostic);

#ifdef __cplusplus
}
#endif

#endif /* ZR_VM_CORE_AOT_IR_MACHINE_H */
