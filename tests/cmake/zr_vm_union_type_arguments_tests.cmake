# Union values that are written without type arguments.
zr_vm_add_unity_test_target(zr_vm_union_type_arguments_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_union_type_arguments.c)
zr_vm_link_parser_core_plus_library(zr_vm_union_type_arguments_test)
add_test(NAME union_type_arguments COMMAND $<TARGET_FILE:zr_vm_union_type_arguments_test>)
set_tests_properties(union_type_arguments PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
