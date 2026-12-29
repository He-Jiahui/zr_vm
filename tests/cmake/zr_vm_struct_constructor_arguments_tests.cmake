# Arguments of struct constructors are converted, and select one of several constructors.
zr_vm_add_unity_test_target(zr_vm_struct_constructor_arguments_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_struct_constructor_arguments.c)
zr_vm_link_parser_core_plus_library(zr_vm_struct_constructor_arguments_test)
add_test(NAME struct_constructor_arguments COMMAND $<TARGET_FILE:zr_vm_struct_constructor_arguments_test>)
set_tests_properties(struct_constructor_arguments PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
