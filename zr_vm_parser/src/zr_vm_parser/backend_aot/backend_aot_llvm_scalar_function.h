/* Emits a second version of each function that only computes with numbers and booleans. */
#ifndef ZR_VM_PARSER_BACKEND_AOT_LLVM_SCALAR_FUNCTION_H
#define ZR_VM_PARSER_BACKEND_AOT_LLVM_SCALAR_FUNCTION_H

#include "backend_aot/backend_aot_llvm_emitter.h"

/* Rises only: from no value yet, to one type, to a value the scalar version does not hold. */
typedef enum EZrAotLlvmScalarType {
    ZR_AOT_LLVM_SCALAR_NONE = 0,
    ZR_AOT_LLVM_SCALAR_INT,
    ZR_AOT_LLVM_SCALAR_BOOL,
    ZR_AOT_LLVM_SCALAR_FLOAT,
    ZR_AOT_LLVM_SCALAR_OTHER
} EZrAotLlvmScalarType;

#define ZR_AOT_LLVM_SCALAR_MAX_PARAMETERS 16u

typedef struct SZrAotLlvmScalarFunction {
    const SZrFunction *function;
    TZrUInt32 *callees; /* per instruction: the flat index it calls, or the invalid index */
    TZrBool eligible;
    TZrBool hasCalls;
    TZrUInt8 result; /* EZrAotLlvmScalarType */
    TZrUInt8 parameters[ZR_AOT_LLVM_SCALAR_MAX_PARAMETERS];
} SZrAotLlvmScalarFunction;

/** @brief The scalar functions of one module, indexed by flat function index. */
typedef struct SZrAotLlvmScalarFunctions {
    SZrAotLlvmScalarFunction *functions;
    TZrUInt32 count;
    TZrBool any;
} SZrAotLlvmScalarFunctions;

/** @brief Finds the scalar functions of a module. Free the result in every case. */
TZrBool backend_aot_llvm_scalar_functions_init(SZrAotLlvmScalarFunctions *functions,
                                               SZrState *state,
                                               const SZrAotFunctionTable *table);
void backend_aot_llvm_scalar_functions_free(SZrAotLlvmScalarFunctions *functions);
/** @brief Writes their definitions, before any function that calls them. */
TZrBool backend_aot_llvm_write_scalar_functions(FILE *file, const SZrAotLlvmScalarFunctions *functions);
/** @brief The scalar function that a call instruction certainly calls with matching arguments, or null. */
const SZrAotLlvmScalarFunction *backend_aot_llvm_scalar_call_target(const SZrAotLlvmScalarFunctions *functions,
                                                                    SZrState *state,
                                                                    const SZrAotFunctionTable *table,
                                                                    const SZrFunction *caller,
                                                                    TZrUInt32 instructionIndex,
                                                                    TZrUInt32 *outFlatIndex);
EZrValueType backend_aot_llvm_scalar_value_type(TZrUInt8 type);

/** @brief A call as its bytecode states it: the result slot, the callee's slot and the argument count. */
typedef struct SZrAotLlvmScalarCallSite {
    TZrUInt32 destination;
    TZrUInt32 callee;
    TZrUInt32 argumentCount;
    TZrBool isTail;
} SZrAotLlvmScalarCallSite;
TZrBool backend_aot_llvm_scalar_call_site(const TZrInstruction *instruction, SZrAotLlvmScalarCallSite *outSite);

/* Loop passes and calls between two polls. A pass is a few machine instructions. */
#define ZR_AOT_LLVM_SCALAR_POLL_INTERVAL 1024u
/* A scalar function reports nothing to a debugger, so any hook needs the ordinary version. */
#define ZR_AOT_LLVM_SCALAR_HOOKS                                                                                       \
    ((TZrUInt32)(ZR_DEBUG_HOOK_MASK_CALL | ZR_DEBUG_HOOK_MASK_RETURN | ZR_DEBUG_HOOK_MASK_LINE | ZR_DEBUG_HOOK_MASK_COUNT))

/* Bytes of native stack that one entry from ordinary code may claim. Functions claim several times what they use,
 * and a thread's stack may be only 1 MiB. */
#define ZR_AOT_LLVM_SCALAR_STACK_BYTES (256u * 1024u)

#endif
