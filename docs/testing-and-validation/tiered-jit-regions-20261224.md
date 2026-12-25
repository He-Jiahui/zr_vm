# Tiered JIT region verification, December 24, 2026

This report covers the second experimental iteration in the local tiered JIT worktree based on `578e53982`. The [first iteration](tiered-jit-20261224.md) measured zero native invocations on all six registry workloads. This iteration adds mid-function loop entry, native continuations, guarded integer fields and VM calls. JIT remains disabled by default.

## Verification

| Host and configuration | Result |
|---|---|
| macOS ARM64, AppleClang Release, shared core, LLVM 20.1.8 | 109/109 focused CTests including JIT, backend service, leases, multi-mutator and concurrent GC, and CLI source verbs |
| macOS ARM64, static interpreter | 12/12 CLI and backend tests |
| macOS ARM64, optional host adapter without LLVM | Optional provider test passed |
| macOS ARM64, Rust shared binding | `tiered_jit` and `execution_budget` passed both with LLVM and without it |
| Ubuntu 22.04 under WSL x86-64, LLVM 14, static C core at `-O0` and Release C++ | 10/10 focused CTests |
| Windows x86-64, MSVC 19.44, LLVM 20.1.8, static C core at `/Od` and Release C++ | 3/3 native tiered CTests |

`host_jit_tiered_regions` runs the original ZR benchmark bodies with a generated `bench_config` in a build-directory copy. Each project runs in source and binary mode under off, quick and tiered execution. The interpreter provides the expected result. The test also compares the combined interpreted and native instruction counts in Quick and tiered modes. It requires positive native instruction counts, field hits, OSR entries and continuations as appropriate. The Rust session test warms a native loop and applies a 1,025-instruction budget to the next call. It requires exact termination with unchanged native call counts in both source and binary modes. The native lifecycle test invalidates a method with an active generated frame blocked in a test helper and checks reclamation after return. It also verifies that a committed field store happens once across polls and arithmetic faults.

### Tiered source runs

The scale varies to keep the guest active long enough for asynchronous compilation. Each tier column counts completed guest instructions in machine code. Counts vary with worker scheduling.

| Workload | Scale | Checksum | ARM64 Tier 0 / Tier 1 | x86-64 Linux Tier 0 / Tier 1 | x86-64 Windows Tier 0 / Tier 1 |
|---|---:|---:|---:|---:|---:|
| Numeric loops | 12 | 123664049 | 8,830,647 / 143,776,463 | 10,691,418 / 144,503,543 | 4,009,105 / 151,181,048 |
| Object fields | 64 | 920814448 | 12,115,363 / 24,176,449 | 2,771,741 / 36,421,953 | 2,042,187 / 38,372,161 |
| Dispatch | 4 | 320214929 | 1,118,850 / 2,617,592 | 481,683 / 4,492,563 | 228,821 / 4,949,795 |
| Mixed service | 24 | 96452328 | 279,633 / 2,654,433 | 147,596 / 3,516,958 | 66,307 / 3,641,125 |

The Windows and WSL builds establish correctness only. The Windows SDK was built with the static release CRT, so the test build used `-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded`. The C dispatcher was compiled with `/Od` for validation. An earlier `/O2` build was stopped after the dispatcher compilation exceeded 12 minutes. The final run rebuilt the dispatcher explicitly after its included helper changed. The 26 checked CLI, core, JIT and test source files matched the Mac workspace on both x86-64 hosts.

On ARM64 the numeric source project recorded 284 OSR entries and 596,126 successful native continuations after polls. Its binary equivalent recorded 283 and 594,747. Dispatch resumed after 24,932 calls in source and 24,920 in binary. The mixed service project retains dynamic calls and array accesses in ExecBC. The object, dispatch and mixed runs each reported one failed compilation alongside successful native execution. The current failure counter includes rejected unsupported bodies.

The cache test changes one unused literal and one embedded literal. Only the embedded change triggers recompilation. Separate profile and coverage runs returned `793446923`, generated their reports and recorded zero native calls.

## ARM64 timing results

Nine samples per cell, rotated process order, scale 4, CLI source execution with disk caching disabled. Each time is the median in milliseconds followed by coefficient of variation. The scalar row measures 500,000 calls after 250,000 warmup calls. Other rows include process startup, parsing and worker shutdown. Coverage counts the full run.

| Workload | Off | Quick | Tiered | Tiered native coverage |
|---|---:|---:|---:|---:|
| Numeric loops | 81.5 (130.3%) | 63.0 (11.3%) | 63.4 (7.6%) | 77.30% |
| Dispatch | 164.3 (4.7%) | 257.3 (2.4%) | 257.4 (3.0%) | 19.98% |
| Container pipeline | 46.7 (23.5%) | 53.0 (6.7%) | 49.3 (4.7%) | 0.00% |
| Map object access | 37.2 (10.3%) | 46.2 (6.1%) | 44.7 (6.2%) | 0.00% |
| Object fields | 33.4 (16.4%) | 47.5 (24.0%) | 49.2 (5.4%) | 0.00% |
| Mixed service | 65.0 (3.5%) | 74.6 (3.9%) | 72.4 (5.6%) | 0.03% |
| Warm scalar | 245 (2.7%) | 160 (5.2%) | 98 (2.2%) | 94.10% |

The scalar checksum was `645750000`. Total process medians were 391.7, 283.1 and 196.7 ms. Quick exceeded the 5% stability limit in this series. An independent 11-sample run measured 244 (4.4%), 160 (4.7%) and 98 (3.9%) ms. In that repeat, tiered throughput was 2.49× off and 1.63× Quick on this kernel. The static pre-change and current interpreter executables measured 242 (1.9%) and 241 (3.0%) ms warm in the nine-sample matrix. The less than 1% disabled regression target remains open. Their linkage differs from the shared JIT executable.

| Tiered workload | Tier 0 compile µs | Tier 1 compile µs | Promotion µs | Queue µs | Entry fallbacks | Live object bytes |
|---|---:|---:|---:|---:|---:|---:|
| Numeric loops | 12,414 | 17,164 | 17,210 | 3,586 | 8,092 | 2,856 |
| Dispatch | 64,346 | 90,584 | 240,918 | 552,599 | 774,944 | 24,144 |
| Container pipeline | 13,546 | 0 | 0 | 3,149 | 8,236 | 3,880 |
| Map object access | 3,272 | 0 | 0 | 48 | 16,388 | 656 |
| Object fields | 3,175 | 0 | 0 | 51 | 1,497 | 656 |
| Mixed service | 32,703 | 0 | 0 | 47,658 | 82,587 | 14,448 |
| Scalar | 16,511 | 18,319 | 25,567 | 33,953 | 260,382 | 4,144 |

Times are medians of cumulative counters sampled before shutdown. A job still running at that point can add shutdown latency. A method can publish after its final invocation. The previous Windows .NET runner checksums still match the four shared scale-4 workloads. No cross-host speed comparison is implied.

### Remaining costs

- At scale 64, seven object-field samples measured 168.5 (3.0%), 194.8 (12.6%), 185.1 (2.7%) ms. Tiered execution reached 88.54% coverage. The next optimization should measure a guarded cached-pair path with invalidation on shape changes.
- Numeric binary execution at scale 12 reached 97.55% median coverage. The seven-sample times were 466.0 (6.4%), 294.3 (9.4%), 208.2 (8.2%) ms. Treat comparisons with any CV of 5% or more as diagnostic only.
- Short programs often finish before promotion. Dispatch still spends time resolving alternating callers and callees, checking slot types and validating embedded literals. Prioritize reducing those costs before enabling this by default. Container specialization and direct managed calls remain open.

## Reproduction

Use the [host build instructions](../core-runtime/tiered-jit.md) and run the following commands from the repository root with `CLI` set to the Release executable.

```sh
ctest --test-dir build-jit -R '^host_jit_tiered_' --output-on-failure
python3 tests/benchmarks/run_tiered_jit.py "$CLI" --samples 9 --baseline "$BASELINE" --interpreter-build "$INTERPRETER"
python3 tests/benchmarks/run_tiered_jit.py "$CLI" --samples 11 --kernel-only
python3 tests/benchmarks/run_tiered_jit.py "$CLI" --case numeric_loops --execution-mode binary --scale 12 --samples 7
python3 tests/benchmarks/run_tiered_jit.py "$CLI" --case object_field_hot --scale 64 --samples 7
```
