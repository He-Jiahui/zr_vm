# Host build of the browser runtime driver: proves the driver natively and
# provides the reference program for tests/wasm/wasm_runtime_parity_test.js.
if (TARGET zr_vm_parser_shared OR TARGET zr_vm_parser_static)
    set(zr_wasm_runtime_source
            ${CMAKE_SOURCE_DIR}/zr_vm_wasm_runtime/src/zr_vm_wasm_runtime/wasm_runtime.c)
    zr_vm_add_unity_test_target(zr_vm_wasm_runtime_test
            ${CMAKE_SOURCE_DIR}/tests/wasm/test_wasm_runtime.c ${zr_wasm_runtime_source})
    zr_vm_add_support_target(zr_vm_wasm_runtime_reference
            ${CMAKE_SOURCE_DIR}/tests/wasm/wasm_runtime_reference.c ${zr_wasm_runtime_source})
    foreach (target zr_vm_wasm_runtime_test zr_vm_wasm_runtime_reference)
        target_include_directories(${target} PRIVATE ${CMAKE_SOURCE_DIR}/zr_vm_wasm_runtime/include)
        zr_vm_link_parser_core(${target})
    endforeach ()
    add_test(NAME wasm_runtime COMMAND zr_vm_wasm_runtime_test)
    set_tests_properties(wasm_runtime PROPERTIES TIMEOUT 120)
endif ()
