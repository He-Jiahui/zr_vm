# Standalone VM module for browsers and Node: interpreter, compiler, .zro loader and
# the project API of zr_vm_rust_binding, without the language server or native libraries.
if (NOT TARGET zr_vm_core_static OR NOT TARGET zr_vm_parser_static)
    message(FATAL_ERROR "BUILD_WASM_RUNTIME needs BUILD_STATIC_LIB=ON")
endif ()

# Export every function the binding's header declares, so the two cannot drift apart.
set(zr_binding_header "${CMAKE_SOURCE_DIR}/zr_vm_rust_binding/include/zr_vm_rust_binding.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${zr_binding_header}")
file(STRINGS "${zr_binding_header}" zr_binding_exports REGEX "^ZR_RUST_BINDING_API .*ZrRustBinding_[A-Za-z_]+\\(")
list(TRANSFORM zr_binding_exports REPLACE "^.*(ZrRustBinding_[A-Za-z_]+)\\(.*$" "_\\1")
list(JOIN zr_binding_exports "," zr_binding_exports)

# An engine can link its own C code into the module and export its functions.
set(ZR_WASM_EMBEDDING_SOURCES "" CACHE STRING "C files of an embedding engine to link into the module, separated by semicolons")
set(ZR_WASM_EMBEDDING_EXPORTS "" CACHE STRING "Names of the functions in those files to export, separated by semicolons")
set(zr_embedding_exports "")
foreach (zr_embedding_export IN LISTS ZR_WASM_EMBEDDING_EXPORTS)
    string(APPEND zr_embedding_exports ",_${zr_embedding_export}")
endforeach ()

add_executable(zr_vm_wasm_runtime src/zr_vm_wasm_runtime/wasm_runtime.c ${ZR_WASM_EMBEDDING_SOURCES})
target_include_directories(zr_vm_wasm_runtime PRIVATE
        include
        ${CMAKE_SOURCE_DIR}/zr_vm_common/include)
target_link_libraries(zr_vm_wasm_runtime PRIVATE
        zr_vm_rust_binding_static zr_vm_parser_static zr_vm_lib_system_static
        zr_vm_library_static zr_vm_core_static)
set_target_properties(zr_vm_wasm_runtime PROPERTIES OUTPUT_NAME zr_vm_runtime SUFFIX .js)
# The parser recurses on nested source, so the 64 KiB default stack is too small.
target_link_options(zr_vm_wasm_runtime PRIVATE
        "SHELL:--no-entry"
        "SHELL:-s MODULARIZE=1"
        "SHELL:-s EXPORT_NAME=createZrRuntimeModule"
        "SHELL:-s ENVIRONMENT=web,worker,node"
        "SHELL:-s ALLOW_MEMORY_GROWTH=1"
        # Host functions join the table when a page registers them.
        "SHELL:-s ALLOW_TABLE_GROWTH=1"
        "SHELL:-s STACK_SIZE=4194304"
        "SHELL:-s FORCE_FILESYSTEM=1"
        "SHELL:-s EXPORTED_FUNCTIONS=_malloc,_free,_ZrWasmRuntime_PointerBytes,_ZrWasmRuntime_Compile,_ZrWasmRuntime_RunArtifact,_ZrWasmRuntime_FreeText,${zr_binding_exports}${zr_embedding_exports}"
        "SHELL:-s EXPORTED_RUNTIME_METHODS=ccall,UTF8ToString,FS,HEAPU8,addFunction,removeFunction")

# The reference program comes from an ordinary host build of tests/wasm.
set(ZR_WASM_REFERENCE_EXE "" CACHE FILEPATH "Host-built zr_vm_wasm_runtime_reference for the parity test")
# The Emscripten toolchain sets the emulator to its own Node; the system's may be too old.
set(zr_wasm_node ${CMAKE_CROSSCOMPILING_EMULATOR})
if (NOT zr_wasm_node)
    find_program(ZR_WASM_NODE_EXE node)
    set(zr_wasm_node ${ZR_WASM_NODE_EXE})
endif ()
if (zr_wasm_node)
    add_test(NAME wasm_runtime_project
            COMMAND ${zr_wasm_node} "${CMAKE_SOURCE_DIR}/tests/wasm/wasm_project_test.js"
                    "$<TARGET_FILE:zr_vm_wasm_runtime>")
    set_tests_properties(wasm_runtime_project PROPERTIES TIMEOUT 300)
endif ()
if ("zr_wasm_embedding_probe" IN_LIST ZR_WASM_EMBEDDING_EXPORTS AND zr_wasm_node)
    add_test(NAME wasm_embedding
            COMMAND ${zr_wasm_node} "${CMAKE_SOURCE_DIR}/tests/wasm/embedding_test.js"
                    "$<TARGET_FILE:zr_vm_wasm_runtime>")
    set_tests_properties(wasm_embedding PROPERTIES TIMEOUT 300)
endif ()
if ("${CMAKE_SOURCE_DIR}/tests/wasm/fixtures/cli_host.c" IN_LIST ZR_CLI_HOST_SOURCES
        AND TARGET zr_vm_cli_executable AND zr_wasm_node)
    add_test(NAME wasm_cli
            COMMAND ${zr_wasm_node} "${CMAKE_SOURCE_DIR}/tests/wasm/cli_test.js"
                    "$<TARGET_FILE:zr_vm_cli_executable>" "$<TARGET_FILE:zr_vm_wasm_runtime>")
    set_tests_properties(wasm_cli PROPERTIES TIMEOUT 300)
endif ()
# tests/wasm/browser_binding is a Cargo project; build it for wasm32-unknown-unknown first.
set(ZR_WASM_BROWSER_BINDING "" CACHE FILEPATH "Cargo-built zr_vm_browser_binding_test.wasm for the browser binding test")
if (ZR_WASM_BROWSER_BINDING AND zr_wasm_node)
    add_test(NAME wasm_browser_binding
            COMMAND ${zr_wasm_node} "${CMAKE_SOURCE_DIR}/tests/wasm/browser_binding_test.js"
                    "$<TARGET_FILE:zr_vm_wasm_runtime>" "${ZR_WASM_BROWSER_BINDING}")
    set_tests_properties(wasm_browser_binding PROPERTIES TIMEOUT 300)
endif ()
if (ZR_WASM_REFERENCE_EXE AND zr_wasm_node)
    add_test(NAME wasm_runtime_parity
            COMMAND ${zr_wasm_node} "${CMAKE_SOURCE_DIR}/tests/wasm/wasm_runtime_parity_test.js"
                    "$<TARGET_FILE:zr_vm_wasm_runtime>" "${ZR_WASM_REFERENCE_EXE}")
    set_tests_properties(wasm_runtime_parity PROPERTIES TIMEOUT 300)
endif ()
