# Conversions between nullable numbers.
zr_vm_add_unity_test_target(zr_vm_nullable_numbers_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_nullable_numbers.c)
zr_vm_link_parser_core_plus_library(zr_vm_nullable_numbers_test)
add_test(NAME nullable_numbers COMMAND $<TARGET_FILE:zr_vm_nullable_numbers_test>)
set_tests_properties(nullable_numbers PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
