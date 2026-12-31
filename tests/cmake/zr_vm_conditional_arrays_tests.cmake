# Array literals in the branches of conditional expressions.
zr_vm_add_unity_test_target(zr_vm_conditional_arrays_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_conditional_arrays.c)
zr_vm_link_parser_core_plus_library(zr_vm_conditional_arrays_test)
add_test(NAME conditional_arrays COMMAND $<TARGET_FILE:zr_vm_conditional_arrays_test>)
set_tests_properties(conditional_arrays PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
