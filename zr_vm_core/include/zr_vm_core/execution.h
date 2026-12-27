//
// Created by HeJiahui on 2025/6/15.
//

#ifndef ZR_VM_CORE_EXECUTION_H
#define ZR_VM_CORE_EXECUTION_H
#include "zr_vm_core/conf.h"
struct SZrState;
struct SZrObjectPrototype;
struct SZrCallInfo;
struct SZrTypeValue;
struct SZrFunction;
/** @brief 执行已准备好的 VM 调用帧，供 Function 调用入口进入解释器派发。
 * @pre state、callInfo 非空，帧的 callable 元数据、续行 PC 与栈范围由 PreCall 等入口准备。
 * @note 借用当前 state/帧，在所属执行现场运行；不接管帧所有权，也不另建异常捕获边界。
 * 调用方从 state/帧观察返回与异常状态；可重入的原生调用和 GC 边界可能改变栈地址。
 */
ZR_CORE_API void ZrCore_Execute(struct SZrState *state, struct SZrCallInfo *callInfo);
/** @brief 给 AOT 等调用方复用数值加法、字符串拼接及左操作数 @add 回退语义。
 * @pre state、destination、opA、opB 非空；值及其 GC 可达性由调用方维持。
 * @return 已处理时为真，也可能写入 null；参数或栈目的地恢复失败、元调用异常状态时为假。
 * @note callInfo 可为空以使用当前帧；分配/元调用可移动栈，调用后应从帧重新取得栈指针。
 * 此结果不表示非 null 成功值，也不保证失败时原目的值保持不变。
 */
ZR_CORE_API TZrBool ZrCore_Execution_Add(struct SZrState *state,
                                         struct SZrCallInfo *callInfo,
                                         struct SZrTypeValue *destination,
                                         const struct SZrTypeValue *opA,
                                         const struct SZrTypeValue *opB);
/** @brief Run CREATE_OBJECT and the TO_OBJECT or TO_STRUCT after it as one step, without the temporary object.
 * @pre instructionIndex is a CREATE_OBJECT that is being run, and destination is its slot.
 * @return True when the new instance is in destination; the caller then skips the conversion. False when the next
 * instruction is not such a conversion of the same slot or the type is not known; nothing has changed then.
 * @note The caller copies the value to the slot's inline storage, as after a conversion.
 */
ZR_CORE_API TZrBool ZrCore_Execution_TryCreateInstance(struct SZrState *state,
                                                       const struct SZrFunction *function,
                                                       TZrUInt32 instructionIndex,
                                                       struct SZrTypeValue *destination);
/** @brief Read a type that the file of the function declares, when the receiver is the global object.
 *
 * All files register their types in the global object, so a type of another file can have replaced this one there.
 * @return False when the receiver is another object or the file declares no such type; the caller then does a normal
 * member read.
 */
ZR_CORE_API TZrBool ZrCore_Execution_TryGetDeclaredType(struct SZrState *state,
                                                        struct SZrFunction *function,
                                                        const struct SZrTypeValue *receiver,
                                                        struct SZrString *typeName,
                                                        struct SZrTypeValue *result);
/** @brief The type of this name that the file of the function declares, or null. */
ZR_CORE_API struct SZrObjectPrototype *ZrCore_Execution_FindDeclaredType(struct SZrState *state,
                                                                         struct SZrFunction *function,
                                                                         struct SZrString *typeName);
/** @brief 为解释器/AOT bridge 按类型名称查找 class/enum 原型并转换对象。
 * @pre state、destination、source、typeNameValue 非空；调用方维持借用值的有效性和结果可达性。
 * @return 空指针参数为假；正常处理为真，类型名无效或转换不成立也可写入 null。
 * @note callInfo 当前保留在接口形状中，实现不使用它；此 bool 不等同于构造成功或无分配失败。
 * 资源 class 转换还初始化 unique 所有权并置为 CONSTRUCTING；后续构造生命周期由调用方完成。
 */
ZR_CORE_API TZrBool ZrCore_Execution_ToObject(struct SZrState *state,
                                              struct SZrCallInfo *callInfo,
                                              struct SZrTypeValue *destination,
                                              const struct SZrTypeValue *source,
                                              const struct SZrTypeValue *typeNameValue);
/** @brief 为解释器/AOT bridge 按类型名称查找 struct 原型并转换对象。
 * @pre state、destination、source、typeNameValue 非空；调用方维持借用值的有效性和结果可达性。
 * @return 空指针参数为假；正常处理为真，类型名无效或转换不成立也可写入 null。
 * @note callInfo 当前保留在接口形状中，实现不使用它；此 bool 不等同于构造成功或无分配失败。
 * 未找到原型时仍可复制已有对象；该接口不验证所有 struct 字段的静态类型。
 */
ZR_CORE_API TZrBool ZrCore_Execution_ToStruct(struct SZrState *state,
                                              struct SZrCallInfo *callInfo,
                                              struct SZrTypeValue *destination,
                                              const struct SZrTypeValue *source,
                                              const struct SZrTypeValue *typeNameValue);
/** @brief Read an object member through the call site's member cache, as the interpreter does.
 * @pre receiver and result are slots of the current thread's stack; they may be the same slot.
 * @return False when the site is not a plain member read, the receiver is not an object, or there is no
 * such member. The caller then uses its general lookup.
 * @note A miss can call a getter and move the stack, so reread slot addresses from the frame afterwards.
 */
ZR_CORE_API TZrBool ZrCore_Execution_GetCachedMember(struct SZrState *state,
                                                     struct SZrFunction *function,
                                                     TZrUInt32 instructionIndex,
                                                     TZrUInt32 cacheIndex,
                                                     struct SZrTypeValue *receiver,
                                                     struct SZrTypeValue *result);
/** @brief Write an object member through the call site's member cache, as the interpreter does.
 * @pre receiver and value are slots of the current thread's stack.
 * @return False when the site is not a plain member write, the receiver is not an object, or the member
 * is not writable. Constant-field initialization is never handled here.
 * @note A miss can call a setter and move the stack, so reread slot addresses from the frame afterwards.
 */
ZR_CORE_API TZrBool ZrCore_Execution_SetCachedMember(struct SZrState *state,
                                                     struct SZrFunction *function,
                                                     TZrUInt32 instructionIndex,
                                                     TZrUInt32 cacheIndex,
                                                     struct SZrTypeValue *receiver,
                                                     const struct SZrTypeValue *value);

/** @brief Read a field when this call site knows the object or its class. Never allocates or calls script code.
 * @pre All pointers are valid; receiver and result are slots of the current thread's stack.
 * @return False when anything else is needed; the caller then uses ZrCore_Execution_GetCachedMember.
 */
ZR_CORE_API TZrBool ZrCore_Execution_TryReadCachedField(struct SZrState *state,
                                                        struct SZrFunction *function,
                                                        TZrUInt32 cacheIndex,
                                                        const struct SZrTypeValue *receiver,
                                                        struct SZrTypeValue *result);
/** @brief Write a field when this call site knows the object or its class. Never allocates or calls script code.
 * @pre All pointers are valid; receiver and value are slots of the current thread's stack.
 * @return False when anything else is needed; the caller then uses ZrCore_Execution_SetCachedMember.
 */
ZR_CORE_API TZrBool ZrCore_Execution_TryWriteCachedField(struct SZrState *state,
                                                         struct SZrFunction *function,
                                                         TZrUInt32 cacheIndex,
                                                         const struct SZrTypeValue *receiver,
                                                         const struct SZrTypeValue *value);
/** @brief Write an object member by name, as the interpreter does for a site without a cache.
 * @pre receiver and value are slots of the current thread's stack. Not for constant-field initialization.
 * @return False when the receiver is not an object or the member is not writable.
 * @note It can call a setter and move the stack, so reread slot addresses from the frame afterwards.
 */
ZR_CORE_API TZrBool ZrCore_Execution_SetMemberByName(struct SZrState *state,
                                                     const struct SZrFunction *function,
                                                     TZrUInt32 instructionIndex,
                                                     struct SZrTypeValue *receiver,
                                                     struct SZrString *memberName,
                                                     const struct SZrTypeValue *value);

#endif //ZR_VM_CORE_EXECUTION_H
