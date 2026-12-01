---
title: Pair numeric ordering
related_code:
  - tests/container/test_container_pair_numeric.c
implementation_files:
  - zr_vm_lib_container/src/zr_vm_lib_container/module.c
plan_sources:
  - .codex/plans/20261016-review-bugfix.md
tests:
  - tests/container/test_container_pair_numeric.c
  - tests/cmake/container-pair-numeric-tests.cmake
---

`Pair.compareTo` compares `first`, then `second`. When both components are
numbers, signed and unsigned integers are compared at their exact values.
Integer/float comparisons preserve the distinction between adjacent integers
above 2^53, even when converting the integer to double would round it onto
the supplied float. The comparison checks integer conversion bounds before
converting a float back to an integer. Equal numeric values return zero.

The existing NaN fallback remains unordered; this is not a total floating-point
order and does not change the separate `Pair.equals` or hashing contracts.

The CTest fixture constructs real pairs and calls the registered `compareTo`
method. It checks both orders and distinct equal and self comparisons, including
integer extrema, a second-component comparison, rounded mixed integer/float
operands on both sides of zero, and UInt64 at the upper double boundary.
