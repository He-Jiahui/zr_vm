# Runtime, parser, AOT and CLI boundary regressions.
if (TARGET zr_vm_core_shared OR TARGET zr_vm_core_static)
    zr_vm_add_unity_test_target(zr_vm_execution_integer_boundaries_test
        ${CMAKE_SOURCE_DIR}/tests/core/test_execution_integer_boundaries.c)
    target_include_directories(zr_vm_execution_integer_boundaries_test PRIVATE ${CMAKE_SOURCE_DIR})
    zr_vm_link_core(zr_vm_execution_integer_boundaries_test)
    add_test(NAME execution_integer_boundaries COMMAND zr_vm_execution_integer_boundaries_test)
    zr_vm_add_unity_test_target(zr_vm_typed_opcode_operands_test
        ${CMAKE_SOURCE_DIR}/tests/core/test_typed_opcode_operands.c)
    target_include_directories(zr_vm_typed_opcode_operands_test PRIVATE ${CMAKE_SOURCE_DIR})
    zr_vm_link_core(zr_vm_typed_opcode_operands_test)
    add_test(NAME typed_opcode_operands COMMAND zr_vm_typed_opcode_operands_test)
    set_tests_properties(typed_opcode_operands PROPERTIES TIMEOUT 30)
endif()

if ((TARGET zr_vm_parser_shared OR TARGET zr_vm_parser_static) AND UNIX AND NOT APPLE)
    zr_vm_add_unity_test_target(zr_vm_aot_integer_boundaries_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_aot_integer_boundaries.c)
    target_include_directories(zr_vm_aot_integer_boundaries_test PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    target_compile_definitions(zr_vm_aot_integer_boundaries_test PRIVATE
        ZR_VM_TESTS_C_COMPILER="${CMAKE_C_COMPILER}"
        ZR_VM_TESTS_C_FLAGS="${CMAKE_C_FLAGS}"
        ZR_VM_TESTS_REPO_ROOT="${ZR_VM_TESTS_REPO_ROOT_NORMALIZED}"
        ZR_VM_TESTS_BUILD_LIB_DIR="${ZR_VM_TESTS_BUILD_LIB_DIR_NORMALIZED}")
    zr_vm_link_parser_core_plus_library(zr_vm_aot_integer_boundaries_test)
    target_link_libraries(zr_vm_aot_integer_boundaries_test PRIVATE dl)
    add_test(NAME aot_integer_boundaries COMMAND zr_vm_aot_integer_boundaries_test)
    set_tests_properties(aot_integer_boundaries PROPERTIES TIMEOUT 1800)
endif()

if (TARGET zr_vm_parser_shared OR TARGET zr_vm_parser_static)
    zr_vm_add_unity_test_target(zr_vm_gradual_comparisons_test
        ${CMAKE_SOURCE_DIR}/tests/library/test_gradual_comparisons.c)
    target_include_directories(zr_vm_gradual_comparisons_test PRIVATE ${CMAKE_SOURCE_DIR})
    zr_vm_link_parser_core_plus_library(zr_vm_gradual_comparisons_test)
    add_test(NAME gradual_aot_comparisons COMMAND zr_vm_gradual_comparisons_test)
    set_tests_properties(gradual_aot_comparisons PROPERTIES LABELS "aot" TIMEOUT 30)
    zr_vm_add_unity_test_target(zr_vm_binary_loader_rejection_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_binary_loader_rejection.c)
    target_include_directories(zr_vm_binary_loader_rejection_test PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    zr_vm_link_parser_core(zr_vm_binary_loader_rejection_test)
    add_test(NAME binary_loader_rejection COMMAND zr_vm_binary_loader_rejection_test)
    set_tests_properties(binary_loader_rejection PROPERTIES TIMEOUT 60)
    zr_vm_add_unity_test_target(zr_vm_parser_nesting_limit_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_parser_nesting_limit.c)
    target_include_directories(zr_vm_parser_nesting_limit_test PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    zr_vm_link_parser_core(zr_vm_parser_nesting_limit_test)
    add_test(NAME parser_nesting_limit COMMAND zr_vm_parser_nesting_limit_test)
    set_tests_properties(parser_nesting_limit PROPERTIES TIMEOUT 30)
    zr_vm_add_unity_test_target(zr_vm_flat_expression_compile_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_flat_expression_compile.c)
    target_include_directories(zr_vm_flat_expression_compile_test PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    zr_vm_link_parser_core(zr_vm_flat_expression_compile_test)
    add_test(NAME flat_expression_compile COMMAND zr_vm_flat_expression_compile_test)
    set_tests_properties(flat_expression_compile PROPERTIES TIMEOUT 20)
    zr_vm_add_unity_test_target(zr_vm_compiled_function_lifetime_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_compiled_function_lifetime.c)
    target_include_directories(zr_vm_compiled_function_lifetime_test PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    zr_vm_link_parser_core(zr_vm_compiled_function_lifetime_test)
    add_test(NAME compiled_function_lifetime COMMAND zr_vm_compiled_function_lifetime_test)
    set_tests_properties(compiled_function_lifetime PROPERTIES TIMEOUT 20)
endif()

# /dev/full 让 .zro/.zri/.zrs writer 遇到真实的 ENOSPC 刷新失败；该设备只在 Linux 上有。
if ((TARGET zr_vm_parser_shared OR TARGET zr_vm_parser_static) AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    zr_vm_add_unity_test_target(zr_vm_writer_output_failure_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_writer_output_failure.c)
    target_include_directories(zr_vm_writer_output_failure_test PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    zr_vm_link_parser_core(zr_vm_writer_output_failure_test)
    add_test(NAME writer_output_failure COMMAND zr_vm_writer_output_failure_test)
    set_tests_properties(writer_output_failure PROPERTIES TIMEOUT 300)
endif()

if(TARGET zr_vm_cli_executable)
    foreach(case misdispatch nullarg literal mutation nested_function)
        foreach(typing gradual strict)
            foreach(mode interp binary)
                set(test_name imported_calls_${case}_${typing}_${mode})
                add_test(NAME ${test_name} COMMAND ${CMAKE_COMMAND}
                    "-DCLI_EXE=$<TARGET_FILE:zr_vm_cli_executable>"
                    "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/projects/imported_calls/${case}"
                    "-DTEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/${test_name}"
                    "-DCASE=${case}" "-DTYPING=${typing}" "-DEXECUTION_MODE=${mode}"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_imported_calls.cmake")
                set_tests_properties(${test_name} PROPERTIES TIMEOUT 120)
            endforeach()
        endforeach()
    endforeach()

    foreach(case cast_call literal member_call number_compare nested resize)
        foreach(mode interp binary)
            add_test(NAME gradual_${case}_${mode} COMMAND ${CMAKE_COMMAND}
                "-DCLI_EXE=$<TARGET_FILE:zr_vm_cli_executable>"
                "-DSOURCE_FILE=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/parser/gradual/${case}.zr"
                "-DTEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/gradual_${case}_${mode}"
                "-DEXECUTION_MODE=${mode}" "-DEXPECTED_RESULT=PASS:${case}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_inline_struct_regression.cmake")
            set_tests_properties(gradual_${case}_${mode} PROPERTIES TIMEOUT 90)
        endforeach()
    endforeach()

    add_test(NAME project_typing_contract COMMAND ${CMAKE_COMMAND} "-DCLI_EXE=$<TARGET_FILE:zr_vm_cli_executable>"
             "-DTEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_project_typing.cmake")
    set_tests_properties(project_typing_contract PROPERTIES FIXTURES_SETUP typing_contract)
    add_test(NAME arithmetic_exception_handlers
            COMMAND ${CMAKE_COMMAND} "-DCLI_EXE=$<TARGET_FILE:zr_vm_cli_executable>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_arithmetic_handlers.cmake")
    add_test(NAME text_provider COMMAND ${CMAKE_COMMAND} "-DCLI_EXE=$<TARGET_FILE:zr_vm_cli_executable>" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_text_provider.cmake")
    set_tests_properties(text_provider PROPERTIES FIXTURES_SETUP text_provider_fixture)
    add_test(NAME collection_algorithms COMMAND ${CMAKE_COMMAND} "-DCLI_EXE=$<TARGET_FILE:zr_vm_cli_executable>" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_collection_algorithms.cmake")
    set_tests_properties(collection_algorithms PROPERTIES FIXTURES_SETUP collection_algorithms_fixture)
    add_test(NAME data_providers COMMAND ${CMAKE_COMMAND} "-DCLI_EXE=$<TARGET_FILE:zr_vm_cli_executable>" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_data_providers.cmake")
    set_tests_properties(data_providers PROPERTIES FIXTURES_SETUP data_providers_fixture)
    add_test(NAME native_lambda_loops
            COMMAND ${CMAKE_COMMAND} "-DCLI_EXE=$<TARGET_FILE:zr_vm_cli_executable>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_native_lambda_loops.cmake")
    set_tests_properties(native_lambda_loops PROPERTIES TIMEOUT 60)
    add_test(NAME runnable_tour COMMAND ${CMAKE_COMMAND} "-DCLI_EXE=$<TARGET_FILE:zr_vm_cli_executable>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_tour.cmake")
    set_tests_properties(runnable_tour PROPERTIES FIXTURES_SETUP zr_script_onboarding TIMEOUT 250)
    if(ZR_VM_BENCHMARK_PYTHON_EXECUTABLE)
        add_test(NAME cli_package_lock_restore COMMAND "${ZR_VM_BENCHMARK_PYTHON_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_package_workflow.py")
    endif()
    add_test(NAME cli_package_workflow COMMAND ${CMAKE_COMMAND} "-DCLI_EXE=$<TARGET_FILE:zr_vm_cli_executable>"
            "-DTEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_package_workflow.cmake")
    set_tests_properties(cli_package_workflow PROPERTIES FIXTURES_SETUP cli_packages)
    add_test(NAME cli_script_entry COMMAND ${CMAKE_COMMAND} "-DCLI_EXE=$<TARGET_FILE:zr_vm_cli_executable>"
            "-DTEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_script_entry.cmake")
    set_tests_properties(cli_script_entry PROPERTIES FIXTURES_SETUP zr_script_onboarding)
    add_test(NAME cli_automatic_cache
            COMMAND ${CMAKE_COMMAND} "-DCLI_EXE=$<TARGET_FILE:zr_vm_cli_executable>"
            "-DTEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_automatic_cache.cmake")
    add_test(NAME cli_source_verbs
            COMMAND ${CMAKE_COMMAND} "-DCLI_EXE=$<TARGET_FILE:zr_vm_cli_executable>"
            "-DTEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_source_verbs.cmake")
    add_test(NAME cli_implicit_project
            COMMAND ${CMAKE_COMMAND} "-DCLI_EXE=$<TARGET_FILE:zr_vm_cli_executable>"
            "-DTEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_implicit_project.cmake")
    add_test(NAME cli_binary_freshness
            COMMAND ${CMAKE_COMMAND} "-DCLI_EXE=$<TARGET_FILE:zr_vm_cli_executable>"
            "-DTEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_binary_freshness.cmake")
    set_tests_properties(cli_binary_freshness PROPERTIES TIMEOUT 120)
    add_test(NAME compiler_constructor_prototype_growth
            COMMAND ${CMAKE_COMMAND}
            "-DCLI_EXE=$<TARGET_FILE:zr_vm_cli_executable>"
            "-DSOURCE_FILE=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/parser/constructor_prototype_growth.zr"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_constructor_prototype_growth.cmake")
    set_tests_properties(compiler_constructor_prototype_growth PROPERTIES TIMEOUT 40)
    add_test(NAME runtime_array_bounds
            COMMAND ${CMAKE_COMMAND} "-DCLI_EXE=$<TARGET_FILE:zr_vm_cli_executable>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_array_bounds.cmake")
    set_tests_properties(runtime_array_bounds PROPERTIES TIMEOUT 90)
endif()
