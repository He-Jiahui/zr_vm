/* ELF64 relocatable object writer with DWARF call frame information. */
#include "machine_internal.h"

#include <stdlib.h>

enum {
    SECTION_NULL = 0, SECTION_TEXT, SECTION_RELA_TEXT, SECTION_RODATA, SECTION_RELRO, SECTION_RELA_RELRO,
    SECTION_EH_FRAME, SECTION_RELA_EH_FRAME, SECTION_STACK_NOTE, SECTION_SYMTAB, SECTION_STRTAB,
    SECTION_SHSTRTAB, SECTION_COUNT
};

typedef struct SZrElfSection {
    const TZrChar *name;
    TZrUInt32 type;
    TZrUInt64 flags;
    TZrUInt32 link;
    TZrUInt32 info;
    TZrUInt64 align;
    TZrUInt64 entrySize;
} SZrElfSection;

/* Types: 1 progbits, 2 symtab, 3 strtab, 4 rela.  Flags: 1 write, 2 alloc, 4 exec, 0x40 info link. */
static const SZrElfSection SECTIONS[SECTION_COUNT] = {
        {"", 0u, 0u, 0u, 0u, 0u, 0u},
        {".text", 1u, 6u, 0u, 0u, 16u, 0u},
        {".rela.text", 4u, 0x40u, SECTION_SYMTAB, SECTION_TEXT, 8u, 24u},
        {".rodata", 1u, 2u, 0u, 0u, 16u, 0u},
        {".data.rel.ro", 1u, 3u, 0u, 0u, 16u, 0u},
        {".rela.data.rel.ro", 4u, 0x40u, SECTION_SYMTAB, SECTION_RELRO, 8u, 24u},
        {".eh_frame", 1u, 2u, 0u, 0u, 8u, 0u},
        {".rela.eh_frame", 4u, 0x40u, SECTION_SYMTAB, SECTION_EH_FRAME, 8u, 24u},
        {".note.GNU-stack", 1u, 0u, 0u, 0u, 1u, 0u},
        {".symtab", 2u, 0u, SECTION_STRTAB, 0u, 8u, 24u},
        {".strtab", 3u, 0u, 0u, 0u, 1u, 0u},
        {".shstrtab", 3u, 0u, 0u, 0u, 1u, 0u},
};

static TZrUInt32 elf_section(EZrMachineSection section) {
    switch (section) {
        case ZR_MACHINE_SECTION_TEXT: return SECTION_TEXT;
        case ZR_MACHINE_SECTION_RODATA: return SECTION_RODATA;
        case ZR_MACHINE_SECTION_RELRO: return SECTION_RELRO;
        default: return 0u;
    }
}

static TZrUInt32 relocation_type(EZrMachineRelocationKind kind, EZrMachineArch arch) {
    switch (kind) {
        case ZR_MACHINE_RELOCATION_X64_CALL: return 4u;            /* R_X86_64_PLT32 */
        case ZR_MACHINE_RELOCATION_X64_PC32: return 2u;            /* R_X86_64_PC32 */
        case ZR_MACHINE_RELOCATION_ARM64_CALL26: return 283u;      /* R_AARCH64_CALL26 */
        case ZR_MACHINE_RELOCATION_ARM64_PAGE21: return 275u;      /* R_AARCH64_ADR_PREL_PG_HI21 */
        case ZR_MACHINE_RELOCATION_ARM64_PAGEOFF12: return 277u;   /* R_AARCH64_ADD_ABS_LO12_NC */
        default: return arch == ZR_MACHINE_ARCH_X86_64 ? 1u : 257u; /* 64-bit absolute */
    }
}

static void rela(SZrMachineBuffer *buffer, TZrUInt64 offset, TZrUInt32 symbol, TZrUInt32 type, TZrInt64 addend) {
    zr_machine_buffer_int(buffer, offset, 8u);
    zr_machine_buffer_int(buffer, (TZrUInt64)symbol << 32 | type, 8u);
    zr_machine_buffer_int(buffer, (TZrUInt64)addend, 8u);
}

static void symbol_entry(SZrMachineBuffer *buffer, TZrUInt32 name, TZrUInt32 info, TZrUInt32 section,
                         TZrUInt64 value, TZrUInt64 size) {
    zr_machine_buffer_int(buffer, name, 4u);
    zr_machine_buffer_int(buffer, info, 1u);
    zr_machine_buffer_int(buffer, 0u, 1u);
    zr_machine_buffer_int(buffer, section, 2u);
    zr_machine_buffer_int(buffer, value, 8u);
    zr_machine_buffer_int(buffer, size, 8u);
}

static void advance(SZrMachineBuffer *eh, TZrUInt32 *location, TZrUInt32 target) {
    TZrUInt32 delta = target - *location;
    *location = target;
    if (delta == 0u) return;
    if (delta < 64u) {
        zr_machine_buffer_int(eh, 0x40u | delta, 1u);
    } else {
        zr_machine_buffer_int(eh, 0x02u, 1u); /* DW_CFA_advance_loc1 */
        zr_machine_buffer_int(eh, delta, 1u);
    }
}

static void saved_at(SZrMachineBuffer *eh, TZrUInt32 dwarfRegister, TZrUInt32 slotsBelowCfa) {
    zr_machine_buffer_int(eh, 0x80u | dwarfRegister, 1u); /* DW_CFA_offset */
    zr_machine_buffer_int(eh, slotsBelowCfa, 1u);
}

static void finish_entry(SZrMachineBuffer *eh, TZrSize start) {
    zr_machine_buffer_align(eh, 8u, 0u);
    zr_machine_buffer_patch(eh, start, eh->size - start - 4u, 4u);
}

static void eh_frame(const SZrMachineObject *object, SZrMachineBuffer *eh, SZrMachineBuffer *relocations) {
    static const TZrByte X64_DWARF[16] = {0u, 2u, 1u, 3u, 7u, 6u, 4u, 5u, 8u, 9u, 10u, 11u, 12u, 13u, 14u, 15u};
    TZrBool x64 = (TZrBool)(object->target.arch == ZR_MACHINE_ARCH_X86_64);
    TZrUInt32 frameRegister = x64 ? 6u : 29u;

    zr_machine_buffer_int(eh, 0u, 4u);
    zr_machine_buffer_int(eh, 0u, 4u);
    zr_machine_buffer_int(eh, 1u, 1u);
    zr_machine_buffer_append(eh, "zR", 3u);
    zr_machine_buffer_int(eh, 1u, 1u);                    /* code alignment */
    zr_machine_buffer_int(eh, 0x78u, 1u);                 /* data alignment -8 */
    zr_machine_buffer_int(eh, x64 ? 16u : 30u, 1u);       /* return address column */
    zr_machine_buffer_int(eh, 1u, 1u);
    zr_machine_buffer_int(eh, 0x1Bu, 1u);                 /* pc-relative signed 32-bit */
    zr_machine_buffer_int(eh, 0x0Cu, 1u);                 /* DW_CFA_def_cfa */
    zr_machine_buffer_int(eh, x64 ? 7u : 31u, 1u);
    zr_machine_buffer_int(eh, x64 ? 8u : 0u, 1u);
    if (x64) saved_at(eh, 16u, 1u);
    finish_entry(eh, 0u);

    for (TZrUInt32 i = 0u; i < object->unwindCount; ++i) {
        const SZrMachineUnwind *unwind = &object->unwinds[i];
        TZrSize start = eh->size;
        TZrUInt32 location = 0u;
        zr_machine_buffer_int(eh, 0u, 4u);
        zr_machine_buffer_int(eh, start + 4u, 4u);        /* distance back to the CIE */
        rela(relocations, eh->size, SECTION_TEXT, x64 ? 2u : 261u, unwind->start);
        zr_machine_buffer_int(eh, 0u, 4u);
        zr_machine_buffer_int(eh, unwind->size, 4u);
        zr_machine_buffer_int(eh, 0u, 1u);
        advance(eh, &location, unwind->framePushEnd);
        zr_machine_buffer_int(eh, 0x0Eu, 1u);             /* DW_CFA_def_cfa_offset */
        zr_machine_buffer_int(eh, 16u, 1u);
        saved_at(eh, frameRegister, 2u);
        if (!x64) saved_at(eh, 30u, 1u);
        advance(eh, &location, unwind->frameSetEnd);
        zr_machine_buffer_int(eh, 0x0Du, 1u);             /* DW_CFA_def_cfa_register */
        zr_machine_buffer_int(eh, frameRegister, 1u);
        for (TZrUInt32 k = 0u; k < unwind->savedCount; ++k) {
            TZrByte reg = unwind->savedRegisters[k];
            advance(eh, &location, unwind->savedEnd[k]);
            saved_at(eh, x64 ? X64_DWARF[reg] : reg, k + 3u);
        }
        finish_entry(eh, start);
    }
}

EZrMachineStatus zr_machine_write_elf(const SZrMachineObject *object, SZrMachineBuffer *file,
                                      SZrMachineDiagnostic *diagnostic) {
    SZrMachineBuffer parts[SECTION_COUNT];
    TZrUInt64 offsets[SECTION_COUNT];
    TZrUInt32 names[SECTION_COUNT];
    TZrUInt32 *indices = (TZrUInt32 *)calloc((TZrSize)object->symbolCount + 1u, sizeof(*indices));
    TZrUInt32 symbolCount = 1u;
    TZrUInt32 firstGlobal = 0u;
    TZrSize headers;
    TZrBool outOfMemory = ZR_FALSE;

    if (indices == ZR_NULL) {
        return zr_machine_fail(diagnostic, ZR_MACHINE_OUT_OF_MEMORY, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                               "object symbols ran out of memory");
    }
    memset(parts, 0, sizeof(parts));
    zr_machine_buffer_zero(&parts[SECTION_STRTAB], 1u);
    symbol_entry(&parts[SECTION_SYMTAB], 0u, 0u, 0u, 0u, 0u);
    /* Section symbols come first so that symbol index equals section index up to .data.rel.ro.
     * References to definitions go through them, which keeps the linker from
     * treating an exported definition as preemptible inside this object. */
    for (TZrUInt32 s = 1u; s <= SECTION_RELRO; ++s) {
        symbol_entry(&parts[SECTION_SYMTAB], 0u, 3u, s, 0u, 0u);
        ++symbolCount;
    }
    for (TZrUInt32 pass = 0u; pass < 2u; ++pass) {
        if (pass == 1u) firstGlobal = symbolCount;
        for (TZrUInt32 i = 0u; i < object->symbolCount; ++i) {
            const SZrMachineSymbol *symbol = &object->symbols[i];
            TZrBool global = (TZrBool)(symbol->exported || symbol->section == ZR_MACHINE_SECTION_UNDEFINED);
            TZrUInt32 type = symbol->section == ZR_MACHINE_SECTION_UNDEFINED ? 0u : symbol->isFunction ? 2u : 1u;
            if (global != (TZrBool)(pass == 1u)) continue;
            symbol_entry(&parts[SECTION_SYMTAB], (TZrUInt32)parts[SECTION_STRTAB].size, (global ? 0x10u : 0u) | type,
                         elf_section(symbol->section), symbol->offset, symbol->size);
            zr_machine_buffer_append(&parts[SECTION_STRTAB], symbol->name, strlen(symbol->name) + 1u);
            indices[i] = symbolCount++;
        }
    }
    for (TZrUInt32 i = 0u; i < object->relocationCount; ++i) {
        const SZrMachineRelocation *relocation = &object->relocations[i];
        const SZrMachineSymbol *symbol = &object->symbols[relocation->symbol];
        TZrUInt32 target = indices[relocation->symbol];
        TZrInt64 addend = relocation->addend;
        if (symbol->section != ZR_MACHINE_SECTION_UNDEFINED) {
            target = elf_section(symbol->section);
            addend += symbol->offset;
        }
        rela(&parts[relocation->section == ZR_MACHINE_SECTION_TEXT ? SECTION_RELA_TEXT : SECTION_RELA_RELRO],
             relocation->offset, target, relocation_type(relocation->kind, object->target.arch), addend);
    }
    eh_frame(object, &parts[SECTION_EH_FRAME], &parts[SECTION_RELA_EH_FRAME]);
    for (TZrUInt32 s = 0u; s < SECTION_COUNT; ++s) {
        names[s] = (TZrUInt32)parts[SECTION_SHSTRTAB].size;
        zr_machine_buffer_append(&parts[SECTION_SHSTRTAB], SECTIONS[s].name, strlen(SECTIONS[s].name) + 1u);
    }

    zr_machine_buffer_append(file, "\x7f" "ELF\x02\x01\x01", 7u);
    zr_machine_buffer_zero(file, 9u);
    zr_machine_buffer_int(file, 1u, 2u);                  /* ET_REL */
    zr_machine_buffer_int(file, object->target.arch == ZR_MACHINE_ARCH_X86_64 ? 62u : 183u, 2u);
    zr_machine_buffer_int(file, 1u, 4u);
    zr_machine_buffer_zero(file, 24u);                    /* entry, program headers, section headers */
    zr_machine_buffer_int(file, 0u, 4u);
    zr_machine_buffer_int(file, 64u, 2u);
    zr_machine_buffer_zero(file, 4u);
    zr_machine_buffer_int(file, 64u, 2u);
    zr_machine_buffer_int(file, SECTION_COUNT, 2u);
    zr_machine_buffer_int(file, SECTION_SHSTRTAB, 2u);
    for (TZrUInt32 s = 0u; s < SECTION_COUNT; ++s) {
        const SZrMachineBuffer *part = s == SECTION_TEXT     ? &object->sections[ZR_MACHINE_SECTION_TEXT]
                                       : s == SECTION_RODATA ? &object->sections[ZR_MACHINE_SECTION_RODATA]
                                       : s == SECTION_RELRO  ? &object->sections[ZR_MACHINE_SECTION_RELRO]
                                                             : &parts[s];
        if (part->outOfMemory) outOfMemory = ZR_TRUE;
        zr_machine_buffer_align(file, 16u, 0u);
        offsets[s] = file->size;
        zr_machine_buffer_append(file, part->bytes, part->size);
    }
    zr_machine_buffer_align(file, 8u, 0u);
    headers = file->size;
    zr_machine_buffer_patch(file, 40u, headers, 8u);
    for (TZrUInt32 s = 0u; s < SECTION_COUNT; ++s) {
        const SZrElfSection *section = &SECTIONS[s];
        TZrSize size = s == SECTION_TEXT     ? object->sections[ZR_MACHINE_SECTION_TEXT].size
                       : s == SECTION_RODATA ? object->sections[ZR_MACHINE_SECTION_RODATA].size
                       : s == SECTION_RELRO  ? object->sections[ZR_MACHINE_SECTION_RELRO].size
                                             : parts[s].size;
        zr_machine_buffer_int(file, names[s], 4u);
        zr_machine_buffer_int(file, section->type, 4u);
        zr_machine_buffer_int(file, section->flags, 8u);
        zr_machine_buffer_int(file, 0u, 8u);
        zr_machine_buffer_int(file, s == SECTION_NULL ? 0u : offsets[s], 8u);
        zr_machine_buffer_int(file, size, 8u);
        zr_machine_buffer_int(file, section->link, 4u);
        zr_machine_buffer_int(file, s == SECTION_SYMTAB ? firstGlobal : section->info, 4u);
        zr_machine_buffer_int(file, section->align, 8u);
        zr_machine_buffer_int(file, section->entrySize, 8u);
    }
    for (TZrUInt32 s = 0u; s < SECTION_COUNT; ++s) zr_machine_buffer_free(&parts[s]);
    free(indices);
    if (outOfMemory) {
        return zr_machine_fail(diagnostic, ZR_MACHINE_OUT_OF_MEMORY, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                               "object sections ran out of memory");
    }
    return ZR_MACHINE_OK;
}
