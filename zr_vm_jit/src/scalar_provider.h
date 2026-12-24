#ifndef ZR_JIT_SCALAR_PROVIDER_H
#define ZR_JIT_SCALAR_PROVIDER_H
#include "zr_vm_jit/backend.h"

/* A decoded two-argument signed-i64 leaf. Slot indices are validated by the decoder. */
typedef enum ZrJitBinaryOp { ZR_JIT_ADD_I64, ZR_JIT_SUB_I64, ZR_JIT_MUL_I64 } ZrJitBinaryOp;
typedef struct ZrJitBinaryBody { ZrJitBinaryOp op; unsigned lhs, rhs; } ZrJitBinaryBody;
#ifdef __cplusplus
extern "C" {
#endif
TZrBool zr_jit_decode_binary(const struct SZrFunction *function, ZrJitBinaryBody *body);
#ifdef __cplusplus
}
#include <memory>
struct ZrJitScalarCode {
    void *engine = nullptr; /* ORC LLJIT or in-tree executable image */
    TZrNativePtr entry{};
    ~ZrJitScalarCode();
};
bool zr_jit_scalar_available(EZrHostJitArchitecture arch);
std::shared_ptr<ZrJitScalarCode> zr_jit_compile_binary(const ZrJitBinaryBody &body);
#endif
#endif
