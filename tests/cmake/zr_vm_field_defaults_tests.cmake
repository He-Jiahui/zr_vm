# Initial values of struct and base class fields.
zr_vm_add_unity_test_target(zr_vm_field_defaults_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_field_defaults.c)
zr_vm_link_parser_core_plus_library(zr_vm_field_defaults_test)
add_test(NAME field_defaults COMMAND $<TARGET_FILE:zr_vm_field_defaults_test>)
set_tests_properties(field_defaults PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
