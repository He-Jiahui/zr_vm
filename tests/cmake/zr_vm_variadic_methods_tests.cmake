# Methods and constructors that take a variable number of arguments.
zr_vm_add_unity_test_target(zr_vm_variadic_methods_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_variadic_methods.c)
zr_vm_link_parser_core_plus_library(zr_vm_variadic_methods_test)
add_test(NAME variadic_methods COMMAND $<TARGET_FILE:zr_vm_variadic_methods_test>)
set_tests_properties(variadic_methods PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
