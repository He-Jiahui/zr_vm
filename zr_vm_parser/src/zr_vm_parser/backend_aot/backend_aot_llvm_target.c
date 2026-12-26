/* Value layout for the target of the LLVM text writer. */
#include "backend_aot/backend_aot_llvm_target.h"

#include "zr_vm_core/stack.h"
#include "zr_vm_core/value.h"

#include <stddef.h>
#include <string.h>

typedef struct SZrAotLlvmAlignmentProbe {
    TZrByte lead;
    SZrTypeValue value;
} SZrAotLlvmAlignmentProbe;

static const SZrAotLlvmTargetLayout HOST_LAYOUT = {
        (TZrUInt32)sizeof(void *),
        (TZrUInt32)sizeof(SZrTypeValue),
        (TZrUInt32)sizeof(SZrTypeValueOnStack),
        (TZrUInt32)offsetof(SZrTypeValueOnStack, value),
        {(TZrUInt32)offsetof(SZrTypeValue, type), (TZrUInt32)offsetof(SZrTypeValue, value),
         (TZrUInt32)offsetof(SZrTypeValue, isGarbageCollectable), (TZrUInt32)offsetof(SZrTypeValue, isNative),
         (TZrUInt32)offsetof(SZrTypeValue, ownershipKind), (TZrUInt32)offsetof(SZrTypeValue, ownershipControl),
         (TZrUInt32)offsetof(SZrTypeValue, ownershipWeakRef)},
        (TZrUInt32)offsetof(SZrAotLlvmAlignmentProbe, value),
};

/* The lowering helpers only receive a stream, so the layout travels per thread. */
static ZR_THREAD_LOCAL SZrAotLlvmTargetLayout g_layout;
static ZR_THREAD_LOCAL TZrBool g_active;
static ZR_THREAD_LOCAL TZrBool g_foreign;

static TZrUInt32 place(TZrUInt32 *cursor, TZrUInt32 size, TZrUInt32 align) {
    TZrUInt32 offset = (*cursor + align - 1u) & ~(align - 1u);
    *cursor = offset + size;
    return offset;
}

/* C layout of SZrTypeValue: u32, 8-byte union, two bytes, u32, two pointers. */
static void describe(SZrAotLlvmTargetLayout *layout, TZrUInt32 pointerSize, TZrUInt32 wideAlign) {
    TZrUInt32 align = wideAlign > pointerSize ? wideAlign : pointerSize;
    TZrUInt32 cursor = 0u;

    layout->pointerSize = pointerSize;
    layout->valueFieldOffsets[0] = place(&cursor, 4u, 4u);
    layout->valueFieldOffsets[1] = place(&cursor, 8u, wideAlign);
    layout->valueFieldOffsets[2] = place(&cursor, 1u, 1u);
    layout->valueFieldOffsets[3] = place(&cursor, 1u, 1u);
    layout->valueFieldOffsets[4] = place(&cursor, 4u, 4u);
    layout->valueFieldOffsets[5] = place(&cursor, pointerSize, pointerSize);
    layout->valueFieldOffsets[6] = place(&cursor, pointerSize, pointerSize);
    layout->valueSize = place(&cursor, 0u, align);
    layout->valueAlignment = align;
    cursor = layout->valueSize;
    layout->slotValueOffset = 0u;
    (void)place(&cursor, 4u, 4u);
    layout->slotSize = place(&cursor, 0u, align);
}

static TZrBool is_32_bit(const TZrChar *triple, TZrUInt32 *wideAlign) {
    static const TZrChar *const ARCHITECTURES[] = {"wasm32", "i386", "i486", "i586", "i686", "arm-", "armv", "armeb",
                                                   "thumb", "riscv32", "mips-", "mipsel-", "powerpc-", "ppc32", "sparc-"};
    *wideAlign = 8u;
    if (strstr(triple, "gnux32") != ZR_NULL || strstr(triple, "ilp32") != ZR_NULL) return ZR_TRUE;
    for (TZrSize i = 0u; i < sizeof(ARCHITECTURES) / sizeof(ARCHITECTURES[0]); ++i) {
        if (strncmp(triple, ARCHITECTURES[i], strlen(ARCHITECTURES[i])) == 0) {
            /* The 32-bit x86 System V ABI aligns 64-bit members to four bytes. */
            if (triple[0] == 'i' && strstr(triple, "windows") == ZR_NULL) *wideAlign = 4u;
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

TZrBool backend_aot_llvm_target_begin(const TZrChar *targetTriple) {
    TZrUInt32 wideAlign = 8u;

    g_layout = HOST_LAYOUT;
    if (targetTriple != ZR_NULL) {
        for (const TZrChar *c = targetTriple; *c != '\0'; ++c) {
            TZrBool valid = (TZrBool)((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ||
                                      *c == '-' || *c == '_' || *c == '.');
            if (!valid || c - targetTriple > 127) return ZR_FALSE;
        }
        if (targetTriple[0] == '\0') return ZR_FALSE;
        if (is_32_bit(targetTriple, &wideAlign)) describe(&g_layout, 4u, wideAlign);
        else describe(&g_layout, 8u, 8u);
    }
    g_active = ZR_TRUE;
    g_foreign = (TZrBool)(targetTriple != ZR_NULL);
    return ZR_TRUE;
}

void backend_aot_llvm_target_end(void) {
    g_active = ZR_FALSE;
}

TZrBool backend_aot_llvm_target_is_host(void) {
    return (TZrBool)(!g_active || !g_foreign);
}

const SZrAotLlvmTargetLayout *backend_aot_llvm_target_layout(void) {
    return g_active ? &g_layout : &HOST_LAYOUT;
}
