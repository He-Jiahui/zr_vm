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
  - tests/parser/test_aot_llvm_scalar_function.c
  - tests/benchmarks/run_native_aot_probes.py
  - tests/core/test_execution_member_access_fast_paths.c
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
`zr_aot_abi.h`/`aot_runtime.h` exactly as the C and LLVM output does: frames,
exceptions and native transitions are unchanged. Link it with the platform
linker into `<binary>/aot_native/lib/`, using the library name the AOT runtime expects
(`zrvm_aot_<module>`), against the `zr_vm_library` and `zr_vm_core` libraries. The object
uses no C runtime of its own; with the MSVC linker pass `/NOENTRY`. Execution
mode `ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_NATIVE` loads it and reports
`aot_native`. The mode is also available on platforms that have a JIT.

A project's dependencies are compiled with it. The object of a package module is written
below that package's own binary directory, and its library belongs into the
`aot_native/lib/` directory there, named after the module inside the package:
`import("&geo.shapes")` loads `<geo>/<binary>/aot_native/lib/zrvm_aot_shapes`. This also
holds for packages that only other packages use. If a library is missing, the program
stops and the error names the expected file.

The object writer runs the existing LLVM module lowering into a temporary file beside
the output, reads that text back as platform IR, and removes the file. The text is an
internal exchange format here: no LLVM tool or library takes part, and one lowering
keeps both outputs equivalent. The C backend remains as a fallback and reference.

## Speed against the interpreter

`tests/benchmarks/run_native_aot_probes.py` compiles the interpreter probes with
`--emit-aot-object`, links them, and runs each one natively and interpreted in the same
runner. It checks every result. The `aot_native_probes` test runs it with short loops. With `--llvm-compiler clang` the
script builds the LLVM text instead; `aot_llvm_probes` does that on Unix hosts that have clang.

One run each on 2026-12-26, median of 5, GCC 11 Release under WSL2 and MSVC Release on Windows, on
the same computer:

| Probe | WSL interpreter | WSL native AOT | WSL speedup | Windows speedup |
| --- | ---: | ---: | ---: | ---: |
| `objauto` | 1,039 ms | 1,081 ms | 0.96 | 1.16 |
| `strcat` | 40 ms | 36 ms | 1.11 | 1.78 |
| `strdrop` | 478 ms | 358 ms | 1.34 | 1.18 |
| `arrays` | 128 ms | 81 ms | 1.57 | 4.50 |
| `methods` | 611 ms | 337 ms | 1.81 | 2.78 |
| `fields` | 320 ms | 166 ms | 1.92 | 3.59 |
| `intloop` | 268 ms | 99 ms | 2.70 | 8.91 |
| `floatloop` | 148 ms | 49 ms | 3.03 | 8.89 |
| `loop_lt` | 301 ms | 88 ms | 3.40 | 10.82 |
| `closure` | 820 ms | 232 ms | 3.53 | 4.04 |
| `calls` | 330 ms | 39 ms | 8.41 | 15.95 |
| `fib` | 69 ms | 2.4 ms | 29.14 | 35.75 |
| geometric mean | | | 2.75 | 4.95 |

`fib` and `calls` run as [scalar functions](#functions-that-only-use-numbers). `objauto` and `strdrop`
mostly create and collect objects, which the runtime does in both modes. The MSVC interpreter is slower
in loops, so the Windows ratios are higher. Building the LLVM text of the same probes with clang 14 at `-O2`
gave similar times (`fib` 2.0 ms, `methods` 359 ms, `closure` 296 ms), so most of the time that is left is
spent in the runtime.

## Leaving the instruction order

After a call, an exception or a `finally` can make the function continue at another instruction. Each such place
only checks for this and then jumps to one switch at the end of the function, which lists every instruction. With
a switch at each call the output grew with calls times instructions.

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
function clears the stack above its arguments. `aot_runtime_call_window` tests this. A script callee
reads a struct argument from the caller's frame storage. A library function gets it as an object.

A `ref` or `out` argument that names a local holds the caller's frame and slot. The interpreter keeps
such a value in the slot's layout storage; generated code keeps it in the dense slot. Generated code
therefore creates its references with `ZrCore_PropertyReference_CreateStackSlot`.

A generated direct call names its callee at compile time and does not look at the called variable again.
`backend_aot_callable_provenance.c` allows it only when every path to the call, exception handlers
included, leaves the same function in the variable. A captured variable must hold one function for its
whole life, from before anything can call the closure that captured it. Any other call reads the variable at run time. The C and LLVM text writers share this rule.

A direct call between generated functions takes a shorter path, in `aot_runtime_plain_call.c`, when
both frames hold only value slots and the callable and arguments are plain: no owner and no struct
object that a copy may clone. It copies the values once, keeps the caller's closure instead of
allocating one, and enters the callee through the interpreter's exact-argument entry. A plain result
returns the same way when the frame has no open capture, value to close, exception handler or escaping
reference. Each path checks before it writes and otherwise leaves the call to the general path, which
also handles debug hooks, variable arguments and stack growth. The same test covers both paths.

An error that a runtime helper raises, such as a missing receiver, or that a callee raises reaches the
nearest handler in a generated frame, the frame of a module's own code included. The runtime records where to
resume in `ZrAotGeneratedFrame.arithmeticResume`, and the generated failure edge jumps there. Entering a
`finally` block sets the error aside, so the runtime asks `execution_error_is_unwinding` instead of testing for a
current error. The `caughterrors` probe covers this.

`ZrLibrary_AotRuntime_CallSpread` expands its array in a window above the frame too, so a long array
does not overwrite the caller's structs. The core binds the array of a rest parameter (`...xs`) in frame
storage, and function entry copies it to the dense slot. Structs in a rest array are objects.

### Calls that nest too deeply

A call that does not fit raises a `stack overflow` error in the caller, and a `catch` there can handle it.
There are two limits, and both apply to machine code and to generated C:

- The VM stack. A frame may not end above `ZR_VM_MAX_CALL_STACK`. The interpreter uses the same limit.
- The native stack. `aot_runtime_native_stack_is_low` keeps 384 KiB free, or half of a smaller stack.
  Generated C uses larger native frames than machine code, so it reaches this limit first. With an
  8 MB stack a simple function gets past 5,000 levels in generated C and past 20,000 in machine code.

On Windows the command line program is linked with an 8 MB stack. A host that runs compiled code on a
smaller stack gets fewer levels.

## Functions that only use numbers

A function that computes with `int`, `float` and `bool` values, and calls only such functions, also gets a scalar
version: `zr_aot_scalar_fn_N`, written by `backend_aot_llvm_scalar_function.c`. It takes its arguments as
machine values, keeps them in local variables and has no VM frame, so a call costs a few machine instructions.
`backend_aot_llvm_scalar_functions_init` decides which functions qualify. It follows the type of every slot and
drops a function that reads anything else, has an exception handler, or never returns.

A scalar version has no effects, so it can give up at any point. The caller then runs the ordinary version from
the start, which raises errors as usual. It gives up on:

- overflow, and a divisor that is not positive
- recursion that would use more than its share of the native stack
- a debug hook, which it checks for when it polls

It polls on entry when it makes calls, and at the head of a loop, on every 1024th pass. A function that gives up is
paused: its next 64 calls use the ordinary version, and twice as many each further time, up to 65536. The module's
`ZrAotFunctionState` table holds these counts.

An ordinary function calls the scalar version when the callee is certain and every argument has the declared type.
That needs results of the declared type too. `return` in a function or closure that declares `float` converts an
integer result, and a closure's declared return type is part of its metadata like that of a function.

## Collection

Collection runs only at safepoints, and only when the collector has work. Generated code polls:

- at the head of a loop, on every 16th pass
- on entry to a function that makes calls, so recursion polls too
- in each instruction that creates an object, array, closure or string, as in the interpreter.

Between two instructions every live value is in a frame slot, which the collector scans. A poll reloads
the frame afterwards. As in the interpreter, code that runs inside a nested native callback does not
collect automatically. Direct paths never allocate, so they need no poll.

`tests/benchmarks/probes/native/autogc.zr` fails if a program does not collect or keeps too much memory.

## Members

Generated code reads and writes object members through `ZrCore_Execution_GetCachedMember` and
`ZrCore_Execution_SetCachedMember`, which use the call-site cache that the interpreter fills for the
same instruction. They need a receiver and value in dense slots. Bound call sites and inline structs
take the general path. So does the one write that a constructor makes to a constant field.

## Structs

The compiler keeps most struct values in frame storage, not as objects. Native modules carry no type
layout table, so the runtime resolves a struct from its prototype, as the interpreter does.

- The collector also finds the references inside a stored struct through its prototype.
- Copies to or from a struct slot always go through the runtime.
- A struct that a library function returns is moved from the dense slot to frame storage.
- An operator defined on a struct (`a + b`) gets its operands as objects in the call window. The window lies above
  the frame and is given back after the call.
- An error thrown inside an operator resumes at the handler in the calling frame. The interpreter does not do this
  yet: it runs an operator in a nested loop, which also runs the handler. So `operatorerrors.zr` runs natively only.
- `return init Vec(1, 2)` returns a temporary, and the compiler records no type for it. The execution IR then
  claims no inline return layout for the function.
- A struct stored in an object member, an array or a property first becomes an object.
- A struct passed to a parameter of type `T` or `object` becomes an object too, because the callee keeps such a
  parameter in a plain value slot (`aot_runtime_argument_needs_object`).
- A method or constructor called on a struct that the caller holds as an object writes the changed
  struct back to the caller.
- The compiler may reuse a struct slot for a plain value. That value lives in the dense slot.

Frame storage also mirrors value slots, but generated code writes only the dense slot. Before a call
that takes a struct argument, the runtime updates the mirror of the other arguments. A copy to a struct slot
therefore reads its source from the dense slot; the mirror can still hold an earlier value.
`tests/benchmarks/probes/native/structs.zr` and `structslots.zr` cover these cases and run in
`aot_native_probes`.

An `init` expression builds its struct in slots above the highest one in use. When it is an argument of a call,
`reserve_argument_window` first claims the slots of all arguments, so that it does not use the slots of later ones.

A plain struct inside a struct keeps a layout of its own. Code that copies, marks or drops the outer struct gets
the registry with that layout from `ZrCore_Function_GetNestedTypeLayoutRegistry`.

A function that returns a struct copies it straight into the caller's variable, as the interpreter does. The
struct only becomes an object when the caller needs one, for example in an array or for a library function.

The core resolves the fields of a struct once for each prototype and keeps them next to its type layouts
(`prototypeFrameFieldCaches`).

Quickening drops a constant load when the slot still holds that constant. Some instructions write more slots than
their destination: `RESET_STACK_NULL2`, and arithmetic with a folded load. `compiler_quickening_instruction_writes_slot`
lists them all, and every record of slot contents must be cleared through it. Constructors and methods are quickened
twice, so a pass also meets the instructions that later passes made. `resetslots.zr` covers this.

## When the stack moves

The value stack is one block, and growing it can move it. A call can grow it, and so can a property accessor.
Addresses of slots taken before are then stale. Generated code refreshes its frame from the call info; the
interpreter reloads `base` and the destination (`RELOAD_FRAME_IF_STACK_MOVED`); the member caches find their slots
again through a `SZrFunctionStackAnchor`. `tests/parser/test_struct_slot_runtime.c` runs programs with the end of the
stack at many places and overwrites the old block. It only moves the stack where a program really runs out of room. To
find stale addresses elsewhere, let `ZrCore_Function_CheckStackAndGc` move the stack on every call in a local build.

## Fields

A field instruction shares the interpreter's member cache at its call site. If the cache knows the object or
its class, `ZrCore_Execution_TryReadCachedField` and `ZrCore_Execution_TryWriteCachedField` copy the value
without entering the general lookup. For another object of a known class they look the field up by name and
leave the cache unchanged, because each cache write needs a write barrier. They refuse everything else: an
unknown or changed class, a bound method, an owned value, a constant field or an active profiler. The caller
then takes the general path. The first write of a field to a new object of a known class adds the field directly.
`tests/benchmarks/probes/native/fieldsites.zr` covers one, two and many receivers
at a site, and `manyobjects.zr` covers objects of one and two classes and new objects.

A static field read or written through the class that declares it (`Counter.count`) takes the same direct path. A call
site remembers which members a class has and the functions among them, but never the value of a static field. Writing one
therefore leaves the caches of the class valid, unless a function is stored or replaced.

Static fields of classes and structs get their values when their declaration runs. They take no space in struct values.
The compiler marks the write to a constant one, and only that write passes. `tests/benchmarks/probes/native/staticconstants.zr`
covers it.

## Creating objects

`ZrLibrary_AotRuntime_CreateInstance` finds the class by its name, starting from the file of the running function.
Generated frames count for this like interpreted ones. Otherwise a class of the same name in another module could be
found first.

All modules register their types in one global object, where the last type of a name replaces the others. When code
reads a type from there, for a static member or `super(...)`, `ZrCore_Execution_TryGetDeclaredType` returns the type
that the file of the running function declares, if it has one. A typed `catch` does the same. The interpreter and
native code share this. `tests/benchmarks/probes/native/samenames` covers it.

## Async functions

A native `async` function starts its body as a task and returns the task. The scheduler runs the body in
the interpreter, from the bytecode embedded in the module, because an `await` keeps the frame on the task's
own stack until the task resumes. The interpreter closure shares the capture cells of the generated one.
Functions that the body calls still run natively. Work inside an async body is therefore no faster than
interpreted code. `tests/benchmarks/probes/native/asynctasks.zr` covers this.

## AOTIR scalar functions

`ZrCore_AotIr_LowerScalarToMachineIr` lowers an AOTIR function made of integer
arithmetic, comparisons, branches, switches, loops and phis directly to platform IR.
The entry is `int32_t entry(int64_t *out)`: it returns 1 and stores the result, or 0 on
overflow or division by zero and leaves `out` unchanged. Functions that need the runtime
are rejected with `ZR_AOT_IR_UNSUPPORTED`. The generated code has no safepoint poll in
loops, so callers must not run unbounded loops through it while other threads wait for
a collection.

## Testing on AArch64

A cross build runs its tests through `CMAKE_CROSSCOMPILING_EMULATOR`. With an emulator set on a Unix host,
`aot_native_module_run` and `aot_native_probes` are registered too, so whole native programs run:

```text
cmake -S . -B build-arm64 -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=ON
      -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64
      -DCMAKE_C_COMPILER=aarch64-linux-gnu-gcc -DCMAKE_CXX_COMPILER=aarch64-linux-gnu-g++
      "-DCMAKE_CROSSCOMPILING_EMULATOR=qemu-aarch64;-L;/usr/aarch64-linux-gnu"
cmake --build build-arm64
ctest --test-dir build-arm64 -R "^(machine_code|aot_ir_machine_code|aot_native_.*)$"
```

Tests that start a program by its path, such as the script suites and the language server, still need a
real AArch64 computer. So do the tests that link LLVM output with `clang`, unless it can link for the target.

An emulated Linux cannot show Apple's own rules. `machine_code` checks the layout of stack arguments for
`arm64-apple-darwin` in the generated instructions. Whole programs have not been run on a Mac.

## Limits

- On the JIT side only the scalar leaves described in
  [Host baseline JIT](host-baseline-jit.md#callable-integer-leaf) use this layer. The
  opt-in [tiered JIT](tiered-jit.md) builds LLVM IR through the LLVM C++ API and needs LLVM.
- The in-memory loader registers unwind data only on Windows x64. A host debugger on
  other systems cannot unwind through JIT code.
- Code quality is baseline: there is no instruction scheduling or loop optimization.
