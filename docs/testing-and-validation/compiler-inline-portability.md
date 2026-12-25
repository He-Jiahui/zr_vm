---
related_code:
  - zr_vm_common/include/zr_vm_common/zr_common_conf.h
  - zr_vm_core/include/zr_vm_core/profile.h
  - zr_vm_lib_testing/src/zr_vm_lib_testing/runtime/assertions.c
  - tests/harness/unity_crash_guard.c
  - tests/harness/runtime_support.c
  - zr_vm_library/src/zr_vm_library/native_binding/native_binding_dispatch.c
  - zr_vm_core/include/zr_vm_core/array.h
  - zr_vm_core/include/zr_vm_core/string.h
  - zr_vm_core/src/zr_vm_core/execution/execution_dispatch.c
implementation_files:
  - zr_vm_common/include/zr_vm_common/zr_common_conf.h
  - zr_vm_core/CMakeLists.txt
  - zr_vm_core/src/zr_vm_core/execution/execution_dispatch.c
  - zr_vm_core/include/zr_vm_core/profile.h
  - zr_vm_lib_testing/src/zr_vm_lib_testing/runtime/assertions.c
  - tests/harness/unity_crash_guard.c
  - tests/harness/runtime_support.c
  - zr_vm_library/src/zr_vm_library/native_binding/native_binding_dispatch.c
plan_sources:
  - user: 2026-08-25 complete ownership/object-member acceptance on GCC, Clang, and MSVC
  - docs/superpowers/specs/2026-08-10-ownership-object-member-separation-design.md
  - docs/plans/lsp/optimize/2026-08-24-plan03-task02-visible-symbols.md
  - docs/plans/ssa/00-measurement-contracts/02-contract-freeze.md
tests:
  - tests/core/test_interpreter_dispatch_cost.c
  - tests/parser/test_ownership_intrinsic_member_separation.c
  - tests/parser/test_ssa_contract_freeze.c
  - tests/acceptance/2026-08-25-clang-force-inline-portability.md
doc_type: module-detail
---

# Compiler Inline Portability

## Purpose

`zr_vm` defines small public-header helpers through `ZR_FORCE_INLINE`. Those
helpers are used by the core, parser, libraries, and test executables, so their C
linkage behavior is part of the build contract rather than a local optimization.
GCC, Clang, and MSVC Debug builds must all produce link-complete static targets.

## Compiler Detection

Clang defines both `__clang__` and `__GNUC__`. Detection therefore checks
`__clang__` first and assigns `ZR_COMPILER_CLANG`; GNU detection follows. MSVC
uses `_MSC_VER`. This order keeps compiler-specific diagnostics and attributes
accurate instead of treating Clang as GCC.

## Force-Inline Contract

GNU and Clang use:

```c
__attribute__((always_inline)) inline
```

MSVC uses `__forceinline`. The GNU-style attribute is required for the existing
non-static header definitions. With plain C11 `inline` at Debug optimization
levels, Clang may emit an external reference without emitting an out-of-line
definition. A static executable then fails to link on helpers such as
`ZrCore_Array_Get` and `ZrCore_String_CreateFromNative`.

The Clang branch deliberately matches the established GNU branch. Converting
all public helpers to `static inline` would change linkage across a much larger
API surface and is not needed to restore the existing contract.

## Out-of-Line Cold Code

`ZR_NO_INLINE` is the opposite request: `__attribute__((noinline))` on GNU and
Clang, `__declspec(noinline)` on MSVC. `ZrCore_Execute` uses it for paths that
rarely run, such as raising an error, crossing a safepoint or budget boundary, and
the general call window. Inlined into 252 opcodes, those paths made up most of the
function. Moving them out reduced a GCC 11 `-O3` compile of `execution_dispatch.c`
from about 35 minutes to under 4 on the same machine, with unchanged interpreter
speed.

New code in the dispatcher should follow the same split: a short inline check, and
an out-of-line function for everything behind it.

## Interpreter Dispatcher on MSVC

MSVC has no computed `goto`, so `ZrCore_Execute` is one `switch` there. At `/O2`
the optimiser computes operands of many opcodes ahead of that `switch`, about 14 KB
of code that every instruction then executes. Results stay correct, but the
interpreter runs about 20 times slower, and the file takes hours to compile.

`zr_vm_core/CMakeLists.txt` therefore compiles that file with
`/d2ReducedOptimizeHugeFunctions`. The option is undocumented, so configuration
checks that the compiler accepts it and warns if it does not. It is not applied to
clang-cl.

The `interpreter_dispatch_cost` test guards the result: it measures CPU time per
simple instruction in optimised builds and fails above 100 ns. On one
machine it reported 12 ns with the option and 627 ns without it.

## Thread-Local Storage Contract

The common `ZR_THREAD_LOCAL` macro selects the platform/compiler storage
class used by profile state, assertion state, crash guards, and native-binding
contexts. MSVC uses `__declspec(thread)`. Modern C/C++ compilers use the
standard `_Thread_local`/`thread_local` spelling, while the supported GCC 4.8
MinGW toolchain uses GNU `__thread` because it rejects `_Thread_local` even
with `-std=c11`. Keeping this decision in `zr_common_conf.h` prevents each
consumer from silently carrying a different compiler-version assumption.

`tests/parser/test_ssa_contract_freeze.c` is a compile-and-run regression for
the profile header path; a native GCC 4.8 C11 build must link and pass it.

## Failure Boundary

The acceptance boundary is a real Clang 14 C11 Debug static executable, not a
preprocessor-only assertion. The focused ownership runner includes core array,
string, parser, runtime, and system-module consumers. Its successful link proves
that the header helpers do not leave unresolved external symbols. Its Unity
result is evaluated separately from the link gate.

## Test Coverage

`tests/parser/test_ownership_intrinsic_member_separation.c` is built with
`BUILD_STATIC_LIB=ON`, `BUILD_SHARED_LIB=OFF`, and Clang 14 in Debug mode. The
pre-fix build compiled all 627 steps but failed at the final link with unresolved
`ZrCore_*` helpers. Rebuilding after the macro correction completed all 612
incremental actions and linked the same executable with exit code 0. Direct
execution reached all 30 Unity cases; 29 passed and the sole failure was the
separate, intentional DETACH-removal TDD assertion. The final ownership
acceptance matrix repeats the same static toolchain boundary under GCC, Clang,
and MSVC.

## Scope

This contract changes no language syntax, runtime ownership behavior, exported
function signature, or artifact schema. It only restores link completeness for
the compiler branch that became reachable when Clang detection was corrected.
