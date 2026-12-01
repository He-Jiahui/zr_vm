---
related_code:
  - zr_vm_core/include/zr_vm_core/value.h
  - zr_vm_core/src/zr_vm_core/value/value.c
implementation_files:
  - zr_vm_core/src/zr_vm_core/value/value.c
  - tests/core/test_value_debug_string_bounds.c
  - tests/cmake/value-debug-string-boundary-tests.cmake
plan_sources:
  - .codex/plans/20261016-review-bugfix.md
tests:
  - tests/core/test_value_debug_string_bounds.c
  - tests/cmake/value-debug-string-boundary-tests.cmake
doc_type: regression-contract
---

# Debug string capacity

`ZrCore_Value_ToDebugString` preserves the original prefix and ordinary object
and array format. A formatted append stops at the last available byte and keeps
space for the terminating NUL. The managed result records the number of payload
bytes, without the terminator. Truncation is a byte boundary and does not promise
a complete UTF-8 code point at the end of a preview.

Ten separate tests use the actual Core API and check payload length, termination,
prefix, and allocation balance. The cases cover short objects and arrays,
object output at the capacity boundary, large diagnostic fields and values, and
the array preview cutoff. They do not exercise GC relocation or reentrant meta
methods. The API manages its own capacity; it does not accept a caller buffer.
