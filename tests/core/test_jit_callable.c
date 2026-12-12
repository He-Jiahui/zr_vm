#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "tests/harness/runtime_support.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/exception.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_library/native_binding.h"
#include "zr_vm_jit/backend.h"
#include "host_jit_fixture.h"

static TZrInstruction op(EZrInstructionCode opcode, unsigned dest, unsigned a, unsigned b) {
    TZrInstruction word = {0};
    word.instruction.operationCode = opcode;
    word.instruction.operandExtra = dest;
    word.instruction.operand.operand1[0] = a;
    word.instruction.operand.operand1[1] = b;
    return word;
}

struct Invocation {
    const SZrTypeValue *callable;
    SZrTypeValue args[2], result;
    TZrBool completed;
};

static void call_interpreter(SZrState *s, TZrPtr user) {
    struct Invocation *call = user;
    call->completed = ZrLib_CallValue(s, call->callable, NULL, call->args, 2, &call->result);
}

static int interpret(SZrState *s, const SZrTypeValue *callable, TZrInt64 a, TZrInt64 b, TZrInt64 *out) {
    struct Invocation call = {0};
    call.callable = callable;
    ZrCore_Value_InitAsInt(s, &call.args[0], a);
    ZrCore_Value_InitAsInt(s, &call.args[1], b);
    if (ZrCore_Exception_TryRun(s, call_interpreter, &call) != ZR_THREAD_STATUS_FINE || !call.completed) {
        ZrCore_State_ResetThread(s, ZR_THREAD_STATUS_FINE);
        return 0;
    }
    assert(ZR_VALUE_IS_TYPE_SIGNED_INT(call.result.type));
    *out = call.result.value.nativeObject.nativeInt64;
    return 1;
}

static TZrInt64 compare_pair(SZrState *s, const SZrTypeValue *callable, FZrJitInt64Entry entry,
                             TZrInt64 a, TZrInt64 b, int expectSuccess) {
    TZrInt64 actual = 77, expected = 77;
    assert(interpret(s, callable, a, b, &expected) == expectSuccess);
    assert(entry(a, b, &actual) == expectSuccess);
    assert(actual == expected);
    if (!expectSuccess) assert(actual == 77);
    return actual;
}

static void check_products(SZrState *s, const SZrTypeValue *callable, FZrJitInt64Entry native) {
    assert(compare_pair(s, callable, native, -13, 6, 1) == -78);
    assert(compare_pair(s, callable, native, INT64_MIN, 0, 1) == 0);
    assert(compare_pair(s, callable, native, INT64_MIN, 1, 1) == INT64_MIN);
    assert(compare_pair(s, callable, native, INT64_MAX, 1, 1) == INT64_MAX);
    compare_pair(s, callable, native, INT64_MIN, -1, 0);
    compare_pair(s, callable, native, INT64_MAX, -2, 0);
    /* A 65-bit temporary would wrap this 2^126 product to a plausible zero. */
    compare_pair(s, callable, native, INT64_MIN, INT64_MIN, 0);
}

static void check_add_sub_limits(SZrState *s, const SZrTypeValue *callable, FZrJitInt64Entry native,
                                 unsigned lhs, int subtract) {
    /* Place the extremes in the actual left operand for both subtraction orders. */
    TZrInt64 args[2];
    args[1 - lhs] = subtract ? -1 : 1; args[lhs] = INT64_MAX;
    compare_pair(s, callable, native, args[0], args[1], 0);
    args[1 - lhs] = subtract ? 1 : -1; args[lhs] = INT64_MIN;
    compare_pair(s, callable, native, args[0], args[1], 0);
    if (subtract) {
        args[1 - lhs] = 0;
        assert(compare_pair(s, callable, native, args[0], args[1], 1) == INT64_MIN);
        args[lhs] = INT64_MAX;
        assert(compare_pair(s, callable, native, args[0], args[1], 1) == INT64_MAX);
    }
}

static void check_rejected_shapes(const SZrJitHostCompileRequest *request, const SZrFunction *valid) {
    /* Vary one property at a time on a borrowed copy; never execute malformed bytecode. */
    for (unsigned i = 0; i < 5; ++i) {
        SZrFunction shape = *valid;
        SZrHostJitCodeHandle handle = {0};
        SZrJitHostDiagnostic diag;
        switch (i) {
            case 0: shape.hasVariableArguments = ZR_TRUE; break;
            case 1: shape.closureValueLength = 1; break;
            case 2: shape.exceptionHandlerCount = 1; break;
            case 3: shape.catchClauseCount = 1; break;
            case 4: shape.instructionsLength = 1; break;
        }
        assert(ZrJit_Host_CompileInt64(request, &shape, &handle, &diag) == ZR_JIT_HOST_STATUS_OPERATION_UNSUPPORTED);
        assert(!handle.record);
    }
}

int main(void) {
    SZrHostJitOptions options = {0};
    SZrExecIrDiagnostic ed;
    SZrJitHostDiagnostic diag;
    SZrJitHostCompileRequest request = {0};
    SZrHostJitCodeHandle prepared = {0}, active = {0};
    TZrNativePtr address = 0;
    TZrUInt32 collected = 0;
    options.schemaVersion = ZR_HOST_JIT_CONTRACT_SCHEMA_VERSION;
    options.flags = ZR_HOST_JIT_OPTION_FLAG_ENABLE | ZR_HOST_JIT_OPTION_FLAG_ALLOW_FALLBACK;
    options.target = test_target(ZR_HOST_JIT_PLATFORM_HOST);
    options.codeCacheBytes = 65536; options.maxImports = 8;
    assert(ZrJit_Host_Register(&options, &ed));
    request.magic = ZR_JIT_HOST_MAGIC;
    request.schemaVersion = ZR_JIT_HOST_SCHEMA_VERSION;
    request.flags = ZR_JIT_HOST_OPTION_REQUIRE_MACHINE_CODE;
    request.operationMask = ZR_HOST_JIT_OPERATION_TYPED_SCALAR;
    request.publication = test_publication();
    request.publication.operationMask = request.operationMask;
    request.stateMaps = test_maps();

    SZrState *s = ZrTests_Runtime_State_Create(NULL);
    assert(s);
    SZrFunction *f = ZrCore_Function_New(s);
    assert(f);
    SZrGcRootLease root = {0};
    assert(ZrCore_Gc_RootLeaseAcquire(s, ZR_CAST_RAW_OBJECT_AS_SUPER(f), &root));
    f->parameterCount = 2; f->stackSize = 3; f->instructionsLength = 2;
    f->instructionsList = ZrCore_Memory_RawMallocWithType(s->global, 2*sizeof(TZrInstruction), ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    assert(f->instructionsList);
    f->instructionsList[1] = op(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1, 2, 0);
    SZrClosure *cl = ZrCore_Closure_New(s, 0);
    SZrGcRootLease closureRoot = {0};
    assert(cl && ZrCore_Gc_RootLeaseAcquire(s, ZR_CAST_RAW_OBJECT_AS_SUPER(cl), &closureRoot));
    cl->function = f;
    SZrTypeValue callable;
    ZrCore_Value_InitAsRawObject(s, &callable, ZR_CAST_RAW_OBJECT_AS_SUPER(cl));
    callable.type = ZR_VALUE_TYPE_CLOSURE; callable.isGarbageCollectable = ZR_TRUE; callable.isNative = ZR_FALSE;
    const struct {
        EZrInstructionCode opcode;
        unsigned lhs, rhs;
        TZrInt64 at17and25;
    } leaves[] = {
        {ZR_INSTRUCTION_ENUM(ADD_SIGNED), 0, 1, 42}, {ZR_INSTRUCTION_ENUM(ADD_SIGNED), 0, 0, 34},
        {ZR_INSTRUCTION_ENUM(SUB_SIGNED), 0, 1, -8}, {ZR_INSTRUCTION_ENUM(SUB_SIGNED), 1, 0, 8},
        {ZR_INSTRUCTION_ENUM(MUL_SIGNED), 0, 1, 425}, {ZR_INSTRUCTION_ENUM(MUL_SIGNED), 1, 0, 425}
    };
    for (unsigned i = 0; i < sizeof(leaves)/sizeof(*leaves); ++i) {
        unsigned lhs = leaves[i].lhs, rhs = leaves[i].rhs;
        int subtract = leaves[i].opcode == ZR_INSTRUCTION_ENUM(SUB_SIGNED);
        int multiply = leaves[i].opcode == ZR_INSTRUCTION_ENUM(MUL_SIGNED);
        f->instructionsList[0] = op(leaves[i].opcode, 2, lhs, rhs);
        ++request.publication.codeIdentity;
        check_rejected_shapes(&request, f);
        assert(ZrJit_Host_CompileInt64(&request, f, &prepared, &diag) == ZR_JIT_HOST_STATUS_OK);
        assert(ZrJit_Host_Publish(&prepared, &diag) == ZR_JIT_HOST_STATUS_OK);
        assert(ZrJit_Host_Acquire(&active, &diag) == ZR_JIT_HOST_STATUS_OK);
        assert(ZrJit_Host_LookupEntry(&active, &address, &diag) == ZR_JIT_HOST_STATUS_OK && address);
        FZrJitInt64Entry native = (FZrJitInt64Entry)address;
        TZrInt64 sample = compare_pair(s, &callable, native, 17, 25, 1);
        assert(sample == leaves[i].at17and25);
        compare_pair(s, &callable, native, -13, 6, 1);
        compare_pair(s, &callable, native, 0, 0, 1);
        if (multiply) {
            check_products(s, &callable, native);
        } else {
            check_add_sub_limits(s, &callable, native, lhs, subtract);
        }
        printf("requested=host_jit actual=host_jit entry=nonzero invoked=true fallback=false "
               "op=%s operands=%u,%u inputs=17,25 result=%" PRId64 " overflow=checked_both\n",
               multiply ? "mul" : subtract ? "sub" : "add", lhs, rhs, (int64_t)sample);
        assert(ZrJit_Host_Evict(active.codeIdentity, &diag) == ZR_JIT_HOST_STATUS_OK);
        assert(ZrJit_Host_LookupEntry(&active, &address, &diag) == ZR_JIT_HOST_STATUS_STALE_HANDLE && !address);
        assert(ZrJit_Host_Collect(&collected, &diag) == ZR_JIT_HOST_STATUS_OK && collected == 0);
        assert(ZrJit_Host_Release(&active, &diag) == ZR_JIT_HOST_STATUS_OK);
        assert(ZrJit_Host_Collect(&collected, &diag) == ZR_JIT_HOST_STATUS_OK && collected == 1);
    }

    puts("retired_lookup=rejected entry=zero collected_after_release=true");
    f->instructionsList[0] = op(ZR_INSTRUCTION_ENUM(DIV_SIGNED), 2, 0, 1);
    assert(ZrJit_Host_CompileInt64(&request, f, &prepared, &diag) == ZR_JIT_HOST_STATUS_OPERATION_UNSUPPORTED);
    request.flags = ZR_JIT_HOST_OPTION_ALLOW_FALLBACK;
    assert(ZrJit_Host_CompileInt64(&request, f, &prepared, &diag) == ZR_JIT_HOST_STATUS_FALLBACK_EXECBC && !prepared.record);
    TZrInt64 fallback=0;
    assert(interpret(s, &callable, 425, 25, &fallback) && fallback == 17);
    puts("requested=host_jit actual=execbc entry=none fallback=true op=div inputs=425,25 result=17");
    ZrCore_Gc_RootLeaseRelease(s->global,&closureRoot); ZrCore_Gc_RootLeaseRelease(s->global,&root);
    ZrTests_Runtime_State_Destroy(s);
    assert(ZrJit_Host_TryShutdown(&diag) == ZR_JIT_HOST_STATUS_OK);
    return 0;
}
