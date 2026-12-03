#include "zr_vm_parser/diagnostic_registry.h"

#include <string.h>

#include "zr_vm_core/optimization_remark.h"

/* 描述符的 code/id 被结构化诊断和 LSP 同时消费；表内编号属于跨层稳定标识。 */
/* 所有描述符共享文档入口；LSP 按需把该链接复制进自己的诊断对象。 */
#define ZR_DIAGNOSTIC_HELP_URI \
    "https://github.com/He-Jiahui/zr_vm/blob/main/docs/plans/lsp/02-diagnostics-and-errors.md"

/* title/message key 与消息目录共享命名规则；codeValue 必须是字符串字面量。 */
/* 新增 code 应同步登记消息目录中的 title 和 message。 */
#define ZR_DIAGNOSTIC_DESCRIPTOR(idValue, codeValue, severityValue, categoryValue) \
    { \
        (idValue), \
        (codeValue), \
        "diagnostic." codeValue ".title", \
        "diagnostic." codeValue ".message", \
        (severityValue), \
        ZR_DIAGNOSTIC_HELP_URI, \
        (categoryValue) \
    }

/* 解析、类型、所有权和优化诊断共用稳定 code/id。5001-5023 的文案在消息目录中成对登记。 */
static const SZrDiagnosticDescriptor g_diagnostic_descriptors[] = {
    ZR_DIAGNOSTIC_DESCRIPTOR(6001, "parser_error", ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(6002, "compiler_error", ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SEMANTIC),
    ZR_DIAGNOSTIC_DESCRIPTOR(6003, "compile_time_error", ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SEMANTIC),
    ZR_DIAGNOSTIC_DESCRIPTOR(6004, "strict_no_gc_new", ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_OWNERSHIP),
    ZR_DIAGNOSTIC_DESCRIPTOR(6005, "strict_no_gc_into_gc", ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_OWNERSHIP),

    ZR_DIAGNOSTIC_DESCRIPTOR(1001, "missing_expression_after_assignment",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1002, "missing_right_operand",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1003, "missing_condition",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1004, "missing_declaration_body_open",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1005, "missing_declaration_body_close",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1006, "missing_statement_body_open",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1007, "missing_block_close",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1008, "missing_catch_pattern_close",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1009, "missing_using_resource_close",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1010, "missing_for_header_close",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1011, "missing_for_header_separator",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1012, "missing_foreach_header_close",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1013, "missing_foreach_in_keyword",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1014, "missing_switch_case_header_close",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1015, "missing_switch_body_close",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1016, "missing_extern_spec_close",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1017, "missing_test_name_close",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1018, "missing_condition_close",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1019, "missing_member_name",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1020, "missing_index_close",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1021, "missing_call_close",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1022, "missing_parameter_list_close",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1023, "missing_group_close",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1024, "array_element_assignment",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1025, "missing_array_close",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1026, "missing_array_element_separator",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1027, "missing_object_close",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1028, "missing_object_computed_key_close",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1029, "missing_object_property_colon",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1030, "missing_object_property_separator",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1031, "missing_conditional_consequent",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1032, "missing_conditional_colon",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1033, "missing_conditional_alternate",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),
    ZR_DIAGNOSTIC_DESCRIPTOR(1034, "missing_statement_semicolon",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SYNTAX),

    ZR_DIAGNOSTIC_DESCRIPTOR(2001, "using_binder_invalid",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SEMANTIC),
    ZR_DIAGNOSTIC_DESCRIPTOR(2002, "import_path_not_constant",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SEMANTIC),
    ZR_DIAGNOSTIC_DESCRIPTOR(2003, "pattern_shape_mismatch",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_TYPE),
    ZR_DIAGNOSTIC_DESCRIPTOR(2004, "pattern_unknown_field",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_TYPE),
    ZR_DIAGNOSTIC_DESCRIPTOR(2005, "pattern_arity_mismatch",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_TYPE),
    ZR_DIAGNOSTIC_DESCRIPTOR(2006, "pattern_variant_mismatch",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_TYPE),
    ZR_DIAGNOSTIC_DESCRIPTOR(2007, "legacy_ownership_type_syntax",
                             ZR_STRUCTURED_DIAGNOSTIC_WARNING, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(2008, "ownership_mismatch",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_TYPE),
    ZR_DIAGNOSTIC_DESCRIPTOR(2009, "array_index_type_mismatch",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_TYPE),
    ZR_DIAGNOSTIC_DESCRIPTOR(2024, "nullable_receiver", ZR_STRUCTURED_DIAGNOSTIC_WARNING, ZR_LINT_CATEGORY_TYPE),
    ZR_DIAGNOSTIC_DESCRIPTOR(2021, "strict_parameter_type", ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_TYPE),
    ZR_DIAGNOSTIC_DESCRIPTOR(2022, "strict_field_type", ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_TYPE),
    ZR_DIAGNOSTIC_DESCRIPTOR(2023, "strict_throw_type", ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_TYPE),
    ZR_DIAGNOSTIC_DESCRIPTOR(2010, "duplicate_type",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SEMANTIC),
    ZR_DIAGNOSTIC_DESCRIPTOR(2011, "type_mismatch",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_TYPE),
    ZR_DIAGNOSTIC_DESCRIPTOR(2012, "const_assignment",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SEMANTIC),
    ZR_DIAGNOSTIC_DESCRIPTOR(2013, "invalid_variance",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_TYPE),
    ZR_DIAGNOSTIC_DESCRIPTOR(2014, "const_interface_mismatch",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_TYPE),
    ZR_DIAGNOSTIC_DESCRIPTOR(2015, "unresolved_reference",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SEMANTIC),
    ZR_DIAGNOSTIC_DESCRIPTOR(2016, "member_not_found",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_TYPE),
    ZR_DIAGNOSTIC_DESCRIPTOR(2017, "initializer_requires_annotation",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_TYPE),
    ZR_DIAGNOSTIC_DESCRIPTOR(2018, "return_type_not_provable",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_TYPE),
    ZR_DIAGNOSTIC_DESCRIPTOR(2019, "invalid_decorator",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_SEMANTIC),
    ZR_DIAGNOSTIC_DESCRIPTOR(2020, "cannot_infer_exact_type",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_TYPE),

    ZR_DIAGNOSTIC_DESCRIPTOR(3001, "unreachable_code",
                             ZR_STRUCTURED_DIAGNOSTIC_WARNING, ZR_LINT_CATEGORY_FLOW),
    ZR_DIAGNOSTIC_DESCRIPTOR(3002, "uninitialized_read",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_FLOW),
    ZR_DIAGNOSTIC_DESCRIPTOR(3003, "possibly_uninitialized_read",
                             ZR_STRUCTURED_DIAGNOSTIC_WARNING, ZR_LINT_CATEGORY_FLOW),
    ZR_DIAGNOSTIC_DESCRIPTOR(3004, "numeric_overflow",
                             ZR_STRUCTURED_DIAGNOSTIC_WARNING, ZR_LINT_CATEGORY_FLOW),
    ZR_DIAGNOSTIC_DESCRIPTOR(3005, "array_index_out_of_bounds",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_FLOW),
    ZR_DIAGNOSTIC_DESCRIPTOR(3006, "array_index_may_be_out_of_bounds",
                             ZR_STRUCTURED_DIAGNOSTIC_WARNING, ZR_LINT_CATEGORY_FLOW),

    ZR_DIAGNOSTIC_DESCRIPTOR(4001, "use_after_move",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_OWNERSHIP),
    ZR_DIAGNOSTIC_DESCRIPTOR(4002, "borrow_escape",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_OWNERSHIP),
    ZR_DIAGNOSTIC_DESCRIPTOR(4003, "loan_escape",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_OWNERSHIP),
    ZR_DIAGNOSTIC_DESCRIPTOR(4004, "weak_value_requires_wake",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_OWNERSHIP),
    ZR_DIAGNOSTIC_DESCRIPTOR(4005, "owner_to_plain_escape",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_OWNERSHIP),
    ZR_DIAGNOSTIC_DESCRIPTOR(4006, "resource_shared_strong_cycle",
                             ZR_STRUCTURED_DIAGNOSTIC_WARNING, ZR_LINT_CATEGORY_OWNERSHIP),
    ZR_DIAGNOSTIC_DESCRIPTOR(4007, "removed_ownership_member_syntax",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_OWNERSHIP),
    ZR_DIAGNOSTIC_DESCRIPTOR(4008, "reserved_ownership_intrinsic_name",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_OWNERSHIP),
    ZR_DIAGNOSTIC_DESCRIPTOR(4009, "ownership_intrinsic_call_required",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_OWNERSHIP),
    ZR_DIAGNOSTIC_DESCRIPTOR(4010, "ownership_intrinsic_arity_mismatch",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_OWNERSHIP),
    ZR_DIAGNOSTIC_DESCRIPTOR(4011, "nullable_ownership_intrinsic_operand",
                             ZR_STRUCTURED_DIAGNOSTIC_ERROR, ZR_LINT_CATEGORY_OWNERSHIP),

    /* Optimization remarks are informational facts, not compile errors.
     * Register their stable reason names in the same catalog so IDE clients
     * can resolve a code/help URI without reinterpreting the pass output. */
    ZR_DIAGNOSTIC_DESCRIPTOR(5001, "optimization_remark_alias_unknown",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5002, "optimization_remark_escapes",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5003, "optimization_remark_abi_visible",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5004, "optimization_remark_effect_order",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5005, "optimization_remark_code_budget",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5006, "optimization_remark_profile_stale",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5007, "optimization_remark_target_unsupported",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5008, "optimization_remark_capability_denied",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5009, "optimization_remark_no_profile",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5010, "optimization_remark_boxing",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5011, "optimization_remark_bounds",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5012, "optimization_remark_vector",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5013, "optimization_remark_barrier",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5014, "optimization_remark_inlining",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5015, "optimization_remark_aot",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5016, "optimization_remark_layout",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5017, "optimization_remark_allocation",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5018, "optimization_remark_deopt",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5019, "optimization_remark_software_ic_miss",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5020, "optimization_remark_hardware_cache_miss",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5021, "optimization_remark_bounds_unknown",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5022, "optimization_remark_cancelled",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
    ZR_DIAGNOSTIC_DESCRIPTOR(5023, "optimization_remark_truncated",
                             ZR_STRUCTURED_DIAGNOSTIC_INFO, ZR_LINT_CATEGORY_STYLE),
};

/* 索引枚举供测试和客户端扫描整张静态描述符表，不转移表项所有权。 */
TZrSize ZrParser_DiagnosticRegistry_Count(void) {
    return sizeof(g_diagnostic_descriptors) / sizeof(g_diagnostic_descriptors[0]);
}

const SZrDiagnosticDescriptor *ZrParser_DiagnosticRegistry_DescriptorAt(TZrSize index) {
    return index < ZrParser_DiagnosticRegistry_Count()
                   ? &g_diagnostic_descriptors[index]
                   : ZR_NULL;
}

/* 构建诊断时把文本 code 解析为稳定编号；未知 code 保留为无描述符的诊断。 */
const SZrDiagnosticDescriptor *ZrParser_DiagnosticRegistry_FindByCode(const TZrChar *code) {
    TZrSize index;

    if (code == ZR_NULL) {
        return ZR_NULL;
    }
    for (index = 0; index < ZrParser_DiagnosticRegistry_Count(); index++) {
        const SZrDiagnosticDescriptor *descriptor = &g_diagnostic_descriptors[index];
        if (strcmp(descriptor->code, code) == 0) {
            return descriptor;
        }
    }
    return ZR_NULL;
}

/* LSP 投影按已持有的 descriptorId 取帮助链接；分类和默认级别属于目录数据。返回静态借用指针。 */
const SZrDiagnosticDescriptor *ZrParser_DiagnosticRegistry_FindById(TZrUInt32 id) {
    TZrSize index;

    if (id == 0) {
        return ZR_NULL;
    }
    for (index = 0; index < ZrParser_DiagnosticRegistry_Count(); index++) {
        const SZrDiagnosticDescriptor *descriptor = &g_diagnostic_descriptors[index];
        if (descriptor->id == id) {
            return descriptor;
        }
    }
    return ZR_NULL;
}

TZrUInt32 ZrParser_DiagnosticRegistry_DescriptorIdForCode(const TZrChar *code) {
    const SZrDiagnosticDescriptor *descriptor =
            ZrParser_DiagnosticRegistry_FindByCode(code);
    return descriptor != ZR_NULL ? descriptor->id : 0;
}
