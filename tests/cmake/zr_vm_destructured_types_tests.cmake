# Types of the variables of a destructuring pattern.
zr_vm_add_unity_test_target(zr_vm_destructured_types_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_destructured_types.c)
zr_vm_link_parser_core_plus_library(zr_vm_destructured_types_test)
add_test(NAME destructured_types COMMAND $<TARGET_FILE:zr_vm_destructured_types_test>)
set_tests_properties(destructured_types PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
