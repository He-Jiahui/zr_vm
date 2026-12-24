# Tiered JIT verification on December 24, 2026

The experimental build passed focused correctness checks on ARM64 and x86-64. It remains disabled by default. The performance targets are open.

## Test configurations

| Host | Build | Result |
|---|---|---|
| macOS ARM64 | AppleClang Release, shared core, LLVM 20.1.8 | 14/14 focused CTests passed, including both native tiers, admission, CLI, budget and host ABI tests |
| Ubuntu 22.04 under WSL x86-64 | GCC, static core with C flags `-O0`, Release C++ provider, LLVM 14.0.0 | 9/9 focused CTests passed, including real native calls, replacement and recovery |
| macOS ARM64 | Release static interpreter, host JIT omitted | 12/12 CLI and service tests passed. An explicit tiered request fell back to ExecBC |
| macOS ARM64 | Host adapter without LLVM | Optional adapter test passed. The CLI reported zero native invocations |
| macOS ARM64 | Rust shared binding | Both project and retained-export budget tests passed with the LLVM provider enabled and again with the provider unavailable |

The test source is based on `578e53982` plus the local changes. The base needed the script-entry check updated to the existing `ZR_SCRIPT_TEST` mode to compile. The pre-JIT reference includes that repair. No language or artifact version changed.

| Project test | ARM64 Tier 0 / Tier 1 calls | x86-64 Tier 0 / Tier 1 calls | Expected result |
|---|---:|---:|---:|
| Source loop | 22,778 / 363,804 | 7,539 / 388,812 | 26,400,000 |
| Binary loop | 22,384 / 365,301 | 10,144 / 386,521 | 26,400,000 |
| Checked multiplication overflow | 14,653 / 759,562 | 4,210 / 786,560 | 800,007 |

The overflow case checks that the VM catches the error once after an earlier addition committed. The native lifecycle test also checks 1,792 loop cases covering fuel boundaries, signed limits, negative starts and independent accumulators. It exercises concurrent first calls, snapshot ownership, stale generations, 20 unload cycles, rejection of uninitialized reads, code budget failure, retention of Quick JIT on optimization failure, and shutdown with pending work.

## Performance observations

Seven samples per cell used the [benchmark runner](../../tests/benchmarks/run_tiered_jit.py) on macOS ARM64. The table reports median process time in milliseconds and coefficient of variation. Each CLI ran the same source at scale 4. The JIT-enabled executable used a shared core. Both interpreter-only executables used a static core. Only compare modes with equivalent linkage.

| Workload | Checksum | Before | Interpreter build | JIT build off | Quick | Tiered |
|---|---:|---:|---:|---:|---:|---:|
| `numeric_loops` | 793446923 | 58.3 (109.5%) | 55.7 (128.3%) | 72.0 (19.1%) | 71.1 (6.3%) | 71.4 (22.1%) |
| `dispatch_loops` | 320214929 | 145.7 (6.0%) | 160.1 (16.0%) | 159.9 (8.7%) | 167.9 (7.8%) | 164.9 (9.1%) |
| `container_pipeline` | 672287189 | 34.9 (42.3%) | 33.6 (20.0%) | 45.9 (17.6%) | 46.7 (8.0%) | 45.4 (3.9%) |
| `map_object_access` | 173458768 | 25.5 (79.4%) | 27.7 (88.2%) | 38.7 (10.7%) | 37.3 (18.3%) | 41.9 (128.9%) |
| `object_field_hot` | 487175651 | 20.7 (7.5%) | 20.8 (10.7%) | 32.6 (4.2%) | 34.0 (7.0%) | 33.1 (4.7%) |
| `mixed_service_loop` | 408679425 | 49.8 (3.9%) | 54.1 (3.5%) | 66.4 (5.2%) | 65.4 (5.3%) | 65.5 (4.9%) |

All six general workloads stayed in ExecBC. Their top-level loops, calls, containers and object operations currently exceed the scalar eligibility rules. The existing .NET runner on Windows produced matching checksums for numeric loops, dispatch loops, container pipeline and map object access. It has no equivalent entries for object field hot or mixed service loop. The cross-host runs provide checksum evidence only.

### Repeated scalar method

After 250,000 warmup calls, the benchmark timed 500,000 calls to an integer reduction. Every run returned `645750000`. The following times exclude startup and warmup. Statistics cover the full process including warmup.

| Mode | Median warm ms | CV | Median Tier 0 calls | Median Tier 1 calls | Median emitted bytes |
|---|---:|---:|---:|---:|---:|
| `baseline` | 185 | 4.1% | 0 | 0 | 0 |
| `interpreter_build` | 194 | 7.3% | 0 | 0 | 0 |
| `off` | 192 | 3.7% | 0 | 0 | 0 |
| `quick` | 156 | 2.0% | 741,091 | 0 | 1,024 |
| `tiered` | 124 | 7.1% | 12,701 | 728,941 | 816 |

For tiered execution, median cumulative Tier 0 compilation took 3,442 µs. Tier 1 took 4,320 µs and promotion including queuing took 4,337 µs. The median run transferred to a safepoint 498,897 times. The remainder of each interrupted call ran in ExecBC.

The full series had 7.1% variation for tiered execution. An independent 11-sample kernel run also exceeded 5% in all three modes. The 2× interpreter target was missed. The 20% optimized throughput improvement and less than 1% disabled regression remain unverified. In a separate paired check of the counted-loop optimization alone, 11 runs of a shorter kernel gave 55 ms with reduction and 58 ms without it, with CV below 2% for each. That comparison only supports retaining the optimization on this kernel.

## Reproduction

Follow the [build instructions](../core-runtime/tiered-jit.md) with LLVM and the host adapter enabled. Set `ZR_TEST_REQUIRE_JIT=1` when running the Rust `tiered_jit` and `execution_budget` integration tests with the built shared binding. For the timing matrix use `python3 tests/benchmarks/run_tiered_jit.py <jit-cli> --baseline <reference-cli> --interpreter-build <current-interpreter-cli> --samples 7`.

This is a focused experimental verification. Native Windows execution, 32-bit targets, other architectures, managed code generation and mid-call tier upgrades remain outside the tested set.
