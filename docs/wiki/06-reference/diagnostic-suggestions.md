---
related_code:
  - zr_vm_parser/include/zr_vm_parser/diagnostic_render.h
implementation_files:
  - zr_vm_parser/src/zr_vm_parser/compiler/compiler_diagnostics.c
  - zr_vm_parser/src/zr_vm_parser/diagnostics/diagnostic_render.c
plan_sources:
  - docs/plans/lsp/02-diagnostics-and-errors.md
tests:
  - tests/cmake/strict_project_lint.cmake
doc_type: reference
---

# Name suggestions

For an unresolved local or static member, the compiler checks nearby spellings. A single insertion, deletion, substitution or adjacent transposition can produce a `help: did you mean …?` line. A static-member hint names a public static member declared on the receiver. The compiler omits the hint when two names are equally plausible.

A member that a native module does not have is a compile error, for example `Unknown module member 'host.project'`. The check covers module functions, constants, types and links, and also `let {name} = import("host")`. It uses the module that is registered when the script is compiled. The access still fails only at run time for script modules and for native modules that add exports when they load (`onMaterialize`), such as `zr.task`.
