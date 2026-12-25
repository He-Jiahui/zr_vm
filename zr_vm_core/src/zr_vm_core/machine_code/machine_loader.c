/* Maps a compiled object into executable memory for in-process use (JIT, tests). */
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE 1
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#include "machine_internal.h"

#include <stdlib.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

#define STUB_SIZE 16u

typedef struct SZrMachineExport {
    TZrChar *name;
    TZrPtr address;
} SZrMachineExport;

struct SZrMachineExecutable {
    TZrByte *memory;
    TZrSize size;
    SZrMachineExport *exports;
    TZrUInt32 exportCount;
#if defined(_WIN32) && defined(_M_X64)
    PRUNTIME_FUNCTION functionTable;
#endif
};

static TZrSize page_size(void) {
#if defined(_WIN32)
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return info.dwPageSize;
#else
    long size = sysconf(_SC_PAGESIZE);
    return size > 0 ? (TZrSize)size : 4096u;
#endif
}

static TZrByte *map_writable(TZrSize size) {
#if defined(_WIN32)
    return (TZrByte *)VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    void *memory = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    return memory == MAP_FAILED ? ZR_NULL : (TZrByte *)memory;
#endif
}

static void unmap(TZrByte *memory, TZrSize size) {
#if defined(_WIN32)
    (void)size;
    VirtualFree(memory, 0, MEM_RELEASE);
#else
    munmap(memory, size);
#endif
}

static TZrBool protect(TZrByte *memory, TZrSize size, TZrBool executable) {
    if (size == 0u) return ZR_TRUE;
#if defined(_WIN32)
    {
        DWORD previous;
        if (!VirtualProtect(memory, size, executable ? PAGE_EXECUTE_READ : PAGE_READONLY, &previous)) return ZR_FALSE;
        if (executable) FlushInstructionCache(GetCurrentProcess(), memory, size);
        return ZR_TRUE;
    }
#else
    if (mprotect(memory, size, executable ? PROT_READ | PROT_EXEC : PROT_READ) != 0) return ZR_FALSE;
    if (executable) __builtin___clear_cache((char *)memory, (char *)memory + size);
    return ZR_TRUE;
#endif
}

static void put_int(TZrByte *at, TZrUInt64 value, TZrUInt32 size) {
    for (TZrUInt32 i = 0u; i < size; ++i) at[i] = (TZrByte)(value >> (8u * i));
}

static TZrUInt32 get_word(const TZrByte *at) {
    return (TZrUInt32)at[0] | (TZrUInt32)at[1] << 8 | (TZrUInt32)at[2] << 16 | (TZrUInt32)at[3] << 24;
}

/* Near branches cannot reach every import, so each one gets an absolute jump. */
static void write_stub(TZrByte *stub, EZrMachineArch arch, TZrUInt64 target) {
    if (arch == ZR_MACHINE_ARCH_X86_64) {
        put_int(stub, 0x25FFu, 2u);                 /* jmp [rip + 2] */
        put_int(stub + 2u, 2u, 4u);
        put_int(stub + 6u, 0xCCCCu, 2u);
    } else {
        put_int(stub, 0x58000050u, 4u);             /* ldr x16, #8 */
        put_int(stub + 4u, 0xD61F0200u, 4u);        /* br x16 */
    }
    put_int(stub + 8u, target, 8u);
}

static TZrBool relocate(TZrByte *place, const SZrMachineRelocation *relocation, TZrUInt64 symbol) {
    TZrUInt64 at = (TZrUInt64)(uintptr_t)place;
    TZrUInt64 value = symbol + (TZrUInt64)relocation->addend;
    TZrInt64 delta = (TZrInt64)(value - at);
    switch (relocation->kind) {
        case ZR_MACHINE_RELOCATION_ABS64:
            put_int(place, value, 8u);
            return ZR_TRUE;
        case ZR_MACHINE_RELOCATION_X64_CALL:
        case ZR_MACHINE_RELOCATION_X64_PC32:
            put_int(place, (TZrUInt64)delta, 4u);
            return (TZrBool)(delta >= INT32_MIN && delta <= INT32_MAX);
        case ZR_MACHINE_RELOCATION_ARM64_CALL26:
            put_int(place, get_word(place) | ((TZrUInt32)((TZrUInt64)delta >> 2) & 0x03FFFFFFu), 4u);
            return (TZrBool)(delta >= -(1 << 27) && delta < 1 << 27);
        case ZR_MACHINE_RELOCATION_ARM64_PAGE21: {
            TZrInt64 pages = (TZrInt64)((value & ~(TZrUInt64)4095u) - (at & ~(TZrUInt64)4095u)) / 4096;
            TZrUInt32 bits = (TZrUInt32)pages & 0x1FFFFFu;
            put_int(place, get_word(place) | (bits & 3u) << 29 | (bits >> 2) << 5, 4u);
            return (TZrBool)(pages >= -(1 << 20) && pages < 1 << 20);
        }
        case ZR_MACHINE_RELOCATION_ARM64_PAGEOFF12:
            put_int(place, get_word(place) | ((TZrUInt32)value & 0xFFFu) << 10, 4u);
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static TZrBool add_export(SZrMachineExecutable *executable, const SZrMachineSymbol *symbol, TZrByte *address) {
    SZrMachineExport *entry = &executable->exports[executable->exportCount];
    TZrSize length = strlen(symbol->name) + 1u;
    entry->name = (TZrChar *)malloc(length);
    if (entry->name == ZR_NULL) return ZR_FALSE;
    memcpy(entry->name, symbol->name, length);
    entry->address = address;
    executable->exportCount++;
    return ZR_TRUE;
}

EZrMachineStatus ZrCore_MachineExecutable_Load(const SZrMachineObject *object, FZrMachineResolveSymbol resolve,
                                               TZrPtr userData, SZrMachineExecutable **executable,
                                               SZrMachineDiagnostic *diagnostic) {
    SZrMachineTarget host;
    SZrMachineExecutable *result = ZR_NULL;
    SZrMachineBuffer unwindData;
    TZrUInt64 *addresses = ZR_NULL;
    TZrSize offsets[ZR_MACHINE_SECTION_COUNT];
    TZrSize page = page_size();
    TZrSize textSize;
    TZrSize dataStart;
    TZrSize unwindStart;
    TZrSize total;
    TZrSize stubs;
    EZrMachineStatus status = ZR_MACHINE_OUT_OF_MEMORY;
    const TZrChar *message = "executable image ran out of memory";

    if (object == ZR_NULL || executable == ZR_NULL) {
        return zr_machine_fail(diagnostic, ZR_MACHINE_INVALID_ARGUMENT, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                               "object and output are required");
    }
    *executable = ZR_NULL;
    if (!ZrCore_MachineTarget_Host(&host) || host.arch != object->target.arch || host.os != object->target.os) {
        return zr_machine_fail(diagnostic, ZR_MACHINE_UNSUPPORTED_TARGET, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                               "object was not built for this process");
    }

    memset(&unwindData, 0, sizeof(unwindData));
    memset(offsets, 0, sizeof(offsets));
    if (host.os == ZR_MACHINE_OS_WINDOWS) {
        /* RUNTIME_FUNCTION table first, then the unwind information it points to. */
        zr_machine_buffer_zero(&unwindData, (TZrSize)object->unwindCount * 12u);
        for (TZrUInt32 i = 0u; i < object->unwindCount; ++i) {
            zr_machine_buffer_patch(&unwindData, (TZrSize)i * 12u, object->unwinds[i].start, 4u);
            zr_machine_buffer_patch(&unwindData, (TZrSize)i * 12u + 4u,
                                    object->unwinds[i].start + object->unwinds[i].size, 4u);
            zr_machine_buffer_patch(&unwindData, (TZrSize)i * 12u + 8u, unwindData.size, 4u);
            zr_machine_windows_unwind(&object->unwinds[i], &unwindData);
        }
    }
    stubs = (object->sections[ZR_MACHINE_SECTION_TEXT].size + STUB_SIZE - 1u) & ~(TZrSize)(STUB_SIZE - 1u);
    textSize = stubs;
    for (TZrUInt32 i = 0u; i < object->symbolCount; ++i) {
        if (object->symbols[i].section == ZR_MACHINE_SECTION_UNDEFINED) textSize += STUB_SIZE;
    }
    textSize = (textSize + page - 1u) & ~(page - 1u);
    dataStart = textSize;
    offsets[ZR_MACHINE_SECTION_RODATA] = dataStart;
    offsets[ZR_MACHINE_SECTION_RELRO] =
            (dataStart + object->sections[ZR_MACHINE_SECTION_RODATA].size + 15u) & ~(TZrSize)15u;
    unwindStart = (offsets[ZR_MACHINE_SECTION_RELRO] + object->sections[ZR_MACHINE_SECTION_RELRO].size + 15u) &
                  ~(TZrSize)15u;
    total = (unwindStart + unwindData.size + page - 1u) & ~(page - 1u);

    result = (SZrMachineExecutable *)calloc(1u, sizeof(*result));
    addresses = (TZrUInt64 *)calloc((TZrSize)object->symbolCount + 1u, sizeof(*addresses));
    if (result == ZR_NULL || addresses == ZR_NULL || unwindData.outOfMemory || total == 0u) goto done;
    result->exports = (SZrMachineExport *)calloc((TZrSize)object->symbolCount + 1u, sizeof(*result->exports));
    if (result->exports == ZR_NULL) goto done;
    result->memory = map_writable(total);
    if (result->memory == ZR_NULL) goto done;
    result->size = total;
    for (TZrUInt32 s = ZR_MACHINE_SECTION_TEXT; s < ZR_MACHINE_SECTION_COUNT; ++s) {
        if (object->sections[s].size != 0u) {
            memcpy(result->memory + offsets[s], object->sections[s].bytes, object->sections[s].size);
        }
    }
    for (TZrUInt32 i = 0u; i < object->symbolCount; ++i) {
        const SZrMachineSymbol *symbol = &object->symbols[i];
        if (symbol->section != ZR_MACHINE_SECTION_UNDEFINED) {
            TZrByte *address = result->memory + offsets[symbol->section] + symbol->offset;
            addresses[i] = (TZrUInt64)(uintptr_t)address;
            if (symbol->exported && !add_export(result, symbol, address)) goto done;
        } else {
            TZrPtr target = resolve != ZR_NULL ? resolve(symbol->name, userData) : ZR_NULL;
            if (target == ZR_NULL) {
                status = ZR_MACHINE_UNRESOLVED_SYMBOL;
                message = symbol->name;
                goto done;
            }
            write_stub(result->memory + stubs, host.arch, (TZrUInt64)(uintptr_t)target);
            addresses[i] = (TZrUInt64)(uintptr_t)(result->memory + stubs);
            stubs += STUB_SIZE;
        }
    }
    for (TZrUInt32 i = 0u; i < object->relocationCount; ++i) {
        const SZrMachineRelocation *relocation = &object->relocations[i];
        if (!relocate(result->memory + offsets[relocation->section] + relocation->offset, relocation,
                      addresses[relocation->symbol])) {
            status = ZR_MACHINE_RANGE;
            message = "relocation is out of range";
            goto done;
        }
    }
    if (unwindData.size != 0u) {
        memcpy(result->memory + unwindStart, unwindData.bytes, unwindData.size);
        for (TZrUInt32 i = 0u; i < object->unwindCount; ++i) {
            TZrByte *entry = result->memory + unwindStart + (TZrSize)i * 12u + 8u;
            put_int(entry, get_word(entry) + (TZrUInt64)unwindStart, 4u);
        }
    }
    if (!protect(result->memory, textSize, ZR_TRUE) ||
        !protect(result->memory + dataStart, total - dataStart, ZR_FALSE)) {
        status = ZR_MACHINE_SYSTEM;
        message = "the system refused executable memory";
        goto done;
    }
#if defined(_WIN32) && defined(_M_X64)
    if (object->unwindCount != 0u) {
        PRUNTIME_FUNCTION table = (PRUNTIME_FUNCTION)(void *)(result->memory + unwindStart);
        if (!RtlAddFunctionTable(table, object->unwindCount, (DWORD64)(uintptr_t)result->memory)) {
            status = ZR_MACHINE_SYSTEM;
            message = "the system refused unwind information";
            goto done;
        }
        result->functionTable = table;
    }
#endif
    status = ZR_MACHINE_OK;
done:
    if (status != ZR_MACHINE_OK) {
        zr_machine_fail(diagnostic, status, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE, message);
        ZrCore_MachineExecutable_Free(result);
    } else {
        *executable = result;
        zr_machine_succeed(diagnostic);
    }
    free(addresses);
    zr_machine_buffer_free(&unwindData);
    return status;
}

TZrPtr ZrCore_MachineExecutable_Find(const SZrMachineExecutable *executable, const TZrChar *name) {
    if (executable == ZR_NULL || name == ZR_NULL) return ZR_NULL;
    for (TZrUInt32 i = 0u; i < executable->exportCount; ++i) {
        if (strcmp(executable->exports[i].name, name) == 0) return executable->exports[i].address;
    }
    return ZR_NULL;
}

void ZrCore_MachineExecutable_Free(SZrMachineExecutable *executable) {
    if (executable == ZR_NULL) return;
#if defined(_WIN32) && defined(_M_X64)
    if (executable->functionTable != NULL) RtlDeleteFunctionTable(executable->functionTable);
#endif
    if (executable->memory != ZR_NULL) unmap(executable->memory, executable->size);
    for (TZrUInt32 i = 0u; i < executable->exportCount; ++i) free(executable->exports[i].name);
    free(executable->exports);
    free(executable);
}
