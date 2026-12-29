# The index must return every fact that a scan over all facts would accept.
# The flow table gives each statement of a root its facts and symbol slots.
# The node index finds the facts of an AST node and follows changes to the fact arrays.
# The ownership map gives each symbol the qualifier of its reference, declaration or type.
# The scalar local queries of the AOT C writer answer the same with and without stored facts.
# Function objects are the same definition only when every identifying field agrees.
foreach(name IN ITEMS
        reference_fact_index flow_facts ownership_symbol_map semantic_node_index aot_scalar_local_facts
        function_identity)
    zr_vm_add_unity_test_target(zr_vm_${name}_test
            ${CMAKE_SOURCE_DIR}/tests/parser/test_${name}.c)
    target_include_directories(zr_vm_${name}_test PRIVATE
            ${CMAKE_SOURCE_DIR}/zr_vm_parser/src/zr_vm_parser)
    zr_vm_link_parser_core_plus_library(zr_vm_${name}_test)
    add_test(NAME ${name} COMMAND $<TARGET_FILE:zr_vm_${name}_test>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
endforeach()
