---
related_code:
  - zr_vm_core/include/zr_vm_core/machine_ir.h
  - zr_vm_core/include/zr_vm_core/machine_code.h
  - zr_vm_core/include/zr_vm_core/aot_ir_machine.h
  - zr_vm_core/src/zr_vm_core/machine_code/
  - zr_vm_core/src/zr_vm_core/aot/aot_ir_machine.c
  - zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_native_object.c
  - zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_llvm_emitter.c
  - zr_vm_jit/src/scalar_provider.cpp
tests:
  - tests/core/test_machine_code.c
  - tests/core/test_aot_ir_machine_code.c
  - tests/parser/test_aot_native_module.c
  - tests/benchmarks/run_native_aot_probes.py
  - tests/parser/test_aot_receiver_guard_shared_library.c
  - tests/core/test_ssa_host_jit_optional.c
doc_type: runtime-contract
status: implemented
---

# Shared machine code for AOT and JIT

AOT and the host JIT generate machine code through one in-tree layer. It needs neither
a C compiler nor LLVM. The same input can also be written as LLVM IR for targets the
in-tree encoders do not cover.

```text
ExecBC / SemIR ── module lowering ──┬─> LLVM IR text (.ll) ─> any LLVM target
                                    └─> platform IR ─┐
AOTIR scalar function ─────────────────> platform IR ─┼─> encoder ─> object file (AOT)
JIT scalar leaf ───────────────────────> platform IR ─┘          └─> executable memory (JIT)
```

## Parts

| Part | Role |
| --- | --- |
| `machine_ir.h` | Platform IR: typed virtual registers, blocks, calls, globals. `ZrCore_MachineIr_Verify` rejects malformed input before code generation. |
| `machine_regalloc.c` | Linear-scan allocation, shared by all targets. |
| `machine_x64.c`, `machine_arm64.c` | Instruction encoders and calling conventions. |
| `machine_object_*.c` | ELF, COFF and Mach-O relocatable files with unwind data. |
| `machine_loader.c` | Maps the same image into executable memory for the JIT; pages are never writable and executable together. |
| `machine_ir_text.c` | Reads the LLVM IR subset that the AOT module lowering writes. |
| `machine_ir_llvm.c` | Writes platform IR as LLVM IR, used by the ORC provider and by tests. |

## Targets

| Triple | Object file | LLVM IR |
| --- | --- | --- |
| `x86_64-*-linux-*`, `aarch64-*-linux-*` | ELF | yes |
| `x86_64-*-windows-msvc` | COFF | yes |
| `x86_64-apple-darwin`, `arm64-apple-darwin` | Mach-O | yes |
| `wasm32-*`, Windows on Arm, other targets | no | yes |

An unsupported target makes `ZrParser_Writer_WriteAotObjectFileWithOptions` fail; it
does not switch to another backend. LLVM text takes its value layout and pointer width
from the triple, so `wasm32` output describes the 32-bit runtime structures.

## Whole programs

`zr_vm_cli --compile app.zrp --emit-aot-object [--aot-target <triple>]` writes
`<binary>/aot_native/src/<module>.o`. `--emit-aot-llvm` writes
`<binary>/aot_llvm/src/<module>.ll`. The object calls the runtime ABI in
`zr_aot_abi.h`/`aot_runtime.h` exactly as the C and LLVM output does: frames, GC
safepoints, exceptions and native transitions are unchanged. Link it with the platform
linker into `<binary>/aot_native/lib/`, using the library name the AOT runtime expects
(`zrvm_aot_<module>`), against the `zr_vm_library` and `zr_vm_core` libraries. The object
uses no C runtime of its own; with the MSVC linker pass `/NOENTRY`. Execution
mode `ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_NATIVE` loads it and reports
`aot_native`. The mode is also available on platforms that have a JIT.

The object writer runs the existing LLVM module lowering into a temporary file beside
the output, reads that text back as platform IR, and removes the file. The text is an
internal exchange format here: no LLVM tool or library takes part, and one lowering
keeps both outputs equivalent. The C backend remains as a fallback and reference.

## Speed against the interpreter

`tests/benchmarks/run_native_aot_probes.py` compiles the interpreter probes with
`--emit-aot-object`, links them, and runs each one natively and interpreted in the same
runner. It checks every result. The `aot_native_probes` test runs it with short loops.

Loops and most calls over plain values now run faster than the interpreter, or close to it.
Programs that mostly read and write object members, or call native functions in a loop, are still
**slower**, because those still go through the runtime. One run each on 2026-12-25, median of 3,
GCC 11 Release under WSL2 and MSVC Release on Windows:

| Probe | WSL interpreter | WSL native AOT | WSL speedup | Before plain calls | Windows speedup | Before plain calls |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `fields` | 339 ms | 850 ms | 0.40 | 0.39 | 0.74 | 0.80 |
| `strdrop` | 640 ms | 1,041 ms | 0.62 | 0.56 | 0.59 | 0.51 |
| `objauto` | 1,829 ms | 2,651 ms | 0.69 | 0.80 | 1.19 | 1.28 |
| `methods` | 666 ms | 957 ms | 0.70 | 0.41 | 1.04 | 0.62 |
| `calls` | 406 ms | 468 ms | 0.87 | 0.15 | 1.31 | 0.35 |
| `strcat` | 159 ms | 158 ms | 1.01 | 0.96 | 1.18 | 1.19 |
| `fib` | 108 ms | 98 ms | 1.10 | 0.21 | 1.27 | 0.42 |
| `intloop` | 278 ms | 154 ms | 1.80 | 1.81 | 4.76 | 4.98 |
| `closure` | 869 ms | 408 ms | 2.13 | 0.87 | 2.07 | 1.03 |
| `arrays` | 275 ms | 112 ms | 2.46 | 2.41 | 3.47 | 3.64 |
| `floatloop` | 146 ms | 47 ms | 3.09 | 2.96 | 9.70 | 9.15 |
| `loop_lt` | 297 ms | 83 ms | 3.60 | 3.74 | 13.08 | 13.27 |
| Geometric mean | | | 1.23 | 0.82 | 2.02 | 1.50 |

The MSVC interpreter is slower in these loops, so its ratios are higher. `objauto` varies between
runs: its interpreter time was 2,254 ms in the earlier WSL run and its native time 2,800 ms.

## Direct paths

Every VM instruction in generated code can take a full step: `BeginInstruction` publishes the
instruction and rereads the frame, and a runtime helper does the work. Common operations on
plain values now have a direct path in front of that step, written by
`backend_aot_llvm_fast_path.c` for both the LLVM and the native backend:

| Instructions | Values |
| --- | --- |
| stack copies, scalar constants, null | anything unowned except heap objects (strings are copied) |
| add, subtract, multiply | `int` (64-bit) without overflow; multiply needs 32-bit operands |
| divide, modulo by a constant | `int` with a positive constant |
| and, or, xor, comparisons, compare-and-jump | `int` |
| add, subtract, multiply, divide, order | `float` (64-bit) |
| jump, jump if false | any, `bool` |

A direct path checks first and writes last. If a check fails it has changed nothing, and the full
step runs from the start. So it never raises, allocates, releases or calls, and it does not publish
the instruction: `programCounter` and `currentInstructionIndex` are those of the last full step.

Line debugging still sees every instruction. Each direct path starts by reading the word that
`ZrAotGeneratedFrame.stepSignal` points to and takes the full step while the line bit is set. The
word is `state->debugHookSignal`, so a debugger can attach inside a loop; a frame that must
publish every instruction points to a constant with the bit set. The slot address is read through
`callInfo` each time, so a moved stack needs no refresh.

`aot_llvm_fast_path` encodes one instruction at a time, runs it in process over edge-case operands,
and compares each result with the runtime helper.

## Calls out of generated code

A generated frame keeps its values in dense slots, followed by the physical storage of the
same slots. The runtime copies a callable and its arguments to a window above both before it
calls. A callee must never start inside the caller's frame, because entering a native
function clears the stack above its arguments. `aot_runtime_call_window` tests this.

A direct call between generated functions takes a shorter path, in `aot_runtime_plain_call.c`, when
both frames hold only value slots and the callable and arguments are plain: no owner and no struct
object that a copy may clone. It copies the values once, keeps the caller's closure instead of
allocating one, and enters the callee through the interpreter's exact-argument entry. A plain result
returns the same way when the frame has no open capture, value to close, exception handler or escaping
reference. Each path checks before it writes and otherwise leaves the call to the general path, which
also handles debug hooks, variable arguments and stack growth. The same test covers both paths.

`ZrLibrary_AotRuntime_CallSpread` still expands its array in the caller's slots, so a long
array can run into that storage.

## AOTIR scalar functions

`ZrCore_AotIr_LowerScalarToMachineIr` lowers an AOTIR function made of integer
arithmetic, comparisons, branches, switches, loops and phis directly to platform IR.
The entry is `int32_t entry(int64_t *out)`: it returns 1 and stores the result, or 0 on
overflow or division by zero and leaves `out` unchanged. Functions that need the runtime
are rejected with `ZR_AOT_IR_UNSUPPORTED`. The generated code has no safepoint poll in
loops, so callers must not run unbounded loops through it while other threads wait for
a collection.

## Limits

- On the JIT side only the scalar leaves described in
  [Host baseline JIT](host-baseline-jit.md#callable-integer-leaf) use this layer. The
  opt-in [tiered JIT](tiered-jit.md) builds LLVM IR through the LLVM C++ API and needs LLVM.
- The in-memory loader registers unwind data only on Windows x64. A host debugger on
  other systems cannot unwind through JIT code.
- Code quality is baseline: there is no instruction scheduling or loop optimization.
