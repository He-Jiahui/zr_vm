# An array literal is checked and converted element by element.
zr_vm_add_unity_test_target(zr_vm_array_literal_types_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_array_literal_types.c)
zr_vm_link_parser_core_plus_library(zr_vm_array_literal_types_test)
add_test(NAME array_literal_types COMMAND $<TARGET_FILE:zr_vm_array_literal_types_test>)
set_tests_properties(array_literal_types PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
