---
related_code:
  - zr_vm_wasm_runtime/include/zr_vm_wasm_runtime/wasm_runtime.h
  - zr_vm_common/include/zr_vm_common/zr_io_conf.h
  - zr_vm_core/src/zr_vm_core/io/io.c
  - zr_vm_rust_binding/include/zr_vm_rust_binding.h
implementation_files:
  - zr_vm_wasm_runtime/CMakeLists.txt
  - zr_vm_wasm_runtime/src/zr_vm_wasm_runtime/wasm_runtime.c
  - zr_vm_rust_binding/rust/zr_vm_rust_binding_sys/src/web/mod.rs
  - zr_vm_rust_binding/web/zr_vm_browser.js
tests:
  - tests/wasm/test_wasm_runtime.c
  - tests/wasm/wasm_runtime_parity_test.js
  - tests/wasm/wasm_project_test.js
  - tests/wasm/browser_binding_test.js
  - tests/wasm/embedding_test.js
  - tests/wasm/cli_test.js
doc_type: module-detail
---

# WebAssembly runtime

`zr_vm_wasm_runtime` builds the interpreter, the compiler and the `.zro` loader into one module for browsers and Node. It also contains the project API of `zr_vm_rust_binding`. It leaves out the language server, threads, networking and native libraries.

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

## Projects

The module exports every `ZrRustBinding_*` function from [zr_vm_rust_binding.h](../../zr_vm_rust_binding/include/zr_vm_rust_binding.h). Projects are opened by path, and the paths belong to Emscripten's in-memory file system. A page fetches the `.zrp` file and the `.zro` files, writes them there, and opens the project:

```js
runtime.FS.mkdirTree('/game/bin');
runtime.FS.writeFile('/game/game.zrp', projectBytes);
runtime.FS.writeFile('/game/bin/main.zro', mainBytes);
```

Start the session in binary mode; sources aren't needed. Pointers and structures use the module's own memory with wasm32 layouts, and 64-bit integers are `BigInt`. To add a host function, put a JavaScript function in the table with `addFunction` and pass its index as the callback. The `zr.ffi` module imports, but calls to native symbols report that they are unavailable.

## Rust modules in the same page

A Rust program built for `wasm32-unknown-unknown` uses the ordinary `zr_vm_rust_binding` crate. No native library is linked. The low-level crate imports its functions from `./zr_vm_browser.js`, which forwards them to the VM module. Serve [zr_vm_browser.js](../../zr_vm_rust_binding/web/zr_vm_browser.js) next to the program's own script and connect the modules once:

```js
import init from './game.js';
import { connect } from './zr_vm_browser.js';

const rust = await init();
connect(await createZrRuntimeModule(), rust);
```

`browser::write_file` puts project files into the VM's file system from Rust, and `browser::is_connected` tells whether the page has done its part. Strings, structures and results are copied between the two memories on every call; handles aren't. Two things differ from a native build: a Rust allocator for the VM's heap is unsupported, and string visitors see a copy. A panic in a host function aborts the Rust module, because that target has no unwinding.

## C code of an embedding engine

An engine can link its own C layer into the module and use the whole VM API there. Pass absolute paths and the functions to export when you configure:

```sh
-DZR_WASM_EMBEDDING_SOURCES="/engine/native/script_code.c;/engine/native/web_host.c" \
-DZR_WASM_EMBEDDING_EXPORTS="engine_open;engine_call"
```

## The command line under Node

Add `-DBUILD_CLI=ON` to the configuration above to build the command line as a Node program that reads the real disk:

```sh
node build/wasm/bin/zr_vm_cli.js --compile game.zrp
```

Everything it compiles has 32-bit pointers. Commands that start other programs, such as `zr test` and `zr package`, don't work there. It can't load native modules from shared libraries either, so an engine links its own: `-DZR_CLI_HOST_SOURCES="/engine/native/modules.c"` names C files that define `TZrBool ZrCli_RegisterHostModules(SZrGlobalState *global)`. The option works for ordinary builds too.

## Artifacts and pointer width

Compiled frame layouts depend on the pointer width, so a `.zro` runs only on a build with the same width. The header records it, and loading the wrong kind reports `this .zro was compiled for 64-bit pointers` instead of running. Compile scripts for the browser with the command line above, or with this module: `ZrRustBinding_Project_Compile` for a project, `ZrWasmRuntime_Compile` for one file. Lengths in the file are always 64-bit, and existing 64-bit artifacts keep their format.

## Tests

The CTest `wasm_runtime` runs the entry points natively. `wasm_runtime_parity` runs the same scripts in the module under Node and in a native reference program, then compares results, uncaught errors and behaviour across garbage collections. `wasm_runtime_project` compiles a project with two modules and a host function, then runs only its compiled files in a fresh module. `wasm_browser_binding` runs the Rust crate `tests/wasm/browser_binding` against the module and prints the cost of one host call. Build it with `cargo build --release --target wasm32-unknown-unknown` and set `ZR_WASM_BROWSER_BINDING` to the `.wasm` file to register it. `wasm_embedding` runs when `ZR_WASM_EMBEDDING_SOURCES` is `tests/wasm/fixtures/embedding.c` and `ZR_WASM_EMBEDDING_EXPORTS` is `zr_wasm_embedding_probe`. `wasm_cli` runs when the command line is built with `ZR_CLI_HOST_SOURCES` set to `tests/wasm/fixtures/cli_host.c`. For the parity test, set `ZR_WASM_REFERENCE_EXE` to a host-built `zr_vm_wasm_runtime_reference` to register it.
