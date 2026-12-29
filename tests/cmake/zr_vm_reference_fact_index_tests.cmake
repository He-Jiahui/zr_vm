# The index must return every fact that a scan over all facts would accept.
zr_vm_add_unity_test_target(zr_vm_reference_fact_index_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_reference_fact_index.c)
target_include_directories(zr_vm_reference_fact_index_test PRIVATE
        ${CMAKE_SOURCE_DIR}/zr_vm_parser/src/zr_vm_parser)
zr_vm_link_parser_core_plus_library(zr_vm_reference_fact_index_test)
add_test(NAME reference_fact_index COMMAND $<TARGET_FILE:zr_vm_reference_fact_index_test>)
set_tests_properties(reference_fact_index PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
