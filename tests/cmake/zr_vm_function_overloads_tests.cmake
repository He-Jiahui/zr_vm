# Several functions of one scope with the same name.
zr_vm_add_unity_test_target(zr_vm_function_overloads_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_function_overloads.c)
zr_vm_link_parser_core_plus_library(zr_vm_function_overloads_test)
add_test(NAME function_overloads COMMAND $<TARGET_FILE:zr_vm_function_overloads_test>)
set_tests_properties(function_overloads PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
