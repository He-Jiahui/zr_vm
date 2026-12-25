#ifndef ZR_VM_CORE_JIT_ENTRY_H
#define ZR_VM_CORE_JIT_ENTRY_H
#include "zr_vm_core/conf.h"

/* Process-local ABI. Borrowed views end before the next VM poll. Only immutable
 * scalar copies may travel to the compiler. All PCs index original ExecBC. */
#define ZR_JIT_ENTRY_ABI 2u
#define ZR_JIT_MAX_SLOTS 64u
#define ZR_JIT_MAX_WORDS 512u
#define ZR_JIT_MAX_CONSTANTS 64u

typedef enum EZrJitExitKind {
    ZR_JIT_RETURN, ZR_JIT_RESUME_INTERPRETER, ZR_JIT_SAFEPOINT,
    ZR_JIT_THROW, ZR_JIT_TERMINATED, ZR_JIT_VM_CALL, ZR_JIT_REGION_END
} EZrJitExitKind;

typedef enum EZrJitEntryKind {
    ZR_JIT_METHOD, ZR_JIT_LOOP, ZR_JIT_POLL_RESUME, ZR_JIT_CALL_RESUME
} EZrJitEntryKind;
/* Only non-allocating, non-throwing leaf access to an existing integer field. */
typedef TZrUInt32 (*FZrJitField)(TZrPtr, TZrUInt32, TZrInt64 *);
typedef struct SZrJitExecutionContext {
    TZrInt64 slots[ZR_JIT_MAX_SLOTS];
    TZrUInt64 *edges; /* Taken, fallthrough pairs, indexed by source PC. */
    TZrUInt32 fuel;
    TZrUInt32 abi;
    TZrUInt32 startPc, entryKind;
    TZrUInt64 integers, writable;
    TZrPtr frame;
    FZrJitField field;
    TZrUInt32 fieldHits, fieldMisses;
    TZrBool (*prepare)(struct SZrJitExecutionContext *, TZrUInt64);
    TZrUInt64 receiverShape, callTarget, expectedShape;
    /* Called only on the execution thread. A null destination validates the
     * selected immutable literals against an already published snapshot. */
    TZrBool (*literals)(TZrPtr, TZrUInt64 mask, const TZrInt64 *expected, TZrInt64 *destination, TZrUInt64 *opaque);
} SZrJitExecutionContext;

typedef struct SZrJitExitState {
    TZrUInt64 written, nulls;
    TZrUInt32 resumePc; /* First unexecuted instruction, including VM return. */
    TZrUInt32 executed, kind;
} SZrJitExitState;

typedef EZrJitExitKind (*FZrJitEntry)(SZrJitExecutionContext *, SZrJitExitState *);

typedef struct SZrJitBodyView {
    const TZrInstruction *words;
    const TZrInt64 *constants;
    TZrUInt64 module, generation, signature, nullConstants;
    TZrUInt32 symbol, length, constantCount, slots, parameters;
    TZrUInt32 region; /* One plus original entry PC, zero for a closed scalar method. */
} SZrJitBodyView;

typedef TZrBool (*FZrJitDispatch)(TZrPtr, const SZrJitBodyView *, SZrJitExecutionContext *, SZrJitExitState *);
#endif
