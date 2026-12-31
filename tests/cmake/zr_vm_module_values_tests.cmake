# Functions and constants of the module in constructors, properties, operators and struct methods.
zr_vm_add_unity_test_target(zr_vm_module_values_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_module_values.c)
zr_vm_link_parser_core_plus_library(zr_vm_module_values_test)
add_test(NAME module_values COMMAND $<TARGET_FILE:zr_vm_module_values_test>)
set_tests_properties(module_values PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
