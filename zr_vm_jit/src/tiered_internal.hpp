#pragma once
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>
#include "zr_vm_core/execution_backend.h"
#include "zr_vm_jit/tiered.h"

namespace zrjit {
    struct Body {
        uint64_t module, generation, signature, hash, nullConstants;
        uint32_t symbol, slots, parameters, region, requestedRegion;
        std::vector<TZrInstruction> words;
        std::vector<int64_t> constants;
    };
    struct CompileInput {
        uint32_t abi = ZR_JIT_ENTRY_ABI;
        unsigned tier = 0;
        std::shared_ptr<const Body> body;
        std::vector<uint64_t> profile;
        uint64_t shape = 0, target = 0;
    };
    enum class Op {
        Reset,
        Copy,
        Constant,
        Add,
        Sub,
        Mul,
        Div,
        Mod,
        AddMod,
        Xor,
        Get,
        Set,
        Exit,
        Call,
        Jump,
        Gt,
        Ge,
        Le,
        Ne,
        Return
    };
    struct Node {
        Op op{};
        unsigned dst = 0, a = 0, b = 0, target = 0;
        uint32_t lhsId = 0, rhsId = 0, resultId = 0;
        unsigned extra = 0, materialize = 0;
        bool literal = false, join = false;
        uint64_t reads = 0, writes = 0;
    };
    struct Merge {
        uint32_t pc, result, slot;
        struct Edge {
            uint32_t block, value;
        };
        std::vector<Edge> inputs;
    };
    struct ScalarSSA {
        std::vector<Merge> merges;
        unsigned values = 0;
        bool build(const Body &, const SZrExecutionContract &, std::vector<Node> &);
    };
    struct NativeCode {
        TZrNativePtr address = 0;
        uint32_t bytes = 0;
        void *tracker = nullptr;
        std::vector<uint32_t> resumePcs;
        std::vector<uint64_t> frameMasks;
        uint64_t literalMask = 0;
        ~NativeCode();
    };
    struct Compiler {
        void *engine = nullptr;
        uint64_t triple = 0, layout = 0;
        std::mutex materialization;
        size_t objectBytes = 0;
        Compiler();
        ~Compiler();
        std::unique_ptr<NativeCode> compile(const CompileInput &, const SZrExecutionContract &, uint64_t id);
    };
    inline uint64_t digest(const void *p, size_t n, uint64_t h = 14695981039346656037ull) {
        auto b = static_cast<const uint8_t *>(p);
        while (n--)
            h = (h ^ *b++) * 1099511628211ull;
        return h ? h : 1;
    }
} // namespace zrjit
