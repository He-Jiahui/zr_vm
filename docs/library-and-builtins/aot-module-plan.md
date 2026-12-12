# Cold module placement for a project host

Use `ZrLibrary_AotRuntime_NewPlannedGlobal(manifestPath, entries, count, error, errorSize)` to start a **fresh** managed project VM. The constructor copies the entries before returning. Call a public module export with `ZrLib_CallModuleExport`; release the global with `ZrLibrary_CommonState_CommonGlobalState_Free`. This is an opt-in named-export API, not a new default for `zr run` or a live replacement mechanism.

`zr --compile project.zrp --emit-aot-c` writes `bin/aot_c/placements.json` under the configured binary root on a successful managed build. `version: 1` records `key`, `placement` and `zroHash` per module. `native-c` means C was emitted and must still be linked for the target. `bytecode-fallback` means the C writer explicitly selected fallback under `aot.unsupported: fallback`. Package only successful builds. The report describes build intent; deleting a C file or dylib does not convert a native row to bytecode.

A successful managed build without `--emit-aot-c` removes the previous placement report, even when an incremental build skips every module. Re-enable `--emit-aot-c` to generate a new report.

A packager maps rows to `SZrModulePlanEntry`:

| Placement | Ship | Required at first import |
|---|---|---|
| `ZR_MODULE_REQUIRE_AOT_C` | `aot_c/lib/zrvm_aot_<sanitized-key>.<platform extension>` | Existing descriptor checks plus a binary input hash matching the plan, even without a loose `.zro`. |
| `ZR_MODULE_REQUIRE_BYTECODE` | `<key>.zro` | Host explicitly chooses interpretation; read and hash the same byte snapshot before initialization. |
| `ZR_MODULE_INTENTIONAL_BYTECODE_FALLBACK` | `<key>.zro` | Same binary-only loader; preserves the distinct compiler/packager decision. |

All rows use the build's 16-digit lowercase `zroHash` (a freshness check, not a signature). This first interface accepts local canonical keys consisting of slash-separated ASCII identifiers. Use resolved keys, not aliases, filenames or external provider specifiers. Existing native filename rules still apply. The plan is closed to unlisted cold imports. It doesn't install project native capabilities, supply metadata for source-only compilation, or change StrictNoGC, legacy all-AOT or interpreter-only projects.

`ZrLibrary_AotRuntime_ModulePlacement(global,key,&requested,&actual)` returns `NONE` before successful initialization, then `AOT_C` or `BINARY` for that key. A cache hit uses the same initialized module. The two directions do not need preloading or a mode switch. Reconfiguration and direct project-entry execution are refused on planned globals; use a new global for a different plan.

The `aot_c_cold_module_plan` CTest links real generated libraries, deploys mutually exclusive artifacts, checks shared state across a diamond and verifies that bad native artifacts cannot be rescued by valid bytecode.
