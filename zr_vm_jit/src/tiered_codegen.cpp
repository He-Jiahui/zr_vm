#include "tiered_internal.hpp"
#if ZR_VM_JIT_HAS_ORC
#include <algorithm>
#include <cstring>
#include <limits>
#include <llvm-c/Core.h>
#include <llvm-c/LLJIT.h>
#include <llvm-c/Target.h>
#include <llvm-c/Transforms/PassBuilder.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/MDBuilder.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <string>

namespace zrjit {
    using namespace llvm;
    static bool ok(LLVMErrorRef err) {
        if (!err)
            return true;
        LLVMConsumeError(err);
        return false;
    }
    Compiler::Compiler() {
        if (LLVMInitializeNativeTarget() || LLVMInitializeNativeAsmPrinter())
            return;
        LLVMOrcLLJITRef jit = nullptr;
        if (!ok(LLVMOrcCreateLLJIT(&jit, nullptr)))
            return;
        engine = jit;
        auto t = LLVMOrcLLJITGetTripleString(jit), l = LLVMOrcLLJITGetDataLayoutStr(jit);
        triple = digest(t, std::strlen(t));
        layout = digest(l, std::strlen(l));
        // Each compiler serializes materialization. Charge emitted object bytes,
        // including data and relocation overhead, before accepting a code version.
        LLVMOrcObjectTransformLayerSetTransform(
                LLVMOrcLLJITGetObjTransformLayer(jit),
                [](void *p, LLVMMemoryBufferRef *obj) -> LLVMErrorRef {
                    static_cast<Compiler *>(p)->objectBytes += LLVMGetBufferSize(*obj);
                    return nullptr;
                },
                this);
    }
    Compiler::~Compiler() {
        if (engine)
            ok(LLVMOrcDisposeLLJIT(static_cast<LLVMOrcLLJITRef>(engine)));
    }
    NativeCode::~NativeCode() {
        if (!tracker)
            return;
        auto rt = static_cast<LLVMOrcResourceTrackerRef>(tracker);
        ok(LLVMOrcResourceTrackerRemove(rt));
        LLVMOrcReleaseResourceTracker(rt);
    }

    // A closed i64 subset. Verify every successor, operand and definite assignment
    // before emitting either tier. Branch targets always refer to original PCs.
    static bool decode(const Body &f, std::vector<Node> &nodes) {
        if (f.words.empty() || f.slots > 64 || f.parameters > f.slots)
            return false;
        const unsigned count = static_cast<unsigned>(f.words.size());
        nodes.resize(count);
        for (unsigned pc = 0; pc < count; ++pc) {
            auto &n = nodes[pc];
            const auto &w = f.words[pc].instruction;
            n.dst = w.operandExtra;
            n.a = w.operand.operand1[0];
            n.b = w.operand.operand1[1];
            auto rel = static_cast<int16_t>(n.b);
            n.target = pc + 1 + rel;
            switch (w.operationCode) {
                case ZR_INSTRUCTION_ENUM(FUNCTION_RETURN):
                    if (n.dst != 1 || n.b || n.a >= f.slots)
                        return false;
                    n.op = Op::Return;
                    n.reads = uint64_t(1) << n.a;
                    continue;
                case ZR_INSTRUCTION_ENUM(JUMP):
                    n.op = Op::Jump;
                    n.target = pc + 1 + w.operand.operand2[0];
                    if (n.target >= count)
                        return false;
                    continue;
                case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL):
                    if (n.dst >= f.slots || pc + 1 >= count)
                        return false;
                    n.op = Op::Reset;
                    n.writes = uint64_t(1) << n.dst;
                    continue;
                case ZR_INSTRUCTION_ENUM(GET_STACK):
                case ZR_INSTRUCTION_ENUM(SET_STACK):
                    n.op = Op::Copy;
                    n.a = w.operand.operand2[0];
                    break;
                case ZR_INSTRUCTION_ENUM(GET_CONSTANT):
                    n.op = Op::Constant;
                    n.b = w.operand.operand2[0];
                    n.literal = true;
                    break;
#define ZR_BINARY(NAME, KIND)                                                                                          \
    case ZR_INSTRUCTION_ENUM(NAME##_SIGNED_CONST):                                                                     \
    case ZR_INSTRUCTION_ENUM(NAME##_SIGNED_CONST_PLAIN_DEST):                                                          \
        n.literal = true;                                                                                              \
        [[fallthrough]];                                                                                               \
    case ZR_INSTRUCTION_ENUM(NAME##_SIGNED):                                                                           \
    case ZR_INSTRUCTION_ENUM(NAME##_SIGNED_PLAIN_DEST):                                                                \
        n.op = Op::KIND;                                                                                               \
        break
                    ZR_BINARY(ADD, Add);
                    ZR_BINARY(SUB, Sub);
                    ZR_BINARY(MUL, Mul);
#undef ZR_BINARY
                case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST):
                    n.literal = true;
                    [[fallthrough]];
                case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED):
                    n.op = Op::Gt;
                    break;
                case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED):
                    n.op = Op::Le;
                    break;
                case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST):
                    n.literal = true;
                    n.op = Op::Ge;
                    break;
                case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST):
                    n.literal = true;
                    [[fallthrough]];
                case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED):
                    n.op = Op::Ne;
                    break;
                default:
                    return false;
            }
            if (pc + 1 >= count || n.dst >= f.slots)
                return false;
            if (n.op >= Op::Gt) {
                if (n.target >= count)
                    return false;
                n.b = n.a;
                n.a = n.dst;
            } else
                n.writes = uint64_t(1) << n.dst;
            if (n.op != Op::Constant) {
                if (n.a >= f.slots)
                    return false;
                n.reads = uint64_t(1) << n.a;
            }
            if (n.literal) {
                if (n.b >= f.constants.size() || (f.nullConstants & (uint64_t(1) << n.b)))
                    return false;
            } else if (n.op != Op::Copy) {
                if (n.b >= f.slots)
                    return false;
                n.reads |= uint64_t(1) << n.b;
            }
        }
        std::vector<uint64_t> initialized(count, UINT64_MAX);
        initialized[0] = f.parameters == 64 ? UINT64_MAX : (uint64_t(1) << f.parameters) - 1;
        std::vector<unsigned> work{0};
        std::vector<bool> seen(count);
        seen[0] = true;
        while (!work.empty()) {
            unsigned pc = work.back();
            work.pop_back();
            const auto &n = nodes[pc];
            if (n.reads & ~initialized[pc])
                return false;
            auto merge = [&](unsigned dst) {
                auto mask = initialized[dst] &
                            (n.op == Op::Reset ? initialized[pc] & ~n.writes : initialized[pc] | n.writes);
                if (!seen[dst] || initialized[dst] != mask) {
                    seen[dst] = true;
                    initialized[dst] = mask;
                    work.push_back(dst);
                }
            };
            if (n.op == Op::Return)
                continue;
            if (n.op != Op::Jump)
                merge(pc + 1);
            if (n.op >= Op::Jump)
                merge(n.target);
        }
        return true;
    }

#include "tiered_region.inc"

    // Fold complete iterations of a profiled counted loop. Each accumulator
    // changes monotonically by +/- the nonnegative induction variable. A
    // checked final value therefore proves every intermediate value fits.
    // Leave the scalar path intact for all other ranges and for faults.
    static void reduceLoop(IRBuilder<> &b, const CompileInput &input, unsigned pc, const std::vector<Node> &nodes,
                           const ScalarSSA &ssa, const std::vector<Value *> &values, const std::vector<Value *> &slots,
                           Value *remaining, Value *dirty, Value *nulls) {
        const Node &test = nodes[pc];
        if (test.op != Op::Le || test.target < pc + 4 || test.a == test.b)
            return;
        unsigned back = test.target - 1;
        if (nodes[back].op != Op::Jump || nodes[back].target != pc || !input.profile[2 * back])
            return;
        const auto &step = nodes[back - 1];
        if (step.op != Op::Add || step.dst != test.b || step.a != test.b || !step.literal ||
            input.body->constants[step.b] != 1)
            return;
        uint64_t writes = step.writes;
        for (unsigned i = pc + 1; i < back - 1; ++i) {
            const auto &n = nodes[i];
            if ((n.op != Op::Add && n.op != Op::Sub) || n.literal || n.dst == test.a || n.a != n.dst || n.b != test.b ||
                (writes & n.writes))
                return;
            writes |= n.writes;
        }
        auto header = b.GetInsertBlock();
        auto fast = BasicBlock::Create(b.getContext(), "reduce", header->getParent());
        auto slow = BasicBlock::Create(b.getContext(), "scalar", header->getParent());
        auto i64 = b.getInt64Ty();
        auto bound = values[test.lhsId], first = values[test.rhsId];
        auto left = b.CreateLoad(b.getInt32Ty(), remaining);
        auto cost = b.getInt32(test.target - pc);
        auto allowed = b.CreateZExt(b.CreateUDiv(left, cost), i64);
        auto distance = b.CreateSub(bound, first);
        auto count = b.CreateSelect(b.CreateICmpULT(distance, allowed), distance, allowed);
        // The entire induction range fits [0, INT32_MAX]. This also bounds
        // count * (2*first + count - 1) below INT64_MAX before division.
        Value *valid = b.CreateAnd(b.CreateICmpULE(bound, b.getInt64(INT32_MAX)), b.CreateICmpULT(first, bound));
        valid = b.CreateAnd(valid, b.CreateICmpUGT(count, b.getInt64(1)));
        auto last = b.CreateSub(b.CreateAdd(first, count), b.getInt64(1));
        auto sum = b.CreateLShr(b.CreateMul(count, b.CreateAdd(first, last)), 1);
        std::vector<Value *> updated(slots.size());
        updated[test.b] = b.CreateAdd(first, count);
        for (unsigned i = pc + 1; i < back - 1; ++i) {
            const auto &n = nodes[i];
            auto intrinsic = n.op == Op::Add ? Intrinsic::sadd_with_overflow : Intrinsic::ssub_with_overflow;
            auto pair = b.CreateBinaryIntrinsic(intrinsic, b.CreateLoad(i64, slots[n.dst]), sum);
            valid = b.CreateAnd(valid, b.CreateNot(b.CreateExtractValue(pair, 1)));
            updated[n.dst] = b.CreateExtractValue(pair, 0);
        }
        b.CreateCondBr(valid, fast, slow);
        b.SetInsertPoint(fast);
        for (unsigned i = 0; i < updated.size(); ++i)
            if (updated[i])
                b.CreateStore(updated[i], slots[i]);
        b.CreateStore(b.CreateOr(b.CreateLoad(i64, dirty), b.getInt64(writes)), dirty);
        b.CreateStore(b.CreateAnd(b.CreateLoad(i64, nulls), b.getInt64(~writes)), nulls);
        b.CreateStore(b.CreateSub(left, b.CreateMul(b.CreateTrunc(count, b.getInt32Ty()), cost)), remaining);
        for (const auto &merge: ssa.merges) {
            if (merge.pc != pc)
                continue;
            auto phi = cast<PHINode>(values[merge.result]);
            phi->addIncoming(updated[merge.slot] ? updated[merge.slot] : phi, fast);
        }
        b.CreateBr(header);
        b.SetInsertPoint(slow);
    }

    static bool lower(Module &module, const std::string &name, const CompileInput &input,
                      const std::vector<Node> &nodes, const ScalarSSA &ssa, NativeCode &code) {
        auto &c = module.getContext();
        IRBuilder<> b(c);
        auto i64 = b.getInt64Ty(), i32 = b.getInt32Ty();
#if LLVM_VERSION_MAJOR >= 15
        auto p = PointerType::getUnqual(c);
#else
        auto p = b.getInt8PtrTy();
#endif
        auto fn = Function::Create(FunctionType::get(i32, {p, p}, false), Function::ExternalLinkage, name, module);
        auto block = [&](const char *label) { return BasicBlock::Create(c, label, fn); };
        b.SetInsertPoint(block("entry"));
        auto field = [&](Value *base, unsigned offset, Type *type) {
            return b.CreateBitCast(b.CreateConstGEP1_32(b.getInt8Ty(), base, offset), PointerType::getUnqual(type));
        };
        auto ctx = fn->getArg(0), out = fn->getArg(1);
        auto fuel = b.CreateLoad(i32, field(ctx, offsetof(SZrJitExecutionContext, fuel), i32));
        auto edges = b.CreateLoad(p, field(ctx, offsetof(SZrJitExecutionContext, edges), p));
        const bool region = input.body->region != 0;
        const bool useSSA = input.tier && !region;
        auto writable = b.CreateLoad(i64, field(ctx, offsetof(SZrJitExecutionContext, writable), i64));
        auto integers = b.CreateAlloca(i64);
        b.CreateStore(b.CreateLoad(i64, field(ctx, offsetof(SZrJitExecutionContext, integers), i64)), integers);
        auto remaining = b.CreateAlloca(i32), dirty = b.CreateAlloca(i64);
        auto nulls = b.CreateAlloca(i64);
        b.CreateStore(b.getInt64(0), nulls);
        b.CreateStore(fuel, remaining);
        b.CreateStore(b.getInt64(0), dirty);
        std::vector<Value *> slots;
        for (unsigned i = 0; i < input.body->slots; ++i) {
            auto addr = field(ctx, i * 8, i64);
            if (input.tier) {
                auto reg = b.CreateAlloca(i64);
                b.CreateStore(b.CreateLoad(i64, addr), reg);
                slots.push_back(reg);
            } else
                slots.push_back(addr);
        }
        auto done = block("exit");
        auto reason = b.CreateAlloca(i32), resume = b.CreateAlloca(i32);
        auto leave = [&](unsigned pc, EZrJitExitKind why) {
            code.resumePcs.push_back(pc);
            b.CreateStore(b.getInt32(pc), resume);
            b.CreateStore(b.getInt32(why), reason);
            b.CreateBr(done);
        };
        std::vector<BasicBlock *> blocks;
        for (size_t i = 0; i < nodes.size(); ++i)
            blocks.push_back(block("pc"));
        std::vector<Value *> values(ssa.values + 1);
        std::vector<BasicBlock *> tails(nodes.size() + 1);
        tails[0] = b.GetInsertBlock();
        std::vector<Value *> liveIn;
        if (useSSA) {
            for (auto slot: slots)
                liveIn.push_back(b.CreateLoad(i64, slot));
            for (unsigned i = 0; i < input.body->parameters; ++i)
                values[i + 1] = liveIn[i];
        }
        auto startPc = b.CreateLoad(i32, field(ctx, offsetof(SZrJitExecutionContext, startPc), i32));
        auto invalidEntry = block("invalid.entry");
        auto entries = b.CreateSwitch(startPc, invalidEntry);
        for (unsigned i = 0; i < nodes.size(); ++i)
            if (nodes[i].op != Op::Exit && nodes[i].op != Op::Call)
                entries->addCase(b.getInt32(i), blocks[i]);
        b.SetInsertPoint(invalidEntry);
        b.CreateStore(startPc, resume);
        b.CreateStore(b.getInt32(ZR_JIT_REGION_END), reason);
        b.CreateBr(done);
        for (const auto &merge: ssa.merges) {
            b.SetInsertPoint(blocks[merge.pc]);
            values[merge.result] = b.CreatePHI(i64, static_cast<unsigned>(merge.inputs.size()));
        }
        for (unsigned pc = 0; pc < nodes.size(); ++pc) {
            auto &n = nodes[pc];
            b.SetInsertPoint(blocks[pc]);
            if (n.op == Op::Exit || n.op == Op::Call) {
                leave(pc, n.op == Op::Call ? ZR_JIT_VM_CALL : ZR_JIT_REGION_END);
                continue;
            }
            if (n.op == Op::Return) {
                leave(pc, ZR_JIT_RETURN);
                continue;
            }
            if (useSSA && n.join)
                reduceLoop(b, input, pc, nodes, ssa, values, slots, remaining, dirty, nulls);
            auto left = b.CreateLoad(i32, remaining);
            auto poll = block("poll"), run = block("run");
            b.CreateCondBr(b.CreateIsNull(left), poll, run);
            b.SetInsertPoint(poll);
            leave(pc, ZR_JIT_SAFEPOINT);
            b.SetInsertPoint(run);
            auto consume = [&] {
                tails[pc + 1] = b.GetInsertBlock();
                b.CreateStore(b.CreateSub(left, b.getInt32(1)), remaining);
            };
            auto guard = [&](Value *ok) {
                auto fail = block("miss"), next = block("checked");
                b.CreateCondBr(ok, next, fail);
                b.SetInsertPoint(fail);
                leave(pc, ZR_JIT_RESUME_INTERPRETER);
                b.SetInsertPoint(next);
            };
            if (region && (n.reads || n.writes)) {
                auto invalid = b.CreateOr(b.CreateAnd(b.CreateNot(b.CreateLoad(i64, integers)), b.getInt64(n.reads)),
                                          b.CreateAnd(b.CreateNot(writable), b.getInt64(n.writes)));
                guard(b.CreateIsNull(invalid));
            }
            if (n.op == Op::Get || n.op == Op::Set) {
                auto helper = b.CreateLoad(p, field(ctx, offsetof(SZrJitExecutionContext, field), p));
                auto frame = b.CreateLoad(p, field(ctx, offsetof(SZrJitExecutionContext, frame), p));
                auto type = FunctionType::get(i32, {p, i32, PointerType::getUnqual(i64)}, false);
                auto success = b.CreateCall(type, b.CreateBitCast(helper, PointerType::getUnqual(type)),
                                            {frame, b.getInt32(pc), slots[n.dst]});
                auto counter = b.CreateSelect(b.CreateIsNull(success),
                                              field(ctx, offsetof(SZrJitExecutionContext, fieldMisses), i32),
                                              field(ctx, offsetof(SZrJitExecutionContext, fieldHits), i32));
                b.CreateStore(b.CreateAdd(b.CreateLoad(i32, counter), b.getInt32(1)), counter);
                guard(b.CreateIsNotNull(success));
                consume();
                if (n.writes) {
                    b.CreateStore(b.CreateOr(b.CreateLoad(i64, integers), b.getInt64(n.writes)), integers);
                    b.CreateStore(b.CreateAnd(b.CreateLoad(i64, nulls), b.getInt64(~n.writes)), nulls);
                    b.CreateStore(b.CreateOr(b.CreateLoad(i64, dirty), b.getInt64(n.writes)), dirty);
                }
                b.CreateBr(blocks[pc + 1]);
                continue;
            }
            if (n.op == Op::Reset) {
                consume();
                if (region)
                    b.CreateStore(b.CreateAnd(b.CreateLoad(i64, integers), b.getInt64(~n.writes)), integers);
                b.CreateStore(b.CreateOr(b.CreateLoad(i64, nulls), b.getInt64(n.writes)), nulls);
                b.CreateBr(blocks[pc + 1]);
                continue;
            }
            if (n.op == Op::Jump) {
                if (!input.tier && n.target <= pc) {
                    auto counter = field(edges, 16 * pc, i64);
                    b.CreateStore(b.CreateAdd(b.CreateLoad(i64, counter), b.getInt64(1)), counter);
                }
                consume();
                b.CreateBr(blocks[n.target]);
                continue;
            }
            Value *a = n.op == Op::Constant ? nullptr : n.join ? values[n.lhsId] : b.CreateLoad(i64, slots[n.a]);
            Value *rhs = nullptr;
            if (n.literal)
                rhs = b.getInt64(input.body->constants[n.b]);
            else if (n.op != Op::Copy)
                rhs = n.join ? values[n.rhsId] : b.CreateLoad(i64, slots[n.b]);
            if (n.op >= Op::Gt) {
                auto pred = n.op == Op::Gt   ? CmpInst::ICMP_SGT
                            : n.op == Op::Ge ? CmpInst::ICMP_SGE
                            : n.op == Op::Le ? CmpInst::ICMP_SLE
                                             : CmpInst::ICMP_NE;
                auto cond = b.CreateICmp(pred, a, rhs);
                consume();
                MDNode *weights = nullptr;
                if (!input.tier) {
                    auto offset = b.CreateSelect(cond, b.getInt32(16 * pc), b.getInt32(16 * pc + 8));
                    auto counter =
                            b.CreateBitCast(b.CreateGEP(b.getInt8Ty(), edges, offset), PointerType::getUnqual(i64));
                    b.CreateStore(b.CreateAdd(b.CreateLoad(i64, counter), b.getInt64(1)), counter);
                } else {
                    auto weight = [&](unsigned i) {
                        return uint32_t(1 + std::min<uint64_t>(input.profile[i], 0x3fffffff));
                    };
                    weights = MDBuilder(c).createBranchWeights(weight(2 * pc), weight(2 * pc + 1));
                }
                b.CreateCondBr(cond, blocks[n.target], blocks[pc + 1], weights);
                continue;
            }
            Value *value = n.op == Op::Copy ? a : rhs;
            if (n.op == Op::Add || n.op == Op::Sub || n.op == Op::Mul || n.op == Op::AddMod) {
                auto kind = (n.op == Op::Add || n.op == Op::AddMod) ? Intrinsic::sadd_with_overflow
                            : n.op == Op::Sub                       ? Intrinsic::ssub_with_overflow
                                                                    : Intrinsic::smul_with_overflow;
                auto pair = b.CreateBinaryIntrinsic(kind, a, rhs);
                auto fail = block("overflow"), commit = block("commit");
                b.CreateCondBr(b.CreateExtractValue(pair, 1), fail, commit);
                b.SetInsertPoint(fail);
                leave(pc, ZR_JIT_RESUME_INTERPRETER);
                b.SetInsertPoint(commit);
                value = b.CreateExtractValue(pair, 0);
            }
            if (n.op == Op::Xor)
                value = b.CreateXor(a, rhs);
            if (n.op == Op::Div || n.op == Op::Mod || n.op == Op::AddMod) {
                auto divisor = n.op == Op::AddMod ? b.getInt64(input.body->constants[n.extra]) : rhs;
                auto dividend = n.op == Op::AddMod ? value : a;
                guard(b.CreateIsNotNull(divisor));
                auto minusOne = b.CreateICmpEQ(divisor, b.getInt64(-1));
                if (n.op == Op::Div) {
                    guard(b.CreateNot(b.CreateAnd(minusOne, b.CreateICmpEQ(dividend, b.getInt64(INT64_MIN)))));
                    value = b.CreateSDiv(dividend, divisor);
                } else
                    value = b.CreateSRem(dividend, b.CreateSelect(minusOne, b.getInt64(1), divisor));
            }
            if (useSSA)
                values[n.resultId] = value;
            if (n.materialize)
                b.CreateStore(n.materialize == 1 ? rhs : a, slots[n.extra]);
            if (region)
                b.CreateStore(b.CreateOr(b.CreateLoad(i64, integers), b.getInt64(n.writes)), integers);
            consume();
            b.CreateStore(value, slots[n.dst]);
            b.CreateStore(b.CreateAnd(b.CreateLoad(i64, nulls), b.getInt64(~n.writes)), nulls);
            b.CreateStore(b.CreateOr(b.CreateLoad(i64, dirty), b.getInt64(n.writes)), dirty);
            b.CreateBr(blocks[pc + 1]);
        }
        for (const auto &merge: ssa.merges) {
            auto phi = cast<PHINode>(values[merge.result]);
            if (merge.pc)
                phi->addIncoming(liveIn[merge.slot], tails[0]);
            for (auto edge: merge.inputs) {
                if (!tails[edge.block])
                    return false;
                // Direct poll entries add LLVM predecessors which are absent
                // from guest SSA. Load the outgoing value at the edge so it
                // dominates even when the guest definition was skipped.
                if (!edge.block)
                    phi->addIncoming(liveIn[merge.slot], tails[0]);
                else {
                    b.SetInsertPoint(tails[edge.block]->getTerminator());
                    phi->addIncoming(b.CreateLoad(i64, slots[merge.slot]), tails[edge.block]);
                }
            }
        }
        b.SetInsertPoint(done);
        if (input.tier)
            for (unsigned i = 0; i < slots.size(); ++i)
                b.CreateStore(b.CreateLoad(i64, slots[i]), field(ctx, i * 8, i64));
        b.CreateStore(b.CreateLoad(i64, nulls), field(out, offsetof(SZrJitExitState, nulls), i64));
        b.CreateStore(b.CreateLoad(i64, dirty), field(out, offsetof(SZrJitExitState, written), i64));
        b.CreateStore(b.CreateLoad(i32, resume), field(out, offsetof(SZrJitExitState, resumePc), i32));
        b.CreateStore(b.CreateSub(fuel, b.CreateLoad(i32, remaining)),
                      field(out, offsetof(SZrJitExitState, executed), i32));
        b.CreateRet(b.CreateLoad(i32, reason));
        return !verifyModule(module);
    }

    std::unique_ptr<NativeCode> Compiler::compile(const CompileInput &input, const SZrExecutionContract &contract,
                                                  uint64_t id) {
        std::vector<Node> nodes;
        if (!engine || input.abi != ZR_JIT_ENTRY_ABI ||
            !(input.body->region ? decodeRegion(*input.body, nodes) : decode(*input.body, nodes)) ||
            (input.tier && input.profile.size() != nodes.size() * 2))
            return {};
        auto jit = static_cast<LLVMOrcLLJITRef>(engine);
        auto code = std::make_unique<NativeCode>();
        // A native slice ends before a VM operation. Only materialize slots
        // reachable within that slice, including every branch and poll exit.
        for (const auto &node: nodes) {
            if (node.literal)
                code->literalMask |= uint64_t(1) << node.b;
            if (node.op == Op::AddMod)
                code->literalMask |= uint64_t(1) << node.extra;
        }
        code->frameMasks.resize(nodes.size());
        bool changed;
        do {
            changed = false;
            for (size_t i = nodes.size(); i-- > 0;) {
                const auto &n = nodes[i];
                uint64_t mask = n.reads | n.writes;
                if (n.op != Op::Exit && n.op != Op::Return && n.op != Op::Call) {
                    if (n.op != Op::Jump)
                        mask |= code->frameMasks[i + 1];
                    if (n.op >= Op::Jump)
                        mask |= code->frameMasks[n.target];
                }
                if (mask != code->frameMasks[i]) {
                    code->frameMasks[i] = mask;
                    changed = true;
                }
            }
        } while (changed);
        std::string name = "zr_method_" + std::to_string(id);
        auto context = LLVMOrcCreateNewThreadSafeContext();
        std::unique_ptr<LLVMOrcOpaqueThreadSafeContext, decltype(&LLVMOrcDisposeThreadSafeContext)> owner(
                context, LLVMOrcDisposeThreadSafeContext);
        auto module = std::make_unique<Module>(name, *unwrap(LLVMOrcThreadSafeContextGetContext(context)));
        module->setTargetTriple(LLVMOrcLLJITGetTripleString(jit));
        module->setDataLayout(LLVMOrcLLJITGetDataLayoutStr(jit));
        ScalarSSA ssa;
        if (input.tier && !input.body->region && !ssa.build(*input.body, contract, nodes))
            return {};
        if (!lower(*module, name, input, nodes, ssa, *code))
            return {};
        if (input.tier) {
            auto opts = LLVMCreatePassBuilderOptions();
            auto err = LLVMRunPasses(wrap(module.get()), "default<O2>", nullptr, opts);
            LLVMDisposePassBuilderOptions(opts);
            if (!ok(err) || verifyModule(*module))
                return {};
        }
        std::lock_guard<std::mutex> lock(materialization);
        auto jd = LLVMOrcLLJITGetMainJITDylib(jit);
        auto rt = LLVMOrcJITDylibCreateResourceTracker(jd);
        code->tracker = rt;
        auto tsm = LLVMOrcCreateNewThreadSafeModule(wrap(module.release()), context);
        objectBytes = 0;
        if (!ok(LLVMOrcLLJITAddLLVMIRModuleWithRT(jit, rt, tsm)))
            return {};
        LLVMOrcExecutorAddress addr = 0;
        if (!ok(LLVMOrcLLJITLookup(jit, &addr, name.c_str())) || !addr || !objectBytes || objectBytes > UINT32_MAX)
            return {};
        code->address = static_cast<TZrNativePtr>(addr);
        code->bytes = static_cast<uint32_t>(objectBytes);
        return code;
    }
} // namespace zrjit
#endif
