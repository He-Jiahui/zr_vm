#include "scalar_provider.h"
#include "zr_vm_core/machine_code.h"

/* Both providers compile the same platform IR as the AOT object writer: the
 * in-tree encoders turn it into code directly, and ORC receives it as LLVM text. */
#if ZR_VM_JIT_HAS_ORC || ZR_VM_JIT_HAS_NATIVE
namespace {

constexpr const char *ENTRY_NAME = "zr_scalar";

struct Module {
    SZrMirModule ir{};
    ~Module() { ZrCore_MachineIr_Free(&ir); }
};

/* i32 zr_scalar(i64, i64, i64 *out): zero on signed overflow, which leaves *out alone. */
bool build_binary(const ZrJitBinaryBody &body, SZrMirModule &ir) {
    EZrMirOpcode opcode;
    switch (body.op) {
        case ZR_JIT_ADD_I64: opcode = ZR_MIR_OP_SADD_OVERFLOW; break;
        case ZR_JIT_SUB_I64: opcode = ZR_MIR_OP_SSUB_OVERFLOW; break;
        case ZR_JIT_MUL_I64: opcode = ZR_MIR_OP_SMUL_OVERFLOW; break;
        default: return false;
    }
    if (body.lhs > 1u || body.rhs > 1u) return false;
    const EZrMirType parameters[] = {ZR_MIR_TYPE_I64, ZR_MIR_TYPE_I64, ZR_MIR_TYPE_PTR};
    SZrMirFunction *fn = ZrCore_MachineIr_AddFunction(&ir, ENTRY_NAME, ZR_TRUE, ZR_MIR_TYPE_I32, parameters, 3u);
    if (!fn) return false;
    const TZrUInt32 value = ZrCore_MachineIr_NewReg(fn, ZR_MIR_TYPE_I64);
    const TZrUInt32 failed = ZrCore_MachineIr_NewReg(fn, ZR_MIR_TYPE_I1);
    const TZrUInt32 entry = ZrCore_MachineIr_NewBlock(fn);
    const TZrUInt32 ok = ZrCore_MachineIr_NewBlock(fn);
    const TZrUInt32 overflow = ZrCore_MachineIr_NewBlock(fn);

    ZrCore_MachineIr_BeginBlock(fn, entry);
    SZrMirInstruction *in = ZrCore_MachineIr_Append(fn, opcode, ZR_MIR_TYPE_I64);
    in->dst = value;
    in->dst2 = failed;
    in->a = ZrCore_MachineIr_Reg(body.lhs);
    in->b = ZrCore_MachineIr_Reg(body.rhs);
    in = ZrCore_MachineIr_Append(fn, ZR_MIR_OP_CONDBR, ZR_MIR_TYPE_VOID);
    in->a = ZrCore_MachineIr_Reg(failed);
    in->target0 = overflow;
    in->target1 = ok;

    ZrCore_MachineIr_BeginBlock(fn, ok);
    in = ZrCore_MachineIr_Append(fn, ZR_MIR_OP_STORE, ZR_MIR_TYPE_I64);
    in->a = ZrCore_MachineIr_Reg(value);
    in->b = ZrCore_MachineIr_Reg(2u);
    in = ZrCore_MachineIr_Append(fn, ZR_MIR_OP_RET, ZR_MIR_TYPE_I32);
    in->a = ZrCore_MachineIr_Imm(1);

    ZrCore_MachineIr_BeginBlock(fn, overflow);
    in = ZrCore_MachineIr_Append(fn, ZR_MIR_OP_RET, ZR_MIR_TYPE_I32);
    in->a = ZrCore_MachineIr_Imm(0);
    return true;
}

} // namespace
#endif

#if ZR_VM_JIT_HAS_ORC
#include <cstdlib>
#include <llvm-c/Analysis.h>
#include <llvm-c/Core.h>
#include <llvm-c/IRReader.h>
#include <llvm-c/LLJIT.h>
#include <llvm-c/Support.h>
#include <llvm-c/Target.h>
#include <llvm/Config/llvm-config.h>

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
#if LLVM_VERSION_MAJOR < 15
    /* The IR text uses opaque pointers, which LLVM 14 only reads behind this option. */
    static const bool opaquePointers = [] {
        const char *const arguments[] = {"zr_vm_jit", "-opaque-pointers"};
        LLVMParseCommandLineOptions(2, arguments, nullptr);
        return true;
    }();
    (void)opaquePointers;
#endif
    return LLVMInitializeNativeTarget() == 0 && LLVMInitializeNativeAsmPrinter() == 0;
}

std::shared_ptr<ZrJitScalarCode> zr_jit_compile_binary(const ZrJitBinaryBody &body) {
    Module source;
    TZrChar *text = nullptr;
    TZrSize length = 0;
    auto code = std::make_shared<ZrJitScalarCode>();
    if (!build_binary(body, source.ir) ||
        ZrCore_MachineIr_WriteLlvm(&source.ir, nullptr, &text, &length, nullptr) != ZR_MACHINE_OK) return {};
    auto buffer = LLVMCreateMemoryBufferWithMemoryRangeCopy(text, length, "zr.scalar");
    std::free(text);

    LLVMOrcLLJITRef jit = nullptr;
    if (!succeeded(LLVMOrcCreateLLJIT(&jit, nullptr))) {
        LLVMDisposeMemoryBuffer(buffer);
        return {};
    }
    code->engine = jit;
    auto owner = LLVMOrcCreateNewThreadSafeContext();
    auto ctx = LLVMOrcThreadSafeContextGetContext(owner);
    LLVMModuleRef module = nullptr;
    char *message = nullptr;
    /* Parsing consumes the buffer whether or not it succeeds. */
    bool invalid = LLVMParseIRInContext(ctx, buffer, &module, &message) != 0;
    LLVMDisposeMessage(message);
    message = nullptr;
    if (!invalid) {
        LLVMSetTarget(module, LLVMOrcLLJITGetTripleString(jit));
        LLVMSetDataLayout(module, LLVMOrcLLJITGetDataLayoutStr(jit));
        invalid = LLVMVerifyModule(module, LLVMReturnStatusAction, &message) != 0;
        LLVMDisposeMessage(message);
        if (invalid) LLVMDisposeModule(module);
    }
    if (invalid) { LLVMOrcDisposeThreadSafeContext(owner); return {}; }
    auto tsm = LLVMOrcCreateNewThreadSafeModule(module, owner);
    LLVMOrcDisposeThreadSafeContext(owner);
    if (!succeeded(LLVMOrcLLJITAddLLVMIRModule(jit, LLVMOrcLLJITGetMainJITDylib(jit), tsm))) return {};
    LLVMOrcExecutorAddress address = 0;
    if (!succeeded(LLVMOrcLLJITLookup(jit, &address, ENTRY_NAME)) || !address) return {};
    code->entry = static_cast<TZrNativePtr>(address);
    return code;
}
#elif ZR_VM_JIT_HAS_NATIVE
ZrJitScalarCode::~ZrJitScalarCode() {
    ZrCore_MachineExecutable_Free(static_cast<SZrMachineExecutable *>(engine));
}

bool zr_jit_scalar_available(EZrHostJitArchitecture arch) {
    SZrMachineTarget host{};
    if (!ZrCore_MachineTarget_Host(&host)) return false;
    return arch == (host.arch == ZR_MACHINE_ARCH_X86_64 ? ZR_HOST_JIT_ARCH_X86_64 : ZR_HOST_JIT_ARCH_AARCH64);
}

std::shared_ptr<ZrJitScalarCode> zr_jit_compile_binary(const ZrJitBinaryBody &body) {
    Module source;
    SZrMachineTarget host{};
    SZrMachineObject object{};
    SZrMachineExecutable *image = nullptr;
    auto code = std::make_shared<ZrJitScalarCode>();
    if (!build_binary(body, source.ir) || !ZrCore_MachineTarget_Host(&host) ||
        ZrCore_MachineCode_Compile(&source.ir, &host, &object, nullptr) != ZR_MACHINE_OK) return {};
    const EZrMachineStatus status = ZrCore_MachineExecutable_Load(&object, nullptr, nullptr, &image, nullptr);
    ZrCore_MachineObject_Free(&object);
    if (status != ZR_MACHINE_OK) return {};
    code->engine = image;
    code->entry = reinterpret_cast<TZrNativePtr>(ZrCore_MachineExecutable_Find(image, ENTRY_NAME));
    if (!code->entry) return {};
    return code;
}
#else
ZrJitScalarCode::~ZrJitScalarCode() = default;
bool zr_jit_scalar_available(EZrHostJitArchitecture) { return false; }
std::shared_ptr<ZrJitScalarCode> zr_jit_compile_binary(const ZrJitBinaryBody &) { return {}; }
#endif
