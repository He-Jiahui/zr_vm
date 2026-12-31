# Values of enum members and their conversions.
zr_vm_add_unity_test_target(zr_vm_enum_values_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_enum_values.c)
zr_vm_link_parser_core_plus_library(zr_vm_enum_values_test)
add_test(NAME enum_values COMMAND $<TARGET_FILE:zr_vm_enum_values_test>)
set_tests_properties(enum_values PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
