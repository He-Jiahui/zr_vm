//
// Created by HeJiahui on 2025/7/27.
//

#ifndef ZR_VM_LIBRARY_COMMON_STATE_H
#define ZR_VM_LIBRARY_COMMON_STATE_H
#include "zr_vm_library/conf.h"

/** @brief 给 CLI 和简易宿主提供从 .zrp 配置建立 global 的默认路径。
 *  默认分配器使用系统堆；构造器把 Project 与源码加载器挂在 global 上，
 *  Free 负责反向释放这些资源。宿主须先结束所有仍使用该 global 的 state 和 worker。
 */

struct ZR_STRUCT_ALIGN SZrLibrary_CommonState {
    SZrGlobalState *globalState;
};

typedef struct SZrLibrary_CommonState SZrLibrary_CommonState;

ZR_LIBRARY_API TZrPtr ZrLibrary_CommonState_BuiltinAllocator(TZrPtr userData, TZrPtr pointer, TZrSize originalSize,
                                                             TZrSize newSize, TZrInt64 flag);

/** @brief Load a managed project with its source loader and native registry attached.
 * Returns NULL if startup fails. On success the caller releases the global
 * with CommonGlobalState_Free after all users (including workers) finish.
 */
ZR_LIBRARY_API SZrGlobalState *ZrLibrary_CommonState_CommonGlobalState_New(TZrNativeString configFilePath);

/** Build an in-memory managed project rooted at the source file’s parent. */
ZR_LIBRARY_API SZrGlobalState *ZrLibrary_CommonState_NewForSource(TZrNativeString sourcePath);

ZR_LIBRARY_API SZrGlobalState *ZrLibrary_CommonState_NewForSourceWithAllocator(
        TZrNativeString sourcePath, FZrAllocator allocator, TZrPtr context);

ZR_LIBRARY_API void ZrLibrary_CommonState_DescribeLoadFailure(const char *path, char *out, size_t size);
/** As above, using the supplied realloc-style allocator for the managed VM.
 * A null callback selects the built-in allocator. Otherwise the callback and
 * its context must remain valid until the last dependent global is freed.
 */
ZR_LIBRARY_API SZrGlobalState *ZrLibrary_CommonState_CommonGlobalState_NewWithAllocator(
        TZrNativeString configFilePath, FZrAllocator allocator, TZrPtr context);

ZR_LIBRARY_API void ZrLibrary_CommonState_CommonGlobalState_Free(SZrGlobalState *globalState);

#endif // ZR_VM_LIBRARY_COMMON_STATE_H
