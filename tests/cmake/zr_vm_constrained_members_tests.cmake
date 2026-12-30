# Members of values whose type is a constrained type parameter.
zr_vm_add_unity_test_target(zr_vm_constrained_members_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_constrained_members.c)
zr_vm_link_parser_core_plus_library(zr_vm_constrained_members_test)
add_test(NAME constrained_members COMMAND $<TARGET_FILE:zr_vm_constrained_members_test>)
set_tests_properties(constrained_members PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
