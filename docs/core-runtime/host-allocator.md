# Embedding a managed project with a host allocator

Use `ZrLibrary_CommonState_CommonGlobalState_NewWithAllocator(path, allocate, context)` when creating a managed project global. Pass a null callback to use the built-in allocator. Existing constructors retain their behavior. The callback receives the context, previous pointer and size, requested size, and allocation category. A zero size releases the old block. A failed nonzero resize must leave the old block valid. Supply storage aligned for any VM type. Collector and worker threads may call concurrently.

Rust C ABI callers can pass `ZrRustBindingRuntimeOptionsEx` to `ZrRustBinding_Runtime_NewBareEx` or `ZrRustBinding_Runtime_NewStandardEx`. Initialize `structSize` to `sizeof(options)` and zero unused fields. The existing options and constructors keep their ABI. In Rust, `RuntimeBuilder::with_allocator` is unsafe: neither the callback nor its context may expire while any execution, session or returned value can still own a global. The callback must never unwind. The managed scan, per-module compiler, and run/session use the same callback. Binding handles, standalone manifest I/O, operations without a supplied runtime, and StrictNoGC have separate allocation lifetimes. This API does not put a cap on process RSS.

## Test failure handling

`core_gc_fail_after_init`, `core_gc_fail_after_gc`, and `core_gc_fail_after_minor` measure a successful workload and then repeat it in isolated processes. After the selected allocation number all subsequent nonzero requests fail until cleanup. Each process must return cleanly and release every allocation the hook sees. The `gc` workload includes allocations leading up to a full collection; `minor` builds and roots a live object first, then enables denial only during the collection step. A denied rewrite-list allocation must preserve the root through the fallback heap walk. The initial CI window covers the first 32 cutoffs per phase under the existing GC sanitizer job. To exercise every measured cutoff on a sanitizer build:

```sh
python3 tests/cmake/run_gc_fail_after.py build/bin/zr_vm_gc_fail_after init
python3 tests/cmake/run_gc_fail_after.py build/bin/zr_vm_gc_fail_after gc
python3 tests/cmake/run_gc_fail_after.py build/bin/zr_vm_gc_fail_after minor
```

The Rust `host_allocator` test denies compilation and execution, retries each, and reads a returned VM string after dropping the runtime. It checks that dropping the last value frees the remaining host blocks.
