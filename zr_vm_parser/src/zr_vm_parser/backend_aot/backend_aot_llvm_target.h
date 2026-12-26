#ifndef ZR_VM_PARSER_BACKEND_AOT_LLVM_TARGET_H
#define ZR_VM_PARSER_BACKEND_AOT_LLVM_TARGET_H

#include "zr_vm_common/zr_common_conf.h"

/** @brief Layout of runtime values on the machine that will run the module.
 *
 * It equals the host layout unless the writer options name a 32-bit target. */
typedef struct SZrAotLlvmTargetLayout {
    TZrUInt32 pointerSize;
    TZrUInt32 valueSize;            /* SZrTypeValue */
    TZrUInt32 slotSize;             /* SZrTypeValueOnStack */
    TZrUInt32 slotValueOffset;
    TZrUInt32 valueFieldOffsets[7]; /* type, value, isGc, isNative, kind, control, weakRef */
    TZrUInt32 valueAlignment;
} SZrAotLlvmTargetLayout;

/** @brief Selects the layout for one module on this thread; pair with End.
 * @return False when the triple cannot be written into LLVM text. */
TZrBool backend_aot_llvm_target_begin(const TZrChar *targetTriple);
void backend_aot_llvm_target_end(void);

/** @brief Layout selected by Begin, or the host layout outside a module. */
const SZrAotLlvmTargetLayout *backend_aot_llvm_target_layout(void);

/** @brief True when the module runs on this machine, so offsets of runtime structures are those of this build. */
TZrBool backend_aot_llvm_target_is_host(void);

#endif
