#ifndef ZR_VM_CORE_MACHINE_CODE_H
#define ZR_VM_CORE_MACHINE_CODE_H

/*
 * Target encoders for the platform IR in machine_ir.h.
 *
 * Compile produces one position-independent object image.  AOT serializes it as
 * an ELF, COFF or Mach-O relocatable file; the JIT maps the same image into
 * executable memory.  Neither path needs a C compiler or LLVM.
 */

#include "zr_vm_core/machine_ir.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum EZrMachineArch {
    ZR_MACHINE_ARCH_NONE = 0,
    ZR_MACHINE_ARCH_X86_64,
    ZR_MACHINE_ARCH_AARCH64
} EZrMachineArch;

typedef enum EZrMachineOs {
    ZR_MACHINE_OS_NONE = 0,
    ZR_MACHINE_OS_LINUX,    /* ELF, System V or AAPCS64 calls */
    ZR_MACHINE_OS_DARWIN,   /* Mach-O */
    ZR_MACHINE_OS_WINDOWS   /* COFF, x86-64 only */
} EZrMachineOs;

typedef struct SZrMachineTarget {
    EZrMachineArch arch;
    EZrMachineOs os;
} SZrMachineTarget;

typedef enum EZrMachineSection {
    ZR_MACHINE_SECTION_UNDEFINED = 0,
    ZR_MACHINE_SECTION_TEXT,
    ZR_MACHINE_SECTION_RODATA,
    ZR_MACHINE_SECTION_RELRO,   /* constant data that contains addresses */
    ZR_MACHINE_SECTION_COUNT
} EZrMachineSection;

typedef enum EZrMachineRelocationKind {
    ZR_MACHINE_RELOCATION_ABS64 = 0,
    ZR_MACHINE_RELOCATION_X64_CALL,       /* rel32 of a call instruction */
    ZR_MACHINE_RELOCATION_X64_PC32,       /* rel32 of a rip-relative operand */
    ZR_MACHINE_RELOCATION_ARM64_CALL26,
    ZR_MACHINE_RELOCATION_ARM64_PAGE21,
    ZR_MACHINE_RELOCATION_ARM64_PAGEOFF12
} EZrMachineRelocationKind;

typedef struct SZrMachineBuffer {
    TZrByte *bytes;
    TZrSize size;
    TZrSize capacity;
    TZrBool outOfMemory;
} SZrMachineBuffer;

typedef struct SZrMachineRelocation {
    EZrMachineSection section;
    EZrMachineRelocationKind kind;
    TZrUInt32 offset;
    TZrUInt32 symbol;
    TZrInt64 addend;
} SZrMachineRelocation;

typedef struct SZrMachineSymbol {
    TZrChar *name;
    EZrMachineSection section;
    TZrUInt32 offset;
    TZrUInt32 size;
    TZrBool exported;
    TZrBool isFunction;
} SZrMachineSymbol;

#define ZR_MACHINE_MAX_SAVED_REGISTERS 12u

/* Fixed prologue shape: save the frame pointer, allocate, store saved registers. */
typedef struct SZrMachineUnwind {
    TZrUInt32 symbol;
    TZrUInt32 start;
    TZrUInt32 size;
    TZrUInt32 frameSize;        /* bytes below the saved frame pointer */
    TZrUInt32 prologueSize;
    TZrUInt32 framePushEnd;     /* prologue offset after the frame pointer is saved */
    TZrUInt32 frameSetEnd;      /* prologue offset after the frame pointer is set */
    TZrUInt32 allocationEnd;    /* prologue offset after the stack allocation */
    TZrUInt32 savedCount;
    TZrByte savedRegisters[ZR_MACHINE_MAX_SAVED_REGISTERS]; /* k is at frame - 8 * (k + 1) */
    TZrByte savedEnd[ZR_MACHINE_MAX_SAVED_REGISTERS];       /* prologue offset after store k */
} SZrMachineUnwind;

typedef struct SZrMachineObject {
    SZrMachineTarget target;
    SZrMachineBuffer sections[ZR_MACHINE_SECTION_COUNT];
    SZrMachineSymbol *symbols;  /* same indices as the source module */
    TZrUInt32 symbolCount;
    SZrMachineRelocation *relocations;
    TZrUInt32 relocationCount;
    TZrUInt32 relocationCapacity;
    SZrMachineUnwind *unwinds;
    TZrUInt32 unwindCount;
} SZrMachineObject;

/* False when this process cannot run any in-tree target. */
ZR_CORE_API TZrBool ZrCore_MachineTarget_Host(SZrMachineTarget *target);
/* Accepts x86_64/amd64/aarch64/arm64 triples for linux, darwin/macos and windows. */
ZR_CORE_API TZrBool ZrCore_MachineTarget_FromTriple(const TZrChar *triple,
                                                    SZrMachineTarget *target);
/* Static canonical triple, or null for an unsupported pair. */
ZR_CORE_API const TZrChar *ZrCore_MachineTarget_Triple(const SZrMachineTarget *target);

/* Verifies and compiles.  object must be zeroed or freed; it is left empty on failure. */
ZR_CORE_API EZrMachineStatus ZrCore_MachineCode_Compile(const SZrMirModule *module,
                                                        const SZrMachineTarget *target,
                                                        SZrMachineObject *object,
                                                        SZrMachineDiagnostic *diagnostic);
ZR_CORE_API void ZrCore_MachineObject_Free(SZrMachineObject *object);
/* The caller frees *bytes with free(). */
ZR_CORE_API EZrMachineStatus ZrCore_MachineObject_Serialize(const SZrMachineObject *object,
                                                            TZrByte **bytes,
                                                            TZrSize *size,
                                                            SZrMachineDiagnostic *diagnostic);

/* Executable image for the current process.  Pages are written first and then
 * made read-execute; they are never writable and executable together. */
typedef struct SZrMachineExecutable SZrMachineExecutable;
typedef TZrPtr (*FZrMachineResolveSymbol)(const TZrChar *name, TZrPtr userData);

ZR_CORE_API EZrMachineStatus ZrCore_MachineExecutable_Load(const SZrMachineObject *object,
                                                           FZrMachineResolveSymbol resolve,
                                                           TZrPtr userData,
                                                           SZrMachineExecutable **executable,
                                                           SZrMachineDiagnostic *diagnostic);
ZR_CORE_API TZrPtr ZrCore_MachineExecutable_Find(const SZrMachineExecutable *executable,
                                                 const TZrChar *name);
/* No call into the image may be active. */
ZR_CORE_API void ZrCore_MachineExecutable_Free(SZrMachineExecutable *executable);

#ifdef __cplusplus
}
#endif

#endif /* ZR_VM_CORE_MACHINE_CODE_H */
