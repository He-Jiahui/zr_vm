/* COFF object writer and Windows x64 unwind data. */
#include "machine_internal.h"

#include <stdio.h>
#include <stdlib.h>

enum { COFF_TEXT = 0, COFF_RDATA, COFF_RELRO, COFF_PDATA, COFF_XDATA, COFF_DIRECTIVES, COFF_SECTIONS };

#define RELOCATION_OVERFLOW 0x01000000u

static const struct {
    TZrChar name[9];
    TZrUInt32 flags;
} SECTIONS[COFF_SECTIONS] = {
        {".text", 0x60500020u},      /* code, execute, read, align 16 */
        {".rdata", 0x40500040u},     /* initialized data, read, align 16 */
        {".rdata", 0x40500040u},
        {".pdata", 0x40300040u},     /* align 4 */
        {".xdata", 0x40300040u},
        {".drectve", 0x00100A00u},   /* linker info, removed from the image */
};

static void unwind_code(SZrMachineBuffer *xdata, TZrUInt32 end, TZrUInt32 operation, TZrUInt32 info) {
    zr_machine_buffer_int(xdata, end, 1u);
    zr_machine_buffer_int(xdata, operation | info << 4, 1u);
}

void zr_machine_windows_unwind(const SZrMachineUnwind *unwind, SZrMachineBuffer *xdata) {
    TZrSize start = xdata->size;
    TZrUInt32 slots;

    zr_machine_buffer_int(xdata, 1u, 1u);
    zr_machine_buffer_int(xdata, unwind->prologueSize, 1u);
    zr_machine_buffer_int(xdata, 0u, 2u);
    /* Codes run backwards through the prologue.  rsp is constant after it, so no
     * frame register is declared and saves are described relative to rsp. */
    for (TZrUInt32 k = unwind->savedCount; k-- > 0u;) {
        TZrUInt32 offset = unwind->frameSize - 8u * (k + 1u);
        if (offset / 8u <= 0xFFFFu) {
            unwind_code(xdata, unwind->savedEnd[k], 4u, unwind->savedRegisters[k]);
            zr_machine_buffer_int(xdata, offset / 8u, 2u);
        } else {
            unwind_code(xdata, unwind->savedEnd[k], 5u, unwind->savedRegisters[k]);
            zr_machine_buffer_int(xdata, offset, 4u);
        }
    }
    if (unwind->frameSize > 0u && unwind->frameSize <= 128u) {
        unwind_code(xdata, unwind->allocationEnd, 2u, unwind->frameSize / 8u - 1u);
    } else if (unwind->frameSize / 8u > 0xFFFFu) {
        unwind_code(xdata, unwind->allocationEnd, 1u, 1u);
        zr_machine_buffer_int(xdata, unwind->frameSize, 4u);
    } else if (unwind->frameSize > 0u) {
        unwind_code(xdata, unwind->allocationEnd, 1u, 0u);
        zr_machine_buffer_int(xdata, unwind->frameSize / 8u, 2u);
    }
    unwind_code(xdata, unwind->framePushEnd, 0u, 5u); /* push rbp */
    slots = (TZrUInt32)(xdata->size - start - 4u) / 2u;
    zr_machine_buffer_patch(xdata, start + 2u, slots, 1u);
    zr_machine_buffer_align(xdata, 4u, 0u);
}

static void relocation_entry(SZrMachineBuffer *buffer, TZrUInt32 offset, TZrUInt32 symbol, TZrUInt32 type) {
    zr_machine_buffer_int(buffer, offset, 4u);
    zr_machine_buffer_int(buffer, symbol, 4u);
    zr_machine_buffer_int(buffer, type, 2u);
}

static void symbol_entry(SZrMachineBuffer *symbols, SZrMachineBuffer *strings, const TZrChar *name, TZrUInt32 value,
                         TZrUInt32 section, TZrBool isFunction, TZrBool external) {
    TZrSize length = strlen(name);
    if (length <= 8u) {
        zr_machine_buffer_append(symbols, name, length);
        zr_machine_buffer_zero(symbols, 8u - length);
    } else {
        zr_machine_buffer_int(symbols, 0u, 4u);
        zr_machine_buffer_int(symbols, strings->size, 4u);
        zr_machine_buffer_append(strings, name, length + 1u);
    }
    zr_machine_buffer_int(symbols, value, 4u);
    zr_machine_buffer_int(symbols, section, 2u);
    zr_machine_buffer_int(symbols, isFunction ? 0x20u : 0u, 2u);
    zr_machine_buffer_int(symbols, external ? 2u : 3u, 1u);
    zr_machine_buffer_int(symbols, 0u, 1u);
}

/* Section numbers are one based, zero means undefined. */
static TZrUInt32 coff_section(EZrMachineSection section) {
    switch (section) {
        case ZR_MACHINE_SECTION_TEXT: return COFF_TEXT + 1u;
        case ZR_MACHINE_SECTION_RODATA: return COFF_RDATA + 1u;
        case ZR_MACHINE_SECTION_RELRO: return COFF_RELRO + 1u;
        default: return 0u;
    }
}

EZrMachineStatus zr_machine_write_coff(const SZrMachineObject *object, SZrMachineBuffer *file,
                                       SZrMachineDiagnostic *diagnostic) {
    SZrMachineBuffer contents[COFF_SECTIONS];
    SZrMachineBuffer relocations[COFF_SECTIONS];
    SZrMachineBuffer symbols;
    SZrMachineBuffer strings;
    TZrBool outOfMemory;

    memset(contents, 0, sizeof(contents));
    memset(relocations, 0, sizeof(relocations));
    memset(&symbols, 0, sizeof(symbols));
    memset(&strings, 0, sizeof(strings));
    for (TZrUInt32 s = ZR_MACHINE_SECTION_TEXT; s < ZR_MACHINE_SECTION_COUNT; ++s) {
        SZrMachineBuffer *content = &contents[coff_section((EZrMachineSection)s) - 1u];
        zr_machine_buffer_append(content, object->sections[s].bytes, object->sections[s].size);
    }
    zr_machine_buffer_zero(&strings, 4u);
    /* Symbol i of the module is COFF symbol COFF_SECTIONS + i. */
    for (TZrUInt32 s = 0u; s < COFF_SECTIONS; ++s) {
        symbol_entry(&symbols, &strings, SECTIONS[s].name, 0u, s + 1u, ZR_FALSE, ZR_FALSE);
    }
    for (TZrUInt32 i = 0u; i < object->symbolCount; ++i) {
        const SZrMachineSymbol *symbol = &object->symbols[i];
        TZrBool undefined = (TZrBool)(symbol->section == ZR_MACHINE_SECTION_UNDEFINED);
        symbol_entry(&symbols, &strings, symbol->name, symbol->offset, coff_section(symbol->section),
                     (TZrBool)(symbol->isFunction || undefined), (TZrBool)(undefined || symbol->exported));
        if (symbol->exported && !undefined) {
            zr_machine_buffer_append(&contents[COFF_DIRECTIVES], " /EXPORT:", 9u);
            zr_machine_buffer_append(&contents[COFF_DIRECTIVES], symbol->name, strlen(symbol->name));
            if (!symbol->isFunction) zr_machine_buffer_append(&contents[COFF_DIRECTIVES], ",DATA", 5u);
        }
    }
    for (TZrUInt32 i = 0u; i < object->relocationCount; ++i) {
        const SZrMachineRelocation *relocation = &object->relocations[i];
        TZrUInt32 section = coff_section(relocation->section) - 1u;
        TZrBool absolute = (TZrBool)(relocation->kind == ZR_MACHINE_RELOCATION_ABS64);
        /* COFF keeps addends in the section; REL32 already counts from the end of the field. */
        zr_machine_buffer_patch(&contents[section], relocation->offset,
                                (TZrUInt64)(relocation->addend + (absolute ? 0 : 4)), absolute ? 8u : 4u);
        relocation_entry(&relocations[section], relocation->offset, COFF_SECTIONS + relocation->symbol,
                         absolute ? 1u : 4u);
    }
    for (TZrUInt32 i = 0u; i < object->unwindCount; ++i) {
        const SZrMachineUnwind *unwind = &object->unwinds[i];
        TZrUInt32 entry = i * 12u;
        zr_machine_buffer_int(&contents[COFF_PDATA], unwind->start, 4u);
        zr_machine_buffer_int(&contents[COFF_PDATA], unwind->start + unwind->size, 4u);
        zr_machine_buffer_int(&contents[COFF_PDATA], contents[COFF_XDATA].size, 4u);
        relocation_entry(&relocations[COFF_PDATA], entry, COFF_TEXT, 3u);      /* image-relative */
        relocation_entry(&relocations[COFF_PDATA], entry + 4u, COFF_TEXT, 3u);
        relocation_entry(&relocations[COFF_PDATA], entry + 8u, COFF_XDATA, 3u);
        zr_machine_windows_unwind(unwind, &contents[COFF_XDATA]);
    }

    zr_machine_buffer_int(file, 0x8664u, 2u);
    zr_machine_buffer_int(file, COFF_SECTIONS, 2u);
    zr_machine_buffer_zero(file, 8u);                       /* timestamp stays zero for reproducible output */
    zr_machine_buffer_int(file, COFF_SECTIONS + object->symbolCount, 4u);
    zr_machine_buffer_zero(file, 4u);
    for (TZrUInt32 s = 0u; s < COFF_SECTIONS; ++s) {
        TZrSize count = relocations[s].size / 10u;
        zr_machine_buffer_append(file, SECTIONS[s].name, 8u);
        zr_machine_buffer_zero(file, 8u);
        zr_machine_buffer_int(file, contents[s].size, 4u);
        zr_machine_buffer_zero(file, 12u);
        zr_machine_buffer_int(file, count >= 0xFFFFu ? 0xFFFFu : count, 2u);
        zr_machine_buffer_zero(file, 2u);
        zr_machine_buffer_int(file, SECTIONS[s].flags | (count >= 0xFFFFu ? RELOCATION_OVERFLOW : 0u), 4u);
    }
    for (TZrUInt32 s = 0u; s < COFF_SECTIONS; ++s) {
        TZrSize header = 20u + (TZrSize)s * 40u;
        TZrSize count = relocations[s].size / 10u;
        if (contents[s].size != 0u) {
            zr_machine_buffer_align(file, 16u, 0u);
            zr_machine_buffer_patch(file, header + 20u, file->size, 4u);
            zr_machine_buffer_append(file, contents[s].bytes, contents[s].size);
        }
        if (count != 0u) {
            zr_machine_buffer_patch(file, header + 24u, file->size, 4u);
            /* With the overflow flag the first entry carries the count, itself included. */
            if (count >= 0xFFFFu) relocation_entry(file, (TZrUInt32)count + 1u, 0u, 0u);
            zr_machine_buffer_append(file, relocations[s].bytes, relocations[s].size);
        }
    }
    zr_machine_buffer_patch(&strings, 0u, strings.size, 4u);
    zr_machine_buffer_patch(file, 8u, file->size, 4u);
    zr_machine_buffer_append(file, symbols.bytes, symbols.size);
    zr_machine_buffer_append(file, strings.bytes, strings.size);

    outOfMemory = (TZrBool)(symbols.outOfMemory || strings.outOfMemory);
    zr_machine_buffer_free(&symbols);
    zr_machine_buffer_free(&strings);
    for (TZrUInt32 s = 0u; s < COFF_SECTIONS; ++s) {
        if (contents[s].outOfMemory || relocations[s].outOfMemory) outOfMemory = ZR_TRUE;
        zr_machine_buffer_free(&contents[s]);
        zr_machine_buffer_free(&relocations[s]);
    }
    if (outOfMemory) {
        return zr_machine_fail(diagnostic, ZR_MACHINE_OUT_OF_MEMORY, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                               "object sections ran out of memory");
    }
    if (file->size > UINT32_MAX) {
        return zr_machine_fail(diagnostic, ZR_MACHINE_RANGE, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                               "COFF object is larger than 4 GiB");
    }
    return ZR_MACHINE_OK;
}
