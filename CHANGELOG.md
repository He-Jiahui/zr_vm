# Changelog

## Unreleased — preview

The runtime and CLI use SemVer. No `0.1.0` release is implied by this file. Until the S1 correctness gates pass, release candidates remain `0.0.x` previews. The language revision, manifest schema, bytecode format and native ABI are independent of the CLI version.

### Recent merged changes

Generated with `python3 scripts/update_changelog.py 005649d5 86653d03`. At release time regenerate the section from the previous release through the candidate commit and review it for migration notes.

- #54: fix(lsp): publish canonical references for loop conditions
- #55: fix(parser): retain actual arguments in native member-call facts
- #53: fix(lsp): use reference-local half-open hover ranges
- #73: test(gc): GC-U1 register focused GC-domain suites in CTest and PR CI
- #68: ci: PERF-G1 gate the interpreter deep-allocation ratio
- #66: ci: JIT-U2 add optional-host-jit job to PR validation
- #103: fix(artifact): count-mismatch diagnostic reports the counts that differ (DB-13)
- #102: fix(network): wait with poll() on POSIX so high descriptors stay in bounds (DB-12)
- #101: fix(network): closed UDP socket send raises a bounded error, not stack garbage (DB-11)
- #100: fix(network): send and receive payloads by byte length, keeping embedded NULs (DB-10)
- #99: fix(network): deliver zero-length UDP datagrams instead of reporting a timeout (DB-9)
- #98: fix(system): POSIX sleepMilliseconds retries nanosleep on EINTR (DB-8)
- #97: fix(system): gc.collect matches the whole kind string, not a C prefix (DB-7)
- #96: test(library)+docs(system): cover copy/move into own subtree; mark fs data-loss notes fixed (DB-6)
- #95: fix(core): ToDebugString no longer writes past its fixed buffer (DB-5, stacked on #94)
- #94: test(build): make six static-only test targets compile again (DB-4)
- #93: LSP perf: solve reaching definitions per CFG root over its own symbols (definition 6-10x faster)
- #92: tests: align the LSP save smoke with disk refreshes that keep the client version
- #91: fix(library): call-binding resolve status no longer depends on the optional diagnostic (DB-3)
- #90: tests: fix two stale expectations in the LSP stdio smoke
- #89: LSP perf: cache reaching-definition resolution across repeated definition requests
- #88: fix(container): compare Pair numeric components by exact value (DB-2)
- #87: LSP: fix hang from dangling currentTypePrototypeInfo when typePrototypes grows
- #77: docs(aot): RFC AOT-EH-A1 catchable AOT arithmetic faults (plan only)
- #86: fix(math): keep vector/complex/quaternion norms finite when the sum of squares overflows (DB-1)
- #85: LSP perf: limit definite-assignment transfer to facts inside the CFG root (-60% diagnostics)
- #71: docs(jit): JIT-R1 non-authorizing provider pre-gate RFC
- #80: LSP: no inlay hints while the document uses a fallback AST (LSP-U4 inlay half)
- #69: docs(bindings): BR-R1 compile-time host bridge RFC (decided)
- #84: LSP perf: line index for semantic-token UTF-16 positions (-52% semanticTokens/full; stacked on #81)
- #81: LSP: text-only semantic tokens while the document uses a fallback AST (LSP-U4 token half, stacked on #75)
- #75: fix(lsp): semantic tokens prefer resolved symbols over contextual keywords and shadowed import aliases (LSP-U3)
- #74: AOT C-U1: lower fused signed load/const ops in LLVM; checked DivSignedConst; faulting-PC flags
- #72: fix(lsp): formatter keeps template and block-comment interior lines verbatim (LSP-U1)
- #67: fix(parser): native 'function' parameter accepts typed script callbacks (CT-1)
- #65: docs(aot): GC-D2 refresh zr_vm_aot archive README and test-order note
- #64: docs(bindings): embedding host contract inventory (BR-D1)
- #82: fix(jit): Compile target mismatch reports the field that differs (JIT-U1b, stacked on #61)
- #63: docs(jit): JIT-D1 align JIT docs with ABI 18 and implemented-subset status
- #62: docs(gc): GC-D1 align Syntax 04 M4 / AOT-05 baseline docs and add R2-M2 single-owner fast path
- #61: fix(jit): report mismatched queryTarget field with full 64-bit values (JIT-U1)
- #83: Add a source-only StrictNoGC project lint command
- #78: Add ownership-first StrictNoGC mode
- #60: fix(aot): keep native callables out of the AOT function-table lookup (E-U1)
- #59: fix(aot): admit native-provider DIRECT MODULE call-binding rows (D-U1)
