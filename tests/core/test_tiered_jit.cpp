#ifdef NDEBUG
#undef NDEBUG
#endif
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>
#include "tiered_bridge.h"

using namespace std::chrono_literals;
static TZrInstruction word(unsigned opcode, unsigned d, unsigned a, unsigned b) {
    TZrInstruction w{};
    w.instruction.operationCode = opcode;
    w.instruction.operandExtra = d;
    w.instruction.operand.operand1[0] = a;
    w.instruction.operand.operand1[1] = b;
    return w;
}
struct Engine {
    void *runtime;
    explicit Engine(SZrJitOptions options) : runtime(zr_tiered_create(&options, 123)) { assert(runtime); }
    ~Engine() { zr_tiered_destroy(runtime); }
    SZrJitStats stats() {
        SZrJitStats s{};
        assert(zr_tiered_stats(runtime, &s));
        return s;
    }
    template<class Check>
    void await(Check check) {
        auto start = std::chrono::steady_clock::now();
        while (!check(stats())) {
            assert(std::chrono::steady_clock::now() - start < 15s);
            std::this_thread::sleep_for(1ms);
        }
    }
    bool call(const SZrJitBodyView &view, int64_t a, int64_t b, int64_t expected, unsigned pc, unsigned fuel = 255) {
        SZrJitExecutionContext ctx{};
        ctx.abi = ZR_JIT_ENTRY_ABI;
        ctx.fuel = fuel;
        ctx.slots[0] = a;
        ctx.slots[1] = b;
        SZrJitExitState out{};
        if (!zr_tiered_dispatch(runtime, &view, &ctx, &out))
            return false;
        assert(out.resumePc == pc && out.executed <= fuel);
        assert(ctx.slots[2] == expected);
        return true;
    }
};
// Independently execute a two-accumulator loop at every possible poll boundary.
// Compare all visible writes and the first unexecuted PC, including failure in
// the second accumulator after the first store of an iteration has committed.
static void checkLoop(SZrJitOptions options) {
    TZrInstruction words[] = {word(ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED), 0, 1, 4),
                              word(ZR_INSTRUCTION_ENUM(ADD_SIGNED), 2, 2, 1),
                              word(ZR_INSTRUCTION_ENUM(SUB_SIGNED), 3, 3, 1),
                              word(ZR_INSTRUCTION_ENUM(ADD_SIGNED_CONST), 1, 1, 0),
                              word(ZR_INSTRUCTION_ENUM(JUMP), 0, 0, 0),
                              word(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1, 2, 0)};
    words[4].instruction.operand.operand2[0] = -5;
    int64_t one = 1;
    SZrJitBodyView view{words, &one, 73, 1, 9, 0, 12, 6, 1, 4, 4, 0};
    Engine e(options);
    auto compare = [&](int64_t n, int64_t i, int64_t plus, int64_t minus, unsigned fuel) {
        SZrJitExecutionContext ctx{};
        ctx.abi = ZR_JIT_ENTRY_ABI;
        ctx.fuel = fuel;
        ctx.slots[0] = n;
        ctx.slots[1] = i;
        ctx.slots[2] = plus;
        ctx.slots[3] = minus;
        SZrJitExitState out{};
        if (!zr_tiered_dispatch(e.runtime, &view, &ctx, &out))
            return false;
        unsigned pc = 0, executed = 0, written = 0;
        while (executed < fuel && pc != 5) {
            if (pc == 0)
                pc = n <= i ? 5 : 1;
            else if (pc == 1) {
                if ((i > 0 && plus > INT64_MAX - i) || (i < 0 && plus < INT64_MIN - i))
                    break;
                plus += i;
                written |= 4;
                ++pc;
            } else if (pc == 2) {
                if ((i > 0 && minus < INT64_MIN + i) || (i < 0 && minus > INT64_MAX + i))
                    break;
                minus -= i;
                written |= 8;
                ++pc;
            } else if (pc == 3) {
                ++i;
                written |= 2;
                ++pc;
            } else
                pc = 0;
            ++executed;
        }
        assert(out.written == written && out.nulls == 0 && out.resumePc == pc && out.executed == executed);
        assert(ctx.slots[0] == n && ctx.slots[1] == i && ctx.slots[2] == plus && ctx.slots[3] == minus);
        return true;
    };
    assert(!compare(10, 0, 0, 0, 255));
    e.await([](auto s) { return s.published[0] == 1; });
    for (unsigned i = 0; i < options.threshold; ++i)
        assert(compare(20, 0, 4, 5, 255));
    e.await([](auto s) { return s.published[1] == 1; });
    for (unsigned fuel = 1; fuel <= 256; ++fuel) {
        assert(compare(40, 0, 0, 0, fuel));
        assert(compare(100, -5, 35, -47, fuel));
        assert(compare(100, 0, INT64_MAX - 100, 5, fuel));
        assert(compare(100, 0, 5, INT64_MIN + 100, fuel));
        assert(compare(INT64_MAX, INT64_MAX - 3, 0, 0, fuel));
        assert(compare(INT32_MAX, INT32_MAX - 13, -4, 4, fuel));
        assert(compare(1, 2, 0, 0, fuel));
    }
    assert(e.stats().calls[1] == 7 * 256);
}
// Recover before the failing opcode. An earlier store must remain committed
// exactly once, including when a poll splits the store and the divide.
static void checkRegion(SZrJitOptions options) {
    struct Frame {
        int64_t field;
        unsigned stores;
        bool miss;
        std::atomic<int> *gate = nullptr;
    };
    TZrInstruction words[] = {
            word(ZR_INSTRUCTION_ENUM(GET_MEMBER_SLOT), 2, 0, 0),  word(ZR_INSTRUCTION_ENUM(ADD_SIGNED_CONST), 2, 2, 0),
            word(ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT), 2, 0, 1),  word(ZR_INSTRUCTION_ENUM(DIV_SIGNED), 3, 2, 1),
            word(ZR_INSTRUCTION_ENUM(MOD_SIGNED_CONST), 4, 3, 1), word(ZR_INSTRUCTION_ENUM(BITWISE_XOR), 5, 3, 4),
            word(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1, 5, 0)};
    int64_t literals[] = {1, -5};
    SZrJitBodyView body{words, literals, 91, 1, 42, 0, 8, 7, 2, 6, 2, 1};
    Engine e(options);
    auto run = [&](Frame &frame, int64_t divisor, unsigned fuel, unsigned start, unsigned pc) {
        SZrJitExecutionContext ctx{};
        ctx.abi = ZR_JIT_ENTRY_ABI;
        ctx.frame = &frame;
        ctx.field = [](void *f, uint32_t index, int64_t *value) -> uint32_t {
            auto &data = *static_cast<Frame *>(f);
            if (data.gate && !index) {
                data.gate->store(1);
                while (data.gate->load() == 1)
                    std::this_thread::yield();
            }
            if (data.miss)
                return 0;
            if (!index)
                *value = data.field;
            else {
                assert(index == 2);
                data.field = *value;
                ++data.stores;
            }
            return 1;
        };
        ctx.fuel = fuel;
        ctx.startPc = start;
        ctx.entryKind = start ? ZR_JIT_POLL_RESUME : ZR_JIT_METHOD;
        ctx.writable = 0x3e;
        ctx.integers = 6;
        ctx.slots[1] = divisor;
        ctx.slots[2] = frame.field;
        SZrJitExitState exit{};
        if (!zr_tiered_dispatch(e.runtime, &body, &ctx, &exit))
            return false;
        assert(exit.resumePc == pc && exit.executed == pc - start);
        if (pc == 6) {
            auto q = frame.field / divisor;
            assert(ctx.slots[3] == q && ctx.slots[4] == q % -5 && ctx.slots[5] == (q ^ (q % -5)));
        }
        return true;
    };
    Frame frame{-20, 0, false};
    assert(!run(frame, 3, 255, 0, 6));
    e.await([](auto s) { return s.published[0]; });
    for (unsigned tier = 0; tier < 2; ++tier) {
        if (tier)
            e.await([](auto s) { return s.published[1]; });
        frame = {-20, 0, false};
        assert(run(frame, 3, 3, 0, 3) && frame.field == -19 && frame.stores == 1);
        assert(run(frame, 3, 255, 3, 6) && frame.stores == 1);
        assert(run(frame, 0, 255, 0, 3) && frame.field == -18 && frame.stores == 2);
        frame.miss = true;
        assert(run(frame, 2, 255, 0, 0) && frame.stores == 2);
        frame = {INT64_MAX, 0, false};
        assert(run(frame, 3, 255, 0, 1) && frame.stores == 0);
        frame.field = INT64_MIN;
        assert(run(frame, -1, 255, 3, 3) && frame.stores == 0);
    }
    auto s = e.stats();
    assert(s.nativeResumes == 2 && s.fieldMisses == 2 && s.fieldHits == 10 && s.polls == 2);
    // Invalidate with the native caller still inside a helper. The old code
    // must remain mapped until it returns through the actual generated frame.
    std::atomic<int> gate{0};
    frame = {8, 0, false, &gate};
    std::thread active([&] { assert(run(frame, 3, 255, 0, 6)); });
    e.await([&](auto) { return gate.load() == 1; });
    assert(zr_tiered_invalidate(e.runtime, 91, 1));
    assert(e.stats().codeBytes > 0);
    gate.store(2);
    active.join();
    assert(frame.field == 9 && frame.stores == 1);
    e.await([](auto current) { return !current.codeBytes; });
}

// A borrowed VM constant table must be detached on submission. Once the
// worker publishes code, only literals embedded by that version are read.
static void checkLiteralCache(SZrJitOptions options) {
    options.mode = ZR_JIT_QUICK;
    Engine e(options);
    TZrInstruction words[] = {word(ZR_INSTRUCTION_ENUM(ADD_SIGNED_CONST), 1, 0, 1),
                              word(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1, 1, 0)};
    SZrJitBodyView view{words, nullptr, 13, 5, 12, 0, 9, 2, 3, 2, 1, 0};
    struct Table {
        TZrInt64 items[3] = {77, 5, 88};
        TZrUInt64 checked = 0;
        unsigned copies = 0;
    } table;
    SZrJitExecutionContext ctx{};
    ctx.frame = &table;
    ctx.abi = ZR_JIT_ENTRY_ABI;
    ctx.fuel = 255;
    ctx.slots[0] = 7;
    ctx.literals = [](void *opaque, TZrUInt64 mask, const TZrInt64 *expected, TZrInt64 *dest, TZrUInt64 *) -> TZrBool {
        auto &t = *static_cast<Table *>(opaque);
        if (dest)
            ++t.copies;
        else
            t.checked = mask;
        for (unsigned i = 0; i < 3; ++i) {
            if (!(mask & (1u << i)))
                continue;
            if (dest)
                dest[i] = t.items[i];
            else if (expected[i] != t.items[i])
                return ZR_FALSE;
        }
        return ZR_TRUE;
    };
    SZrJitExitState out{};
    assert(!zr_tiered_dispatch(e.runtime, &view, &ctx, &out));
    e.await([](auto s) { return s.published[0] == 1; });
    ++table.items[0];
    assert(zr_tiered_dispatch(e.runtime, &view, &ctx, &out));
    assert(table.checked == 2 && table.copies == 1 && ctx.slots[1] == 12);
    ++table.items[1];
    assert(!zr_tiered_dispatch(e.runtime, &view, &ctx, &out));
    e.await([](auto s) { return s.published[0] == 2; });
    assert(zr_tiered_dispatch(e.runtime, &view, &ctx, &out));
    assert(table.copies == 2 && ctx.slots[1] == 13);
}

int main() {
    auto options = ZrJit_DefaultOptions();
    assert(options.mode == ZR_JIT_OFF && options.threshold == 30 && options.workers == 1);
    options.mode = ZR_JIT_TIERED;
    options.threshold = 4;
    options.workers = 2;
    checkLiteralCache(options);
    checkLoop(options);
    checkRegion(options);
    TZrInstruction body[] = {word(ZR_INSTRUCTION_ENUM(ADD_SIGNED), 2, 0, 1),
                             word(ZR_INSTRUCTION_ENUM(MUL_SIGNED), 2, 2, 1),
                             word(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1, 2, 0)};
    SZrJitBodyView view{body, nullptr, 17, 1, 3, 0, 11, 3, 0, 3, 2, 0};
    {
        Engine e(options);
        // The submitting invocation always interprets. Worker input is detached
        // from this temporary bytecode, even if the original is immediately reused.
        TZrInstruction temp[] = {body[0], body[1], body[2]};
        auto borrowed = view;
        borrowed.words = temp;
        assert(!e.call(borrowed, 4, 2, 12, 2));
        temp[0] = word(ZR_INSTRUCTION_ENUM(SUB_SIGNED), 2, 0, 1);
        e.await([](auto s) { return s.published[0] == 1; });
        assert(e.call(view, 4, 2, 12, 2));
        assert(e.call(view, INT64_MAX, 1, 0, 0)); // checked add exits before commit
        assert(e.call(view, INT64_MAX - 3, 2, INT64_MAX - 1, 1)); // recover committed local
        assert(e.call(view, 4, 2, 6, 1, 1)); // poll after exactly one opcode
        e.await([](auto s) { return s.published[1] == 1; });
        assert(e.call(view, 4, 2, 12, 2));
        assert(e.call(view, INT64_MAX - 3, 2, INT64_MAX - 1, 1));
        auto s = e.stats();
        assert(s.calls[0] == 4 && s.calls[1] == 2 && s.guardExits == 3 && s.polls == 1);
        assert(s.nativeInstructions == 7 && s.codeBytes > 0);
        assert(zr_tiered_invalidate(e.runtime, 17, 1));
        assert(!e.call(view, 4, 2, 12, 2));
        e.await([](auto stats) { return stats.codeBytes == 0; });
        for (unsigned g = 2; g <= 6; ++g) {
            auto changed = view;
            changed.generation = g;
            assert(!e.call(changed, 4, 2, 12, 2));
            e.await([&](auto stats) { return stats.published[0] == g; });
            assert(e.call(changed, 4, 2, 12, 2));
            assert(zr_tiered_invalidate(e.runtime, 17, g));
        }
    }
    {
        Engine e(options);
        std::atomic<bool> go{false};
        std::vector<std::thread> callers;
        for (int i = 0; i < 8; ++i)
            callers.emplace_back([&] {
                while (!go.load())
                    std::this_thread::yield();
                for (int j = 0; j < 128; ++j)
                    e.call(view, 4, 2, 12, 2);
            });
        go.store(true);
        for (auto &t: callers)
            t.join();
        e.await([](auto s) { return s.published[0] == 1; });
        assert(e.stats().submitted[0] == 1);
        auto changed = view;
        changed.generation = 2;
        assert(!e.call(changed, 4, 2, 12, 2));
        assert(zr_tiered_invalidate(e.runtime, 17, 2));
        assert(!e.call(changed, 4, 2, 12, 2));
        assert(e.call(view, 4, 2, 12, 2));
    }
    {
        Engine e(options);
        auto invalid = view;
        invalid.parameters = 1;
        assert(!e.call(invalid, 4, 2, 12, 2)); // uninitialized read
        e.await([](auto s) { return s.failures == 1; });
        assert(!e.call(invalid, 4, 2, 12, 2));
        assert(e.stats().submitted[0] == 1 && !e.stats().codeBytes);
    }
    uint64_t quickBytes;
    {
        options.mode = ZR_JIT_QUICK;
        Engine e(options);
        assert(!e.call(view, 4, 2, 12, 2));
        e.await([](auto s) { return s.published[0] == 1; });
        for (int i = 0; i < 50; ++i)
            assert(e.call(view, 4, 2, 12, 2));
        assert(!e.stats().submitted[1]);
        quickBytes = e.stats().codeBytes;
        for (unsigned round = 0; round < 20; ++round) {
            zr_tiered_flush(e.runtime);
            assert(!e.call(view, 4, 2, 12, 2));
            e.await([&](auto s) { return s.published[0] == 2 + round; });
            assert(e.call(view, 4, 2, 12, 2));
        }
    }
    {
        // Leave room only for Tier 0. Rejecting the optimized version must
        // preserve the published entry and suppress repeated compilation.
        options.mode = ZR_JIT_TIERED;
        options.codeBudget = quickBytes;
        Engine e(options);
        assert(!e.call(view, 4, 2, 12, 2));
        e.await([](auto s) { return s.published[0] == 1; });
        for (int i = 0; i < 8; ++i)
            assert(e.call(view, 4, 2, 12, 2));
        e.await([](auto s) { return s.failures == 1; });
        assert(e.call(view, 4, 2, 12, 2));
        assert(e.stats().submitted[1] == 1 && e.stats().calls[0] == 9 && !e.stats().calls[1]);
    }
    {
        options.mode = ZR_JIT_QUICK;
        options.codeBudget = quickBytes;
        Engine e(options);
        assert(!e.call(view, 4, 2, 12, 2));
        e.await([](auto s) { return s.published[0] == 1; });
        auto other = view;
        ++other.symbol;
        assert(!e.call(other, 4, 2, 12, 2));
        e.await([](auto s) { return s.published[0] == 2; });
        assert(e.stats().cacheEvictions == 1 && e.stats().codeBytes <= options.codeBudget);
        assert(e.call(other, 4, 2, 12, 2));
    }
    {
        options.codeBudget = 1;
        Engine e(options);
        assert(!e.call(view, 4, 2, 12, 2));
        e.await([](auto s) { return s.failures == 1; });
        assert(!e.stats().published[0] && !e.stats().codeBytes);
    }
    for (int i = 0; i < 8; ++i) {
        Engine e(options);
        assert(!e.call(view, 4, 2, 12, 2)); // shutdown with work pending
    }
    std::puts("tiered JIT lifecycle and native recovery passed");
}
