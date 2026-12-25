/* Liveness and linear-scan register allocation for the platform IR. */
#include "machine_internal.h"

#include <stdlib.h>

#define NOT_GLOBAL ZR_MIR_ID_NONE

static void range_touch(SZrMachineLiveRange *range, TZrUInt32 position) {
    if (range->start == 0u || position < range->start) range->start = position;
    if (position > range->end) range->end = position;
}

typedef struct SZrLiveness {
    const SZrMirFunction *function;
    SZrMachineLiveRange *ranges;
    TZrUInt32 *globalIndex;     /* register -> bit, or NOT_GLOBAL */
    TZrUInt32 *globals;         /* bit -> register */
    TZrUInt32 globalCount;
    TZrUInt32 words;            /* per block bit set */
    TZrUInt64 *sets;            /* gen, kill, in for each block id */
} SZrLiveness;

static void mark_global(SZrLiveness *live, TZrUInt32 reg) {
    if (live->globalIndex[reg] == NOT_GLOBAL) {
        live->globalIndex[reg] = live->globalCount;
        live->globals[live->globalCount++] = reg;
    }
}

/* Registers written and then read inside one block never enter the bit sets, which
 * keeps the sets small for the long, mostly block-local functions AOT produces. */
static TZrBool classify(SZrLiveness *live) {
    const SZrMirFunction *function = live->function;
    TZrUInt32 *definedIn = (TZrUInt32 *)calloc((TZrSize)function->regCount + 1u, sizeof(*definedIn));

    if (definedIn == ZR_NULL) return ZR_FALSE;
    for (TZrUInt32 i = 0u; i < function->regCount; ++i) live->globalIndex[i] = NOT_GLOBAL;
    for (TZrUInt32 i = 0u; i < function->parameterCount; ++i) {
        mark_global(live, i);
        range_touch(&live->ranges[i], 1u);
    }
    for (TZrUInt32 b = 0u; b < function->blockOrderCount; ++b) {
        const SZrMirBlock *block = &function->blocks[function->blockOrder[b]];
        for (TZrUInt32 n = 0u; n < block->instructionCount; ++n) {
            TZrUInt32 index = block->firstInstruction + n;
            const SZrMirInstruction *ins = &function->instructions[index];
            for (TZrUInt32 u = 0u; u < zr_mir_use_count(ins); ++u) {
                const SZrMirOperand *operand = zr_mir_use(function, ins, u);
                if (operand->kind != ZR_MIR_OPERAND_REG) continue;
                range_touch(&live->ranges[operand->index], 2u * index + 2u);
                live->ranges[operand->index].useCount++;
                if (definedIn[operand->index] != b + 1u) mark_global(live, operand->index);
            }
            if (ins->dst != ZR_MIR_ID_NONE) {
                range_touch(&live->ranges[ins->dst], 2u * index + 3u);
                definedIn[ins->dst] = b + 1u;
            }
            if (ins->dst2 != ZR_MIR_ID_NONE) {
                range_touch(&live->ranges[ins->dst2], 2u * index + 3u);
                definedIn[ins->dst2] = b + 1u;
            }
        }
    }
    free(definedIn);
    return ZR_TRUE;
}

static TZrUInt64 *block_set(const SZrLiveness *live, TZrUInt32 block, TZrUInt32 which) {
    return live->sets + ((TZrSize)block * 3u + which) * live->words;
}

static void collect_block(SZrLiveness *live, TZrUInt32 blockId) {
    const SZrMirFunction *function = live->function;
    const SZrMirBlock *block = &function->blocks[blockId];
    TZrUInt64 *gen = block_set(live, blockId, 0u);
    TZrUInt64 *kill = block_set(live, blockId, 1u);

    for (TZrUInt32 n = 0u; n < block->instructionCount; ++n) {
        const SZrMirInstruction *ins = &function->instructions[block->firstInstruction + n];
        TZrUInt32 definitions[2];
        for (TZrUInt32 u = 0u; u < zr_mir_use_count(ins); ++u) {
            const SZrMirOperand *operand = zr_mir_use(function, ins, u);
            TZrUInt32 bit;
            if (operand->kind != ZR_MIR_OPERAND_REG) continue;
            bit = live->globalIndex[operand->index];
            if (bit != NOT_GLOBAL && (kill[bit / 64u] >> (bit % 64u) & 1u) == 0u) {
                gen[bit / 64u] |= (TZrUInt64)1u << (bit % 64u);
            }
        }
        definitions[0] = ins->dst;
        definitions[1] = ins->dst2;
        for (TZrUInt32 d = 0u; d < 2u; ++d) {
            TZrUInt32 bit = definitions[d] == ZR_MIR_ID_NONE ? NOT_GLOBAL : live->globalIndex[definitions[d]];
            if (bit != NOT_GLOBAL) kill[bit / 64u] |= (TZrUInt64)1u << (bit % 64u);
        }
    }
}

static TZrUInt32 successor_count(const SZrMirInstruction *ins) {
    switch (ins->opcode) {
        case ZR_MIR_OP_BR: return 1u;
        case ZR_MIR_OP_CONDBR: return 2u;
        case ZR_MIR_OP_SWITCH: return 1u + ins->extraCount;
        default: return 0u;
    }
}

static TZrUInt32 successor(const SZrMirFunction *function, const SZrMirInstruction *ins, TZrUInt32 index) {
    if (index == 0u) return ins->target0;
    if (ins->opcode == ZR_MIR_OP_CONDBR) return ins->target1;
    return function->extras[ins->extraStart + index - 1u].target;
}

static const SZrMirInstruction *block_terminator(const SZrMirFunction *function, TZrUInt32 blockId) {
    const SZrMirBlock *block = &function->blocks[blockId];
    return &function->instructions[block->firstInstruction + block->instructionCount - 1u];
}

static TZrUInt64 live_out_word(const SZrLiveness *live, const SZrMirInstruction *terminator, TZrUInt32 word) {
    TZrUInt64 out = 0u;
    for (TZrUInt32 s = 0u; s < successor_count(terminator); ++s) {
        out |= block_set(live, successor(live->function, terminator, s), 2u)[word];
    }
    return out;
}

static void solve(SZrLiveness *live) {
    const SZrMirFunction *function = live->function;
    TZrBool changed = ZR_TRUE;

    while (changed) {
        changed = ZR_FALSE;
        for (TZrUInt32 b = function->blockOrderCount; b-- > 0u;) {
            TZrUInt32 id = function->blockOrder[b];
            const SZrMirInstruction *terminator = block_terminator(function, id);
            const TZrUInt64 *gen = block_set(live, id, 0u);
            const TZrUInt64 *kill = block_set(live, id, 1u);
            TZrUInt64 *in = block_set(live, id, 2u);
            for (TZrUInt32 w = 0u; w < live->words; ++w) {
                TZrUInt64 value = gen[w] | (live_out_word(live, terminator, w) & ~kill[w]);
                if (value != in[w]) {
                    in[w] = value;
                    changed = ZR_TRUE;
                }
            }
        }
    }
}

static void extend_ranges(SZrLiveness *live) {
    const SZrMirFunction *function = live->function;

    for (TZrUInt32 b = 0u; b < function->blockOrderCount; ++b) {
        TZrUInt32 id = function->blockOrder[b];
        const SZrMirBlock *block = &function->blocks[id];
        const SZrMirInstruction *terminator = block_terminator(function, id);
        for (TZrUInt32 w = 0u; w < live->words; ++w) {
            TZrUInt64 in = block_set(live, id, 2u)[w];
            TZrUInt64 out = live_out_word(live, terminator, w);
            for (TZrUInt32 bit = 0u; (in | out) >> bit != 0u; ++bit) {
                SZrMachineLiveRange *range;
                if (((in | out) >> bit & 1u) == 0u) {
                    if (bit == 63u) break;
                    continue;
                }
                range = &live->ranges[live->globals[w * 64u + bit]];
                if ((in >> bit & 1u) != 0u) range_touch(range, 2u * block->firstInstruction + 2u);
                if ((out >> bit & 1u) != 0u) {
                    range_touch(range, 2u * (block->firstInstruction + block->instructionCount) + 1u);
                }
                if (bit == 63u) break;
            }
        }
    }
}

EZrMachineStatus zr_machine_live_ranges(const SZrMirFunction *function, TZrUInt32 functionIndex,
                                        SZrMachineLiveRange **ranges, SZrMachineDiagnostic *diagnostic) {
    SZrLiveness live;
    EZrMachineStatus status = ZR_MACHINE_OUT_OF_MEMORY;
    TZrSize registers = (TZrSize)function->regCount + 1u;

    *ranges = ZR_NULL;
    memset(&live, 0, sizeof(live));
    live.function = function;
    live.ranges = (SZrMachineLiveRange *)calloc(registers, sizeof(*live.ranges));
    live.globalIndex = (TZrUInt32 *)malloc(registers * sizeof(*live.globalIndex));
    live.globals = (TZrUInt32 *)malloc(registers * sizeof(*live.globals));
    if (live.ranges == ZR_NULL || live.globalIndex == ZR_NULL || live.globals == ZR_NULL || !classify(&live)) {
        goto done;
    }
    live.words = (live.globalCount + 63u) / 64u;
    if (live.words != 0u) {
        const TZrUInt64 *entry;
        live.sets = (TZrUInt64 *)calloc((TZrSize)function->blockCount * 3u * live.words, sizeof(*live.sets));
        if (live.sets == ZR_NULL) goto done;
        for (TZrUInt32 b = 0u; b < function->blockOrderCount; ++b) collect_block(&live, function->blockOrder[b]);
        solve(&live);
        entry = block_set(&live, function->blockOrder[0], 2u);
        for (TZrUInt32 bit = 0u; bit < live.globalCount; ++bit) {
            if ((entry[bit / 64u] >> (bit % 64u) & 1u) != 0u && live.globals[bit] >= function->parameterCount) {
                status = zr_machine_fail(diagnostic, ZR_MACHINE_INVALID_IR, functionIndex, ZR_MIR_ID_NONE,
                                         "a register can be read before it is written");
                goto done;
            }
        }
        extend_ranges(&live);
    }
    *ranges = live.ranges;
    live.ranges = ZR_NULL;
    status = ZR_MACHINE_OK;
done:
    if (status == ZR_MACHINE_OUT_OF_MEMORY) {
        zr_machine_fail(diagnostic, status, functionIndex, ZR_MIR_ID_NONE, "liveness ran out of memory");
    }
    free(live.ranges);
    free(live.globalIndex);
    free(live.globals);
    free(live.sets);
    return status;
}

typedef struct SZrInterval {
    TZrUInt32 start;
    TZrUInt32 end;
    TZrUInt32 reg;
} SZrInterval;

static int compare_intervals(const void *left, const void *right) {
    const SZrInterval *a = (const SZrInterval *)left;
    const SZrInterval *b = (const SZrInterval *)right;
    if (a->start != b->start) return a->start < b->start ? -1 : 1;
    return a->reg < b->reg ? -1 : a->reg > b->reg;
}

static TZrByte lowest_register(TZrUInt32 mask) {
    TZrByte reg = 0u;
    while ((mask >> reg & 1u) == 0u) ++reg;
    return reg;
}

static TZrBool crosses_call(const TZrUInt32 *callsBefore, const SZrInterval *interval) {
    /* Calls c with start <= 2c+2 and end >= 2c+3. */
    TZrUInt32 first = interval->start <= 2u ? 0u : (interval->start - 1u) / 2u;
    TZrUInt32 last = interval->end < 3u ? 0u : (interval->end - 3u) / 2u + 1u;
    return (TZrBool)(last > first && callsBefore[last] != callsBefore[first]);
}

/* occupant[class][reg] is the interval index + 1 holding that hardware register. */
static void scan(const SZrMirFunction *function, const SZrMachineRegisterSet *registers,
                 const SZrInterval *intervals, TZrUInt32 count, const TZrUInt32 *callsBefore,
                 SZrMachineAllocation *allocation) {
    TZrUInt32 occupant[2][32];

    memset(occupant, 0, sizeof(occupant));
    for (TZrUInt32 i = 0u; i < count; ++i) {
        const SZrInterval *current = &intervals[i];
        TZrUInt32 class = function->regTypes[current->reg] == ZR_MIR_TYPE_F64 ? 1u : 0u;
        TZrBool crossing = crosses_call(callsBefore, current);
        TZrUInt32 callerSaved = class != 0u ? registers->floatCallerSaved : registers->callerSaved;
        TZrUInt32 calleeSaved = class != 0u ? 0u : registers->calleeSaved;
        TZrUInt32 allowed = calleeSaved | (crossing ? 0u : callerSaved);
        TZrUInt32 available = 0u;
        TZrByte chosen = ZR_MACHINE_NO_REGISTER;

        for (TZrUInt32 r = 0u; r < 32u; ++r) {
            if (occupant[class][r] != 0u && intervals[occupant[class][r] - 1u].end < current->start) {
                occupant[class][r] = 0u;
            }
            if ((allowed >> r & 1u) != 0u && occupant[class][r] == 0u) available |= 1u << r;
        }
        if (available != 0u) {
            TZrUInt32 preferred = available & callerSaved;
            if (preferred == 0u) preferred = available & allocation->usedCalleeSaved;
            chosen = lowest_register(preferred != 0u ? preferred : available);
        } else {
            /* Keep the shorter ranges in registers. */
            TZrUInt32 furthest = current->end;
            for (TZrUInt32 r = 0u; r < 32u; ++r) {
                if ((allowed >> r & 1u) != 0u && intervals[occupant[class][r] - 1u].end > furthest) {
                    furthest = intervals[occupant[class][r] - 1u].end;
                    chosen = (TZrByte)r;
                }
            }
            if (chosen == ZR_MACHINE_NO_REGISTER) continue;
            allocation->locations[intervals[occupant[class][chosen] - 1u].reg].reg = ZR_MACHINE_NO_REGISTER;
        }
        occupant[class][chosen] = i + 1u;
        allocation->locations[current->reg].reg = chosen;
        if ((calleeSaved >> chosen & 1u) != 0u) allocation->usedCalleeSaved |= 1u << chosen;
    }
}

/* Spill slots are shared by ranges that do not overlap. */
static TZrBool assign_slots(const SZrInterval *intervals, TZrUInt32 count, SZrMachineAllocation *allocation) {
    TZrUInt32 *slotEnd = ZR_NULL;
    TZrUInt32 capacity = 0u;

    for (TZrUInt32 i = 0u; i < count; ++i) {
        SZrMachineLocation *location = &allocation->locations[intervals[i].reg];
        TZrUInt32 slot = 0u;
        if (location->reg != ZR_MACHINE_NO_REGISTER) continue;
        while (slot < allocation->spillSlotCount && slotEnd[slot] >= intervals[i].start) ++slot;
        if (slot == allocation->spillSlotCount) {
            if (!zr_machine_reserve((void **)&slotEnd, &capacity, slot + 1u, sizeof(*slotEnd))) {
                free(slotEnd);
                return ZR_FALSE;
            }
            allocation->spillSlotCount++;
        }
        slotEnd[slot] = intervals[i].end;
        location->slot = slot;
    }
    free(slotEnd);
    return ZR_TRUE;
}

void zr_machine_allocation_free(SZrMachineAllocation *allocation) {
    free(allocation->locations);
    free(allocation->ranges);
    memset(allocation, 0, sizeof(*allocation));
}

EZrMachineStatus zr_machine_allocate(const SZrMirFunction *function, TZrUInt32 functionIndex,
                                     const SZrMachineRegisterSet *registers, SZrMachineAllocation *allocation,
                                     SZrMachineDiagnostic *diagnostic) {
    SZrInterval *intervals;
    TZrUInt32 *callsBefore;
    TZrUInt32 count = 0u;
    TZrBool ok;
    EZrMachineStatus status;

    memset(allocation, 0, sizeof(*allocation));
    status = zr_machine_live_ranges(function, functionIndex, &allocation->ranges, diagnostic);
    if (status != ZR_MACHINE_OK) return status;
    allocation->locations = (SZrMachineLocation *)calloc((TZrSize)function->regCount + 1u,
                                                         sizeof(*allocation->locations));
    intervals = (SZrInterval *)malloc(((TZrSize)function->regCount + 1u) * sizeof(*intervals));
    callsBefore = (TZrUInt32 *)calloc((TZrSize)function->instructionCount + 1u, sizeof(*callsBefore));
    ok = (TZrBool)(allocation->locations != ZR_NULL && intervals != ZR_NULL && callsBefore != ZR_NULL);
    if (ok) {
        for (TZrUInt32 i = 0u; i < function->instructionCount; ++i) {
            callsBefore[i + 1u] = callsBefore[i] + (function->instructions[i].opcode == ZR_MIR_OP_CALL ? 1u : 0u);
        }
        for (TZrUInt32 i = 0u; i < function->regCount; ++i) {
            allocation->locations[i].reg = ZR_MACHINE_NO_REGISTER;
            if (allocation->ranges[i].start == 0u) continue;
            intervals[count].start = allocation->ranges[i].start;
            intervals[count].end = allocation->ranges[i].end;
            intervals[count++].reg = i;
        }
        qsort(intervals, count, sizeof(*intervals), compare_intervals);
        scan(function, registers, intervals, count, callsBefore, allocation);
        ok = assign_slots(intervals, count, allocation);
    }
    free(intervals);
    free(callsBefore);
    if (!ok) {
        zr_machine_allocation_free(allocation);
        return zr_machine_fail(diagnostic, ZR_MACHINE_OUT_OF_MEMORY, functionIndex, ZR_MIR_ID_NONE,
                               "register allocation ran out of memory");
    }
    return ZR_MACHINE_OK;
}
