#ifndef ZR_VM_CORE_MACHINE_IR_H
#define ZR_VM_CORE_MACHINE_IR_H

/*
 * Platform IR shared by every machine-code producer.
 *
 * AOT and JIT both lower into this representation, and one set of target
 * encoders (machine_code.h) turns it into instructions.  It is deliberately
 * low level: virtual registers, explicit memory operations, calls with a C
 * calling convention, and named module symbols.  VM semantics (safepoints,
 * exception transitions, ownership) are expressed by the producer as ordinary
 * calls to the runtime ABI, so nothing in here depends on the VM object model.
 *
 * Values narrower than 64 bits are held zero-extended.  Virtual registers may
 * be assigned more than once; producers lower SSA phis to MOV on each edge.
 */

#include "zr_vm_core/conf.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ZR_MIR_ID_NONE ((TZrUInt32)0xFFFFFFFFu)

typedef enum EZrMirType {
    ZR_MIR_TYPE_VOID = 0,
    ZR_MIR_TYPE_I1,
    ZR_MIR_TYPE_I8,
    ZR_MIR_TYPE_I16,
    ZR_MIR_TYPE_I32,
    ZR_MIR_TYPE_I64,
    ZR_MIR_TYPE_PTR,
    ZR_MIR_TYPE_F64
} EZrMirType;

typedef enum EZrMirOpcode {
    ZR_MIR_OP_NOP = 0,
    ZR_MIR_OP_MOV,          /* dst = a */
    ZR_MIR_OP_ADD,          /* dst = a op b, on I32, I64 or PTR */
    ZR_MIR_OP_SUB,
    ZR_MIR_OP_MUL,
    ZR_MIR_OP_SDIV,         /* divisor zero and MIN / -1 must be guarded by the producer */
    ZR_MIR_OP_UDIV,
    ZR_MIR_OP_SREM,
    ZR_MIR_OP_UREM,
    ZR_MIR_OP_AND,          /* also valid on I1 */
    ZR_MIR_OP_OR,
    ZR_MIR_OP_XOR,
    ZR_MIR_OP_SHL,          /* shift count must be below the operand width */
    ZR_MIR_OP_LSHR,
    ZR_MIR_OP_ASHR,
    ZR_MIR_OP_SADD_OVERFLOW, /* dst = wrapped I64 result, dst2 = I1 overflow */
    ZR_MIR_OP_SSUB_OVERFLOW,
    ZR_MIR_OP_SMUL_OVERFLOW,
    ZR_MIR_OP_UADD_OVERFLOW,
    ZR_MIR_OP_USUB_OVERFLOW,
    ZR_MIR_OP_UMUL_OVERFLOW,
    ZR_MIR_OP_FADD,
    ZR_MIR_OP_FSUB,
    ZR_MIR_OP_FMUL,
    ZR_MIR_OP_FDIV,
    ZR_MIR_OP_FNEG,
    ZR_MIR_OP_ICMP,         /* I1 dst = a predicate b; type is the operand type */
    ZR_MIR_OP_FCMP,
    ZR_MIR_OP_SELECT,       /* dst = a ? b : c */
    ZR_MIR_OP_ZEXT,         /* conversions read sourceType and produce type */
    ZR_MIR_OP_SEXT,
    ZR_MIR_OP_TRUNC,
    ZR_MIR_OP_BITCAST,
    ZR_MIR_OP_SITOFP,
    ZR_MIR_OP_UITOFP,
    ZR_MIR_OP_FPTOSI,
    ZR_MIR_OP_FPTOUI,
    ZR_MIR_OP_LOAD,         /* dst = *(type *)(a + offset) */
    ZR_MIR_OP_STORE,        /* *(type *)(b + offset) = a */
    ZR_MIR_OP_COPY,         /* copy offset bytes from b to a; equal or disjoint ranges */
    ZR_MIR_OP_CALL,         /* dst = a(extra operands); a is a symbol or an address */
    ZR_MIR_OP_BR,           /* target0 */
    ZR_MIR_OP_CONDBR,       /* a ? target0 : target1 */
    ZR_MIR_OP_SWITCH,       /* a on type I32/I64, default target0, extra cases */
    ZR_MIR_OP_RET,          /* a, or no operand for VOID */
    ZR_MIR_OP_UNREACHABLE,
    ZR_MIR_OP_COUNT
} EZrMirOpcode;

/* Ordered predicates are false when an operand is NaN; FNE is unordered. */
typedef enum EZrMirPredicate {
    ZR_MIR_EQ = 0,
    ZR_MIR_NE,
    ZR_MIR_SLT,
    ZR_MIR_SLE,
    ZR_MIR_SGT,
    ZR_MIR_SGE,
    ZR_MIR_ULT,
    ZR_MIR_ULE,
    ZR_MIR_UGT,
    ZR_MIR_UGE,
    ZR_MIR_FEQ,
    ZR_MIR_FNE,
    ZR_MIR_FLT,
    ZR_MIR_FLE,
    ZR_MIR_FGT,
    ZR_MIR_FGE
} EZrMirPredicate;

typedef enum EZrMirOperandKind {
    ZR_MIR_OPERAND_NONE = 0,
    ZR_MIR_OPERAND_REG,     /* index = virtual register */
    ZR_MIR_OPERAND_IMM,     /* imm = integer value or F64 bit pattern */
    ZR_MIR_OPERAND_SYMBOL,  /* address of module symbol index */
    ZR_MIR_OPERAND_FRAME    /* address of frame object index, plus imm bytes */
} EZrMirOperandKind;

typedef struct SZrMirOperand {
    EZrMirOperandKind kind;
    TZrUInt32 index;
    TZrInt64 imm;
} SZrMirOperand;

/* Call argument or switch case, stored in the function's extra pool. */
typedef struct SZrMirExtra {
    SZrMirOperand operand;  /* argument value, or IMM case value */
    EZrMirType type;
    TZrUInt32 target;       /* switch only */
} SZrMirExtra;

typedef struct SZrMirInstruction {
    EZrMirOpcode opcode;
    EZrMirType type;
    EZrMirType sourceType;
    EZrMirPredicate predicate;
    TZrUInt32 dst;
    TZrUInt32 dst2;
    SZrMirOperand a;
    SZrMirOperand b;
    SZrMirOperand c;
    TZrInt64 offset;
    TZrUInt32 target0;
    TZrUInt32 target1;
    TZrUInt32 extraStart;
    TZrUInt32 extraCount;
} SZrMirInstruction;

typedef struct SZrMirBlock {
    TZrUInt32 firstInstruction;
    TZrUInt32 instructionCount;
    TZrBool placed;
} SZrMirBlock;

typedef struct SZrMirFrameObject {
    TZrUInt32 size;
    TZrUInt32 align;        /* at most 16 */
} SZrMirFrameObject;

typedef struct SZrMirFunction {
    TZrUInt32 symbol;
    EZrMirType returnType;
    TZrUInt32 parameterCount; /* parameters are virtual registers 0..N-1 */
    EZrMirType *regTypes;
    TZrUInt32 regCount;
    TZrUInt32 regCapacity;
    SZrMirFrameObject *frameObjects;
    TZrUInt32 frameObjectCount;
    TZrUInt32 frameObjectCapacity;
    SZrMirBlock *blocks;
    TZrUInt32 blockCount;
    TZrUInt32 blockCapacity;
    TZrUInt32 *blockOrder;  /* emission order; the first entry is the entry block */
    TZrUInt32 blockOrderCount;
    TZrUInt32 blockOrderCapacity;
    SZrMirInstruction *instructions;
    TZrUInt32 instructionCount;
    TZrUInt32 instructionCapacity;
    SZrMirExtra *extras;
    TZrUInt32 extraCount;
    TZrUInt32 extraCapacity;
    TZrBool outOfMemory;
} SZrMirFunction;

typedef struct SZrMirDataRelocation {
    TZrUInt32 offset;       /* eight-byte absolute address */
    TZrUInt32 symbol;
    TZrInt64 addend;
} SZrMirDataRelocation;

typedef struct SZrMirData {
    TZrUInt32 symbol;
    TZrByte *bytes;
    TZrSize size;
    TZrUInt32 align;
    SZrMirDataRelocation *relocations;
    TZrUInt32 relocationCount;
    TZrUInt32 relocationCapacity;
} SZrMirData;

typedef enum EZrMirSymbolKind {
    ZR_MIR_SYMBOL_UNDEFINED = 0, /* resolved by the linker or the JIT loader */
    ZR_MIR_SYMBOL_FUNCTION,
    ZR_MIR_SYMBOL_DATA
} EZrMirSymbolKind;

typedef struct SZrMirSymbol {
    TZrChar *name;
    EZrMirSymbolKind kind;
    TZrBool exported;
    TZrUInt32 definition;   /* function or data index */
} SZrMirSymbol;

/* Owns every array it points to.  Zero-initialize, then release with Free. */
typedef struct SZrMirModule {
    SZrMirSymbol *symbols;
    TZrUInt32 symbolCount;
    TZrUInt32 symbolCapacity;
    TZrUInt32 *symbolBuckets;
    TZrUInt32 symbolBucketCount;
    SZrMirFunction **functions; /* individually allocated, stable addresses */
    TZrUInt32 functionCount;
    TZrUInt32 functionCapacity;
    SZrMirData *data;
    TZrUInt32 dataCount;
    TZrUInt32 dataCapacity;
    TZrBool outOfMemory;
} SZrMirModule;

typedef enum EZrMachineStatus {
    ZR_MACHINE_OK = 0,
    ZR_MACHINE_INVALID_ARGUMENT,
    ZR_MACHINE_OUT_OF_MEMORY,
    ZR_MACHINE_INVALID_IR,
    ZR_MACHINE_SYNTAX,
    ZR_MACHINE_UNSUPPORTED,
    ZR_MACHINE_UNSUPPORTED_TARGET,
    ZR_MACHINE_RANGE,
    ZR_MACHINE_UNRESOLVED_SYMBOL,
    ZR_MACHINE_SYSTEM
} EZrMachineStatus;

typedef struct SZrMachineDiagnostic {
    EZrMachineStatus status;
    TZrUInt32 line;         /* textual input only, one based */
    TZrUInt32 function;     /* module function index, or ZR_MIR_ID_NONE */
    TZrUInt32 instruction;  /* function instruction index, or ZR_MIR_ID_NONE */
    TZrChar message[160];
} SZrMachineDiagnostic;

ZR_CORE_API const TZrChar *ZrCore_Machine_StatusName(EZrMachineStatus status);

/* Builder.  Allocation failures are sticky: calls keep returning safe values
 * and ZrCore_MachineIr_Verify reports ZR_MACHINE_OUT_OF_MEMORY. */
ZR_CORE_API void ZrCore_MachineIr_Free(SZrMirModule *module);
ZR_CORE_API TZrUInt32 ZrCore_MachineIr_Symbol(SZrMirModule *module, const TZrChar *name);
/* Returns null when the name is already defined or allocation fails. */
ZR_CORE_API SZrMirFunction *ZrCore_MachineIr_AddFunction(SZrMirModule *module,
                                                         const TZrChar *name,
                                                         TZrBool exported,
                                                         EZrMirType returnType,
                                                         const EZrMirType *parameterTypes,
                                                         TZrUInt32 parameterCount);
/* Copies size bytes; a null source produces zeroed storage. */
ZR_CORE_API SZrMirData *ZrCore_MachineIr_AddData(SZrMirModule *module,
                                                 const TZrChar *name,
                                                 TZrBool exported,
                                                 const TZrByte *bytes,
                                                 TZrSize size,
                                                 TZrUInt32 align);
ZR_CORE_API TZrBool ZrCore_MachineIr_AddDataRelocation(SZrMirModule *module,
                                                       SZrMirData *data,
                                                       TZrUInt32 offset,
                                                       TZrUInt32 symbol,
                                                       TZrInt64 addend);
ZR_CORE_API TZrUInt32 ZrCore_MachineIr_NewReg(SZrMirFunction *function, EZrMirType type);
ZR_CORE_API TZrUInt32 ZrCore_MachineIr_NewFrameObject(SZrMirFunction *function,
                                                      TZrUInt32 size,
                                                      TZrUInt32 align);
ZR_CORE_API TZrUInt32 ZrCore_MachineIr_NewBlock(SZrMirFunction *function);
/* Places a block; following instructions are appended to it. */
ZR_CORE_API void ZrCore_MachineIr_BeginBlock(SZrMirFunction *function, TZrUInt32 block);
/* Appends a zeroed instruction with no destinations or targets.  The pointer
 * stays valid until the next append; it is never null. */
ZR_CORE_API SZrMirInstruction *ZrCore_MachineIr_Append(SZrMirFunction *function,
                                                       EZrMirOpcode opcode,
                                                       EZrMirType type);
/* Adds one argument or case to the most recently appended instruction. */
ZR_CORE_API void ZrCore_MachineIr_AppendExtra(SZrMirFunction *function,
                                              SZrMirOperand operand,
                                              EZrMirType type,
                                              TZrUInt32 target);

ZR_CORE_API SZrMirOperand ZrCore_MachineIr_Reg(TZrUInt32 reg);
ZR_CORE_API SZrMirOperand ZrCore_MachineIr_Imm(TZrInt64 value);
ZR_CORE_API SZrMirOperand ZrCore_MachineIr_SymbolAddress(TZrUInt32 symbol);
ZR_CORE_API SZrMirOperand ZrCore_MachineIr_FrameAddress(TZrUInt32 object, TZrInt64 offset);

/* Checks operand kinds, types, block structure, and that every register is
 * defined before it can be read along every path from the entry. */
ZR_CORE_API EZrMachineStatus ZrCore_MachineIr_Verify(const SZrMirModule *module,
                                                     SZrMachineDiagnostic *diagnostic);

/*
 * Textual form.  Parse accepts the subset of LLVM assembly that the AOT
 * lowering writes, so one lowering feeds both the in-tree encoders and LLVM.
 * Any construct outside the subset is an error with a line number, never a
 * silent skip.  Pointers are eight bytes.
 */
ZR_CORE_API EZrMachineStatus ZrCore_MachineIr_ParseText(const TZrChar *text,
                                                        TZrSize length,
                                                        SZrMirModule *module,
                                                        SZrMachineDiagnostic *diagnostic);
/* Writes a verified module as LLVM assembly with opaque pointers.  targetTriple
 * may be null.  The caller frees *text with free(). */
ZR_CORE_API EZrMachineStatus ZrCore_MachineIr_WriteLlvm(const SZrMirModule *module,
                                                        const TZrChar *targetTriple,
                                                        TZrChar **text,
                                                        TZrSize *length,
                                                        SZrMachineDiagnostic *diagnostic);

#ifdef __cplusplus
}
#endif

#endif /* ZR_VM_CORE_MACHINE_IR_H */
