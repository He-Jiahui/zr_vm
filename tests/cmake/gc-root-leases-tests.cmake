add_executable(zr_vm_gc_root_leases_test
        "${CMAKE_SOURCE_DIR}/tests/core/test_gc_root_leases.c")
target_include_directories(zr_vm_gc_root_leases_test PRIVATE
        "${CMAKE_SOURCE_DIR}/zr_vm_core/src/zr_vm_core"
        "${CMAKE_SOURCE_DIR}/zr_vm_core/include"
        "${CMAKE_SOURCE_DIR}/zr_vm_common/include")
zr_vm_link_core(zr_vm_gc_root_leases_test)
target_link_libraries(zr_vm_gc_root_leases_test PRIVATE Threads::Threads)
set_target_properties(zr_vm_gc_root_leases_test PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES)
if(MSVC)
    target_compile_options(zr_vm_gc_root_leases_test PRIVATE /W4 /utf-8)
else()
    target_compile_options(zr_vm_gc_root_leases_test PRIVATE -Wall -Wextra -Werror)
endif()
foreach(case IN ITEMS state_temporary_roots elision_foreign_handoff explicit_before_pin explicit_during_pin same_object_threads reserve_oom temporary_roots shared_ownership distinct_root_threads region_reserve_oom
        unique_return_live_alias unique_return_alias_destination unique_return_detach_result
        unique_acquire_one_shared unique_acquire_two_shared foreign_first_shared foreign_first_unique
        foreign_lease_unrooted foreign_lease_leased foreign_release_one foreign_release_two
        foreign_pin_object_unpinned foreign_pin_object_pinned foreign_pin_value_unpinned foreign_pin_value_pinned
        native_pin_null_and_handoff foreign_unpin_one foreign_unpin_two
        foreign_unpin_one_preexisting foreign_unpin_two_preexisting
        foreign_ignore_direct_unrooted foreign_ignore_direct_explicit foreign_ignore_direct_leased
        foreign_ignore_fast_unrooted foreign_ignore_fast_explicit foreign_ignore_fast_leased
        foreign_unignore_explicit foreign_unignore_explicit_first foreign_unignore_lease_first
        remove_miss_empty remove_miss_occupied
        foreign_push_unrooted_empty foreign_push_unrooted_partial foreign_push_unrooted_full
        foreign_push_leased_empty foreign_push_leased_partial foreign_push_leased_full
        foreign_public_pin_fresh_host foreign_public_pin_fresh_native
        foreign_public_pin_pinned_host foreign_public_pin_pinned_native
        foreign_escape_raw_fresh foreign_escape_raw_rooted foreign_escape_raw_closure
        foreign_escape_value_fresh foreign_escape_value_rooted foreign_escape_value_closure
        foreign_closure_anchor_open foreign_closure_anchor_closed
        foreign_closure_propagate_open foreign_closure_propagate_closed
        foreign_closure_native_open foreign_closure_native_closed
        foreign_permanent_fresh foreign_permanent_rooted
        foreign_permanent_leased foreign_permanent_registry_full
        foreign_barrier_source foreign_barrier_value foreign_barrier_marking
        foreign_release_unique foreign_release_loaned
        foreign_release_resource_unique foreign_release_resource_loaned
        foreign_notify_gc_box foreign_notify_shared
        foreign_root_handle_single foreign_root_handle_cloned
        foreign_destination_shared foreign_destination_weak foreign_destination_resource
        foreign_source_unique foreign_source_loaned foreign_source_resource_unique foreign_source_resource_loaned
        foreign_mark_init foreign_mark_barrier_back
        foreign_prototype_super foreign_prototype_meta_table foreign_prototype_field
        foreign_prototype_meta foreign_prototype_managed_field foreign_prototype_member
        foreign_module_info foreign_module_pro_export foreign_module_descriptor
        foreign_pair_no_barrier foreign_pair_after_fast_miss
        inline_child_function_free
        foreign_function_free foreign_function_layout_cache foreign_function_binding foreign_function_link
        foreign_transfer_source_handle foreign_transfer_source_resource
        foreign_transfer_target_handle foreign_transfer_target_resource)
    add_test(NAME core_gc_root_leases_${case} COMMAND zr_vm_gc_root_leases_test ${case})
    set_tests_properties(core_gc_root_leases_${case} PROPERTIES TIMEOUT 30)
endforeach()
