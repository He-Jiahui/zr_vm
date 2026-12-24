/* Mach-O 64-bit relocatable object writer with compact unwind entries. */
#include "machine_internal.h"

#include <stdlib.h>

enum { MACHO_TEXT = 0, MACHO_CONST, MACHO_RELRO, MACHO_UNWIND, MACHO_SECTIONS };

static const struct {
    TZrChar section[17];
    TZrChar segment[17];
    TZrUInt32 alignShift;
    TZrUInt32 flags;
} SECTIONS[MACHO_SECTIONS] = {
        {"__text", "__TEXT", 4u, 0x80000400u},  /* only instructions, some instructions */
        {"__const", "__TEXT", 4u, 0u},
        {"__const", "__DATA", 4u, 0u},
        {"__compact_unwind", "__LD", 3u, 0x02000000u}, /* debug attribute: consumed by the linker */
};

static TZrUInt32 macho_section(EZrMachineSection section) {
    switch (section) {
        case ZR_MACHINE_SECTION_TEXT: return MACHO_TEXT + 1u;
        case ZR_MACHINE_SECTION_RODATA: return MACHO_CONST + 1u;
        case ZR_MACHINE_SECTION_RELRO: return MACHO_RELRO + 1u;
        default: return 0u;
    }
}

static void relocation_entry(SZrMachineBuffer *buffer, TZrUInt32 offset, TZrUInt32 symbol, TZrBool pcRelative,
                             TZrUInt32 lengthShift, TZrUInt32 type) {
    zr_machine_buffer_int(buffer, offset, 4u);
    zr_machine_buffer_int(buffer, symbol | (pcRelative ? 1u << 24 : 0u) | lengthShift << 25 | 1u << 27 | type << 28, 4u);
}

static TZrUInt32 compact_encoding(const SZrMachineUnwind *unwind, EZrMachineArch arch) {
    TZrUInt32 encoding;
    if (arch == ZR_MACHINE_ARCH_AARCH64) {
        encoding = 0x04000000u; /* frame pointer based */
        for (TZrUInt32 k = 0u; k < unwind->savedCount; k += 2u) {
            encoding |= 1u << ((unwind->savedRegisters[k] - 19u) / 2u);
        }
        return encoding;
    }
    encoding = 0x01000000u | unwind->savedCount << 16;
    for (TZrUInt32 k = 0u; k < unwind->savedCount; ++k) {
        TZrByte reg = unwind->savedRegisters[unwind->savedCount - 1u - k];
        TZrUInt32 number = reg == 3u ? 1u : (TZrUInt32)reg - 10u; /* rbx, then r12 to r15 */
        encoding |= number << (3u * k);
    }
    return encoding;
}

static void fixed_name(SZrMachineBuffer *file, const TZrChar *name) {
    TZrSize length = strlen(name);
    zr_machine_buffer_append(file, name, length);
    zr_machine_buffer_zero(file, 16u - length);
}

EZrMachineStatus zr_machine_write_macho(const SZrMachineObject *object, SZrMachineBuffer *file,
                                        SZrMachineDiagnostic *diagnostic) {
    static const TZrUInt32 SEGMENT_COMMAND = 72u + 80u * MACHO_SECTIONS;
    static const TZrUInt32 COMMANDS = 72u + 80u * MACHO_SECTIONS + 24u + 24u + 80u;
    SZrMachineBuffer contents[MACHO_SECTIONS];
    SZrMachineBuffer relocations[MACHO_SECTIONS];
    SZrMachineBuffer symbols;
    SZrMachineBuffer strings;
    TZrUInt64 addresses[MACHO_SECTIONS];
    TZrUInt32 classCounts[3] = {0u, 0u, 0u};
    TZrUInt32 *indices = (TZrUInt32 *)calloc((TZrSize)object->symbolCount + 1u, sizeof(*indices));
    TZrBool x64 = (TZrBool)(object->target.arch == ZR_MACHINE_ARCH_X86_64);
    TZrUInt64 address = 0u;
    TZrUInt32 symbolCount = 0u;
    TZrSize dataStart;
    TZrBool outOfMemory;

    if (indices == ZR_NULL) {
        return zr_machine_fail(diagnostic, ZR_MACHINE_OUT_OF_MEMORY, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                               "object symbols ran out of memory");
    }
    memset(contents, 0, sizeof(contents));
    memset(relocations, 0, sizeof(relocations));
    memset(&symbols, 0, sizeof(symbols));
    memset(&strings, 0, sizeof(strings));
    for (TZrUInt32 s = ZR_MACHINE_SECTION_TEXT; s < ZR_MACHINE_SECTION_COUNT; ++s) {
        SZrMachineBuffer *content = &contents[macho_section((EZrMachineSection)s) - 1u];
        zr_machine_buffer_append(content, object->sections[s].bytes, object->sections[s].size);
    }
    for (TZrUInt32 i = 0u; i < object->unwindCount; ++i) {
        const SZrMachineUnwind *unwind = &object->unwinds[i];
        zr_machine_buffer_zero(&contents[MACHO_UNWIND], 8u);
        zr_machine_buffer_int(&contents[MACHO_UNWIND], unwind->size, 4u);
        zr_machine_buffer_int(&contents[MACHO_UNWIND], compact_encoding(unwind, object->target.arch), 4u);
        zr_machine_buffer_zero(&contents[MACHO_UNWIND], 16u);
    }
    for (TZrUInt32 s = 0u; s < MACHO_SECTIONS; ++s) {
        TZrUInt64 align = (TZrUInt64)1u << SECTIONS[s].alignShift;
        address = (address + align - 1u) & ~(align - 1u);
        addresses[s] = address;
        address += contents[s].size;
    }

    /* The dynamic symbol table command needs locals, definitions, then imports. */
    zr_machine_buffer_zero(&strings, 1u);
    for (TZrUInt32 class = 0u; class < 3u; ++class) {
        for (TZrUInt32 i = 0u; i < object->symbolCount; ++i) {
            const SZrMachineSymbol *symbol = &object->symbols[i];
            TZrUInt32 section = macho_section(symbol->section);
            TZrUInt32 symbolClass = section == 0u ? 2u : symbol->exported ? 1u : 0u;
            if (symbolClass != class) continue;
            zr_machine_buffer_int(&symbols, strings.size, 4u);
            zr_machine_buffer_int(&symbols, class == 0u ? 0x0Eu : class == 1u ? 0x0Fu : 0x01u, 1u);
            zr_machine_buffer_int(&symbols, section, 1u);
            zr_machine_buffer_int(&symbols, 0u, 2u);
            zr_machine_buffer_int(&symbols, section == 0u ? 0u : addresses[section - 1u] + symbol->offset, 8u);
            zr_machine_buffer_append(&strings, "_", 1u);
            zr_machine_buffer_append(&strings, symbol->name, strlen(symbol->name) + 1u);
            indices[i] = symbolCount++;
            classCounts[class]++;
        }
    }
    for (TZrUInt32 i = 0u; i < object->relocationCount; ++i) {
        const SZrMachineRelocation *relocation = &object->relocations[i];
        TZrUInt32 section = macho_section(relocation->section) - 1u;
        TZrUInt32 symbol = indices[relocation->symbol];
        SZrMachineBuffer *list = &relocations[section];
        switch (relocation->kind) {
            case ZR_MACHINE_RELOCATION_X64_CALL:
            case ZR_MACHINE_RELOCATION_X64_PC32:
                zr_machine_buffer_patch(&contents[section], relocation->offset,
                                        (TZrUInt64)(relocation->addend + 4), 4u);
                relocation_entry(list, relocation->offset, symbol, ZR_TRUE, 2u,
                                 relocation->kind == ZR_MACHINE_RELOCATION_X64_CALL ? 2u : 1u);
                break;
            case ZR_MACHINE_RELOCATION_ARM64_CALL26: relocation_entry(list, relocation->offset, symbol, ZR_TRUE, 2u, 2u); break;
            case ZR_MACHINE_RELOCATION_ARM64_PAGE21: relocation_entry(list, relocation->offset, symbol, ZR_TRUE, 2u, 3u); break;
            case ZR_MACHINE_RELOCATION_ARM64_PAGEOFF12: relocation_entry(list, relocation->offset, symbol, ZR_FALSE, 2u, 4u); break;
            default:
                zr_machine_buffer_patch(&contents[section], relocation->offset, (TZrUInt64)relocation->addend, 8u);
                relocation_entry(list, relocation->offset, symbol, ZR_FALSE, 3u, 0u);
                break;
        }
    }
    for (TZrUInt32 i = 0u; i < object->unwindCount; ++i) {
        relocation_entry(&relocations[MACHO_UNWIND], i * 32u, indices[object->unwinds[i].symbol], ZR_FALSE, 3u, 0u);
    }

    zr_machine_buffer_int(file, 0xFEEDFACFu, 4u);
    zr_machine_buffer_int(file, x64 ? 0x01000007u : 0x0100000Cu, 4u);
    zr_machine_buffer_int(file, x64 ? 3u : 0u, 4u);
    zr_machine_buffer_int(file, 1u, 4u);                    /* MH_OBJECT */
    zr_machine_buffer_int(file, 4u, 4u);
    zr_machine_buffer_int(file, COMMANDS, 4u);
    zr_machine_buffer_zero(file, 8u);

    zr_machine_buffer_int(file, 0x19u, 4u);                 /* LC_SEGMENT_64 */
    zr_machine_buffer_int(file, SEGMENT_COMMAND, 4u);
    zr_machine_buffer_zero(file, 16u);
    zr_machine_buffer_int(file, 0u, 8u);
    zr_machine_buffer_int(file, address, 8u);
    dataStart = (32u + (TZrSize)COMMANDS + 15u) & ~(TZrSize)15u;
    zr_machine_buffer_int(file, dataStart, 8u);
    zr_machine_buffer_int(file, address, 8u);
    zr_machine_buffer_int(file, 7u, 4u);
    zr_machine_buffer_int(file, 7u, 4u);
    zr_machine_buffer_int(file, MACHO_SECTIONS, 4u);
    zr_machine_buffer_int(file, 0u, 4u);
    for (TZrUInt32 s = 0u; s < MACHO_SECTIONS; ++s) {
        fixed_name(file, SECTIONS[s].section);
        fixed_name(file, SECTIONS[s].segment);
        zr_machine_buffer_int(file, addresses[s], 8u);
        zr_machine_buffer_int(file, contents[s].size, 8u);
        zr_machine_buffer_int(file, dataStart + addresses[s], 4u);
        zr_machine_buffer_int(file, SECTIONS[s].alignShift, 4u);
        zr_machine_buffer_int(file, 0u, 4u);                /* relocation offset, patched below */
        zr_machine_buffer_int(file, relocations[s].size / 8u, 4u);
        zr_machine_buffer_int(file, SECTIONS[s].flags, 4u);
        zr_machine_buffer_zero(file, 12u);
    }
    zr_machine_buffer_int(file, 0x32u, 4u);                 /* LC_BUILD_VERSION: macOS 11.0 */
    zr_machine_buffer_int(file, 24u, 4u);
    zr_machine_buffer_int(file, 1u, 4u);
    zr_machine_buffer_int(file, 11u << 16, 4u);
    zr_machine_buffer_int(file, 11u << 16, 4u);
    zr_machine_buffer_int(file, 0u, 4u);
    zr_machine_buffer_int(file, 0x2u, 4u);                  /* LC_SYMTAB, offsets patched below */
    zr_machine_buffer_int(file, 24u, 4u);
    zr_machine_buffer_int(file, 0u, 4u);
    zr_machine_buffer_int(file, symbolCount, 4u);
    zr_machine_buffer_int(file, 0u, 4u);
    zr_machine_buffer_int(file, strings.size, 4u);
    zr_machine_buffer_int(file, 0xBu, 4u);                  /* LC_DYSYMTAB */
    zr_machine_buffer_int(file, 80u, 4u);
    zr_machine_buffer_int(file, 0u, 4u);
    zr_machine_buffer_int(file, classCounts[0], 4u);
    zr_machine_buffer_int(file, classCounts[0], 4u);
    zr_machine_buffer_int(file, classCounts[1], 4u);
    zr_machine_buffer_int(file, classCounts[0] + classCounts[1], 4u);
    zr_machine_buffer_int(file, classCounts[2], 4u);
    zr_machine_buffer_zero(file, 48u);

    for (TZrUInt32 s = 0u; s < MACHO_SECTIONS; ++s) {
        zr_machine_buffer_zero(file, dataStart + (TZrSize)addresses[s] - file->size);
        zr_machine_buffer_append(file, contents[s].bytes, contents[s].size);
    }
    zr_machine_buffer_align(file, 8u, 0u);
    for (TZrUInt32 s = 0u; s < MACHO_SECTIONS; ++s) {
        if (relocations[s].size == 0u) continue;
        zr_machine_buffer_patch(file, 32u + 72u + (TZrSize)s * 80u + 56u, file->size, 4u);
        zr_machine_buffer_append(file, relocations[s].bytes, relocations[s].size);
    }
    zr_machine_buffer_patch(file, 32u + (TZrSize)SEGMENT_COMMAND + 24u + 8u, file->size, 4u);
    zr_machine_buffer_append(file, symbols.bytes, symbols.size);
    zr_machine_buffer_patch(file, 32u + (TZrSize)SEGMENT_COMMAND + 24u + 16u, file->size, 4u);
    zr_machine_buffer_append(file, strings.bytes, strings.size);

    outOfMemory = (TZrBool)(symbols.outOfMemory || strings.outOfMemory);
    zr_machine_buffer_free(&symbols);
    zr_machine_buffer_free(&strings);
    for (TZrUInt32 s = 0u; s < MACHO_SECTIONS; ++s) {
        if (contents[s].outOfMemory || relocations[s].outOfMemory) outOfMemory = ZR_TRUE;
        zr_machine_buffer_free(&contents[s]);
        zr_machine_buffer_free(&relocations[s]);
    }
    free(indices);
    if (outOfMemory) {
        return zr_machine_fail(diagnostic, ZR_MACHINE_OUT_OF_MEMORY, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                               "object sections ran out of memory");
    }
    if (symbolCount >= 1u << 24 || file->size > UINT32_MAX) {
        return zr_machine_fail(diagnostic, ZR_MACHINE_RANGE, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                               "Mach-O object is too large");
    }
    return ZR_MACHINE_OK;
}
