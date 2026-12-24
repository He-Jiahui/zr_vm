#include "tiered_internal.hpp"
#if ZR_VM_JIT_HAS_ORC
extern "C" {
#include "zr_vm_core/exec_ir.h"
}
#include <array>

namespace zrjit {
    // PC-indexed blocks keep exits reversible. The synthetic entry provides a
    // predecessor for loop headers at PC zero. Slot tags and null kills are
    // recovery metadata. Only live i64 values enter the numeric SSA graph.
    bool ScalarSSA::build(const Body &body, const SZrExecutionContract &contract, std::vector<Node> &nodes) {
        using Slots = std::array<unsigned, ZR_JIT_MAX_SLOTS>;
        const unsigned count = static_cast<unsigned>(nodes.size());
        std::vector<SZrExecIrBlock> blocks(count + 1);
        std::vector<SZrExecIrInstruction> instructions;
        std::vector<SZrExecIrValue> vals;
        std::vector<SZrExecIrPhi> phis;
        std::vector<SZrExecIrPhiIncoming> incoming;
        std::vector<unsigned> operands, results, successors, predecessors;
        std::vector<std::vector<unsigned>> preds(count + 1);
        std::vector<uint64_t> live(count);
        std::vector<Slots> before(count), after(count + 1);
        auto edge = [&](unsigned src, unsigned dst) {
            successors.push_back(dst + 1);
            ++blocks[src].successors.count;
            preds[dst].push_back(src);
        };
        blocks[0].flags = ZR_EXEC_IR_BLOCK_FLAG_ENTRY;
        edge(0, 1);
        for (unsigned pc = 0; pc < count; ++pc) {
            auto &n = nodes[pc];
            blocks[pc + 1].successors.offset = static_cast<unsigned>(successors.size());
            if (n.op == Op::Return)
                continue;
            if (n.op >= Op::Jump)
                edge(pc + 1, n.target + 1);
            if (n.op != Op::Jump)
                edge(pc + 1, pc + 2);
        }
        bool changed;
        do {
            changed = false;
            for (unsigned i = count; i > 0; --i) {
                auto &n = nodes[i - 1];
                auto range = blocks[i].successors;
                uint64_t mask = n.reads;
                for (unsigned j = 0; j < range.count; ++j)
                    mask |= live[successors[range.offset + j] - 2] & ~n.writes;
                if (live[i - 1] != mask) {
                    live[i - 1] = mask;
                    changed = true;
                }
            }
        } while (changed);
        auto value = [&](unsigned type, bool external = false) {
            SZrExecIrValue v{};
            v.id = static_cast<unsigned>(vals.size() + 1);
            v.typeToken = type;
            v.nullability = ZR_EXEC_IR_NULLABILITY_NONNULL;
            if (external)
                v.flags = ZR_EXEC_IR_VALUE_FLAG_EXTERNAL_ENTRY;
            vals.push_back(v);
            return v.id;
        };
        constexpr unsigned integer = ZR_VALUE_TYPE_INT64, boolean = ZR_VALUE_TYPE_BOOL;
        for (unsigned i = 0; i < body.parameters; ++i)
            after[0][i] = value(integer, true);
        for (unsigned pc = 0; pc < count; ++pc) {
            if (preds[pc + 1].empty())
                return false;
            // A forward block with one predecessor inherits the same SSA
            // definitions. Only joins and unresolved loop edges need PHIs.
            const auto &incomingBlocks = preds[pc + 1];
            if (incomingBlocks.size() == 1 && incomingBlocks.front() <= pc)
                before[pc] = after[incomingBlocks.front()];
            else {
                nodes[pc].join = true;
                for (unsigned i = 0; i < body.slots; ++i)
                    if ((live[pc] >> i) & 1)
                        before[pc][i] = value(integer);
            }
            after[pc + 1] = before[pc];
            auto &n = nodes[pc];
            if (n.writes)
                after[pc + 1][n.dst] = n.resultId = n.op == Op::Reset ? 0 : value(integer);
        }
        for (unsigned block = 0; block <= count; ++block) {
            auto &bb = blocks[block];
            bb.id = block + 1;
            bb.predecessors.offset = static_cast<unsigned>(predecessors.size());
            for (auto pred: preds[block]) {
                predecessors.push_back(pred + 1);
                ++bb.predecessors.count;
            }
            bb.instructions.offset = static_cast<unsigned>(instructions.size());
            auto emit = [&](EZrExecIrOpcode op, unsigned type = 0, unsigned result = 0, unsigned a = 0,
                            unsigned b = 0) -> SZrExecIrInstruction & {
                SZrExecIrInstruction inst{};
                inst.opcode = op;
                inst.sourceId = block + 1;
                inst.typeToken = type;
                inst.operands.offset = static_cast<unsigned>(operands.size());
                if (a) {
                    operands.push_back(a);
                    ++inst.operands.count;
                }
                if (b) {
                    operands.push_back(b);
                    ++inst.operands.count;
                }
                if (result) {
                    inst.results.offset = static_cast<unsigned>(results.size());
                    inst.results.count = 1;
                    results.push_back(result);
                    vals[result - 1].definition = static_cast<unsigned>(instructions.size() + 1);
                }
                ++bb.instructions.count;
                instructions.push_back(inst);
                return instructions.back();
            };
            if (!block)
                emit(ZR_EXEC_IR_OPCODE_BRANCH);
            else {
                unsigned pc = block - 1;
                auto &n = nodes[pc];
                bb.phis.offset = static_cast<unsigned>(phis.size());
                for (unsigned i = 0; n.join && i < body.slots; ++i) {
                    auto result = before[pc][i];
                    if (!result)
                        continue;
                    SZrExecIrPhi phi{};
                    phi.result = result;
                    phi.incomings.offset = static_cast<unsigned>(incoming.size());
                    Merge merge{pc, result, i, {}};
                    for (auto pred: preds[block]) {
                        unsigned source = after[pred][i];
                        if (!source)
                            return false;
                        incoming.push_back({pred + 1, source});
                        ++phi.incomings.count;
                        merge.inputs.push_back({pred, source});
                    }
                    merges.push_back(std::move(merge));
                    phis.push_back(phi);
                    ++bb.phis.count;
                }
                if (n.reads)
                    n.lhsId = before[pc][n.a];
                if (n.literal) {
                    auto id = n.op == Op::Constant ? n.resultId : value(integer);
                    emit(ZR_EXEC_IR_OPCODE_CONSTANT, integer, id).layoutId = n.b;
                    n.rhsId = id;
                } else if (n.op == Op::Add || n.op == Op::Sub || n.op == Op::Mul || (n.op >= Op::Gt && n.op <= Op::Ne))
                    n.rhsId = before[pc][n.b];
                if (n.op == Op::Copy)
                    emit(ZR_EXEC_IR_OPCODE_COPY, integer, n.resultId, n.lhsId);
                if (n.op == Op::Add || n.op == Op::Sub || n.op == Op::Mul)
                    emit(n.op == Op::Add   ? ZR_EXEC_IR_OPCODE_ADD
                         : n.op == Op::Sub ? ZR_EXEC_IR_OPCODE_SUB
                                           : ZR_EXEC_IR_OPCODE_MUL,
                         integer, n.resultId, n.lhsId, n.rhsId);
                if (n.op == Op::Return)
                    emit(ZR_EXEC_IR_OPCODE_RETURN, integer, 0, n.lhsId);
                else if (n.op >= Op::Gt) {
                    auto test = value(boolean);
                    unsigned predicate = n.op == Op::Gt   ? ZR_EXEC_IR_COMPARE_KIND_GREATER
                                         : n.op == Op::Le ? ZR_EXEC_IR_COMPARE_KIND_LESS_EQUAL
                                         : n.op == Op::Ne ? ZR_EXEC_IR_COMPARE_KIND_NOT_EQUAL
                                                          : ZR_EXEC_IR_COMPARE_KIND_GREATER_EQUAL;
                    emit(ZR_EXEC_IR_OPCODE_COMPARE, predicate, test, n.lhsId, n.rhsId);
                    emit(ZR_EXEC_IR_OPCODE_CONDITIONAL_BRANCH, 0, 0, test);
                } else
                    emit(ZR_EXEC_IR_OPCODE_BRANCH);
            }
            instructions.back().successorRange = bb.successors;
            bb.terminatorInstructionId = static_cast<unsigned>(instructions.size());
        }
        SZrExecIrFunction f{};
        f.id = f.entryBlockId = 1;
        f.contract = contract;
        f.functionToken = contract.targetToken;
        f.signatureHash = contract.signatureHash;
#define POOL(field, name, vec)                                                                                         \
    f.field = vec.data();                                                                                              \
    f.name##Count = f.name##Capacity = static_cast<unsigned>(vec.size())
        POOL(values, value, vals);
        POOL(blocks, block, blocks);
        POOL(instructions, instruction, instructions);
        POOL(operandPool, operand, operands);
        POOL(resultPool, result, results);
        POOL(phiPool, phi, phis);
        POOL(phiIncoming, phiIncoming, incoming);
        POOL(predecessors, predecessor, predecessors);
        POOL(successors, successor, successors);
#undef POOL
        values = f.valueCount;
        SZrExecIrDiagnostic diagnostic{};
        return ZrCore_ExecIr_VerifyFunction(&f, ZR_EXEC_IR_VERIFY_ALL, &diagnostic);
    }
} // namespace zrjit
#endif
