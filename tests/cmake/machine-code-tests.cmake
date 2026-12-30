# In-tree machine code: the shared encoder layer, the AOTIR lowering, and whole
# programs through the native object writer.

if (NOT TARGET zr_vm_machine_code_test)
    foreach (_zr_machine_test IN ITEMS machine_code aot_ir_machine_code)
        add_executable(zr_vm_${_zr_machine_test}_test
                ${CMAKE_SOURCE_DIR}/tests/core/test_${_zr_machine_test}.c)
        zr_vm_apply_common_test_settings(zr_vm_${_zr_machine_test}_test)
        target_include_directories(zr_vm_${_zr_machine_test}_test PRIVATE
                ${CMAKE_SOURCE_DIR}/tests
                ${CMAKE_SOURCE_DIR}/zr_vm_core/include
                ${CMAKE_SOURCE_DIR}/zr_vm_common/include)
        target_compile_definitions(zr_vm_${_zr_machine_test}_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        zr_vm_link_core(zr_vm_${_zr_machine_test}_test)
        add_test(NAME ${_zr_machine_test} COMMAND zr_vm_${_zr_machine_test}_test)
        set_tests_properties(${_zr_machine_test} PROPERTIES TIMEOUT 300)
    endforeach ()

    zr_vm_add_support_target(zr_vm_aot_native_module_test
            ${CMAKE_SOURCE_DIR}/tests/parser/test_aot_native_module.c)
    target_include_directories(zr_vm_aot_native_module_test PRIVATE
            ${CMAKE_SOURCE_DIR}/tests
            ${CMAKE_SOURCE_DIR}/zr_vm_parser/include
            ${CMAKE_SOURCE_DIR}/zr_vm_core/include
            ${CMAKE_SOURCE_DIR}/zr_vm_library/include)
    target_compile_definitions(zr_vm_aot_native_module_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    zr_vm_link_parser_core_plus_library(zr_vm_aot_native_module_test)
    if (UNIX AND NOT APPLE)
        target_link_libraries(zr_vm_aot_native_module_test PRIVATE dl)
    endif ()
    add_test(NAME aot_native_module_targets COMMAND zr_vm_aot_native_module_test)
    set_tests_properties(aot_native_module_targets PROPERTIES TIMEOUT 300)

    # A cross build can run its programs only through an emulator, such as qemu-aarch64.
    set(_zr_native_programs_run ON)
    set(_zr_native_emulator)
    if (CMAKE_CROSSCOMPILING)
        set(_zr_native_emulator ${CMAKE_CROSSCOMPILING_EMULATOR})
        if (NOT UNIX OR EMSCRIPTEN OR NOT _zr_native_emulator)
            set(_zr_native_programs_run OFF)
        endif ()
        list(TRANSFORM _zr_native_emulator PREPEND "--emulator=")
    endif ()

    # The object goes through the host linker only, so this also covers Windows.
    # Module and host must share one copy of the runtime, hence the shared build.
    if (BUILD_SHARED_LIB AND _zr_native_programs_run)
        set(_zr_native_project "${CMAKE_CURRENT_BINARY_DIR}/aot_native_project/$<CONFIG>")
        set(_zr_native_object "${CMAKE_CURRENT_BINARY_DIR}/aot_native_project/main.obj")
        add_custom_command(OUTPUT "${_zr_native_object}"
                COMMAND zr_vm_aot_native_module_test emit "${_zr_native_project}"
                COMMAND ${CMAKE_COMMAND} -E copy "${_zr_native_project}/obj/main.obj" "${_zr_native_object}"
                DEPENDS zr_vm_aot_native_module_test
                VERBATIM)
        set_source_files_properties("${_zr_native_object}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
        add_library(zr_vm_aot_native_module SHARED "${_zr_native_object}")
        set_target_properties(zr_vm_aot_native_module PROPERTIES
                LINKER_LANGUAGE C
                PREFIX ""
                OUTPUT_NAME zrvm_aot_main
                DEBUG_POSTFIX ""
                LIBRARY_OUTPUT_DIRECTORY "${_zr_native_project}/bin/aot_native/lib"
                RUNTIME_OUTPUT_DIRECTORY "${_zr_native_project}/bin/aot_native/lib"
                ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/aot_native_project/implib")
        target_link_libraries(zr_vm_aot_native_module PRIVATE zr_vm_library_shared zr_vm_core_shared)
        if (MSVC)
            # The object names no C runtime library, so there is no DLL startup code to call.
            target_link_options(zr_vm_aot_native_module PRIVATE /NOENTRY)
        endif ()
        add_test(NAME aot_native_module_run
                COMMAND zr_vm_aot_native_module_test run "${_zr_native_project}")
        set_tests_properties(aot_native_module_run PROPERTIES TIMEOUT 300)
    endif ()

    # Runs a project natively or interpreted, for tests/benchmarks/run_native_aot_probes.py.
    zr_vm_add_support_target(zr_vm_aot_project_runner
            ${CMAKE_SOURCE_DIR}/tests/benchmarks/aot_runner/project_runner.c)
    target_include_directories(zr_vm_aot_project_runner PRIVATE
            ${CMAKE_SOURCE_DIR}/zr_vm_parser/include
            ${CMAKE_SOURCE_DIR}/zr_vm_core/include
            ${CMAKE_SOURCE_DIR}/zr_vm_library/include
            ${CMAKE_SOURCE_DIR}/zr_vm_lib_math/include
            ${CMAKE_SOURCE_DIR}/zr_vm_lib_system/include
            ${CMAKE_SOURCE_DIR}/zr_vm_lib_container/include)
    target_compile_definitions(zr_vm_aot_project_runner PRIVATE _CRT_SECURE_NO_WARNINGS)
    zr_vm_link_parser_core_plus_library(zr_vm_aot_project_runner)
    if (MSVC)
        # The same stack as the command line program.
        target_link_options(zr_vm_aot_project_runner PRIVATE /STACK:8388608)
    endif ()
    # The native module and its host must share one copy of the runtime.
    if (TARGET zr_vm_cli_executable AND ZR_VM_BENCHMARK_PYTHON_EXECUTABLE AND
            BUILD_SHARED_LIB AND _zr_native_programs_run)
        if (MSVC)
            set(_zr_native_linker "${CMAKE_LINKER}")
        else ()
            set(_zr_native_linker "${CMAKE_C_COMPILER}")
        endif ()
        add_test(NAME aot_native_probes
            COMMAND ${ZR_VM_BENCHMARK_PYTHON_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/benchmarks/run_native_aot_probes.py
                --cli $<TARGET_FILE:zr_vm_cli_executable>
                --runner $<TARGET_FILE:zr_vm_aot_project_runner>
                --runtime-library $<TARGET_LINKER_FILE:zr_vm_library_shared>
                --runtime-library $<TARGET_LINKER_FILE:zr_vm_core_shared>
                --linker "${_zr_native_linker}"
                ${_zr_native_emulator}
                --work-dir ${CMAKE_BINARY_DIR}/tests_generated/aot_native_probes
                --repeat 1 --smoke)
        # The interpreter runs of a Debug build take most of the time.
        set_tests_properties(aot_native_probes PROPERTIES TIMEOUT 3000 LABELS "aot;benchmark")
        # The same programs through the LLVM text, where clang can build it.
        find_program(ZR_VM_LLVM_TEXT_CLANG NAMES clang)
        if (UNIX AND ZR_VM_LLVM_TEXT_CLANG AND NOT CMAKE_CROSSCOMPILING)
            add_test(NAME aot_llvm_probes
                COMMAND ${ZR_VM_BENCHMARK_PYTHON_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/benchmarks/run_native_aot_probes.py
                    --cli $<TARGET_FILE:zr_vm_cli_executable>
                    --runner $<TARGET_FILE:zr_vm_aot_project_runner>
                    --runtime-library $<TARGET_LINKER_FILE:zr_vm_library_shared>
                    --runtime-library $<TARGET_LINKER_FILE:zr_vm_core_shared>
                    --llvm-compiler "${ZR_VM_LLVM_TEXT_CLANG}"
                    --work-dir ${CMAKE_BINARY_DIR}/tests_generated/aot_llvm_probes
                    --repeat 1 --smoke)
            set_tests_properties(aot_llvm_probes PROPERTIES TIMEOUT 3000 LABELS "aot;benchmark")
        endif ()
    endif ()

    # Every LLVM case of the shared-library suite again, through the native writer.
    if (UNIX)
        zr_vm_add_unity_test_target(zr_vm_aot_native_shared_library_test
                ${CMAKE_SOURCE_DIR}/tests/parser/test_aot_receiver_guard_shared_library.c)
        target_include_directories(zr_vm_aot_native_shared_library_test PRIVATE
                ${CMAKE_SOURCE_DIR}/tests
                ${CMAKE_SOURCE_DIR}/zr_vm_parser/include
                ${CMAKE_SOURCE_DIR}/zr_vm_core/include
                ${CMAKE_SOURCE_DIR}/zr_vm_library/include)
        target_compile_definitions(zr_vm_aot_native_shared_library_test PRIVATE
                ZR_VM_TESTS_AOT_NATIVE=1
                ZR_VM_TESTS_C_COMPILER="${CMAKE_C_COMPILER}"
                ZR_VM_TESTS_REPO_ROOT="${ZR_VM_TESTS_REPO_ROOT_NORMALIZED}"
                ZR_VM_TESTS_BUILD_LIB_DIR="${ZR_VM_TESTS_BUILD_LIB_DIR_NORMALIZED}")
        zr_vm_link_parser_core_plus_library(zr_vm_aot_native_shared_library_test)
        if (NOT APPLE)
            target_link_libraries(zr_vm_aot_native_shared_library_test PRIVATE dl)
        endif ()
        add_test(NAME aot_native_shared_library COMMAND zr_vm_aot_native_shared_library_test)
        set_tests_properties(aot_native_shared_library PROPERTIES TIMEOUT 900)
    endif ()
endif ()
