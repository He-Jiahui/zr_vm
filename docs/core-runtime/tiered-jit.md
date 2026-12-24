---
doc_type: module-detail
status: implemented-subset
related_code:
  - zr_vm_core/include/zr_vm_core/jit_entry.h
  - zr_vm_core/src/zr_vm_core/execution/execution_dispatch.c
  - zr_vm_jit/include/zr_vm_jit/tiered.h
implementation_files:
  - zr_vm_jit/src/tiered_runtime.cpp
  - zr_vm_jit/src/tiered_codegen.cpp
  - zr_vm_jit/src/tiered_ssa.cpp
  - zr_vm_jit/src/tiered_region.inc
  - zr_vm_core/src/zr_vm_core/execution/execution_jit.inc
tests:
  - tests/core/test_tiered_jit.cpp
  - tests/cmake/run_tiered_project.cmake
  - tests/cmake/run_tiered_regions.cmake
---

# Experimental tiered JIT

ZR starts in ExecBC. Enabling `quick` queues a baseline compile on the first eligible call. A loop can start compiling after 256 interpreted backedges, even in a function called only once. `tiered` queues optimized code after 30 baseline method entries or 1,024 profiled native backedges. Both compilers run on worker threads. The submitting call proceeds in the interpreter or the current native version. A short program can complete before any native code runs.

## Build and run

Use a 64-bit x86 or ARM desktop host with an LLVM CMake package. Both build flags and the run option default to off. The C11 interpreter and WebAssembly builds require neither LLVM nor C++ for this feature.

```sh
cmake -S . -B build-jit -DCMAKE_BUILD_TYPE=Release \
  -DZR_VM_ENABLE_HOST_JIT=ON -DZR_VM_JIT_USE_LLVM=ON \
  -DLLVM_DIR="$(llvm-config --cmakedir)"
cmake --build build-jit --target zr_vm_cli_executable zr_vm_tiered_jit_test
build-jit/bin/zr app.zrp --jit quick --jit-stats
build-jit/bin/zr --compile app.zrp
build-jit/bin/zr app.zrp --execution-mode binary --jit tiered --jit-stats
ctest --test-dir build-jit -R '^host_jit_tiered_' --output-on-failure
```

For native Windows, configure from an x64 Visual Studio developer shell. Pass the Windows LLVM SDK's `lib/cmake/llvm` directory as `LLVM_DIR`. Use `-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded` when the SDK links the static release CRT. The JIT target enables UTF-8 for C++ compilation and resolves a missing absolute DIA SDK library path from the active Visual Studio installation.

`--jit-stats` writes cumulative counters to stderr after a successful project run. A published version can have zero native calls when compilation finishes too late. Look for a positive instruction count in each tier when checking coverage.

| Counter | Meaning |
|---|---|
| `tier0_calls`, `tier1_calls` | Entries into generated code, including continuations and early exits |
| `tier0_instructions`, `tier1_instructions` | Completed guest opcodes per tier. A fused bytecode counts once |
| `native_coverage` | Native instructions as a percentage of native plus interpreted instructions accounted by completed VM executions |
| `osr_entries`, `native_resumes`, `call_resumes` | Transfers at loop headers, after mutator polls and after known VM calls that completed at least one native instruction |
| `field_hits`, `field_misses` | Guarded integer field helper outcomes |
| `fallback`, `fallback_pending`, `fallback_unsupported` | Total failed entry attempts, waits for publication and suppressed entries. Other early eligibility checks contribute only to the total |
| `guard_exits`, `polls` | Transfers at an unmet guard and at the end of a mutator window |
| `queue_wait_us`, `tier0_compile_us`, `tier1_compile_us`, `promotion_us` | Aggregate microseconds spent waiting and building. Promotion includes its queue time |
| `code_bytes`, `cache_evictions` | Live emitted object bytes and evictions. The byte limit excludes LLVM working memory, page alignment and temporary linker allocations |

## Embedding

Link `zr_vm_jit` and include `zr_vm_jit/tiered.h`. Configure a quiescent global before starting guest execution. Reconfiguring an already active provider requires detaching it with `ZR_JIT_OFF`. Destroying a global joins compiler threads and reclaims its code after callers have returned.

```c
SZrJitOptions options = ZrJit_DefaultOptions();
options.mode = ZR_JIT_TIERED;
TZrBool attached = ZrJit_Configure(global, &options);
/* Run guest code here. */
SZrJitStats stats;
if (attached) ZrJit_Stats(global, &stats);
```

The Rust binding supports the same options when linked with the JIT-enabled native binding. `set_jit` configures subsequent runs and sessions. The default native build returns `UNSUPPORTED` for a request to enable the provider. Call `Value::jit_stats()` on a retained project result or `ProjectSession::jit_stats()` for a session. Both return a versioned snapshot or `UNSUPPORTED` when the handle has no active provider. Native embedders can use `ZrJit_ReadStats` with `ZR_JIT_STATS_VERSION` and the destination size. Rebuild participants in the process-local entry ABI together.

```rust
use zr_vm_rust_binding::{JitMode, JitOptions, RuntimeBuilder};
let mut runtime = RuntimeBuilder::standard().build()?;
runtime.set_jit(JitOptions { mode: JitMode::Tiered, ..Default::default() })?;
```

## Execution and lifetime

- One runtime owns the method table, backend service and ORC compiler. A cache bucket only narrows the lookup. The runtime compares body bytes, generation, signature, region and slot counts before accepting a hit. It checks only the scalar constants embedded by the active version. A changed embedded literal requires another snapshot. Worker jobs own the instructions, literal copies and profile snapshot. No managed pointer goes to the compiler.
- Branch counters reuse execution-thread storage. Only recorded branch sites are reset and merged. Optimization requests and hot loops go to the front of the queue. Workers build and verify IR independently. The ORC linking and lookup phase is serialized to attribute emitted bytes to a single ticket.
- The defaults are one worker, 256 waiting jobs, 1,024 cached methods or regions and 64 MiB of live emitted objects. One request per descriptor may be outstanding. Under pressure the runtime evicts the least recently used eligible entry, skipping queued work and executing versions. Capacity failures get up to two retries when eviction succeeds. Unsupported code stays suppressed until eviction, flush or detach.
- Each invocation holds a strong reference to a leased version. New calls can use a replacement immediately. Retirement defers ORC resource removal until the last lease is gone. A failed promotion leaves the baseline callable. Module removal flushes the global cache conservatively because nested functions can lack a module signature. Explicit generation invalidation still has the service limit of 16 distinct tombstones.

## Native regions and recovery

The VM checks for a hot backward `JUMP` and submits the loop header to the worker. It checks again every 32 interpreted backedges while work is pending. Entering an already running loop is on-stack replacement (OSR). Straight-line integer methods and methods starting with a cached field read can also enter on a fresh call. A short region that repeatedly misses guards gets a temporary cooldown.

Closed scalar methods retain verified typed ExecIR in the optimizing pipeline. Single-predecessor blocks reuse definitions. Joins use PHIs. The loop optimizer can combine complete iterations of guarded unit-stride reductions. Guarded regions use a separate checked decoder and typed LLVM IR with explicit exits, branch weights and O2 in Tier 1. They currently bypass the closed-method ExecIR builder. Both pipelines verify LLVM before publication.

- A region uses up to the first 64 frame slots and 64 constants in a verified body of at most 512 words. Unrelated managed values remain rooted in the VM frame. The compiler computes the slots reachable from each native entry, stopping at VM calls. Each entry checks relevant slot layouts, ownership and integer tags. Unsupported operands exit before execution.
- Checked signed arithmetic includes division, remainder, XOR and selected fused loads. Division checks zero and signed overflow before execution. Remainder handles a divisor of minus one without evaluating an overflowing division. The interpreter reports faults at the original PC.
- Integer field helpers resolve the current rooted receiver through the VM's monomorphic member cache and validate prototype and layout versions. Only existing plain integer fields qualify. Initializer stores and generic member dispatch stay in the VM. No raw receiver pointer survives a poll. A successful store advances the continuation before any subsequent guard.
- Known VM and member calls, including the fused single-argument form, exit before the call. ExecBC prepares and unwinds the frame. A successful return into a hot loop can resume native execution. No native stack or direct callee address crosses this boundary.
- Each native slice consumes at most the remaining mutator window. Dirty integers and nulls are materialized at the first unexecuted PC. A poll runs in the VM, refreshes frame access and looks up an active version for the continuation. A reload follows the ordinary VM recovery path. Return opcodes, guest exceptions, active budgets, debug hooks, exact profiling, task frames and unsupported ownership layouts stay in the interpreter.

## Measurement

`python3 tests/benchmarks/run_tiered_jit.py build-jit/bin/zr --baseline /path/to/pre-change/zr` runs copies of six registry workloads and one repeatedly invoked scalar kernel. The runner checks checksums, rotates execution order, records process wall time and collects native counters. The kernel also reports a timed loop after warmup. Use equivalent release linkage for baseline comparisons, inspect actual tier calls and require CV below 5% before accepting speed claims. The separate `host_jit_tiered_regions` test increases the benchmark scale to allow asynchronous publication. Its instruction counts establish coverage. Only compare timing data collected at equal scale. The experimental switch stays off pending performance and broader coverage evidence.

See the [ARM64 and x86-64 verification report](../testing-and-validation/tiered-jit-regions-20261224.md) for invocation counts, benchmark results and open performance targets.
