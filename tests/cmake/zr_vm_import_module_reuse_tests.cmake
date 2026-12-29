# A shared import compiles once per round, and again when it or one of its imports changed.
zr_vm_add_unity_test_target(zr_vm_import_module_reuse_test
        ${CMAKE_SOURCE_DIR}/tests/parser/test_import_module_reuse.c)
zr_vm_link_parser_core_plus_library(zr_vm_import_module_reuse_test)
add_test(NAME import_module_reuse COMMAND $<TARGET_FILE:zr_vm_import_module_reuse_test>)
set_tests_properties(import_module_reuse PROPERTIES TIMEOUT 60 ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")
