---
related_code:
  - zr_vm_parser/include/zr_vm_parser/diagnostic_builder.h
  - zr_vm_core/include/zr_vm_core/exception.h
  - zr_vm_core/include/zr_vm_core/call_binding.h
  - zr_vm_library/include/zr_vm_library/native_registry.h
  - zr_vm_common/include/zr_vm_common/zr_aot_abi.h
  - zr_vm_rust_binding/include/zr_vm_rust_binding.h
implementation_files:
  - zr_vm_parser/src/zr_vm_parser/diagnostics/diagnostic_builder.c
  - zr_vm_core/src/zr_vm_core/exception.c
  - zr_vm_core/src/zr_vm_core/call_binding.c
  - zr_vm_library/src/zr_vm_library/native_binding/native_binding_contract_validation.c
plan_sources:
  - user: 2026-09-09 在 docs/wiki 构建完整 ZrVm 说明书
  - docs/plans/lsp/02-diagnostics-and-errors.md
  - docs/core-runtime/index.md
tests:
  - tests/parser/test_parser_recovery_ownership.c
  - tests/core/test_runtime_crash_recovery.c
  - tests/library/test_native_registry_descriptor_invalidation.c
  - tests/ffi/test_native_extern_contract.c
doc_type: reference
---

# 错误目录

结构化 diagnostic 的创建、复制、fix applicability、LSP 映射、result-id 和 native/runtime
失败投影见 [诊断生命周期与修复契约](diagnostic-lifecycle-reference.md)。

## Parser/semantic

常见 code 包括 `unexpected_token`、`legacy_syntax_removed`、`missing_semicolon`、
`unresolved_name`、`type_mismatch`、`invalid_cast`、`definite_assignment`、`borrow_conflict`、
`reference_escape`、`non_exhaustive_switch`、`invalid_await_context` 和
`invalid_native_extern`。结构化诊断总是包含 source range；若有修复，`fixes` 给出 edit 和
applicability。恢复 parser 只能继续分析，不代表 AST 可生产编译。

## Runtime

`NullReferenceError` 表示对 null/absent 目标使用普通 `.`；`TypeError` 表示动态类型或 ABI
转换失败；`IOException` 表示文件/网络/动态库 I/O；`MemoryError` 表示 allocator/heap limit；
`RuntimeError` 表示执行/模块/调度故障。异常对象保留 stack frames，native callback 必须先
清理再抛出。

## Call binding/registry

call binding status 包括 missing contract/target/signature/module/layout、stale generation、
invalid relocation、ambiguous overload 和 unsupported operation。registry error 包括 ABI/
version/capability/phase mismatch、reserved official module、duplicate provider/contract、
invalid canonical role。遇到 stale generation 应重新 resolve；不能强制使用旧 target。

## AOT/FFI/Rust/CLI

AOT 拒绝 ABI version、input hash、layout hash、native import 或 call-binding row 不匹配；FFI
错误分为 load、signature、marshal、native call、callback thread/lifetime、closed handle。
Rust binding 将这些映射到 `COMPILE_ERROR`、`RUNTIME_ERROR`、`UNSUPPORTED`、
`EXECUTION_TERMINATED` 等状态，并通过 `GetLastErrorInfo` 提供消息。CLI 退出码 2 是命令误用，
3 是 runner/VM 基础设施失败；不要把用户程序的 1 与 crash 的 3 混合。

## Compiler diagnostic codes

<!-- BEGIN generated diagnostics -->

### parser_error

**Syntax error.** error, syntax, ID 6001.

The parser could not read this construct.

### compiler_error

**Compilation error.** error, semantic, ID 6002.

The compiler could not compile this construct.

### compile_time_error

**Compile-time diagnostic.** error, semantic, ID 6003.

A compile-time operation reported a diagnostic.

### strict_no_gc_new

**Allocation in StrictNoGC.** error, ownership, ID 6004.

Ordinary new is unavailable in StrictNoGC.

### strict_no_gc_into_gc

**GC conversion in StrictNoGC.** error, ownership, ID 6005.

Keep the owner or pass a scoped borrow.

### missing_expression_after_assignment

**Missing assignment expression.** error, syntax, ID 1001.

Missing expression after '='

### missing_right_operand

**Missing right operand.** error, syntax, ID 1002.

Missing expression after '%s'

### missing_condition

**Missing condition.** error, syntax, ID 1003.

Missing condition inside '%s'

### missing_declaration_body_open

**Missing declaration body opener.** error, syntax, ID 1004.

Missing '{' to start %s body

### missing_declaration_body_close

**Missing declaration body closer.** error, syntax, ID 1005.

Missing '}' to close %s body

### missing_statement_body_open

**Missing statement body opener.** error, syntax, ID 1006.

Missing '{' to start %s body

### missing_block_close

**Missing block closer.** error, syntax, ID 1007.

Missing '}' to close block

### missing_catch_pattern_close

**Missing catch pattern closer.** error, syntax, ID 1008.

Missing ')' to close catch pattern

### missing_using_resource_close

**Missing using resource closer.** error, syntax, ID 1009.

Missing ')' to close using resource

### missing_for_header_close

**Missing for header closer.** error, syntax, ID 1010.

Missing ')' to close for header

### missing_for_header_separator

**Missing for header separator.** error, syntax, ID 1011.

Missing ';' in for header

### missing_foreach_header_close

**Missing foreach header closer.** error, syntax, ID 1012.

Missing ')' to close foreach header

### missing_foreach_in_keyword

**Missing foreach in keyword.** error, syntax, ID 1013.

Missing 'in' in foreach header

### missing_switch_case_header_close

**Missing switch case header closer.** error, syntax, ID 1014.

Missing ':' after switch case

### missing_switch_body_close

**Missing switch body closer.** error, syntax, ID 1015.

Missing '}' to close switch body

### missing_extern_spec_close

**Missing extern specification closer.** error, syntax, ID 1016.

Missing ')' to close extern specification

### missing_test_name_close

**Missing test name closer.** error, syntax, ID 1017.

Missing ')' to close test name

### missing_condition_close

**Missing condition closer.** error, syntax, ID 1018.

Missing ')' to close %s condition

### missing_member_name

**Missing member name.** error, syntax, ID 1019.

Missing member name after '.'

### missing_index_close

**Missing index expression closer.** error, syntax, ID 1020.

Missing ']' to close index expression

### missing_call_close

**Missing call closer.** error, syntax, ID 1021.

Missing ')' to close call

### missing_parameter_list_close

**Missing parameter list closer.** error, syntax, ID 1022.

Missing ')' to close parameter list

### missing_group_close

**Missing group closer.** error, syntax, ID 1023.

Missing ')' to close grouped expression

### array_element_assignment

**Invalid array element assignment.** error, syntax, ID 1024.

Array elements cannot be assigned in this expression

### missing_array_close

**Missing array closer.** error, syntax, ID 1025.

Missing ']' to close array literal

### missing_array_element_separator

**Missing array element separator.** error, syntax, ID 1026.

Missing ',' between array elements

### missing_object_close

**Missing object closer.** error, syntax, ID 1027.

Missing '}' to close object literal

### missing_object_computed_key_close

**Missing computed key closer.** error, syntax, ID 1028.

Missing ']' to close computed property key

### missing_object_property_colon

**Missing object property colon.** error, syntax, ID 1029.

Missing ':' after object property name

### missing_object_property_separator

**Missing object property separator.** error, syntax, ID 1030.

Missing ',' between object properties

### missing_conditional_consequent

**Missing conditional consequent.** error, syntax, ID 1031.

Missing expression after '?'

### missing_conditional_colon

**Missing conditional colon.** error, syntax, ID 1032.

Missing ':' in conditional expression

### missing_conditional_alternate

**Missing conditional alternate.** error, syntax, ID 1033.

Missing expression after ':'

### missing_statement_semicolon

**Missing statement semicolon.** error, syntax, ID 1034.

Missing ';' after %s statement

### using_binder_invalid

**Invalid using binder.** error, semantic, ID 2001.

Using resource must bind a value

### import_path_not_constant

**Import path is not constant.** error, semantic, ID 2002.

%s path must be a compile-time string constant

### pattern_shape_mismatch

**Pattern shape mismatch.** error, type, ID 2003.

Pattern shape does not match the value

### pattern_unknown_field

**Unknown pattern field.** error, type, ID 2004.

Unknown field '%s' in pattern

### pattern_arity_mismatch

**Pattern arity mismatch.** error, type, ID 2005.

Pattern expects %zu fields but found %zu

### pattern_variant_mismatch

**Pattern variant mismatch.** error, type, ID 2006.

Variant '%s' belongs to '%s', not '%s'

### legacy_ownership_type_syntax

**Legacy ownership type syntax.** warning, style, ID 2007.

Legacy ownership qualifier '%s' is deprecated

### ownership_mismatch

**Ownership mismatch.** error, type, ID 2008.

Expected ownership type '%s' but found '%s'

### array_index_type_mismatch

**Array index type mismatch.** error, type, ID 2009.

Array index must be an integer

### nullable_receiver

**Possibly null receiver.** warning, type, ID 2024.

Use optional access or narrow the value to a non-null binding.

### strict_parameter_type

**Parameter requires a type.** error, type, ID 2021.

Annotate the parameter explicitly in strict projects.

### strict_field_type

**Field requires a type.** error, type, ID 2022.

Declare object explicitly when field inference has no more specific type.

### strict_throw_type

**Invalid exception type.** error, type, ID 2023.

Throw a non-null value derived from zr.system.exception.Error.

### duplicate_type

**Duplicate type definition.** error, semantic, ID 2010.

Type '%s' is already defined

### type_mismatch

**Type mismatch.** error, type, ID 2011.

Expected '%s' but found '%s'

### const_assignment

**Immutable assignment.** error, semantic, ID 2012.

Cannot assign to an immutable target in this context

### invalid_variance

**Invalid variance.** error, type, ID 2013.

Generic parameter is used in an incompatible variance position

### const_interface_mismatch

**Interface const field mismatch.** error, type, ID 2014.

Interface const field must remain const in the implementing class

### unresolved_reference

**Unresolved reference.** error, semantic, ID 2015.

Reference could not be resolved to a declaration

### member_not_found

**Member not found.** error, type, ID 2016.

Member could not be resolved on the receiver type

### initializer_requires_annotation

**Initializer requires annotation.** error, type, ID 2017.

Variable declaration requires a type annotation or initializer

### return_type_not_provable

**Return type not provable.** error, type, ID 2018.

Callable return expressions do not establish one exact common type

### invalid_decorator

**Invalid decorator.** error, semantic, ID 2019.

Decorator is not valid for this declaration

### cannot_infer_exact_type

**Cannot infer exact type.** error, type, ID 2020.

Compiler could not prove one exact type

### unreachable_code

**Unreachable code.** warning, flow, ID 3001.

Unreachable code

### uninitialized_read

**Uninitialized read.** error, flow, ID 3002.

Variable is read before it is initialized

### possibly_uninitialized_read

**Possibly uninitialized read.** warning, flow, ID 3003.

Variable may be uninitialized on some control-flow paths

### numeric_overflow

**Numeric overflow.** warning, flow, ID 3004.

Numeric expression may overflow

### array_index_out_of_bounds

**Array index out of bounds.** error, flow, ID 3005.

Array index is out of bounds

### array_index_may_be_out_of_bounds

**Array index may be out of bounds.** warning, flow, ID 3006.

Array index may be out of bounds

### use_after_move

**Use after move.** error, ownership, ID 4001.

Value is used after it was moved

### borrow_escape

**Borrow escape.** error, ownership, ID 4002.

Borrowed value escapes its valid region

### loan_escape

**Loan escape.** error, ownership, ID 4003.

Loaned value escapes its valid region

### weak_value_requires_wake

**Weak value requires wake.** error, ownership, ID 4004.

Weak value must be woken before use

### owner_to_plain_escape

**Owner to plain escape.** error, ownership, ID 4005.

Owner value cannot escape into a plain reference

### resource_shared_strong_cycle

**Resource shared strong cycle.** warning, ownership, ID 4006.

Shared resource fields form a strong ownership cycle

### removed_ownership_member_syntax

**Removed ownership member syntax.** error, ownership, ID 4007.

Ownership operations use reserved intrinsic calls

### reserved_ownership_intrinsic_name

**Reserved ownership intrinsic name.** error, ownership, ID 4008.

Ownership intrinsic name is reserved in lexical namespaces

### ownership_intrinsic_call_required

**Ownership intrinsic call required.** error, ownership, ID 4009.

Ownership intrinsic must be called with one positional argument

### ownership_intrinsic_arity_mismatch

**Ownership intrinsic arity mismatch.** error, ownership, ID 4010.

Ownership intrinsic requires exactly one positional argument

### nullable_ownership_intrinsic_operand

**Nullable ownership intrinsic operand.** error, ownership, ID 4011.

Ownership transition requires a live owner

### optimization_remark_alias_unknown

**Unknown aliases.** info, style, ID 5001.

Aliasing relationships are unknown

### optimization_remark_escapes

**Escaping value.** info, style, ID 5002.

The value escapes its optimization scope

### optimization_remark_abi_visible

**ABI-visible value.** info, style, ID 5003.

The value representation is visible through the ABI

### optimization_remark_effect_order

**Effect ordering.** info, style, ID 5004.

The optimization must preserve effect order

### optimization_remark_code_budget

**Code budget.** info, style, ID 5005.

The code budget affects this optimization

### optimization_remark_profile_stale

**Stale profile.** info, style, ID 5006.

The available profile is stale

### optimization_remark_target_unsupported

**Unsupported target.** info, style, ID 5007.

The target does not support this optimization

### optimization_remark_capability_denied

**Unavailable capability.** info, style, ID 5008.

A required optimization capability is unavailable

### optimization_remark_no_profile

**Missing profile.** info, style, ID 5009.

No profile is available for this optimization

### optimization_remark_boxing

**Boxing.** info, style, ID 5010.

Boxing affects this optimization

### optimization_remark_bounds

**Bounds.** info, style, ID 5011.

Bounds facts affect this optimization

### optimization_remark_vector

**Vectorization.** info, style, ID 5012.

Vectorization affects this optimization

### optimization_remark_barrier

**Barrier.** info, style, ID 5013.

A required barrier affects this optimization

### optimization_remark_inlining

**Inlining.** info, style, ID 5014.

Inlining facts affect this optimization

### optimization_remark_aot

**Ahead-of-time compilation.** info, style, ID 5015.

Ahead-of-time compilation affects this optimization

### optimization_remark_layout

**Value layout.** info, style, ID 5016.

Value layout affects this optimization

### optimization_remark_allocation

**Allocation.** info, style, ID 5017.

Allocation behavior affects this optimization

### optimization_remark_deopt

**Deoptimization.** info, style, ID 5018.

Deoptimization requirements affect this optimization

### optimization_remark_software_ic_miss

**Software inline-cache miss.** info, style, ID 5019.

A software inline-cache miss affects this optimization

### optimization_remark_hardware_cache_miss

**Hardware cache miss.** info, style, ID 5020.

A hardware cache miss affects this optimization

### optimization_remark_bounds_unknown

**Unknown bounds.** info, style, ID 5021.

Array bounds cannot be proven

### optimization_remark_cancelled

**Optimization cancelled.** info, style, ID 5022.

The optimization was cancelled

### optimization_remark_truncated

**Optimization remarks truncated.** info, style, ID 5023.

Optimization remark output was truncated

<!-- END generated diagnostics -->
