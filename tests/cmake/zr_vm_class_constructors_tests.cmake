# Classes with several constructors.
zr_vm_add_unity_test_target(zr_vm_class_constructors_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_class_constructors.c)
zr_vm_link_parser_core_plus_library(zr_vm_class_constructors_test)
add_test(NAME class_constructors COMMAND $<TARGET_FILE:zr_vm_class_constructors_test>)
set_tests_properties(class_constructors PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
