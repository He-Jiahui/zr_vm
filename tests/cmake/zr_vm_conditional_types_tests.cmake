# Types of conditional expressions.
zr_vm_add_unity_test_target(zr_vm_conditional_types_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_conditional_types.c)
zr_vm_link_parser_core_plus_library(zr_vm_conditional_types_test)
add_test(NAME conditional_types COMMAND $<TARGET_FILE:zr_vm_conditional_types_test>)
set_tests_properties(conditional_types PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
