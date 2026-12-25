#ifndef ZR_VM_CORE_MACHINE_INTERNAL_H
#define ZR_VM_CORE_MACHINE_INTERNAL_H

#include "zr_vm_core/machine_code.h"

#include <stdint.h>
#include <string.h>

#define ZR_MACHINE_TEXT_ALIGN 16u

EZrMachineStatus zr_machine_fail(SZrMachineDiagnostic *diagnostic, EZrMachineStatus status,
                                 TZrUInt32 function, TZrUInt32 instruction, const TZrChar *message);
EZrMachineStatus zr_machine_succeed(SZrMachineDiagnostic *diagnostic);

/* Grows *items to hold needed elements, doubling the capacity. */
TZrBool zr_machine_reserve(void **items, TZrUInt32 *capacity, TZrUInt32 needed, TZrSize itemSize);

void zr_machine_buffer_append(SZrMachineBuffer *buffer, const void *bytes, TZrSize size);
void zr_machine_buffer_zero(SZrMachineBuffer *buffer, TZrSize size);
void zr_machine_buffer_align(SZrMachineBuffer *buffer, TZrSize align, TZrByte fill);
void zr_machine_buffer_int(SZrMachineBuffer *buffer, TZrUInt64 value, TZrUInt32 size);
void zr_machine_buffer_patch(SZrMachineBuffer *buffer, TZrSize offset, TZrUInt64 value, TZrUInt32 size);
void zr_machine_buffer_free(SZrMachineBuffer *buffer);

/* Operands read by an instruction: a, b, c, then call arguments. */
static inline TZrUInt32 zr_mir_use_count(const SZrMirInstruction *ins) {
    return 3u + (ins->opcode == ZR_MIR_OP_CALL ? ins->extraCount : 0u);
}

static inline const SZrMirOperand *zr_mir_use(const SZrMirFunction *function,
                                              const SZrMirInstruction *ins, TZrUInt32 index) {
    switch (index) {
        case 0u: return &ins->a;
        case 1u: return &ins->b;
        case 2u: return &ins->c;
        default: return &function->extras[ins->extraStart + index - 3u].operand;
    }
}

static inline TZrBool zr_mir_is_terminator(EZrMirOpcode opcode) {
    return (TZrBool)(opcode >= ZR_MIR_OP_BR && opcode <= ZR_MIR_OP_UNREACHABLE);
}

static inline TZrBool zr_mir_is_overflow(EZrMirOpcode opcode) {
    return (TZrBool)(opcode >= ZR_MIR_OP_SADD_OVERFLOW && opcode <= ZR_MIR_OP_UMUL_OVERFLOW);
}

static inline TZrUInt32 zr_mir_type_size(EZrMirType type) {
    switch (type) {
        case ZR_MIR_TYPE_I1:
        case ZR_MIR_TYPE_I8: return 1u;
        case ZR_MIR_TYPE_I16: return 2u;
        case ZR_MIR_TYPE_I32: return 4u;
        case ZR_MIR_TYPE_I64:
        case ZR_MIR_TYPE_PTR:
        case ZR_MIR_TYPE_F64: return 8u;
        default: return 0u;
    }
}

/* Immediate as held in a register: zero-extended from the width of its type. */
static inline TZrUInt64 zr_mir_immediate(EZrMirType type, TZrInt64 value) {
    switch (type) {
        case ZR_MIR_TYPE_I1: return (TZrUInt64)value & 1u;
        case ZR_MIR_TYPE_I8: return (TZrUInt64)value & 0xFFu;
        case ZR_MIR_TYPE_I16: return (TZrUInt64)value & 0xFFFFu;
        case ZR_MIR_TYPE_I32: return (TZrUInt64)value & 0xFFFFFFFFu;
        default: return (TZrUInt64)value;
    }
}

/* Live ranges in instruction order.  Instruction i reads at 2i+2 and writes at
 * 2i+3; parameters are written at 1.  start is zero for an unused register. */
typedef struct SZrMachineLiveRange {
    TZrUInt32 start;
    TZrUInt32 end;
    TZrUInt32 useCount;
} SZrMachineLiveRange;

EZrMachineStatus zr_machine_live_ranges(const SZrMirFunction *function, TZrUInt32 functionIndex,
                                        SZrMachineLiveRange **ranges,
                                        SZrMachineDiagnostic *diagnostic);

/* Register numbers are the hardware encodings; masks select allocatable ones. */
typedef struct SZrMachineRegisterSet {
    TZrUInt32 callerSaved;      /* general registers clobbered by calls */
    TZrUInt32 calleeSaved;
    TZrUInt32 floatCallerSaved;
} SZrMachineRegisterSet;

#define ZR_MACHINE_NO_REGISTER ((TZrByte)0xFFu)

typedef struct SZrMachineLocation {
    TZrByte reg;                /* general or float register by type, or none */
    TZrUInt32 slot;             /* spill slot index when reg is none */
} SZrMachineLocation;

typedef struct SZrMachineAllocation {
    SZrMachineLocation *locations;
    SZrMachineLiveRange *ranges;
    TZrUInt32 spillSlotCount;   /* eight bytes each */
    TZrUInt32 usedCalleeSaved;
} SZrMachineAllocation;

EZrMachineStatus zr_machine_allocate(const SZrMirFunction *function, TZrUInt32 functionIndex,
                                     const SZrMachineRegisterSet *registers,
                                     SZrMachineAllocation *allocation,
                                     SZrMachineDiagnostic *diagnostic);
void zr_machine_allocation_free(SZrMachineAllocation *allocation);

/* Frame offsets are relative to the stack pointer after the prologue. */
typedef struct SZrMachineFrame {
    TZrUInt32 outgoingSize;     /* call argument area at offset zero */
    TZrUInt32 spillBase;
    TZrUInt32 *objectOffsets;
    TZrUInt32 size;             /* multiple of 16 */
    TZrUInt32 savedCount;
    TZrByte saved[ZR_MACHINE_MAX_SAVED_REGISTERS];
} SZrMachineFrame;

typedef struct SZrMachineFixup {
    TZrUInt32 offset;
    TZrUInt32 block;
    TZrUInt32 kind;             /* encoder specific */
    TZrUInt32 base;
} SZrMachineFixup;

/* State shared by the encoders while one function is emitted. */
typedef struct SZrMachineEmitter {
    const SZrMirModule *module;
    const SZrMirFunction *function;
    TZrUInt32 functionIndex;
    TZrUInt32 instructionIndex;
    SZrMachineObject *object;
    SZrMachineBuffer *text;
    TZrUInt32 functionStart;
    SZrMachineAllocation allocation;
    SZrMachineFrame frame;
    TZrUInt32 *blockOffsets;
    SZrMachineFixup *fixups;
    TZrUInt32 fixupCount;
    TZrUInt32 fixupCapacity;
    TZrUInt32 pendingCompare;   /* encoder condition folded into the next branch, or none */
    TZrUInt32 nextBlock;        /* block emitted after the current one, or none */
    EZrMachineStatus status;
    SZrMachineDiagnostic *diagnostic;
} SZrMachineEmitter;

void zr_machine_emit_fail(SZrMachineEmitter *emitter, EZrMachineStatus status, const TZrChar *message);
void zr_machine_emit_fixup(SZrMachineEmitter *emitter, TZrUInt32 offset, TZrUInt32 block,
                           TZrUInt32 kind, TZrUInt32 base);
void zr_machine_emit_relocation(SZrMachineEmitter *emitter, EZrMachineRelocationKind kind,
                                TZrUInt32 offset, TZrUInt32 symbol, TZrInt64 addend);
/* Appends span + 1 zeroed 32-bit entries at table with fixups for each case. */
void zr_machine_emit_jump_table(SZrMachineEmitter *emitter, const SZrMirInstruction *ins, TZrUInt64 lowest,
                                TZrUInt32 span, TZrUInt32 table, TZrUInt32 fixupKind);
/* True when the cases are dense enough for a table; also returns their bounds. */
TZrBool zr_machine_switch_is_dense(const SZrMachineEmitter *emitter, const SZrMirInstruction *ins,
                                   TZrUInt64 *lowest, TZrUInt32 *span);
/* Lays out outgoing area, spills, frame objects and saved registers. */
void zr_machine_layout_frame(SZrMachineEmitter *emitter, TZrUInt32 outgoingSize);
/* True when the flag result of ins is consumed only by the branch that follows it. */
TZrBool zr_machine_folds_into_branch(const SZrMachineEmitter *emitter, TZrUInt32 instructionIndex,
                                     TZrUInt32 flagRegister);

/* One pending register or immediate move.  Used for arguments and parameters. */
typedef struct SZrMachineMove {
    TZrByte destination;
    TZrByte source;             /* register, or none when operand holds the source */
    SZrMirOperand operand;
    EZrMirType type;
} SZrMachineMove;

typedef void (*FZrMachineEmitMove)(SZrMachineEmitter *emitter, TZrByte destination, TZrByte source);

/* Orders register moves so that no source is overwritten; cycles go through scratch. */
void zr_machine_parallel_moves(SZrMachineEmitter *emitter, SZrMachineMove *moves, TZrUInt32 count,
                               TZrByte scratch, FZrMachineEmitMove emitMove);

void zr_machine_x64_registers(EZrMachineOs os, SZrMachineRegisterSet *registers);
void zr_machine_x64_emit_function(SZrMachineEmitter *emitter);
void zr_machine_arm64_registers(EZrMachineOs os, SZrMachineRegisterSet *registers);
void zr_machine_arm64_emit_function(SZrMachineEmitter *emitter);

/* Windows UNWIND_INFO for one function, padded to four bytes. */
void zr_machine_windows_unwind(const SZrMachineUnwind *unwind, SZrMachineBuffer *xdata);

/* Object writers append a complete file to an empty buffer. */
EZrMachineStatus zr_machine_write_elf(const SZrMachineObject *object, SZrMachineBuffer *file,
                                      SZrMachineDiagnostic *diagnostic);
EZrMachineStatus zr_machine_write_coff(const SZrMachineObject *object, SZrMachineBuffer *file,
                                       SZrMachineDiagnostic *diagnostic);
EZrMachineStatus zr_machine_write_macho(const SZrMachineObject *object, SZrMachineBuffer *file,
                                        SZrMachineDiagnostic *diagnostic);

#endif /* ZR_VM_CORE_MACHINE_INTERNAL_H */
