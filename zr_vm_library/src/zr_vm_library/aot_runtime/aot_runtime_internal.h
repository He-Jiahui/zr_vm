#ifndef ZR_VM_LIBRARY_AOT_RUNTIME_INTERNAL_H
#define ZR_VM_LIBRARY_AOT_RUNTIME_INTERNAL_H

#include "zr_vm_library/aot_runtime.h"

struct SZrGlobalState;
struct SZrState;

typedef struct SZrLibraryAotRuntimeState SZrLibraryAotRuntimeState;

/* 静态直调在生成代码给出的 thunk 与运行时元数据函数之间做同一性门禁；
 * PrepareStaticDirectCall 只能在两张表仍对应同一个函数时跳过通用分派。 */
static inline TZrBool aot_runtime_static_direct_call_identity_matches(
        const ZrAotGeneratedFrame *frame,
        TZrUInt32 calleeFunctionIndex,
        const struct SZrFunction *metadataFunction,
        FZrAotEntryThunk calleeThunk) {
    if (frame == ZR_NULL || metadataFunction == ZR_NULL || calleeThunk == ZR_NULL ||
        frame->functionTable == ZR_NULL || frame->functionThunks == ZR_NULL ||
        calleeFunctionIndex >= frame->functionCount ||
        calleeFunctionIndex >= frame->functionThunkCount) {
        return ZR_FALSE;
    }

    return (TZrBool)(
            frame->functionTable[calleeFunctionIndex] == metadataFunction &&
            frame->functionThunks[calleeFunctionIndex] == calleeThunk);
}

/* 项目 AOT 状态由 global->userData 中的 project 持有，返回值仅在项目释放前有效。 */
SZrLibraryAotRuntimeState *aot_runtime_get_state_from_global(struct SZrGlobalState *global);

/* 共用的诊断出口：写项目最近错误，并在 VM 尚正常时置运行错误状态。 */
void aot_runtime_fail(struct SZrState *state,
                      SZrLibraryAotRuntimeState *runtimeState,
                      const TZrChar *format,
                      ...);

/* Raise an arithmetic fault from a helper. Always returns false: a handler in
 * this frame is left in frame->arithmeticResume for the generated failure edge,
 * and an unhandled fault does not return. */
TZrBool aot_runtime_arithmetic_fault(struct SZrState *state,
                                     ZrAotGeneratedFrame *frame,
                                     EZrAotArithmeticFault kind);

/* Copy one value into a null call-window slot. */
void aot_runtime_copy_direct_call_staging_value(struct SZrState *state,
                                                SZrTypeValue *destination,
                                                const SZrTypeValue *source);

/* Enter a callee whose frame, caller frame, callable and arguments hold only plain values. Returns null
 * with nothing changed when the call needs the general path. */
struct SZrCallInfo *aot_runtime_try_enter_plain_call(struct SZrState *state,
                                                     const ZrAotGeneratedFrame *frame,
                                                     TZrUInt32 destinationSlot,
                                                     TZrUInt32 functionSlot,
                                                     TZrUInt32 argumentCount,
                                                     struct SZrFunction *callee,
                                                     FZrAotEntryThunk calleeThunk,
                                                     TZrSize calleeSlotCount);

/* The same for a function, closure or linked method of the caller's own module. Checks the native stack too. */
struct SZrCallInfo *aot_runtime_try_enter_module_call(struct SZrState *state,
                                                      const ZrAotGeneratedFrame *frame,
                                                      TZrUInt32 destinationSlot,
                                                      TZrUInt32 functionSlot,
                                                      TZrUInt32 argumentCount,
                                                      TZrUInt32 *outFunctionIndex);

/* Copy a plain value between a slot and a capture of the running function. The write takes only values that
 * need no barrier. Both return false with nothing changed when the general path has to do it. */
TZrBool aot_runtime_try_read_capture(struct SZrState *state,
                                     const ZrAotGeneratedFrame *frame,
                                     TZrUInt32 destinationSlot,
                                     TZrUInt32 captureIndex);
TZrBool aot_runtime_try_write_capture(struct SZrState *state,
                                      const ZrAotGeneratedFrame *frame,
                                      TZrUInt32 sourceSlot,
                                      TZrUInt32 captureIndex);

/* Look up a method again at a site where ZrCore_CallBinding_PrepareMember has found it before. Checks what can
 * change since then: the module, the method, the owner's layout and the receiver. Returns false with nothing
 * changed when the full lookup has to decide. */
TZrBool aot_runtime_try_repeat_method_lookup(struct SZrState *state,
                                             const struct SZrFunction *function,
                                             TZrUInt32 cacheIndex,
                                             TZrUInt32 siteKind,
                                             const SZrTypeValue *receiver,
                                             SZrTypeValue *callable);

/* Enter the getter, or with an assigned slot the setter, of an instance property at a site that the general
 * path has used before. Returns null with nothing changed when that path has to do it again. */
struct SZrCallInfo *aot_runtime_try_enter_accessor(struct SZrState *state,
                                                   const ZrAotGeneratedFrame *frame,
                                                   TZrUInt32 destinationSlot,
                                                   TZrUInt32 receiverSlot,
                                                   const TZrUInt32 *assignedSlot,
                                                   TZrUInt32 cacheIndex,
                                                   TZrUInt32 *outFunctionIndex);

/* Store a plain return value for the caller when the frame has nothing to close, publish or unwind.
 * Returns false with nothing changed when the return needs the general path. */
TZrBool aot_runtime_try_return_plain(struct SZrState *state,
                                     const ZrAotGeneratedFrame *frame,
                                     TZrUInt32 sourceSlot);

/* Finish a prepared call that left one plain result: hand it over, drop the callee's frame and refresh the caller's.
 * Returns false with nothing changed when the call needs the general path. */
TZrBool aot_runtime_try_finish_plain(struct SZrState *state,
                                     ZrAotGeneratedFrame *frame,
                                     const ZrAotGeneratedDirectCall *call);

/* Whether an open capture or a value waiting to be closed lies at or above frameBase. */
TZrBool aot_runtime_frame_has_open_values(const struct SZrState *state, TZrStackValuePointer frameBase);

/* Whether this thread has too little native stack left to enter another compiled function. */
TZrBool aot_runtime_native_stack_is_low(void);

/* Release the owners left in a call window and set its slots to null. */
void aot_runtime_discard_direct_call_window(struct SZrState *state,
                                            TZrStackValuePointer callBase,
                                            TZrUInt32 valueCount);

/* Whether a condition holds: false for null, false, zero and the empty string. */
TZrBool aot_runtime_value_is_truthy(struct SZrState *state, const SZrTypeValue *value);

/* Whether the value is a struct held as an object, which a struct slot stores inline. */
TZrBool aot_runtime_value_is_struct_object(struct SZrState *state, const SZrTypeValue *value);

/* Whether a struct must become an object to be passed as this argument (counted from 0). Library functions, rest arrays
 * and parameters without a struct type of their own, such as one of type T or object, need that. */
TZrBool aot_runtime_argument_needs_object(const struct SZrFunction *callee, TZrUInt32 argument);

/* Whether a call must bring its receiver back: the callee changes a struct in its own frame, and the caller
 * holds that struct as an object in a value slot. */
TZrBool aot_runtime_call_updates_object_receiver(const struct SZrFunction *callee,
                                                 const struct SZrFunction *caller,
                                                 TZrUInt32 receiverSlot,
                                                 TZrUInt32 argumentCount);

/* A slot that keeps a struct inline is read from frame storage. Move a struct result there from the dense slot. */
void aot_runtime_store_struct_result_inline(struct SZrState *state,
                                            ZrAotGeneratedFrame *frame,
                                            TZrUInt32 destinationSlot,
                                            struct SZrTypeValue *destination);

/* Before a call whose arguments the core reads from the caller's frame: bring the frame storage of plain value
 * arguments up to date with their dense slots, which are the ones that generated code writes. */
void aot_runtime_refresh_argument_storage(struct SZrState *state,
                                          const struct SZrFunction *caller,
                                          TZrStackValuePointer callerBase,
                                          TZrUInt32 firstSlot,
                                          TZrUInt32 argumentCount);

/* Call the value in functionSlot from a window above the caller's frame, store its result in
 * destinationSlot and refresh the frame. Returns false, with no diagnostic, when the call failed.
 * resolvedNative is the bound native target, or null to dispatch on the value. */
TZrBool aot_runtime_call_above_frame(struct SZrState *state,
                                     ZrAotGeneratedFrame *frame,
                                     TZrUInt32 destinationSlot,
                                     TZrUInt32 functionSlot,
                                     TZrUInt32 argumentCount,
                                     FZrNativeFunction resolvedNative);

#endif
