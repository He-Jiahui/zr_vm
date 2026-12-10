#ifndef ZR_JIT_SCALAR_PROVIDER_H
#define ZR_JIT_SCALAR_PROVIDER_H
#include "zr_vm_jit/backend.h"

/* A decoded two-argument signed-i64 leaf. Slot indices are validated by the decoder. */
typedef struct ZrJitAddBody { unsigned lhs, rhs; } ZrJitAddBody;
#ifdef __cplusplus
extern "C" {
#endif
TZrBool zr_jit_decode_add(const struct SZrFunction *function, ZrJitAddBody *body);
#ifdef __cplusplus
}
#include <memory>
struct ZrJitScalarCode {
    void *engine;
    TZrNativePtr entry;
    ~ZrJitScalarCode();
};
bool zr_jit_scalar_available(EZrHostJitArchitecture arch);
std::shared_ptr<ZrJitScalarCode> zr_jit_compile_add(const ZrJitAddBody &body);
#endif
#endif
