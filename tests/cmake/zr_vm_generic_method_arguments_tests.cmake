# Default values and named arguments of generic methods, and of interface methods.
zr_vm_add_unity_test_target(zr_vm_generic_method_arguments_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_generic_method_arguments.c)
zr_vm_link_parser_core_plus_library(zr_vm_generic_method_arguments_test)
add_test(NAME generic_method_arguments COMMAND $<TARGET_FILE:zr_vm_generic_method_arguments_test>)
set_tests_properties(generic_method_arguments PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
