---
related_code:
  - zr_vm_wasm_runtime/include/zr_vm_wasm_runtime/wasm_runtime.h
  - zr_vm_common/include/zr_vm_common/zr_io_conf.h
  - zr_vm_core/src/zr_vm_core/io/io.c
implementation_files:
  - zr_vm_wasm_runtime/CMakeLists.txt
  - zr_vm_wasm_runtime/src/zr_vm_wasm_runtime/wasm_runtime.c
tests:
  - tests/wasm/test_wasm_runtime.c
  - tests/wasm/wasm_runtime_parity_test.js
doc_type: module-detail
---

# WebAssembly runtime

`zr_vm_wasm_runtime` builds the interpreter, the compiler and the `.zro` loader into one module for browsers and Node. It leaves out the language server, project files, threads, networking and native libraries.

## Build

Use an Emscripten toolchain with wasm exception support in the target browser, because errors unwind through wasm `longjmp`.

```sh
emcmake cmake -S . -B build/wasm -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_WASM_RUNTIME=ON -DBUILD_STATIC_LIB=ON -DBUILD_SHARED_LIB=OFF \
  -DBUILD_LANGUAGE_SERVER=OFF -DBUILD_RUST_BINDING=OFF -DBUILD_TESTS=OFF -DBUILD_CLI=OFF \
  -DBUILD_NETWORK_LIB=OFF -DBUILD_DEBUG_LIB=OFF -DBUILD_THREAD_LIB=OFF
cmake --build build/wasm --target zr_vm_wasm_runtime
```

The outputs are `zr_vm_runtime.js` and `zr_vm_runtime.wasm`. The script exports `createZrRuntimeModule`; [wasm_runtime.h](../../zr_vm_wasm_runtime/include/zr_vm_wasm_runtime/wasm_runtime.h) describes the functions and the JSON result.

## Artifacts and pointer width

Compiled frame layouts depend on the pointer width, so a `.zro` runs only on a build with the same width. The header records it, and loading the wrong kind reports `this .zro was compiled for 64-bit pointers` instead of running. Compile scripts for the browser with `ZrWasmRuntime_Compile` from this module. Lengths in the file are always 64-bit, and existing 64-bit artifacts keep their format.

## Tests

The CTest `wasm_runtime` runs the entry points natively. `wasm_runtime_parity` runs the same scripts in the module under Node and in a native reference program, then compares results, uncaught errors and behaviour across garbage collections. Set `ZR_WASM_REFERENCE_EXE` to a host-built `zr_vm_wasm_runtime_reference` to register it.
