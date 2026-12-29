# Classes, structs, unions and enums can be used above their declaration.
zr_vm_add_unity_test_target(zr_vm_type_declaration_order_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_type_declaration_order.c)
zr_vm_link_parser_core_plus_library(zr_vm_type_declaration_order_test)
add_test(NAME type_declaration_order COMMAND $<TARGET_FILE:zr_vm_type_declaration_order_test>)
set_tests_properties(type_declaration_order PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
