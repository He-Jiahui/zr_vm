#include "scalar_provider.h"
#if ZR_VM_JIT_HAS_ORC
#include <llvm-c/Analysis.h>
#include <llvm-c/Core.h>
#include <llvm-c/LLJIT.h>
#include <llvm-c/Target.h>

static bool succeeded(LLVMErrorRef error) {
    if (!error) return true;
    LLVMConsumeError(error);
    return false;
}

ZrJitScalarCode::~ZrJitScalarCode() {
    if (engine) succeeded(LLVMOrcDisposeLLJIT(static_cast<LLVMOrcLLJITRef>(engine)));
}

bool zr_jit_scalar_available(EZrHostJitArchitecture arch) {
#if defined(__x86_64__) || defined(_M_X64)
    if (arch != ZR_HOST_JIT_ARCH_X86_64) return false;
#elif defined(__aarch64__) || defined(_M_ARM64)
    if (arch != ZR_HOST_JIT_ARCH_AARCH64) return false;
#else
    return false;
#endif
    return LLVMInitializeNativeTarget() == 0 && LLVMInitializeNativeAsmPrinter() == 0;
}

std::shared_ptr<ZrJitScalarCode> zr_jit_compile_binary(const ZrJitBinaryBody &body) {
    LLVMOpcode opcode;
    switch (body.op) {
        case ZR_JIT_ADD_I64: opcode = LLVMAdd; break;
        case ZR_JIT_SUB_I64: opcode = LLVMSub; break;
        case ZR_JIT_MUL_I64: opcode = LLVMMul; break;
        default: return {};
    }
    auto code = std::make_shared<ZrJitScalarCode>();
    LLVMOrcLLJITRef jit = nullptr;
    if (!succeeded(LLVMOrcCreateLLJIT(&jit, nullptr))) return {};
    code->engine = jit;
    auto owner = LLVMOrcCreateNewThreadSafeContext();
    auto ctx = LLVMOrcThreadSafeContextGetContext(owner);
    auto module = LLVMModuleCreateWithNameInContext("zr.scalar", ctx);
    LLVMSetTarget(module, LLVMOrcLLJITGetTripleString(jit));
    LLVMSetDataLayout(module, LLVMOrcLLJITGetDataLayoutStr(jit));
    auto i64 = LLVMInt64TypeInContext(ctx);
    /* Compare the exact result with its sign-extended i64 truncation before storing. */
    auto wide = LLVMIntTypeInContext(ctx, opcode == LLVMMul ? 128 : 65);
    auto i32 = LLVMInt32TypeInContext(ctx);
    LLVMTypeRef params[] = {i64, i64, LLVMPointerType(i64, 0)};
    auto fn = LLVMAddFunction(module, "zr_scalar", LLVMFunctionType(i32, params, 3, 0));
    auto block = LLVMAppendBasicBlockInContext(ctx, fn, "entry");
    auto ok = LLVMAppendBasicBlockInContext(ctx, fn, "ok");
    auto overflow = LLVMAppendBasicBlockInContext(ctx, fn, "overflow");
    auto b = LLVMCreateBuilderInContext(ctx);
    LLVMPositionBuilderAtEnd(b, block);
    auto a = LLVMBuildSExt(b, LLVMGetParam(fn, body.lhs), wide, "lhs");
    auto c = LLVMBuildSExt(b, LLVMGetParam(fn, body.rhs), wide, "rhs");
    auto result = LLVMBuildBinOp(b, opcode, a, c, "result");
    auto value = LLVMBuildTrunc(b, result, i64, "value");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, result, LLVMBuildSExt(b, value, wide, "check"), "fits"), ok, overflow);
    LLVMPositionBuilderAtEnd(b, ok);
    LLVMBuildStore(b, value, LLVMGetParam(fn, 2));
    LLVMBuildRet(b, LLVMConstInt(i32, 1, 0));
    LLVMPositionBuilderAtEnd(b, overflow);
    LLVMBuildRet(b, LLVMConstNull(i32));
    LLVMDisposeBuilder(b);
    char *message = nullptr;
    bool invalid = LLVMVerifyModule(module, LLVMReturnStatusAction, &message) != 0;
    LLVMDisposeMessage(message);
    if (invalid) { LLVMDisposeModule(module); LLVMOrcDisposeThreadSafeContext(owner); return {}; }
    auto tsm = LLVMOrcCreateNewThreadSafeModule(module, owner);
    LLVMOrcDisposeThreadSafeContext(owner);
    if (!succeeded(LLVMOrcLLJITAddLLVMIRModule(jit, LLVMOrcLLJITGetMainJITDylib(jit), tsm))) return {};
    LLVMOrcExecutorAddress address = 0;
    if (!succeeded(LLVMOrcLLJITLookup(jit, &address, "zr_scalar")) || !address) return {};
    code->entry = static_cast<TZrNativePtr>(address);
    return code;
}
#else
ZrJitScalarCode::~ZrJitScalarCode() = default;
bool zr_jit_scalar_available(EZrHostJitArchitecture) { return false; }
std::shared_ptr<ZrJitScalarCode> zr_jit_compile_binary(const ZrJitBinaryBody &) { return {}; }
#endif
