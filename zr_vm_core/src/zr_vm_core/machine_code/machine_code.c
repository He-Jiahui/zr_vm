/* Target selection and the compile driver shared by AOT and JIT. */
#include "machine_internal.h"

#include <stdlib.h>

TZrBool ZrCore_MachineTarget_Host(SZrMachineTarget *target) {
    SZrMachineTarget host = {ZR_MACHINE_ARCH_NONE, ZR_MACHINE_OS_NONE};
#if (defined(__x86_64__) && !defined(__ILP32__)) || defined(_M_X64)
#if !defined(_M_ARM64EC)
    host.arch = ZR_MACHINE_ARCH_X86_64;
#endif
#elif (defined(__aarch64__) && !defined(__ILP32__) && !defined(__AARCH64EB__)) || defined(_M_ARM64)
    host.arch = ZR_MACHINE_ARCH_AARCH64;
#endif
#if defined(_WIN32)
    host.os = ZR_MACHINE_OS_WINDOWS;
#elif defined(__APPLE__)
    host.os = ZR_MACHINE_OS_DARWIN;
#elif defined(__linux__)
    host.os = ZR_MACHINE_OS_LINUX;
#endif
    if (ZrCore_MachineTarget_Triple(&host) == ZR_NULL) return ZR_FALSE;
    if (target != ZR_NULL) *target = host;
    return ZR_TRUE;
}

static TZrBool has_prefix(const TZrChar *text, const TZrChar *prefix) {
    return (TZrBool)(strncmp(text, prefix, strlen(prefix)) == 0);
}

TZrBool ZrCore_MachineTarget_FromTriple(const TZrChar *triple, SZrMachineTarget *target) {
    SZrMachineTarget parsed = {ZR_MACHINE_ARCH_NONE, ZR_MACHINE_OS_NONE};
    const TZrChar *rest;

    if (triple == ZR_NULL || target == ZR_NULL) return ZR_FALSE;
    rest = strchr(triple, '-');
    if (rest == ZR_NULL) return ZR_FALSE;
    if (has_prefix(triple, "x86_64-") || has_prefix(triple, "amd64-")) {
        parsed.arch = ZR_MACHINE_ARCH_X86_64;
    } else if (has_prefix(triple, "aarch64-") || has_prefix(triple, "arm64-")) {
        parsed.arch = ZR_MACHINE_ARCH_AARCH64;
    }
    /* The system is the second or third component; "x32" uses four-byte pointers. */
    for (; rest != ZR_NULL && parsed.os == ZR_MACHINE_OS_NONE; rest = strchr(rest, '-')) {
        ++rest;
        if (has_prefix(rest, "linux")) parsed.os = ZR_MACHINE_OS_LINUX;
        else if (has_prefix(rest, "darwin") || has_prefix(rest, "macos")) parsed.os = ZR_MACHINE_OS_DARWIN;
        else if (has_prefix(rest, "windows")) parsed.os = ZR_MACHINE_OS_WINDOWS;
    }
    if (strstr(triple, "x32") != ZR_NULL || ZrCore_MachineTarget_Triple(&parsed) == ZR_NULL) return ZR_FALSE;
    *target = parsed;
    return ZR_TRUE;
}

const TZrChar *ZrCore_MachineTarget_Triple(const SZrMachineTarget *target) {
    if (target == ZR_NULL) return ZR_NULL;
    if (target->arch == ZR_MACHINE_ARCH_X86_64) {
        switch (target->os) {
            case ZR_MACHINE_OS_LINUX: return "x86_64-unknown-linux-gnu";
            case ZR_MACHINE_OS_DARWIN: return "x86_64-apple-darwin";
            case ZR_MACHINE_OS_WINDOWS: return "x86_64-pc-windows-msvc";
            default: return ZR_NULL;
        }
    }
    if (target->arch == ZR_MACHINE_ARCH_AARCH64) {
        switch (target->os) {
            case ZR_MACHINE_OS_LINUX: return "aarch64-unknown-linux-gnu";
            case ZR_MACHINE_OS_DARWIN: return "arm64-apple-darwin";
            default: return ZR_NULL; /* Windows on Arm goes through LLVM. */
        }
    }
    return ZR_NULL;
}

void zr_machine_emit_fail(SZrMachineEmitter *emitter, EZrMachineStatus status, const TZrChar *message) {
    if (emitter->status != ZR_MACHINE_OK) return;
    emitter->status = zr_machine_fail(emitter->diagnostic, status, emitter->functionIndex,
                                      emitter->instructionIndex, message);
}

void zr_machine_emit_fixup(SZrMachineEmitter *emitter, TZrUInt32 offset, TZrUInt32 block, TZrUInt32 kind,
                           TZrUInt32 base) {
    SZrMachineFixup *fixup;
    if (!zr_machine_reserve((void **)&emitter->fixups, &emitter->fixupCapacity, emitter->fixupCount + 1u,
                            sizeof(*emitter->fixups))) {
        zr_machine_emit_fail(emitter, ZR_MACHINE_OUT_OF_MEMORY, "branch list ran out of memory");
        return;
    }
    fixup = &emitter->fixups[emitter->fixupCount++];
    fixup->offset = offset;
    fixup->block = block;
    fixup->kind = kind;
    fixup->base = base;
}

TZrBool zr_machine_switch_is_dense(const SZrMachineEmitter *emitter, const SZrMirInstruction *ins,
                                   TZrUInt64 *lowest, TZrUInt32 *span) {
    TZrUInt64 low = UINT64_MAX;
    TZrUInt64 high = 0u;
    for (TZrUInt32 i = 0u; i < ins->extraCount; ++i) {
        TZrUInt64 value = zr_mir_immediate(ins->type, emitter->function->extras[ins->extraStart + i].operand.imm);
        if (value < low) low = value;
        if (value > high) high = value;
    }
    if (ins->extraCount < 5u || (high - low) / 4u > ins->extraCount) return ZR_FALSE;
    *lowest = low;
    *span = (TZrUInt32)(high - low);
    return ZR_TRUE;
}

void zr_machine_emit_jump_table(SZrMachineEmitter *emitter, const SZrMirInstruction *ins, TZrUInt64 lowest,
                                TZrUInt32 span, TZrUInt32 table, TZrUInt32 fixupKind) {
    TZrUInt32 first = emitter->fixupCount;
    for (TZrUInt32 i = 0u; i <= span; ++i) {
        zr_machine_buffer_int(emitter->text, 0u, 4u);
        zr_machine_emit_fixup(emitter, table + i * 4u, ins->target0, fixupKind, table);
    }
    if (emitter->status != ZR_MACHINE_OK) return;
    /* Reverse order lets the first of two equal cases win, like a compare chain. */
    for (TZrUInt32 i = ins->extraCount; i-- > 0u;) {
        const SZrMirExtra *entry = &emitter->function->extras[ins->extraStart + i];
        TZrUInt64 index = zr_mir_immediate(ins->type, entry->operand.imm) - lowest;
        emitter->fixups[first + (TZrUInt32)index].block = entry->target;
    }
}

static TZrBool add_relocation(SZrMachineObject *object, EZrMachineSection section, EZrMachineRelocationKind kind,
                              TZrUInt32 offset, TZrUInt32 symbol, TZrInt64 addend) {
    SZrMachineRelocation *relocation;
    if (!zr_machine_reserve((void **)&object->relocations, &object->relocationCapacity,
                            object->relocationCount + 1u, sizeof(*object->relocations))) {
        return ZR_FALSE;
    }
    relocation = &object->relocations[object->relocationCount++];
    relocation->section = section;
    relocation->kind = kind;
    relocation->offset = offset;
    relocation->symbol = symbol;
    relocation->addend = addend;
    return ZR_TRUE;
}

void zr_machine_emit_relocation(SZrMachineEmitter *emitter, EZrMachineRelocationKind kind, TZrUInt32 offset,
                                TZrUInt32 symbol, TZrInt64 addend) {
    if (!add_relocation(emitter->object, ZR_MACHINE_SECTION_TEXT, kind, offset, symbol, addend)) {
        zr_machine_emit_fail(emitter, ZR_MACHINE_OUT_OF_MEMORY, "relocation list ran out of memory");
    }
}

void zr_machine_layout_frame(SZrMachineEmitter *emitter, TZrUInt32 outgoingSize) {
    const SZrMirFunction *function = emitter->function;
    SZrMachineFrame *frame = &emitter->frame;
    TZrUInt64 offset = ((TZrUInt64)outgoingSize + 15u) & ~(TZrUInt64)15u;

    frame->outgoingSize = (TZrUInt32)offset;
    frame->spillBase = (TZrUInt32)offset;
    offset += (TZrUInt64)emitter->allocation.spillSlotCount * 8u;
    for (TZrUInt32 i = 0u; i < function->frameObjectCount; ++i) {
        TZrUInt64 align = function->frameObjects[i].align;
        offset = (offset + align - 1u) & ~(align - 1u);
        frame->objectOffsets[i] = (TZrUInt32)offset;
        offset += function->frameObjects[i].size;
        if (offset > (1u << 24) - 4096u) {
            zr_machine_emit_fail(emitter, ZR_MACHINE_RANGE, "stack frame is larger than 16 MiB");
            return;
        }
    }
    for (TZrUInt32 r = 0u; r < 32u; ++r) {
        if ((emitter->allocation.usedCalleeSaved >> r & 1u) != 0u) frame->saved[frame->savedCount++] = (TZrByte)r;
    }
    offset += (TZrUInt64)frame->savedCount * 8u;
    frame->size = (TZrUInt32)((offset + 15u) & ~(TZrUInt64)15u);
}

TZrBool zr_machine_folds_into_branch(const SZrMachineEmitter *emitter, TZrUInt32 instructionIndex,
                                     TZrUInt32 flagRegister) {
    const SZrMirFunction *function = emitter->function;
    const SZrMirInstruction *next;
    if (instructionIndex + 1u >= function->instructionCount ||
        emitter->allocation.ranges[flagRegister].useCount != 1u) {
        return ZR_FALSE;
    }
    next = &function->instructions[instructionIndex + 1u];
    return (TZrBool)(next->opcode == ZR_MIR_OP_CONDBR && next->a.kind == ZR_MIR_OPERAND_REG &&
                     next->a.index == flagRegister);
}

void zr_machine_parallel_moves(SZrMachineEmitter *emitter, SZrMachineMove *moves, TZrUInt32 count,
                               TZrByte scratch, FZrMachineEmitMove emitMove) {
    TZrUInt32 pending = 0u;

    for (TZrUInt32 i = 0u; i < count; ++i) {
        if (moves[i].source != ZR_MACHINE_NO_REGISTER && moves[i].source != moves[i].destination) {
            SZrMachineMove move = moves[i];
            moves[i] = moves[pending];
            moves[pending++] = move;
        }
    }
    while (pending != 0u) {
        TZrUInt32 ready = pending;
        for (TZrUInt32 i = 0u; i < pending && ready == pending; ++i) {
            TZrBool blocked = ZR_FALSE;
            for (TZrUInt32 j = 0u; j < pending; ++j) {
                if (moves[j].source == moves[i].destination) blocked = ZR_TRUE;
            }
            if (!blocked) ready = i;
        }
        if (ready != pending) {
            SZrMachineMove move = moves[ready];
            emitMove(emitter, move.destination, move.source);
            moves[ready] = moves[--pending];
            moves[pending] = move;
        } else {
            TZrByte saved = moves[0].source;
            emitMove(emitter, scratch, saved);
            for (TZrUInt32 i = 0u; i < pending; ++i) {
                if (moves[i].source == saved) moves[i].source = scratch;
            }
        }
    }
}

static EZrMachineStatus compile_function(const SZrMirModule *module, TZrUInt32 index, SZrMachineObject *object,
                                         SZrMachineDiagnostic *diagnostic) {
    const SZrMirFunction *function = module->functions[index];
    TZrBool x64 = (TZrBool)(object->target.arch == ZR_MACHINE_ARCH_X86_64);
    SZrMachineRegisterSet registers;
    SZrMachineEmitter emitter;
    SZrMachineSymbol *symbol = &object->symbols[function->symbol];

    memset(&emitter, 0, sizeof(emitter));
    emitter.module = module;
    emitter.function = function;
    emitter.functionIndex = index;
    emitter.instructionIndex = ZR_MIR_ID_NONE;
    emitter.object = object;
    emitter.text = &object->sections[ZR_MACHINE_SECTION_TEXT];
    emitter.pendingCompare = ZR_MIR_ID_NONE;
    emitter.diagnostic = diagnostic;
    if (x64) zr_machine_x64_registers(object->target.os, &registers);
    else zr_machine_arm64_registers(object->target.os, &registers);

    emitter.status = zr_machine_allocate(function, index, &registers, &emitter.allocation, diagnostic);
    if (emitter.status != ZR_MACHINE_OK) return emitter.status;
    emitter.blockOffsets = (TZrUInt32 *)calloc((TZrSize)function->blockCount + 1u, sizeof(TZrUInt32));
    emitter.frame.objectOffsets = (TZrUInt32 *)calloc((TZrSize)function->frameObjectCount + 1u, sizeof(TZrUInt32));
    if (emitter.blockOffsets == ZR_NULL || emitter.frame.objectOffsets == ZR_NULL) {
        zr_machine_emit_fail(&emitter, ZR_MACHINE_OUT_OF_MEMORY, "function emission ran out of memory");
    } else {
        zr_machine_buffer_align(emitter.text, ZR_MACHINE_TEXT_ALIGN, x64 ? 0xCCu : 0x00u);
        emitter.functionStart = (TZrUInt32)emitter.text->size;
        object->unwinds[index].symbol = function->symbol;
        object->unwinds[index].start = emitter.functionStart;
        if (x64) zr_machine_x64_emit_function(&emitter);
        else zr_machine_arm64_emit_function(&emitter);
        if (emitter.text->outOfMemory) {
            zr_machine_emit_fail(&emitter, ZR_MACHINE_OUT_OF_MEMORY, "machine code ran out of memory");
        } else if (emitter.text->size > INT32_MAX / 2) {
            zr_machine_emit_fail(&emitter, ZR_MACHINE_RANGE, "machine code is too large");
        }
        symbol->section = ZR_MACHINE_SECTION_TEXT;
        symbol->offset = emitter.functionStart;
        symbol->size = (TZrUInt32)emitter.text->size - emitter.functionStart;
        object->unwinds[index].size = symbol->size;
        object->unwindCount = index + 1u;
    }
    free(emitter.blockOffsets);
    free(emitter.frame.objectOffsets);
    free(emitter.fixups);
    zr_machine_allocation_free(&emitter.allocation);
    return emitter.status;
}

static EZrMachineStatus compile_data(const SZrMirModule *module, SZrMachineObject *object,
                                     SZrMachineDiagnostic *diagnostic) {
    for (TZrUInt32 i = 0u; i < module->dataCount; ++i) {
        const SZrMirData *data = &module->data[i];
        EZrMachineSection section = data->relocationCount != 0u ? ZR_MACHINE_SECTION_RELRO
                                                                : ZR_MACHINE_SECTION_RODATA;
        SZrMachineBuffer *buffer = &object->sections[section];
        SZrMachineSymbol *symbol = &object->symbols[data->symbol];
        zr_machine_buffer_align(buffer, data->align, 0u);
        if (buffer->size + data->size > INT32_MAX) {
            return zr_machine_fail(diagnostic, ZR_MACHINE_RANGE, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                                   "module data is too large");
        }
        symbol->section = section;
        symbol->offset = (TZrUInt32)buffer->size;
        symbol->size = (TZrUInt32)data->size;
        zr_machine_buffer_append(buffer, data->bytes, data->size);
        for (TZrUInt32 r = 0u; r < data->relocationCount; ++r) {
            const SZrMirDataRelocation *relocation = &data->relocations[r];
            if (!add_relocation(object, section, ZR_MACHINE_RELOCATION_ABS64, symbol->offset + relocation->offset,
                                relocation->symbol, relocation->addend)) {
                return zr_machine_fail(diagnostic, ZR_MACHINE_OUT_OF_MEMORY, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                                       "relocation list ran out of memory");
            }
        }
        if (buffer->outOfMemory) {
            return zr_machine_fail(diagnostic, ZR_MACHINE_OUT_OF_MEMORY, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                                   "module data ran out of memory");
        }
    }
    return ZR_MACHINE_OK;
}

EZrMachineStatus ZrCore_MachineCode_Compile(const SZrMirModule *module, const SZrMachineTarget *target,
                                            SZrMachineObject *object, SZrMachineDiagnostic *diagnostic) {
    EZrMachineStatus status;

    if (object == ZR_NULL || module == ZR_NULL || target == ZR_NULL) {
        return zr_machine_fail(diagnostic, ZR_MACHINE_INVALID_ARGUMENT, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                               "module, target and object are required");
    }
    memset(object, 0, sizeof(*object));
    if (ZrCore_MachineTarget_Triple(target) == ZR_NULL) {
        return zr_machine_fail(diagnostic, ZR_MACHINE_UNSUPPORTED_TARGET, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                               "no in-tree encoder for this target");
    }
    status = ZrCore_MachineIr_Verify(module, diagnostic);
    if (status != ZR_MACHINE_OK) return status;

    object->target = *target;
    object->symbols = (SZrMachineSymbol *)calloc((TZrSize)module->symbolCount + 1u, sizeof(*object->symbols));
    object->unwinds = (SZrMachineUnwind *)calloc((TZrSize)module->functionCount + 1u, sizeof(*object->unwinds));
    status = object->symbols != ZR_NULL && object->unwinds != ZR_NULL ? ZR_MACHINE_OK : ZR_MACHINE_OUT_OF_MEMORY;
    for (TZrUInt32 i = 0u; i < module->symbolCount && status == ZR_MACHINE_OK; ++i) {
        SZrMachineSymbol *symbol = &object->symbols[i];
        TZrSize length = strlen(module->symbols[i].name) + 1u;
        symbol->name = (TZrChar *)malloc(length);
        object->symbolCount = i + 1u;
        if (symbol->name == ZR_NULL) {
            status = ZR_MACHINE_OUT_OF_MEMORY;
            break;
        }
        memcpy(symbol->name, module->symbols[i].name, length);
        symbol->exported = module->symbols[i].exported;
        symbol->isFunction = (TZrBool)(module->symbols[i].kind == ZR_MIR_SYMBOL_FUNCTION);
    }
    if (status == ZR_MACHINE_OUT_OF_MEMORY) {
        zr_machine_fail(diagnostic, status, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE, "symbol table ran out of memory");
    }
    for (TZrUInt32 i = 0u; i < module->functionCount && status == ZR_MACHINE_OK; ++i) {
        status = compile_function(module, i, object, diagnostic);
    }
    if (status == ZR_MACHINE_OK) status = compile_data(module, object, diagnostic);
    if (status != ZR_MACHINE_OK) {
        ZrCore_MachineObject_Free(object);
        return status;
    }
    return zr_machine_succeed(diagnostic);
}

void ZrCore_MachineObject_Free(SZrMachineObject *object) {
    if (object == ZR_NULL) return;
    for (TZrUInt32 i = 0u; i < object->symbolCount; ++i) free(object->symbols[i].name);
    for (TZrUInt32 i = 0u; i < ZR_MACHINE_SECTION_COUNT; ++i) zr_machine_buffer_free(&object->sections[i]);
    free(object->symbols);
    free(object->relocations);
    free(object->unwinds);
    memset(object, 0, sizeof(*object));
}

EZrMachineStatus ZrCore_MachineObject_Serialize(const SZrMachineObject *object, TZrByte **bytes, TZrSize *size,
                                                SZrMachineDiagnostic *diagnostic) {
    SZrMachineBuffer file;
    EZrMachineStatus status;

    if (object == ZR_NULL || bytes == ZR_NULL || size == ZR_NULL) {
        return zr_machine_fail(diagnostic, ZR_MACHINE_INVALID_ARGUMENT, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                               "object and output are required");
    }
    *bytes = ZR_NULL;
    *size = 0u;
    memset(&file, 0, sizeof(file));
    switch (object->target.os) {
        case ZR_MACHINE_OS_LINUX: status = zr_machine_write_elf(object, &file, diagnostic); break;
        case ZR_MACHINE_OS_DARWIN: status = zr_machine_write_macho(object, &file, diagnostic); break;
        case ZR_MACHINE_OS_WINDOWS: status = zr_machine_write_coff(object, &file, diagnostic); break;
        default:
            return zr_machine_fail(diagnostic, ZR_MACHINE_INVALID_ARGUMENT, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                                   "object is empty");
    }
    if (status == ZR_MACHINE_OK && file.outOfMemory) {
        status = zr_machine_fail(diagnostic, ZR_MACHINE_OUT_OF_MEMORY, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                                 "object file ran out of memory");
    }
    if (status != ZR_MACHINE_OK) {
        zr_machine_buffer_free(&file);
        return status;
    }
    *bytes = file.bytes;
    *size = file.size;
    return zr_machine_succeed(diagnostic);
}
