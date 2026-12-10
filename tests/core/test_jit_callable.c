#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdint.h>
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
    /* Changing the second register to arg0 must change the generated result. */
    for (unsigned variant = 0; variant < 2; ++variant) {
        f->instructionsList[0] = op(ZR_INSTRUCTION_ENUM(ADD_SIGNED), 2, 0, variant ? 0 : 1);
        ++request.publication.codeIdentity;
        assert(ZrJit_Host_CompileInt64(&request, f, &prepared, &diag) == ZR_JIT_HOST_STATUS_OK);
        assert(ZrJit_Host_Publish(&prepared, &diag) == ZR_JIT_HOST_STATUS_OK);
        assert(ZrJit_Host_Acquire(&active, &diag) == ZR_JIT_HOST_STATUS_OK);
        assert(ZrJit_Host_LookupEntry(&active, &address, &diag) == ZR_JIT_HOST_STATUS_OK && address);
        FZrJitInt64Entry native = (FZrJitInt64Entry)address;
        const TZrInt64 pairs[][2] = {{17,25},{-13,6},{0,0},{INT64_MAX,1},{INT64_MIN,-1}};
        for (unsigned i=0; i<sizeof(pairs)/sizeof(*pairs); ++i) {
            TZrInt64 actual=77, expected=77;
            int ok = interpret(s, &callable, pairs[i][0], pairs[i][1], &expected);
            assert(ok == (i < 3));
            assert(native(pairs[i][0], pairs[i][1], &actual) == ok && actual == expected);
            if (i==0) assert(ok && actual == (variant ? 34 : 42));
        }
        printf("requested=host_jit actual=host_jit entry=nonzero invoked=true fallback=false operands=0,%u\n",variant?0:1);
        assert(ZrJit_Host_Evict(active.codeIdentity, &diag) == ZR_JIT_HOST_STATUS_OK);
        assert(ZrJit_Host_LookupEntry(&active, &address, &diag) == ZR_JIT_HOST_STATUS_STALE_HANDLE && !address);
        assert(ZrJit_Host_Collect(&collected, &diag) == ZR_JIT_HOST_STATUS_OK && collected == 0);
        assert(ZrJit_Host_Release(&active, &diag) == ZR_JIT_HOST_STATUS_OK);
        assert(ZrJit_Host_Collect(&collected, &diag) == ZR_JIT_HOST_STATUS_OK && collected == 1);
    }
    puts("retired_lookup=rejected entry=zero collected_after_release=true");
    f->instructionsList[0] = op(ZR_INSTRUCTION_ENUM(SUB_SIGNED), 2, 0, 1);
    assert(ZrJit_Host_CompileInt64(&request, f, &prepared, &diag) == ZR_JIT_HOST_STATUS_OPERATION_UNSUPPORTED);
    request.flags = ZR_JIT_HOST_OPTION_ALLOW_FALLBACK;
    assert(ZrJit_Host_CompileInt64(&request, f, &prepared, &diag) == ZR_JIT_HOST_STATUS_FALLBACK_EXECBC && !prepared.record);
    TZrInt64 fallback=0;
    assert(interpret(s,&callable,17,25,&fallback) && fallback == -8);
    puts("requested=host_jit actual=execbc entry=none fallback=true result=-8");
    ZrCore_Gc_RootLeaseRelease(s->global,&closureRoot); ZrCore_Gc_RootLeaseRelease(s->global,&root);
    ZrTests_Runtime_State_Destroy(s);
    assert(ZrJit_Host_TryShutdown(&diag) == ZR_JIT_HOST_STATUS_OK);
    return 0;
}
