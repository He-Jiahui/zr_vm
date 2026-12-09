# Unsupported native lowering

`"aot": {"unsupported": "error"}` is the project default. While emitting C or LLVM, a known unsupported instruction produces `ZR-AOT-001` with the backend, module, function, flat function index, instruction index and opcode. An operand-dependent rejection, such as an invalid jump target, is reported at its instruction. A synthetic dispatch guard for an invalid runtime resume address is not reported as a program instruction.

* `error` rejects the native output if a known unsupported instruction was emitted.
* `warn` keeps the diagnostic and the native runtime backstop. Executing that path can still fail.
* `fallback` rejects the native module and tells the calling publisher to retain bytecode. The CLI already has the `.zro` at this point: it removes the unused C and metadata sidecar and continues. Other writer failures remain errors. `full-aot` always rejects the unsupported build; this policy cannot create a native execution path for bytecode.

The [per-backend dispatch inventory](aot-opcode-dispatch.md) records the active emitter cases. Source coverage does not establish value, type tag, exception, or performance parity.

## Historical sweep triage

The recorded baseline at `b3782a2c` had 39 standing failures after the five new regression failures were removed. The original summary identifies these units. Counts below describe that sweep and must not be used as pass or skip allowances on a different head.

| Failure unit | Historical observation | Evidence needed to close |
| --- | --- | --- |
| Embedded module reader | 18 `failed to load embedded module blob` failures | Read the exact emitted blob with the current reader, compare reader and producer versions, and rerun both native loaders. |
| Typed direct calls and generic locals | 17 `Expected Non-NULL` failures in those smoke suites | Capture the first missing intermediate and the function/call signature; verify C and LLVM against the interpreter. |
| Frame setup and provider smoke | The remaining four were reported across these families; individual counts were not recorded. | Separate frame layout expectations from provider identity/loading and retain a case-level receipt for each. |

The native cache remains gated until a current differential sweep passes. An absent test or a green source-contract check cannot clear these units.
