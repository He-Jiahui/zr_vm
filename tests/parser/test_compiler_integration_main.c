#include <stdio.h>

#include "unity.h"
#include "zr_test_log_macros.h"
/** @brief 引用四个测试源文件的用例，由此入口统一交给 Unity 注册。 */
extern void test_function_parameter_handling(void);
extern void test_constant_deduplication(void);
extern void test_global_object_access(void);
extern void test_binary_expression_type_inference(void);
extern void test_nested_function_scope(void);
extern void test_closure_capture(void);
extern void test_complex_lvalue(void);
extern void test_external_variable_analysis(void);
extern void test_foreach_destructuring(void);
extern void test_switch_statement(void);
extern void test_generator_mechanism(void);
extern void test_function_call_type_inference(void);
extern void test_member_access_type_inference(void);
extern void test_type_conversion_instructions(void);
extern void test_function_call_argument_conversion_emits_to_float(void);
extern void test_type_expression_compiles_to_typeof_opcode(void);
extern void test_intermediate_writer_emits_type_metadata_section(void);
extern void test_intermediate_writer_omits_removed_legacy_test_metadata(void);
extern void test_compiler_optimizer_removes_dead_null_clear_streaks(void);
extern void test_compiler_optimizer_reuses_temp_slots_in_basic_blocks(void);
extern void test_member_and_index_access_emit_split_opcodes(void);
extern void test_native_network_high_descriptor_wait_is_bounded(void);
extern void test_global_member_access_emits_get_member(void);
extern void test_fixed_array_lowering_does_not_emit_length_member_write(void);
extern void test_foreach_emits_iterator_contract_opcodes(void);
extern void test_binary_writer_handles_exported_function_alias_with_unknown_parameter_types(void);
extern void test_compiler_escape_metadata_summarizes_capture_return_and_exports(void);
extern void test_binary_roundtrip_preserves_escape_metadata_summaries(void);
extern void test_compound_assignment_operators(void);
extern void test_variable_arguments_function(void);
extern void test_template_string_compilation_emits_string_pipeline(void);
extern void test_using_statement_compiles_through_frontend(void);
extern void test_using_owner_generic_emits_release_cleanup(void);
extern void test_using_owner_generic_release_runs_before_return(void);
extern void test_native_function_parameter_accepts_script_callback(void);
extern void test_using_owner_generic_release_runs_before_break(void);
extern void test_using_borrow_generic_emits_end_borrow_cleanup(void);
extern void test_using_borrow_generic_end_borrow_runs_before_return(void);
extern void test_using_loan_generic_returns_loan_to_source_on_scope_exit(void);
extern void test_using_loan_generic_returns_loan_before_break(void);
extern void test_struct_prototype_metadata_serializes_layout_size_and_align(void);
extern void test_function_frame_layout_metadata_marks_struct_parameter_inline(void);
extern void test_function_frame_layout_metadata_keeps_large_struct_arithmetic_temps_plain(void);
extern void test_function_frame_layout_metadata_keeps_member_slot_load_temps_plain(void);
extern void test_binary_roundtrip_preserves_function_frame_layout_metadata(void);
extern void test_owned_field_metadata_serializes_into_prototype_data(void);
extern void test_intrinsic_ownership_generic_fields_serialize_owner_metadata(void);
extern void test_removed_field_scoped_using_does_not_serialize_metadata(void);
extern void test_native_network_udp_send_after_close_reports_closed_socket(void);
extern void test_advanced_oop_metadata_serializes_override_and_property_chains(void);
extern void test_abstract_class_construction_is_rejected_by_compiler(void);
extern void test_final_class_inheritance_is_rejected_by_compiler(void);
extern void test_override_of_non_virtual_member_is_rejected_by_compiler(void);
extern void test_inherited_same_name_requires_explicit_override_or_shadow(void);
extern void test_shadow_does_not_satisfy_abstract_base_member(void);
extern void test_interface_plain_member_serializes_interface_contract_slot(void);
extern void test_name_matched_iterator_members_without_builtin_interface_do_not_bind_contract_roles(void);
extern void test_interface_missing_member_is_rejected_by_compiler(void);
extern void test_ownership_intrinsic_share_expression_consumes_unique_owner(void);
extern void test_current_ownership_surface_emits_dedicated_opcodes(void);
extern void test_ownership_intrinsics_emit_dedicated_opcodes_and_execute(void);
extern void test_ownership_reference_views_and_gc_bridge_emit_dedicated_opcodes(void);
extern void test_native_network_payload_keeps_embedded_nul_bytes(void);
extern void test_ownership_unique_share_runtime_moves_source_to_null(void);
extern void test_ownership_reference_views_and_gc_bridge_runtime_follow_surface_contract(void);
extern void test_ownership_generic_real_fixture_executes_session_lifecycle(void);
extern void test_ownership_weak_runtime_wake_is_empty_after_last_shared_drop(void);
extern void test_ownership_wake_and_drop_runtime_follow_lifecycle_contract(void);
extern void test_ownership_drop_preserves_unrelated_stack_values_after_weak_expiry(void);
extern void test_plugin_guard_module_share_uses_member_dispatch(void);
extern void test_plugin_guard_scoped_module_handle_releases_on_scope_exit(void);
extern void test_plugin_load_available_import_guard_lowers_to_available_payload(void);
extern void test_ownership_intrinsic_compile_rejects_invalid_operands(void);
extern void test_plugin_guard_global_assignment_reports_escape_boundary(void);
extern void test_plugin_guard_member_assignment_reports_escape_boundary(void);
extern void test_plugin_guard_type_query_reports_escape_boundary(void);
extern void test_plugin_guard_decorator_reports_escape_boundary(void);
extern void test_plugin_guard_parameter_default_reports_escape_boundary(void);
extern void test_plugin_guard_signature_type_reports_escape_boundary(void);
extern void test_plugin_guard_foreach_binding_type_reports_escape_boundary(void);
extern void test_plugin_guard_generic_call_argument_reports_escape_boundary(void);
extern void test_plugin_guard_nested_function_shadowed_parameter_allows_local_value(void);
extern void test_plugin_guard_nested_function_destructured_shadow_allows_local_value(void);
extern void test_ownership_into_gc_compile_rejects_shared_owner(void);
extern void test_class_member_nested_functions_keep_constant_indices_in_range(void);
extern void test_lambda_create_closure_targets_are_reachable_from_child_function_graph(void);
extern void test_classes_full_module_compiles_without_static_and_receiver_signature_regressions(void);
extern void test_native_network_optional_argument_import_compiles_without_unknown_parameter_blowup(void);
extern void test_reserved_type_query_targets_compile_without_explicit_imports(void);
extern void test_qualified_container_types_compile_through_function_predeclaration_paths(void);
extern void test_native_network_loopback_runtime_returns_expected_payload(void);
extern void test_native_network_loopback_project_run_returns_expected_payload(void);
extern void test_native_network_udp_empty_datagram_round_trips(void);
extern void test_imported_source_module_type_stubs_do_not_serialize_into_entry_prototype_data(void);
extern void test_project_local_struct_pair_shadows_native_pair_at_runtime(void);
extern void test_lsp_language_feature_matrix_runtime_returns_expected_total(void);
extern void test_lsp_language_feature_matrix_copy_runtime_keeps_top_level_closure_captures_stable(void);
extern void test_migrated_decorator_import_project_run_returns_expected_total(void);
extern void test_language_debug_gauntlet_project_run_returns_expected_banner_and_checksum(void);
extern void test_benchmark_numeric_loops_project_run_returns_expected_checksum(void);
extern void test_dispatch_loops_benchmark_project_runtime_keeps_step_member_pic_coverage(void);
extern void test_gc_fragment_stress_benchmark_project_run_returns_expected_checksum(void);
extern void test_matrix_add_2d_compile_avoids_adjacent_temp_reloads_before_super_array_int_ops(void);
extern void test_matrix_add_2d_compile_folds_right_hand_int_constants_into_const_opcodes(void);
extern void test_matrix_add_2d_compile_eliminates_temp_self_updates_for_add_int_const(void);
extern void test_matrix_add_2d_compile_folds_loop_bounds_into_sub_int_const(void);
extern void test_matrix_add_2d_compile_eliminates_forwardable_get_stack_copy_reads(void);
extern void test_matrix_add_2d_compile_fuses_less_equal_signed_jump_if_loop_guards(void);
extern void test_matrix_add_2d_compile_folds_direct_result_stores_into_final_slots(void);
extern void test_matrix_add_2d_compile_eliminates_zero_init_constant_copy_pairs(void);
extern void test_matrix_add_2d_compile_eliminates_generic_array_int_index_opcodes(void);
extern void test_matrix_add_2d_compile_emits_plain_destination_int_arithmetic_opcodes(void);
extern void test_strongly_typed_compile_prefers_typed_arithmetic_and_equality_opcodes(void);
extern void test_typed_quickening_promotes_const_and_plain_destination_variants(void);
extern void test_known_native_calls_quicken_to_dedicated_call_family(void);
extern void test_known_native_member_calls_quicken_to_dedicated_member_call_opcode(void);
extern void test_static_native_box_member_call_executes_without_receiver_frame_rewrite(void);
extern void test_known_vm_member_call_load1_quickening_fuses_receiver_and_argument_loads(void);
extern void test_typed_member_calls_quicken_to_known_vm_call_family(void);
extern void test_typed_member_call_initializers_bind_directly_into_local_slots(void);
extern void test_typed_member_call_binary_operands_bind_directly_into_operand_slots(void);
extern void test_nested_argument_calls_do_not_reuse_tail_call_lowering(void);
extern void test_known_vm_call_results_keep_typed_arithmetic_specialization(void);
extern void test_direct_child_function_calls_quicken_to_known_vm_call_family(void);
extern void test_loop_child_function_calls_quicken_to_known_vm_call_family(void);
extern void test_map_object_access_benchmark_project_compile_quickens_labelFor_loop_call(void);
extern void test_repeated_constructor_string_arguments_survive_quickening_across_calls(void);
extern void test_initializer_bound_local_is_visible_on_next_source_line(void);
extern void test_noop_primitive_casts_do_not_emit_conversion_opcodes(void);
extern void test_logical_short_circuit_runtime_preserves_side_effect_boundaries(void);
extern void test_matrix_add_2d_compile_binds_super_array_items_for_hot_typed_int_paths(void);
extern void test_w2_load_typed_arithmetic_probe_reports_residual_candidates(void);
/* language_pipeline 的编译器入口；仅组织用例，资源清理由各用例承担。 */
/**
 * @brief 组织编译器基础、表达式、语句、元数据、所有权及工程回归的统一 Unity 入口，向 language_pipeline 交付本进程结果。
 *
 * ## Summary
 * 直接运行 zr_vm_compiler_integration_test，或由 CTest language_pipeline 的 manifest suite runner 启动。
 * 套件标题、分隔线及 Completed 文本标识派发阶段；测试判据由用例断言及 Unity 计账交付。
 *
 * ## Parameters
 * 无参数；由可执行目标作为进程入口调用，不作为可重入测试 helper。
 *
 * ## Returns
 * 返回 UNITY_END() 的失败计数；零值表示没有被 Unity 计为失败，忽略用例仍单独统计。
 *
 * ## Constraints
 * features 源提供空 setUp/tearDown；本入口不拥有各用例取得的 VM、源码或 fixture，非局部失败的清理责任须在用例侧解决。
 * 本入口不启动公共日志 timer；分隔线不登记测试。RUN_TEST 的保护和生命周期回调由 Unity 调度。
 *
 * ## References
 * CMake 链接 features、regressions、W2、escape 和两个编译 fixture；language_pipeline 展开目标路径后，runner 消费进程退出码。
 * UnityDefaultTestRun 派发回调，UnityConcludeTest 计账，UnityEnd 为 suite runner 提供退出结果。
 */
int main(void) {
    printf("\n");
    ZR_TEST_MODULE_DIVIDER();
    printf("ZR-VM Compiler Integration (features + regressions)\n");
    ZR_TEST_MODULE_DIVIDER();
    printf("\n");

    UNITY_BEGIN();
    /* 基础编译路径先检查参数、常量、全局对象与作用域。 */
    printf("==========\n");
    printf("Basic Compiler Features Tests\n");
    printf("==========\n");
    RUN_TEST(test_function_parameter_handling);
    RUN_TEST(test_constant_deduplication);
    RUN_TEST(test_global_object_access);
    RUN_TEST(test_binary_expression_type_inference);
    RUN_TEST(test_nested_function_scope);
    /* 表达式组覆盖闭包捕获、复杂左值与外部变量分析。 */
    printf("==========\n");
    printf("Expression Compilation Tests\n");
    printf("==========\n");
    RUN_TEST(test_closure_capture);
    RUN_TEST(test_complex_lvalue);
    RUN_TEST(test_external_variable_analysis);
    /* 语句组覆盖解构遍历、分支选择与生成器。 */
    printf("==========\n");
    printf("Statement Compilation Tests\n");
    printf("==========\n");
    RUN_TEST(test_foreach_destructuring);
    RUN_TEST(test_switch_statement);
    RUN_TEST(test_generator_mechanism);
    /* 本组还检查类型元数据、字节码写出、优化和逃逸摘要的编译链。 */
    printf("==========\n");
    printf("Type Inference Tests\n");
    printf("==========\n");
    RUN_TEST(test_function_call_type_inference);
    RUN_TEST(test_member_access_type_inference);
    RUN_TEST(test_type_conversion_instructions);
    RUN_TEST(test_function_call_argument_conversion_emits_to_float);
    RUN_TEST(test_type_expression_compiles_to_typeof_opcode);
    RUN_TEST(test_intermediate_writer_emits_type_metadata_section);
    RUN_TEST(test_intermediate_writer_omits_removed_legacy_test_metadata);
    RUN_TEST(test_compiler_optimizer_removes_dead_null_clear_streaks);
    RUN_TEST(test_compiler_optimizer_reuses_temp_slots_in_basic_blocks);
    RUN_TEST(test_member_and_index_access_emit_split_opcodes);
    RUN_TEST(test_global_member_access_emits_get_member);
    RUN_TEST(test_fixed_array_lowering_does_not_emit_length_member_write);
    RUN_TEST(test_foreach_emits_iterator_contract_opcodes);
    RUN_TEST(test_binary_writer_handles_exported_function_alias_with_unknown_parameter_types);
    RUN_TEST(test_compiler_escape_metadata_summarizes_capture_return_and_exports);
    RUN_TEST(test_binary_roundtrip_preserves_escape_metadata_summaries);
    /* 高级组跨 using 清理、对象与接口规则、所有权以及插件守卫边界。 */
    printf("==========\n");
    printf("Advanced Features Tests\n");
    printf("==========\n");
    RUN_TEST(test_compound_assignment_operators);
    RUN_TEST(test_variable_arguments_function);
    RUN_TEST(test_template_string_compilation_emits_string_pipeline);
    RUN_TEST(test_using_statement_compiles_through_frontend);
    RUN_TEST(test_using_owner_generic_emits_release_cleanup);
    RUN_TEST(test_using_owner_generic_release_runs_before_return);
    RUN_TEST(test_native_function_parameter_accepts_script_callback);
    RUN_TEST(test_using_owner_generic_release_runs_before_break);
    RUN_TEST(test_using_borrow_generic_emits_end_borrow_cleanup);
    RUN_TEST(test_using_borrow_generic_end_borrow_runs_before_return);
    RUN_TEST(test_using_loan_generic_returns_loan_to_source_on_scope_exit);
    RUN_TEST(test_using_loan_generic_returns_loan_before_break);
    RUN_TEST(test_struct_prototype_metadata_serializes_layout_size_and_align);
    RUN_TEST(test_function_frame_layout_metadata_marks_struct_parameter_inline);
    RUN_TEST(test_function_frame_layout_metadata_keeps_large_struct_arithmetic_temps_plain);
    RUN_TEST(test_function_frame_layout_metadata_keeps_member_slot_load_temps_plain);
    RUN_TEST(test_binary_roundtrip_preserves_function_frame_layout_metadata);
    RUN_TEST(test_owned_field_metadata_serializes_into_prototype_data);
    RUN_TEST(test_intrinsic_ownership_generic_fields_serialize_owner_metadata);
    RUN_TEST(test_removed_field_scoped_using_does_not_serialize_metadata);
    RUN_TEST(test_advanced_oop_metadata_serializes_override_and_property_chains);
    RUN_TEST(test_abstract_class_construction_is_rejected_by_compiler);
    RUN_TEST(test_final_class_inheritance_is_rejected_by_compiler);
    RUN_TEST(test_override_of_non_virtual_member_is_rejected_by_compiler);
    RUN_TEST(test_inherited_same_name_requires_explicit_override_or_shadow);
    RUN_TEST(test_shadow_does_not_satisfy_abstract_base_member);
    RUN_TEST(test_interface_plain_member_serializes_interface_contract_slot);
    RUN_TEST(test_name_matched_iterator_members_without_builtin_interface_do_not_bind_contract_roles);
    RUN_TEST(test_interface_missing_member_is_rejected_by_compiler);
    RUN_TEST(test_ownership_intrinsic_share_expression_consumes_unique_owner);
    RUN_TEST(test_current_ownership_surface_emits_dedicated_opcodes);
    RUN_TEST(test_ownership_intrinsics_emit_dedicated_opcodes_and_execute);
    RUN_TEST(test_ownership_reference_views_and_gc_bridge_emit_dedicated_opcodes);
    RUN_TEST(test_ownership_intrinsic_compile_rejects_invalid_operands);
    RUN_TEST(test_native_network_udp_send_after_close_reports_closed_socket);
    RUN_TEST(test_plugin_guard_global_assignment_reports_escape_boundary);
    RUN_TEST(test_plugin_guard_member_assignment_reports_escape_boundary);
    RUN_TEST(test_plugin_guard_type_query_reports_escape_boundary);
    RUN_TEST(test_plugin_guard_decorator_reports_escape_boundary);
    RUN_TEST(test_plugin_guard_parameter_default_reports_escape_boundary);
    RUN_TEST(test_plugin_guard_signature_type_reports_escape_boundary);
    RUN_TEST(test_plugin_guard_foreach_binding_type_reports_escape_boundary);
    RUN_TEST(test_plugin_guard_generic_call_argument_reports_escape_boundary);
    RUN_TEST(test_plugin_guard_nested_function_shadowed_parameter_allows_local_value);
    RUN_TEST(test_plugin_guard_nested_function_destructured_shadow_allows_local_value);
    RUN_TEST(test_plugin_guard_module_share_uses_member_dispatch);
    RUN_TEST(test_plugin_guard_scoped_module_handle_releases_on_scope_exit);
    RUN_TEST(test_plugin_load_available_import_guard_lowers_to_available_payload);
    RUN_TEST(test_ownership_unique_share_runtime_moves_source_to_null);
    RUN_TEST(test_ownership_reference_views_and_gc_bridge_runtime_follow_surface_contract);
    RUN_TEST(test_ownership_generic_real_fixture_executes_session_lifecycle);
    RUN_TEST(test_ownership_weak_runtime_wake_is_empty_after_last_shared_drop);
    RUN_TEST(test_ownership_wake_and_drop_runtime_follow_lifecycle_contract);
    RUN_TEST(test_ownership_drop_preserves_unrelated_stack_values_after_weak_expiry);
    RUN_TEST(test_ownership_into_gc_compile_rejects_shared_owner);
    /* 下段回归用例使用工程夹具和真实运行时，包含 W2 调用路径。 */
    printf("\n");
    ZR_TEST_MODULE_DIVIDER();
    printf("Compiler Regression Tests\n");
    ZR_TEST_MODULE_DIVIDER();
    printf("\n");

    RUN_TEST(test_class_member_nested_functions_keep_constant_indices_in_range);
    RUN_TEST(test_lambda_create_closure_targets_are_reachable_from_child_function_graph);
    RUN_TEST(test_classes_full_module_compiles_without_static_and_receiver_signature_regressions);
    RUN_TEST(test_native_network_optional_argument_import_compiles_without_unknown_parameter_blowup);
    RUN_TEST(test_reserved_type_query_targets_compile_without_explicit_imports);
    RUN_TEST(test_qualified_container_types_compile_through_function_predeclaration_paths);
    RUN_TEST(test_native_network_loopback_runtime_returns_expected_payload);
    RUN_TEST(test_native_network_loopback_project_run_returns_expected_payload);
    RUN_TEST(test_native_network_udp_empty_datagram_round_trips);
    RUN_TEST(test_imported_source_module_type_stubs_do_not_serialize_into_entry_prototype_data);
    RUN_TEST(test_project_local_struct_pair_shadows_native_pair_at_runtime);
    RUN_TEST(test_lsp_language_feature_matrix_runtime_returns_expected_total);
    RUN_TEST(test_lsp_language_feature_matrix_copy_runtime_keeps_top_level_closure_captures_stable);
    RUN_TEST(test_migrated_decorator_import_project_run_returns_expected_total);
    RUN_TEST(test_language_debug_gauntlet_project_run_returns_expected_banner_and_checksum);
    RUN_TEST(test_benchmark_numeric_loops_project_run_returns_expected_checksum);
    RUN_TEST(test_native_network_high_descriptor_wait_is_bounded);
    RUN_TEST(test_dispatch_loops_benchmark_project_runtime_keeps_step_member_pic_coverage);
    RUN_TEST(test_gc_fragment_stress_benchmark_project_run_returns_expected_checksum);
    RUN_TEST(test_matrix_add_2d_compile_avoids_adjacent_temp_reloads_before_super_array_int_ops);
    RUN_TEST(test_matrix_add_2d_compile_folds_right_hand_int_constants_into_const_opcodes);
    RUN_TEST(test_matrix_add_2d_compile_eliminates_temp_self_updates_for_add_int_const);
    RUN_TEST(test_matrix_add_2d_compile_folds_loop_bounds_into_sub_int_const);
    RUN_TEST(test_matrix_add_2d_compile_eliminates_forwardable_get_stack_copy_reads);
    RUN_TEST(test_matrix_add_2d_compile_fuses_less_equal_signed_jump_if_loop_guards);
    RUN_TEST(test_matrix_add_2d_compile_folds_direct_result_stores_into_final_slots);
    RUN_TEST(test_matrix_add_2d_compile_eliminates_zero_init_constant_copy_pairs);
    RUN_TEST(test_matrix_add_2d_compile_eliminates_generic_array_int_index_opcodes);
    RUN_TEST(test_matrix_add_2d_compile_emits_plain_destination_int_arithmetic_opcodes);
    RUN_TEST(test_strongly_typed_compile_prefers_typed_arithmetic_and_equality_opcodes);
    RUN_TEST(test_typed_quickening_promotes_const_and_plain_destination_variants);
    RUN_TEST(test_known_native_calls_quicken_to_dedicated_call_family);
    RUN_TEST(test_known_native_member_calls_quicken_to_dedicated_member_call_opcode);
    RUN_TEST(test_static_native_box_member_call_executes_without_receiver_frame_rewrite);
    RUN_TEST(test_known_vm_member_call_load1_quickening_fuses_receiver_and_argument_loads);
    RUN_TEST(test_typed_member_calls_quicken_to_known_vm_call_family);
    RUN_TEST(test_typed_member_call_initializers_bind_directly_into_local_slots);
    RUN_TEST(test_typed_member_call_binary_operands_bind_directly_into_operand_slots);
    RUN_TEST(test_nested_argument_calls_do_not_reuse_tail_call_lowering);
    RUN_TEST(test_known_vm_call_results_keep_typed_arithmetic_specialization);
    RUN_TEST(test_direct_child_function_calls_quicken_to_known_vm_call_family);
    RUN_TEST(test_loop_child_function_calls_quicken_to_known_vm_call_family);
    RUN_TEST(test_map_object_access_benchmark_project_compile_quickens_labelFor_loop_call);
    RUN_TEST(test_repeated_constructor_string_arguments_survive_quickening_across_calls);
    RUN_TEST(test_initializer_bound_local_is_visible_on_next_source_line);
    RUN_TEST(test_noop_primitive_casts_do_not_emit_conversion_opcodes);
    RUN_TEST(test_native_network_payload_keeps_embedded_nul_bytes);
    RUN_TEST(test_logical_short_circuit_runtime_preserves_side_effect_boundaries);
    RUN_TEST(test_matrix_add_2d_compile_binds_super_array_items_for_hot_typed_int_paths);
    RUN_TEST(test_w2_load_typed_arithmetic_probe_reports_residual_candidates);
    /* BUG: 此用例把总 pair 数当作 Unity threshold；分类数超计时本套件仍可能通过。 */
    printf("\n");
    ZR_TEST_MODULE_DIVIDER();
    printf("All Compiler Integration Tests Completed\n");
    ZR_TEST_MODULE_DIVIDER();
    printf("\n");

    return UNITY_END();
}
