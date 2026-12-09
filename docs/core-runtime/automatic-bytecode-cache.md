# Ordinary-run cache contract

An explicit build owns `bin/`; a normal run owns only disposable cache entries. Tier 1 stores interpreter bytecode. Tier 2 stores machine code and is disabled by default; a hit in either cache must never request full AOT or create publication artifacts.

## Identity

A module record is scoped to the absolute project, canonical module path and producer tag (`zr<version>-f<format>-<build-id>-<os>-<arch>-<configuration>`). Names are hints; validate the complete identity and artifact before loading it. Serialize variable-length fields with length prefixes, sort dependency identities by canonical key, and include the fingerprint scheme version. Missing identity evidence means a miss.

| Component | Inputs that invalidate a record |
| --- | --- |
| Source | Hash of the exact source bytes given to the compiler. File timestamps are insufficient. |
| Producer | Full compiler build ID, VM version, bytecode format, architecture, endianness and build configuration. |
| Options | Debug info, typing, memory policy, AOT policy, source roots, module aliases and locked dependency pins. Skip StrictNoGC. |
| Imports | Canonical identity and public interface hash for every dependency; validate against the current dependency before reuse. Include compile-time inputs that can change emitted bytecode. |
| Native providers | Module name and version, plugin and runtime ABI, and public contract hash. |
| Native tier only | C compiler path and version, target triple, AOT ABI, runtime library hash and compilation options. |

Write after a successful compile. Publish `.zro` atomically; if the fingerprint is in a separate record it must identify the exact artifact bytes. Concurrent writers may race, but a reader must treat a mismatched pair as a miss. Corruption, unsupported format and write failures fall back to normal compilation while source exists. A user compile error remains an error. A binary-only deployment cannot recover from a corrupt sole artifact. Do not compile inline code, REPL submissions or unsaved documents into this cache. Language server consumers are read-only.

Prefer `<project>/.zrcache/<tag>/<module-path>.zro`. Mark the root with `.gitignore` (`*`) and `CACHEDIR.TAG`. If the project root is unwritable, key the platform user-cache fallback by absolute project identity. Respect `ZR_VM_CACHE_DIR`, `ZR_VM_NO_CACHE=1` and `--no-cache`. `cache clean` and eviction must touch only owned cache entries. A cache is disposable, not a trust boundary.

## Measurement

Run `python3 scripts/measure_compile_startup.py /absolute/path/to/zr_vm_cli` on the acceptance host. Each sample starts a fresh interpreter with the cache disabled. The denominator starts inside the CLI before argument parsing and ends when the entry compile returns; it excludes OS process launch and execution of the benchmark body. The numerator is wall time inside the outer entry compiler, including nested work, counted once. Imports first compiled during execution are outside both intervals. Store raw samples and medians with the commit, build configuration and host. No speedup is claimed without a measurement.

## CLI implementation

Ordinary managed file and project runs install the Tier 1 compiler callback. The producer ID hashes the actual linked parser, core and project libraries for the build configuration. Each `.zro` has a bounded `.stamp` recording its fingerprint, interface hash, image checksum and import names. A reader checks the checksum of the same bytes it decodes and verifies the embedded module identity. Reusing an importer requires current dependency records or a registered native descriptor. A transitive source change may conservatively invalidate an importer even when its public interface stayed the same. If a dependency has not been cached yet, the importer can be compiled normally until a later run. Compile-time declarations without a reusable input contract bypass publication.

`zr cache clean [project]` removes bytecode and stamps under marked producer directories. The soft size limit is 64 MiB per project cache; a successful writer scans for old entries and discards the oldest first. Unknown files and explicit `bin/` outputs are not cache entries. `ZR_VM_TRACE_PROJECT_STARTUP=1` shows bytecode hits. Native AOT remains explicit.

The native language server can inspect the same cache without publishing, cleaning, or executing anything. The project tree requests `zr/projectModules` with `includeBytecodeMetadata: true` and shows the compiled export count in a module's tooltip. A valid image supplies `compiledExportCount` and `compiledInterfaceHash`; a miss simply omits both fields. The reader checks the producer, source, manifest identity, dependencies, and image, and skips open modules, open project manifests, or open transitive source dependencies. Source navigation and unsaved semantic analysis keep using source text. The browser server does not read the host cache.

## Native cache preference and activation gates

`aotCache` in `.zrp` records `off` (the default), `background` or `eager`. Unknown preferences fall back to off. **All three currently run through the existing execution path.** A preference does not imply `aotMode: "full-aot"`; it never spawns a compiler or loads a native library in this version. Explicit AOT emission and publication are unchanged.

Activation requires the scalar-local correctness work, unsupported-opcode handling, a green interpreter/C/LLVM value-and-tag differential, and a supported product loader. Once those gates pass, `background` may start a detached, low-priority builder after a successful run; `eager` is the explicit request to build before execution. Only a completely published library with the current bytecode fingerprint **plus** compiler path/version, target triple, AOT ABI and runtime-library hash is eligible. The default remains off. The future worker needs a per-key nonblocking lock, atomic publication, and a failure receipt per fingerprint; contention, compiler/loader failure and stale inputs must fall back to bytecode. These worker and loader behaviors are not enabled by this policy change.
