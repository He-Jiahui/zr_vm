---
related_code:
  - zr_vm_parser/src/zr_vm_parser/parser/parser_literals.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_types.c
  - tests/parser/test_parser_recovery_ownership.c
  - tests/cmake/zr_vm_parser_recovery_tests.cmake
  - zr_vm_parser/include/zr_vm_parser/ast.h
  - zr_vm_parser/include/zr_vm_parser/lexer.h
  - zr_vm_parser/src/zr_vm_parser/lexer.c
  - zr_vm_parser/src/zr_vm_parser/parser.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_expression_primary.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_postfix_call.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_declarations.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_statements.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_state.c
  - tests/parser/test_ssa_source_range_identity.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_loops.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_property.c
  - zr_vm_parser/src/zr_vm_parser/lexer.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_declarations.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_statements.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_loops.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_class.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_struct.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_interface.c
  - zr_vm_parser/src/zr_vm_parser/compiler/compile_statement.c
  - zr_vm_parser/src/zr_vm_parser/compiler/compile_statement_flow.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_ast_free.c
  - zr_vm_parser/src/zr_vm_parser/project_imports.c
  - zr_vm_parser/src/zr_vm_parser/writer/writer_syntax_tree.c
  - zr_vm_parser/src/zr_vm_parser/semantic/semantic_query_public_contract.c
  - zr_vm_cli/src/zr_vm_cli/compiler/compiler.c
  - zr_vm_common/include/zr_vm_common/zr_ast_constants.h
  - zr_vm_parser/src/zr_vm_parser/ast.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_call_arguments.c
implementation_files:
  - zr_vm_parser/src/zr_vm_parser/parser/parser_literals.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_types.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_declarations.c
  - zr_vm_parser/include/zr_vm_parser/lexer.h
  - zr_vm_parser/src/zr_vm_parser/lexer.c
  - zr_vm_parser/src/zr_vm_parser/parser.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_statements.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_state.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_expression_primary.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_postfix_call.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_property.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_class.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_struct.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_interface.c
  - zr_vm_parser/src/zr_vm_parser/compiler/compile_statement.c
  - zr_vm_parser/src/zr_vm_parser/compiler/compile_statement_flow.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_ast_free.c
  - zr_vm_parser/src/zr_vm_parser/project_imports.c
  - zr_vm_parser/src/zr_vm_parser/writer/writer_syntax_tree.c
  - zr_vm_parser/src/zr_vm_parser/semantic/semantic_query_public_contract.c
  - zr_vm_cli/src/zr_vm_cli/compiler/compiler.c
  - zr_vm_common/include/zr_vm_common/zr_ast_constants.h
  - zr_vm_parser/include/zr_vm_parser/ast.h
  - zr_vm_parser/src/zr_vm_parser/ast.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_call_arguments.c
plan_sources:
  - docs/plans/lsp/optimize/2026-09-07-plan01-task06-sub02-parser-recovery-ownership.md
  - docs/superpowers/specs/2026-08-10-ownership-object-member-separation-design.md
  - docs/superpowers/plans/2026-08-10-ownership-object-member-separation-implementation.md
  - docs/plans/syntax/2026-07-18-05-property-unified-ast-design.md
  - docs/plans/syntax/05-property-unified-ast/m1-unified-ast-symbol-implementation-plan.md
  - docs/plans/syntax/05-property-unified-ast/m2-explicit-field-init-implementation-plan.md
  - .codex/plans/20261004-source-aot-handoff-design-2005.md
tests:
  - tests/parser/test_parser_recovery_ownership.c
  - tests/iterator/test_yield_syntax.c
  - tests/parser/test_lexer_parser_compiler_execution.c
  - tests/parser/test_ownership_intrinsic_member_separation.c
  - tests/parser/test_reference_syntax_contract.c
  - tests/parser/test_reflection_type_surface.c
  - tests/parser/test_property_unified_ast.c
  - tests/parser/test_property_explicit_field_init.c
  - tests/parser/test_parser.c
  - tests/parser/test_ssa_source_range_identity.c
  - docs/acceptance/ssa-source-range-identity.md
doc_type: module-detail
---

# AST And Syntax Contracts

## SCRIPT and RETURN Source Ranges

The finite [source range contract](ssa-source-range-identity.md) uses source-byte
offsets with exclusive ends. SCRIPT starts at the first actual token and ends
at EOS after trailing trivia; an empty or trivia-only script is the EOS point.
RETURN starts at the `return` token and includes its semicolon captured before
consumption, while its expression and optional `ref` retain their own ranges.
Following trivia and statements are outside the RETURN span.

When the semicolon is missing, RETURN ends at accepted expression/ref evidence
and preserves the current next token. A direct statement recovery case verifies
that `return 9 var next = 8;` diagnoses `var` once and then parses the preserved
declaration. Shared token ranges exclude both raw bytes of a pre-read CRLF.
The separate [acceptance record](../acceptance/ssa-source-range-identity.md)
reports 13/13 parser cases and 8/8 focused consumers regression entries under
Windows clang-cl x64 Debug UBSan. This is a finite range gate; the full 47-item
SSA plan remains OPEN.

## Parser Recovery Ownership

An unfinished construct owns every child until it transfers them to its returned
AST node. Array and object literal failures use
`free_ast_node_array_with_elements`, since `ZrParser_AstNodeArray_Free` only frees
the container. An unattached computed key, key/value pair, or grouped expression
must also be freed when parsing its enclosing construct fails. Successfully
returned partial objects retain their attached properties under normal AST ownership.

An operator sequence can create a deep tree without consuming the parser's
nesting budget. `ZrParser_Ast_Free` releases connected binary and logical
expressions in left/right/parent order, using the consumed edges for traversal.
It allocates no cleanup stack and releases each node's ownership reference once.
Other child kinds retain their existing destructors. `parser_recovery_ownership`
checks the live allocation count for left-deep, right-deep and branching trees.

### 指针容器与节点所有权

`SZrAstNodeArray` 拥有指针缓冲区，不拥有其中节点的深释放职责；New/Add/Free 使用同一 global 的分配器。扩容复制节点指针并释放旧缓冲，所以元素槽地址会失效，节点本身没有复制或移动。

`ZrParser_AstNodeArray_Add` 返回 void；扩容分配失败时直接返回，count 不增加。因此调用 Add 本身不能证明节点已交给父节点或容器。`parser_call_arguments.c` 的参数、名称和标志并行数组仍须由调用方维护一致性与失败清理。`TODO:` 核实容量倍增及指针字节数乘法的溢出边界，并沿扩容失败路径补齐节点归属证据；现有语法恢复测试不能替代 OOM 注入验证。

Function declarations keep initialized local owners for the name, generic
declaration, parameters, variadic parameter, return type and body. Every failed
declaration exits through one cleanup block using the existing deep free helpers.
Successful declarations transfer these values to the function AST. A failed
parameter name releases its decorators; parameter node allocation failure also
releases its name, default value and type.

`parser_recovery_ownership` exercises normal constructs and fourteen malformed
inputs with a tracking allocator. It releases AST, parser and global state before
asserting that all allocations were freed. The test accepts both structured and
legacy parser error callbacks, because these recovery paths use both APIs.
GCC, Clang ASan/UBSan and MSVC pass all fifteen cases and the existing 74-case
parser suite. See the [LSP memory gate record](../plans/lsp/optimize/2026-09-07-plan01-task06-sub02-parser-recovery-ownership.md)
for Valgrind and protocol replay evidence. These cases cover syntax recovery;
they do not establish exhaustive allocation-failure handling throughout the parser.

## Unified Property Grammar

Class, struct, resource class, and interface members use one contextual property grammar:

```zr
pub property value: int {
    get { return this._value; }
    pri set { this._value = value; }
}
```

`property`, `get`, `set`, and `init` remain contextual identifiers. The lexer does not reserve them
globally. A property owns its decorators, visibility, static/modifier flags, name, type, and ordered
accessor array. Each accessor records its kind, optional visibility override, keyword range, body
kind, and body node.

Accessor bodies have exactly three forms:

- bodyless contract: `get;`
- expression body: `get => expression;`
- block body: `get { ... }`

Concrete containers require accessor bodies. Interface accessors are bodyless in M1. `set` and
`init` bodies receive compiler-bound contextual `value`; outside those bodies, `value` remains an
ordinary identifier.

## Container-Neutral AST

The parser emits `ZR_AST_PROPERTY_DECLARATION` with ordered
`ZR_AST_PROPERTY_ACCESSOR` children for every supported container. Container selection is parser
validation context and does not select a different property AST shape. The property declaration and
accessor enum values are appended, preserving existing serialized AST numbers.

AST free, import projection, and syntax-tree writer traverse the declaration and accessor children
directly. They do not pair names or synthesize getter/setter nodes.

The legacy `ZR_AST_CLASS_PROPERTY`, `ZR_AST_INTERFACE_PROPERTY_SIGNATURE`,
`ZR_AST_PROPERTY_GET`, and `ZR_AST_PROPERTY_SET` layouts remain numerically available for old
readers and explicit migration tests. Production parsing does not emit them, and the compiler rejects
manually supplied legacy property nodes as semantic sources.

## Explicit Bindings And Fields

`let` and `var` are the canonical binding surface for locals, `for`/`foreach` bindings, and explicit
class, struct, resource-class, and interface fields. `let` projects to the existing immutable binding
fact; `var` projects to mutable storage. The final 06B cutover rejects `var const` in local, class, and
struct positions with a directed migration diagnostic. Bare module `const` remains the distinct
current module-constant contract. Writer/debug output reports the canonical binding kind from the AST
fact rather than preserving removed source spelling.

Object/array destructuring and foreach destructuring register every bound identifier with the same
binding kind; `let {x}`, `let [x]`, and `for (let {x} in values)` therefore cannot be reassigned.
Variable and field declaration ranges start at the exact `let`/`var` compatibility keyword after
visibility/decorator modifiers. The syntax writer traverses class/struct/interface members and prints
field names from their containing AST nodes, never by casting an embedded `SZrIdentifier` to a node.

Only an explicit field declaration creates field identity or storage. A property declaration and its
accessor children are callable contracts; the parser never synthesizes a backing field, pairs a field
by name, or changes a field declaration into a property node. `let` is appended at the lexer token
enum tail, preserving all pre-existing token ids.

## Recovery Boundary

Property recovery is scoped to the declaration body and accessor terminators. A half-written
accessor may report an exact property/accessor range while preserving later members when a stable
boundary exists. Recovery never converts an unrelated identifier named `property`, `get`, `set`,
`init`, or `value` into a declaration.

## Parser-Owned Transient Lifetime

`ZrParser_Lexer_Init` owns one token buffer and must be paired with
`ZrParser_Lexer_Free` when a caller embeds `SZrLexState` directly. Parser-state
callers use `ZrParser_State_Free`, which releases that buffer before releasing
the heap-allocated lexer. The free operation clears the buffer pointer and
lengths so parser teardown cannot accidentally reuse the released storage.

Postfix parsing keeps ownership of the current base expression until a member
or call segment has been attached successfully. A fatal malformed suffix frees
the base, any parsed property, all argument AST elements, and their metadata;
it never returns a pointer to a partially freed chain. Successful construction
transfers those children into the primary-expression chain, whose ordinary AST
destructor owns them. `break`/`continue`, `throw`, and `out` statement nodes also
own and release their optional expression children.

Diagnostic tests do not require every syntax error to produce a recovery AST.

Declaration nodes retain the same recursive ownership rule. Extern blocks own
their library literal and declaration array; extern functions and delegates own
their identifiers, parameters, variadic parameter, return type, and decorators.
Struct declarations own their declaration decorators and member array, while each
struct field owns its own decorator array, identifier, type, and initializer.
Speculative struct-member classification must release any decorator AST created
before restoring the lexer cursor. Speculative generic/type probes follow the same
rule: a rejected argument list releases every parsed argument plus its type name
before restoring the cursor. `for` nodes independently own init, condition, step,
and block children; `foreach` nodes own their pattern, optional type, source
expression, and block. Enum, interface, compile-time, and generator nodes likewise
release every owned child through `ZrParser_Ast_Free`. A compile-time
`selectedBranch` is a borrowed alias into its declaration expression and is not
freed separately. Extern parse failures release the already parsed library literal
and any partial declaration array before returning no AST.
They assert the diagnostic and exact source range, then release a recovery AST
only when the parser can construct one safely. This keeps fail-closed parser
paths valid without weakening diagnostic coverage.

## Removed Source-Intermediate Contract

User-authored `intermediate ... % ...` declarations are removed syntax. The final 06B cutover deleted
their five AST enum names and payloads, parser helpers, import projection, writer labels, semantic
branch, and CLI compiler consumer. The enum numbers remain unassigned gaps so later serialized AST
values do not move. Public-contract wire value 13 has a named removed-value constant and is rejected
explicitly; it must never be treated as a current declaration or accepted to preserve an old artifact.

## M2 Boundary

M2 adds explicit binding and initialization contracts without adding implicit storage. Full typed
accessor-call lowering, virtual/interface dispatch, compound evaluation ordering, ref-return Place
projection, and LSP reconstruction remain M3 through M5 work. Those stages must consume the same
property declaration and explicit field identities rather than add another syntax representation.
